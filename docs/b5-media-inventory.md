# LG B5 media encoder inventory

The B5 exposed hardware H.264 at 720p. Paired playback uses other
encoders. Hardware tests above 1280 pixels wide have triggered reboots.
See the [probe results](../tools/diagnostics/hw-encoder-probe/README.md)
before interpreting advertised formats.

The live inventory was collected on the 2025 LG B5 running
`5.4.268-294.24.papikonda.2`. It covered a fresh GStreamer plugin scan,
the stock `/etc/xdg/gstomx.conf`, direct OpenMAX core enumeration,
selected factory pad caps, and JPEG-related libraries and device nodes.
The probes opened no OpenMAX component handles and submitted no frames.

| Interface | Result |
| --- | --- |
| GStreamer JPEG | `jpegenc` and `avenc_mjpeg` were absent. `avdec_mjpeg`, `omxmjpegdec`, and `omxmjpegdec1` decode. The JPEG RTP payloader packages existing JPEG data. |
| GStreamer video encoding | `rvenc` advertises H.264 up to 1280x720 at 30 fps. `v4l2h264enc` points to `/dev/video24` and advertises H.264 output. |
| OpenMAX core | `OMX_ComponentNameEnum` completed with five components. `omx_vdec`, `omx_vdec2`, and `omx_adec` decode. `omx_vsink` and `omx_asink` render. `OMX_GetRolesOfComponent` reported `video_decoder.mjpeg` on `omx_vdec`. |
| Camera image plugins | The firmware includes hardware and software JPEG decoder plugins. The hardware binary identifies itself as a JPEG decoder. |
| Private nodes | `/dev/lg/mjpeg0` (168:0) and `/dev/lg/venc0` (162:0) exist. This inventory did not establish the MJPEG node's interface or direction. |
| Native encoder | Previous V4L2 enumeration identified H.264 as the sole compressed output of `rtk-vea`. Prior inspection of `libhal_venc` found that the codec-setting branch explicitly accepts H.264 only. |

No hardware still-image encoder was exposed by the inspected interfaces.
A private JPEG encode path remains unverified. A device filename alone
does not establish the direction or the supported formats.

Raw logs are in `build/media-inventory/inventory.log` and
`build/media-inventory/details.log`. The [OpenMAX enumeration helper](../tools/diagnostics/media-inventory/omx-components.c)
builds with the 32-bit webOS SDK using `arm-linux-gcc -O2 -ldl` (put
`-ldl` after the source on the command line). Run it on the TV with
`/usr/lib/libomx_core.so` as its argument. GStreamer inventory commands
are `gst-inspect-1.0` and `gst-inspect-1.0 FACTORY`.

## jpegli follow-up

The original side-by-side runner stopped because the cross-build image
lacked the static ARM64 libjpeg archive for its TurboJPEG baseline. The
ARM64 jpegli executable had built successfully at revision
`c7d342c25d3587ac0110c915989ad94f414b6c8d`. It was run directly on
the B5 with the same three HDMI samples as the
[libjpeg-turbo quality test](../tools/diagnostics/turbojpeg-quality/README.md).
The jpegli benchmark timed conversion from NV12 and encoding together.
It repeatedly encoded the three samples for 60 measured frames per
quality. The SDK TurboJPEG benchmark timed encoding alone.

| jpegli quality | Average TV time | Single-worker fps | Average JPEG | Decoded PSNR |
| --- | ---: | ---: | ---: | ---: |
| 35 | 74.59 ms | 13.41 | 52,001 bytes | 42.60 dB |
| 50 | 74.86 ms | 13.36 | 55,680 bytes | 43.65 dB |
| 65 | 74.46 ms | 13.43 | 61,367 bytes | 45.36 dB |

The TurboJPEG Q50 baseline was 19.63 ms encode-only, 58,918 average
bytes and 44.25 dB. The measurements include different handoffs and
encoder APIs. They do not establish live throughput or a matched-rate
quality curve. Raw jpegli results are in `build/media-inventory/jpegli.log`.

## CPU features and private device nodes

