# GPU H.264 on the B5

These tests used different builds and scenes. Compare rows within a trial.
Capture-to-send timings exclude network transit, decoding and presentation.
See the [sender implementation and benchmarks](../../tools/diagnostics/gpu-mpeg2/README.md).

## Portability to other Mali GPUs, 2026-12-12

Other LG TVs use other processors, and LG does not publish their GPUs.
Two things decide whether the encoder works on them.

**The shaders assume 16-wide subgroups.** `search.comp`, `smooth.comp` and
`h264.glsl` run 16-invocation workgroups and treat them as one subgroup:
`subgroupAdd` sums motion costs over 16 invocations, and `hadamard()` in
`h264.glsl` uses `subgroupShuffleXor` up to distance 8 for the 4x4 DC
transform. Valhall and later report a subgroup size of 16. Bifrost reports 4
(G31, G51, G71, G72) or 8 (G52, G76). There, the sums and the transform are
wrong without any error: bad motion vectors, and a stream that does not decode
to the encoder's reconstruction. Nothing checks the size today; only
`gpu-caps` prints it. Planned fixes, in order:
1. At startup, require `subgroupSize` of at least 16 and the subgroup
   arithmetic, shuffle and clustered operations, `shaderFloat16` and
   `shaderInt16`. Otherwise exit with the reason, so the TV offers another
   format ([tv-capabilities.md](../tv-capabilities.md)).
2. A shared-memory variant of those reductions for smaller subgroups, chosen
   at startup, or `VK_EXT_subgroup_size_control` where the driver has it.
   Shared memory is ordinary RAM on Mali, so this costs time on Bifrost.

**Which TVs have which GPU:** [lg-tv-gpus.md](lg-tv-gpus.md). The 2022-25 C
series has a Mali-G52 MP3 (Bifrost, subgroup 8), the B4 and B5 a G57 MC1, the
G4 (and probably the G5) a G510, and many 2025-26 LCD sets PowerVR.

**Cost on other GPUs (static estimate).** `malioc-targets.sh` in
`tools/diagnostics/gpu-mpeg2` compiles the live shaders (1080p, the live
specialization values with `half=0`, `smooth2` only) and runs the Mali Offline
Compiler (r51p0 backend; G310 uses r56p1) for each GPU. For the G57 it
reproduces the earlier reports exactly. `malioc-estimate.py` scales the B5's
measured stage times by each shader's bound cycles (the largest of
arithmetic, load/store and texture) against the G57. Arm normalizes these
cycles to one shader core of each GPU.

| GPU | Generation | ms per 1080p picture, one core at 796.5 MHz | vs G57 |
| --- | --- | ---: | ---: |
| G31 | Bifrost | 37.6 | 2.79x |
| G51 | Bifrost | 25.2 | 1.86x |
| G72 | Bifrost | 26.4 | 1.96x |
| G52, G76 | Bifrost | 14.9 | 1.10x |
| **G57**, G68, G77, G78 | Valhall | **13.5** (B5, measured) | 1.00x |
| G310 | Valhall | 17.3 | 1.28x |
| G510 | Valhall | 12.0 | 0.89x |
| G610, G710 | Valhall | 9.7 | 0.72x |
| G615, G620, G720 | Valhall / 5th gen | 8.6 | 0.64x |

- Divide by the number of shader cores and scale by the clock for a real
  part: a G52 MC2 near 800 MHz would be about 7.5 ms. The 1080p60 budget is
  16.7 ms.
- No shader spills to the stack on any target. The same four (`smooth2`,
  `h264-luma`, `h264-chroma`, `h264-intra`) use more than 32 registers and
  run at half occupancy everywhere, as on the B5.
