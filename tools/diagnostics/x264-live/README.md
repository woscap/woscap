# Live software H.264 benchmark

Set `TV_IP` to the IPv4 address of the test TV. These commands target
the [diagnostic environment](../../../docs/research/README.md).

This test runs the existing ARM64 FFmpeg/libx264 binary at
`/var/lib/webosbrew/tv-stream/ffmpeg` on the LG B5. The TV's capture service
hands packed NV12 to the loopback TCP receiver. Node strips the timestamp
header and feeds FFmpeg. If FFmpeg falls behind, the handoff keeps just
the newest frame waiting. The output is H.264 in MPEG-TS over UDP.

The benchmark uses 1080p, one keyframe interval of one second, a VBV
buffer of roughly one eighth of a second, and no audio. It runs profiles
sequentially under the existing capture lock. The desktop decodes the
received stream headlessly on UDP port 15610. This test measures live
throughput and delivery, not display latency or matched-scene quality.

With the staged `build/4k30-test` diagnostics present, the profile format is:

```bash
./tools/diagnostics/x264-live/benchmark.sh "root@$TV_IP" \
  30:8:2:ultrafast:zerolatency 30:8:2:superfast:zerolatency 30:8:2:superfast:default
```

Each profile is FPS:Mbps:threads:preset:tune. A tune of `default` omits
FFmpeg's `-tune` argument. The staging changes are recorded in
`stream.patch` and `runner.patch`.

The older ARM64 encoder tests used libx264 and Cisco OpenH264. Hardware
experiments used the LG V4L2 H.264 interface and the stock RVENC paths.
Only libx264 is used in this live sweep.

## Live B5 results

All runs used the current HDMI input, ARMv8 NEON, and short video-only
runs. Actual MPEG-TS rates below include mux overhead. Live scene content
was not controlled across runs.

| Capture | Target | Threads | Preset and tune | Reported encode fps | MPEG-TS rate | Handoff replacements |
| --- | ---: | ---: | --- | ---: | ---: | ---: |
| 1080p30 | 8 Mbps | 2 | ultrafast / zerolatency | 30 | 7.01 Mbps | 0 |
| 1080p60 | 12 Mbps | 2 | ultrafast / zerolatency | 32 | 6.44 Mbps | 382 |
| 1080p60 | 12 Mbps | 4 | ultrafast / zerolatency | 37 | 7.32 Mbps | 308 |
| 1080p30 | 8 Mbps | 2 | superfast / zerolatency | 23 | 5.65 Mbps | 76 |
| 1080p30 | 8 Mbps | 2 | superfast / default | 25 | 3.56 Mbps | 29 |
| 1080p30 | 8 Mbps | 4 | superfast / zerolatency | 27 | 6.55 Mbps | 12 |
| 1080p30 | 8 Mbps | 4 | superfast / default | 29 | 3.76 Mbps | 0 |

The default tune produced B-frames. Reported fps is FFmpeg's wall-clock
throughput counter, including startup and shutdown. The four-thread default
tune encoded all 450 frames by the end of its 15-second media interval.

The preview script uses the same sender with a GStreamer display. It
defaults to 30 fps, 8 Mbps, two threads and ultrafast / zerolatency.
Override `STREAM_FPS`, `X264_MBPS`, `X264_THREADS`, `X264_PRESET`, or
`X264_TUNE` before running it.
