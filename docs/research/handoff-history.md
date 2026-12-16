# Engineering and deployment history

Historical record from the 2026-12-13 review. Deployment and support statements refer to that period.

## Start here

Use the [development guide](../development.md) for builds and updates.
Check the installed binaries with `tools/dev/tv.sh check "$TV_IP"`.
An SSH deploy can change the sender without changing the package version.

On 2026-12-11 the B5 ran 0.2.13 with the accepted `gpu-live` sender. The
latency-cap candidate was rejected live as pixelated and blurry. Opening the
updated app replaced the previous 0.2.12 controller. The 0.2.13 controller
then picked up a binary replacement within ten seconds while idle,
preserving its PID and pairings.

Later on 2026-12-11 `tv.sh deploy --build --gpu build/gpu-live/gpu-shared`
(backup `backup.t6b1FX`) installed a controller and worker built against
the patched quic-go (`third_party/quic-go.patch`). Media connections now set
`DisableCongestionControl`, so only the worker's 82 Mbps pacer shapes video.
The package version is still 0.2.13. Run a native desktop stream with
motion before relying on it.

### State on 2026-12-12

- **The B5 runs 0.2.15 as `org.webosbrew.woscap` (installed 2026-12-12
  20:51 with `tv.sh install`, a fresh install).** The old
  `org.webosbrew.tvstream4k` app was uninstalled from the launcher; its
  controller kept running from the deleted files and held ports 80, 45820 and
  45821 until it was killed, and its boot hook `55-tv-stream` was left
  dangling and removed by hand. Pairings and the TV identity start fresh.
  The GPU sender is the one `build-ipk` compiles from source
  (`build/tv/gpu-mpeg2/gpu-shared`, md5 `fb45bb8e…`), not `gpu-live`:
  exact decoding and timing on the B5 are not yet checked.
- **0.2.15 adds** the TV app's gear → **Advanced settings** → **Streaming client URL** (published
  site or the PC's development player), versions in the TV app and the player, and
  clearer pairing-address wording. `tv.sh build-install` is the default
  update path ([build.md](../build.md)).

- **The B5 runs 0.2.14 (installed 2026-12-12 15:25)** with the `gpu-live`
  sender: browser pairing, the TV app's Pair a device view and the mDNS
  names `tv.local`, `tv-eth0.local` (192.168.1.166) and `tv-wlan0.local`
  (192.168.1.153), all checked from the PC. The B5 has Ethernet and Wi-Fi
  up on one subnet. The redirect goes to `http://localhost:45830`, so run
  `build/paired/woscap player` on the PC. `tv.sh deploy` and
  `install` no longer need the PC paired: the idle check uses SSH.

- **Browser pairing is built.** A browser opens the redirect address the TV
  shows while pairing, enters the three words, and then signs in to the TV
  directly over WebTransport, with three months of signed certificate
  hashes ([browser-pairing.md](../browser-pairing.md)). It passed the Go and
  CPace tests and headless Chrome against a local controller and against
  Beanjar. It is on the B5 since 0.2.14.
- **Beanjar still runs the browser build as 0.2.13.**
  `build/paired/org.webosbrew.woscap_0.2.13_all.ipk` holds an earlier
  browser build under the old version number. Install 0.2.14 on Beanjar to
  match the B5.
- **Beanjar browser testing.** `tools/dev/beanjar.sh` gives the host's
  loopback the VM's address 10.0.2.15 until reboot (`nmcli device modify`,
  no sudo) and relays TCP 45822 (to the VM's port 80) and UDP 45821/45823
  into the VM (`tools/dev/beanjar-relay.py`). Open `http://10.0.2.15:45822`
  on the host. Steps are in [testing.md](../testing.md). Beanjar emulates the ARM CPU
  in software and has no Mali GPU or HDMI capture: use it to check that
  things work, not for speed. MJPEG from its UI capture runs at about
  1.5 fps, and GPU H.264 cannot start there.
- **Onboarding: `http://tv-eth0.local` on port 80.** The controller
  answers mDNS for `tv.local` and one name per interface, `tv-eth0.local`
  and `tv-wlan0.local` (`tv-2.local` and so on when a name is taken;
  `mdnshost.go`; the names are placeholders) and serves the redirect on TCP 80 at all
  times, with 45822 as the fallback when it is not root. While pairing is
  closed the page waits and reloads itself. The TV app shows a table with
  each network's name, IP address and description. Deployed to Beanjar on 2026-12-12 (`tv.sh deploy --build`,
  backup `backup.TPGTUB`); the app page change needs an IPK install. On the
  B5 since 0.2.14, where the names resolve from the PC. Test name resolution
  on the B5, because Beanjar's NAT stops multicast ([browser-pairing.md](../browser-pairing.md#host-name)).
