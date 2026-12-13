# Development

Everything runs from the repository root on x86-64 Linux with Bash, rootless
Podman and `flock` (util-linux). The first build needs network access to
download the toolchain and codecs. For playback, see the [user guide](guide.md).
Before contributing, read [testing](testing.md) and the
[release checklist](release-review.md). Keep private keys, firmware, logs and
recordings out of commits.

To build, install and run woscap, follow [Building woscap](build.md). This
page covers the same steps in more detail, plus the faster development loops.

**Update every part together.** The PC helper must speak the same protocol as
the TV's controller and worker, and the TV's capture program and GPU sender
must come from the same revision. `tv.sh build-ipk` builds all of them from
one source tree, and `tv.sh build-install TV_IP` installs them together. Use
the partial commands below only while iterating, and finish with
`build-install`.

## Everyday commands

| Task | Command |
| --- | --- |
| See what is out of date on the TV and PC (read-only) | `tools/dev/tv.sh check "$TV_IP"` |
| Is a stream active? | `tools/dev/tv.sh "$TV_IP" status` |
| TV logs | `tools/dev/tv.sh "$TV_IP" logs` |
| Build and install every part | `tools/dev/tv.sh build-install "$TV_IP"` |
| Run the browser player on the PC | `build/paired/woscap player` |
| Point the TV's pairing address at the PC's player | On the TV: gear → **Advanced settings** → **Streaming client URL** → development client |
| Versions | The TV app shows its version under the title; the player shows both in **More**; `tools/dev/tv.sh check "$TV_IP"` compares the installed one with `appinfo.json` |
| Rebuild only the PC helper and site (needs the Go image: `podman pull docker.io/library/golang:1.26`) | `tools/dev/tv.sh client` |
| PC-bridge player (older path, needs `tv.sh pair`) | `build/paired/woscap browser "$TV_IP"` |
| Find TVs on the LAN | `tools/dev/tv.sh discover --named` |
| Switch HDMI input | `tools/dev/tv.sh "$TV_IP" --set-hdmi 2` |
| Restart the controller | `tools/dev/tv.sh restart "$TV_IP"` |
| Undo a `deploy` | `tools/dev/tv.sh rollback "$TV_IP" backup.XXXXXX` |
| Go tests | `tools/dev/tv.sh test` |

Every TV update goes through `tools/dev/tv.sh`. Do not copy files with `scp`
or run `luna-send` by hand. The scripts take the capture lock, stop an active
stream, check the installer's result, restart the controller and finish with
`tv.sh check`. Logs go to `build/paired/tv-logs/`. See the
[protocol](protocol.md) for authentication and packet formats.

## Build a TV package

`tv.sh build-ipk` needs no TV, SSH key or SDK. It checks the package and writes
a `.sha256` file beside it:

```sh
IPK=$(tools/dev/tv.sh build-ipk)
(cd build/tv/paired && sha256sum -c "$(basename "$IPK").sha256")
```

The build targets the mixed ARM32 and ARM64 environment of the B5. Verify
compatibility before trying another model.

The [Containerfile](../tools/tv-build/Containerfile) pins the Go base by digest,
Debian repositories by date and upstream archives by SHA-256. Podman caches
these layers. Go downloads and verifies modules using the repository's
`go.sum`, and [quic-go.sh](../tools/dev/quic-go.sh) applies
[our quic-go patch](../third_party/quic-go.md) to its release. The
[Makefile](../tools/tv-build/Makefile) then compiles without network access. It rebuilds the controller, worker,
probe, capture, GPU shaders and sender, JPEG, PCM, x264 and HTJ2K. The
matching Linux helper is `build/tv/paired/woscap`; the build copies it to
`build/paired/woscap` and stages the browser site in `build/site/`, so the PC
side always matches the package.

The packager normalizes archive order, ownership and timestamps. The build
checks the app and native service metadata, icons, permissions and ARM
architectures before reporting success. To check reproducibility, compare
the IPK hashes from two source trees, including the embedded
`apps/paired/web/` assets and the probe sources. Outputs stay under
`build/tv/`; host SDK and sender overrides are ignored.

## Install a full IPK

`tv.sh build-install TV_IP` is `build-ipk` followed by
`tv.sh install TV_IP IPK`. Without a path, `install` uses the IPK that
`build-ipk` made for the version in `appinfo.json`. Use a full install for app metadata or Luna
service registration changes, for the 1080p JPEG, x264, HTJ2K and PCM
senders, and for distribution. Raise the version in
`apps/tv/webos-app/appinfo.json` for each release.

