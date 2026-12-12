# Shifted-copy JPEG

## Run the shifted-copy JPEG experiment

Build the JPEG sender and desktop receiver. [Install a full IPK](../development.md#install-a-full-ipk)
containing the new sender before launching with
shifted copies enabled. In **Video format**, select adaptive tiled JPEG.
Use the same quality ceiling and HDMI input for the original tiled JPEG
control, with `JPEG_TILE_MOTION=0`.

```sh
JPEG_BUILD=turbo-clang23 JPEG_WORKERS=3 tools/diagnostics/jpeg-shared/build.sh
tools/dev/desktop.sh build

# After installing the rebuilt IPK and pairing
JPEG_TILE_MOTION=1 tools/dev/desktop.sh run-paired "$TV_IP"
```

The sender logs the number of copied tiles and mean time spent reconstructing
its own reference. The receiver resumes dependent updates at the next full
refresh after a missing update. Check the TV capture lock before starting
and compare complete updates, preview fps and display latency.

## Reproduce the shifted-copy JPEG replay

The current shifted-copy experiment runs against saved NV12 input. Use the
same clip, frame count and fixed JPEG quality for both runs. These commands
use the existing 1080p menu pan at `build/jpeg-tiles/clip-pan.nv12`.

```sh
mkdir -p build/jpeg-motion-eval
tools/dev/desktop.sh exec gcc -O3 -Wall -Wextra -Werror \
  tools/diagnostics/jpeg-tiles/jpeg-bench.c -ljpeg \
  -o build/jpeg-motion-eval/jpeg-bench

tools/dev/desktop.sh exec build/jpeg-motion-eval/jpeg-bench \
  --mode tiles --format nv12 --huffman cached --q 44 --frames 90 \
  --sizes build/jpeg-motion-eval/control.sizes --recon build/jpeg-motion-eval/control.i420 \
  build/jpeg-tiles/clip-pan.nv12
tools/dev/desktop.sh exec build/jpeg-motion-eval/jpeg-bench \
  --mode tiles --format nv12 --huffman cached --q 44 --frames 90 --motion \
  --sizes build/jpeg-motion-eval/shifted.sizes --recon build/jpeg-motion-eval/shifted.i420 \
  build/jpeg-tiles/clip-pan.nv12
```

`mbps60` projects the encoded payload to 60 fps. `p95` and `max` report
update sizes in bytes. `motion_tiles` reports copied tiles per picture.
`critical_ms` estimates mean planning plus the slowest atlas from
sequential replay measurements. The WebP and JPEG XL variants use
optional development libraries. [Results](playback.md#shifted-copy-jpeg) · [Tile benchmark notes](../../tools/diagnostics/jpeg-tiles/README.md#offline-motion-quality-allocation-and-atlas-codec-experiments)
