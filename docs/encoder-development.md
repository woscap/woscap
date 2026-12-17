# Implementing a new encoder

Use this guide for a new sender or a substantial change to an existing CPU
or GPU encoder. Start with the [architecture](architecture.md#system-overview),
[media protocol](protocol.md) and [hardware capabilities](tv-capabilities.md#format-checks).
Use the existing JPEG, GPU H.264 or wavelet sender as the reference for the
part of the pipeline you are changing.

## Set a baseline and a frame budget

- Record the target TV, firmware, CPU ISA and userspace ABI. For a GPU path,
  also record the GPU model, driver and the Vulkan features the implementation
  needs. The B5 uses a Cortex-A73 CPU and a Mali-G57 MC1. The stock Mali
  userspace driver is ARM32. Check the actual target before choosing compiler
  flags, shader precision or subgroup operations. [B5 inventory](b5-media-inventory.md) · [LG GPU inventory](research/lg-tv-gpus.md)
- Describe the capture format, stride, resolution and cadence, and identify
  where pixels change layout or cross a process or CPU/GPU boundary. Reuse
  the capture ring and its ownership and timestamp conventions. Count copies,
  scaling and cache synchronization in the performance budget.
- Compare against a current sender on the same input, resolution and cadence.
  Include motion, a pan, fine detail, a pause-to-motion transition and a scene
  cut. At 60 fps, pictures arrive 16.7 ms apart. Pipelined stages can overlap,
  so report sustained output fps and capture-to-client latency separately.

## Use the target's optimized CPU instructions

- Try the best supported SIMD instructions for each hot kernel. On the B5,
  start with integer NEON for NV12 copies and conversion, scaling, transforms
  and coefficient scans. Check the CPU's reported capabilities before using
  a newer extension. Keep dispatch or fallback behavior consistent with the
  CPUs and ABIs the sender supports.
- Build the scalar reference and optimized path. Compare pixels or coefficients
  with known outputs, including padded strides, alignment boundaries, tails
  and extreme values. Check rounding and signedness before timing either path.
- Disassemble the cross-built binary. Verify that the hot loop uses the
  intended vector loads, arithmetic and stores, and look for scalar fallback,
  redundant shuffles or stack traffic. Benchmark different lane layouts or
  unroll factors on the target, using representative buffers and strides.
  Report p50, p95 and the slowest samples because a capture buffer can be
  reused during a long copy. [Arm NEON intrinsics](https://support.arm.com/documentation/101028/0009/Advanced-SIMD--Neon--intrinsics)

For the B5's ARM32 capture scaler, the current build targets Cortex-A73
with `-mfloat-abi=softfp -mfpu=neon`. Use the SDK disassembler on the
compiled module.

```sh
tools/tv-build/run.sh --tools sh -c '$WEBOS_SDK/bin/arm-webos-linux-gnueabi-objdump -dC build/paired/capture-1440p-arm32.so'
```

The 4K-to-1440p scaler uses `vld3.8` and `vld3.16` to load the three
input phases, widening integer arithmetic and `vqdmulh.s16` for rounded
division, and `vst2` to write the two output phases. In a B5 scratch
comparison with byte-identical results, widening the input groups from
8 to 16 bytes improved p50 from 7.87 to 7.13 ms at a 3840-byte stride, but
the worst sample rose from 10.60 to 11.63 ms. Repeat promising kernels with
live HDMI and the sender running before replacing a capture kernel. [Scaler source](../apps/tv/capture/nv12-1440p.hpp)

## Run the Mali Offline Compiler for GPU encoders

Run the Mali Offline Compiler on **every new or changed Mali shader**.
Compile the SPIR-V that the sender actually embeds or loads, with its
release defines and resolved specialization values. Validate the module
against the Vulkan environment the sender targets. Select the matching
Mali core in the compiler report. The B5 compute path targets
`Mali-G57` and Vulkan 1.1.

```sh
spirv-val --target-env vulkan1.1 "$SHADER_SPV"
"${MALIOC:-malioc}" -c Mali-G57 --compute --vulkan "$SHADER_SPV"
```

To check the existing wavelet shaders, run
`bash tools/diagnostics/pyrowave-hybrid/build.sh --shaders-only`.
It writes the reports to `build/pw-hybrid/`. The GPU H.264
[target comparison script](../tools/diagnostics/gpu-mpeg2/malioc-targets.sh)
shows how to check additional Mali cores. [Arm Mali Offline Compiler](https://developer.arm.com/Tools%20and%20Software/Mali%20Offline%20Compiler)

- Compare work registers, occupancy, stack spills and estimated arithmetic,
  load/store and texture costs. On the B5 G57, aim for the 32-register
  full-occupancy tier and check for spills. Retest if a change crosses a
  register tier or moves the bottleneck to another unit.
- Look for ways to keep work independent, fuse passes that write temporary
  results, and reduce overlapping loads, readbacks and barriers. Check
  subgroup width before using lane exchanges. Shared-memory traffic also
  costs load/store bandwidth on Mali. [GPU research notes](research/gpu.md) · [Arm shared-memory guidance](https://support.arm.com/documentation/101897/0400/Compute-shading/Shared-memory)
- Record the compiler version, target, shader hash and report with the
  experiment. Use Vulkan timestamps on the TV to verify the ranking and
  stage times. Also time upload, synchronization, readback and CPU entropy
  coding. Static estimates help explain a result, while live timing shows
  contention and whether the whole sender meets its cadence.

## Wire the sender and decoder

1. Build a file or ring-replay diagnostic under `tools/diagnostics/`.
   Decode the output with an independent reference where available, then
   verify the application decoder. Compare exact output for lossless
   changes and match quality or payload for lossy comparisons.
2. Wire the sender into [worker launch and relay](../apps/tv/stream/media.go),
   [browser codec handling](../apps/internal/protocol/browser_shared.go) and the
   [browser worker](../apps/player/web/worker.js) as needed. Keep capture
   and sender dimensions, cadence, color layout and timestamps aligned.
   Test both sides of any format or capability change with the supported
   client versions.
3. Bound frame allocations and queue depth, and make reference ownership
   and recovery after loss explicit. Check scene cuts, transitions into and
   out of pause, frame-size spikes, missing or reordered packets and stream
   replacement. Validate both average payload and peak picture size so a
   compliant average cannot hide a burst that blocks later pictures.
4. Add the sender and any decoder assets to the normal [package build](build.md)
   and update format checks where applicable. Rebuild and verify the
   packaged ABI and the browser assets from the same revision before
   distribution. [Production dependency map](production-dependencies.md)

## Verify on the actual playback path

Use [testing](testing.md) and the [development commands](development.md).
Run a reproducible replay comparison, then test real HDMI and the paired
browser at the intended resolution, cadence and bitrate. Include audio and
active gameplay. Track capture attempts and discarded buffers, encoded and
drawn fps, packet loss, payload rate and peak picture size. Break p95
latency into capture, encoding, sender pacing, packet delivery, browser
assembly, decoding and drawing. Record which timings measure elapsed
packet arrival and which measure CPU work.

Keep the baseline and candidate test conditions comparable. Record the
model, firmware, source revision, binary hashes, clip or input, and bitrate.
Use the [handoff](handoff.md) for accepted hardware results and distinguish
offline replay from live capture and browser playback.