- The model ignores memory bandwidth (Realtek limits the B5's GPU bandwidth),
  drivers, the CPU's CAVLC and the Bifrost fallback's extra cost. Treat it as
  a ranking, and time real parts on hardware.
- There is no Mali emulator. For correctness on small subgroups, run the
  encoder under lavapipe or SwiftShader with a small subgroup size. For real
  Bifrost hardware, an RK3566 board (Mali-G52) is a cheap stand-in.

## Adaptive desktop deblocking, 2026-12-11

The GPU H.264 encoder disables in-loop deblocking. The desktop now filters
the preview after SDL's YUV-to-RGB conversion and before scaling. This
keeps the TV encoder, its reference frames, network traffic, recordings
and other clients unchanged. The browser would need its own presentation
filter to get the same effect.

The [fragment shader](../../apps/desktop/shaders/deblock.frag) samples
both sides of 8-pixel boundaries in the source image. It gives more weight
to 16-pixel macroblock boundaries. It reduces the correction on textured
areas and strong color transitions, leaves linear ramps alone and limits
the total adjustment to five 8-bit levels per channel. It uses only the
current picture. No temporal averaging or motion detection is involved.

**Offscreen desktop results.** RX 6750 XT, SDL 3.4.20, Vulkan, 1080p clips,
40 Mbps target, QP floor 14, whole-pixel search, saving level 0. Both
reference and decoded pictures went through the same SDL color conversion.
PSNR uses luma computed from rendered RGB with BT.709 weights. Edge error
is the mean absolute difference between the rendered and source horizontal
gradients across vertical 16-pixel boundaries. Negative changes mean less
error. This measures one kind of blocking, not all visible artifacts.

| Clip | Frames | PSNR off | PSNR on | Edge error change |
| --- | ---: | ---: | ---: | ---: |
| game1 | 60 | 40.106 dB | 40.293 dB | −25.7% |
| game2 | 60 | 39.872 dB | 40.103 dB | −28.1% |
| pan | 30 | 43.345 dB | 43.473 dB | −12.6% |
| cuts | 24 | 39.619 dB | 39.792 dB | −16.4% |

After 240 warm-up draws, four batches of 120 offscreen draws per clip
(off, on, on, off) averaged 0.037–0.043 ms/frame for conversion alone and
0.098–0.108 ms/frame with filtering. The test reuses the last input texture
and waits for GPU idle after each batch. These are throughput measurements.
They exclude texture upload, readback, scaling, window presentation, network
and decode. Live display latency and subjective quality still need testing.

A separate offscreen smoke test toggled the filter and reused cached frames
with linear, bicubic, FSR, bicubic anti-ringing and NIS. Synthetic flat fields
with a sharp grid-aligned split or a weak off-grid split were unchanged.

### Earlier quality trials

These trials used decoded Y samples directly, so compare their numbers
within this table. The previous CPU preview filter used a fixed JPEG
strength of 28. On the gameplay clips it reduced edge error by 31–35%,
but it lost 0.43 dB on the pan. It took about 4.5–4.9 ms/frame including
a frame copy. A weaker strength of 14 helped the pan but removed less
blocking in gameplay.

| Clip | Unfiltered Y PSNR | CPU step 14 | CPU step 28 | Half-pixel search, unfiltered |
| --- | ---: | ---: | ---: | ---: |
| game1 | 41.56 | 41.73 | 41.90 | 41.88 |
| game2 | 41.32 | 41.53 | 41.73 | 41.55 |
| pan | 44.59 | 44.69 | 44.16 | 44.47 |
| cuts | 40.90 | 41.05 | 40.86 | 41.11 |

All encoder trials used the same 40 Mbps target. Actual gameplay rates
were 40.91/39.60 Mbps at baseline and 40.22/39.09 with half-pixel search.
Half-pixel search improved gameplay but increased GPU time and hurt the
pan. Testing one sample instead of two for half-pixel search showed no
consistent benefit. Raising s2.bits to 9 or s2.intra_bits to 24 gave no
consistent gain. Disabling decimation increased bitrate on every clip.
The encoder settings remain unchanged.

### Reproduce the desktop shader check

Run from the repository root in the desktop build environment with Vulkan
access. Set B to the desktop build with the generated deblock_spirv.hpp
and G to a matching 1080p encoder build. The test expects two 1080p I420
files with the same frame order. Remove the initial grey IDR from the
decoded stream. Repeat with game2, pan and cuts.

```sh
B=build/desktop-container
G=build/gpu-slices
D=$(mktemp -d)
c=game1
src=build/gpu-mpeg2/$c.nv12
n=$(( $(stat -c%s "$src") / 3110400 ))
"$G/gpu-h264-host" "$src" "$G/spv" --copy --frames "$n" --mbps 40 --qp 14 \
  --search half=0,saving=0 --out "$D/encoded.h264"
ffmpeg -v error -f rawvideo -pix_fmt nv12 -s 1920x1080 -i "$src" \
  -pix_fmt yuv420p -f rawvideo "$D/source.i420"
ffmpeg -v error -i "$D/encoded.h264" -vf trim=start_frame=1 -fps_mode passthrough \
  -pix_fmt yuv420p -f rawvideo "$D/decoded.i420"
c++ -O3 -std=c++17 -Iapps/desktop -I"$B" tools/diagnostics/gpu-mpeg2/test-deblock.cpp \
  apps/desktop/gpu-deblock.cpp $(pkg-config --cflags --libs sdl3) -o "$D/test-deblock"
SDL_VIDEO_DRIVER=offscreen "$D/test-deblock" "$D/source.i420" "$D/decoded.i420"
```

## Sender follow-up, 2026-12-11

Direct capture can now refill the input planes once the GPU fence signals.
The encoder still holds the output buffers through CAVLC. This gives capture
more time when CPU coding runs long. The sender also swaps completed picture
buffers with its queue and skips redundant zero scans in CAVLC. QP policy
and the default disabled latency cap are unchanged.

Desktop RX 6750 XT, staging input, game1, 40 Mbps, three threads,
`half=0:qp=14`, three seconds per size through ring-replay and localhost UDP.
FFmpeg decoded both streams without errors. The p95 ranges below are from
the two full reporting windows per run.

| Size | Sent / offered | Capture to sent p95 |
| --- | ---: | ---: |
| 1080p60 | 180 / 180 | 11.9–12.4 ms |
| 1440p30 | 90 / 90 | 23.7–24.8 ms |

Desktop CPU entropy time, mean of two 180-picture runs each in old/new/new/old
order at 1080p, QP 20, saving=0, half=0, in ms: game1 1.96 → 1.92,
game2 1.84 → 1.77, cuts 1.01 → 0.98. Separate software Vulkan checks
produced byte-identical streams for the first 30 pictures of each clip.

Repeat on B5 with direct input and 60 Mbps before judging live latency.
Compare skipped captures and p95 capture to sent during fast pans. The
desktop tests do not exercise DMA-BUF reuse.

### Overlapping CAVLC and sending

Each worker publishes its slice to the sender as soon as it finishes.
The sender paces those packets while other slices are coded. The send
interval now includes waits between slices, so it can overlap CPU time.
Use capture to sent for comparisons.

Separate desktop loopback comparison with explicit 82 Mbps pacing,
40 Mbps target, game1, three seconds per mode. Same desktop setup as
above. The two one-second windows gave these capture-to-sent times in ms.

| Input | Whole p50 | Slices p50 | Whole p95 | Slices p95 |
| --- | ---: | ---: | ---: | ---: |
| 1080p60 | 11.0 | 9.9 | 13.0–13.9 | 11.7–12.7 |
| 1440p30 | 21.1 | 19.0 | 25.8–26.6 | 23.3–24.0 |

Both modes delivered 180/180 and 90/90 pictures. After desktop slice
reassembly the H.264 files matched byte for byte at both sizes and decoded
with FFmpeg. No QUIC relay, TV capture, audio or presentation in this test.
The TV builds are under `build/gpu-slices` and `build/gpu-slices-1440`.

## GPU sender latency cap, 2026-12-11

**Problem.** At 60 Mbps, busy HDMI scenes queued pictures: the
CPU entropy stage and the paced send (82 Mbps on the 100 Mbps link) both grow with
picture size, about 12 + 13 ms for 125 KB. Live, capture_to_sent reached 46-83 ms with
skipped captures.

**Change** (`gpu-encoder.h` `latency_cap`, `gpu-shared.c`, option `latency=N`, now off by
default; the controller accepts it in `H264_GPU_PARAMS`):

- **Cap:** each picture is capped at the size that entropy coding plus sending handle in
  N ms. The cost per byte is measured: entropy from each picture, the wire from the pacer.
- **QP for the cap:** predicted from recent pictures, assuming size halves every 6 QP. The
  sender uses the higher of that QP and the bitrate controller's QP. The bitrate still
  sets quality for easier scenes.
- **Stability:** the size estimate follows harder pictures at once and easier ones slowly
  (0.8 / 0.1), and QP falls by at most 1 per picture. Without these, the first version
  had p95 105 ms and 426 KB pictures.

**B5 replay** (`build/gpu-mpeg2/game1.nv12` looped by `ring-replay`, 60 fps, 60 Mbps,
82 Mbps pacing, sent to the PC; `latency=0` behaved like `gpu-live`):

| Budget | QP | Mbps | capture_to_sent p50 / p95 |
| --- | --- | --- | --- |
| off (`gpu-live`) | 20.6 | 60 | 42 / 50-57 ms |
| 16 ms | 26.0 | 33 | 29 / 34-39 ms |
| 20 ms (rejected) | 24.3 | 40 | 34 / 41 ms |
| 24 ms | 22.5 | 45-51 | 39-44 / 45-87 ms (queues again) |

**Rejected live.** With a 20 ms budget the user found the picture pixelated and blurry,
so `gpu-live` went back on the TV. The user wants the best picture, with latency as a
hard constraint, so reduce latency without coarser quantization. Examples: send each
slice as soon as it is coded, so entropy coding and sending overlap; or speed up
entropy coding. The cap stays in the source with `latency=0` as the default, so a build
from these sources behaves like `gpu-live`.

FFmpeg decoded 722 pictures without errors for each of the off, 16 ms and
20 ms runs. The budget covers two sender stages, not total latency.

## Direct GPU input

The 0.2.6 sender passed two pairs
of DMA-BUF planes to the ARM32 capture process. Capture writes LG's NV12
planes into them, and Vulkan reads the same allocations. The ring carries
timestamps and slot ownership in this mode. A desktop-side fixture verified
descriptor passing between processes, copy of padded source rows, and that
busy slots and ring pixel storage stayed untouched. After installing 0.2.6,
the B5 logged `Capture: writing directly to GPU input buffers.` during a
live 40 Mbps session on HDMI 2. A short sample showed about 54–57 encoded
fps, with capture reporting about 60 fps and no detected changes during
copies in its latest 10-second window. This confirms the hardware path.
A matched baseline is still needed to assess performance.

A copy-only B5 benchmark used synthetic 1080p NV12 frames and real DMA-BUF
input allocations, with DMA write synchronization in both paths. A stream
was already running in the background, and the benchmark ran at low priority.
Across 40 alternated pairs per stride, median copy time was 2.24 ms for two
copies versus 1.16 ms direct at a 1920-byte stride, and 2.25 ms versus 1.11 ms
at a 2048-byte stride. The median savings within each pair were 0.95 ms and
1.07 ms. Tail timings varied under background load. This measures the copy
stage only. It excludes capture timing, slot waits, GPU execution, encoding,
network delivery, and display. Local build artifacts include
`build/gpu-direct/bench-copy.c`, `bench-copy-arm32`, and `check-direct.py`.

In a live run on the two-slot build, 1,145 of 28,149 captures found
both input slots busy. Moving to three slots reduced simulated losses
from 46–108 to 0–8 per 933 captures. Direct input requires an HDMI-only
request. [Compatibility](../development.md#experimental-direct-gpu-input)

## 1080p throughput

The Mali GPU does motion search, prediction, transforms and reconstruction.
Three CPU threads write the CAVLC bitstream while the GPU works on the next
picture, and raw pictures go out as framed UDP with no container.
[Design, measurements and history](../../tools/diagnostics/gpu-mpeg2/README.md)

| | First live version | Improved version |
| --- | --- | --- |
| Luma PSNR against x264 ultrafast at equal bitrate, two game clips | 3-6 dB behind | 0.9-1.5 dB behind |
| Live frame rate | 59.6 fps | 59.7 fps |
| GPU per picture during motion | about 9 ms | about 15 ms, peaks of 16-18 ms |
| Capture to sent during motion | about 25 ms | 30-34 ms |
| Refresh sweep | constant | only after a reported loss |

Live rows are 40 Mbps, whole-pixel motion, without audio. Each stage must
average under 16.7 ms; the GPU is the limit.

The TV reports the Switch 2 input as 3840x2160 at 60 Hz with high frame rate
off. Query it with `luna://com.webos.service.videooutput/getStatus`.

The legacy SSH path does not synchronize capture to that signal. With
`PICCAP_VSYNC=off` (its default) a thread sleeps 1/60 s, then copies whichever buffer
`libvtcapture` calls current. `PICCAP_VSYNC=on` polls about every 1 ms for a new
buffer address instead and is unmeasured. The paired server's own capture program is synced.

The version accepted before the paired server builds on the improved version with a lower QP limit
(`qp=14`) and an automatic `saving` level that trims the motion search while the
GPU averages above 15.3 ms. A 2026-12-09 Fire Emblem test used a 60 Mbps target. Over 160 moving seconds the client received
58.0 pictures per second and showed 57.4, of which 29.8 were new, so the game runs
at 30 fps there. The sender averaged 58.3 fps and skipped 281 captures in 212 s.
Capture to sent was often 50-60 ms in busy seconds. At 40 Mbps the sender held
about 60 fps with almost no skips, at about 40 ms.
[Details](../../tools/diagnostics/gpu-mpeg2/README.md#30-fps-games)

### Quality and capture update, 2026-12-09

Versions 0.2.5 and 0.2.6 were used to investigate texture flicker and drops.

- **Encoder settings.** The worker passed `half=0`, so QP never went below 24. It now
  passes the accepted `half=0:qp=14` and three threads.
- **Encoder flicker.** `s2.bits=6` (was 1) stops vectors following coding noise on still
  texture. [Measurements](../../tools/diagnostics/gpu-mpeg2/README.md#texture-flicker)
- **Relay.** The worker asks for a 4 MB receive buffer and logs its drops when a stream
  ends. Three live runs (34-44 s, 60 Mbps setting, with audio) had no relay drops and no
  incomplete pictures. The B5 had counted 1,239 UDP receive-buffer drops before the
  update; which socket lost them is unknown. The saved live streams decoded without
  errors. `tv-stream-client.log` now has
  `incomplete` and `missing` pictures per second.
- **Capture.** `tv-stream-capture` waits for LG to switch buffers, and falls back to the
  timer if that never happens. A third argument `timer` forces the timer. It logs fps,
  late pictures, copy time and `changed_during_copy` (possible tearing) every 10 s.

| B5 capture | Timer | Synced |
| --- | ---: | ---: |
| Capture fps | 59.6 | 59.9-60.0 |
| Frames changed during the copy | 3 in 40 s | 0 in 70 s |
| Buffers missed, modelled on a 15 s trace of switches | 28-31 | 0 |
| Average wait for the timer, same model | 8.3-8.6 ms | under 1 ms expected |

LG switches its three buffers in order every 16.1 ms and pauses one interval about
twice a second, so 32 ms gaps are normal. In the trace every Fire Emblem picture
appeared in exactly two buffers. Copying a frame takes about 1.3 ms.

In busy scenes at 60 Mbps the timer-based run averaged 55 fps, skipped
about four captures per second and took 54 ms from capture to send.
The synchronized run had too little motion for comparison.

### GPU optimization pass, 2026-12-10

- **B5 GPU (read from sysfs):** Mali-G57 **MC1**, one shader core, r0p1, kbase `r51p0`.
  No devfreq or OPP table, so the clock is fixed; LG bootcode sets 796.5 MHz, which
  matches the probe's 25 G FMA/s. GPU time is real single-core work.
- **Source changes**, in `tools/diagnostics/gpu-mpeg2` (originals in
  `build/gpu-opt/src-orig/`):
  - **Slices:** 4 → 6, to balance CAVLC on 3 threads. One constant in `gpu-encoder.h`,
    `smooth.comp` and `h264.glsl`.
  - **Barriers:** compute→compute between stages instead of ALL_COMMANDS, one
    compute→host barrier at the end.
  - **Timestamps:** stage timestamps are optional. They are off in `gpu-shared` unless
    `stamps=1`, so the log's motion, luma and chroma columns read 0. They stay on in
    `gpu-h264` unless `GPU_STAGE_TIMES=0`.
  - **Motion shaders** (`wide`, `coarse`, `search`, `smooth`):
    - `mediump` samplers (Arm: full-rate 64-bit returns)
    - two costs per word in `subgroupAdd` (half the quarter-rate CLPER steps)
    - FP16 sums in pairs

  `h264.glsl` keeps full-precision samplers because it reconstructs pixels.
- **PC checks:**
  - The barrier and timestamp change alone (4 slices) gave byte-identical streams and
    reconstructions on four clips.
  - With all changes, reconstruction PSNR moved -0.15 to +0.25 dB and bitrate +0.0 to
    +0.9% at QP 14 (`build/gpu-opt/score.py`).
  - Speed must be measured on the TV.
- **PC exact-decode check is broken:** with Mesa 26.2.7 in the dev image,
  `verify-h264.sh` fails for every build, including the accepted `build/gpu-mpeg2`.
  FFmpeg 9.0.2 and OpenH264 agree with each other, not with the GPU reconstruction. So
  the PC GPU's reconstruction is off; the stream itself decodes consistently. Verify
  exactness on the B5 until this is understood.
- **On the B5 (2026-12-10):** both builds decoded exactly with FFmpeg, 30 pictures
  each of game1, game2, pan and cuts (`build/gpu-opt/tv-exact.sh`). Offline throughput
  (`--recon` on, QP 14) for base → new:
  - game1: 46.8 → 51.5 fps
  - game2: 43.3 → 47.2 fps
  - pan: 62.0 → 61.4 fps
  - cuts: 63.1 → 65.8 fps

  Live timing is not measured yet.
- **Mali Offline Compiler** (Performance Studio 2026.5, r51p0 backend as on the TV, live
  specialization constants; results in `build/gpu-opt/malioc/`):
  - `search`: work registers 59 → 32 (full occupancy), arithmetic cycles -25 to -29%.
  - `smooth`: 64 → 55 registers, arithmetic cycles -17 to -21%.
  - Unchanged and still spilling to the stack at 64 registers: `h264-luma` (128 bytes),
    `h264-chroma` (80), `h264-intra` (64), `coarse` (20). These are the next targets.
  - `wide` and `coarse` are texture-bound; the rest are arithmetic-bound, except
    `pyramid` and `intra`, which are load/store-bound.

- **Register spills in `h264.glsl` and `coarse.comp`**
- malioc: stack 0 in luma, chroma, intra and coarse (was 128/80/64/20 bytes); coarse 64 → 32
    registers; luma arithmetic cycles -41%.
  - PC: byte-identical output to the previous build on four clips.
  - B5: FFmpeg decodes exactly on four clips.
  - B5 live-like timing (`build/gpu-motion/tv.sh`, 300 pictures, 40 Mbps, two passes each)
    against the previous build, per-stage p50 ms:
    - luma 2.30 → 1.96, chroma 1.83 → 1.40, intra 3.4 → 2.6
    - GPU total p50/p95: game1 14.5/15.5 → 13.5/13.9; game2 14.9/15.8 → 14.1/14.4
  - The faster build stays below the `saving` threshold, so it also keeps the full
    `smooth2` pass (3.6 ms) that the slower builds cut to about 3.0. That pass shows as
    slower but gives better motion (mean QP 22.6 against 22.8).
  - Alternative implementation, also clean but costlier per malioc:
    `build/gpu-opt/claude-regs.diff`.
- **No Mali emulator exists.** QEMU can run the ARM CPU code but not the GPU; use
  malioc for per-shader cost and the B5 for exactness and timing.
- **Dropped after reading Arm, Mesa and LG sources:** second queue, indirect dispatch,
  memory-type changes, single-dispatch intra wavefront.
