# In-process MJPEG experiment

The capture callback hands frames to MJPEG workers in the same webOS
service. It copies Y and uses libyuv's `SplitUVPlane` to write separate
Cb and Cr directly into a reusable worker buffer. This keeps the data valid
after the capture driver releases its buffer. Two workers each own a planar
frame buffer, a TurboJPEG handle, and a preallocated JPEG output buffer.
When both workers are occupied, the callback drops the incoming frame.
The sender serializes UDP fragments and drops stale encoder completions.

The existing datagram format is three big-endian 32-bit fields (frame
sequence, JPEG size, offset) followed by up to 1,200 bytes. The desktop
receiver, JPEG decoder, color profile, and deblocking path can consume
this stream as before.

The test service accepts `mjpegQuality` in the Luna settings payload.
In direct mode, `address` and `port` specify the desktop UDP endpoint.
Omitting `mjpegQuality` selects the inherited local TCP capture mode.
The direct path currently covers 720p and 1080p video. Audio was disabled
for the experiment.

The source and Luna integration patch apply to the staged TV Stream test
app under `build/4k30-test/hyperion-webos`. The test IPK bundles the webOS
SDK's 32-bit `libturbojpeg.so.0` under the service's `lib/` directory, using
the existing origin-relative RPATH. The original TV Stream app uses the
old ARM64 helper. Comparing them measures the overall architecture change
and also includes differences between the two TurboJPEG builds.

After installing the test IPK, `build/4k30-test/test-direct.sh` uses the
existing capture lock and opens the standard MJPEG preview. The TV reports handoff and JPEG time across completed encodes. Send time
and capture-to-UDP time cover frames fully accepted by the UDP socket.
The capture timestamp is taken when the NV12 callback starts and the
reported end is UDP enqueue completion. HDMI-to-callback time, network
transit, decode, and presentation require separate measurements.

## First isolated comparison

Sequential 1080p60, quality-50 runs on the same HDMI input with audio off.
These are cumulative averages at the 600-frame sender reporting point.
The scene was live and was not held identical. The two paths also used
different TurboJPEG builds.

| Stage | TCP and Node | In-process |
| --- | ---: | ---: |
| Callback timestamp to encoder worker | 11.76 ms | 2.49 ms |
| Chroma split in encoder worker | 3.14 ms | Included in handoff |
| JPEG compression | 20.92 ms | 22.59 ms |
| UDP enqueue and sender wait | 0.86 ms | 0.68 ms |
| Callback timestamp to UDP enqueue completion | 36.7 ms | 25.8 ms |

The direct preview received 597 complete JPEGs across its short run.
An earlier externally timed run left capture active, invalidating the
initial comparison. The measured comparison used TV-side timers and
verified both services stopped after their respective runs. These
measurements do not include display latency.

## Desktop playback

The old `desktop.sh` adapter requires a retired client. For paired
playback use the [user guide](../../../docs/guide.md). The standalone
`preview.sh` tests the earlier in-process sender.

The desktop client offers **Linear**, **Bicubic**, **FSR 1 (no
sharpening)**, and **NVIDIA Image Scaling** in Settings → Upscaling. The GPU options are built with
SDL 3.4 or newer and `glslangValidator`, and require an SDL GPU renderer
with SPIR-V support at runtime. The shader modes run when the video is
displayed above its source resolution. They process only the current
frame, after deblocking and color conversion. Builds or devices without
that GPU path display the Linear option.

NIS uses NVIDIA's compute shader with sharpness set to zero for the
initial comparison. It supports scaling up to 2× per dimension and uses
linear outside that range. NIS currently does an extra frame upload to
an offscreen SDL renderer to submit color conversion before compute.