- **Formats per TV.** Agreed: a diagnostic on the TV decides which formats
  each TV offers and which is the default, with a small table only for
  limits a probe must not trigger ([tv-capabilities.md](../tv-capabilities.md)).
  The browser player now defaults to adaptive JPEG tiles, which run on the
  TV's CPU and so on every TV.
- **Browser JPEG tiles (2026-12-12, uncommitted, not yet streamed).** The
  player offers JPEG tiles 1080p60 (default), H.264 1080p60 and MJPEG
  1080p60, with a description for each. JPEG decodes in WebAssembly
  (`web/tiles.wasm`, rebuilt by `apps/player/wasm/build.sh`; it needs
  `brew install lld wasi-libc wasi-runtimes`), which also fixes browser
  MJPEG colours (BT.709 limited, as on the desktop). Deblocking for JPEG
  runs on the GPU. Both matched the desktop's C code exactly on recorded
  streams ([browser-client.md](../browser-client.md)). The page CSP gained
  `'wasm-unsafe-eval'`. **Still to do:** a live stream from the B5. Bridge
  mode needs this PC paired again (it reported "computer is not paired");
  direct mode needs a controller with `mjpeg-tiles-adaptive` in
  `browserCodecs` (`tv.sh deploy --build --gpu build/gpu-live/gpu-shared`).
  Then compare tiles with GPU H.264 side by side; later, move shifted-copy
  planning to the TV's GPU.
- **GPU encoder portability.** The shaders assume 16-wide subgroups, which
  holds on Valhall (the B5's G57) but not on Bifrost (G31, G52, ...), where
  the stream would be silently wrong. The Mali Offline Compiler shows no
  spills on any Mali GPU and per-core costs from 0.64x (G615/G720) to 2.8x
  (G31) of the G57 ([research/gpu.md](../research/gpu.md#portability-to-other-mali-gpus-2026-12-12)).
  [research/lg-tv-gpus.md](../research/lg-tv-gpus.md) maps LG models to GPUs:
  the 2022-25 C series has a Mali-G52 MP3 (Bifrost, so the encoder needs
  the small-subgroup path there, and Vulkan in its driver is unconfirmed),
  the B4/B5 a G57 MC1, the G4 (probably G5) a G510, and many 2025-26 LCD
  sets PowerVR (MJPEG only).

For development, `woscap player` serves the page on
`http://localhost:45830`, the TV's default allowed origin. The PC bridge
(`woscap browser`, [browser-client.md](../browser-client.md)) still
works.

Browser player state at the end of 2026-12-11. Rebuild `woscap`
with `tools/dev/tv.sh build` to pick up the page, because `web/` is embedded
in the binary.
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

Next, in order:
1. Measure a browser H.264 stream from the B5's 0.2.14 against native QUIC
   (worker CPU, losses). Test in Firefox too.
2. The first step of [tv-capabilities.md](../tv-capabilities.md): the GPU
   sender's startup checks (subgroup size, features, driver), and the TV
   sending its working formats to the clients.
3. Bifrost support for the C series: check Vulkan in a C-series TV's
   `libmali` and run `gpu-caps` there, then add the small-subgroup path and
   test it under lavapipe or SwiftShader with a small subgroup size.
4. Choose the release origin and hosting. Hosting leans towards GitHub Pages
   with a COOP/COEP service worker (see the Open decisions in
   [browser-pairing.md](../browser-pairing.md)). The page refuses to run unless
   `crossOriginIsolated` is true, so the Firefox private window case needs
   its own message.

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
when [building an IPK](../development.md#install-a-full-ipk).

## Research

- [GPU sender latency, direct input, shader optimization and portability](../research/gpu.md)
- [GPUs in LG webOS TVs by model](../research/lg-tv-gpus.md)
- [1440p codec study and proposed HEVC experiment](../research/1440p.md)
- [HDMI, framebuffer capture and remote input](../research/capture.md)
- [JPEG, x264 and desktop processing](../research/playback.md)
- [Hardware limits and diagnostic tools](../research/README.md)
