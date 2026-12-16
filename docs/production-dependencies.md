# Production dependency map

`tools/tv-build/Makefile` traces source to build output. `tools/dev/tv-package.sh`
stages the TV runtime, and `tools/tv-build/verify.py` checks its package
paths, metadata and ELF ABIs. `tools/release/build-site.py` stages the static
site from `apps/paired/web/` and the site-specific service worker and icon.

| Shipped part | Source and build inputs |
| --- | --- |
| TV launcher and service metadata | `apps/tv/webos-app/`, icon source in `apps/tv/assets/` |
| ARM64 controller and worker, Linux helper | `apps/paired/`, tagged roles, pinned Go modules, patched quic-go, embedded browser files where used |
| ARM32 capture service and 1440p module | `apps/tv/capture/`, SDK, shared-ring and capture sources under `tools/diagnostics/x264-shared/`, firmware capture and Vulkan interfaces |
| ARM32 GPU H.264 | `tools/diagnostics/gpu-mpeg2/build-gpu.sh` with `TV_SENDER_ONLY=1`, Vulkan shaders, SDK and shared capture headers |
| ARM64 JPEG and 1440p JPEG | `tools/diagnostics/jpeg-shared/main.c`, `direct-mjpeg/direct-mjpeg.c`, `jpeg-tiles/tile-sender.c`, libjpeg-turbo and shared ring/audio headers |
| ARM64 software H.264 and 1440p variant | `tools/diagnostics/x264-shared/encoder.c`, FFmpeg and libx264 |
| ARM64 HTJ2K | JPEG sender sources and `tools/diagnostics/htj2k/sender.cpp`, OpenHTJ2K and libjpeg-turbo |
| ARM64 PCM sender | `apps/tv/audio/`, shared with the JPEG sender for PCM sampler and packet format |
| TV report tools | `apps/tv/probe/`; report assets are staged into the launcher package |
| Browser JPEG decoder | `apps/paired/wasm/tiles.c`, native tile decoder and deblock headers in `tools/diagnostics/jpeg-tiles/`, libjpeg-turbo |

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
