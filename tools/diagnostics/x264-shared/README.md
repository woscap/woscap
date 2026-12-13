# Shared-memory x264 experiment

Set `TV_IP` to the IPv4 address of the test TV. These commands target
the [diagnostic environment](../../../docs/research/README.md).

The 32-bit webOS test service writes packed 1080p NV12 into a three-slot
shared mapping. The 64-bit encoder process takes the newest available slot
and passes its planes to FFmpeg's libx264 wrapper. An FFmpeg buffer release
callback returns the slot to capture. The ring uses 32-bit atomic ownership
and a futex wakeup across the two processes. The path needs one copy from
the driver into shared memory and has no raw-video TCP socket or pipe.

The helper links the same ARM64 FFmpeg and x264 libraries used by the
original benchmark. It can send H.264 over framed UDP or mux it into
MPEG-TS for UDP delivery.
The test uses the existing capture lock and a unique temporary mapping.
The capture service, binary, and runner are experimental and video-only.

The webOS integration patch applies after the direct MJPEG test changes.
Copy `frame-ring.h`, `shared-capture.h`, and `shared-capture.c` into the
staged service's `src` directory. Apply `service.patch`, rebuild the staged
IPK and install the separate test app. Apply `runner.patch` to a copy of
the staged direct runner as `test-x264-shared.sh`, then build the ARM64
helper with `build-arm64.sh`.

```bash
X264_HANDOFF=shared ./tools/diagnostics/x264-live/benchmark.sh \
  "root@$TV_IP" 30:8:2:ultrafast:zerolatency
```

The helper reports latency from callback entry to encoder submission and
to UDP enqueue completion. Those measurements exclude HDMI-to-callback
time, network transit, decode, and display. Live fps counts packets
before the final encoder flush. Total muxed frames include delayed packets
drained at shutdown. The encoder path does not promise that libx264
avoids internal copies.

## B5 results

The benchmark used the selected HDMI input with video only. Compare to
the TCP results in the [prior benchmark notes](../x264-live/README.md).
The runs used live content, so the scene was not controlled across tests.

| Capture | Target | Threads | Preset / tune | TCP fps | Shared fps | Callback → UDP |
| --- | ---: | ---: | --- | ---: | ---: | ---: |
| 1080p30 | 8 Mbps | 2 | ultrafast / zerolatency | 30 | 29.93 | 27.79 ms |
| 1080p30 | 8 Mbps | 2 | superfast / zerolatency | 23 | 23.61 | 60.38 ms |
| 1080p30 | 8 Mbps | 2 | superfast / default | 25 | 24.98 | 397.56 ms |
| 1080p30 | 8 Mbps | 4 | superfast / zerolatency | 27 | 29.29 | 42.11 ms |
| 1080p30 | 8 Mbps | 4 | superfast / default | 29 | 29.07 | 382.94 ms |
| 1080p60 | 12 Mbps | 2 | ultrafast / zerolatency | 32 | 38.05 | 35.26 ms |
| 1080p60 | 12 Mbps | 4 | ultrafast / zerolatency | 37 | 46.38 | 30.79 ms |

Ultrafast 1080p30 accepted all 449 frames. Its mean handoff before
encoder submission was 1.27 ms. The four-thread superfast default tune
returned 436 frames live and 11 additional packets on flush. Its H.264
payload was about 3.9 Mbps. The 60 fps producer discarded stale frames
to avoid a growing raw-video queue.

Use `X264_HANDOFF=shared ./tools/diagnostics/x264-live/preview.sh` for a
timed video-only preview of the 1080p30 ultrafast profile.

## GCC 15 x264 retest

The B5 ran sequential nine-second HDMI 2 tests over the same shared
capture ring. Both FFmpeg wrappers linked the same older FFmpeg
archives and new GCC 15 static runtime. One linked the original
Debian x264 archive. The other linked x264 revision `baee400` built
as an 8-bit ARM64 library with GCC 15.3, NEON and Cortex-A73 tuning.
The rebuild disables OpenCL. Live HDMI content can vary.

