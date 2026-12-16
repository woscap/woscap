# Research index

These results describe specific builds and inputs on the 2025 LG B5.
Replay tests omit live capture. Sender timings omit display latency.
Generated clips, local build directories and firmware extracts are generally
unavailable in a fresh checkout.

**Before running a diagnostic**, check the target in the script. Some
scripts still default to a lab TV or assume a separate prototype checkout.
In particular, check
`gpu-mpeg2/tv-1440p.sh` and `gpu-mpeg2/record-1440p.sh` before use.
Set `TV_IP` to your test TV's IPv4 address for examples using that variable.
Older SSH launchers can send unencrypted media. Use the
[paired workflow](../development.md) for normal playback.

## Hardware and capture

- [B5 media inventory](../b5-media-inventory.md) and [encoder probe](../../tools/diagnostics/hw-encoder-probe/README.md).
  Hardware H.264 tests wider than 1280 pixels have coincided with TV reboots.
  Do not repeat those tests.
- [HDMI and TV interface results](capture.md), [native capture](../../tools/diagnostics/native-capture/README.md)
  and [framebuffer probe](../../tools/diagnostics/ui-capture/README.md).
- [Transport CPU costs](transport.md) and [desktop playback measurements](playback.md).

## Encoders

| Question | Measurements and tools |
| --- | --- |
| How fast is GPU H.264? | [Latency and optimization](gpu.md), [Vulkan sender](../../tools/diagnostics/gpu-mpeg2/README.md), [PyroWave comparison](../pyrowave-benchmark.md) |
| Which LG TVs can run the GPU encoder? | [GPUs by model](lg-tv-gpus.md), [portability](gpu.md#portability-to-other-mali-gpus-2026-12-12), [format diagnostic](../tv-capabilities.md) |
| Which software path fits the CPU? | [Shared x264](../../tools/diagnostics/x264-shared/README.md), [early TCP test](../../tools/diagnostics/x264-live/README.md), [yah264](../../tools/diagnostics/yah264/README.md), [Kvazaar](../../tools/diagnostics/kvazaar-shared/README.md) |
| What limits MJPEG? | [Shared sender](../../tools/diagnostics/jpeg-shared/README.md), [in-process prototype](../../tools/diagnostics/direct-mjpeg/README.md), [frame budget](../../tools/diagnostics/direct-mjpeg/1080p60-budget.md), [TurboJPEG quality](../../tools/diagnostics/turbojpeg-quality/README.md) |
| Can we reuse unchanged regions? | [JPEG tiles](../../tools/diagnostics/jpeg-tiles/README.md), [shifted-copy replay](jpeg-replay.md), [temporal tiles](../../tools/diagnostics/temporal-tiles/README.md) |
| What could improve 1440p? | [Codec study](1440p.md), [intra comparisons](../../tools/diagnostics/intra-codecs/README.md), [HTJ2K](../../tools/diagnostics/htj2k/README.md), [JPEG XS](../../tools/diagnostics/jpeg-xs/README.md), [VC-2](../../tools/diagnostics/vc2/README.md) |

## Dated trials

- [Browser playback prototypes and measurements](browser-client-history.md)
- [Browser pairing design decisions](browser-pairing-history.md)
- [Beanjar on Bazzite](beanjar-history.md)
- [Deployment and GPU build history](handoff-history.md)
- [Initial release candidate and website evidence](initial-release-history.md)
