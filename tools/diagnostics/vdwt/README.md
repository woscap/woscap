# Wavelet and OpenAPV trials on the LG B5

The B5 missed both live targets with [VDWT c8b4801](https://github.com/niko3x/vdwt/tree/c8b48015819ab8e5be375eda465fbd5af16c1ff5).
It is a real CPU codec. The Git checkout had only main, two local Rust crates,
no external Cargo dependencies or build scripts, and no GPU encoder. The CLI
can spawn ffmpeg for non-Y4M input. This was a source review and functional
check, not a security audit. The upstream license offers AGPL-3.0-only,
PolyForm Small Business or commercial terms. Review those before integration.
The beta bitstream is subject to change and browser playback would need a decoder.

The realtime path estimates motion against the reconstructed reference, warps
it with a mesh, transforms the residual, selects quantizers from band statistics,
range-codes bands and reconstructs the reference. Rate control can drop bands
or repeat pictures. The CLI buffers six pictures, so a live sender would need
to use the library directly. The queue limit below controls bits, not latency.

## CPU measurements

Offline on the physical B5, static AArch64 NEON release, four threads. First
24 pictures of gpu-mpeg2/game1 at 60 Hz and 16 of gpu-1440/clips/game1 at
30 Hz. The latter is upscaled gameplay. These are short tests including startup,
excluding capture, conversion, network, playback and CLI read-ahead.
Times come from the encoder's stage timers. PSNR is pooled luma from FFmpeg
after decoding, not the CLI's mean of per-picture dB.

| Picture | Target Mbps | Actual Mbps | Encode ms | Entropy ms | PSNR Y dB |
|---|---:|---:|---:|---:|---:|
| 1080p | 40 | 39.69 | 139.97 | 20.62 | 43.64 |
| 1080p | 12 | 11.77 | 122.84 | 8.65 | 39.28 |
| 1440p | 40 | 39.86 | 241.31 | 36.49 | 45.38 |
| 1440p | 12 | 11.86 | 209.17 | 15.30 | 41.06 |

All four streams matched the x86-64 AVX2 release by SHA-256. Upstream release
tests on x86 passed 130, ignored 7. A separate 1080p40 Mbps trial took
134.73 ms (four threads, p95 155.76 ms) and 136.95 ms (three). The four-thread
breakdown was 7.08 ms global motion, 37.98 mesh, 15.52 prediction, 23.44
transform, 15.87 quantization, 20.05 entropy and 14.77 reconstruction.
One picture repeated and five shed bands. This does not independently
validate upstream's HEVC comparisons on drone footage.

## Throughput cross-check

[Upstream Orange Pi measurements](https://github.com/niko3x/vdwt/blob/c8b48015819ab8e5be375eda465fbd5af16c1ff5/DESIGN.md#L954-L974)
include 67 static repeats in the 19.8 ms average at 720p, 600 kbps.
The same document reports 45.2 ms at 600 kbps in its realtime tier table.
The source revision, content and settings matter.

On the B5, feed 60 frames of FFmpeg testsrc2 at 60 Hz twice through one
Y4M pipe to the unmodified ARM CLI, four threads, --realtime. Measure
120 divided by elapsed seconds from /proc/uptime around the pipeline.
Use --max-delay 1.5 at 600 kbps and 1 at 40 Mbps. The held case prepends
67 copies of picture one to the first 53 pictures. Only 43 were encoded
as repeats. Its input producer also launched cat for each extra copy.

| Source | Target / actual Mbps | Encoder ms/input | Wall seconds | Input fps |
|---|---:|---:|---:|---:|
| 720p motion | 0.6 / 0.601 | 43.76 | 5.94 | 20.20 |
| 720p held | 0.6 / 0.395 | 27.05 | 4.95 | 24.24 |
| 720p motion --no-guide | 0.6 / 0.600 | 36.75 | 5.10 | 23.53 |
| 720p motion | 40 / 22.04 | 57.58 | 7.60 | 15.79 |
| 1080p motion | 40 / 39.12 | 111.76 | 14.88 | 8.06 |

No frames skipped. Motion runs had zero repeats. Wall time includes the
producer, process startup, pipe I/O, metrics and output to temporary storage.
It excludes transfer to the TV, live capture, transport and playback.
The realtime CLI times successive blocking encode calls, with parallelism
inside each call. Its reciprocal is an encoder-only throughput estimate.
For a pipelined sender measure completion rate and latency separately.
Our [H.264 measurements](../../../docs/research/1440p.md) include 60 fps
with 22 ms mean arrival-to-coded latency.

## Initial quantizer replay

The offline backend replaces quantize_row_stats through a record/replay
adapter. It processes actual I and P frame coefficients with the per-band
Q16 reciprocal and bias, 128 samples per 16-lane subgroup, and returns signed
32-bit levels plus packed nonzero counts and magnitude bit lengths. A chunk
has at most 128 nonzeros and 1920 bits, so the halves cannot overflow.
The shader uses linear buffers and no shared memory. Mali Offline Compiler
2026.5 on G57 reported 23 work registers, full occupancy, no spills, LS bound.

On the B5, 52,248 padded chunks took 8.528 ms per two-picture dispatch
(4 warmups, 40 measured, GPU timestamps), or **4.264 ms per picture**.
Every returned level and statistic matched the scalar Rust implementation.
Re-encoding with the returned values matched both the trace and unmodified
encoder byte for byte. The two-picture stream decoded successfully.
SHA-256 was 1fe30a17446db29da94a428e914683fdc5536276b4d2a454cda7a5bb69b8f54f.

This measures a kernel, not a complete GPU encode. Packing, readback, band
maps, isolated coefficient removal, significance pyramids and all other
stages are outside this time. The CPU quantization timer includes more work.
The 32-bit Vulkan driver also needs a bridge to the 64-bit encoder.

## Integrated Vulkan encode on the B5

The [Rust adapter](gpu.rs) and [Vulkan worker](worker.c) process successive
pictures in the actual upstream encoder. The 64-bit A73 process shares one
DMA buffer with a persistent 32-bit process using the stock Mali driver.
Each plane's forward residual transform runs on Vulkan while the CPU builds
the prediction guide. The CPU reads the coefficients for rate control.
The GPU quantizes the resident coefficients in place and writes packed
statistics. The CPU processes band maps, entropy, and dequantization.
The optional GPU inverse transforms dequantized bands before the CPU adds
the prediction. Motion estimation and compensation remain on the CPU.
Frames depend on reconstructed references. This prototype overlaps work
within a frame and does not pipeline successive frames.

B5, four threads, realtime, default guide, 12 Mbps target, one frame of
rate-control queue, 60 FFmpeg testsrc2 pictures at 1920×1080 and 60 Hz.
Wall fps counts completed pictures over elapsed process time on the TV,
including startup, file I/O, metrics, frame logging and GPU initialization.
Mean and p95 cover encoder calls. No repeats or skips. Capture, transfer
to the TV, network and display are excluded.

| VDWT_GPU | GPU stages | Wall fps | Mean ms | p95 ms |
|---|---|---:|---:|---:|
| cpu | None | 9.09 | 98.26 | 113.42 |
| d | Forward transform | 6.83 | 134.19 | 146.54 |
| dq | Forward and quantization | 6.44 | 143.57 | 153.13 |
| dqi | Forward, quantization and inverse | 4.90 | 192.71 | 202.85 |

The four streams matched unmodified upstream x86 output at 11.97 Mbps.
SHA-256 was c1c3aa583c59529238eb6926e1a78121c47e9bfb29ce30cb2f144d362ad179ce.
The B5 decoded all 60 pictures. A separate four-frame dqi encode with
--recon matched the B5 decoder and unmodified desktop reconstruction byte
for byte. At 2560×1440, 30 Hz, 24 pictures, the CPU ran at 5.29 fps
(160.64 ms mean), dqi at 2.78 fps (333.04 ms). Both streams matched the
desktop reference and the TV and desktop decoders produced identical Y4M.

### What limited throughput

The initial column shader ran adjacent lanes down a strided column. GPU
time was about 120 ms per transform. Scheduling nearby columns together
cut that to 74 ms. [Streaming columns](column.comp) with adjacent lanes
on adjacent samples and the lifting steps in registers reached 44 ms.
Specializing the [horizontal pass](lift.comp) brought the dqi run to
41.46 ms forward and 42.31 ms inverse. The [band shader](band.comp)
took 4.76 ms. All five shaders used at most 32 registers without spills
in Mali Offline Compiler 2026.5 for G57.

These three GPU intervals consume 88.53 ms per picture on the same GPU.
Even if all CPU work could overlap, that leaves about 11.3 fps at this
measured GPU service rate. CPU packing, synchronization, readback and
remaining stage work also cost time. In particular, quantization including
the CPU work took 23.47 ms versus 13.81 ms on CPU alone. Further offloading
motion search to this GPU would compete with those stages. Prioritize
the existing H.264 path on the B5.

### Repeat the integrated trial

Use the pinned upstream checkout, the cross toolchain below, glslangValidator
and MALIOC pointing to the offline compiler. From the repository root run

```sh
RUSTFLAGS="-C target-cpu=cortex-a73" bash tools/diagnostics/vdwt/build-gpu.sh
ffmpeg -f lavfi -i testsrc2=size=1920x1080:rate=60 -frames:v 60 build/vdwt-gpu/test.y4m
```

After checking TV status, use a fresh temporary directory on an idle B5.
Place vdwt, worker, all five SPIR-V files, test.y4m and [bench-tv.sh](bench-tv.sh)
there. Run `sh bench-tv.sh >bench.log 2>&1` in that directory. The test
writes its own cpu.vdwt, out.vdwt and frames.csv. Copy back the log and run
`python3 tools/diagnostics/vdwt/summary.py build/vdwt-gpu/bench.log`.
For the 1440p trial generate 24 frames at 2560x1440:rate=30 and use the
same encode arguments with cpu and dqi. Use one resolution per process.
The GPU hooks target realtime lossy 9/7, three planes and no wavelet packets.
All trials here used synthetic inputs. No TV app changes are required.

## Parallel entropy coding

The main encoder already runs independent range coders per band. Upstream
also has a separate VDRT bitstream with fresh contexts per horizontal tile.
On the B5, using the same 60-picture synthetic 1080p input as the integrated
trial, run the original ARM binary with `rt-encode test.y4m trial.vdrt
--bitrate 12M --threads 4 --max-delay 1 --tile-roots N`. Wall time includes
reading the entire input, metrics and writing output. All streams decoded
with rt-decode, no simulated losses or repeated frames.

| N | Tiles/frame | Wall fps | Encode ms | Entropy timer ms | Mean Y dB |
|---|---:|---:|---:|---:|---:|
| 1 | 18 | 13.13 | 65.85 | 14.44 | 37.66 |
| 2 | 9 | 13.02 | 67.08 | 15.38 | 37.93 |
| 4 | 5 | 13.42 | 64.99 | 14.25 | 38.11 |

VDRT changes prediction, lifting and refresh too. Its entropy timer includes
packetization, rate-model updates and reference downsampling. Isolate
code_tiles before attributing costs to the range coder. Even removing that
entire timer from the five-tile serial frame loop leaves 50.74 ms per input.

## Other candidates

* [PyroWave](../../../docs/pyrowave-benchmark.md) upstream HEAD still matched
  a32b05e at review. The best B5 trial took 37.05 ms GPU compute alone at
  1080p. Its wavelet and quantizer alone took 15.88 and 15.12 ms. Removing
  upload cannot close the gap. The [1440p study](../../../docs/research/1440p.md)
  found no quality advantage over JPEG. Revisit for a changed transform or
  stronger GPU. For this B5 prioritize the existing H.264 intra decisions.
* [OpenAPV 3f02913](https://github.com/AcademySoftwareFoundation/openapv/tree/3f0291391dbb1fbc27229b2543aad4ce778b0d72)
  accepts custom rates. [Samsung's 202 Mbps LQ at 1080p60](https://developer.samsung.com/mobile/apv.html)
  is a recording configuration. On the same 24 frames on the PC, fastest ABR
  requested at 40 and 80 Mbps averaged 68.64 and 91.72 Mbps. Startup matters
  on short clips. At maximum QP 63, fastest and medium still used 56.58 and
  56.18 Mbps here. These are empirical results, not specification minima.

| 1080p60, 24 frames | Mbps | PSNR Y dB |
|---|---:|---:|
| VDWT realtime | 39.69 | 43.64 |
| Whole JPEG optimized Huffman Q47 | 39.77 | 40.47 |
| OpenAPV fastest QP44 | 77.87 | 39.41 |
| OpenAPV medium QP43 | 77.81 | 39.59 |
| Whole JPEG optimized Huffman Q79 | 78.13 | 43.81 |

Use FFmpeg to convert sample.y4m to yuv422p10le Y4M with -strict -1.
Build OpenAPV Release and use oapv_app_enc -i input.y4m -m 4 --preset medium
-q 43 -o out.apv, then oapv_app_dec -i out.apv -o out.y4m. Override the
decoder's 30 Hz Y4M header with -r 60 before its input, convert to yuv420p
and score with psnr. For JPEG use intra-codecs/encode-turbo on the original
NV12 with optimize and decode to raw yuvj420p, scoring the unchanged bytes
as yuv420p. This compares complete format choices including chroma overhead,
not the live adaptive tile sender. No B5 APV timing was attempted.

## Reproduce

Use the pinned checkout in build/vdwt, Rust 1.88 with the aarch64-unknown-linux-musl
target, the webOS SDK, Vulkan headers, glslangValidator and the local gameplay
captures. From the project root run

```sh
(cd build/vdwt && cargo test --release --frozen && cargo build --release --frozen &&
 RUSTFLAGS="-C target-cpu=cortex-a73" cargo build --release --frozen --target aarch64-unknown-linux-musl)
ffmpeg -f rawvideo -pix_fmt nv12 -s 1920x1080 -r 60 -i build/gpu-mpeg2/game1.nv12 \
  -frames:v 24 -pix_fmt yuv420p build/vdwt/sample.y4m
ffmpeg -f rawvideo -pix_fmt nv12 -s 2560x1440 -r 30 -i build/gpu-1440/clips/game1.nv12 \
  -frames:v 16 -pix_fmt yuv420p build/vdwt/larger.y4m
bash tools/diagnostics/vdwt/trace.sh
glslangValidator --target-env vulkan1.1 -V tools/diagnostics/vdwt/quant.comp -o build/vdwt-trace/quant.spv
"$WEBOS_SDK/bin/arm-linux-gcc" -O3 -Ibuild/gpu-mpeg2/include tools/diagnostics/vdwt/replay.c -ldl -o build/vdwt-trace/replay
```

Check TV status per project instructions. In an idle B5 temporary directory
run the ARM binary with each input and rate, for example
`./vdwt encode sample.y4m out.vdwt --threads 4 --realtime --bitrate 40M --max-delay 1`.
For GPU testing run ./replay alongside rows.bin and quant.spv, then bring
levels.bin back to build/vdwt-trace. Keep the trace and replay single-threaded
so rows are consumed in the same order. Use a fresh trace for every input.

```sh
cd build/vdwt-trace
VDWT_REPLAY=1 target/release/vdwt encode ../vdwt/sample.y4m gpu.vdwt --frames 2 --threads 1 --realtime --bitrate 40M --max-delay 1
cmp gpu.vdwt trace.vdwt
../vdwt/target/release/vdwt decode gpu.vdwt decoded.y4m
```