| Input and settings | Original x264 | GCC 15 x264 |
| --- | ---: | ---: |
| 1080p30, 8 Mbps, 2 threads, ultrafast zerolatency | 29.84 fps / 25.74 ms | 29.93 fps / 25.65 ms |
| 1080p60, 12 Mbps, 4 threads, ultrafast zerolatency | 49.47 fps / 29.01 ms | 51.86 fps / 27.59 ms |

The interval is capture callback to UDP enqueue. Raw logs are in
`build/4k30-test/x264-live.A2MB08` and `x264-live.Lkq2BT`.

## Desktop H.264 modes

The paired worker starts the installed `x264-shared` binary.
**1080p30 - H.264 (TV software x264)** requests four threads, ultrafast,
zerolatency, deblocking, CABAC, intra refresh and a two-frame VBV.
By default the sender fragments each H.264 access unit on loopback.
The worker carries those packets and separate PCM over QUIC.

Choose **1080p60 target - H.264 (TV software x264)** to request 60 fps
from capture and encoder. This preset disables CABAC and deblocking and
uses a four-pixel motion search range to reduce encoder work. The
diagnostics show both complete H.264 pictures received per second and
the preview rate. The preset targets 60 fps and can fall below it on
moving content.

Framed UDP sending runs on a separate thread. One access unit can
be paced on the wire and one can be waiting. If the pending slot
is full, the encoder waits before selecting the newest available
raw frame. The send thread preserves encoded order and drains the
queue at shutdown. The log reports successful sends and mean wait
for queue space per submitted frame. Set `X264_SYNC_SEND=1` for a
comparison with serial encoding and sending.

Set `X264_STATIC_HINTS=1` to try FFmpeg video hints. The sender marks
each 16×16 block whose luma and chroma match the previous submitted
picture exactly. x264 can use the hints to skip some mode analysis.
The experiment adds a frame comparison and a 3.1 MB reference copy,
and remains opt-in until B5 timing and quality can be measured.

