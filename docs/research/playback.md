# Codec and playback measurements

## Shifted-copy JPEG

Shifted-copy JPEG is available as an opt-in tiled sender and receiver
mode. The offline equivalent is `jpeg-bench --mode tiles --motion`.
It estimates one even-pixel translation within ±32 pixels per picture.
A tile can copy a shifted region of the prior reconstruction when
both a raw reference check and a sampled decoded-pixel check pass.
Ordinary JPEG atlases carry replacements for the other changed tiles.

At Q44 the desktop pan replay went from **57.41 to 23.45 Mbps** at a
projected 60 fps, with VMAF **97.53 to 97.59**. P95 update size fell
from 119,906 to 111,432 bytes. The pan with a stationary overlay went
from **56.03 to 24.42 Mbps**. The Bunny excerpt selected zero shifted
copies. The estimate for planning plus the slowest atlas rose from
**2.63 to 5.00 ms** on the pan. These offline results exclude transport,
presentation and the cost to maintain a decoded reference on the TV.

The two-tier JPEG quality experiment scored 97.10 VMAF at 57.43 Mbps
on the pan. Tiled WebP method 2 reached 97.62 at 56.01 Mbps, with a
16.18 ms desktop estimate for planning plus the slowest atlas.
Tiled JPEG XL effort 2 scored 95.54 at 55.17 Mbps with a 16.22 ms
estimate. Whole-frame SpeedHQ scored 90.89 at 54.81 Mbps. Earlier
JPEG XS atlases scored 84.17 at 47.45 Mbps against tiled libjpeg's
94.73 at the same rate. Use the existing adaptive tiled JPEG mode as
the control for the live trial.

The desktop receiver and ARM64 sender build passed. The live sender
reconstructs the same reference as the desktop and wraps each update with
its prior sequence. The desktop loopback decoded 179 of 179 transmitted
motion updates. When update 4 was omitted, the decoder held the previous
picture until refresh 61 and resumed. A full refresh also re-established the
reference after a sender sequence restart at the protocol layer.

