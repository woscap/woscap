# Hardware encoder probe

This probe searched the 2025 LG B5 (Realtek `RTD2885P`, board `K24N`,
kernel `5.4.268-294.24.papikonda.2`) for a usable hardware encoder
other than the known 720p H.264 path. It extends the
[B5 media inventory](../../../docs/b5-media-inventory.md) and the earlier
`rtk-vea` work in the sibling `tv-stream` checkout. Raw logs are under
`build/hw-encoder-probe/`.

## Method

- Read-only sweeps: `/sys/class/video4linux`, `/proc/devices`, `lsmod`,
  `/lib/modules` (loadable and builtin lists), device tree nodes and
  platform-driver binding, `/proc/kallsyms`, systemd units, GStreamer
  elements, vendor HAL and adaptor libraries (strings and disassembly),
  LG services, and strings from the video-CPU firmware partition.
- `v4l2-enum.c` (static ARM64): QUERYCAP, ENUM_FMT on all four queue
  types, ENUM_FRAMESIZES and FRAMEINTERVALS, G_FMT, every control and
  menu item, and TRY_ENCODER_CMD. It sends no S_FMT, REQBUFS or STREAMON.
  It was run on the `rtk-vcodec` nodes only (20, 21, 24, 27, 28, 29 and 70).
- `vea-synth.c` (static ARM64): a bounded synthetic NV12M encode on
  `/dev/video24` using MMAP buffers and an arbitrary width and height. It
  never opens a capture device. Optional `VEA_PROFILE`, `VEA_CABAC`,
  `VEA_8X8` and `VEA_LEVEL` set the H.264 controls.

Build both with
`aarch64-linux-gnu-gcc -O2 -static` in
`localhost/lg-tv-stream-codec-benchmark` with `--network=none`.

## Findings

| Candidate | Evidence | Status |
| --- | --- | --- |
| `kdrivers-venc_hxenc` / `/dev/lg/venc0` | No `*hxenc*` or `*venc*.ko` exists on any mounted filesystem, including jails. The unit is also absent, as are `kdrivers-vdec_cmn` and `kdrivers-galcore`. These are vestigial dependencies from LG's own-SoC platforms, still listed in `kdrivers`, `gm`, `gpu-libs` and `aipq`. | Dead end |
| DT node `/venc` (`realtek,venc`) | The platform device exists with no driver bound, and it is not in `devices_deferred`. The kernel has `venc_*` and `video_venc_ioctl` code in `rtk-vcodec`, but the driver does not bind this node. It would feed the same firmware H.264 encoder (see below). | Dead end, not attempted (manual bind would change kernel state) |
| `/dev/lg/mjpeg0` | Placeholder, as already established. | Dead end |
| Other V4L2 nodes | `rtk-vdec` (20) and `rtk-vda` (21) are decoders only. `rtk-vcap` (70) captures NV12, NM12, BA24 and AR24 up to 1920x1088 at 15–60 fps. Nodes 27, 28 and 29 are display outputs (QUERYCAP returns ENOTTY). | No other encoder |
| `rtk-vea` (24) | H.264 is its only capture format, stepwise 192x192..1920x1152 step 2. Controls include profile up to High, CABAC, 8x8 transform, level up to 5.1, and VPX QP; the VPX QP controls are generic leftovers with no VP8 format. The driver is a thin shim over `vrpc` to the video CPU. | Usable at 720p only |
| Video-CPU firmware (eMMC p27/p39, A/B) | The only video encoder is the H.264 chain `DIN → VPP (ve_pp) → ME1 → h264enc_hl → h264enc_slc` on V2. There is no HEVC, JPEG or VP8 encoder. The `JPEG encode` string belongs to the power-on-video and thumbnail path. | No other codec in firmware |
| `libhal_photo.so` `HAL_JPEG_Encode` | Disassembles to `movs r0,#0; bx lr`, a stub. `captureservice` uses software libjpeg and libpng. | Dead end |
| `libhal_venc` / `KADP_VENC*` / `rvenc` | All reach the same firmware H.264 encoder. `KADP_VENC_Connect_VSC` can feed it directly from the scaler. The WebRTC test pipeline uses `rvenc port=0` with `rvscale`. | Same engine |
| NPU (`vipcore`, VIPLite and OpenVX libs) | A VeriSilicon NPU, idle. It runs compiled network graphs and is not an encoder. | Research only |
| `zacc-enc`, SE, GDMA, `rvscale` | Lossless zram compressor, 2D blitter, DMA and scaler. None is an image or video encoder. | Dead end |

