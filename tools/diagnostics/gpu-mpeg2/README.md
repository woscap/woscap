# H.264 encoding on the TV's GPU

`gpu-shared` is the live 1080p60 sender behind the client's **TV GPU** mode. See
[the sender](#live-1080p60-sender) and its [latest results](#quality-and-speed-update).
The sections before those are the earlier offline timing tests, with MPEG-2 (8x8)
and H.264-style (4x4) blocks, that led to it.

- `build-cpu.sh` builds `cpu-bench` (FFmpeg's encoder with `neon-quant.h`) and
  `cpu-bench-c` (unpatched). Their output was byte-identical on both clips at
  q 2, 5 and 12.
- `build-gpu.sh` builds `gpu-bench` (stage timings), `gpu-h264` (offline encoder),
  `gpu-shared` (live sender) and the ring tools for the TV and the PC. It needs Vulkan headers in `build/gpu-mpeg2/include` or `VULKAN_HEADERS`.

`gpu-bench` makes no bitstream. Its bitrate is a rough estimate, and its q is
not on the same scale as the CPU test's q.

## B5 results, 2026-12-09

1920x1080, TV idle, no capture running. GPU runs use 60 frames, CPU runs 240.

| GPU stage (Bunny, ms) | Image reference, p50 / p95 | Linear reference, p50 / p95 |
|---|---:|---:|
| Pyramid | 0.5 / 0.6 | 0.5 / 0.5 |
| Motion search | 14.2 / 15.4 | 6.3 / 7.2 |
| Luma transform and reconstruction | 20.1 / 20.7 | 14.2 / 14.7 |
| Chroma transform and reconstruction | 9.3 / 9.9 | 6.2 / 7.0 |
| Total | 44.2 / 46.4 | 27.5 / 28.1 |

- Both columns sample the input from a `dma_buf`. Copying it to an image
  instead took 6.6 ms. The test allocates that buffer itself; importing the
  real capture buffer is untested.
- Motion search without half-pel took 3.5 / 3.8 ms, but raised the estimated
  Bunny bitrate from 19.3 to 26.9 Mbps.
- A smaller coarse search was not faster.

| CPU encode, q=5 (ms) | C, p50 / p95 | NEON quantizer, p50 / p95 |
|---|---:|---:|
| Bunny, 1 thread | 44.6 / 49.9 | 36.9 / 41.7 |
| Bunny, 4 threads | 18.8 / 25.2 | 16.6 / 22.0 |
| Pan, 1 thread | 30.4 / 34.2 | 27.6 / 31.5 |
| Pan, 4 threads | 14.9 / 19.6 | 14.2 / 18.2 |

CPU values are the mean of two runs. Bitrate was 18.6 Mbps on Bunny and 5.1 on
the pan.

## Why the GPU was slow

Second session on 2026-12-09, after a reboot and with the panel off. The same
shader ran about 15% faster than above, so compare only within this table.
Linear reference, Bunny, 60 frames:

| Transform shader | Motion p50 | Luma p50 | Chroma p50 | Total p50 / p95 |
|---|---:|---:|---:|---:|
| Keep the prediction in registers (`--work 31`) | 5.6 | 11.3 | 5.3 | 22.7 / 23.1 |
| Fetch the prediction twice (`--work 63`, now the default) | 5.5 | 8.1 | 4.0 | 18.1 / 18.4 |
| Also write levels directly (`--work 127`) | 5.6 | 9.2 | 4.6 | 19.9 / 20.5 |
| Also skip provably empty blocks (`--work 191`) | 5.5 | 9.0 | 3.6 | 18.5 / 18.9 |

The last two rows each add one change to `--work 63`. All four gave the same
estimated bitrate and coded-block share. Fetching twice is more work but faster,
which points to register pressure; the driver does not report register use.

`--probe` measured 25 G/s FP32 FMA (about 780 MHz at the reported 32 per clock),
32 G/s FP16 FMA, 3.2 G/s bilinear samples and 0.5 G/s R8 image stores. Image
stores therefore cost about 4 ms per 1080p luma plane, which the linear
reference avoids.

One intermediate version of `encode.comp` was correct on the PC but coded 97.8%
of blocks on the TV, as if prediction were missing. The cause was not found, so
check output on the TV after every shader change.

## What the GPU supports

`gpu-caps.c` queries the B5 driver without submitting GPU work. Other facts are
from Arm's [GPU datasheet](https://documentation-service.arm.com/static/620e22c90ca305732a3a5dd0),
[G57 counter guide](https://documentation-service.arm.com/static/6892182446f4553a689083de) and
[best practices guide](https://documentation-service.arm.com/static/67a62b17091bfc3e0a947695).

- AFBC works for R8, R8G8, RGBA8 and NV12 images that are sampled or rendered
  to. The driver offers no AFBC layout for storage images, and the alias flag
  also disables it. Every reference image in the 8x8 tests had one or the other,
  so none used AFBC. AFRC is not supported.
- Arm recommends fragment shaders for simple image processing: tile write-back
  runs in parallel with the shader, and AFBC and transaction elimination work.
  The 8x8 tests are compute only; see the 4x4 section for fragment results.
- Above 32 registers, the thread limit drops from 1024 to 512. The maximum is 64.
- Compute shared memory is ordinary RAM behind the load/store cache.
- 8-bit dot products are accelerated. These shaders do not use them.

## 4x4 transform: compute, fragment and AFBC

`block4.glsl` does H.264's 4x4 integer transform, quantization (QP 24) and
reconstruction, with bilinear half-pel prediction. Same session, panel on,
shared input, 60 frames, p50 in ms:

| Bunny | Motion | Levels, luma + chroma | Rebuild, luma + chroma | Total p50 / p95 |
|---|---:|---:|---:|---:|
| 8x8 compute (`dct8 --linear`) | 6.2 | 8.9 + 4.4 | included | 20.0 / 20.4 |
| **4x4 compute (`compute4`)** | 6.1 | 2.4 + 1.2 | included | **10.1 / 10.5** |
| 4x4 fragment, AFBC off | 12.9 | 1.7 + 0.9 | 7.8 + 1.8 | 25.8 / 27.8 |
| 4x4 fragment, AFBC on | 58.8 | 1.7 + 0.9 | 7.8 + 1.8 | 71.8 / 76.4 |

- On the pan, `compute4` took 10.2 / 10.8 ms. Over 240 Bunny frames it took
  10.1 / 10.5 ms, with a maximum of 10.8.
- Fragment and compute 4x4 gave the same luma PSNR and estimated bitrate. The
  driver confirmed whether compression was on.
- Motion search reads the reference at scattered positions. A linear reference
  was fastest, and AFBC made the search over four times slower than the
  uncompressed render target.
- Against 8x8, 4x4 measured 0.6 dB higher luma PSNR for about 10% (Bunny) and 2%
  (pan) more estimated bitrate, at similar quantizer steps.

## Offline H.264 encoder

`gpu-h264` writes a standard Constrained Baseline stream. The GPU does motion
search, H.264 half-pel prediction, transforms and reconstruction (`h264.glsl`).
CPU threads write CAVLC (`cavlc.h`) while the GPU works on the next picture.

The stream starts with a flat grey IDR picture of about 8 KB, kept as a long-term
reference. Macroblocks without a motion match predict from it, so no block
depends on its neighbours' pixels. There is no deblocking, and QP is fixed.

`verify-h264.sh` checks that FFmpeg decodes a stream to exactly the GPU's
reference pictures. It passed for 30 pictures each of Bunny, pan and a
scene-cut clip encoded on the B5, and for 216 pictures on the PC at QP 23-29.

B5, QP 24, three CPU threads, frames delivered at 60 fps, panel on, no capture
or network. ms, p50 / p95:

| | Bunny (300 frames) | Pan (300) | Cut every 4 frames (240) |
|---|---:|---:|---:|
| GPU motion search | 6.4 / 6.8 | 7.4 / 8.3 | |
| GPU total | 12.1 / 12.6 | 12.6 / 13.9 | 11.0 / 18.7 |
| CPU entropy coding | 6.3 / 9.0 | 4.0 / 5.7 | 4.6 / 20.3 |
| Frame arrival to coded | 21.4 / 25.6 | 18.8 / 21.2 | 20.3 / 34.9 |
| Frames over 1 ms late to start | 7 | 13 | 23 |
| Bitrate | 27.0 Mbps | 19.1 Mbps | 57.8 Mbps |

- Unpaced, Bunny ran at 81 fps with three CPU threads and 74 fps with one.
- The CPU must read GPU output through cached memory. Entropy coding took 44 ms
  from the driver's uncached type.
- A picture without motion matches (the first, or a scene cut) was 440-700 KB.
- PC comparison with x264 ultrafast (VMAF): Bunny 24.8 Mbps (92.7) against 31.1
  (91.8); pan 15.9 (98.3) against 1.6 (97.2).

## Live 1080p60 sender

The measurements, rate control limits and loss recovery in this section describe
the first live version. [Later changes](#quality-and-speed-update)

`gpu-shared` takes frames from the shared capture ring and sends framed UDP. It
accepts the same arguments as `x264-shared`, so `../x264-shared/run.sh` starts it
through `X264_SHARED_BINARY`. In the desktop client, select **1080p60 - H.264 (TV
GPU, experimental)**. `H264_GPU_PARAMS` sets encoder options (`qp=24`, `refresh=2`,
`half=1`, separated by colons); the client uses `half=0:qp=14`.

Live HDMI capture of a racing game, 40 Mbps target, three CPU threads, no audio,
30 seconds each after the search change below. Values are typical one-second
medians. Capture to sent ends when the last packet is handed to the kernel.

| | First version | Half-pixel motion | Whole-pixel motion |
| --- | ---: | ---: | ---: |
| Frames per second | 53.1 (20 s) | 59.65 | 59.62 |
| GPU per frame | 18-20 ms | 12.7 ms | 9.2 ms |
| CPU entropy coding | 6 ms | 6.5 ms | 5.8 ms |
| Capture to sent | 55 ms | 29 ms | 25 ms |

The first version's GPU time came from the content, not from capture: a replay of
the same footage with capture off took 20 ms. Its motion search ran one invocation
per macroblock and stopped early on easy blocks, which the earlier clips were full
of. `search.comp` splits each macroblock over 16 invocations and adds their costs
with subgroup operations. On recorded gameplay that cut the search from 11.7 to
5.8 ms. Reducing the work inside the old layout made it slower, which suggests it
was spilling registers. `coarse.comp` shares one search among four macroblocks and
covers +/-48 pixels.

- **Latency cap** (`latency=N`, off by default; at 20 ms the user found it too soft; `gpu-shared` only): also raises QP so
  that CPU entropy coding plus the paced send of each picture fit in N ms. See
  [latency measurements](../../../docs/research/gpu.md#gpu-sender-latency-cap-2026-12-11).
- **Rate control** raises QP from 24 to at most 42 as output runs ahead of the
  target. It reacts after the fact, so a scene cut can still send a 300-400 KB
  picture (25-40 ms on the wire). Search penalties scale with QP; with fixed ones,
  coarser pictures used more bits.
- **Loss recovery** codes one macroblock row per picture without motion. In an
  offline test with one picture removed, output matched again 71 pictures later;
  a full recovery can take up to two passes, about 2.3 seconds. Losing both
  copies of the opening grey picture needs a restart.
- **Half-pixel motion** made under 0.15 dB difference on the two gameplay clips
  at equal bitrate. It saves bits on slow film content (Bunny at QP 24: 25 versus
  33 Mbps).
- **Deblocking** is off in the stream, and the client's JPEG filter does not apply
  to it.

`ring-record` saves 60 raw captures as a test clip and `ring-replay` feeds a clip
to a sender in place of capture.

### Early slice delivery

The desktop advertises [slice support](../../../docs/protocol.md#gpu-h264-slice-delivery)
by default. Launch with `TVSTREAM_H264_SLICES=0` for whole pictures.
The worker sets `H264_GPU_SLICES=true` on gpu-shared when requested.
Use the same variable for standalone ring replay. Older binaries ignore it.
Run the reassembly checks with the command at the top of `test-slices.cpp`.

### Live picture quality follow-up

The desktop user reported a sweeping color change and visible blocks in the
40 Mbps whole-pixel mode, with smoother motion than software x264. The sender
log confirms `refresh=1` and `half=0`, about 59.5 fps during motion, and no
reported sender failures in that session.

An offline A/B encoded and decoded the same 120 pictures from each of two
saved gameplay clips on the desktop GPU, both with a 40 Mbps target and
whole-pixel motion. With rolling refresh on, the moving 16-pixel-high band had
about 29–31% lower mean absolute luma error and 14–18% lower mean absolute
chroma error than the rest of the picture. With refresh off, the corresponding
rows tracked the rest of the frame. Whole-frame luma and chroma PSNR changed
by less than 0.2 dB in both clips. The local difference supports the rolling
refresh as the cause of the sweep. It still needs a visual check in the live
desktop stream. Logs are in `build/gpu-mpeg2/quality-followup`.

To isolate the sweep, keep the same source and bitrate and select **1080p60 -
H.264 (TV GPU, experimental)** after launching the client with:

```sh
H264_GPU_PARAMS=half=0:refresh=0 tools/dev/desktop.sh run-paired
```

This turns off rolling error recovery for the comparison. The stream may need
a restart if packet loss leaves corruption. The encoder also emits unfiltered
block boundaries. In-loop deblocking would require filtering the encoder's
GPU reconstruction and signaling the same filter to the decoder.

With refresh off, the user reported less sweeping and continued visible
compression artifacts comparable to MJPEG. An offline comparison used the
first 60 source pictures from the same two gameplay clips and scored pictures
11–60. GPU H.264 emitted 36.4–36.9 Mbps of payload at 60 Hz. Whole-frame MJPEG
with cached Huffman tables and preview deblocking emitted 36.3–37.5 Mbps.

| Clip | GPU H.264 luma PSNR | GPU H.264 with preview deblocking | MJPEG with preview deblocking |
| --- | ---: | ---: | ---: |
| 1 | 37.26 dB | 37.77 dB | 39.34 dB |
| 2 | 36.09 dB | 36.59 dB | 40.57 dB |

In the GPU mode, **Settings → Preview deblocking** enables the desktop filter
on the displayed copy. It is off on launch so users can compare both settings.
The filter reduced error in luma pixel steps across 16-pixel boundaries by
36–37% on these clips. The existing filter and an I420 copy took about
5.2 ms per picture on the desktop benchmark. Display fps with the filter
enabled has yet to be measured. Logs are in `build/gpu-mpeg2/quality-followup`.

The user also reported that artifacts intensified during a camera pan and
cleared up after stopping. A 40 Mbps desktop replay held the first picture
of the second gameplay clip, played its 60 source pictures, then held the
last picture. With rolling refresh off, mean QP went from 24 while held to
27.6 during movement, then returned to 24. Luma PSNR was 37.25 dB during
movement and 39.33 dB after the final hold settled. On the two unmodified
gameplay clips, switching from whole-pixel to half-pixel search at the same
rate target improved luma PSNR by only 0.01 and 0.11 dB.

## Desktop picture quality

[Adaptive preview deblocking](../../../docs/research/gpu.md#adaptive-desktop-deblocking-2026-12-11)
runs before desktop scaling and leaves H.264 reference pictures untouched.
The linked research includes the CPU comparison and the offscreen GPU test.

## Quality and speed update

At equal bitrate the first live version was 3-6 dB (luma PSNR) behind x264 with
the client's ultrafast tools on the two gameplay clips. It is now about 1 dB
behind (0.9-1.5 dB at QP 24-32). Changes, all decoded exactly by FFmpeg:

- `smooth.comp` lets each macroblock try its neighbours' vectors and counts the
  bits a vector costs.
- Scattered +/-1 levels are dropped, with x264's scoring.
- Intra16x16 prediction (vertical, horizontal, DC) replaces most grey macroblocks.
  Intra macroblocks depend on their left and top neighbours, so they run in eight
  interleaved passes; one macroblock in eight cannot use it.
- Recovery runs on request (`refresh=2`, the default). The client sends back the
  sequence number when it detects a lost picture and the sender refreshes once
  from top to bottom, which takes 68 pictures. This removes the constant sweep.

Arithmetic, not only texture reads, limits these shaders. Using float vectors
without clamping, one logarithm for the bit cost, no indexed arrays and subgroup
shuffles for the DC transform cut the GPU total from 24 to 15.2 ms (p95 15.7) on
the second clip, including dropping one of two smoothing passes (0-0.3 dB).

Live gameplay, 25 s, 40 Mbps target, whole-pixel motion: 59.71 fps with no skipped
captures in any one-second report, GPU about 15 ms with peaks of 16-18 ms, capture
to sent about 30-34 ms during motion. The user called the picture definitely better,
but still behind software x264 and closer to MJPEG.

The next build removed the barrier between
luma and chroma, which gave no measurable speedup. It also adds an automatic
`saving` level that makes `smooth.comp` cheaper while the GPU average is above
15.3 ms. Level 1 costs about 0.1 dB and level 2 about 0.3 dB. GPU total on the B5,
40 Mbps, whole-pixel motion, 90 pictures, p50 / p95 ms:

| Clip | Level 0 | Level 1 | Level 2 |
| --- | ---: | ---: | ---: |
| Game 1 | 14.3 / 14.7 | 14.0 / 14.5 | 13.4 / 13.8 |
| Game 2 | 15.2 / 15.6 | 14.6 / 15.2 | 14.0 / 14.4 |

Output from the TV decoded exactly for 30 pictures of each clip at levels 0 and 2
with `qp=14`. A 30-second live run held 59.7 fps on a nearly still screen (5 Mbps),
with 10.5 ms of GPU time and 15.4 ms from capture to sent.

`GPU_BUILD_DIR` builds into another directory so the sender
the client uses stays unchanged.

### Lower QP limit

Rate control never went below QP 24, so calmer scenes left bitrate unused. The
same build accepts `qp` down to 12; the paired worker defaults to 14. Levels are stored in 8
bits, so the shaders limit larger ones to 127 and the next picture corrects the
error. PC, 40 Mbps target, whole-pixel motion, average Mbps / luma PSNR / VMAF; all
output decoded exactly:

| Clip | `qp=24` | `qp=18` | `qp=14` |
| --- | ---: | ---: | ---: |
| Game 1 | 35.4 / 40.8 / 96.2 | 38.9 / 41.6 / 97.4 | 39.6 / 41.7 / 97.5 |
| Game 2 | 36.5 / 40.9 / 97.0 | 39.1 / 41.2 / 97.4 | 40.0 / 41.2 / 97.4 |
| Bunny | 27.1 / 38.4 / 92.0 | 35.4 / 40.1 / 93.7 | 36.9 / 40.2 / 93.8 |
| Pan | 6.0 / 41.3 / 99.1 | 8.5 / 45.7 / 99.9 | 15.5 / 48.7 / 99.9 |
| Scene cuts | 24.5 / 39.4 / 91.0 | 34.8 / 41.2 / 93.6 | 38.0 / 42.5 / 95.0 |

The largest scene-cut picture grew from 413 KB to 640 KB (`qp=18`) and 736 KB
(`qp=14`), about 64 ms on the wire at the 92 Mbps pacing rate.

A rate control that predicted QP from each picture's size was tried and removed. It
did not help the game clips, and scene cuts fell from 91.0 to 78.0 VMAF.

### 30 fps games

In Fire Emblem at 40 Mbps with `qp=14`, the user saw less than 60 fps. The sender
averaged about 60 and skipped almost nothing, but during motion the gaps between
pictures were uneven: medians of 3-20 ms and p95 of 35-43 ms.

Encoding each picture of the game clips twice, as a 30 fps game would arrive, and
modelling the send times gave the same pattern at `qp=14`: median 12-13 ms, p95
37-38 ms, with pictures alternating between about 142 and 24 KB. The original 60 fps
clips had a p95 of 20-22 ms at `qp=14` and 23-25 ms at `qp=24`.

The client kept only the newest decoded picture, so it could drop one of two that
arrived close together. It now keeps two for framed H.264. **Changed pictures** in
Stream diagnostics counts pictures whose sampled luma differs by at least 0.5 on
average from the previous one. `tv-stream-client.log` records the same counts.

In a second session with the client set to 60 Mbps, 160 moving seconds averaged 58.0
complete, 57.4 shown and 29.8 changed pictures per second, which confirms 30 fps
content. The sender averaged 58.3 fps over 212 s and skipped 281 captures.

### Texture flicker

The user saw blocky wall textures and flicker through the paired server, which ran
`qp=24`. PC replay of the game clips as 30 fps content, scored on macroblocks with a
luma standard deviation of 1-6. Jumping blocks are those where a pixel moves by more
than 6 although the source picture is a repeat. Ranges cover both clips.

| | Mbps | Low-contrast PSNR | Jumping blocks |
| --- | ---: | ---: | ---: |
| x264 ultrafast, 40 Mbps target | 36-37 | 45.4-45.5 | 0.7-0.8% |
| `qp=24`, 40 Mbps target | 20-21 | 42.7-43.1 | 5.5-8.0% |
| `qp=14`, 40 Mbps target | 37-38 | 45.2-45.4 | 2.1-3.2% |
| `qp=14`, `s2.bits=6`, 40 Mbps target | 37-38 | 45.5-45.6 | 0.7-0.8% |
| x264 ultrafast, 60 Mbps target | 54-55 | 47.1-47.2 | 0.1-0.2% |
| `qp=14`, 60 Mbps target | 55 | 46.9-47.0 | 0.5-0.8% |
| `qp=14`, `s2.bits=6`, 60 Mbps target | 55 | 47.0-47.3 | 0.1-0.3% |

`s2.bits` is the price of a motion vector in `smooth.comp`. At 1, vectors moved by a
pixel to match coding noise. At 60 fps the change is within 0.15 dB. Output decoded
exactly on the PC at `saving` 0 and 2. On the B5 it streamed live and FFmpeg decoded the
result without errors. At 40 Mbps and 60 fps, block
edges are still stronger than x264's on the first game clip (1.47 against 1.32 times
the error inside blocks). The scripts are `tex.py` and `flick2.py` in `build/gpu-dev`.

### Fast pans

The user reported blocky walls, and about 50 fps during rapid pans, in direct mode.

**Blocks.** The coarse search reached 48 pixels. A fast pan in a 30 fps game moves
further per new picture, so matching failed and QP rose. `wide.comp` now searches
+/-224 by +/-96 pixels at 1/16 size, and `coarse.comp` looks around its result and around
zero. `coarse.comp` and `search.comp` charge distance from the vector they start at; charging it
from zero penalized long vectors. PC, 40 Mbps target, `qp=14`, game pictures slid
sideways at 30 new pictures per second (luma PSNR / edge error ratio):

| Average pixels per picture | Before | After | x264 ultrafast |
| --- | ---: | ---: | ---: |
| 15-30 | 46.3-47.3 / 1.08-1.16 | 47.0-47.9 / 1.06-1.13 | 46.7-48.1 / 1.03-1.08 |
| 60 | 42.4-42.5 / 1.33-1.44 | 47.5-47.6 / 1.09-1.14 | 47.3-47.7 / 1.05-1.07 |
| 105 | 42.4-44.1 / 1.34-1.53 | 48.3-49.0 / 1.12-1.14 | 48.8-49.9 / 1.05-1.06 |

Speed varies by about two thirds around these averages. Recorded clips changed by
-0.16 to +0.25 dB, so blocks in slower scenes remain. On
the B5 the 60-pixel pan's GPU p95 fell from 18.1 to 15.4 ms. FFmpeg decoded B5 and PC output exactly
at `saving` 0 and 2.

**Frame rate.** Direct input had two slots, each held from capture until its picture was
coded. LG switches buffers every 16.1 ms, so a picture over about 32 ms cost a capture. There are
now three slots. B5, direct mode, real capture program with a fake LG library
playing clips at 16.1 ms, 15 s, two runs, no audio or relay:

| 933 captures offered | Lost before | Lost after |
| --- | ---: | ---: |
| 60-pixel pan | 101, 108 (55 fps) | 4, 8 |
| Gameplay at three times the speed | 46, 63 (58-59 fps) | 0, 0 |

Through the shared ring, old and new senders both held 59.5-59.7 fps on these clips.
These results are not from live play. Scripts are in `build/gpu-motion`: `pan.py`, `real.py`,
`tv.sh`, `replay.sh` and `direct.sh`.

## Other picture sizes

The size is fixed at build time. `TV_WIDTH` and `TV_HEIGHT` (default 1920x1080) go to
`picture-size.h` for the C code, and `build-gpu.sh` passes the matching defines to the
shaders. The size must be a multiple of 64 wide and 8 high. Build other sizes into their
own `GPU_BUILD_DIR` so the live sender stays unchanged. At 1080p the shaders and
`gpu-shared` are byte-identical to the build before this change. `gpu-bench` and its
older shaders (`motion`, `encode`, `block4`) remain 1080p only.

The build also sizes the shared ring for gpu-shared, ring-record and ring-replay.
Build the capture producer with matching TVSTREAM_RING_WIDTH and
TVSTREAM_RING_HEIGHT. At 30 fps the sender now uses 30.6/28.6 ms busy/easy
thresholds for motion search. Offline, --fps sets this budget when specified,
otherwise --rate-fps does. Recheck B5 timing with these thresholds.

Before the threshold change, at 1440p30 the B5 averaged 22.1 ms of GPU time and 11.9 ms of CAVLC per picture, at
30.0 fps. `tv-1440p.sh` measures this, and `record-1440p.sh` saves raw 1440p captures.
[Results](../../../docs/research/1440p.md#gpu-h264-at-1440p30)

## Other Mali GPUs

The shaders assume 16-wide subgroups (Valhall). `malioc-targets.sh` and
`malioc-estimate.py` compare the live shaders' cost on other Mali GPUs.
[Results and the Bifrost problem](../../../docs/research/gpu.md#portability-to-other-mali-gpus-2026-12-12),
[which LG TVs have which GPU](../../../docs/research/lg-tv-gpus.md).

## Conclusion

Splitting H.264 between GPU and CPU sustains live 1080p60 on this TV, which
software x264 did not. Picture quality is still behind x264. Still open: smaller
scene cuts, longer sessions and a new side-by-side comparison with the JPEG modes.
[B5 measurements](../../../docs/research/gpu.md)
