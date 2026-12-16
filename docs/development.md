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
one source tree, and `tv.sh build-install` also installs them and serves the
matching player. Use that one command after any change. The partial commands
below are for CI, releases and measuring single binaries.

## Everyday commands

Run each command as `tools/dev/tv.sh COMMAND`. Commands that need the TV read
its address from `TV_IP` in `.env`, which Git ignores. Copy
[`.env.example`](../.env.example) to create it. A `TV_IP` environment variable
or an address typed after the command overrides it.

| Command | Inputs and prerequisites | Output | TV effect |
| --- | --- | --- | --- |
| `help` | Bash | Command overview | None |
| **`build-install [--no-player]`** | Build dependencies and SSH as root | Everything built and installed, then the player at localhost:45830 | Stops playback and restarts controller |
| `player` | An earlier build | Serves the built player and replaces an older one | None |
| `build-ipk [--ares]` | x86-64 Linux, Podman, Python, Git, ar, `flock` | IPK, checksum and build evidence under `build/tv/paired/`, plus PC helper and site | None |
| `bootstrap` | Podman and registry access | Local Go image for `client`, `build` and `test container` | None |
| `client` | Go image, Podman and Python | `build/paired/woscap`, `build/site/` | None |
| `build` / `capture` | Go image for `build`, webOS SDK and Vulkan headers for native capture | Incremental outputs under `build/paired/` | None |
| `test [SUITE]` | Host toolchain or Go image as listed in [testing](testing.md) | Suite logs and failure status | None |
| `check` | SSH as root | Installed version, binary comparisons and local builds | Read-only |
| `status` / `logs` | Paired helper | Running state or latest sender log | Read-only |
| `install [IPK]` | SSH as root and existing IPK | Installer log under `build/paired/tv-logs/` | Stops playback and restarts controller |
| `deploy --keep-gpu\|--gpu FILE` | SSH as root, SDK and local encoder dependencies unless using `--no-build` | Backup ID and binary update | Stops playback and restarts controller |
| `rollback BACKUP_ID` | SSH as root, a deploy backup | Restored binaries and new backup | Stops playback and restarts controller |
| `restart` | SSH as root | Controller restart | Stops playback |

Use `tv.sh check` before and after updates. Install a full package
for launcher and service metadata changes. See the [protocol](protocol.md)
for authentication and packet formats.

## Build a TV package

Follow the [fresh-checkout build](build.md). Podman caches pinned toolchain
layers. The builder caches Go objects and modules in `build/tv/`; the separate
Go container commands cache them in `build/paired/`. Package compilation runs
with networking disabled after dependency verification.

Use a separate clean checkout with an empty `build/` for a clean package
build. To assess reproducibility, compare IPK SHA-256 hashes from two such
builds of the same revision. The packaged sender is rebuilt from source.
Its artifact evidence distinguishes package layout checks from B5 acceptance.
Use the [production dependency map](production-dependencies.md) for build inputs.

## Install a full IPK

`tv.sh build-install` runs `build-ipk`, `install` and then `player`.
Without a path, `install` uses the IPK that
`build-ipk` made for the version in `appinfo.json`. Use a full install for app metadata or Luna
service registration changes, for the 1080p JPEG, x264, HTJ2K and PCM
senders, and for distribution. Raise the version in
`apps/tv/webos-app/appinfo.json` for each release.

`install` refuses an IPK older than the binaries it should contain. On the TV
it copies the package to `/tmp` and calls `appInstallService/dev/install`.
`luna-send` prints nothing unless its output is a terminal, so the script runs
it under `script`. It waits for the installed state and the new version in
`packageinfo.json`, then restarts the controller.

After install, verify the running controller and its installed binary with
`tv.sh check`. The controller is long-lived. The worker, capture program
(`woscapd`) and encoders start per stream.

Users who install through Homebrew Channel get the same result without a
script: the updated controller restarts itself when idle, and opening the app
restarts an older one. See [Controller lifecycle](architecture.md#controller-lifecycle).
To test that path, `tools/dev/tv.sh install IPK --no-restart`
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

## Wavelet development

The TV package includes both Wavelet senders, so `build-install` covers them.
After changing the browser decoder (`pyro.c` or `pyro.js`), first rebuild the
committed copy as described in the
[wavelet reproduction notes](../tools/diagnostics/pyrowave-hybrid/README.md#reproduction).
Run the [shader compiler check](encoder-development.md#run-the-mali-offline-compiler-for-gpu-encoders)
after changing a shader; the package build skips it.

## Advanced: deploy binaries only

A full package build recompiles everything. When you only changed Go code
(`apps/tv/stream`), capture (`apps/tv/capture`) or the 1440p encoders, `deploy`
rebuilds and swaps just those binaries over SSH. It needs the webOS SDK
(below). It does not update the 1080p senders, app files or the package
version, so finish with `build-install`.

| GPU sender | Command |
| --- | --- |
| Keep the TV's | `tools/dev/tv.sh deploy --keep-gpu` |
| Upload a new one | `tools/dev/tv.sh deploy --gpu build/NAME/gpu-shared` |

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

Incremental native capture builds use the host SDK. The Go part of
`tv.sh build` runs in Podman. Install the
[webOS Brew native SDK](https://www.webosbrew.org/develop/guides/env-setup/)
and run its `relocate-sdk.sh` after extraction. Set `WEBOS_SDK` to the ARM32
SDK directory (default: `build/sdk/` in a sibling `woscap` checkout) and
`VULKAN_HEADERS` to a directory containing `vulkan/vulkan.h`.

### Incremental packages

`tv.sh package` packages the local outputs, the senders in
`build/4k30-test/build/` and both 1440p encoders without rebuilding. It
requires `H264_GPU_BINARY`, because selecting an old sender by mistake undid
GPU fixes in 0.2.11 and 0.2.12. Install the result with
`tv.sh install build/paired/NAME.ipk`; `install` refuses it if any
output is newer than the package. `build-ipk` always compiles every part,
including its own GPU sender, from source.

### Encoder builds

For a new encoder or a hot-path change, follow the
[encoder implementation guide](encoder-development.md) for SIMD, shader
compiler checks and capture-to-client validation.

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

`tools/dev/tv.sh check` is read-only and exits 1 when something is
out of date. It reports:

- the installed package version against `apps/tv/webos-app/appinfo.json`;
- whether the running controller is the installed binary (after a plain IPK
  install, the old controller keeps running and `/proc/PID/exe` shows
  `(deleted)`);
- each TV binary that differs from its local build, and which local build
  directory holds the TV's `gpu-shared`;
- PC builds (paired helper, capture) older than their sources.

## Browser player assets

The player in `apps/player/web/` is static files embedded in the helper, with
no build step. The one compiled file, `web/tiles.wasm`, is committed;
rebuild it with `apps/player/wasm/build.sh` after changing its decoder sources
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
or UI in `apps/tv/stream/ui_capture.go`. Direct DMA-BUF experiments require an
HDMI-only request (`--source hdmi`), matching capture and GPU binaries and a
compatible TV. [Historical measurements](research/gpu.md#direct-gpu-input)

## Host diagnostic container

The native desktop client has been removed. Use the [browser player](guide.md)
for playback. Host-side codec benchmarks use the development container:

```sh
tools/dev/container.sh image
tools/dev/container.sh exec CMD...
tools/dev/container.sh shell
```

The image is also used by VS Code Dev Containers. The native slice reassembly
reference remains under `tools/diagnostics/gpu-mpeg2/` for its standalone
diagnostic check.
