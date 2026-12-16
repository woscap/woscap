# PyroWave hybrid experiment on the LG B5

The B5 sustained 1080p60 and 1440p30 in an offline encoder benchmark.
The strongest gameplay candidate was 5/3 with coefficient prediction.
The existing JPEG tile encoder retained an advantage on detailed stills.
An experimental [live sender and browser decoder](#live-trial) now exist.

## Changes

[shader.py](shader.py) uses the shared-memory lifting code from
[PyroWave a32b05e](https://github.com/Themaister/pyrowave/tree/a32b05e03d70826b19d4d11ff74fe166ed74371b)
under its MIT license. It retains horizontal and vertical FP16 lifting
and the 32×32 workgroup footprint. It replaces input sampling with four
adjacent samples per load, adds a two-step floating-point 5/3 option, and
fuses dead-zone scalar quantization with output writes. There are four
levels. LL feeds the next level in half precision. Final coefficients
are signed bytes. Quantizer steps depend on level, orientation and plane.
The original block rate analysis, bit-plane packing and exact byte cap
are gone. The format requires its own decoder. It is now PWH2: the
[detail step floor](#detail-step-floor) changed the quantizer steps, so
the decoder rejects PWH1 files. The measurements below are PWH1 unless
marked.

Two Vulkan slots let the GPU transform picture N+1 while three CPU
threads encode N. Each block of up to 32,768 coefficients uses four
interleaved rANS states, zero runs and signed levels. The encoder selects
two geometric tables per block, with no per-frame histogram in the file.
NEON handles zero detection and the four reciprocal multiplies. The
scalar control retains NEON zero detection. It produced the same hashes
and nearly the same throughput, so rANS vectorization alone explains
little of the speedup.

The mode argument selects how to handle a 16×16 subband tile.

* 0 sends every tile independently of prior frames.
* 1 skips exact matches with the preceding quantized tile.
* 2 also chooses between sending levels and sending their signed
  differences modulo 256. It estimates cost from nonzeros and absolute
  magnitudes. The reference is the previous quantized plane at the same
  location. This is zero-motion prediction. There is no motion search,
  warping or inverse transform on the sender.

Modes 1 and 2 send each tile without prediction or skipping once every 60
frames, one sixtieth of the tiles per frame. A lost reference can affect
decoding until then. The rate controller uses completed
frame sizes, with an extra frame in flight. A nonzero target is a soft
average in bytes, not a per-frame guarantee. The target excludes any
future network or packet headers. A zero target keeps the step fixed.

## B5 measurements

[Full log](measurements/b5.txt). Synthetic FFmpeg testsrc2 I420 frames,
24 pictures looped to 180 at 1080p, 12 looped to 90 at 1440p. All frame
processing is timed, including file reads from RAM, padding, CPU/GPU
synchronization, entropy coding and file output. Initialization, HDMI
capture, capture format conversion, network and playback are excluded.
Latency is mean time from starting padding to handing the frame to stdio.
Throughput is completed pictures divided by elapsed wall time.

| Mode 0, feedback | Target bytes | Mean bytes | Peak bytes | GPU ms | CPU pack ms | Latency ms | fps |
|---|---:|---:|---:|---:|---:|---:|---:|
| 1080p 9/7 | 125000 | 124399 | 125998 | 13.58 | 2.98 | 25.42 | 72.94 |
| 1080p 5/3 | 125000 | 124744 | 126016 | 12.80 | 2.85 | 23.85 | 77.26 |
| 1440p 9/7 | 166666 | 167204 | 172534 | 23.07 | 3.95 | 43.47 | 42.86 |
| 1440p 5/3 | 166666 | 168481 | 188800 | 21.31 | 3.84 | 40.09 | 46.32 |

Mode 2 with fixed step 14 reached 72.83 fps for 9/7 and 77.22 fps for
5/3 at 1080p. For 5/3, mean size went from 118914 bytes intra to 88462
with skips and 73465 with prediction. The initial single-sample load
version managed 49.63 and 52.15 fps respectively in shorter 72-frame
feedback runs. Both final shaders used 32 registers with no spills on
Mali Offline Compiler 2026.5, G57 r0p1. Their static load/store estimates
alone did not predict the improvement from vector loads.

The B5 verified rANS coefficient recovery on separate 12-frame samples.
The desktop decoded all four returned streams. For each wavelet, mode 0
and mode 2 produced identical pixels. Host and Mali FP16 can differ, so
the quality tests below use host output and the speed tests use the TV.

## Matched-size comparison

[Intra and reuse at fixed steps](measurements/results.csv),
[prediction retuned for equal bytes](measurements/pred-results.csv),
[JPEG tile baseline](measurements/tiles.csv). Host Mesa lavapipe, two
60-frame gameplay clips and four 1440p stills. Size targets are from
the older whole-frame JPEG Q40 and Q70 runs. Each encoder uses the
nearest tested setting. The JPEG comparison below uses jpeg-bench-host
tiles, cached Huffman, default tile policy, no deblocking. This is an
offline replay. PSNR is pooled luma. VMAF uses FFmpeg libvmaf with the
same raw timestamps for both inputs.

| Clip | JPEG / predicted 5/3 bytes | JPEG / 5/3 PSNR Y dB | JPEG / 5/3 VMAF |
|---|---:|---:|---:|
| game1 low | 79551 / 79790 | 39.26 / 41.14 | 96.36 / 96.78 |
| game1 high | 137975 / 139228 | 41.92 / 44.43 | 99.09 / 99.34 |
| game2 low | 76001 / 76211 | 39.88 / 41.92 | 97.38 / 97.96 |
| game2 high | 129940 / 131377 | 42.66 / 45.00 | 99.47 / 99.53 |
| stills low | 198691 / 201244 | 44.45 / 44.26 | 97.35 / 94.84 |
| stills high | 316116 / 326215 | 47.52 / 43.71 | 98.45 / 90.64 |

At these four gameplay settings 9/7 scored slightly higher PSNR but
lower VMAF than 5/3. VMAF is close to saturation on the games. The stills
comparison favors JPEG even with fewer bytes. The higher-rate stills
regression came from clipping at ±127, [since fixed](#detail-step-floor).
Intra 5/3 by itself scored only 39.65 and 40.16 dB on the low-rate games.
Prediction made most of the difference.

A separate 5/3 mode 2 desktop trial with initial step 12, target 125000,
gave mean/peak 127184/168956 and 122315/162130 bytes on game1 and game2.
Plan for bursts and reference recovery before considering live transport.
The diagnostic file decoder handles trusted local test outputs only.

## Detail step floor

Detail steps halve with each level, so at step 4.73 the level 3 bands of
5/3 could only hold about ±64. Natural 5/3 detail coefficients reached
about 210-228 and 9/7 about 160 on the three clips. Up to 0.7% of a band
saturated on the stills, which made finer steps score worse.

[layout.h](layout.h) now keeps detail steps at or above 1.4 for 5/3 and
1.0 for 9/7. These were the best of the floors tried between 1.0 and 2.0.
Rare larger coefficients still clip. The LL floor stays at 1.1. Shaders
are unchanged. Step 14 is above the floor, so fixed-step results there
are the same.

5/3 with prediction, [matched sizes](measurements/pred-results-pwh2.csv), host:

| Clip | Bytes before / after | PSNR Y before / after | VMAF before / after |
|---|---:|---:|---:|
| game1 high | 139228 / 138482 | 44.43 / 44.40 | 99.34 / 99.25 |
| game2 high | 131377 / 131248 | 45.00 / 44.98 | 99.53 / 99.51 |
| stills low | 201244 / 199884 | 44.26 / 44.32 | 94.84 / 95.02 |
| stills high | 326215 / 327683 | 43.71 / 47.68 | 90.64 / 96.08 |

The low-rate game rows are unchanged. JPEG tiles still lead on stills VMAF,
at 97.35 and 98.45. [B5 timings](measurements/b5-pwh2.txt) are unchanged,
with B5 and host streams byte-identical on 12 stills frames at step 4.73.

## Rolling refresh

The whole-picture refresh every 60 frames made frames of 523020 bytes on
1440p stills with a 166666-byte target. The refresh is now spread by tile
index. The file format is unchanged. With every reference corrupted at
frame 20, the decoded output was exact again from frame 80, in modes 1 and
2, on a held still and on game1.

B5, 5/3 mode 2, 180 frames, [log](measurements/b5-rolling.txt). Largest
frame from frame 60 on, and whole-run PSNR Y:

| Input, target | Burst | Rolling | PSNR Y burst / rolling |
|---|---:|---:|---:|
| game1 1080p, 125000 | 162892 | 163130 | 44.86 / 44.88 |
| four stills looped 1440p, 166666 | 523020 | 169902 | 45.48 / 45.37 |
| one still held 1440p, 166666 | 736134 | 354632 | 46.92 / 47.15 |

The game1 peaks come from its content. The held still peaks come from rate
control: it keeps moving the step, between 2.5 and 6.1, and each change
alters most coefficients. [Motion-aware rate control](#motion-aware-rate-control)
fixes this.

Run one frame at a time, so without waiting behind the previous frame, mean
latency was 18.9 ms at 1080p (game1) and 32.7 ms at 1440p (stills). That
loop only reached 48 and 28 fps, so treat these as best cases.

## Motion-aware rate control

Modes 1 and 2 with a target now use [rate.h](rate.h). Mode 0 keeps the
original controller. The sender compares every 16th luma row with the
previous input. While under a quarter of those samples change it

* holds the step, and passes unused bytes to the next moving picture, so
  30 fps content sent at 60 fps still uses its budget
* after 8 quiet frames, refines the step by 15% every 4 frames, down to 4,
  stopping if a refinement costs over 1.7 times the target
* coarsens before quantizing the first moving picture, aiming for a full
  picture of at most twice the target and reusing the recent moving-scene
  quantizer if the paused picture had been refined further.

In a 1440p Haar stop-and-resume replay at a 40 Mbps target, remembering the
moving quantizer reduced the largest of the first ten resumed pictures
from 117 KB to 97 KB. The overall largest picture was unchanged in this
trial. Pacing was the same in both runs.

B5, 5/3 mode 2, 180 frames, [log](measurements/b5-rate.txt). Sizes in
bytes. Maximum excludes frame 0.

| Scene, target | Mean before / after | Maximum before / after |
|---|---:|---:|
| Held still 1440p, 166666 | 180409 / 27862 | 354632 / 219490 |
| Still, pan, still 1440p, 166666 | 186289 / 87595 | 715020 / 307056 |
| game1, paused, game1 1080p, 125000 | 109224 / 88583 | 474140 / 169380 |
| game1 looped 1080p, 125000 | 124907 / 123260 | 163130 / 149422 |

A settled still used about 19000 bytes per frame, 4.6 Mbps at 30 fps. Host
PSNR Y was 47.15 before and 46.44 after on the held still, including the
refinement, and fell by 0.05 dB on both game clips. On game1 repeated as
30 fps content it rose 0.6 dB, with the largest frame going from 229778 to
260906 bytes.

Motion detection needs repeated frames to match exactly. Both captured game
clips contain such frames. Noise or dithering on a still picture would look
like motion and bring back the old behaviour. Scene cuts are still not
predicted. B5 and host streams matched byte for byte except on the pan,
where powf rounding changed one step by 1e-7.

## Live trial

[live.c](live.c) takes pictures from the capture ring and sends the framed
UDP of the other senders. It shares [encode.h](encode.h) with the benchmark.
[live.h](live.h) is the picture header. [browser/pyro.c](browser/pyro.c) is
the decoder for 5/3 and Haar-first pictures, in WebAssembly SIMD on one thread. The player and
worker know the formats as wavelet-60 (1080p60) and wavelet-1440p (1440p60).

| i7-12700K, one thread | Decode p50 / p95 |
|---|---:|
| 1080p gameplay, Node | 3.72 / 3.92 ms |
| 1080p gameplay, Chromium worker | 3.90 / 4.40 ms |
| 1440p pan, Node | up to 7.6 ms |

Output is within 1 of the reference decoder. Four files with 400 damaged
packets each caused no traps. Drawing took 0.3 ms.

B5 sender, game1 replayed into the ring at 60 fps, UDP to the PC over the
LAN, no capture, worker, encryption or audio. Typical one-second medians:

| Target | fps | GPU ms | Pack ms | Capture to coded ms | Send ms | Capture to sent ms |
|---|---:|---:|---:|---:|---:|---:|
| 40 Mbps | 60 | 11.2 | 4.7 | 22.5 | 7.8 | 30.6 |
| 60 Mbps | 60 | 11.2 | 5.6 | 23.6 | 13.3 | 39.3 |

All 900 pictures arrived in each run. When the receiver reports a loss the
sender refreshes six phases per picture, and the output was exact again
after 10 to 13 pictures.

```sh
bash tools/diagnostics/pyrowave-hybrid/build-live.sh   # after build.sh
node tools/diagnostics/pyrowave-hybrid/browser/test.mjs FILE.pwh REFERENCE.i420
tools/dev/tv.sh deploy TV_IP --wavelet build/pw-hybrid
build/paired/woscap player                             # http://localhost:45830
```

The first live HDMI session through the worker and browser at 60 Mbps had
capture to sent at 45 ms p50 and 61 ms p95, 59 fps. The sender then changed:
each picture goes out in six slices, each as soon as it is packed, and its
threads use SCHED_FIFO (PYRO_RT=0 turns that off). Same replayed gameplay,
60 Mbps, one busy loop as background load, medians of one-second values:

| Sender | Pack p50 / p95 ms | Capture to sent p50 / p95 ms |
|---|---:|---:|
| Before, two runs | 6.1 / 8.6, 6.8 / 11.1 | 37.3 / 47.0, 41.2 / 47.6 |
| Slices | 6.8 / 10.6 | 37.0 / 45.0 |
| Slices and priority, two runs | 4.2 / 4.7, 4.5 / 6.2 | 32.0 / 35.5, 33.4 / 37.4 |

1440p30 with real 4K HDMI capture held 30 fps, with the GPU at 20.2 ms and
capture to sent at 44.0 / 46.9 ms. That picture was nearly still, 10 Mbps;
motion at full bitrate is unmeasured. 1440p60 does not fit the GPU.

The 1440p30 browser sessions had 13 loss reports in three minutes, then 31 in
two. No packet was lost. The TV queues loopback packets per CPU, so when the
sending thread moved to another CPU, later packets overtook earlier ones on
the way to the worker. The player ignores packets of a picture once the next
has started. The sending thread now stays on one CPU (PYRO_NO_PIN=1 undoes
that). Replayed 1440p30 at 60 Mbps through the installed worker to the
player's code in Firefox 162, 80 s per run:

| Load on the TV | Incomplete pictures before | After |
|---|---:|---:|
| None added | 2 | 0 |
| Three busy loops, two runs | 6, 8 | 0, 0 |

Firefox's datagram queue was suspected first, as it keeps five datagrams by
default. It lost none of 93600 in a local test with that default. The player
still asks for more. The other senders do not pin their sending threads and
have not been checked for this.

The sender also raises the capture process to SCHED_FIFO. 1440p30, real HDMI,
nearly still picture, three busy loops, two runs each:

| Capture priority | Copy mean ms | Capture to sent p50 / p95 ms |
|---|---:|---:|
| Normal | 15.4 to 15.8 | 45.4 / 51.9, 45.0 / 53.3 |
| Raised | 9.4 to 9.6 | 40.3 / 43.6, 39.8 / 43.2 |

The browser can assemble the next wavelet picture while waiting for the
current one. It entropy-decodes completed slices as soon as slice zero
provides the header, then commits the coefficients only after all six
slices validate. If a picture misses that reordering window, the browser
draws newly refreshed tiles while retaining the last known coefficients and
quantizer for tiles whose reference was lost. It ignores deltas for those
tiles until they arrive whole.
The live wire format is unchanged.

Set `PYRO_PROFILE_DWT=1` on a standalone live sender to log p50, p95 and
maximum GPU intervals for Y, U and V at each of the four transform levels.
The intervals are measured between GPU timestamp markers in dispatch order
and include intervening barriers. Compare with profiling disabled to see
whether the extra markers affect overall GPU time.

From the repo root, run the installed sender and capture module for 15
seconds on the current HDMI input with `tools/dev/tv.sh wavelet-profile
TV_IP 30`. Use `60` to request 60 fps from capture and measure how many
pictures the sender completes. The diagnostic stops active playback and
writes GPU, capture, and UDP logs under `build/pw-hybrid/profile-*`. The UDP
receiver counts pictures seen. Browser decode and presentation are outside
this test.

### Live B5 profile, 2026-12-14

Two 15-second runs used the installed 5/3 sender on the LG B5
(OLED48B5PUA, firmware 33.31.75). The TV captured its current HDMI input,
downscaled to 2560×1440, and sent directly to a PC over UDP with a 40 Mbps
target. The input changed during the 30 fps run and was mostly still during
the 60 fps run. Timing columns give the median of the sender's one-second
p50 and p95 reports. [Raw logs](measurements/b5-1440p-profile.txt)

| Requested fps | Capture fps | Encoded pictures in 15 s | GPU p50 / p95 (ms) | Capture to sent p50 / p95 (ms) |
|---:|---:|---:|---:|---:|
| 30 | 30.10 | 452 (30.1 fps) | 20.3 / 20.5 | 39.6 / 42.6 |
| 60 | 59.92 | 712 (47.5 fps) | 21.0 / 21.4 | 60.3 / 67.3 |

At the 60 fps request, the first level took 10.3 ms for Y, 2.7 ms for U,
and 2.6 ms for V at p50. That is about three quarters of the GPU time.
The GPU p95 exceeded the 16.67 ms budget by 4.7 ms. Saving that much from
first-level chroma alone would require eliminating almost all of its cost.
The PC saw every encoded picture's sequence number in both runs.
Picture completeness, browser playback, and glass-to-glass latency
remain open for the live test.

#### GPU compiler check

`glslangValidator` built the Vulkan 1.1 compute shader with FP16 enabled.
SPIRV-Tools `spirv-val` accepted the module, and the exact SPIR-V bytes
were verified inside the tested `pyro-1440p` binary. Arm Mali Offline
Compiler 2026.5.0 analyzed that module for Mali-G57 r0p1 with the r51p0
driver backend. It reported **32 work registers**, its **100% occupancy**
register tier, **3,280 bytes of shared storage**, and **no stack use**.
The static estimate classified the shader as **load/store-bound**,
with 47.00 load/store cycles and 14.38 arithmetic cycles in the report.
The live timings above come from the B5's Vulkan timestamp queries.
[Compiler report](measurements/b5-dwt53-malioc.txt)

### First-level alternatives

On the B5, the offline sender encoded a 12-picture 1440p gameplay sample
looped to 120 frames, with coefficient prediction. Each case ran twice
in reverse order. These runs omit HDMI, transport and playback.

| Transform and dispatch | Mean GPU ms | Encoder fps |
| --- | ---: | ---: |
| 5/3, baseline | 21.69–21.77 | 44.84–45.61 |
| 5/3, specialize first pass for 8-bit input | 21.31–21.35 | 46.32–46.41 |
| 5/3, also split out interior tiles | 20.92–20.98 | 47.08–47.24 |
| Haar at the first level, 5/3 above it | 8.66–8.78 | 73.69–74.01 |

The first three cases produced byte-identical files at a fixed quantizer.
The Haar comparison used a common 135,000-byte target. Haar runs each
2×2 block independently, with no workgroup scratch or barriers. The
coarser levels still use 5/3 and the client uses the transform identifier
in the picture header to choose the matching inverse. At nearly equal
average bytes, host luma PSNR fell from 44.26 to 42.84 dB on the game
and from 43.46 to 42.21 dB on the four detailed stills. The Haar live
sender requires the browser decoder built from this version.

Offline VMAF at comparable payload rates, using the same rotating
gameplay and still samples at each setting:

| Picture size and payload at 60 fps | Gameplay, 5/3 → Haar first | Stills, 5/3 → Haar first |
| --- | ---: | ---: |
| 1080p, 37–38 Mbps | 98.04 → 95.13 | 94.35 → 91.79 |
| 1440p, 42 Mbps | 95.59 → 92.10 | 92.53 → 89.08 |
| 1440p, 64–65 Mbps | 99.50 → 97.42 | 94.85 → 92.85 |

Each run scored 48 pictures with the VMAF v0.6.1 model at the encoded
resolution. The 1080p inputs were downscaled from the same 1440p inputs.

Selecting tighter rANS tables saved 3.3–5.0% of the encoded bytes when
repacking the same Haar coefficients from these six runs. The table
definitions and bitstream syntax are the same. At a fixed quantizer,
reconstructed pixels are identical. With a bitrate target, rate control
can spend the savings on finer quantization.

In a separate 1440p60 replay at 60 Mbps, the B5 finished 593 pictures
from 600 supplied and held about 60 fps after startup. The browser's
WebAssembly decoder received and decoded all 593 sliced pictures. GPU
p50 was 8.2–8.3 ms during the replay, and client decode measured 6.31 ms
p50 and 7.17 ms p95 on the receiving PC. The HDMI capture attempt
returned LG status 1 before producing any pictures.

Both live modes use Haar for the first level and 5/3 for the coarser
levels by default. Pass wave `54` to the offline benchmark for the same
transform. To compare all-level 5/3 in the live sender, set
`PYRO_FIRST_LEVEL=53` and select `PYRO_DWT=baseline`, `raw` or
`interior`. Set `PYRO_PROFILE_DWT=1` to print per-level GPU times.
For a live diagnostic with an installed sender built from this version:

```sh
tools/dev/tv.sh wavelet-profile TV_IP 60
```

After changing pyro.c or pyro.js, rebuild with browser/build.sh and copy
both files into apps/player/web.

### Compact mode maps and discardable detail trials

Set `PYRO_COMPACT_MAPS=1` on the standalone sender or the live diagnostic
to pack the skip and prediction maps into sparse records. The picture
identifies the map format and needs the updated browser decoder. Native
round trips over saved 1080p and 1440p streams saved 0.38–1.72 Mbps at 60 fps
with the same coefficients. A local sliced UDP replay decoded every
transmitted picture with compact maps.

An offline 1440p trial at a 40 Mbps target retained all coarser bands but
removed all three first-level detail bands. Repacking those bands as a
720p base saved about 26–29% of the measured payload. When upscaled to
1440p, VMAF fell by 18–19 points. Omitting only the finest diagonal band
saved about 2.6–3.4% at a cost of 0.13–0.15 VMAF points. To try that
smaller tradeoff, use `PYRO_FINE_DIAGONAL=0` with the Haar sender or
benchmark. This zeros the band in the existing bitstream. A separate
base and enhancement transport is a different, untested design.

One estimated translation per picture saved about 9% on a pan after
charging for a shift flag per eligible tile. It increased size on two
gameplay clips. The experiment applies a shifted predictor to first-level
Haar luma detail only and stays offline.

An offline local-vector follow-up used one vector per 32×32 luma block. A
sampled SAD search tested even-pixel offsets within ±8 source pixels, applied
winning offsets to the corresponding first-level luma detail tiles, and
repacked the residuals with rANS. The size comparison charged one packed
vector byte per selected block plus a one-bit-per-block map. On the saved
30-frame pan clip it increased size by 0.22%; on gameplay it reduced size by
0.008%. These results are effectively neutral and do not justify the search
cost, so the prototype was removed. No local vectors or per-region detail
allocation are part of the live encoder. Per-region detail allocation remains
a possible future experiment, not a measured result.

## Reproduction

Use the vendored shaders in third_party/pyrowave, Vulkan headers in
build/gpu-mpeg2/include, glslangValidator, GCC, the 32-bit webOS SDK in
WEBOS_SDK and the Mali Offline Compiler in MALIOC. Run from repo root.

```sh
bash tools/diagnostics/pyrowave-hybrid/build.sh
cd build/pw-hybrid
bash ../../tools/diagnostics/pyrowave-hybrid/check.sh
ffmpeg -f lavfi -i testsrc2=size=1920x1080:rate=60 -frames:v 24 -pix_fmt yuv420p -f rawvideo synthetic.i420
ffmpeg -f lavfi -i testsrc2=size=2560x1440:rate=30 -frames:v 12 -pix_fmt yuv420p -f rawvideo large.i420
```

Check TV status first. Use a fresh scratch directory on an idle B5 for
tv, scalar, the two SPIR-V files, LICENSE.pyrowave, both synthetic files
and [bench-tv.sh](bench-tv.sh). Run sh bench-tv.sh there. Copy its four
check-*.pwh files back to the host build directory and rerun check.sh.
That script also tests padded edges, all three modes and a refresh boundary.

For the saved quality comparisons use the [previous sweep](../intra-codecs/pyrowave-sweep.sh)
inputs and results.csv, the JPEG benchmark binary and FFmpeg with libvmaf.
From build/pw-hybrid run

```sh
export VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.x86_64.json
python3 ../../tools/diagnostics/pyrowave-hybrid/compare.py
MATCH_PREDICTION=2 python3 ../../tools/diagnostics/pyrowave-hybrid/compare.py
TILES=1 python3 ../../tools/diagnostics/pyrowave-hybrid/compare.py
./host 1920 1080 60 53 12 2 125000 ../pyrowave-eval/in/game1.yuv game.pwh
./host decode game.pwh game.i420
```

The encoder loops the input if it ends before the requested frame count.
Use VERIFY=1 to decode every rANS block during encoding for correctness
tests. Leave it unset for timing.
