# Native HDMI capture investigation

Set `TV_IP` to the IPv4 address of the test TV. These commands target
the [diagnostic environment](../../../docs/research/README.md).

The first goal is to isolate raw V4L2 buffer ownership from LG's
userspace polling loop. Keep the working TV Stream capture backend
available until a replacement produces valid frames. The native
query and syscall tracer are diagnostics.

Static inspection of the B5's stock ARM32 `libvtcapture.so.1.0.0`
identified this sequence:

1. Resource Manager acquisition and the vendor capture lock precede
   `fdOpen`, which opens `/dev/video60` with `O_RDWR`.
2. The library sets and reads vendor plane properties through
   `VIDIOC_S_EXT_CTRLS` and `VIDIOC_G_EXT_CTRLS`. It calls the
   ARM32 `VIDIOC_S_FMT` path and manages the buffers with V4L2.
3. A worker dequeues and requeues buffers. The public buffer API
   therefore does not give the application explicit ownership of the
   dequeued frame. A replacement could expose driver timestamps and
   retain the frame until the producer has finished copying or
   importing it.

The initial native query opens both nodes and only issues V4L2 read
requests. The trace probes a running capture service without replacing
its binary. Keep normal capture and encoder benchmarks separate from
the trace, which can significantly perturb timing. The trace reads only
V4L2 ioctl arguments from the selected process on `/dev/video60` and
`/dev/video70`.

## First live results

On the B5, opening `/dev/video60` outside the capture service failed with
`EFAULT` in both ARM32 and ARM64 queries, including nonblocking opens.
`/dev/video70` opened and reported the Realtek `rtk-vcap` driver and a
default 1280×720 multiplanar `NM12` format. That query did not establish
that the device can deliver HDMI frames.

The tracer attached to eight threads while the capture-only run
delivered frames, but recorded zero matching ioctl events. The trace
does not verify the live device path or layout. A follow-up should
confirm the PID and open file descriptors during steady capture and
count syscall stops before applying the device filter.

## How LG opens and drives the device, 2026-12-09

With no stream running, `query-arm32` run as root opened `/dev/video60` at the first
attempt, with and without `O_NONBLOCK`, and `QUERYCAP` returned driver `K24N`. The
earlier `EFAULT` was therefore not a permanent restriction. The kernel has
a `get_vt_v4l2_open_flag` symbol, so the driver may allow one opener at a time; that
is not confirmed. LG's `captureservice` also opens the device for about 0.2 s
every two minutes.

Disassembly of `libvtcapture.so.1.0.0` (same MD5 as on the B5) and the driver's own
`dmesg` lines agree on this sequence. Nothing has yet captured a frame this way.

| Step | Call |
| --- | --- |
| Open | `open("/dev/video60", O_RDWR)`, `VIDIOC_QUERYCAP` |
| Size | `VIDIOC_S_FMT`, buffer type 9 (multiplanar capture), width and height only |
| Capture point | `VIDIOC_S_EXT_CTRLS`, class `0x980000`, control `0x982a03`, 16 bytes: `u32` location, `u16` x, y, width, height, `u32` buffer count |
| Buffers | `VIDIOC_REQBUFS`; then control `0x982a01` (20 bytes) reads the resulting plane |
| Map | `VIDIOC_QUERYBUF` with two planes, `mmap` each, `VIDIOC_QBUF` |
| Rate | Control `0x982a07` reads the input rate, `0x982a08` sets a divider |
| Run | `VIDIOC_STREAMON`, then `VIDIOC_DQBUF` in a loop |

TV Stream's settings translate to location 2, 1920x1080 at 0,0 and three buffers. The
memory type passed to `REQBUFS` has not been read from the library yet.

The driver has no `VIDIOC_EXPBUF` handler, so it offers no standard way to share its
buffers with the GPU. One copy per picture would remain.

LG's thread dequeues a buffer, stores its index and queues it again at once. Applications
poll that index and copy from a buffer the driver may already reuse. Calling the driver
directly would wake on the new picture and keep the buffer until the copy ends.

The library also takes an LG Resource Manager reservation before opening. Skipping it
may conflict with other users of the device.

## Raw 1440p output

With HDMI active and the paired TV idle, run:

```sh
tools/diagnostics/native-capture/test-1440p.sh "$TV_IP"
```

The script requires root SSH access and the ARM32 webOS SDK used by
`tools/dev/tv-capture.sh`. Set `WEBOS_SDK` if the SDK lives elsewhere.
It takes the existing capture lock and runs a temporary probe within the
installed capture executable so the library has its normal Luna role.
It saves direct 1440p samples and 4K-derived 1440p samples at 30 and 60 fps
under `build/raw-1440p-capture/`. Each sample is packed NV12. For example:

```sh
ffmpeg -f rawvideo -pixel_format nv12 -video_size 2560x1440 \
  -i scaled-1440p60-first.nv12 -frames:v 1 scaled-1440p60.png
```

See the [B5 driver findings](../../../docs/b5-media-inventory.md#driver-diagnosis-and-working-1440p-output)
for the reported plane and scaler dimensions.

## 1440p30 H.264 streaming test

```sh
STREAM_PREVIEW=1 STREAM_SECONDS=30 tools/diagnostics/native-capture/stream-1440p.sh "$TV_IP"
```

This streams scaled 1440p from the active HDMI input to the PC using
software x264 and framed UDP on the local network. The script uses the
existing capture service's Luna role with a temporary ARM32 module and
uses a separate 1440p ring and encoder build. It requires the ARM32 SDK,
root SSH access, the local cross-build image used by
`x264-shared/build-arm64.sh`, and FFmpeg. Set `STREAM_PREVIEW=1` to open
an FFplay window while receiving. The default duration is 15 seconds and
the default bitrate target is 40 Mbps.

The H.264 recording, MP4 at 30 fps, and TV and receiver logs are saved
under `build/1440p-stream/`. The MP4 uses a constant playback cadence.
Use the TV log to measure the live frame rate and gaps.
