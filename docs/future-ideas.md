# Future feature ideas

Research kept for later. Nothing here is implemented.

## Watching the stream in VLC, OBS or other players

Researched 2026-12-10 by a Claude and a Codex agent (raw reports were in the
git-ignored `build/agent-reports/`).

**Today:** no third-party player can connect directly. The stream travels
over QUIC with mutual key pinning and custom framing, and only the paired
desktop client can join it.

**Recommended approach:** export from the desktop, not from the TV.
- Keep the paired, encrypted QUIC link from the TV to the PC.
- On the PC, re-serve the stream to local players. Two formats were proposed:
  - **RTSP:** `gst-rtsp-server`, with RTP H.264 video and L16 or Opus audio
    (the Claude agent's choice). VLC, OBS and FFmpeg open an `rtsp://` URL.
  - **MPEG-TS over UDP or a local pipe:** simpler (the Codex agent's choice).
    FFmpeg decoded a saved GPU H.264 stream remuxed with stereo AAC.
- Estimated effort: 3-5 days for either.

**Joining mid-stream:**
- The GPU stream uses intra refresh and has no regular keyframes. The export
  must keep the latest SPS and PPS plus a grey IDR picture to give each new
  viewer.
- It must also ask the encoder for a refresh sweep when a viewer joins.
- The stream is Constrained Baseline, CAVLC, which VLC and FFmpeg decode.

**Not recommended:** sending RTP, RTSP or SRT straight from the TV.
- It bypasses pairing.
- It costs TV CPU, which the encoder needs.
- It puts unauthenticated media on the LAN.

**Encrypted RTSP (RTSPS) straight to VLC:**
- It would need a TLS certificate that VLC trusts, which means a CA-signed
  certificate or a manually trusted self-signed one.
- Player support for RTSPS (and SRTP) is uneven.
- A desktop export on `127.0.0.1` needs no certificate and keeps the
  network leg on the existing paired encryption.

**MediaMTX or SRT on the TV** is possible but has the same problems as any
direct TV export.
