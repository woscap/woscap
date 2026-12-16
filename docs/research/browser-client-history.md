# Browser prototype and measurements

Historical record from the 2026-12-13 review. Deployment and support statements refer to that period.

The browser is now the playback client. The native desktop client and its
launcher have been removed. The prototype notes and measurements below
record the migration; native comparison runs require a historical checkout.
See the [user guide](../guide.md) for current setup.

## Prototype: browser player through a PC bridge

`woscap browser TV_IP [--port 45830]` tests the browser half
before the TV changes. The helper keeps its native, pinned connection to the
TV and relays the TV's media datagrams unchanged to a browser on the same PC
over WebTransport. The browser does the reassembly, decoding and loss
feedback it would do against a TV endpoint. The TV needs no update and no
new browser handshake. Source: `apps/paired/browser_bridge.go` and
`apps/paired/web/`.

The page and the WebTransport endpoint listen only on `127.0.0.1`. The
printed URL carries the certificate hash and a random token in its fragment.
The page stores them for the tab and removes the fragment. The bridge
certificate is ECDSA P-256 and valid for 10 days. The page sends no-store,
a strict CSP (`'wasm-unsafe-eval'` only for the JPEG decoder) and the COOP and COEP headers. The bridge accepts only its own
origin and Host. TV builds exclude the bridge and WebTransport.

**Design rules** (lightweight, non-blocking):

- No framework, build step or third-party script: static files embedded in
  the helper. The only outside code is AMD's FSR 1 header pair, fetched by
  the worker the first time FSR is chosen. The one compiled file,
  `web/tiles.wasm`, is committed; `apps/paired/wasm/build.sh` rebuilds it
  (see JPEG below), so ordinary builds need no WebAssembly toolchain.
- The page thread only handles controls. A module worker owns WebTransport,
  both reassembly layers, loss feedback, WebCodecs and an OffscreenCanvas.
  It draws each picture as soon as it decodes. There is no frame queue, and
  the canvas is `desynchronized`.
- PCM goes from the worker to an AudioWorklet through a lock-free
  SharedArrayBuffer ring. The worklet waits for 20 ms of audio before
  playing and trims the buffer to 30 ms when it passes 80 ms.
- H.264 requests `gpuSlices`, so each slice leaves the TV as soon as it is
  coded. The worker joins the six slices in index order. The opening
  pictures still arrive whole. The decoder uses `optimizeForLatency` and is
  never reset, because the GPU stream has one IDR. After a decode error, a
  stall (pictures in, none out) or losing both opening IDRs, the worker
  restarts the stream, at most twice. After any decoder failure it uses
  `prefer-software` for the rest of the page's life. When it gives up, it
  stops the TV stream.
- After a start, the worker ignores datagrams until the bridge reports the
  new stream connecting. The bridge reports that only once the old stream
  has stopped, so the old stream's queued pictures never reach the new
  decoder.
