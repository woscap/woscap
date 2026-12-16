# PyroWave on the LG B5

The later [hybrid encoder experiment](../tools/diagnostics/pyrowave-hybrid/README.md)
reached 77 fps at 1080p and 46 fps at 1440p on synthetic input using a
modified 5/3 shader, scalar quantization and CPU rANS. It uses a separate
bitstream and a soft rate target. The timings below cover the original
PyroWave format.

The 1080p round trip took about 52 ms per picture, above the 16.7 ms
budget for 60 fps. This test excluded capture, transport and display.

The 2025 LG B5 ran PyroWave against its 32-bit stock Mali driver using Vulkan
1.3.283. The headless 34×30 round trip reproduced all samples with compute
decoding. The fragment path exceeded the luma tolerance on 1,012 of 1,020
samples.

The 1080p benchmark used PyroWave revision
`a32b05e03d70826b19d4d11ff74fe166ed74371b` and Granite revision
`53090429539bf3404250d18fe58db971f0907c04`. The 32-bit ARM NEON build used
the stock Mali ICD directly and linked an `arc4random` compatibility wrapper
for the TV's glibc.

Each run used eight warmup frames and 90 measured frames from a rotating
set of synthetic 1920×1080 NV12 inputs. Wall time includes CPU input upload,
GPU encoding, output readback and packetization at a 1,400-byte packet
boundary. The benchmark omitted HDMI capture, network transmission and
desktop decoding. The payload bitrate is projected at 60 fps and excludes
network overhead.

| Target | Average | p95 | Max | Serial throughput | Projected payload at 60 fps |
| --- | ---: | ---: | ---: | ---: | ---: |
| 60 Mbps | 52.27 ms | 53.77 ms | 55.09 ms | 19.13 fps | 59.96 Mbps |
| 80 Mbps | 52.76 ms | 54.94 ms | 56.79 ms | 18.95 fps | 79.91 Mbps |

All measured frames exceeded the 16.67 ms budget for 60 fps. This measures
the serial CPU-buffer API path. GPU timestamp instrumentation would help
determine how much time is spent in shader execution versus data movement
and synchronization.

## GPU timestamp profile

An instrumented rerun used the same inputs and rate budgets. GPU timings
are averages across both runs, including warmup. The compute interval
contains the individual shader stages below.

| GPU interval | Average |
| --- | ---: |
| Encode compute | 43.47 ms |
| Quantization | 21.28 ms |
| Wavelet transform | 16.05 ms |
| Rate analysis | 2.81 ms |
| Packing | 2.31 ms |
| Resolve | 0.23 ms |
| Input copy | 6.61 ms |
| Output copy | 0.11 ms |

Mean wall time was 52.55 ms at 60 Mbps and 53.15 ms at 80 Mbps.
CPU-side upload preparation and submission took about 2.9 ms.
Waiting for completion and counting packets took 49.45–50.00 ms,
which overlaps the GPU work. Packetization took 0.19–0.25 ms.
GPU-resident capture could remove some of the input overhead, but the
measured compute interval alone exceeds the 16.67 ms frame budget.

## Precision sweep

The instrumented validator ran the same 1080p NV12 workload at both
60 Mbps and 80 Mbps settings with `PYROWAVE_PRECISION` set to each
upstream mode. GPU intervals are averages across both rate settings.
The fps range reflects the two serial full-path results.

| Precision mode | GPU encode | Quantization | Wavelet transform | Throughput |
| --- | ---: | ---: | ---: | ---: |
| 0, reduced precision | 38.22 ms | 16.28 ms | 15.88 ms | 21.13–21.22 fps |
| 1, default mixed precision | 43.48 ms | 21.27 ms | 16.06 ms | 18.97–19.15 fps |
| 2, full FP32 storage | 54.30 ms | 21.29 ms | 26.85 ms | 15.76–15.85 fps |

Mode 0 saved 5.26 ms of compute relative to mode 1, primarily in
quantization. Input copy stayed at about 6.60 ms. The sweep measured
speed and packet sizes. It did not assess decoding quality for the
reduced-precision mode or isolate hardware FP16 instruction throughput.

## Quantization shader experiments

The validator ran 90 measured synthetic 1080p NV12 frames after eight
warmup frames at each of the 60 and 80 Mbps budgets. All runs used
precision mode 0 and evaluated the same quantizer candidates. GPU
intervals are averages across both budgets. Throughput measures the
serial CPU-buffer encode and packetization path.

| Shader | GPU quantization | GPU wavelet | Total GPU encode | Throughput |
| --- | ---: | ---: | ---: | ---: |
| Stock embedded SPIR-V | 16.28 ms | 15.88 ms | 38.20 ms | 21.10–21.26 fps |
| Stock source, rebuilt with glslang | 16.29 ms | 15.89 ms | 38.24 ms | 21.09–21.24 fps |
| Integer distortion arithmetic | 18.85 ms | 15.89 ms | 40.87 ms | 20.01–20.04 fps |
| Fused cost reduction | 15.12 ms | 15.88 ms | 37.05 ms | 21.62–21.83 fps |

The [fused patch](../tools/diagnostics/pyrowave-quant/fused-cost.patch)
uses floating-point multiplies by exact powers of two and combines the
sign and magnitude costs before the subgroup reduction. It saved 1.17 ms
of quantization and 1.17–1.26 ms of wall time against the compiler-matched
control. The [integer patch](../tools/diagnostics/pyrowave-quant/integer-distortion.patch)
increased quantization time by 2.56 ms.

For each rate budget, all variants matched the decoded checksum and
luma MSE of the last measured frame. The payload averages also matched
at the reported precision. The quality check covers one decoded
synthetic frame per budget. The logs are in
`build/pyrowave-profile/quantization.log` and
`build/pyrowave-profile/quantization-fused.log`.