# Historical native playback command removed; use the browser player.
to compare both transports with the same encoder and decoder settings.
See the [saved-capture replay results](../../../docs/research/playback.md#earlier-low-latency-1080p30-h264-work).

`run.sh` rewrites the staged runner. It passes `X264_PARAMS` as a new
optional final argument of `encoder.c`, waits for or clears a stale
capture lock through [runner_lock.py](runner_lock.py), and accepts
session lengths beyond the staged runner's 999 s limit. [sweep.sh](sweep.sh) records each profile's MPEG-TS on the PC.

Earlier 15-second MPEG-TS runs on HDMI 2 at 1080p30, 20 Mbps and four threads:

| Settings | Live fps | Callback to UDP | Dropped |
| --- | ---: | ---: | ---: |
| ultrafast | 29.92 | 17.18 ms | 0 |
| ultrafast, `deblock=1:cabac=1` | 29.91 | 18.38 ms | 0 |

An end-to-end launcher run with separate PCM also delivered 29.91 fps at
17.87 ms. Its MPEG-TS contained one H.264 1920x1080 stream and no audio.
The PCM port received 4,296 datagrams at 199.95/s, with a 21.7 ms
arrival jitter span and no gap over 30 ms. Offline, the TV's FFmpeg
encoded 45 saved 1080p frames with ultrafast, deblock and CABAC at
31.9 fps. Superfast managed 23.8 fps, too slow for live 30 fps; see
[the yah264 comparison](../yah264/README.md).

## Real-time scheduling trial

`X264_RT=1` runs the encoder at `SCHED_FIFO` 10 and the UDP sender and
capture service threads at 15. Audio stays at 20, and the TV's own
priority 99 threads still preempt all of them. The sender restores the
capture threads when it exits normally. The effect on the B5 has yet to
be measured.

The sender logs one `x264 timing` line per second. `gap_ms` is the time
between finished encode calls, `skipped` counts captures that were never
encoded, and `idle` is time spent waiting for a new capture.

## Direct libx264 test build

Build the sender and start the existing desktop client with the direct backend.
Select **1080p30 - H.264 (TV software x264)** and start the stream.

```bash
tools/diagnostics/x264-shared/build-arm64.sh
# After installing the rebuilt IPK
# Historical native playback command removed; use the browser player.
```

[Install the rebuilt sender in the IPK](../../../docs/development.md#install-a-full-ipk) before launching. `X264_DIRECT=0` selects
the FFmpeg wrapper for comparison. Both backends send Annex B H.264 in
the same size-carrying UDP fragments. The direct backend calls libx264
with the capture ring's NV12 planes and copies the compressed access unit
into the existing send queue. It requires framed UDP and leaves the
experimental FFmpeg static-block hints off. The bundled FFmpeg wrapper
resets the VBV buffer size from its codec context when it submits a frame.
Use the default buffer in both backends for a comparison with matched rate
control.

To request 1080p60, run the diagnostic sender with a standalone receiver.
Start the receiver on the desktop first, then start the sender in another
terminal. `STREAM_RECEIVER` can override the desktop IP inferred by the
runner. The capture is video-only.

```bash
python3 tools/diagnostics/x264-shared/frames-recv.py 5600 build/x264-direct-test.264 45
```

```bash
X264_DIRECT=1 X264_TRANSPORT=frames STREAM_FPS=60 DIRECT_PREVIEW_SECONDS=15 \
  tools/diagnostics/x264-shared/run.sh "root@$TV_IP"
```

The sender logs `x264 backend: direct`. Play the recorded stream with
`ffplay -framerate 60 -f h264 build/x264-direct-test.264` after the receiver exits.

On the B5, two runs per backend replayed 240 frames at 60 Hz using four
slice threads, the same libx264 build, a 20 Mbps target, a 2,500 kbit
VBV buffer, and the same paced UDP sender. The desktop decoded every
access unit received. Throughput varied between runs, and the direct
backend showed no speedup.

| Replay | FFmpeg wrapper | Direct libx264 |
| --- | ---: | ---: |
| Generated `testsrc2` clip | 52.4–56.1 fps | 52.4–53.1 fps |
| Synthetic menu pan | 44.3–44.8 fps | 42.6–43.3 fps |

The standalone live test also decoded all 474 transmitted 1080p frames
in eight seconds with the direct backend. The TV input was nearly
static, so the 59.2 fps result verifies the live path on that input.

## Controlled 1080p60 profile on the B5

A replay producer offered 240 frames at 60 Hz
through the shared ring. The two clips were FFmpeg's generated
`testsrc2` and the synthetic wraparound menu pan, with a short period
of each clip repeated. The B5 encoder used four slice threads,
ultrafast, zerolatency, 20 Mbps, and intra refresh. The runner requested
a 666 kbit VBV buffer through `X264_PARAMS`. The FFmpeg wrapper's
per-frame reconfiguration resets that value to 2,500 kbit. The control
enabled CABAC and deblocking. The `/dev/null`
runs muxed MPEG-TS to a local sink to exclude network pacing.
The x264 option `nf=1` disables deblocking. The option `deblock=0`
enables the filter with zero strength offsets.

| Profile | Generated input, frames / reported fps | Pan, frames / reported fps |
| --- | ---: | ---: |
| Control | 191 / 46.76 | 152 / 37.22 |
| Deblocking disabled | 197 / 48.23 | 155 / 37.95 |
| Deblocking and CABAC disabled | 214 / 52.39 | 168 / 41.13 |
| Both disabled and `merange=4` | 219 / 53.62 | 174 / 42.60 |

The fastest rows averaged 18.12 ms and 22.90 ms per encoder
submission, respectively. A separate run with both tools disabled,
default search range, and paced framed UDP delivered 188 of 240
generated frames. The desktop decoded all 188. The TV submitted
frames in 18.60 ms on average and measured 31.23 ms from ring
timestamp through the UDP send. That latter interval includes waiting
for the encoder to pick up a ring slot.

Per-thread CPU timers sampled 2,106 program counters during the
control pan run. The leading identifiable functions included CABAC
decision assembly (7.5%), NEON 4×4 quantization (6.9%), macroblock
cache load (6.1%), C CABAC residual coding (4.5%), and motion search
(4.4%). These are leaf-function samples across threads, not
wall-clock shares of a frame. About 8.5% of samples were unresolved.

Offline desktop x264 comparisons at the same 20 Mbps target put the
short-search profile about 0.98 dB below the control on the generated
clip and 1.14 dB below on the pan. The offline comparisons use every
source frame and do not evaluate temporal artifacts from the B5's
frame drops. This test did not use live HDMI capture.

## Asynchronous send verification

The stock and GCC 15.3 Cortex-A73 builds linked successfully. In
ARM64 emulation, the serial and asynchronous paths sent the same
12-frame fixed-quantizer sequence byte for byte. With pacing reduced
to 1 Mbps, the ring skipped raw frames while every encoded access
unit arrived and decoded in sequence. The B5 was unreachable during
those tests. The later hardware comparison is below.

## B5 worker comparison at a 40 Mbps target

The direct libx264 sender replayed 240 1080p NV12 frames at 60 Hz
per run. The runs used the desktop 1080p60 settings and the same paced UDP
queue. Results report encoded frames per second before flush and mean
capture-to-UDP latency. The desktop decoded every frame the sender sent.

| x264 workers | Synthetic pan | Generated `testsrc2` clip |
| --- | ---: | ---: |
| 4 slice workers | 35.7–36.7 fps / 42 ms | 49.7 fps / 34 ms |
| 3 slice workers | 35.3 fps / 42 ms | 51.2 fps / 34 ms |
| 2 frame workers | 33.1 fps / 76 ms | 50.4 fps / 51 ms |
| 4 frame workers | 47.0 fps / 95 ms | 56.1 fps / 71 ms |

On the pan, the four-slice encoder spent about 27 ms per frame and
waited under 0.1 ms per frame for room in the UDP queue. On this input,
frame threading increased throughput at the cost of about 53 ms of
additional capture-to-send latency. These replays replace live capture
with a paced shared-ring writer and exclude display latency.

At four slice workers, reducing the bitrate target improved pan throughput.
The PSNR column comes from a separate desktop encode using all source
frames and measures compression loss on this clip without timing or frame
drops from the TV.

| Target | Pan fps | Capture to UDP | Desktop pan PSNR |
| --- | ---: | ---: | ---: |
| 40 Mbps | 35.7–36.7 | 42 ms | 49.0 dB |
| 20 Mbps | 40.9 | 36 ms | 44.8 dB |
| 12 Mbps | 45.8 | 31 ms | 41.6 dB |
| 8 Mbps | 48.5 | 31 ms | 39.3 dB |

At 20 Mbps, three frame workers reached 49.5 fps at 68 ms and four
reached 55.1 fps at 77 ms on the pan. At 40 Mbps, widening the VBV from
1,333 to 5,000 kbit gave 26.2 fps and 63 ms in one pan run.

The 40 Mbps four-slice pan profile collected 1,820 per-thread CPU
samples. Leading leaf functions were NEON 4×4 quantization (6.4%),
macroblock cache load (6.1%), CAVLC residual coding (6.0%), and motion
search (5.5%). About 7.6% were unresolved. These shares measure sampled
CPU time across threads. The replay logs are in `build/x264-workers`.

## B5 scheduling and slice timing

Repeating the 40 Mbps pan with the stock sender gave 36.7 and 37.2 fps at
nice 0, and 36.7 and 36.5 fps at nice −5. The TV reported the requested
process priority in each run. Mean capture-to-UDP latency was about
41–42 ms at both priorities.

An instrumented build of x264 `baee400` timed each slice through bitstream
completion. At nice 0 on the pan, the encoder call averaged 26.7 ms and
dispatch to the point where all four slices were ready averaged 18.8 ms.
The mean worker spent 10.7 ms on CPU and 3.6 ms off CPU during that
slice interval. The first and last slices finished 7.8 ms apart on average.
The previous frame's reconstruction wait was under 0.01 ms at p95.
Nice −5 changed dispatch-to-ready time to 18.9 ms and off-CPU time to
3.5 ms. Off-CPU time includes any blocking and scheduling delay.

The normal four slices each covered 17 macroblock rows. A diagnostic
layout of 15, 17, 17 and 19 rows shifted work away from the first band,
but panning throughput stayed near 37 fps. On `testsrc2`, where the
bottom bands finished last most often, the same layout went from 49.2 to
47.7 fps.

A separate timing pass attributed about 1.8 ms of each pan encode call to
x264's input copy, 2.1 ms to preparing the low-resolution frame, and
3.9 ms to lookahead analysis. That analysis still runs with the
`zerolatency` tune. The sender retained its standard scheduling and slice
layout. Logs and diagnostic builds are in `build/x264-scheduling`.

## Work inside the last slice to finish

In a 40 Mbps pan replay, dispatch to completion of all four slices
averaged 18.7 ms. The last slice to finish started about 1.0 ms after
dispatch and spent 11.2 ms on CPU and 6.4 ms off CPU. It finished 7.5 ms
after the first slice and used 1.6 ms more CPU time. In a separate
context-switch run, the last slice to finish averaged 22 involuntary
switches and 0.02 voluntary switches during slice coding. The first to
finish averaged 16 involuntary switches. Those counts indicate
preemption during encoding. They do not identify which tasks ran in
the gaps.

Sampling one macroblock in 64 ranked mode analysis, residual encoding
and reconstruction, and macroblock cache loading as the largest work
inside the last slice. Entropy coding was smaller. In the calibrated
pan run, 44 VBV row retries occurred across 157 pictures. The probe's
clock cost is comparable to some short operations, so the sampled phase
timings are used for ranking. The complete slice CPU and wall times
come from separate measurements at the slice boundaries.

## B5 frame threading with more frames in flight

Frame threading overlaps successive pictures. The stock sender was tested
with `sliced-threads=0` and the x264 `threads` option set above four, while
the B5 still had four physical CPU cores. Each long replay offered 600
1080p pictures at 60 Hz. The receiver rate excludes the first and last 30
completed pictures. Latency is capture timestamp to UDP send on the TV.

| Synthetic pan configuration | Received and decoded | Steady receive rate | Mean capture to UDP |
| --- | ---: | ---: | ---: |
| 6 frame threads, 20 Mbps target | 590/600 | 59.4 fps | 106 ms |
| 8 frame threads, 20 Mbps target | 582/600 | 58.3 fps | 142 ms |
| 6 frame threads, 12 Mbps target | 598/600 | 59.7 fps | 98 ms |

On `testsrc2`, six frame threads at a 20 Mbps target delivered 598/600
pictures at 60.0 fps over the steady receive interval and 96 ms mean
capture-to-UDP latency.

At a 40 Mbps target, five and six frame threads reached 50.7 and 50.4
live fps on separate 300-picture pan replays. On the 20 Mbps long run
with six frame threads, the 95th percentile receive gap was 27 ms.
These are replay measurements. The TV's capture service and the desktop
renderer were outside the test.

The six-thread replay used direct libx264, framed output, 20 Mbps and
`cabac=0:nf=1:merange=4:intra-refresh=1:keyint=60:vbv-bufsize=666:sliced-threads=0:threads=6`.
The paired worker supplies its own parameters. Setting `X264_PARAMS` on
the desktop cannot reproduce this diagnostic configuration.

The replay logs are in `build/x264-depth`.