The B5 exposes four AArch64 cores with implementer `0x41`, part
`0xd09`, variant 1 and revision 0 (Arm Cortex-A73 r1p0).
`/proc/cpuinfo` advertises
`fp asimd evtstrm aes pmull sha1 sha2 crc32 cpuid`.
Advanced SIMD is NEON. The extra crypto and checksum instructions do
not implement JPEG transform, quantization, or entropy coding. The
application-visible feature list does not advertise dot product, SVE,
or integer matrix multiply.

The December 9 live check reported `rtk,rtd2885p` in the device tree
and `MIDR_EL1=0x411fd090` for all four cores. An AArch64 userspace probe
reported `AT_HWCAP=0x8ff`, `AT_HWCAP2=0`,
`ID_AA64ISAR0_EL1=0x11120`, `ID_AA64ISAR1_EL1=0`, and
`ID_AA64PFR0_EL1=0x11`. The instruction set register confirms AES, PMULL,
SHA-1, SHA-256 and CRC32, and the kernel exposes Advanced SIMD. These
are the capabilities available to ordinary webOS processes. Raw results
are in `build/media-inventory/cpu-probe-live.log`.

The B5's CPU frequency policy covers cores 0–3 and lists 500, 540,
1080, and 1800 MHz. Linux reports `MemTotal: 1722888 kB` on this TV.
That is the memory visible to the OS after reservations.

| Node | Device number | Live kernel evidence |
| --- | --- | --- |
| `/dev/lg/mjpeg0` | 168:0 | Major absent from `/proc/devices`, no `/sys/dev/char/168:0` entry, read-only open returned `ENXIO`. |
| `/dev/lg/venc0` | 162:0 | Major absent from `/proc/devices`, no `/sys/dev/char/162:0` entry, read-only open returned `ENXIO`. |

Both nodes appear to be static firmware placeholders on the running
B5. The `kdrivers-venc_hxenc.service` symlink has a missing target.
Visible JPEG-related kernel symbols were generic V4L stubs/debug
helpers and JPEG decoder or display-path symbols. No ioctls were sent
to either node. These observations describe the running firmware and
leave the underlying silicon capability open.

Raw output is in `build/media-inventory/cpu-mjpeg-node.log` and
`build/media-inventory/node-open.log`.

## Raw 1440p HDMI capture check

On HDMI 2, `libvtcapture` delivered a clean 1920x1080 control and
two corrupt 2560x1440 raw NV12 samples at 30 fps. The 1440p tests
used both the default display-output capture point and the
`0x4` scaler-output capture point. Each sample was 5,529,600 bytes.
No video encoder ran.

In both 1440p samples, the picture occupied the first 1,920 pixels
of each row and appeared horizontally compressed. Corruption began
at exactly x=1920. The rightmost 640 bytes per row were byte-identical
between the two samples in both planes, while millions of bytes in
the left region changed. This is consistent with an unwritten or
stale region. The driver did not expose plane-info logging during
these runs, so the evidence does not distinguish the capture
driver, scaler setup, and raw plane handoff.

The previews, NV12 samples, and capture logs are under
`build/4k30-test/raw-1440.5wiat3`.

### Driver diagnosis and working 1440p output

The follow-up probe on HDMI 2 found that the B5 driver allocates 2560×1440
planes for a 1440p request, then reports `input wxh=1920x2160` and
`output wxh=1920x1440` at stream start for display output, scaler output,
and blended output. At display output, `vtCapture_planeInfo` still reports
an active width of 2560. The remaining 640 bytes of each row can therefore
show stale or unrelated data. On the same capture point, both 3840×1440
and 2560×2160 requests also used the 1920-wide input. The scaler-input
point reported 3840×2160 input and 2560×1440 output, but supplied just one
corrupt frame during the two-second measurement.

The capture-side workaround requests 3840×2160 at display output and
uses a NEON area filter to produce packed 2560×1440 NV12. In eight-second
capture-only runs, the probe produced 241 frames at 30 fps and 480 at
60 fps. Mean and maximum filter time at 60 fps were 8.84 and 15.66 ms.
The samples showed a full-width picture with changing luma and chroma
past x=1920. The paired capture and encoding path still needs a 1440p
mode and a sustained motion test.

The [raw 1440p diagnostic](../tools/diagnostics/native-capture/README.md#raw-1440p-output)
builds the ARM32 probe and collects samples without installing a package.
