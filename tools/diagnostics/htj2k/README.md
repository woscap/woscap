# OpenHTJ2K feasibility benchmark

## Experimental desktop mode

Build the B5 sender with `tools/diagnostics/htj2k/build-arm64.sh` from
the repo root. It uses the prebuilt libjpeg-turbo archive from the
shared JPEG setup and writes `build/4k30-test/build/htj2k-shared`.
[Package the rebuilt sender](../../../docs/development.md#install-a-full-ipk)
and choose **1080p60 target - HTJ2K (experimental)** in the paired client.
The B5 synthetic trial below reached 16.16 fps.

The sender reads NV12 from the B5 capture ring, encodes full-frame
flat-weighted 9/7 HTJ2K, and sends the same 12-byte fragmented UDP
protocol used by framed JPEG. The selected wire budget is enforced
per picture at a nominal 60 Hz, including IP, UDP, framing and
Ethernet overhead. If a picture is too large the sender drops it
and lowers the quantizer quality for subsequent pictures. A separate
pacing thread keeps at most one pending picture. The desktop decodes
directly into I420 and uses the normal preview path.

### 60 fps trial

Desktop UDP loopback with the sender and the application's Receiver
delivered all 180 distinct frames from a generated 1080p60 sequence,
with zero incomplete pictures or decoder failures.

On the physical B5, injecting 360 synthetic frames at 60 fps into
the capture ring produced 97 encoded and received pictures at
16.16 fps. There were no UDP failures and every sent picture was
decoded. With four workers, encode took 62 ms median and 66 ms p95.
The sender was configured for a 50 Mbps wire budget. No picture
exceeded that budget in this trial. Live capture attempts on HDMI 2
with VSync enabled and on the current input with VSync disabled both
captured zero video frames. The HDMI 2 attempt also started PCM.

## Offline benchmark

This offline benchmark encodes 1920×1080 NV12 as independent full-frame
HTJ2K codestreams. It uses OpenHTJ2K's line-based API, irreversible
9/7 DWT, and native 4:2:0 components. Encode timing includes expanding
the NV12 rows, splitting chroma, encoding, and writing the codestream
to memory. File I/O and the round-trip decode are outside the timer.
The optional reconstruction output is raw NV12.

Build against [OpenHTJ2K](https://github.com/osamu620/OpenHTJ2K) revision
`e60aa56d564d0c934289a51bea7d1bc4ec2bbc04`. From the repo root, put that
checkout in `build/htj2k/OpenHTJ2K`, then run the following in
`localhost/lg-tv-stream-codec-benchmark:latest` with the repo mounted.

```sh
d=build/htj2k
cmake -S "$d/OpenHTJ2K" -B "$d/aarch64" \
  -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=aarch64 \
  -DCMAKE_CXX_COMPILER=aarch64-linux-gnu-g++ -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_SHARED_LIBS=OFF -DOPENHTJ2K_BUILD_APPS=OFF \
  -DOPENHTJ2K_BUILD_TESTS=OFF -DCMAKE_DISABLE_FIND_PACKAGE_TIFF=ON \
  -DENABLE_ARM_NEON=ON
cmake --build "$d/aarch64" -j6
src=$d/OpenHTJ2K/source/core
aarch64-linux-gnu-g++ -O3 -std=c++17 -mcpu=cortex-a73 -static -pthread \
  -I"$src/interface" -I"$src/common" tools/diagnostics/htj2k/benchmark.cpp \
  "$d/aarch64/libopenhtj2k.a" -o "$d/htj2k-bench"
```

Use `htj2k-bench INPUT.nv12 QUALITY WORKERS FRAMES [RECON.nv12]`.
The reported rate projects the compressed payload to 60 fps and
excludes network headers. For a desktop build, use native CMake and
`g++ -pthread`, omitting the cross flags and `-static`. The JPEG
control is `jpeg-bench --format nv12 --mode tiles --huffman cached`
from [jpeg-tiles](../jpeg-tiles/README.md).

## First offline comparison

Both encoders replayed the same source frames in the desktop container.
Bunny uses 90 frames at 00:15–00:18. The synthetic pan uses the first
18 frames of the circularly shifted menu clip. The JPEG control uses
cached Huffman tables with the existing tile planner at fixed quality.

| Clip | Encoder | Payload Mbps at 60 fps | PSNR (dB) | Peak frame/update (bytes) |
| --- | --- | ---: | ---: | ---: |
| Big Buck Bunny | Full-frame HTJ2K Q30 | 18.95 | 39.50 | 88,666 |
| Big Buck Bunny | Tiled JPEG Q28 | 18.85 | 40.39 | 137,448 |
| Synthetic pan | Full-frame HTJ2K Q58 | 48.29 | 38.10 | 100,852 |
| Synthetic pan | Tiled JPEG Q35 | 48.78 | 37.74 | 101,882 |

HTJ2K's desktop four-worker p95 was 5.08 ms on the Bunny run and
5.98 ms on the pan run. The ARM NEON build completed a two-frame
encode and decode under QEMU. The B5's SSH address returned
`No route to host` on two attempts, so there are no TV timings.
These clips do not establish unique 1080p60 delivery or the wire rate.
A tile-atlas HTJ2K replacement would retain changed-tile reuse and
requires its own benchmark.

## Bunny comparison near the 50 Mbps budget

The same 90 frames were encoded at higher quality to target roughly
47 Mbps of payload at 60 fps, leaving room for packet overhead in the
50 Mbps wire budget. The viewing files use the source's 30 fps cadence.

| Encoder | Payload Mbps at 60 fps | PSNR (dB) | Peak frame/update (bytes) |
| --- | ---: | ---: | ---: |
| Full-frame HTJ2K Q80 | 46.79 | 44.46 | 220,317 |
| Tiled JPEG Q82 | 46.41 | 46.12 | 360,726 |

These are fixed-quality offline encodes. At the current 92 Mbps
pacing rate the largest updates take about 19 and 31 ms respectively,
before packet overhead. The average rates therefore do not establish
smooth 60 fps delivery or a hard frame-size cap.

## Ringing experiments

Use `--weights visual|flat|mannos|daly` to choose 9/7 quantization
weights. This allocates precision across frequency bands throughout
the image. It does not select individual edges or tiles. Use
`--step53 STEP` for the shorter, irreversible 5/3 transform. That mode
uses a Part 2 kernel marker and its step overrides the Qfactor argument.

`edge-check.cpp` measures mean absolute luma error on locally smooth
pixels near a high-contrast source edge. It uses the source for scoring
only. An optional output runs a one-frame luma filter on the decoder's
pixels, damping small local extrema near strong edges. The metric can
detect some halo errors but also includes other reconstruction errors;
it does not count visible rings.

| Bunny variant | Payload Mbps at 60 fps | PSNR (dB) | Edge-side luma MAE |
| --- | ---: | ---: | ---: |
| 9/7 default Q80 | 46.79 | 44.46 | 1.946 |
| 9/7 flat Q68 | 47.08 | 45.41 | 1.721 |
| 9/7 Mannos Q80 | 47.16 | 44.59 | 1.925 |
| 9/7 Daly Q87 | 46.74 | 44.04 | 2.079 |
| 5/3 step 0.0306 | 46.77 | 44.74 | 1.567 |
| 9/7 default Q80, filtered | 46.79 | 44.49 | 1.704 |
| 9/7 flat Q81 | 60.01 | 47.06 | 1.388 |

All rows use the same 90 source frames and decode on the desktop.
The higher-rate flat sample peaks at 303,491 bytes, about 26.4 ms at
92 Mbps before packet overhead. Its average payload rate therefore
does not establish a suitable short-term budget for live 60 fps use.

The Bunny excerpts derive from [Big Buck Bunny](https://peach.blender.org/about/),
© 2008 Blender Foundation, CC BY 3.0. The 1080p30 test copy came from
[Renesas test media](https://github.com/renesas-rz/media/tree/main/Big_Buck_Bunny).
