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
