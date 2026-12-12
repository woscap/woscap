# Shared-memory Kvazaar test

Set `TV_IP` to the IPv4 address of the test TV. These commands target
the [diagnostic environment](../../../docs/research/README.md).

This diagnostic reuses the staged x264 experiment's 1080p capture service
and three-slot shared-memory ring. The raw NV12 frames stay on the TV and
do not use TCP. The ARM64 consumer copies luma and splits chroma into two
planes with NEON for Kvazaar. The FFmpeg wrapper then copies that planar
frame into Kvazaar's own picture. The helper measures the NV12 conversion
separately and sends HEVC in MPEG-TS over UDP.

Set up the staged capture service and test runner as described in the
[shared x264 diagnostic](../x264-shared/README.md). Then build and run:

```sh
git clone --depth 1 --branch v2.3.1 https://github.com/ultravideo/kvazaar.git build/kvazaar-src
./tools/diagnostics/kvazaar-shared/build-arm64.sh
./tools/diagnostics/kvazaar-shared/benchmark.sh "root@$TV_IP" 30 60
```

The test uses four threads and the ultrafast preset, with frame overlap
disabled and no reordered GOP. It requests 8 Mbps at 30 fps and 12 Mbps at
60 fps. Callback-to-UDP time excludes HDMI capture before callback entry,
network transit, client decode, and display.

An ARM64 emulation smoke test fed three synthetic NV12 ring frames.
FFprobe decoded all three from the resulting 1920x1080 HEVC transport
stream. Emulation timings do not characterize TV performance.

## Live B5 results

Both 12-second runs used the Switch on HDMI 2, with capture vsync off.
The PC decoded HEVC Main at 1920x1080 from both UDP streams.

| Capture target | Target bitrate | Captured / sent | Live encoded fps | NV12 conversion | Encoder submission | Callback to UDP |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1080p30 | 8 Mbps | 360 / 67 | 5.56 | 1.86 ms | 176.02 ms | 198.44 ms |
| 1080p60 | 12 Mbps | 714 / 69 | 5.69 | 1.84 ms | 172.88 ms | 184.66 ms |

Kvazaar reported no active SIMD strategies for encoding. The separate
NV12 conversion used explicit ARM NEON. The sender logs are in
`build/4k30-test/kvazaar-live.gb5SeM`.
