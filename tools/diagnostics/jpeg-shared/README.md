# Shared-memory AArch64 MJPEG

Set `TV_IP` to the IPv4 address of the test TV. These commands target
the [diagnostic environment](../../../docs/research/README.md).

This prototype reuses the installed 32-bit woscap capture service and
the three-slot shared NV12 ring from the [x264 diagnostic](../x264-shared/README.md).
A separate statically linked AArch64 sender consumes the newest slot and
hands it to JPEG workers. The build defaults to three workers. They use
a planar copy and feed libjpeg-turbo 2.1.4. The resulting baseline JPEG
uses the existing UDP packet format. The profile benchmarks are video-only.
The desktop launcher can also enable the independent PCM sender.

The staged x264 runner and shared-memory app must already be working.

```sh
tools/dev/tv.sh build jpeg
./tools/diagnostics/jpeg-shared/benchmark.sh "root@$TV_IP"
```

The default benchmark runs all four combinations of default or optimized
Huffman and nice 0 or -5. Individual profiles can be given as extra
arguments in the form `0:0` or `1:-5`. The priority applies to the
sender and workers. Set `JPEG_Q` and `DIRECT_PREVIEW_SECONDS` to change
quality and run length. The negative nice profile requires permission to
raise process priority.

## LG B5 results

Four sequential 12-second sessions used HDMI 2 at 1080p60, Q65, capture
VSync off, and a nearly static scene. TV values are cumulative near 600
submitted frames. Complete fps and mean size come from the headless
receiver. The encoder timestamps begin after the shared ring handoff.

| Huffman | Nice | Complete fps | Mean JPEG | Encode | Callback in sender to UDP enqueue | Busy drops | UDP send failures |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Default | 0 | 58.86 | 91.9 KB | 16.96 ms | 20.33 ms | 0 | 8 |
| Optimized | 0 | 41.04 | 77.4 KB | 32.92 ms | 36.42 ms | 186 | 3 |
| Optimized | -5 | 41.08 | 77.4 KB | 33.04 ms | 36.58 ms | 185 | 0 |
| Default | -5 | 59.10 | 91.9 KB | 16.92 ms | 20.22 ms | 1 | 6 |

The ring took about 1.1–1.4 ms from capture callback to sender
submission. The separate sender adds another planar handoff and
does not change the capture ABI. The receiver counts completed JPEG
assemblies without decoding or presenting them. Logs are in
`build/4k30-test/jpeg-shared.q12OxN`.

## Compiler flag check

The existing build uses `-O3 -mtune=cortex-a73` with NEON enabled.
An isolated saved-frame A/B rebuilt the C library and executable with
GCC `-flto`. At Q65, default Huffman went from 15.59 to 16.10 ms
and optimized Huffman from 28.13 to 28.68 ms. All output hashes
matched by coding mode. Leave LTO off for this build. The log is
`build/turbojpeg-quality/lto-ab.log`.

## Clang and LLD

A second saved-frame ABBA comparison rebuilt libjpeg-turbo 2.1.4
and the benchmark with Debian Clang 14 and LLD. Both builds targeted
AArch64 with `-O3 -mtune=cortex-a73`, NEON enabled, and no LTO.

| Q65 coding | GCC | Clang |
| --- | ---: | ---: |
| Default Huffman | 15.61 ms | 14.50 ms |
| Optimized Huffman | 28.73 ms | 27.36 ms |

The two builds produced identical JPEG hashes within each coding
mode. The comparison used three saved frames, one worker and
encode-only timing. It does not establish live throughput. See
`build/turbojpeg-quality/clang-ab.log` and `clang-build.log` in
that directory.

## GCC 16 and Clang 23 on the B5

Measured 2026-12-16 with `jpeg-bench` on an idle B5. Only the compiler of
libjpeg-turbo 2.1.4 changed, except that the GCC 14 column is the whole
previous release image. Each value is the mean of three interleaved rounds.
Full frames use 12 frames of recorded motion at Q65, and tiles use 20 frames
of a pan at Q50. Encoded sizes matched in every mode.

| Mode | GCC 14.2 | GCC 16.2 | Clang 23.1.7 |
| --- | ---: | ---: | ---: |
| Standard Huffman | 15.54 ms | 14.51 ms | 14.00 ms |
| Cached Huffman | 15.81 ms | 14.84 ms | 14.36 ms |
| Optimized Huffman | 27.17 ms | 24.46 ms | 25.05 ms |
| Tiles, total CPU | 10.29 ms | 9.79 ms | 9.38 ms |