- **JPEG** (adaptive tiles, the default format, and fixed MJPEG) decodes in
  WebAssembly: `web/tiles.wasm` is the desktop's own `tile-decoder.h` and
  libjpeg-turbo 2.1.4 (the TV's version), built by
  `apps/paired/wasm/build.sh`. It composes tile updates into raw I420
  without colour conversion, so the renderer converts with BT.709 limited
  range like the desktop. `createImageBitmap` would have converted with
  JPEG's BT.601 full range and blended chroma across atlas neighbours.
  Every update is applied in order, because tiles build on earlier ones;
  an update that changes nothing is not redrawn. Deblocking runs on the GPU
  as a port of `deblock.h` (`JPEG_DEBLOCK` in `renderer.js`) on the planes
  before conversion. Without WebGL2 only fixed MJPEG plays, through
  `createImageBitmap`.
- **Checks (2026-12-12, PC):** on recorded game, menu and shifted-copy pan
  streams (1,043 updates), the WASM decoder matched the native
  `tile-decoder.h` bit for bit, and the GPU filter matched `deblock.h`
  exactly in headless Chromium (`webtest/tiles-test.mjs`, recordings from
  `webtest/capture-tiles.py`). In Chromium on the RX 6750 XT, decoding a
  full-motion game update took 6.4 ms mean (p95 9 ms) on the worker thread,
  and upload plus GPU filtering 0.5 ms. Not yet streamed from the TV.
- The interface uses plain labels, neutral colours and one accent. Status
  text appears only while something is pending or failing. Statistics stay
  hidden until requested.

**Remote, pointer and menu.** While a stream plays, the bridge keeps one
pointer stream open, as the desktop does, and reconnects after 2 s.
Buttons use it rather than a new TLS connection. Mouse moves coalesce: only
the newest position waits while the TV answers the previous message. A click
takes the pending move with it, so it lands where the user clicked. The TV
reports HDMI or TV UI with each reply. Moves go to the TV only while its own
screens are in front. The system cursor is the pointer, because the TV maps
1920x1080 coordinates one to one. Over the TV's screens it takes the shape of
the TV's drop pointer at the picture's scale, hotspot on the tip, so the two
overlap when they agree. It hides after 5 s still. The page's
context menu mirrors the desktop's: Home, Back, inputs with their labels and
signal state, volume, TV panel off and full screen. The bar groups the TV's keys
(Back, Home, Input) and the stream (Start, format, bitrate or quality,
scaling, deblocking, sound; the format's tooltip describes the chosen format), shows the TV's name and stream in the middle, and
ends with Full screen and **More**: Stats for nerds (a panel floating over the
picture, with the event log), TV panel off, Save event log, Source code and
Report a bug (shown when `REPOSITORY` in `main.js` is set; the issue is
prefilled with the browser, settings, stats and recent events), and Forget
this TV. Inputs refresh when the menu opens and when the
pointer reports a change of foreground.

**Statistics.** Per picture, the worker measures **receive** (first to last
datagram) against **pacer**, the time the TV's 82 Mbps pacer needs for the
same bytes. It also measures **decode** (complete picture to decoder output)
and **draw**. The relay reports its slowest datagram each second.

**Results** (2026-12-11, B5 over the LAN, headless Chrome 159 on the PC).
The first pair used a static HDMI menu; the rest used Switch gameplay at
40–50 Mb/s.

| Test | Rate | First datagram → drawn, mean / p95 | Notes |
| --- | --- | --- | --- |
| GPU H.264, whole pictures | 60 fps, 2.8 Mb/s | 3.9 ms (received → drawn) | static menu |
| MJPEG fixed, quality 50 | 60 fps, 16.7 Mb/s | 4.5 ms (received → drawn) | static menu; 6 sequence gaps, none incomplete |
| GPU H.264, slices, no GPU in Chrome | 53–67 fps | 30–105 ms / 44–166 ms | software decode and canvas; decode queue up to 8 |
| GPU H.264, slices, GPU canvas, software decode | 60 fps | 15–17 ms / 21–25 ms | decode 5–7 ms, draw 1 ms, no losses |
| MJPEG, GPU canvas | 55–58 fps | 24 ms / 33–38 ms | image decode about 10 ms |
| GPU H.264, slices, WebGL2, 2560×1600 window | 60 fps, 8 Mb/s | 2.5 ms / 3.0 ms | static; same with FSR and deblocking; draw 0.6 ms |
| GPU H.264, slices, WebGL2, anti-ringing bicubic and deblocking | 60 fps, 39 Mb/s | 10.9 ms / 14.8 ms | motion; decode 1.8 ms, draw 0.6 ms |
| MJPEG, WebGL2 | 60 fps, 34 Mb/s | 15 ms / 18–20 ms | draw 3.1 ms (RGBA bitmap upload) |

Findings:

- **Chrome's hardware H.264 decoder rejected the GPU stream.** With
  VA-API on the AMD RX 6750 XT, it accepted pictures for seconds without
  output, then reported "Decoding error" every time. Software decoding is
  faster here anyway, because the stream has six slices to decode in
  parallel. The cause is unknown; the long-term grey reference is a
  candidate. Test Intel and NVIDIA before relying on hardware decoding.
- **quic-go congestion control holds pictures briefly.** Receive runs
  about 1–2 ms over the pacer on average and 5 ms at p95. The relay's
  slowest datagram reached 2–7 ms each second, because webtransport-go
  blocks once 32 datagrams are queued, and quic-go's Reno window (32 packets
  initially) and burst pacer (10 packets, at least 1 ms apart) limit the
  browser leg. **Removed:** `third_party/quic-go.patch` adds
  `Config.DisableCongestionControl`, and every media connection sets it
  (TV worker, native client and bridge). The worker's 82 Mbps pacer still
  shapes video. After the deploy, the relay's slowest datagram fell to
  0.16 ms or less, and receive matched the pacer (1.2 against 1.3 ms). That
  run had only 8 Mb/s of static content; repeat it with motion.
- Headless Chrome without a GPU is not a valid latency test: software
  drawing alone took 7–9 ms.

**Picture options (WebGL2).** The worker draws through WebGL2 when the
browser has it, and through the 2D canvas otherwise, with the options
disabled. WebGPU was not used because browser support is still patchy.
The shaders are the desktop client's, ported to GLSL ES 3.00 in
[`renderer.js`](../../apps/paired/web/renderer.js):

- Deblocking: `deblock.frag` as one pass into a texture, on by default for
  GPU H.264 only, as on the desktop.
- Scaling: Linear (the default), Bicubic, Bicubic (anti-ringing) and
  FSR 1 (no sharpening). Linear draws at source size and lets the
  compositor scale. The others draw at the picture's size on screen in
  device pixels, which the page reports from a `ResizeObserver`. NVIDIA
  Image Scaling is a compute shader on the desktop and is not ported yet.
- FSR 1 EASU uses AMD's headers unchanged apart from three textual fixes
  made when the shader is assembled: four `texelFetch` calls replace
  `textureGather`, the two bit-field helpers use the header's own portable
  forms, and `0` becomes `0u` where GLSL ES forbids the implicit conversion.
  `glslangValidator` accepts the result as GLSL ES 3.00.
- Software-decoded frames are I420 in CPU memory. Uploading a `VideoFrame`
  directly made Chrome convert it to RGB on the CPU, which took 12 ms a
  frame at 1080p. The worker now copies the three planes with
  `VideoFrame.copyTo` and converts them in a shader (BT.709 or BT.601 from
  the frame's colour space, limited or full range). That costs 0.6 ms, and
  its output matched Chrome's own conversion exactly on a test pattern.
  While one frame copies, a newer frame replaces any frame waiting behind
  it.

**Event log.** Statistics also shows an event log, and Save log writes it
to a text file. Each line has a local time to the millisecond, the same
clock format the bridge prints to its terminal, so the two line up with
each other and with screen recordings. The log records:

- the page: browser version, how it draws (WebGL2 and the GPU, or 2D),
  tab hidden or shown, full screen, errors shown;
- the worker: connection, start and stop, stream states, decoder setup and
  the first frame's format (a GPU frame means hardware decoding), decoder
  errors, restarts and why, WebGL context loss and restore, losses (at most
  one line a second), gaps of over 100 ms in arriving data, freezes of over
  150 ms between drawn pictures with what arrived and decoded meanwhile, a
  line after 1 s without a picture, and a decode queue above 10;
- the bridge (also sent to the page): video gaps of over 100 ms from the
  TV, datagrams it could not pass to the browser, loss reports from the
  browser, and relays slower than 20 ms.

A first Chrome run already showed one chain: the VA-API decoder failed and
Chrome lost the WebGL context in the same 2 ms, then restored it a second
later. A December 2026 Firefox recording froze for about 7 s, then showed
corruption and an automatic restart; the log is there to explain the next
one.

Still open: the camera test against the native client, pointer moves in the
TV UI (HDMI was in front during these tests), and real Chrome windows. Moving
the endpoint onto the TV waits for the reviewed handshake in [browser-pairing.md](../browser-pairing.md).

## What the user sees

1. Open **woscap → Pair a browser** on the TV. The TV displays a QR code
   and a short-lived invitation.
2. Scan the QR code, or open the player website on a computer and scan the
   code with its camera. Allow local network access if prompted.
3. Confirm the matching code on both screens and approve the browser on the
   TV. Choose **Start**. No helper, account or certificate installation.
4. Next time, open the site or installed web app and select the saved TV.
   **Manage devices** on the TV can disconnect and revoke a browser.

A desktop without a camera is the main usability gap. For the lab, allow
pasting the full invitation from a trusted device. Before release, test a
camera-free flow. A short code alone cannot tell a browser where the TV is
or authenticate its certificate. An optional rendezvous service could
exchange connection details using a reviewed password-authenticated protocol.
That adds infrastructure and metadata exposure. Defer it until we know
whether local setup is adequate.

## Connection and trust

```text
Trusted HTTPS site ── player files ──► Browser
                                         │
                              WebTransport over HTTP/3
                              direct LAN connection
                                         │
                                    webOS TV
```

The site serves the player. The TV terminates WebTransport and keeps capture,
encoding and authorization local. No media or remote commands pass through
the site. Cache the player for offline launches and test offline reloads.
First load still needs access to the site. The site can update code that
handles TV access, so use a dedicated origin, restrict scripts and exclude
third-party analytics.

**Open-source distribution.** Ship the same IPK to every TV. On first use,
each TV generates its own long-term identity and a separate WebTransport
key pair and certificate. Rotate the transport key and certificate locally
without changing the identity. Public certificates and fingerprints can be
shared. Keep private keys and live invitations out of source, builds and logs.
The QR code contains a secret invitation, so treat the whole code as private.

Each player site operator manages HTTPS for their own domain. Let users
explicitly approve a self-hosted player origin on the TV. A new origin
requires fresh pairing because browser storage is scoped to the origin.

**First connection.** Put the TV address, port, SHA-256 certificate hash,
TV identity and a random single-use invitation in the URL fragment. Read
and remove the fragment immediately. Keep it out of logs and persistent
storage. Expire the invitation after two minutes. Validate the destination
and restrict the TV endpoint to approved player origins.

The player passes the hash through `serverCertificateHashes`. This authenticates
the TV transport without a browser warning. It does not authorize the browser
or make the TV's own HTTPS page trusted. Use a short-lived P-256 certificate
valid for at most 14 days. If pinning or datagrams are unavailable, explain
the limitation and explain which browser features are required. Never ask users to bypass a warning.
See the [WebTransport certificate requirements](https://www.w3.org/TR/webtransport/)
and [browser connection options](https://developer.mozilla.org/en-US/docs/Web/API/WebTransport/WebTransport).

**Authorization.** Generate a non-exportable browser key with Web Crypto
and persist it in IndexedDB. Bind TV approval to the browser public key,
TV identity and fresh session challenge. Require proof of key possession
on reconnect. Reject expired, replayed and revoked credentials before
allowing capture, remote commands or replacement of an existing stream.
Clearing site data requires pairing again.

The native [CPace exchange](../../apps/paired/client.go) uses a TLS exporter
unavailable to page scripts. Specify and review the browser handshake,
including how both screens derive the confirmation code, before enabling
real TV controls. Preserve the existing native authentication guarantees.
The proposed handshake, storage, rotation and implementation plan are in
[browser-pairing.md](../browser-pairing.md).

## Reconnecting after changes

| Situation | Proposed behavior |
| --- | --- |
| Saved address and certificate still work | Connect and authenticate with the saved browser key. |
| Certificate rotates | While connected, cache the next certificate hash and validity window signed by the TV identity. Accept overlapping pins during rollover. |
| Browser missed rotation or TV address changed | Show **Refresh connection**. Scan or paste fresh TV details and verify the saved TV identity before updating the record. |
| TV identity changed | Require explicit new pairing. Never silently replace the trusted key. |

A signed update still needs a delivery path. Automatic recovery after a long
absence or DHCP change remains open. Test both cases before promising
one-click reconnects. Keep native discovery and Wake-on-LAN available.

## Media path

Add a browser endpoint alongside the [current protocol](../protocol.md).
Use reliable streams for authorization, settings and buttons. Use datagrams
for video, PCM and loss feedback. Require unreliable transport and size
fragments to the negotiated datagram limit. Preserve existing media framing
where it fits. Keep QUIC encryption. The [B5 measurements](../research/transport.md)
measure CPU cost and cannot establish display latency.

For GPU H.264, leave `gpuSlices` unset until the worker can handle
[both packet formats](../protocol.md#gpu-h264-slice-delivery). Reassemble
outer datagram fragments before parsing the video header. Submit one
complete access unit per encoded video chunk.

Start with fixed MJPEG, then H.264 via WebCodecs and PCM via AudioWorklet.
Reassemble in a worker, bound queues and discard late pictures. After loss,
resume dependent H.264 decoding at a valid recovery point. Offer only the
intersection of TV capabilities and tested browser decoders. Adaptive JPEG
tiles are now the default format; defer interpolation.

## Decision test

1. Measure native playback, then repeat with the browser on the same PC,
   TV, wired link, display, source, codec, bitrate and audio settings.
   Record browser, OS, firmware, refresh rate and decoder selection.
2. Film a frame counter on a reference display and the client together
   with a high-speed camera. Compare median, p95 and p99 delay over repeated
   runs. Include the compositor. Record dropped frames, stalls, audio drift,
   remote response time and CPU use on both devices.
3. Repeat under packet loss and CPU load. Test foreground playback across
   target browsers. Exercise denied LAN access, reboot, certificate expiry,
   address changes, revocation and an unsupported profile during playback.

**Adoption gate.** Require no measurable latency regression beyond the
native baseline's run-to-run variation and measurement precision. A test
that cannot resolve one frame at 60 Hz (16.7 ms) is inconclusive. Reject
apparent gains that come from extra drops, stalls or audio drift.

If the browser passes, trial the same endpoint with the native client.
If it falls short, keep native playback as the low-latency path and retain
the Flatpak and AppImage plans.
