# Development

Run commands from the repository root on Linux. Use Podman to build and
Distrobox to run the desktop. For playback, see the [user guide](guide.md).
For contributions, read [testing](testing.md) and the [release checklist](release-review.md).
Keep private keys, firmware, logs and recordings out of commits.

## Desktop build

Build the client in a container so that host and Homebrew libraries
never enter the build. The image is `.devcontainer/Dockerfile`: Fedora 45
with GCC, Clang, CMake, SDL3, GStreamer, libjpeg-turbo, glslang, and
RPM Fusion FFmpeg for H.264 playback and VMAF scoring. CMake fetches the
ImGui and OpenHTJ2K sources, plus FSR, NIS and RIFE when enabled, so the build container needs network
access.

```sh
tools/dev/desktop.sh image   # after changing .devcontainer/Dockerfile
tools/dev/desktop.sh build   # compiles into build/desktop-container
```

`build` runs in a clean podman container with the repository mounted at
its host path. `run-paired` starts the client in a distrobox made from the same
image, so its libraries match the build. Distrobox passes through
Wayland, PipeWire, the GPU, the home directory and SSH keys. The script
recreates the distrobox when the image changes. Use
`tools/dev/desktop.sh shell` for an interactive shell there and
`tools/dev/desktop.sh exec CMD...` for one-off commands in the image, such
as building the host codec bench.

In VS Code, **Dev Containers: Reopen in Container** uses the same image.
Use a separate build directory such as `build/desktop-vscode`.

## Paired Homebrew preview

### Build a TV package

Use x86-64 Linux with Bash, rootless Podman, `flock` (util-linux) and network
access. Run from the repository root. A desktop build, host SDK, TV, SSH key
and existing encoder images are all optional for this step.

```sh
IPK=$(tools/dev/tv.sh build-ipk)
printf '%s\n' "$IPK"
(cd build/tv/paired && sha256sum -c "$(basename "$IPK").sha256")
```

Install the printed IPK through Homebrew Channel for a first install.
See the [user guide](guide.md) for pairing. The build targets the same
mixed ARM32 and ARM64 environment as the B5. Verify compatibility before
trying another model.

The [Containerfile](../tools/tv-build/Containerfile) pins the Go base by digest,
Debian repositories by date and upstream archives by SHA-256. Podman caches
these layers. Go downloads and verifies modules using the repository's
`go.sum` and local quic-go fork. The [Makefile](../tools/tv-build/Makefile)
then compiles without network access. It rebuilds the controller, worker,
probe, capture, GPU shaders and sender, JPEG, PCM, x264 and HTJ2K. The
matching Linux helper is `build/tv/paired/tv-stream-connect`.

The default packager normalizes archive order, ownership and timestamps.
The build checks the app and native service metadata, icons, permissions
and ARM architectures before reporting success. Compare the IPK hashes
from two source trees to check reproducibility. Include the embedded
`apps/paired/web/` assets and the probe sources in both trees.

This build keeps outputs under `build/tv/` and ignores host SDK and sender
overrides. For a paired development TV, pass the printed path explicitly
to `tools/dev/tv.sh install "$TV_IP" "$IPK"`. The older incremental commands
below use separate build directories and their own freshness checks.

### Incremental development

