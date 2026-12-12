# TV UI capture probe

`halgal-probe.c` times LG's `HAL_GAL_CaptureFrameBuffer` (from `libhalgal.so.1`),
the persistent UI capture that hyperion-webos uses. It copies the composited
webOS UI into a surface that is mapped from `/dev/gfx`.

Build it with the webOS SDK and run it as root on the TV:

```sh
sdk=../tv-stream/build/sdk/arm-webos-linux-gnueabi_sdk-buildroot
"$sdk/bin/arm-webos-linux-gnueabi-gcc" -O2 -mcpu=cortex-a73 -mfloat-abi=softfp -mfpu=neon \
    -std=gnu11 tools/diagnostics/ui-capture/halgal-probe.c -ldl -o build/ui-capture/halgal-probe
# on the TV: halgal-probe WIDTH HEIGHT FRAMES [OUTPUT.argb]
```

The B5 results from 2026-12-11, with the TV idle on its clock screen, 120 captures each:

| Size | Capture p50 / p95 | Captures per second |
| --- | --- | --- |
| 1920×1080 | 8.4 / 9.3 ms | 67 |
| 1280×720 | 6.2 / 6.8 ms | 104 |
| 960×540 | 3.3 / 3.7 ms | 178 |

The surface is BGRA, and its pitch is width × 4. The image was correct. The old
`executeOneShot` path took about 175 ms per frame.

The surface memory is not CPU-cached. Reading the whole surface sequentially runs
at about 370 MB/s: 22.6 ms at 1080p, 9.4 ms at 720p and 5.3 ms at 960×540. Scattered
byte reads are about ten times slower. `tv-stream-capture ... ui-framebuffer` uses this
capture. See [B5 timings](../../../docs/research/capture.md). `convert-test.sh` checks its BGRA-to-NV12 conversion
against the scalar version under qemu-arm.
