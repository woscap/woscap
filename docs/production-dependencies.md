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
| 32-bit controller, worker, JPEG and audio senders (`bin/arm32`) | `apps/tv/`, the JPEG sender sources and `apps/tv/audio/pcm-sender.c`, libjpeg-turbo built for ARMv7 NEON with the webOS SDK |
| ARM64 HTJ2K | JPEG sender sources and `tools/diagnostics/htj2k/sender.cpp`, OpenHTJ2K and libjpeg-turbo |
| ARM64 PCM sender | `apps/tv/audio/`, shared with the JPEG sender for PCM sampler and packet format |
| TV report tools | `apps/tv/probe/`; report assets are staged into the launcher package |
| Browser JPEG decoder | `apps/player/wasm/tiles.c`, native tile decoder and deblock headers in `tools/diagnostics/jpeg-tiles/`, libjpeg-turbo |
| Wavelet senders and browser decoder | `tools/diagnostics/pyrowave-hybrid/`, vendored PyroWave shaders, webOS SDK and WASI |

## Where versions are pinned

| Group | Pin and source of truth |
| --- | --- |
| Go runtime and modules | The [`Containerfile`](../tools/tv-build/Containerfile) pins Go 1.27.5 by archive checksum. [`go.mod`](../apps/go.mod) declares the minimum Go version and module versions, and [`go.sum`](../apps/go.sum) records checksums. [The local quic-go patch](../third_party/quic-go.md) must be reapplied and reviewed when upgrading quic-go. |
| Compilers and test tools | The `tools` stage of the [`Containerfile`](../tools/tv-build/Containerfile) pins the Debian forky base by digest and every Debian package to the 2026-12-15 snapshot: GCC 16.2 for ARM64 and x86-64, Clang and lld 23.1.7, glibc 2.43, glslang 16.6, Vulkan headers, CMake, Node 24, Python and ImageMagick. Archive checksums pin the ARM32 webOS SDK 2026.11-webos (GCC 16.2) and the wasi-sdk 35 C library and compiler builtins. |
| Native codecs and IPK packager | The `builder` stage adds FFmpeg 7.1.5, x264 0.164.3108, libjpeg-turbo 2.1.4, OpenHTJ2K at `e60aa56d564d`, and ares-cli-rs 0.7.3 by archive checksum. Clang builds libjpeg-turbo because it [encodes the live JPEG modes faster](../tools/diagnostics/jpeg-shared/README.md#gcc-16-and-clang-23-on-the-b5). GCC builds the rest. The JPEG WASM build uses the same libjpeg-turbo source. |
| Browser and shader sources | [`noble.js`](../apps/player/web/vendor/noble.js) records the bundled noble/curves and noble/hashes versions, both 2.5.0. The [credits](credits.md) record the FSR revision. The [PyroWave vendor directory](../third_party/pyrowave/README.md) records its upstream commit. Keep each bundled upstream notice with its source. |
| Browser WASM | `tv.sh wasm` rebuilds the committed `tiles.wasm` and `pyro.wasm` in the pinned image. `tv.sh test wasm` and CI fail when either differs from a fresh build. |
| TV app tests | The `browsers` stage pins Google's builds of Chromium 38, 53, 68, 79 and 87 by checksum. Its Debian buster base is held back on purpose: Chromium 53 crashes with the pango of later releases. Nothing that ships comes from it. |
| CI and browser smoke test | [Source workflows](../.github/workflows/) and [Pages workflows](https://github.com/woscap/woscap.github.io/tree/main/.github/workflows) pin Actions to commit SHAs with their release versions in comments. The source checks run in the pinned image, with only Podman from the runner. The Pages browser smoke job selects Node 24. The [Pages lockfile](https://github.com/woscap/woscap.github.io/blob/main/package-lock.json) pins Playwright, which selects the Chromium revision. |
| PC comparison tools | The on-demand `dev` stage, used by [`container.sh`](../tools/dev/container.sh) and VS Code, adds FFmpeg 7.1.5 with libvmaf 3.2.1, Mesa drivers and an ARM emulator. Nothing that ships is built there. |

Not on the pinned toolchain yet: the proprietary Mali Offline Compiler, which you install
under `build/tools/arm-ps`, and retired experiments under `tools/diagnostics/` (Jpegli,
Kvazaar, VC-2, yah264, the Rust part of `vdwt`, `gpu-mpeg2/build-cpu.sh`, the 1440p
recording scripts in `native-capture` and `gpu-mpeg2`, and `turbojpeg-quality/run.sh`).
None of them ship. Move one to `run.sh` before using its results. The vulnerability check
pins `govulncheck` but always reads the current advisory database.

## Updating the toolchain

1. Pick a recent [Debian snapshot](https://snapshot.debian.org/) and set it in the
   Containerfile, with the current `debian:forky-slim` digest. Raise the versioned GCC,
   Clang, lld and compiler-rt packages to the newest stable ones it has.
2. Update Go, the webOS SDK and the wasi-sdk archives with their checksums. Compute each
   checksum from a complete download and compare it with the publisher's where one exists.
3. Run `tv.sh wasm`, then `tv.sh test`, `test race`, `test roles`, `test wasm` and
   `test vuln`.
4. Compare `build/gpu-mpeg2/spv/` and `gpu-shared` with the previous image's output. If a
   live shader or the sender changed, follow the B5 checks in [CLAUDE.md](../CLAUDE.md).
   Time the CPU senders on the B5 as well; compilers have moved JPEG by up to 10%.
5. Build the IPK in two clean checkouts, one after `podman build --no-cache`, and compare
   the SHA-256 hashes. Update the versions above and in `licenses/tv/`.

## Reviewing updates

1. Before cutting a release, check the Actions release notes and runner
   support in both repositories. Check the Node and Go support windows. Run
   `tools/dev/go-modules.sh`, then
   `tools/tv-build/run.sh --tools --net sh -c 'cd apps && go list -mod=readonly -m -u all'`. Review upstream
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