For playback, build the [desktop client](#desktop-build). To compile just the
TV runtime and paired CLI, install the [webOS Brew native SDK](https://www.webosbrew.org/develop/guides/env-setup/)
and run its `relocate-sdk.sh` after extraction. Set `VULKAN_HEADERS` to the
include directory containing `vulkan/vulkan.h` for the TV probe.
Set `WEBOS_SDK` to the webOS ARM32 SDK directory. The default assumes a
sibling `tv-stream` checkout with the SDK under `build/sdk/`.

```sh
podman pull docker.io/library/golang:1.26
tools/dev/tv.sh build
tools/dev/tv.sh test
```

This step builds the helper, TV controller, worker, capture binaries and probe.

### Encoder prerequisites

Only the individual diagnostic scripts below expect local Podman images `localhost/lg-tv-stream-encoder:latest` and
`localhost/lg-tv-stream-codec-benchmark:latest`, the libjpeg-turbo source
and ARM64 archives under `build/turbojpeg-quality/`, and the webOS SDK.
HTJ2K requires `turbo-clang23/libturbojpeg.a`. The 1080p JPEG build
defaults to `turbo-arm64`. Set `JPEG_BUILD=turbo-clang23` to use the same archive.
Packaging uses ImageMagick (`magick`), Python 3, tar and ar.

For individual rebuilds, use these commands.

| Package inputs | Build from the repository root |
| --- | --- |
| JPEG and PCM | `tools/diagnostics/jpeg-shared/build.sh` |
| HTJ2K | `tools/diagnostics/htj2k/build-arm64.sh` |
| Software H.264 | `tools/diagnostics/x264-shared/build-arm64.sh` |
| 1440p variants | Repeat the JPEG and software H.264 commands with `--1440p` |
| GPU H.264 | `GPU_BUILD_DIR="$PWD/build/gpu-candidate" tools/diagnostics/gpu-mpeg2/build-gpu.sh` |

Check [GPU build history](handoff.md#builds) before choosing a sender.
Use the installed service path for capture tests. On the B5 a copy run
from `/tmp` failed with `LSRegisterPubPriv FAILED` because Luna checks the
executable path against the installer-generated role.

### Optional deployment with ares-cli-rs

Put the [ares-cli-rs v0.7.3 binaries](https://github.com/webosbrew/ares-cli-rs/releases/tag/v0.7.3)
on PATH. TV Stream needs a rooted TV with Homebrew Channel. Use the TV's
address and the SSH key already authorized for root. Register it once.

```sh
ares-setup-device --add stream-tv --info host="$TV_IP" --info username=root \
  --info port=22 --info privateKey="$HOME/.ssh/id_ed25519"
ares-install -d stream-tv --list
```

The builder includes the Rust packager. Run
`IPK=$(tools/dev/tv.sh build-ipk --ares)` to try it. The native service triggers the ARM
architecture and the CLI rejects forcing `all`. Use the printed path
explicitly. Without a path, `tv.sh install` selects the incremental
`build/paired/*_all.ipk` for the current app version.

The following upstream commands change the TV. Stop streaming first.
Only listing installed apps and local packaging have been verified on our
setup. Use the [paired update workflow](#updating-the-tv) for controller
restart, health checks and binary rollback.

```sh
ares-install -d stream-tv "$IPK"  # set IPK to the printed package path
ares-launch -d stream-tv org.webosbrew.tvstream4k
```

## Paired CLI

Set `TV_IP` to the address displayed on the TV. Skip `pair` if the desktop
already paired under the same account. The CLI reads the words from stdin.

```sh
tools/dev/tv.sh discover --named
tools/dev/tv.sh pair "$TV_IP"
tools/dev/tv.sh "$TV_IP" status
tools/dev/tv.sh "$TV_IP" --hdmi-status
tools/dev/tv.sh "$TV_IP" --set-hdmi 2
tools/dev/tv.sh "$TV_IP" logs
```

See the [protocol](protocol.md) for authentication and packet formats.

## Updating the TV

Every TV update goes through `tools/dev/tv.sh`. Do not copy files with `scp`
or run `luna-send` by hand. The scripts handle the steps that manual updates
missed: the capture lock, an idle check, the installer's result, the
controller restart and a final check. Set `TV_IP` to the TV's IPv4 address.
TV updates require an installed app and SSH access; the PC need not be paired.

| What changed | Command |
| --- | --- |
| Go code (`apps/paired`), capture (`apps/tv/capture`), 1440p encoders | `tools/dev/tv.sh deploy "$TV_IP" --build` |
| The same, plus a new GPU sender | `tools/dev/tv.sh deploy "$TV_IP" --build --gpu build/NAME/gpu-shared` |
| webOS app files, `services.json`, `appinfo.json` version, the 1080p JPEG, x264, HTJ2K or PCM senders | `IPK=$(tools/dev/tv.sh build-ipk) && tools/dev/tv.sh install "$TV_IP" "$IPK"` |
| Desktop C++ only | `tools/dev/desktop.sh build` |
| Nothing; check what is out of date | `tools/dev/tv.sh check "$TV_IP"` |
| The controller runs an old binary | `tools/dev/tv.sh restart "$TV_IP"` |
| Undo a deploy | `tools/dev/tv.sh rollback "$TV_IP" backup.XXXXXX` |

`--build` rebuilds both ends, because the paired helper on the PC and the
controller and worker on the TV must speak the same protocol. It runs
`tv.sh build` (paired helper, controller, worker and capture),
`x264-shared/build-arm64.sh --1440p`, `jpeg-shared/build.sh --1440p` and
`desktop.sh build`. The 1080p JPEG, x264, HTJ2K and PCM senders in
`build/4k30-test/build/` are built separately (see the encoder READMEs).
`--dry-run` shows the plan without building or connecting.

Deploy, install and restart stop an active stream, checks that the paired TV then reports
`{"streaming":false}`, and takes the capture lock on the TV. The script saves its output in `build/paired/tv-logs/`
and ends by running `tv.sh check`. `check` is read-only and exits 1 when
something is out of date. It reports:

- the installed package version against `apps/tv/webos-app/appinfo.json`;
- whether the running controller is the installed binary (after a plain IPK
  install, the old controller keeps running and `/proc/PID/exe` shows
  `(deleted)`);
- each TV binary that differs from its local build, and which local build
  directory holds the TV's `gpu-shared`;
- PC builds (paired helper, capture, desktop) older than their sources.

For development updates, stop any active stream first. This may interrupt
playback; proceed without asking for separate confirmation.

### Deploy

`deploy` uploads the controller, worker, capture executable, 1440p module
and both 1440p encoders together. `--gpu FILE` adds a GPU sender; without it
the TV keeps its current one. The GPU sender and capture executable must come
from the same revision for direct GPU input. On the TV, deploy saves the
affected files, swaps them in and restarts the controller. It verifies the
controller's local socket and queries it with the saved pairing. If the swap
or restart fails, it restores the saved files.

Use the backup ID printed by deploy to roll back. Rollback also saves the
current binaries first. Backups live in `/media/developer/apps/.tv-stream-deploy/`
on the TV and record which files were first added. Deploy does not change the
registered package version, and the app keeps its Luna capture role and pairings.

### Install a full IPK

Use a full IPK for app metadata or Luna service registration changes, for the
senders that deploy does not carry, and for distribution. Raise the version in
`apps/tv/webos-app/appinfo.json` for each release. For a paired development TV, build
and pass the exact package path to the installer.

```sh
IPK=$(tools/dev/tv.sh build-ipk) && tools/dev/tv.sh install "$TV_IP" "$IPK"
```

For incremental experiments only, `tv.sh package` reuses the local paired
outputs, senders in `build/4k30-test/build/` and both 1440p encoders. It
requires `H264_GPU_BINARY` because selecting an old sender by mistake undid
GPU fixes in 0.2.11 and 0.2.12. [Builds](handoff.md#builds) names the
accepted sender. The container build always compiles its own from source.

`install` refuses an IPK older than the binaries it should contain. On the TV
it copies the package to `/tmp` and calls `appInstallService/dev/install`.
`luna-send` prints nothing unless its output is a terminal, so the script runs
it under `script`. It waits for the installed state and the new version in
`packageinfo.json`, then restarts the controller. Users who install through
Homebrew Channel get the same result without a script. The updated controller
restarts itself when idle, and opening the app restarts an older one. See
[Controller lifecycle](architecture.md#controller-lifecycle). To test that
path, `tools/dev/tv.sh install "$TV_IP" --no-restart` installs without
restarting the controller; then open the app on the TV. On failure it prints the
installer's replies and the `appinstalld` lines from `/var/log/messages`, and
keeps the full reply log in `/media/developer/apps/.tv-stream-deploy/last-install.log`.
It also lists files in the app directories that the installed package does
not own, such as files a deploy added. The installer may refuse to overwrite
them.

The B5 rejected 0.2.9 with `FAILED_IPKG_INSTALL`. That attempt kept no
installer output, so the cause is unknown. Later packages installed. Upgrades
on the B5 have kept the TV identity and paired peer records. Package updates
on other firmware versions still need verification.

### Remove the app

Remove the app through the normal TV launcher uninstall flow. The package
declares the capture service so webOS manages its files and Luna registration
with the app. The boot hook is a symlink to `startup.sh` inside the package,
and startup requires state in that installation's app directory. A removed
package cannot start the service at the next boot, and an uninitialized
reinstall cannot use a leftover link. An already-running service can remain
until reboot. The launcher uninstall flow still needs hardware verification.

## Run the desktop client

[Build the paired helper and install the TV app](#paired-homebrew-preview)
before running `tools/dev/desktop.sh run-paired`. Select a TV, choose
**Audio** if desired and press **Start**. Try fixed-quality MJPEG at Q50.
Compare upscalers at the same window size, larger than the video frame.

For software H.264 with 60 Hz capture, select **1080p60 target - H.264
(TV software x264)**. **Complete H.264 pictures** shows the receive rate.
**Preview** shows the display rate. Use `X264_DIRECT=1` when launching
the desktop to select direct libx264. The separate six-worker replay
reached nearly 60 fps with about 100 ms mean capture-to-UDP latency.
The paired worker uses four threads. [Software H.264 configuration and results](../tools/diagnostics/x264-shared/README.md#b5-frame-threading-with-more-frames-in-flight)

For experimental GPU H.264, select **1080p60 - H.264 (TV GPU, experimental)**.
**Adaptive GPU deblocking** starts enabled on supported SDL GPU renderers.
Toggle it during playback to compare at the same window size. It filters the
preview at source resolution before scaling. Recordings retain the original
H.264 stream. Other renderers offer **Preview deblocking (CPU)**, off by
default. [Desktop filter measurements](research/gpu.md#adaptive-desktop-deblocking-2026-12-11)

The TV uses its installed sender. To test a local build, [deploy it with
`--gpu`](#updating-the-tv). See [results and limits](../tools/diagnostics/gpu-mpeg2/README.md#quality-and-speed-update).

See [recording H.264 for analysis](testing.md#recording-h264-for-analysis) for saving
the video received by the desktop.

For **1080p30 - H.264 (TV software x264)**, open **Settings** and enable
**RIFE frame generation (2×)**. It uses the PC's Vulkan GPU and adds
about 33 ms of video delay. Audio latency is independent in this
prototype. **Stream diagnostics** reports generated FPS and skipped
midpoints. If inference misses a deadline, the preview continues with
the original pictures.

If the option is missing, run `tools/dev/desktop.sh image` and then
`tools/dev/desktop.sh build` to pick up the Vulkan-enabled ncnn
dependency. The build places the RIFE v4.6 model beside the executable.

Runtime output goes to `tv-stream-desktop.log`, with separate logs for
HDMI labels and panel commands.

## Experimental direct GPU input

The desktop requests Auto. The helper and worker reject `direct=1` with
Auto or UI in `apps/paired/ui_capture.go`. Direct DMA-BUF experiments
require an HDMI-only request (`--source hdmi`), matching capture and GPU
binaries and a compatible TV. [Historical measurements](research/gpu.md#direct-gpu-input)
