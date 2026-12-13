# Intra-only codec comparison at 1440p (2026-12-11)

These scripts ask one question: which still-image format beats JPEG at matched bytes per
picture for an MJPEG-style 1440p stream? Every picture is coded on its own. All runs
happen on the PC in the dev image (`tools/dev/container.sh exec`, or `shell` for GPU tools).
Results and conclusions are in
[the codec study](../../../docs/research/1440p.md).

| Script | What it compares | Output |
| --- | --- | --- |
| `pyrowave-sweep.sh` | PyroWave against whole-frame JPEG (cached Huffman, with and without deblocking) | `build/pyrowave-eval/results.csv` |
| `jpegli-sweep.sh` | jpegli against libjpeg-turbo, both with optimized Huffman | `build/jpegli-eval/results.csv` |
| `sweep.py` | AVIF (libaom all-intra), HEIC-style (x265 all-intra), x264 all-intra and pruned tool sets, against libjpeg-turbo, whole frame and 512x512 HEIF grid | `build/avif-heic-eval/results.csv` |
| `summary.py` | Average byte change against JPEG at equal PSNR and VMAF | table |

`jpeg-encode.cpp` and `CMakeLists.txt` build `encode-jpegli` and `encode-turbo`:

```sh
tools/dev/container.sh exec bash -c 'cmake -S tools/diagnostics/intra-codecs -B build/jpegli-eval/host -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF -DJPEGLI_ENABLE_TOOLS=OFF -DJPEGLI_ENABLE_BENCHMARK=OFF \
  -DJPEGLI_ENABLE_SKCMS=ON -DJPEGLI_ENABLE_SJPEG=OFF -DJPEGLI_ENABLE_JPEGLI_LIBJPEG=OFF -DBUILD_SHARED_LIBS=OFF &&
  cmake --build build/jpegli-eval/host --target encode-jpegli encode-turbo'
tools/dev/container.sh exec python3 tools/diagnostics/intra-codecs/sweep.py whole        # or: jpeg, grid
tools/dev/container.sh exec env ONLY=hevcp python3 tools/diagnostics/intra-codecs/sweep.py whole
python3 tools/diagnostics/intra-codecs/summary.py build/avif-heic-eval/results.csv
```

`sweep.py` reads `build/jpegli-eval/in/stills.nv12` (four 4K HDMI captures scaled to 1440p)
and `build/gpu-1440/clips/{pan,game1,game2}.nv12`. It writes its inputs, 10 pictures per
clip, to `build/avif-heic-eval/in/`. PyroWave needs its own build; see
[the PyroWave notes](../../../docs/pyrowave-benchmark.md).

## Pitfalls

- FFmpeg pairs raw inputs by timestamp. Give raw files their real frame rate when scoring,
  or it pairs the wrong frames. A 30 fps setting on 60 fps clips scored JPEG at 18 dB.
- Decode JPEG with `-pix_fmt yuvj420p` so FFmpeg does not rescale the range.
- `build/jpegli-eval/results.csv` has its `psnr_y` and `vmaf` headers swapped.
- libaom ignores `max-partition-size` at `-usage allintra -cpu-used 8`: 8, 16 and 32 gave
  byte-identical output. It works at `cpu-used 6`.
- x265 rejects `ctu=16` at 1440p because level 5 requires a larger CTU. Use `ctu=32`.
- The game clips are 1080p captures upscaled to 1440p. They are soft, and VMAF saturates
  near 99 on them. The four stills hold real 4K detail and are the most reliable content.