## Active encode results (synthetic, MMAP)

| Test | Result |
| --- | --- |
| 1280x720, 60 frames, Baseline | 59/60 packets, 79 fps unpaced, decodes cleanly. |
| Two concurrent 1280x720 instances | Both opened, ran and decoded cleanly (59/60 each). Combined rate was about 87 fps (40 + 47), roughly one engine's worth, which suggests a time-shared single engine. |
| 1280x720, High + CABAC + 8x8 | Accepted. The SPS and PPS show `profile_idc` 100, `entropy_coding_mode_flag` 1 and `transform_8x8_mode_flag` 1, with about 11% fewer bytes at 8 Mbps and 81 fps. |
| 640x1088 | 29/30 packets at 96 fps, decodes cleanly at full height. Heights above 720 work. |
| 1920x368 | Inconclusive. S_FMT gave a 1920 pitch and REQBUFS and the controls succeeded. The TV then rebooted (about 14:46 local, 2026-11-30) before any result was returned. The coordinator attributes the reboot to LG's scheduled OLED pixel refresh, and no faultmanager crash bundle was written for it (the newest is from 2026-11-19). The run neither passed nor failed. |

Widths above 1280 remain unverified. The earlier corrupt 1080p first
frame and stall, set against the clean 640x1088 run, still suggest a
width or pitch limit rather than a height or area limit. The rate limit
is about 300k macroblocks/s in total. 1080p60 (490k MB/s) is out of
reach on this engine. 1080p30 (245k MB/s) fits the rate only if a
1080p-sized tiling works.

## Not tried

- Rerun 1920x368 (pure width test) and widths between 1281 and 1918,
  then 960x1088 as a tile shape for 1080p30. Earlier 1080p attempts
  stalled and some coincided with TV crashes, so schedule these when no
  live tests depend on the TV.
- Binding `realtek,venc` via `driver_override`, scaler-direct
  `KADP_VENC_Connect_VSC`, NPU-assisted DCT, and firmware logs
  (`/dev/rtd-logger`) for the crash cause.

## Vulkan video

[vulkan-video-probe.c](../vulkan-video-probe.c) loads the stock 32-bit
Mali ICD directly. It lists the instance extensions, the physical device,
its queue families and its device extensions. Build it with the webOS
SDK's `arm-webos-linux-gnueabi-gcc -O2 ... -ldl`.

The B5 reported one device: Mali-G57, Vulkan 1.3.283, driver
`0xcc00000`. It has one queue family with two queues and the flags
GRAPHICS, COMPUTE and TRANSFER. None of its 132 device extensions is a
video extension, and no queue family has VIDEO_ENCODE or VIDEO_DECODE.
Vulkan Video encoding needs both, so the GPU offers no hardware encoder.
It remains usable for compute; see the [PyroWave results](../../../docs/pyrowave-benchmark.md).
The output is in `build/hw-encoder-probe/vulkan-video-probe.log`.

## 1080p30 follow-up

`vea-synth` encoded synthetic NV12 on `/dev/video24` with B-frames off,
a 30-frame GOP and frame rate control. Capture was not used. Each run had
a hard kill timeout.

| Run | Result |
| --- | --- |
| 960x1088, 30 fps, 8 Mbps, one session | 71.3 fps; 59 of 60 frames returned and decoded (Constrained Baseline); clean release |
| 960x1088, 30 fps, 8 Mbps, two concurrent sessions | 44.0 and 37.4 fps; 89 of 90 frames each, both decoded |
| 1920x1080, 30 fps, 12 Mbps, one session | Format, buffers and controls accepted; the TV stopped responding when streaming started and rebooted |

Together with the earlier 1920x368 hang and clean 640/960/1280-wide runs,
inputs wider than 1280 appear to crash the encoder path, independent of
pixel rate. Do not submit them again. Two concurrent 960-wide sessions
encode about 81 frames/s combined, about 40 1080p frames/s. Split into
left and right halves, that is enough for 1080p30, but not 1080p60. Logs
are `test6-960x1088.log`, `test7-960x1088-dual.log` and
`test8-1920x1080.log` in `build/hw-encoder-probe`.
