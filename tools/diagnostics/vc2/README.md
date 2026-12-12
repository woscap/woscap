# ARM64 VC-2 benchmark

Run `./tools/diagnostics/vc2/build-arm64.sh` from the repository root to
clone the pinned FFmpeg n8.1.2 source and build the encoder using the POC's
existing `localhost/lg-tv-stream-codec-benchmark:latest` Podman image.
The patch adds AArch64 NEON intrinsics to horizontal and vertical Haar
wavelet transforms, with scalar tails and a portable fallback. The build
leaves the wavelet object disassembly in `build/vc2/haar-disassembly.txt`.

Run `./tools/diagnostics/vc2/benchmark.sh [ssh-target] [1080p-nv12-file]`.
The benchmark defaults to synthetic input, 90 frames, 30 fps, four encoder
threads, a 35 Mbps target, and 32×16 slices. It includes NV12-to-I420
conversion and local I/O, excluding upload, capture, and live transmission.
The host decodes the resulting stream to check for errors. Environment
overrides include `FPS`, `THREADS`, `BITRATE`, `SLICE_WIDTH`, and
`SLICE_HEIGHT`.

## LG B5 results

| Slices | Wall time for 90 frames | Throughput | Payload at 30 fps |
| --- | ---: | ---: | ---: |
| 32×16 | 7.141 s | 12.6 fps | 101.3 Mbps |
| 128×32 | 6.248 s | 14.4 fps | 94.3 Mbps |

Both outputs decoded without errors. The 32×16 run also gave identical
decoded frame checksums to a host FFmpeg reference encode. FFmpeg emitted
a strict VC-2 format compliance warning for the tested 1080p30 8-bit
4:2:0 format. The bitrate column reports actual elementary-stream bytes,
before network overhead. No scalar timing baseline was run.
