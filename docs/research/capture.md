# B5 capture and controls

## TV interface

A desktop trace showed 5–6 complete pictures per second with no preview
backlog. The following timings separate capture from remote input.

- **TV UI capture** (`captureUIFrames` in `apps/tv/stream/ui_capture.go`). Each frame starts
  `luna-send` for `executeOneShot`, which writes a 6 MB RGB screenshot to a file, then pipes it
  to the capture process. That gives about 175 ms per frame (5.7 fps, sender `gap` p50
  ~175 ms). A picture is about 200 ms old on arrival and shown for another 175 ms. The
  encoder adds only 32 ms (`capture_to_sent`).
- **Remote buttons** opened a new TLS connection per press, about 0.5 s before the TV
  reacted. They now go over the open pointer stream when there is one.

The framebuffer backend uses `HAL_GAL_CaptureFrameBuffer` from
`libhalgal.so.1`. It avoids one process and one file per picture.

`woscap-capture RING 30|60 ui-framebuffer` captures the UI with
HAL_GAL and converts it to NV12 itself. The worker uses it for `ui` and `auto`
sources and falls back to Luna screenshots (`ui` mode) if the process exits. On the
B5 at 1080p it runs at 30.1 fps: capture 9.8 ms, convert 23.4 ms, capture_to_sent
36.6 ms. The old path managed 5.7 fps, with frames about 200 ms old.

- **The `/dev/gfx` surface is not CPU-cached.** Scattered byte reads took 250 ms per
  frame, and a sequential copy takes about 23 ms (370 MB/s), which is the floor for
  1080p. The converter copies each row into cached memory once, then converts it.
- **The capture builds with `-O3`.** GCC 12 vectorizes the plain conversion loops
  (`vld4`) only at `-O3`. `tools/diagnostics/ui-capture/convert-test.sh` checks it
  byte for byte against the scalar path under qemu.
- **Faster still:** capture a smaller surface (960×540 reads 4× less), or alternate
  two surfaces so the capture and the conversion overlap.

## Controller and service

Two B5 checks with the stock Luna role each submitted 121 frames and exited
cleanly. A previous paired test received video in two encrypted sessions and
verified stop after disconnect. The 0.2.5 desktop fixture verified input
switch before **Continue**, a playback retry on **Continue**, and one query
per manual **Refresh**. Go tests cover the new operations over paired TLS,
including switch rejection after revocation. After installing 0.2.5, the
authenticated B5 snapshot showed all four labels. Physical input switching,
live format changes on 0.2.6, launcher uninstall, and other firmware still
need verification.

On the B5 running 0.2.3, the resident controller used about 7.3 MiB PSS and
zero CPU ticks over a three-second sample. During GPU H.264 playback, the
controller, worker, capture process, encoder and PCM sender used about
43 MiB PSS combined and about 0.7 CPU core over three seconds. These figures
cover process memory and CPU for one stream profile. Separate GPU allocations
are excluded.

## HDMI capture and platform coverage

The B5 kernel and CPU support ARM64. The native capture executable and GPU
sender run as ARM32 because the TV ships 32-bit `libvtcapture.so.1` and
`libmali.so`. Both ELF headers were checked on the B5. The Go controller and
stream worker, software x264 and MJPEG, and PCM sender use ARM64. The paired
package adapts the upstream `libvtcapture` sequence. That library is a thin
wrapper around V4L2 on `/dev/video60`, which root can open while no capture runs. The legacy prototype
also built the upstream `libdile_vt` backend, which is a starting point for
testing older models. [Capture investigation](../../tools/diagnostics/native-capture/README.md) · [Credits](../credits.md)

The paired stream captures 1920×1080 NV12. A capture-only test on HDMI 2
with the 0.2.8 service confirmed 3840×2160 NV12 at both 30 and 60 fps using
`libvtcapture` display-output point 2. The driver logged 3840×2160 input
and output. The reported stride was 3,840 bytes, with 12,441,600 bytes
across both planes per frame. Over two seconds after warm-up, the probe
copied 60 buffers at 30 fps and 120 at 60 fps. The 4K60 copies averaged
3.43 ms and peaked at 6.28 ms, versus 0.84 ms average at 1080p30.

The two 4K samples per mode showed a full picture, with changing luma
and chroma on both sides of x=1920. This differs from the earlier
[1440p capture findings](../b5-media-inventory.md#raw-1440p-hdmi-capture-check).
The stationary gameplay samples show finer edges at 4K than the upscaled
1080p control. A known 4K test pattern would establish the finest
resolvable detail. The short probe measured buffer cadence and copy time.
Sustained capture during motion, encoding throughput and end-to-end latency
still need measurement. Logs, raw samples, and the probe are under
`build/raw-4k-capture/`.

On the B5, a direct 1440p request allocates 2560-wide planes but the
display-output path writes 1920 pixels per row. The capture-side workaround
requests 4K and applies a NEON area filter. It yielded clean 2560×1440
NV12 at 30 and 60 fps in eight-second tests.
[Driver results](../b5-media-inventory.md#driver-diagnosis-and-working-1440p-output)

The standalone 1440p30 test streams HDMI 2 through software x264 and
framed UDP. On the B5 it delivered all 903 sent frames to the PC in 30 s
(30.09 fps), and FFmpeg decoded every frame at 2560×1440. The sender
averaged 34.87 ms from capture start through UDP send. The Switch
controller screen was mostly static, so the 40 Mbps setting yielded
about 1.07 Mbps of video payload. A motion run is still needed before
integrating this experimental video-only mode into the paired client.
[Streaming command](../../tools/diagnostics/native-capture/README.md#1440p30-h264-streaming-test)

The experimental 0.2.9 client and worker add **1440p30 - H.264 (TV software x264,
experimental)**. The webOS installer returned `FAILED_IPKG_INSTALL`, so
the live client test used a temporary controller and the existing pairing.
The installed 0.2.8 controller was restored when the test ended.
In the first paired run, capture produced 269 buffers in nine seconds.
x264 sent 163 frames at 18.21 fps with an average submit time of 54.60 ms.
The desktop decoded and presented 2560×1440 at about 18 fps. The worker
reported zero video drops before QUIC encryption and zero PCM drops.
The paired stream used about 29 Mbps of video payload, compared with
about 1 Mbps in the earlier static standalone test.

**Adaptive MJPEG at 1440p30.** On the next gameplay test, the
x264 stream sent about 13 fps while capture held 30. With the new paired
MJPEG mode and a quality ceiling of 75, the desktop presented 29.97 fps
across 21 steady diagnostic samples. The TV captured 706 pictures,
submitted 704 to the three TurboJPEG workers, and sent 700. Two
submissions found all workers busy and two encoded pictures completed
out of order. The relay reported zero drops and the desktop received
zero incomplete pictures. The mean JPEG encode time was 33.58 ms per
worker, average JPEG size was 184.5 kB, and PCM sent 4,817 packets with
zero sender drops.
