# Dependency inventory

`tools/tv-build/Makefile` traces source to build output. `tools/dev/tv-package.sh`
stages the TV runtime, and `tools/tv-build/verify.py` checks its package
paths, metadata and ELF ABIs. `tools/release/build-site.py` stages the static
site from `apps/player/web/` and the site-specific service worker and icon.
The release workflow attaches that site as `woscap-site.tar.gz`. The Pages
workflow stages the site from the published release tag.

| Shipped part | Source and build inputs |
| --- | --- |
| TV launcher and service metadata | `apps/tv/webos-app/`, icon source in `apps/tv/assets/` |
| ARM64 controller and worker, Linux helper | `apps/tv/control/`, `apps/tv/worker/`, and `apps/cli/`. Pinned Go modules and patched quic-go. The CLI embeds the player assets. |
| ARM32 capture service and 1440p module | `apps/tv/capture/`, SDK, shared-ring and capture sources under `tools/diagnostics/x264-shared/`, firmware capture and Vulkan interfaces |
| ARM32 GPU H.264 | `tools/diagnostics/gpu-mpeg2/build-gpu.sh` with `TV_SENDER_ONLY=1`, Vulkan shaders, SDK and shared capture headers |
| ARM64 JPEG and 1440p JPEG | `tools/diagnostics/jpeg-shared/main.c`, `direct-mjpeg/direct-mjpeg.c`, `jpeg-tiles/tile-sender.c`, libjpeg-turbo and shared ring/audio headers |
| ARM64 software H.264 and 1440p variant | `tools/diagnostics/x264-shared/encoder.c`, FFmpeg and libx264 |
| ARM64 HTJ2K | JPEG sender sources and `tools/diagnostics/htj2k/sender.cpp`, OpenHTJ2K and libjpeg-turbo |
| ARM64 PCM sender | `apps/tv/audio/`, shared with the JPEG sender for PCM sampler and packet format |
| TV report tools | `apps/tv/probe/`; report assets are staged into the launcher package |
| Browser JPEG decoder | `apps/player/wasm/tiles.c`, native tile decoder and deblock headers in `tools/diagnostics/jpeg-tiles/`, libjpeg-turbo |
| Wavelet senders and browser decoder | `tools/diagnostics/pyrowave-hybrid/`, vendored PyroWave shaders, webOS SDK and WASI |

## Where versions are pinned

| Group | Pin and source of truth |
| --- | --- |
| Go runtime and modules | [`go.mod`](../apps/go.mod) declares the minimum Go version and module versions. [`go.sum`](../apps/go.sum) records checksums. The release builder selects Go through its base image digest. [The local quic-go patch](../third_party/quic-go.md) must be reapplied and reviewed when upgrading quic-go. |
| Release container and native toolchain | [`Containerfile`](../tools/tv-build/Containerfile) pins the Go image by digest, the Debian trixie and security snapshots to 2026-12-08, and the ARM32 webOS SDK to 2026.11-webos. Debian supplies the ARM64 GCC toolchain, glibc, Vulkan headers, glslang, and x264 0.164.3108. |
| Native codecs and IPK packager | The [release container](../tools/tv-build/Containerfile) also pins FFmpeg 7.1.5, libjpeg-turbo 2.1.4, OpenHTJ2K at `e60aa56d564d`, and ares-cli-rs 0.7.3 by archive checksum. The [JPEG WASM build](../apps/player/wasm/build.sh) pins the same libjpeg-turbo archive. |
| Browser and shader sources | [`noble.js`](../apps/player/web/vendor/noble.js) records the bundled noble/curves and noble/hashes versions, both 2.5.0. The [credits](credits.md) record the FSR revision. The [PyroWave vendor directory](../third_party/pyrowave/README.md) records its upstream commit. Keep each bundled upstream notice with its source. |
| Browser WASM toolchain | The [JPEG](../apps/player/wasm/build.sh) and [Wavelet](../tools/diagnostics/pyrowave-hybrid/browser/build.sh) scripts take Clang, lld, the WASI sysroot and compiler builtins from the developer environment. These tool versions are currently unpinned. Record their exact versions when replacing the checked-in WASM files. |
| CI and browser smoke test | [Source workflows](../.github/workflows/) and [Pages workflows](https://github.com/woscap/woscap.github.io/tree/main/.github/workflows) pin Actions to commit SHAs with their release versions in comments. The Actions run on Node 24, and the host and browser smoke jobs select Node 24 for their own JavaScript tools. The [Pages lockfile](https://github.com/woscap/woscap.github.io/blob/main/package-lock.json) pins Playwright, which selects the Chromium revision. |
| Development tools | [`.devcontainer/Dockerfile`](../.devcontainer/Dockerfile) defines the Fedora development environment. Its packages come from the configured live repos. [`tv.sh`](../tools/dev/tv.sh) defines the separate Go image used for local development. |

## Reviewing updates

1. Before cutting a release, check the Actions release notes and runner
   support in both repositories. Check the Node and Go support windows and
   run `go list -mod=readonly -m -u all` from `apps` after
   `tools/dev/quic-go.sh` has staged the patched module. Review upstream
   quic-go releases separately because the local replacement hides them from
   that check.
2. Check upstream and distribution release notes for the container image,
   Debian snapshot, downloaded archives, and vendored browser and shader
   sources. Refresh the version and checksum together. Update any affected
   notices and corresponding-source references. Playwright updates also change
   the Chromium revision exercised by the Pages smoke test.
3. Run the host checks and build a clean IPK. When a change affects browser
   WASM, rebuild the affected module and run decoder parity tests. When a
   change affects native TV code, verify the resulting binaries on the B5
   and record the tested hashes in the [release checklist](release-review.md).

The controller owns the worker. The worker owns capture and senders for a
stream. Capture and encoders share the `frame-ring.h` ABI, with magic
`0x54565358`, three slots, fixed field offsets, atomic ownership and size
selected at build time. Direct GPU input additionally requires a matched
capture/sender pair for DMA-BUF ownership. Encoder packets cross loopback
UDP before the worker relays them. The [protocol](protocol.md) records codec
IDs and framing. The browser's formats are fixed, with format discovery still
[proposed](compatibility.md).

The standalone PCM sender and its shared header now live under
`apps/tv/audio/`. Additional moves should follow the package build inputs
and the experimental callers of shared headers before changing paths. Move
one dependency group at a time and verify a clean IPK build. Follow the
[GPU constraints](../CLAUDE.md) before moving or editing GPU inputs.

See [credits](credits.md) for the notice inventory and [architecture](architecture.md)
for process and trust boundaries.
