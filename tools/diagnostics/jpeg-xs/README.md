# JPEG XS and MJPEG quality comparison

The desktop encoded and decoded 90 source frames per clip at 1920×1080.
The clips are the Big Buck Bunny excerpt from the temporal-tile test and
the synthetic wraparound menu pan from the JPEG tile test. Both inputs
were converted from NV12 to planar 8-bit 4:2:0. Rates project compressed
payload to 60 fps and exclude Ethernet, IP, and UDP overhead. VMAF is
the mean over all decoded pictures.

| Encoder | Bunny Mbps / VMAF | Pan Mbps / VMAF |
| --- | ---: | ---: |
| Cached-Huffman tiled libjpeg | 46.41 / 96.76 | 47.45 / 94.73 |
| Cached-Huffman whole-frame libjpeg | 44.15 / 92.48 | 47.34 / 95.49 |
| Whole-frame JPEG XS, default | 46.41 / 78.58 | 47.45 / 77.50 |
| Whole-frame JPEG XS, tuned | 46.41 / 83.77 | 47.45 / 84.35 |
| JPEG XS using existing tile atlases | 46.41 / 87.45 | 47.45 / 84.17 |
| JPEG XL, effort 2 | 47.77 / 92.33 | 46.69 / 92.22 |
| WebP, method 0 | 49.90 / 90.69 | 46.12 / 93.89 |

At the higher matched rates of 58.86 Mbps on Bunny and 59.75 Mbps on
the pan, libjpeg tiles scored 97.31 and 98.17. JPEG XS tile atlases
scored 88.71 and 90.35. At 59.38 Mbps, WebP scored 97.04 on the pan and
measured 39.86 dB mean luma PSNR against 37.94 dB for the 59.75 Mbps
tiled JPEG control. The WebP host run with image file writes sustained
45.7 fps at that setting.

Whole-frame JPEG XS gave an exact frame-byte budget. On Bunny at
46.41 Mbps its maximum was 96,690 bytes, compared with 360,726 bytes
for the tiled JPEG control. Those payload sizes take 8.4 and 31.4 ms
respectively at 92 Mbps pacing, before packet overhead. On the pan
the tiled JPEG maximum was 99,149 bytes and the matched JPEG XS
frame size was 98,852 bytes.

## Method

- SVT-JPEG-XS v0.11 revision `ee54e7000f431afb0d07e318eabe67cb5ff8201a`.
  The tuned variant used 64-row slices, slice-based rate control,
  vertical prediction mode 1, and fast sign handling. Other 4:2:0
  configurations tested include 16-row slices with slice rate control,
  64-row slices without prediction, and one vertical decomposition
  with 32-row slices.
- The atlas prototype reused the existing tile planner and ordered tile
  maps. It took the baseline JPEG's encoded bytes for each atlas as an
  offline budget, then encoded and independently decoded the matching
  raw atlas with SVT-JPEG-XS. The comparison retained the baseline
  JPEG for oversmall atlases where JPEG XS reported an encode error.
  This happened on 9 of 253 Bunny parts at 46.41 Mbps and on 8 at
  58.86 Mbps. All pan parts encoded with JPEG XS.
- JPEG XL used FFmpeg libjxl with distance 3 on Bunny and 5 on the pan.
  The RGB round trip used limited-range BT.709 YUV conversion.
  WebP used native 4:2:0 with quality 60 on Bunny and 40 or 60 on the pan.
  OpenAPV's fastest preset with 10-bit 4:2:2 conversion reached roughly
  60 Mbps at QP 56 and scored 53.55 VMAF on Bunny and 58.19 on the pan.
- These runs measure offline reconstruction quality. The libjpeg
  control uses fixed quality with conditional tile reuse. Live
  adaptive quality, frame drops, B5 encode time, and sub-frame
  transport latency require separate measurements.

Raw logs and experiment scripts are in `build/jpeg-xs-eval/`. The
comparison crops are in `artifacts/jpeg-xs-vs-tiled-jpeg.png`. The
Bunny excerpt comes from the [Renesas test copy](https://github.com/renesas-rz/media/tree/main/Big_Buck_Bunny)
of [Big Buck Bunny](https://peach.blender.org/about/), © 2008 Blender
Foundation, CC BY 3.0.
