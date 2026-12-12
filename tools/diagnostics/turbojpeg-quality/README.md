# libjpeg-turbo quality benchmark

Set `TV_IP` to the IPv4 address of the test TV. These commands target
the [diagnostic environment](../../../docs/research/README.md).

This diagnostic compares the SDK's libjpeg-turbo 2.1.4 on the LG B5. Its
libjpeg headers report ABI 80. The baseline calls the same TurboJPEG
function with the same flags as the live sender. The comparison uses
raw planar YUV420, with full-range decoded sample values compared to
the source. The baseline and fast DCT with default Huffman tables
produced byte-identical JPEG streams at quality 50.

```sh
./tools/diagnostics/turbojpeg-quality/run.sh "root@$TV_IP" input.yuv
```

Provide packed 1920x1080 YUV420p frames. Set `WEBOS_SDK` if the SDK
is outside the adjacent POC directory. The test uses temporary files
on the TV and reads a fixed input. Run it with streaming stopped
when measuring encoder cost.

## B5 results

The input consisted of three saved HDMI frames, including two 1080p
crops from larger captures. The test ran one encoder worker and excluded
file I/O and NV12 conversion from encode timing. It discarded the
first iteration from timings. Size and PSNR cover the three source
frames. Logs are in `build/turbojpeg-quality/benchmark.lSZCAD`.

| DCT | Huffman | Y/C quality | Mean encode | Total JPEG bytes | Largest JPEG | PSNR |
| --- | --- | --- | ---: | ---: | ---: | ---: |
| Fast, current sender | Default | 50/50 | 19.63 ms | 176755 | 69082 | 44.25 dB |
| Accurate | Default | 50/50 | 22.49 ms | 176832 | 69144 | 44.26 dB |
| Fast | Optimized | 50/50 | 39.57 ms | 123856 | 52764 | 44.25 dB |
| Accurate | Optimized | 50/50 | 42.28 ms | 123927 | 52751 | 44.26 dB |
| Fast | Optimized | 65/65 | 39.53 ms | 148608 | 65645 | 45.66 dB |
| Fast | Optimized | 65/40 | 39.71 ms | 145375 | 64485 | 45.14 dB |

Separate chroma quality of 40 saved about 2.2% over 65/65 with
optimized Huffman coding. Luma PSNR stayed at 44.88 dB. U PSNR fell
from 47.08 to 45.02 dB and V PSNR from 48.64 to 46.51 dB. These
three frames do not establish live throughput or motion-scene peaks.

## NEON dispatch check

An ABBA run on the B5 used the same saved frames and exact Q50 sender
call with the SDK's 32-bit library. Normal SIMD dispatch took
19.62 and 19.51 ms. Setting `JSIMD_FORCENONE=1` took 33.87 and
32.84 ms. All four runs produced the same JPEG SHA-256. This tests
the net effect of SIMD dispatch in the library. It does not break
down DCT, quantization, or entropy coding costs. Raw timings are in
`build/turbojpeg-quality/neon-ab.log`.

## 32-bit versus AArch64

An ABBA comparison ran the same raw planar input, TurboJPEG API call,
settings and benchmark code on the B5. Both builds use libjpeg-turbo
2.1.4 and ABI 80. The ARM32 build is the SDK's shipped dynamic
library. The AArch64 build links upstream release commit
`8162eddf041e0be26f5c671bb6528723c55fed9d` statically, with SIMD
enabled and `-mtune=cortex-a73`. Toolchain and build settings can
therefore contribute to the measured difference.

| Quality | ARM32 mean | AArch64 mean | Saved |
| --- | ---: | ---: | ---: |
| 50 | 19.56 ms | 15.07 ms | 4.50 ms |
| 60 | 19.64 ms | 15.33 ms | 4.31 ms |
| 65 | 19.67 ms | 15.30 ms | 4.37 ms |

For each quality, all four runs produced the same JPEG SHA-256. Input
was three saved HDMI frames, loaded before the encode timer. These
results do not include the interprocess handoff or contention between
live workers. Raw results are in `build/turbojpeg-quality/abi-ab.log`.

## AArch64 optimized Huffman

The same libraries and saved frames were retested through the raw
libjpeg API with fast DCT. The table averages two runs per build.

| Quality and coding | ARM32 | AArch64 | Total bytes |
| --- | ---: | ---: | ---: |
| Q50, default | 19.81 ms | 15.71 ms | 176755 |
| Q50, optimized | 40.00 ms | 27.37 ms | 123856 |
| Q65, default | 20.06 ms | 15.46 ms | 199494 |
| Q65, optimized | 39.90 ms | 28.00 ms | 148608 |

Both builds produced byte-identical JPEGs for each configuration.
The slowest measured optimized AArch64 frame took 32.18 ms.
Optimized coding still adds a statistics pass to build per-image
Huffman tables. The benchmark used one worker and excluded handoff,
UDP, and contention. Raw results are in
`build/turbojpeg-quality/huffman-abi-ab.log`.