The live modes use standard and cached tables, so the release image builds the
library with Clang. These are offline encode times on one thread, not live
throughput. The sections below are earlier comparisons. Their `build.sh` and
`JPEG_BUILD` options are gone; use `tools/dev/tv.sh build jpeg`.

## Live profiling with Clang 23

The JPEG library was cross-compiled with Homebrew Clang 23.1.6,
using the existing Debian ARM64 headers, `-O3 -mtune=cortex-a73`,
and NEON. The shared-memory wrapper and static link still use the
existing GNU cross toolchain. Select this library with
`JPEG_BUILD=turbo-clang23 ./tools/diagnostics/jpeg-shared/build.sh` (since removed).
The earlier Clang 14 build came from the Bookworm image's default
Clang package and remains available as `JPEG_BUILD=turbo-clang`.

Live runs used two workers at 1080p60 and Q65, nice 0, video only.
The optimized-mode profiler samples every 30th encode per worker.
On sampled frames, it times one in 17 minimum coded units (MCUs)
and extrapolates the count-pass time from those samples. It also
times the full raw input stage, table generation, and the final output
stage. The count-pass estimate is part of the raw input time. Timers
and callback wrappers add overhead on sampled frames, so the stage
numbers are approximate.

| Optimized stage, 23 sampled frames | Mean |
| --- | ---: |
| Setup | 0.04 ms |
| Raw input pass, including symbol counting | 25.51 ms |
| Symbol counting, sampled estimate | 14.28 ms |
| Build Huffman tables from counts | 0.17 ms |
| Emit JPEG and finish | 6.29 ms |

The overall optimized run averaged about 30.75 ms per encode and
delivered 45.27 complete JPEGs/s. Its mean JPEG was 48,914 bytes.
The raw logs are in `build/4k30-test/jpeg-shared.mee8i7`.

The default-Huffman control averaged 14.68 ms per encode and delivered
59.62 complete JPEGs/s at 65,202 bytes per JPEG. Optimized coding saved
25% per frame on this nearly static HDMI scene. It had 202 busy drops
at the 840-submission sample, while the control had zero at the
720-submission sample. The PC counted complete frames headlessly.

## Optimized Huffman worker sweep

Set `JPEG_WORKERS=2`, `3`, or `4` before running `build.sh`. The
diagnostic build now defaults to three workers. Three sequential 12-second
Clang 23 library runs used the same nearly static HDMI 2 scene at
1080p60, Q65, and nice 0. The sender counts are cumulative at the
600-submission sample.

| Workers | Complete frames/s | Encode | Sender callback to UDP enqueue | Busy drops | Stale completions |
| --- | ---: | ---: | ---: | ---: | ---: |
| 2 | 45.10 | 30.75 ms | 34.01 ms | 145 | 0 |
| 3 | 58.25 | 32.90 ms | 36.51 ms | 7 | 5 |
| 4 | 58.62 | 33.02 ms | 36.49 ms | 3 | 6 |

These are same-scene short tests. The capture ring adds about
1.3–1.5 ms before the sender callback. The receiver counts complete
JPEGs without decoding them. The logs are in
`build/4k30-test/jpeg-shared.Le82c9`, `jpeg-shared.SNa85V`, and
`jpeg-shared.rAUWBu` under the same parent.

## Desktop profiles

