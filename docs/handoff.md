# Engineering notes

## Start here

Use the [development guide](development.md) for builds and updates.
Check the installed binaries with `tools/dev/tv.sh check "$TV_IP"`.
An SSH deploy can change the sender without changing the package version.

On 2026-12-11 the B5 ran 0.2.13 with the accepted `gpu-live` sender. The
latency-cap candidate was rejected live as pixelated and blurry. Opening the
updated app replaced the previous 0.2.12 controller. The 0.2.13 controller
then picked up a binary replacement within ten seconds while idle,
preserving its PID and pairings.

Later on 2026-12-11 `tv.sh deploy --build --gpu build/gpu-live/gpu-shared`
(backup `backup.t6b1FX`) installed a controller and worker built against
the patched quic-go in `third_party/quic-go`. Media connections now set
`DisableCongestionControl`, so only the worker's 82 Mbps pacer shapes video.
The package version is still 0.2.13. Run a native desktop stream with
motion before relying on it.

The browser player runs through `tv-stream-connect browser` (see
[browser-client.md](browser-client.md)). Direct browser pairing with the TV
is specified, not built, in [browser-pairing.md](browser-pairing.md).

Browser player state at the end of 2026-12-11. All of it is uncommitted;
rebuild `tv-stream-connect` with `tools/dev/tv.sh build` to pick up the page,
because `web/` is embedded in the binary.
- WebGL2 renderer (`web/renderer.js`): YUV plane upload, deblocking, and
  Linear, Bicubic, anti-ringing Bicubic and FSR 1 EASU scaling. These are
  in the context menu and saved in localStorage. Keep FSR 1.0; the EASU code
  in 1.2 is identical. RCAS sharpening was offered, not requested.
- Event log in the page footer (**Save log**) and in the bridge's terminal.
  The user plays in Firefox and saw a freeze about 7 s long, then corruption,
  then an automatic restart, while recording with OBS. The cause is unknown.
  Ask for the saved log and the bridge lines the next time it happens.
- Full screen with F11 hides the page UI, like the Full screen button. The
  user did not want an extra F key.
- Not yet tested in a real Firefox window: the F11 detection, the event log,
  and WebGL2 with WebCodecs.

Next: implement [browser-pairing.md](browser-pairing.md). Hosting leans
towards GitHub Pages with a COOP/COEP service worker (see its Open
decisions). The page currently refuses to run unless `crossOriginIsolated`
is true, so the Firefox private window case needs its own message.

## Builds

These names identify local test artifacts, not downloadable releases.
Record the source revision and digest before distributing any binary.

| GPU sender under `build/` | B5 evidence |
| --- | --- |
| `gpu-live/gpu-shared` | Accepted baseline from 0.2.8. Passed exact decode and timing checks. |
| `gpu-latency/gpu-shared` | Rejected: 20 ms latency cap. Passed replay decoding; the user found the live picture pixelated and blurry. Do not deploy. |
| `gpu-motion/gpu-shared` | 0.2.7 added wider motion search and three input slots. |
| `gpu-direct/gpu-shared` | 0.2.6 used a two-slot handoff incompatible with the three-slot capture program. |

`build/gpu-mpeg2/gpu-shared` is overwritten by a default build. Packaging
that path accidentally regressed versions 0.2.11 and 0.2.12. Set
`GPU_BUILD_DIR` for experiments and choose `H264_GPU_BINARY` explicitly
when [building an IPK](development.md#install-a-full-ipk).

## Research

- [GPU sender latency, direct input and shader optimization](research/gpu.md)
- [1440p codec study and proposed HEVC experiment](research/1440p.md)
- [HDMI, framebuffer capture and remote input](research/capture.md)
- [JPEG, x264 and desktop processing](research/playback.md)
- [Hardware limits and diagnostic tools](research/README.md)
