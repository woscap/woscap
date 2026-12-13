# Same-position temporal tiles

This offline encoder and decoder take 1920×1080 NV12. Every 64×64 tile
either copies the corresponding tile from the previous reconstruction,
codes its same-position residual, or codes intra against a constant.
Both coded modes use the same scalar integer 8×8 DCT, uniform quantizer,
and sparse coefficient coding. The first picture is intra and each tile
gets an independent refresh every 30 frames. The file format has a
single quantizer and length-prefixed frames. Motion search is opt-in.
The prototype has no rate control.

Build and run from the repository root.

```sh
tools/dev/container.sh exec cc -pthread -O3 -std=c11 -Wall -Wextra -Werror \
  tools/diagnostics/temporal-tiles/codec.c -o build/temporal-tiles
tools/dev/container.sh exec build/temporal-tiles encode input.nv12 output.ttr 32
tools/dev/container.sh exec build/temporal-tiles decode output.ttr decoded.nv12
```

Quantizer steps run from 1 to 255. Append `copy-intra` to the encode
command to disable residuals, `intra` to disable temporal prediction,
or `motion` to enable a shifted-reference residual candidate.
`fast-motion` uses the sampled luma error to choose one inter predictor
before encoding its residual.
The encoder verifies every serialized frame against its reconstruction.
Reported encode times exclude this verification and file I/O. The
decoder reads a complete file from the first picture. Live framing,
loss recovery, and rate control would need their own tests.

## Pipeline comparison with the B5 x264 profile

H.264 defines the bitstream and the decoder's reconstruction rules.
x264 is the encoder that chooses what to put in that bitstream. The
x264 column describes the B5's four-thread ultrafast/zerolatency profile
and the corresponding desktop replay settings.

| Stage | H.264 encoded by x264 | Custom codec | Rationale and tradeoff |
| --- | --- | --- | --- |
| Input and work units | The TV's shared NV12 capture ring feeds H.264 slices of 16×16 luma macroblocks. Slice threads work on the same picture. | The offline NV12 input is split into 64×64 tiles. Workers share batches of tiles and append results in raster order. | Coarse, independent tiles simplify worker scheduling and per-tile refresh. One mode and motion vector for a larger area limit how precisely we can model mixed motion. |
| Inter prediction | A previous reconstructed picture supplies the predictor. This profile runs a fast 16×16 search and can use a predicted motion vector for P-skip when no residual needs to be sent. | Copy reuses the same position. A separate residual mode can use that position or a shifted reference tile. The ±16-pixel search uses even luma offsets, which gives integer offsets on the NV12 chroma grid. | Same-position copy makes unchanged regions cheap. Even offsets let us avoid chroma interpolation, at the cost of missing odd-pixel luma motion. |
| Intra prediction | Spatial predictions use already reconstructed neighbors in the current picture. An intra refresh progressively replaces reference-dependent areas. | Intra predicts from a flat level of 128. The first picture is intra and each tile is refreshed once per 30 frames. | The flat predictor keeps tiles independent during encoding. A good spatial predictor can leave less residual energy on smooth surfaces or near edges. |
| Mode evaluation | This fast preset estimates block error and motion cost, including a fast P-skip test. x264 can choose a mode before doing a complete final encode. | A copy trial gives an initial cost. In fast-motion mode, sampled luma error chooses one inter predictor, and inter and intra compete on reconstructed error plus a weighted byte count. | The custom score directly includes quantization error, but requires transform and reconstruction work for trial blocks. Early termination retains the score and avoids the rest of a trial once it cannot win. |
| Residual transform and quantization | This profile uses H.264's 4×4 integer residual transform and quantization. | An 8×8 integer DCT and a uniform, fixed quantizer encode the residual, including the residual against the flat intra predictor. | The separable 8×8 DCT established a simple baseline for motion and threading. Smaller blocks and spatial prediction give x264 different ways to handle local detail. |
| Bitstream and reconstruction | CABAC codes modes, motion and quantized coefficients. x264 reconstructs and applies the in-loop deblocking filter before using a picture as a reference. | Sparse coefficient bytes and tile modes are packed first, then compressed per frame with Zstandard when useful. The inverse DCT produces an unfiltered reference. | Frame-level Zstandard let us improve quality at the same bitrate without replacing our coefficient layout. H.264's coding is specific to block syntax, and its filter improves the reference around block boundaries. |
| Rate and delivery | A two-frame VBV controls bursts near the configured bitrate. Framed UDP carries complete access units through the live pipeline. | A single quantizer is selected offline. TTR3 frames have lengths and can be replayed from a file. | Fixed quantization makes the effects of each experiment easy to compare. It allows large startup frames and varying rate across clips. Live pacing, rate control, and loss recovery still need integration. |

