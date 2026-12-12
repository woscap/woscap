# yah264 on the LG B5

[yah264](https://github.com/terranvigil/yah264) is a GPL-2.0-or-later
H.264 encoder with NEON kernels. Its published speed comparisons with
x264 were run on Apple M-series and AWS Graviton cores. This test ran it
on the B5's Cortex-A73.

`build-arm64.sh` cross-compiles the CLI statically in Debian Trixie
(GCC 14, Meson 1.7) from a checkout in `build/yah264/src`. The tested
revision was `e362456af606aa0c4ed29c5a70e39a61a3001d00` (version 0.3.0). GCC 12 could not compile its
dot-product kernels. The A73 has no dot-product unit, and the binary
reported `cpu features: neon`.

Both encoders read the same 45 raw 1080p I420 frames from tmpfs on the
TV: the menu clip with a slow pan. Settings were zerolatency, 4 threads,
a 20 Mbps target with a 2.5 Mbit VBV and a 30-frame keyframe interval.
x264 ran through the TV's existing ARM64 FFmpeg (`libx264`). Wall time
includes reading the input.

| Encoder and settings | Wall time | Encoded fps | Output bytes |
| --- | ---: | ---: | ---: |
| x264 ultrafast, deblock and CABAC | 1.41 s | 31.9 | 3,576,324 (MPEG-TS) |
| x264 superfast | 1.89 s | 23.8 | 3,687,996 (MPEG-TS) |
| yah264 ultrafast, CABAC | 8.03 s | 5.6 | 3,781,109 |
| yah264 ultrafast (CAVLC) | 13.54 s | 3.3 | 3,448,759 |
| yah264 superfast | 14.74 s | 3.1 | 3,187,536 |

yah264 was 6 to 10 times slower than x264 on this CPU, far below the 30
fps a live 1080p30 stream needs. Quality was not compared. The x264
shared sender remains the software H.264 path.
