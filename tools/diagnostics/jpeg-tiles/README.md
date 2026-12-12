# Cached Huffman JPEG and conditional-replenishment tiles

This directory holds two bandwidth and quality changes to the 1080p60
shared-memory MJPEG path, plus the tools used to measure them.

## Cached Huffman tables

[jpeg-encoder.h](jpeg-encoder.h) encodes raw 4:2:0 planes through the
libjpeg API. Every so often (`TVSTREAM_HUFFMAN_REFRESH` encodes per
worker, default 120) it runs an optimized two-pass encode and keeps the
resulting tables. It gives every symbol a baseline encoder can emit a
code, then reuses those tables at default-Huffman speed. Each JPEG still
carries its own DQT and DHT segments, so receivers need no change.

The shared sender now uses this for fixed and adaptive quality. Set
`TVSTREAM_STANDARD_HUFFMAN=1` to restore the Annex K tables for an A/B
test. The optimized mode (`JPEG_OPT=1`) is unchanged. The sender also
raises its UDP send buffer with `SO_SNDBUFFORCE`, because the B5 caps
`SO_SNDBUF` at `net.core.wmem_max`, which is 212,992 bytes.

Four saved HDMI frames (`scene-a/b/c`, `pgo-hdmi`), encoded on the B5
with the AArch64 Clang 23 library, one thread, 20 repeats:

| Q50 coding | Mean bytes | Mean encode | Slowest encode |
| --- | ---: | ---: | ---: |
| Annex K Huffman (previous sender) | 59,656 | 14.19 ms | 21.33 ms |
| Cached Huffman | 42,593 | 14.75 ms | 35.41 ms |
| Optimized every frame | 42,131 | 27.16 ms | 36.87 ms |