`install` refuses an IPK older than the binaries it should contain. On the TV
it copies the package to `/tmp` and calls `appInstallService/dev/install`.
`luna-send` prints nothing unless its output is a terminal, so the script runs
it under `script`. It waits for the installed state and the new version in
`packageinfo.json`, then restarts the controller.

After an install, nothing old keeps running. The controller is the only
long-lived process on the TV. The worker, capture program (`woscapd`) and
encoders are its children, started from the installed files for each stream
and stopped when it ends.

Users who install through Homebrew Channel get the same result without a
script: the updated controller restarts itself when idle, and opening the app
restarts an older one. See [Controller lifecycle](architecture.md#controller-lifecycle).
To test that path, `tools/dev/tv.sh install "$TV_IP" IPK --no-restart`
installs without restarting the controller; then open the app on the TV.

On failure, `install` prints the installer's replies and the `appinstalld`
lines from `/var/log/messages`, and keeps the full reply log in
`/media/developer/apps/.woscap-deploy/last-install.log`. It also lists files
in the app directories that the installed package does not own, such as files
a deploy added; the installer may refuse to overwrite them. Quote those lines
when reporting a failure rather than retrying.

The B5 rejected 0.2.9 with `FAILED_IPKG_INSTALL`. That attempt kept no
installer output, so the cause is unknown. Later packages installed. Upgrades
on the B5 have kept the TV identity and paired peer records. Package updates
on other firmware versions still need verification.

## Faster loop: deploy binaries only

A full package build recompiles everything. When you only changed Go code
(`apps/paired`), capture (`apps/tv/capture`) or the 1440p encoders, `deploy`
rebuilds and swaps just those binaries over SSH. It needs the webOS SDK
(below). It does not update the 1080p senders, app files or the package
version, so finish with `build-install`.

| GPU sender | Command |
| --- | --- |
| Keep the TV's | `tools/dev/tv.sh deploy "$TV_IP" --keep-gpu` |
| Upload a new one | `tools/dev/tv.sh deploy "$TV_IP" --gpu build/NAME/gpu-shared` |

`deploy` refuses to run without one of these, because silently keeping an old
sender has shipped regressions before. It builds first by default; `--no-build`
uploads the existing outputs. The build runs `tv.sh build` (PC helper, controller, worker, capture, probe),
`x264-shared/build-arm64.sh --1440p` and `jpeg-shared/build.sh --1440p`. It
rebuilds the PC helper too, because it and the TV's controller and worker must
speak the same protocol. `--dry-run` shows the plan without building or
connecting.

`deploy` uploads the controller, worker, capture executable, 1440p module,
both 1440p encoders and the probe together. `--gpu FILE` adds a GPU sender;
without it the TV keeps its current one. The GPU sender and capture executable
must come from the same revision for direct GPU input. Check
[GPU build history](handoff.md#builds) before choosing a sender.

On the TV, deploy saves the affected files, swaps them in and restarts the
controller. It verifies the controller's local socket and queries it with the
saved pairing. If the swap or restart fails, it restores the saved files. The
printed backup ID works with `rollback`, which also saves the current binaries
first. Backups live in `/media/developer/apps/.woscap-deploy/`. Deploy does not
change the registered package version, and the app keeps its Luna capture
role and pairings.

### webOS SDK for incremental builds

`tv.sh build`, `tv.sh capture` and `deploy` compile on the host
instead of in the package container. Install the
[webOS Brew native SDK](https://www.webosbrew.org/develop/guides/env-setup/)
and run its `relocate-sdk.sh` after extraction. Set `WEBOS_SDK` to the ARM32
SDK directory (default: `build/sdk/` in a sibling `woscap` checkout) and
`VULKAN_HEADERS` to a directory containing `vulkan/vulkan.h`.

### Incremental packages

`tv.sh package` packages the local outputs, the senders in
`build/4k30-test/build/` and both 1440p encoders without rebuilding. It
requires `H264_GPU_BINARY`, because selecting an old sender by mistake undid
GPU fixes in 0.2.11 and 0.2.12. Install the result with
`tv.sh install "$TV_IP" build/paired/NAME.ipk`; `install` refuses it if any
output is newer than the package. `build-ipk` always compiles every part,
including its own GPU sender, from source.

### Encoder builds

The individual sender builds expect local Podman images
`localhost/lg-woscap-encoder:latest` and
`localhost/lg-woscap-codec-benchmark:latest`, the libjpeg-turbo source and
ARM64 archives under `build/turbojpeg-quality/`, and the webOS SDK. HTJ2K
requires `turbo-clang23/libturbojpeg.a`. The 1080p JPEG build defaults to
`turbo-arm64`; set `JPEG_BUILD=turbo-clang23` to use the same archive.
Packaging uses ImageMagick (`magick`), Python 3, tar and ar.

| Sender | Build |
| --- | --- |
| JPEG and PCM | `tools/diagnostics/jpeg-shared/build.sh` |
| HTJ2K | `tools/diagnostics/htj2k/build-arm64.sh` |
| Software H.264 | `tools/diagnostics/x264-shared/build-arm64.sh` |
| 1440p variants | the JPEG and software H.264 commands with `--1440p` |
| GPU H.264 | `GPU_BUILD_DIR="$PWD/build/gpu-candidate" tools/diagnostics/gpu-mpeg2/build-gpu.sh` |

Use the installed service path for capture tests. On the B5 a copy run from
`/tmp` failed with `LSRegisterPubPriv FAILED`, because Luna checks the
executable path against the installer-generated role.

## What `check` reports

`tools/dev/tv.sh check "$TV_IP"` is read-only and exits 1 when something is
out of date. It reports:

- the installed package version against `apps/tv/webos-app/appinfo.json`;
- whether the running controller is the installed binary (after a plain IPK
  install, the old controller keeps running and `/proc/PID/exe` shows
  `(deleted)`);
- each TV binary that differs from its local build, and which local build
  directory holds the TV's `gpu-shared`;
- PC builds (paired helper, capture) older than their sources.

## Browser player assets

The player in `apps/paired/web/` is static files embedded in the helper, with
no build step. The one compiled file, `web/tiles.wasm`, is committed;
rebuild it with `apps/paired/wasm/build.sh` after changing its decoder sources
(the script lists the clang and WASI requirements). `tv.sh client` runs
`tools/release/build-site.py`, which stages the GitHub Pages copy in
`build/site/`.

## Optional: ares-cli-rs

Put the [ares-cli-rs v0.7.3 binaries](https://github.com/webosbrew/ares-cli-rs/releases/tag/v0.7.3)
on PATH and register the TV once, using the SSH key authorized for root:

```sh
ares-setup-device --add stream-tv --info host="$TV_IP" --info username=root \
  --info port=22 --info privateKey="$HOME/.ssh/id_ed25519"
ares-install -d stream-tv --list
```

`tools/dev/tv.sh build-ipk --ares` packages with the Rust packager. The
native service triggers the ARM architecture, and the CLI rejects forcing
`all`. Only listing installed apps and local packaging have been verified on
our setup; `tv.sh install` remains the supported way to update a TV.

## Remove the app

Remove the app through the normal TV launcher uninstall flow. The package
declares the capture service so webOS manages its files and Luna registration
with the app. The boot hook is a symlink to `startup.sh` inside the package,
and startup requires state in that installation's app directory. A removed
package cannot start the service at the next boot, and an uninitialized
reinstall cannot use a leftover link. An already-running service can remain
until reboot. The launcher uninstall flow still needs hardware verification.

## Experimental direct GPU input

The client requests Auto. The helper and worker reject `direct=1` with Auto
or UI in `apps/paired/ui_capture.go`. Direct DMA-BUF experiments require an
HDMI-only request (`--source hdmi`), matching capture and GPU binaries and a
compatible TV. [Historical measurements](research/gpu.md#direct-gpu-input)

## Legacy: native desktop client

The SDL desktop client in `apps/desktop/` is no longer used or built by the
scripts above; the browser player replaces it. It is kept for reference and
for older research notes that use it. `tools/dev/desktop.sh` still works:

```sh
tools/dev/desktop.sh image        # build the Fedora dev image (.devcontainer/Dockerfile)
tools/dev/desktop.sh build        # compile into build/desktop-container
tools/dev/desktop.sh run-paired   # run it in a matching distrobox
tools/dev/desktop.sh exec CMD...  # run a command in the dev image (used by codec benchmarks)
```

CMake fetches ImGui, OpenHTJ2K, FSR, NIS and RIFE, so the build needs network
access. Runtime output goes to `woscap-desktop.log`. Its H.264, deblocking and
RIFE results are recorded in [playback research](research/playback.md),
[GPU research](research/gpu.md) and the
[x264 sender notes](../tools/diagnostics/x264-shared/README.md).
