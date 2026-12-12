# Proposals

- [Direct browser playback](browser-client.md) would connect to the TV
  without a local helper. Native playback remains the latency baseline.
- [HEVC intra on the GPU](research/1440p.md#proposed-hevc-intra-experiment)
  depends on quality and CPU timing tests.

## Watching the stream in VLC, OBS or other players

A third-party player cannot join the paired QUIC stream directly.
Offer an opt-in export on the PC bound to loopback. Keep TV pairing
and encoding unchanged. Stop exporting when playback ends.

Compare RTSP through `gst-rtsp-server` with H.264 and L16 or Opus audio
against MPEG-TS over local UDP or a pipe. FFmpeg decoded a saved GPU
stream remuxed with stereo AAC. Live export still needs testing.

The GPU encoder uses intra refresh. Test joining mid-stream with cached
SPS and PPS, an initial grey IDR picture and a requested refresh sweep.
Check time to a clean picture, A/V sync and behavior after packet loss.