The slowest cached encode is the periodic optimized refresh. The
decoded pixels are identical to the Annex K coding at the same quality.
On the host, a PSNR, SSIM and VMAF sweep over Q30–Q90 gave a BD-rate of
−22 to −25% for cached tables. N. Robidoux's quantization table
(mozjpeg's default) was within ±2% of Annex K, so the sender keeps
Annex K tables.

## TVT1 tile updates

[tile-codec.h](tile-codec.h) splits the frame into 64x64 tiles. Each
tile is compared with the pixels last sent for it, using mean luma
difference and peak difference in any plane. The encoder then sends:

- changed tiles at the base quality, split across parallel atlases;
- tiles still for `refine_after` frames once more at the refine quality,
  fewer when much of the frame is moving;
- a few tiles per update in rotation, so a lost update repairs itself.

Tiles are packed into atlas images aligned to 16x16 MCUs and encoded as
ordinary baseline JPEGs. [tile-decoder.h](tile-decoder.h) decodes raw
planes without upsampling and overwrites only the listed tiles of a
persistent I420 frame. The container layout is documented at the top of
`tile-codec.h`. The 12-byte UDP fragment header is unchanged.

[tile-sender.c](tile-sender.c) is shared JPEG mode 3
(`--codec mjpeg-tiles`, `JPEG_OPT=3`). Updates depend on earlier ones, so
frames are processed in order. Each frame's atlases are encoded in
parallel by the workers and the ring thread. A dedicated thread sends
finished updates with blocking sends. When the link is the bottleneck,
the capture ring drops whole frames instead of UDP dropping packets. The
desktop client decodes TVT1 updates itself and keeps the GStreamer path
for plain JPEG. Environment overrides on the TV are
`TVSTREAM_TILE_SIZE`, `_REFINE_Q`, `_REFINE_CHROMA_Q`, `_CHROMA_Q`,
`_REFINE_AFTER`, `_REFINE_PER_FRAME`, `_REFRESH_PER_FRAME`, `_SAD`
(1/16 levels), `_MAX` and `_PARTS`.

Host results on the 12-frame synthetic moving pattern at Q50, refine
Q85:

| Run | Mean bytes | Changed tiles / 510 |
| --- | ---: | ---: |
| Whole frame, Annex K Huffman | 59,921 | — |
| Whole frame, cached Huffman | 42,380 | — |
| Tiles, every frame new | 34,995 | 138 |
| Tiles, each frame held for 8 | 10,521 | 17 |

Held frames gained 1.5–3 dB luma PSNR from refinement. A loopback run of
the threaded sender at 60 fps delivered all 120 updates.

### B5 results

A 90-frame `ring-record` clip of a game menu on HDMI 2 (30 fps content
on a 60 Hz signal, mostly static with an animated character) gave these
host-side results. Scores are luma, against the captured NV12:

| Q50 mode | Mean bytes | Mbps at 60 fps | PSNR | VMAF |
| --- | ---: | ---: | ---: | ---: |
| Whole frame, Annex K Huffman | 138,692 | 66.6 | 38.21 dB | 91.97 |
| Whole frame, cached Huffman | 126,811 | 60.9 | 38.21 dB | 91.97 |
| Tiles, refine Q85 | 10,380 | 5.0 | 41.42 dB | 95.53 |

Cached Huffman saved 8.6% on this detailed scene, against 29% on the
simpler saved frames. The first tile update is a full Q50 frame
(129,002 bytes). The AArch64 bench on the B5 classified the first 30
frames identically to the host build.

Live 10–15 s headless runs at Q50, video only, three workers:

| Mode | Complete fps | UDP payload | Mean / p95 update | Callback or submit to UDP |
| --- | ---: | ---: | ---: | ---: |
| Whole frame, cached Huffman | 59.27 | 66.48 Mbps | 138,661 / 174,798 B | 21.2 ms |
| Tiles | 59.57–59.63 | 35.6–36.1 Mbps | 73,851–74,912 / 174,735–180,401 B | 12.3 ms |

Both runs had zero UDP send errors, using an 8 MB forced send buffer.
During the tile runs the game scene was moving. Updates alternated
between about 500 changed tiles and none, because each 30 fps game
frame is shown twice. Tile planning took 7.4–8.0 ms per frame live,
including the chroma split and copies from shared memory; atlas encoding
took 4.2–4.5 ms. Logs are under `build/4k30-test/jpeg-shared.UGHKGX` and
`jpeg-shared.x8LMgq`.

### Adaptive tiles and latency

Shared JPEG mode 4 (`--codec mjpeg-tiles-adaptive`, the client's
recommended format) treats the quality as a ceiling for changed tiles.
The sender keeps a 0.5 s time-weighted average of the update payload
rate. Every 250 ms it lowers quality by 6 when the average exceeds 1.3x
the target (60 Mbps in the paired worker). It
lowers it by 3 when the average exceeds the target, or when an update
outlasted `TVSTREAM_TILE_BURST_MS` (12 ms) on the wire or waited more
than 2 ms for the sender. It raises quality by 1 after each second
below 0.75x the target. The floor is Q30. Refined still tiles keep
their quality.

Latency at high quality comes from wire time and queueing. A
full-screen Q90 update is about 360 KB, which takes 33 ms at the 92 Mbps
pacing rate. The sender used to encode each capture while up to two
earlier updates waited to send. It now skips a capture when more data
remains to send than one plan-and-encode takes; `busy_skips` counts
these. That way the encoded frame is the newest one. Set
`TVSTREAM_TILE_QUEUE=1` to restore queueing.

[tile-replay.c](tile-replay.c) replays an NV12 clip through the
threaded sender on the PC. These runs used the menu clip with a
continuous horizontal scroll, so every tile changed every 60 Hz frame:

| Mode | Scheduling | Mean update | Delivered fps | Submit to sent |
| --- | --- | ---: | ---: | ---: |
| Fixed Q90 | Queue | 360 KB | — (320 send failures) | 98.9 ms |
| Fixed Q90 | Skip when busy | 361 KB | 25.5 | 46.8 ms |
| Adaptive, Q90 ceiling, 60 Mbps | Queue | 116 KB at Q31 | 60 | 24.0 ms |
| Adaptive, Q90 ceiling, 60 Mbps | Skip when busy | 135 KB at Q42 | 54.8 | 19.3 ms |

Full-screen motion at Q90 is limited by the 100 Mbps port. The B5
kernel has the `r8152` USB Ethernet driver built in, which supports
RTL8153 gigabit adapters. A USB link has not been tested.

### Client deblocking

[deblock.h](deblock.h) is an H.264-style edge filter applied to 8x8 block
edges after decoding. It filters only when the step across an edge is
below alpha and both sides are locally flat (below beta). It clips the
correction to tc, so text and outlines are left alone. The thresholds
scale with the quantizer step, the mean of the DC, (0,1) and (1,0)
entries of the JPEG's own DQT table. The tile decoder keeps a step map
per 16x16 area, so tiles encoded at different qualities get their own
strength. Whole-frame JPEGs use the steps parsed from their header. The
client filters only the displayed copy; the composed tile frame stays
unfiltered. Deblocking is on by default.

The strength was swept on the first 30 frames of the menu clip at
Q30-Q65, with cached Huffman. BD-rate is against no deblocking:

| Variant (alpha/beta/tc per step x16) | PSNR | SSIM | VMAF |
| --- | ---: | ---: | ---: |
| Light 16/4/2 (default) | -3.1% | -6.4% | -0.1% |
| Mid 24/6/4 | -3.3% | -5.5% | +1.4% |
| Strong 32/8/6 | -2.6% | -3.7% | +3.3% |

Visually, light deblocking removed most 8-pixel edges in flat dark areas
of a Q40 frame. It kept more texture than the mid setting. It cannot
restore detail that quantization removed. A 1080p frame takes 3.3 ms at a
Q90-like step and 5.7 ms at Q30-Q50 steps on one core of the PC (Alder
Lake, GCC -O2).

## Tools

```sh
./tools/diagnostics/jpeg-tiles/build-arm64.sh          # jpeg-bench and ring-record for the TV
tools/dev/desktop.sh exec gcc -O2 -o build/jpeg-tiles/jpeg-bench-host \
  tools/diagnostics/jpeg-tiles/jpeg-bench.c -ljpeg
tools/dev/desktop.sh exec python3 tools/diagnostics/jpeg-tiles/rd-sweep.py \
  build/jpeg-tiles/jpeg-bench-host frames.i420 \
  --config "std=--q {q}" --config "cached=--q {q} --huffman cached"
```

`jpeg-bench --mode tiles` runs the tile codec serially and reports the
critical path as planning plus the slowest atlas. `--recon` writes the
decoded frames. `ring-record` takes the jpeg-shared sender's place
through `JPEG_SHARED_BINARY`. It writes `JPEG_Q` consecutive NV12 frames
from the capture ring to `/tmp/ring-record.nv12` on the TV, at 3.1 MB
per frame.

## Offline motion, quality allocation, and atlas codec experiments

These switches are available in `jpeg-bench --mode tiles`:

- `--motion` estimates one translation per picture over an even-pixel
  ±32 range. A tile uses a shifted copy only if both the raw comparison
  and a sampled check against the previous decoded pixels pass. The
  benchmark reconstructs the copy locally and accounts for an
  eight-byte motion record plus two bytes per tile index. See the
  experimental live sender below for the full wrapper and recovery
  behavior.
- `--aq N` adds N quality points to tiles with sparse strong edges or
  dark flat areas and removes half that amount from the remaining
  tiles when both groups exist. `--budget-bytes N` estimates room for
  optional still-tile refinements after reserving bytes for changed and
  periodic refresh tiles. It uses recent coded bytes per tile. Large
  mandatory updates can exceed this target.
- `--webp-method N` encodes the existing atlas planes directly with
  native libwebp. The optional `--webp-threads` enables the encoder's
  internal threads. `--jxl-effort N` runs libjxl on the same atlases
  using a limited-range BT.709 YUV-to-RGB round trip. Both retain
  libjpeg's tile selection, refinement and refresh schedule. The
  alternate decoders compose their output in the benchmark.

The standard build needs libjpeg. Build the optional paths with
`-DTVSTREAM_WEBP_BENCH` and/or `-DTVSTREAM_JXL_BENCH` and link the
corresponding development libraries. The atlas run used libwebp 1.6.0
and libjxl 0.11.2.

```sh
cc -O3 -Wall -Wextra -Werror -DTVSTREAM_WEBP_BENCH -DTVSTREAM_JXL_BENCH \
  tools/diagnostics/jpeg-tiles/jpeg-bench.c \
  $(pkg-config --cflags --libs libjpeg libwebp libjxl) -o build/jpeg-bench
build/jpeg-bench --mode tiles --format nv12 --huffman cached \
  --q 44 --motion --frames 90 --recon build/motion.i420 build/jpeg-tiles/clip-pan.nv12
```

### Reconstruction quality and update size

Each run used 90 frames at 1920×1080 on an i7-12700K. The overlay clip
copies a stationary 544×160 rectangle from the first picture onto the
same region of the synthetic pan. Rates are payload projections at
60 fps, excluding IP, UDP and Ethernet overhead. The table reports
the mean of per-picture VMAF.

| Clip and mode | Mbps | P95 update (bytes) | Peak update (bytes) | VMAF |
| --- | ---: | ---: | ---: | ---: |
| Pan, libjpeg Q44 | 57.41 | 119,906 | 120,029 | 97.53 |
| Pan, libjpeg Q44 with shifted copies | 23.45 | 111,432 | 118,709 | 97.59 |
| Pan, libjpeg Q48 with shifted copies | 24.30 | 117,877 | 125,526 | 98.20 |
| Pan, libjpeg Q38 with quality groups | 57.43 | 120,232 | 120,617 | 97.10 |
| Pan, WebP method 0 with threads | 57.62 | 121,402 | 122,090 | 96.29 |
| Pan, WebP method 2 with threads | 56.01 | 117,552 | 118,110 | 97.62 |
| Pan, JPEG XL effort 2 | 55.17 | 115,340 | 115,651 | 95.54 |
| Pan with overlay, libjpeg Q44 | 56.03 | 117,971 | 118,709 | 97.31 |
| Pan with overlay, libjpeg Q44 with shifted copies | 24.42 | 107,948 | 118,709 | 97.53 |
| Bunny, libjpeg Q82 | 46.41 | 338,319 | 360,726 | 96.76 |
| Bunny, WebP method 2 with threads | 47.03 | 363,638 | 395,680 | 95.36 |
| Bunny, JPEG XL effort 2 | 46.08 | 343,235 | 369,964 | 95.52 |

Shifted copies selected about 331 tiles per picture on the pan at Q44,
309 with the overlay, and zero on the Bunny excerpt. The reported
desktop estimate for planning plus the slowest atlas rose from 2.63 ms
to 5.00 ms on the pan. This estimate comes from sequential atlas
measurements and omits receiver processing, transport, and display.

On the pan, WebP method 2 raised mean luma PSNR from 37.72 to 40.27 dB.
The same desktop estimate was 16.18 ms with method 2 versus 9.48 ms
with method 0 and 2.75 ms with libjpeg in that run. Internal threading
gave identical bytes at method 0 and changed the estimate from 9.72
to 9.48 ms. JPEG XL effort 2 measured 16.22 ms on the pan. These times
do not measure parallel atlas wall time or B5 throughput.

A separate whole-frame test encoded the same 4:2:0 pan with FFmpeg
SpeedHQ at Q12. It averaged 54.81 Mbps, peaked at 114,419 bytes and
scored 90.89 VMAF. This tests the SpeedHQ codec through FFmpeg.
The earlier [JPEG XS atlas results](../jpeg-xs/README.md) used the
same planner with the libjpeg byte budget supplied for each atlas.

Logs and reconstructions are in `build/jpeg-motion-eval/`. All modes
above ran offline. The regular JPEG decoder and sender build need only
libjpeg.

## Experimental live shifted copies

Set `JPEG_TILE_MOTION=1` on a rebuilt sender and desktop receiver. The
option applies to the fixed and adaptive tiled JPEG profiles.
[Build and launch](../../../docs/research/jpeg-replay.md)

The TV applies its own queued updates through the same decoder used by
the desktop. A TVM1 message wraps a TVT1 update with a 16-byte header and
two bytes per copied tile. Fields are big-endian.

| Offset | Field |
| ---: | --- |
| 0 | ASCII `TVM1` |
| 4 | Previous update sequence, u32 |
| 8 | Horizontal and vertical source offsets plus 32, two u16 values |
| 12 | Copied tile count, u16 |
| 14 | Reserved, u16 zero |
| 16 | Copied destination tile indexes, one u16 each, followed by the TVT1 update |

All copies read from the same prior picture. A full refresh contains
every tile and establishes a new reference. The sender schedules a full
refresh at startup, about once per second and after a local send failure.
The receiver requires contiguous updates between full refreshes. If it
loses a reference, it keeps the last picture available to the renderer
until a full refresh decodes successfully. Shifted tiles bypass the
display filter's JPEG-grid deblocking until they are replaced.

On desktop UDP loopback, the existing control sent 180 updates over
three seconds. The motion mode sent and decoded 179 with 58,893 shifted
tiles. Captured payload fell from 21.91 MB to 8.68 MB across those runs.
An injected loss of update 4 suppressed dependent updates until refresh
61. These loopback results exclude the B5 and display.

### B5 shared-ring replay

The physical B5 replayed the first 30 frames of the saved synthetic
1080p pan as a loop. A ring producer offered 360 pictures at 60 Hz.
Both cases used the same ARM64 build, three worker threads plus the
calling thread, Q44 ceiling and a 50 Mbps adaptive target. The
receiver measured compressed payload from the first through the
last datagram. Every transmitted update arrived complete and decoded.

| Adaptive mode | Decoded updates | Receive fps | Payload Mbps | Mean / p95 update (bytes) | Mean submit to sent |
| --- | ---: | ---: | ---: | ---: | ---: |
| Original tiles | 344 | 57.64 | 49.77 | 107,611 / 122,453 | 26.70 ms |
| Shifted copies | 204 | 33.91 | 20.33 | 74,578 / 122,625 | 35.61 ms |

The control ended at Q35. Shifted copies stayed at Q44 and reused
46,746 tiles. Its mean sender times were 14.96 ms for planning,
4.67 ms for encode, 9.87 ms for local reference reconstruction and
6.02 ms to send. Its compute stages exceeded the 16.67 ms capture
period before transmission. The wire rate also reflects the lower
number of completed pictures.

The first shifted-copy run delivered 160 updates at 26.64 fps.
Reusing tile comparison results and testing straight horizontal and
vertical shifts before the broad search raised that to 204 updates at
33.91 fps in the repeat. The Q44 desktop reconstruction and update
sizes matched byte for byte across that optimization on the saved
90-frame pan. The original control varied between repeats.

Logs are in `build/jpeg-motion-eval/b5-initial-*.log` and
`build/jpeg-motion-eval/b5-jpeg-*.log`. This test replaces the HDMI
source with the ring producer and ends at desktop decode.