The optimized B5 ring replay delivered **33.9 fps** with shifted
copies versus **57.6 fps** with the adaptive control. Shifted copies
held Q44 and averaged **20.33 Mbps**. The control dropped to Q35 and
averaged **49.77 Mbps** under the same 50 Mbps target. The shifted
sender spent **9.87 ms** per update reconstructing its reference.
Desktop decoding succeeded for every received update in both runs.
Keep shifted copies opt-in. The replay covers the B5 sender,
network and desktop decode. Live HDMI capture, display cadence and
glass-to-glass latency remain separate measurements.
[B5 replay measurements](../../tools/diagnostics/jpeg-tiles/README.md#b5-shared-ring-replay) · [Experimental launch](jpeg-replay.md)

## Software x264 at 1080p60

From the repo root, launch with the rebuilt sender and select
**1080p60 target - H.264 (TV software x264)**.

```sh
# Historical native playback command removed; use the browser player.
```

`X264_DIRECT=1` bypasses FFmpeg's x264 wrapper. Both backends send the same
raw Annex B H.264 in the project's framed UDP transport. The sender uses
a separate paced UDP thread with one access unit in flight and one pending.
When that queue fills, capture can discard older raw frames before encoding.
`X264_DIRECT=0` selects the wrapper, which resets the requested x264 VBV
override from its codec context. Use matched effective VBV sizes for timing
comparisons. On the B5, matched direct and wrapper replays showed no speedup
from bypassing the wrapper. In the client, compare **Complete H.264
pictures** (received) with **Preview** (displayed).

| B5 replay result | Throughput and latency |
| --- | --- |
| 40 Mbps target, four slice workers, synthetic pan | 35.7–36.7 fps and about 42 ms capture to UDP |
| 40 Mbps target, three slice workers, synthetic pan | 35.3 fps and about 42 ms |
| 20 Mbps target, six frame workers, 600-picture pan | 59.4 fps over the steady receive interval, 590/600 decoded, 106 ms mean capture to UDP |
| 12 Mbps target, six frame workers, 600-picture pan | 59.7 fps over the steady receive interval, 598/600 decoded, 98 ms mean capture to UDP |
| 20 Mbps target, eight frame workers, 600-picture pan | 58.3 fps over the steady receive interval, 582/600 decoded, 142 ms mean capture to UDP |

Six frame workers are the throughput option to test live if about 100 ms
of sender latency is acceptable. The 20 Mbps pan still had a 27 ms p95
interframe receive gap. The replay replaces live capture with a paced
shared-memory producer and excludes the renderer. The standard desktop
preset still uses four slice workers. [Six-worker replay settings](../../tools/diagnostics/x264-shared/README.md#b5-frame-threading-with-more-frames-in-flight)

### Next experiment on the B5

The 40 Mbps pan spends about 26–27 ms per encode call. Slice dispatch to
completion takes about 18.7 ms. The rest is largely input copy (1.8 ms),
low-resolution preparation (2.1 ms), and lookahead (3.9 ms). The last
slice spends roughly 11.2 ms on CPU and 6.4 ms off CPU. A separate trace
counted about 22 involuntary switches on the last slice and almost no
voluntary switches. The counters do not identify the tasks that ran in
those gaps. Nice `0` versus `-5` and changing to fixed unequal row bands
showed no material pan speedup. [Slice and scheduling measurements](../../tools/diagnostics/x264-shared/README.md#b5-scheduling-and-slice-timing)

Compare four unpinned slice workers, three unpinned slice workers, and
three slice workers restricted to CPUs 0–2, with the replay producer and
UDP worker assigned to CPU 3. Confirm thread affinity and priority on the
TV. If the kernel exposes scheduler tracing, identify which tasks replace
runnable slice workers. Record decoded frame count, capture-to-UDP latency,
and receive gaps on the same 40 Mbps pan and `testsrc2` replays. Record
median and p95 where available. CPU affinity alone leaves the TV's other
processes free to use those cores.

## Earlier low-latency 1080p30 H.264 work

Headless result (15 s, 20 Mbps, HDMI 2 with motion): 445/445 frames
complete, decodes cleanly (H.264 Main 1920x1080), 29.64 fps,
send_failures=0, mean 73 KB / p95 86 KB / max 129 KB per frame, first to
last fragment 6-11 ms at the PC. TV `callback_to_udp` was 37 ms (submit
26 ms) versus 18 ms for an earlier MPEG-TS run, but that run was a nearly
static scene (1.4 MB total vs 32.5 MB) and the new figure includes paced
wire time, so the two are not comparable yet. Measure both transports on
the same content before concluding.

Desktop replay of `build/x264-sweep/framed.264` fed one Annex B AU at a
time through GStreamer. Median/p95 push-to-decoded-frame time was
5.34/6.40 ms with one decode thread and 1.98/2.43 ms with four slice
threads. Both produced 445 frames and emitted the first picture on the
first AU. SPS/PPS appeared at AU 0 and every 30 AUs after that. Starting
replay at zero-based AU 20 produced its first decoded picture at AU 30.
This test measured client decoding on a saved file, before SDL upload,
upscaling or presentation. It did not establish when a late-joining
picture became artifact-free.

An isolated container loopback test exercised the desktop receiver over
UDP. It decoded 30 of 30 framed H.264 pictures, 28 of 30 MPEG-TS H.264
pictures before stream shutdown, and 30 of 30 standalone JPEG pictures.

Remuxing the same AUs into MPEG-TS for replay produced its first
decoded picture when the third PES was submitted. With
`omit_video_pes_length=0`, the first appeared on the second PES,
and only 50 of 445 PES packets carried a nonzero length. Most AUs were
too large for the 16-bit PES length. Keep framed UDP as the default.

## Upscaling and frame generation

- **MJPEG**: Start with **Bicubic (anti-ringing)** in Settings. This
  clamps Catmull–Rom overshoot to the range of the four neighboring
  source texels. It limits halos introduced by scaling. For visible
  JPEG block boundaries, compare the existing quantizer-based deblock
  before scaling, and measure the CPU cost at 60 fps. Tearing should
  be investigated in capture by comparing `PICCAP_VSYNC=on/off`.
- **H.264**: A/B a small Anime4K `Restore` plus one `Upscale_CNN_x2`
  chain against FSR 1 and anti-ringing bicubic at the same output size.
  Use animation, moving game HUD/text and natural footage. Try the
  upstream shaders in mpv `gpu-next` on a capture before integration.
  Their multi-pass hook format needs a compatible shader runner such as
  libplacebo or a port to the SDL GPU passes.
  [Anime4K shader guidance](https://github.com/bloc97/Anime4K/blob/master/md/GLSL_Instructions_Advanced.md),
  [libplacebo shader hooks](https://libplacebo.org/custom-shaders/).
- **Frame generation**: The desktop has an opt-in **RIFE frame generation
  (2×)** switch for 1080p30 H.264. RIFE v4.6 runs on the PC's Vulkan GPU
  at source resolution before upscaling. The scheduler delays original
  pictures by 33.3 ms and gives inference about 16.7 ms at a steady 30 Hz
  input. It skips late midpoints, long gaps, and likely scene cuts.
  **Stream diagnostics** reports how many generated frames make it to the
  preview. Test the mode with moving HUDs, scene cuts and fast pans, then
  compare delay and A/V sync with interpolation off. PCM uses its existing
  audio buffer, so the new picture delay can shift sync.
  [RIFE ncnn Vulkan](https://github.com/nihui/rife-ncnn-vulkan).

  On 2026-12-07, a live HDMI 2 test streamed framed H.264 at 1080p30
  and 20 Mbps to the desktop receiver and RIFE scheduler on a Radeon
  RX 6750 XT. Across two 4-second RIFE-on intervals, the scheduler
  delivered 223 original frames and skipped all 218 scheduled midpoints.
  RIFE-off intervals delivered 230 originals in eight seconds. The
  sender averaged 28.60 fps and reported seven send failures over the
  22-second capture. A saved-pair timing test on the same GPU measured
  median/p95 RIFE processing with color conversion of 66.2/71.6 ms at
  1080p, 39.5/47.4 ms at 720p, and 31.4/34.1 ms at 540p. These tests
  ran headless and excluded upscaling and presentation.

### RIFE at 1440p on the RX 6750 XT, 2026-12-15

The headless comparison held out 36 frames from two gameplay clips and one
menu pan. The 1080p replay clips were upscaled to 2560×1440 before selecting
the references and the surrounding frames. One missing frame used the
midpoint. Two consecutive missing frames used the one-third and two-thirds
positions. Both RIFE runs used the existing ncnn Vulkan v4.6 model. The
720p run downscaled both inputs and upscaled the generated RGB frame back
to 1440p with bilinear resize. The browser prototype's GLSL ran directly
in GLES on the same Radeon.

| Method | Warm median / p95 per generated frame | Pooled RGB PSNR |
|---|---:|---:|
| Hold previous | — | 23.06 dB |
| Blend | — | 24.89 dB |
| WebGL motion shader | 8.17 / 9.87 ms | 24.52 dB |
| RIFE at 1440p | 72.63 / 74.67 ms | 29.39 dB |
| RIFE at 720p | 33.81 / 37.35 ms | 29.40 dB |

RIFE timings include RGB uploads, output download and the resize passes
where applicable. The shader timing includes RGB uploads and GPU completion.
Reference comparisons and shader readback were outside the timers. The
first picture pair per clip was excluded from the timing summary.

Replaying warm timings through a single serial worker with 100 ms of extra
buffer produced zero deadline misses in 200 single-hole jobs at a 40 fps
source cadence for the shader and 720p RIFE. Full-resolution RIFE missed
199 deadlines because it took about 73 ms per job against 50 ms between
jobs. Dropping one additional source frame every fifth gap gave zero misses
out of 240 jobs for the shader and 720p RIFE and 239 for 1440p RIFE. This
simulation assumes on-time decoded inputs and excludes live decoding and
presentation. The 720p output visibly softens fine detail despite its
pooled score. Full-resolution RIFE scored 34.13 dB on the menu pan against
33.11 dB at 720p.

The harness, raw timings, device log and comparison crops selected to show
shader artifacts are in `build/rife-1440-benchmark/`.

The baseline used ncnn Vulkan in a release build with FP16 packing and
storage enabled, FP16 arithmetic disabled, and both test-time augmentation
options off. Enabling FP16 arithmetic for the same v4.6 graph measured
74.51 / 75.43 ms at 1440p and 34.73 / 37.35 ms at 720p, with pooled
29.22 and 29.39 dB RGB PSNR, respectively. The one-job-at-a-time interface
uploads both inputs, downloads the output and waits before returning.
The measurements include those costs and do not isolate GPU graph time.
Raw follow-up timings are in `build/rife-1440-benchmark/fp16/timings.csv`.

#### GPU-resident inputs and overlapping jobs

The same RX 6750 XT ran the v4.6 model continuously on two replay clips.
Each case timed 48 jobs per clip after four warm-up jobs per worker. The
resident path uploaded the input frames once and left each generated RGB
frame on the GPU. The two-worker cases used separate model instances and
allocators. For the graph-only path, the input conversion and padding
also ran before the timer, and output packing ran only for verification.
Its timing still includes CPU command recording, submission and waiting.
Untimed readbacks matched the host path byte for byte at the midpoint and
at one-third and two-thirds.

| Saturated 1440p path | Median job time | Generated frames/s |
|---|---:|---:|
| Host input and output, one worker | 55.8–56.2 ms | 17.8–17.9 |
| Resident input and output, one worker | 52.1–52.2 ms | 19.1–19.2 |
| Resident input and output, two workers | 103.4–103.6 ms | 19.3 |
| Graph only, one worker | 51.7 ms | 19.3 |
| Graph only, two workers | 102.4 ms | 19.5 |

The graph-only rows used one clip. The host path ran faster in this
continuous single-resolution test than in the earlier mixed benchmark,
which alternated between the GLES shader and both RIFE resolutions.
The matched host and resident trials saved about 4 ms by removing
transfers, and moving preprocessing and output packing outside the timer
saved another 0.24 ms in the graph-only run.

The paced test gave one generated job every 50 ms the deadline it would
have after a one-frame gap on a 60 Hz timeline with a fixed 100 ms buffer.
The resident path missed 67 of 96 deadlines with one worker and 61 of 96
with two. Adding a simultaneous job every fifth release raised that to
86 of 96 misses with two workers. At a steady 12.5 jobs/s the two-worker
path met all 96 deadlines. The paced test continued to process late work
to expose backlog and used predetermined availability times for decoded
inputs. It did not include decode, browser integration, presentation or
audio sync. Full-resolution v4.6 had enough headroom for the steady
12.5-job/s trial and fell short of the 20-job/s trial on this GPU.

The harness, per-job timings and logs are in
`build/rife-1440-benchmark/resident/`.

### Practical-RIFE in Chromium WebGPU, 2026-12-15

The local harness ran the vs-mlrt ONNX exports of Practical-RIFE v4.6,
v4.22 Lite and v4.25 Lite in headless Chromium 159 on the RX 6750 XT.
ONNX Runtime Web 1.31.1 used static shapes, WebGPU graph capture,
preallocated GPU input and output tensors, and disabled CPU execution
fallback. The shader packed the input pair at 720p or 1080p and rendered
the generated picture into a 2560×1440 canvas. Padding to the model's
alignment stayed outside the displayed image.

| Model and inference size | Saturated median | RGB PSNR | Late at 20 jobs/s | Late at 12.5 jobs/s |
|---|---:|---:|---:|---:|
| v4.6, 720p | 26.7 ms | 26.01 dB | 0/30 | 0/30 |
| v4.6, 1080p | 58.4 ms | 26.02 dB | 27/30 | 7/30 |
| v4.22 Lite, 720p | 31.0 ms | 22.61 dB | 0/30 | 0/30 |
| v4.22 Lite, 1080p | 69.5 ms | 22.62 dB | 29/30 | 8/30 |
| v4.25 Lite, 720p | 27.9 ms | 22.69 dB | 0/30 | 0/30 |
| v4.25 Lite, 1080p | 67.7 ms | 22.82 dB | 29/30 | 0/30 |

Quality covers three held-out frames from a single gameplay excerpt
upscaled from 1080p. The paced cases draw original frames in parallel with
generating frames and use a 100 ms playout buffer. The first table uses
preloaded source textures. The v4.6 1080p row came from a fresh Chromium
process after the combined run hit a bind-group error on that configuration.

The follow-up replay fed 155 complete Wavelet pictures encoded from the
1440p NV12 gameplay fixture. Chromium decoded those slices through
`pyro.wasm`, uploaded I420 planes, converted them to RGB on the GPU, and
used the most recent decoded pair for each paced RIFE job.

| Replay model | Late at 20 jobs/s | Late at 12.5 jobs/s |
|---|---:|---:|
| v4.6, 720p | 8/30 | 6/30 |
| v4.25 Lite, 1080p | 30/30 | 26/30 |

The harness measures GPU completion after canvas submission and continues
processing late jobs. It excludes WebTransport, browser compositor
presentation and audio. Replay adds both decode and GPU drawing load, and
the late jobs are evidence of deadline misses in that harness. Full
streamer-mode integration and on-screen frame pacing remain untested.
Source, raw timing JSON and logs are in `build/rife-webgpu/`.

[Practical-RIFE model list](https://github.com/hzwer/Practical-RIFE#trained-model)
· [vs-mlrt ONNX exports](https://github.com/AmusementClub/vs-mlrt/releases/tag/external-models)

### Coarse-to-fine WebGPU optical flow, 2026-12-15

The prototype estimates motion in both directions on a luma pyramid
from one-eighth scale up to full resolution. The final pass warps the
original 1440p RGB textures, checks agreement between the directions,
and uses the earlier picture where motion is unreliable. A coarse
match-error vote detects hard cuts and holds the earlier picture until
the new picture is due. The static-picture and black-to-white cut checks
passed without changing pixels.

On the RX 6750 XT in Chromium WebGPU, two standalone runs measured
4.8–5.7 ms median and 5.9–6.1 ms p95 per generated frame with preloaded
inputs. Quality on the same 36 held-out frames was 25.52 dB pooled RGB
PSNR, against 24.52 dB for the old WebGL shader and 29.40 dB for
720p RIFE. The large gain over the old shader came from the menu pan
(28.06 against 24.35 dB). The side-by-side crops still show distortion
at moving edges and cuts across letters. The standalone WebGPU timer
excludes source upload, which the earlier WebGL timer included.

Two replays with a fixed 100 ms target decoded 1440p Wavelet slices via
`pyro.wasm`, uploaded the decoded planes, converted them on the GPU,
and submitted both original and generated pictures to the canvas.
The harness kept ingesting frames with up to two interpolation jobs
pending. A steady 40→60 cadence missed 1 of 60 generated slots.
Dropping an extra source frame every fifth gap missed 14 of 72 slots,
including eight jobs skipped because queued work or a missed deadline
made the slot unavailable. Median job time was 8.6–10.0 ms, with
occasional stalls over 100 ms. The replay uses a different scheduler
from the RIFE benchmark and measures GPU completion after canvas
submission. Live delivery, compositor presentation and OBS capture
remain untested.

The prototype and replay harness are in
`tools/diagnostics/webgpu-interpolation/`. The timing JSON, summary
and contact sheet are in `build/webgpu-flow/`. The streaming player
has no WebGPU optical-flow mode yet.