See the [H.264 specification](https://www.itu.int/rec/T-REC-H.264),
[x264 mode analysis](https://github.com/mirror/x264/blob/master/encoder/analyse.c),
and the [B5 x264 measurements](../../../docs/research/playback.md#software-x264-at-1080p60).

## Picture quality at the same bitrate

Build with `-DTTR_ZSTD` and link `-lzstd` to enable the optional
`--zstd` encode flag. The build needs Zstandard development headers and
the library. TTR3 compresses each frame's existing coefficient payload
independently at Zstandard level 1 and stores the raw payload if that
is smaller. The high bit of the frame length marks a compressed
payload. TTR1 and TTR2 streams use their existing format.

The 90-frame pan was encoded with `fast-motion` and four workers for
the compressed runs. Rate is the custom bitstream payload at 30 fps.

| Packing | Quantizer | Mbps | Decoded PSNR (dB) | Peak frame bytes |
| --- | ---: | ---: | ---: | ---: |
| Original | 48 | 17.959 | 34.20 | 244,138 |
| Zstandard | 48 | 5.662 | 34.20 | 70,583 |
| Zstandard | 20 | 16.827 | 39.41 | 189,099 |
| Zstandard | 19 | 17.955 | 39.68 | 200,091 |
| Zstandard | 16 | 22.194 | 40.61 | 238,682 |

The Q48 reconstructions matched byte for byte. The Q19 encode improved
PSNR by 5.48 dB at essentially the same bitrate and measured 14.39 ms
p95 on the desktop with four workers, including frame compression.
These results use the desktop build and the saved pan. The B5 build
and live behavior with TTR3 have yet to be measured.

## Desktop replay

Thirty frames each from the existing `build/jpeg-tiles/clip-menu.nv12`
and `clip-pan.nv12` captures. Rates are payload averages projected at
30 fps, and PSNR averages cover all three planes. These are fixed
quantizer runs. The x264 comparison uses ultrafast, zerolatency, four
threads, a 20 Mbps VBV cap with a 1,333 kbit buffer, CABAC, deblocking,
and intra refresh. The JPEG comparison uses the existing offline
`jpeg-bench --mode tiles --huffman cached` path at fixed JPEG quality.

| Clip | Codec | Mbps at 30 fps | PSNR (dB) | Prototype encode p95 (ms) |
| --- | --- | ---: | ---: | ---: |
| Menu | Temporal Q16 | 10.01 | 40.49 | 66.14 |
| Menu | Copy + intra Q16 | 8.83 | 39.23 | 36.80 |
| Menu | Intra-only Q16 | 129.80 | 39.28 | 33.90 |
| Menu | Tiled JPEG Q55 | 4.56 | 41.04 | |
| Menu | x264 | 15.28 | 48.78 | |
| Pan | Temporal Q32 | 59.96 | 36.61 | 65.32 |
| Pan | Copy + intra Q32 | 60.69 | 35.83 | 35.90 |
| Pan | Temporal Q88 | 19.44 | 30.94 | 52.50 |
| Pan | Copy + intra Q88 | 19.90 | 30.37 | 30.27 |
| Pan | Tiled JPEG Q35 | 24.39 | 37.74 | |
| Pan | x264 | 15.60 | 48.28 | |

Tile reuse sharply reduced bitrate on the menu relative to the
prototype's intra-only mode. Residuals raised pan PSNR by 0.57 dB near
20 Mbps while increasing p95 encode time by 22.23 ms. The prototype's
169,534-byte peak frame on that run would take about 14.7 ms to pace
at 92 Mbps before transport overhead. TV-side timings were not measured.

## Bounded motion search

The search tests whole-tile translations within ±16 luma pixels using
sparse luma SAD at step sizes of 8, 4, and 2 pixels. Even offsets keep
the NV12 chroma samples aligned. The encoder evaluates one shifted
residual alongside its existing candidates and accounts for the two
vector bytes when choosing a mode. Motion streams use the TTR2 header.
The decoder also accepts the earlier TTR1 streams.

| Clip | Mode | Mbps at 30 fps | PSNR (dB) | Desktop encode p95 (ms) |
| --- | --- | ---: | ---: | ---: |
| Pan | Same-position Q88 | 19.44 | 30.94 | 52.46 |
| Pan | Motion Q88 | 11.38 | 31.00 | 74.52 |
| Pan | Motion Q48 | 19.57 | 34.37 | 88.64 |
| Slow pan | Same-position Q64 | 18.06 | 32.33 | 60.18 |
| Slow pan | Motion Q64 | 16.57 | 32.26 | 81.25 |

Each replay uses 30 frames. The slow pan comes from
`build/jpeg-tiles/clip-slowpan.nv12`. At roughly 20 Mbps, enabling
motion and lowering the quantizer improved pan PSNR by 3.44 dB, with
36.18 ms more p95 encode time on the desktop. The slow pan showed much
smaller savings. The extra time includes both vector search and a further
transform and reconstruction trial per tested tile.

## Single-residual motion selection

`fast-motion` transforms the shifted residual if the search improves
sampled luma SAD. Otherwise it transforms the same-position residual.
Copy and intra remain available for the final rate-distortion choice.
Both motion policies use the same TTR2 format.

Append `--workers N` to the encode command to use one through four
workers, including the calling thread. Workers share batches of tiles
within each frame and read the same previous reconstruction. The
encoder packs their results in raster order before advancing the
reference. The default is one worker.

| Clip | Quantizer | Full / fast Mbps | Full / fast PSNR (dB) | Full / fast p95 (ms) |
| --- | ---: | ---: | ---: | ---: |
| Pan | 48 | 19.57 / 19.53 | 34.37 / 34.31 | 86.68 / 61.77 |
| Slow pan | 64 | 16.57 / 16.95 | 32.26 / 32.14 | 80.44 / 59.01 |
| Menu | 16 | 10.01 / 9.84 | 40.49 / 40.27 | 66.60 / 64.35 |

The pan fell by 24.91 ms p95 on the desktop. The menu picked few shifted
residuals in the full search, which limited the work the fast policy could
save. Encoder reconstruction checks and standalone decoding passed on
all three clips.

## External wavelet references

[DSV2](https://github.com/LMP88959/Digital-Subband-Video-2) is a
one-reference, forward-predicted wavelet codec. Upstream revision
`1f00a67fc0f699aefb040e22b70f72f329171106` was built unchanged with
`cc -O3 -o dsv2 src/*.c`. The same 30-frame pan was repacked from NV12
to planar 4:2:0 in Y4M using FFmpeg, then encoded with the following
settings.

```sh
./dsv2 e -y -inp=pan-dsv.y4m -out=pan.dsv -y4m=1 -nfr=30 -qp=85 -effort=0 -gop=30
./dsv2 d -y -inp=pan.dsv -out=pan-dsv-decoded.y4m -y4m=1 -out420p=1
```

Effort 0 produced 11.71 Mbps and 45.67 dB PSNR in 3.54 seconds of desktop
encode wall time. Effort 4 produced 11.77 Mbps and 45.70 dB in 4.54
seconds. These are whole-run wall times and include file I/O. The
comparison measures complete encoders, with differences in prediction,
quantization, filtering, and packing as well as transform choice.

[TAV](https://github.com/TSVM-Project/TAV-video-codec) describes large
spatial wavelet tiles, subband quantization, and embedded zero-block
coding. Its documented temporal mode transforms across a group of
pictures, typically 20 frames, so its buffering matters for interactive
preview. TAV was reviewed as a design reference and was not benchmarked.

## Desktop compiler comparison

The Fedora 45 development container reported GCC 16.2.1 (Red Hat
16.2.1-3) and Clang 23.1.6 (Fedora 23.1.6-1.fc45). Each build used
`-O3`, with `-march=native` added for the native column. Single runs
were pinned to logical CPU 0 on the i7-12700K. The prototype used
`fast-motion`, quantizer 48. DSV2 used effort 0, QP 85, and GOP 30.
All four builds produced byte-identical output within each codec.

| Compiler | Target | Prototype encode p95 (ms) | DSV2 30-frame wall time (s) |
| --- | --- | ---: | ---: |
| GCC 16.2.1 | Generic | 62.73 | 3.525 |
| GCC 16.2.1 | Native | 52.69 | 3.402 |
| Clang 23.1.6 | Generic | 68.14 | 3.154 |
| Clang 23.1.6 | Native | 64.87 | 2.543 |

The DSV2 wall times include I/O and process overhead. This sweep tests
desktop compiler-generated SIMD on one thread.

## Worker scaling

The same 30-frame pan at quantizer 48 in `fast-motion` mode was replayed
offline on the desktop and on the LG B5 with HDMI capture idle. The
desktop binary used GCC 16.2.1 with `-O3 -march=native`. The static TV
binary used the existing ARM64 container's GCC 12.2.0 with
`-O3 -mcpu=cortex-a73`. Both builds used `-pthread`.

| Workers | Desktop median / p95 (ms) | LG B5 median / p95 (ms) |
| ---: | ---: | ---: |
| 1 | 48.93 / 49.40 | 232.77 / 243.95 |
| 2 | 24.52 / 24.83 | 117.61 / 120.98 |
| 3 | 16.39 / 16.78 | 81.25 / 84.72 |
| 4 | 12.55 / 12.90 | 65.63 / 69.07 |

All eight runs produced the same 2,440,909-byte stream at 19.53 Mbps
and matched the pre-worker encoder byte for byte. Timings include
dispatch and packing, and exclude verification, file I/O, capture,
and network I/O.

## Big Buck Bunny on the B5

The bird-on-a-branch excerpt at 00:15–00:18 was replayed from RAM on the
B5 with HDMI capture idle. The static ARM64 build used GCC 12.2.0,
`-O3 -mcpu=cortex-a73`, and Zstandard 1.6.0. The encoder used
`fast-motion --workers N --zstd` at quantizer 10. Encode timing includes
tile packing and Zstandard compression and excludes capture, file I/O,
the reconstruction check, and network transmission.

| Workers | B5 median encode (ms) | B5 p95 encode (ms) |
| ---: | ---: | ---: |
| 1 | 176.82 | 266.05 |
| 2 | 89.85 | 139.26 |
| 3 | 63.92 | 99.53 |
| 4 | 51.98 | 81.84 |

All four B5 streams matched the desktop sample byte for byte. The
four-worker encode alone exceeds the 33.33 ms capture interval even
at the median.

The 90-frame sample averages 17.075 Mbps at 30 fps. At 92 Mbps pacing
its payload accounts for 3.60 ms median and 18.16 ms p95 wire time,
excluding transport overhead. The 564,672-byte initial intra frame
takes 49.10 ms at that pace. The remaining 89 frames each take less
than one 33.33 ms frame interval on the wire.

Source footage: [Big Buck Bunny](https://peach.blender.org/about/),
© 2008 Blender Foundation, CC BY 3.0. The 1080p30 source excerpt was cut
from [Renesas's test-media copy](https://github.com/renesas-rz/media/tree/main/Big_Buck_Bunny).

### B5 encode phase profile

Append `--profile` after the other encode options. The profile reports
mean CPU milliseconds per frame summed across workers. The forward
DCT and inverse DCT/reconstruction estimates sample one block in 16,
rotate the sampling offset across tiles and frames, and subtract a
paired clock measurement. These estimates are part of the candidate
trials and should not be added to the trial totals.

| Phase | Four-worker B5 CPU ms/frame |
| --- | ---: |
| Copy trial | 21.66 |
| Motion search | 3.81 |
| Residual candidate | 90.74 |
| Intra candidate | 104.13 |
| Tile output and reference write | 4.81 |
| Frame packet assembly | 0.25 |
| Zstandard | 2.53 |

The sampled estimates were 74.01 CPU ms/frame for forward DCT and
quantization and 46.51 for inverse DCT and reconstruction. The candidate
totals also cover block preparation, coefficient writing, and the
sampling overhead. In the same binary, wall-clock p95 was 82.04 ms in
the control and 96.68 ms with profiling. Both streams matched the
published desktop sample byte for byte.

### Forward quantization

The forward DCT still uses the same 8×8 basis. Its quantization step
now uses a reciprocal computed once per encode and one exact correction
per coefficient. The correction preserves the original round-to-nearest
integer division, including negative coefficients and ties. The bitstream
format and inverse reconstruction are unchanged.

On the B5, the same four-worker Bunny replay gave these results.

| Measure | Division | Exact reciprocal |
| --- | ---: | ---: |
| Forward DCT and quantization, sampled CPU ms/frame | 71.57 | 37.71 |
| Inverse DCT and reconstruction, sampled CPU ms/frame | 44.78 | 44.42 |
| Unprofiled encode wall time, median ms | 53.23 | 44.60 |
| Unprofiled encode wall time, p95 ms | 82.42 | 68.18 |

The bitstream SHA-256 matched the previous sample on desktop and B5.
The reciprocal also matched integer division at the rounding boundaries
for all 255 supported quantizer steps.

### Early termination of mode evaluation

Each trial has a lower bound on its rate-distortion cost. It includes
the squared reconstruction error so far, the estimated rate cost of
the coefficients already written, one mandatory end-of-block byte
per remaining block, and the motion-vector penalty if applicable.
This bound is checked in batches of four blocks. If it reaches the
current best candidate's cost, the trial cannot win, since the current
best also wins ties. Forced intra refresh and the initial copy trial
still run to completion. Rate in this decision is the existing
pre-Zstandard estimate, so the decision and emitted stream are
preserved. `--profile` reports the stopped trials and blocks skipped
for each candidate type.

Four-worker offline replay on the B5 used the same Cortex-A73 build
settings as the forward-quantization experiment.

| Clip | Before, median / p95 ms | With early termination, median / p95 ms |
| --- | ---: | ---: |
| Bunny, 90 frames, Q10 | 44.41 / 66.75 | 29.56 / 55.33 |
| Synthetic menu pan, first 30 frames, Q19 | 55.81 / 65.36 | 40.53 / 49.88 |

Both output files matched byte for byte. The instrumented Bunny replay
skipped 2,709,452 blocks across all candidate types, including
2,014,600 blocks in intra trials. The uninstrumented timing above
excludes capture and network transmission.