The paired worker runs the sender installed in the IPK. Build the
tested variant with `JPEG_BUILD=turbo-clang23 JPEG_WORKERS=3 tools/diagnostics/jpeg-shared/build.sh`,
then [package and install](../../../docs/development.md#install-a-full-ipk).

Adaptive mode treats the saved JPEG quality as a ceiling. It lowers
quality on socket backpressure or when encoded payloads exceed the
budget, and raises it by one point after 60 frames with headroom.
It compresses each frame once. The paired worker requests 60 Mbps.
When the quality floor is reached, the sender can
still exceed the target. The diagnostic panel reports current quality
and average and target payload sizes.

The three-worker Clang 23 live verification on a detailed HDMI scene
delivered 58.83 fps in fixed Q65 mode and 56.91 fps with optimized
Huffman at Q65. The mean JPEG went from 128,149 to 117,317 bytes.
The deliberately unreachable 20 Mbps adaptive test reached the Q25
floor and delivered 59.45 fps at 34.84 Mbps. Logs are in
`build/4k30-test/jpeg-shared.EobXCQ`.

The desktop adapter was also exercised with a 45 Mbps target and
Q65 ceiling. It delivered 59.35 complete fps at 36.78 Mbps and
logged quality recovering to Q31 after socket backpressure. This
demonstrates a reacting controller on one HDMI scene. It does not
establish quality stability during gameplay. Logs are in
`build/4k30-test/desktop-adaptive.BiATlb`.

## GCC 14 comparison

The GCC 14.2 AArch64 build used the official Debian Trixie image
and static runtime. The older benchmark was built with GCC 12
in Bookworm. Using the same three saved frames, Q65, NEON,
and Cortex-A73 tuning, the mean encode times were:

| Coding | GCC 12 | GCC 14 | Clang 23 |
| --- | ---: | ---: | ---: |
| Default Huffman | 15.64 ms | 15.68 ms | 14.17 ms |
| Optimized Huffman | 28.56 ms | 25.25 ms | 27.59 ms |

Output bytes matched per coding mode. The different container
runtimes are part of the comparison. The desktop test still uses
the live-verified Clang 23 JPEG library in all three modes. Raw
results are in `build/turbojpeg-quality/gcc14-ab.log`.

## GCC 15 comparison

GCC 15.3 was cross-built in Debian Forky. The saved-frame Q65 test
used the same libjpeg-turbo source, target tuning and SIMD settings
as the earlier builds. Default Huffman averaged 15.92 ms with GCC
15, 16.06 ms with GCC 14, and 14.29 ms with Clang 23. An optimized
Huffman GCC 15 trial took 31.83 ms, so the optimized comparison
was repeated three times per compiler in interleaved order. GCC 15
averaged 25.70 ms and GCC 14 averaged 25.78 ms. Output hashes
matched in each mode. These builds used different static runtimes.
Logs are in `build/turbojpeg-quality/gcc15-ab.log` and
`build/turbojpeg-quality/gcc15-repeat.log`.

## GCC 15 optimization levels

The matched GCC 15.3 builds used the same Debian Forky container,
libjpeg-turbo 2.1.4 source, AArch64 target, NEON, and Cortex-A73 tuning.
Only the JPEG library's optimization level changed. The benchmark and
sender wrapper both used `-O3` for every build.

| Coding at Q65 | Library level | Mean encode | p95 across the two runs |
| --- | --- | ---: | ---: |
| Default | `-O2` | 15.89 ms | 17.76–18.25 ms |
| Default | `-O3` | 15.69 ms | 17.80–17.89 ms |
| Optimized | `-O2` | 25.85 ms | 29.41–30.03 ms |
| Optimized | `-O3` | 25.61 ms | 29.07–29.10 ms |

Each run measured 72 encodes of the same three saved HDMI frames.
Within each coding mode the output hashes matched. Raw logs are in
`build/turbojpeg-quality/gcc15-opt-ab.log`. Use
`JPEG_SHARED_BINARY` to point the diagnostic launcher at a separate
experimental sender binary.

The live follow-up ran three workers, optimized Huffman, and Q65 in
three sequential 12-second HDMI 2 sessions. Mean JPEG size was
72.7–72.8 KB across the runs. The TV counts are at 600 submissions.

| Library build | Complete JPEGs/s | Mean encode | Busy drops |
| --- | ---: | ---: | ---: |
| GCC 15 `-O2` | 54.02 | 40.14 ms | 48 |
| GCC 15 `-O3` | 53.44 | 40.45 ms | 51 |
| Current Clang 23 sender | 58.21 | 34.66 ms | 11 |

The Clang comparison includes the existing sender's GNU wrapper and
older static runtime. It measures a deployed build comparison rather
than an isolated compiler change. The live receiver counted completed
JPEGs without decoding. Raw data is under `build/4k30-test` in
`jpeg-shared.PaQNXn`, `jpeg-shared.jHmoqE`, and `jpeg-shared.KW8n7e`,
respectively.

## GCC 15 profile-guided optimization

GCC 15.3 in Debian Forky built the AArch64 library with
`-O3 -mtune=cortex-a73`, NEON, and `-fprofile-generate`. The B5
trained it at Q50, Q65, and Q75 with both Huffman modes, using 12
synthetic moving test-pattern frames and one HDMI color-chart
frame. The rebuild used `-fprofile-use -fprofile-partial-training`
and failed on coverage mismatches. The Huffman translation unit
had profile data. Three unused source files warned about missing
profiles. The benchmark code and sender wrapper themselves did
not use PGO.

The three earlier saved HDMI frames were held out for the timed
comparison at Q65. The training clips exercise different settings
and motion but cover little real gameplay. See `pgo-train.log`,
`pgo-use-build.log`, and `pgo-ab.log` in `build/turbojpeg-quality`.

| Q65 saved frames | GCC 15 `-O3` | GCC 15 PGO | Clang 23 |
| --- | ---: | ---: | ---: |
| Default Huffman, mean | 15.86 ms | 15.98 ms | 14.18 ms |
| Optimized Huffman, mean | 25.54 ms | 24.11 ms | 27.52 ms |
| Optimized Huffman, p95 across the two runs | 28.67–29.14 ms | 27.72–27.76 ms | Unrecorded |

All builds produced matching output hashes within each coding mode.
The older Clang comparison binary only reports mean and max.

Three sequential live 1080p60 Q65 runs used optimized Huffman and
three workers. The detailed HDMI scene gave mean JPEG sizes of
176–177 KB. Busy drops and UDP failures are from the 600-submission
sender sample. The headless receiver counted complete JPEGs.

| Build | Complete FPS | Mean encode | Busy drops | UDP send failures |
| --- | ---: | ---: | ---: | ---: |
| GCC 15 `-O3` | 39.51 | 46.80 ms | 123 | 78 |
| GCC 15 PGO | 39.85 | 45.93 ms | 117 | 78 |
| Current Clang 23 sender | 44.39 | 40.49 ms | 56 | 80 |

Raw logs are under `build/4k30-test` in `jpeg-shared.So75CB`,
`jpeg-shared.YDBJbW`, and `jpeg-shared.dGIFGg`. The comparison with
Clang includes its different wrapper toolchain and static runtime.
The desktop sender continued to use the existing Clang build.

## HDMI audio

The paired worker relays PCM over QUIC. The measurements below used
the earlier UDP prototype. Its shared video clock caused audible
crackling, so playback moved to independent audio timing.

The earlier 720p and 1080p services competed for HDMI capture. One B5
test reported zero fps until the other service exited, then 59.7 fps.

### Crackling during motion

Audio crackled most during camera pans. A headless 25-second run
recorded the arrival time of every PCM datagram at the PC. The run used
whole-frame Q65 at about 75 Mbps of video. Datagrams should arrive every
5 ms.

| TV sender | Gaps > 20 ms | Gaps > 30 ms | Largest gap | Arrival jitter span |
| --- | ---: | ---: | ---: | ---: |
| Original | 71 | 13 | 35.8 ms | 66.5 ms |
| Audio `SO_PRIORITY` 6, DSCP EF, real-time capture | 50 | 6 | 32.2 ms | 37.3 ms |
| Plus video paced at 92 Mbps on the wire | 10 | 0 | 21.9 ms | 25.0 ms |

The ALSA device honours 5 ms periods. The B5's Ethernet driver does not
use byte queue limits, so a video burst fills the NIC transmit ring.
Queued audio then waits behind it however the qdisc prioritises it. Both
senders now pace video with [pacer.h](../jpeg-tiles/pacer.h).
`WOSCAP_PACE_MBPS` overrides the 92 Mbps default, and 0 disables
pacing. Pacing adds about 1.2 ms to a 160 KB frame's wire time.
`capture_to_udp` now includes that wire time, so it reads about 16 ms
higher than before. Previously the same time was spent unmeasured in the
kernel queue. `arecord` uses a 100 ms ALSA buffer with 5 ms periods. It
and the PCM thread run as `SCHED_FIFO` priority 20.

The desktop client no longer plays this stream through GStreamer's
2-packet leaky queue. The former native PCM player prebuffered 30 ms.
Once a second it steers the buffer's low point towards 6 ms by changing
the SDL playback rate within ±0.2%. That absorbs both jitter and TV/PC
clock drift without dropping packets. A synthetic test fed it bunched
packets, delayed up to 22 ms, from a clock 300 ppm fast. Over 40 s on
PipeWire it had no underruns, and the buffer stayed between 18 and 36 ms.

## VC-2 compiler follow-up

The earlier patched FFmpeg VC-2 build and a GCC 15 Cortex-A73 build
each encoded 90 frames from the same saved NV12 source on the B5.
The test used four threads, Haar depth 2, 32x16 slices and a nominal
35 Mbps setting with a 60 fps timebase. Throughput was 12.72 and
13.02 fps respectively. Both outputs decoded and were byte-identical
at 37,980,720 bytes total, equivalent to about 203 Mbps at 60 fps.
See `build/vc2/benchmark.Sllqr0` and `build/vc2/benchmark.kW0HxL`.
