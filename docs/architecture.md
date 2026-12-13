# Architecture

The TV captures HDMI or the webOS interface, encodes video and sends
media to one paired browser. The browser reassembles, decodes and displays
video, buffers audio and handles optional upscaling.
This division keeps playback work off the B5's four Cortex-A73 cores.

## System overview

```mermaid
flowchart LR
  subgraph PC["Browser"]
    UI["Player controls<br/>apps/paired/web/main.js"]
    VIDEO["Media worker<br/>WebAssembly / WebCodecs / WebGL2"]
    UI --> VIDEO
  end

  subgraph TV["LG webOS TV (root)"]
    APP["webOS app<br/>index.html + manage.sh<br/>apps/tv/webos-app"]
    CTL["woscap-control<br/>controller, resident"]
    WORKER["woscap-worker<br/>one per stream"]
    ENC["encoder sender<br/>jpeg-shared / x264-shared /<br/>gpu-shared / htj2k-shared /<br/>x264-1440p / jpeg-1440p"]
    PCM["pcm-sender"]
    CAP["woscapd<br/>native Luna service, ARM32<br/>apps/tv/capture"]
    LG["LG libvtcapture.so.1<br/>V4L2 /dev/video60"]
    APP -- "Homebrew exec:<br/>setup / pair / forget" --> CTL
    CTL -- "spawns" --> WORKER
    WORKER -- "spawns" --> ENC & PCM & CAP
    CAP -- "NV12 shared ring<br/>or GPU DMA-BUF" --> ENC
    CAP --> LG
    ENC -- "loopback UDP" --> WORKER
    PCM -- "loopback UDP" --> WORKER
  end

  UI <-- "control: WebTransport, UDP 45821" --> CTL
  WORKER -- "media: WebTransport datagrams, UDP 45823" --> VIDEO
```

The browser pairs with the TV directly, without the PC helper `woscap`
([browser-pairing.md](browser-pairing.md)). The controller serves
WebTransport for it on UDP 45821, and a plain-HTTP redirect on TCP 80
(`http://tv-eth0.local`, an mDNS host name the controller answers for). The worker serves that browser's media over
WebTransport on UDP 45823.

| Part | Source | Runs as | Role |
| --- | --- | --- | --- |
| Browser player | `apps/paired/web/` | Browser | Menus, decoding, display, audio and upscaling |
| Paired helper `woscap` | `apps/paired/` (default build tags) | PC | Discovery, pairing, control requests, QUIC media receive, CLI |
| Controller `woscap-control` | `apps/paired/` (`-tags tvcontrol`) | TV, ARM64, started at boot | Paired TLS control server, mDNS advert, pairing window, HDMI status and switching, remote buttons and pointer (webOS `networkinput` socket), starts workers |
| Worker `woscap-worker` | `apps/paired/` (`-tags tvworker`) | TV, ARM64, one per stream | QUIC media server, capture lock, launches capture, encoder and PCM sender, relays their packets |
| Capture `woscapd` | `apps/tv/capture/` | TV, ARM32 native Luna service | Loads LG's 32-bit `libvtcapture.so.1`, copies NV12 frames into the shared ring or GPU input planes. `capture-1440p.so` adds the 4K→1440p downscale |
| Encoders | `tools/diagnostics/{jpeg-shared,x264-shared,gpu-mpeg2,htj2k}` | TV; GPU sender is ARM32 (32-bit `libmali.so`), the rest ARM64 | Read the ring, encode, send framed UDP to the worker |
| PCM sender | `tools/diagnostics/jpeg-shared` | TV, ARM64 | Captures audio and sends raw PCM packets |
| webOS app | `apps/tv/webos-app/` | TV launcher | Pairing screen, setup check, boot hook (`startup.sh` → `manage.sh boot`) |

The Go code is one module built three ways. Build tags select the role
(`role_control.go`, `role_worker.go`, `role_all.go`).

## On the TV

### Installed layout

The IPK installs into the developer app area. webOS registers the capture
service and gives its executable a Luna role. That role lets LG's capture
library register its `com.webos.rm.client.*` name. The same binary started
from `/tmp` fails with `LSRegisterPubPriv FAILED`, so capture must always run
from the installed path.

```
/media/developer/apps/usr/palm/
├── applications/org.webosbrew.woscap/
│   ├── appinfo.json, index.html, manage.sh, startup.sh, icons
│   ├── bin/  woscap-control  woscap-worker  pcm-sender
│   │         jpeg-shared  x264-shared  htj2k-shared  gpu-shared
│   │         x264-1440p  jpeg-1440p
│   └── .woscap-state/   identity, paired peers and browsers, transport
│                           certificates, control.sock (not in the IPK)
├── services/org.webosbrew.woscap.service/
│   └── woscapd  capture-1440p.so  services.json
└── packages/org.webosbrew.woscap/packageinfo.json   installed version

/var/lib/webosbrew/init.d/55-woscap -> .../startup.sh   boot hook (made at first pairing)
/var/lib/webosbrew/woscap-paired.log                     controller log
/var/lib/webosbrew/woscap/.capture-test.lock             capture lock (directory)
/media/developer/apps/.woscap-deploy/                    deploy backups and logs
```

### Controller lifecycle

Homebrew Channel runs the boot hook at startup. The hook starts
`manage.sh boot`, which starts `woscap-control serve` in the background,
but only if the app has been paired once (`.woscap-state` exists) and the
capture role is installed. The controller then runs until the TV reboots or
someone stops it.

**App updates restart the controller themselves.** The webOS installer and
Homebrew Channel only replace files. The controller was started by the boot
hook, so webOS does not know about it, and the old process would otherwise keep
running with `/proc/PID/exe` ending in `(deleted)`. Two mechanisms cover this,
so a user only has to install the update:

```mermaid
flowchart LR
  U["IPK update<br/>(Homebrew Channel or tv.sh install)"] --> F["new woscap-control<br/>on disk"]
  F --> W{"controller checks its<br/>binary every 5 s"}
  W -->|"replaced, unchanged for 5 s,<br/>no stream running"| X["exec new binary<br/>same PID, same pairings"]
  W -->|"stream running"| W
  F --> L["user opens woscap:<br/>manage.sh setup"]
  L -->|"controller binary replaced<br/>and no stream"| R["stop it, manage.sh boot"]
```

- **Self-restart** (`apps/paired/self_update.go`, controllers after 0.2.12).
  When the controller's file is replaced and no stream is running, it `exec`s the
  new binary. It waits until the file has been unchanged for one check, and it
  only runs an ELF file. Streams are never interrupted. The worker, capture
  and encoders start from disk for each stream, so they need no restart.
- **App launch** (`manage.sh setup`). Opening the app restarts a controller
  still running a replaced binary. This covers controllers from before
  self-restart, including the first upgrade from 0.2.12.

`tools/dev/tv.sh install` and `deploy` still restart the controller right away,
so development tests don't wait. `tools/dev/tv.sh check` reports a stale
controller.

The TV app talks to the controller only through `manage.sh`, via Homebrew
Channel's exec service. It calls `setup` (the read-only capture role check),
`pair` (open a pairing window, return the three words), `computers` and
`forget`. These go over the controller's local Unix socket
(`woscap-control local`).

### A stream

```mermaid
sequenceDiagram
  participant B as Browser
  participant K as Controller (TV)
  participant W as Worker (TV)
  participant E as Encoder
  participant P as Capture
  B->>K: authenticated WebTransport start (Auto)
  K->>K: stop current stream and validate request
  K->>W: spawn worker with browser media ticket
  K-->>B: media endpoint and ticket
  B->>W: WebTransport connect and ticket
  W->>W: take capture lock
  W->>E: start encoder (creates ring)
  W->>P: start installed capture executable
  P->>E: NV12 frames via ring / DMA-BUF
  E->>W: framed UDP on loopback
  W->>B: WebTransport media datagrams
  B->>W: loss feedback
  B->>K: Stop
  W->>W: stop children, release lock, exit
```

- **One stream.** The TV runs one stream at a time. A start from any paired
  computer stops the running stream before the replacement is validated.
  Even a rejected request can interrupt playback. See the [release review](release-review.md).
- **Capture lock.** Only one capture may run at a time. The worker, and
  every deploy, install or restart, takes
  `/var/lib/webosbrew/woscap/.capture-test.lock`. Deploys, installs and
  restarts stop an active stream first.
- **Sources.** The browser uses Auto. It captures HDMI while the
  foreground input has signal, and otherwise captures the TV UI. The worker
  tries the framebuffer first, then Luna screenshots if that process exits. The encoder and QUIC
  session stay up during the handoff.
- **Ring.** Capture writes 1080p (or 1440p) NV12 into a three-slot
  shared-memory ring (`tools/diagnostics/x264-shared/shared-capture.c`,
  `frame-ring.h`). Slot ownership uses 32-bit atomics and a futex shared by the
  32-bit and 64-bit processes. In GPU direct mode (`direct=1`), capture writes
  into the GPU sender's DMA-BUF planes instead. The ring then carries only
  timestamps and slot ownership. The capture program and GPU sender must come
  from the same version.
- **Pacing.** The worker paces video at 82 Mbps (`WOSCAP_PACE_MBPS`). That
  leaves room on the 100 Mbps link for audio and QUIC overhead.
- **Logs.** The controller keeps the latest stream's sender log. Read it with
  `tools/dev/tv.sh TV_IP logs`.

### Encoders

The browser exposes adaptive JPEG tiles, GPU H.264 and fixed MJPEG.
The CLI also supports the experimental codecs below. The worker maps each to a sender
binary (`senderFilename` in `apps/paired/media.go`).

| Codec | Binary | Notes |
| --- | --- | --- |
| MJPEG fixed / adaptive / Huffman / tiles / adaptive tiles (IDs 1–5) | `jpeg-shared` | libjpeg-turbo, ARM64, worker threads |
| 1080p30 / 1080p60 H.264 software (IDs 6, 8) | `x264-shared` | libx264 through FFmpeg or directly |
| 1080p60 H.264 GPU (ID 9) | `gpu-shared` | Vulkan compute on the Mali-G57 does motion search, transforms and reconstruction. CPU threads write CAVLC. See [the GPU encoder README](../tools/diagnostics/gpu-mpeg2/README.md) |
| HTJ2K (ID 7) | `htj2k-shared` | Experimental |
| 1440p30 H.264 / MJPEG (IDs 10, 11) | `x264-1440p`, `jpeg-1440p` | Fed by `capture-1440p.so` |

The TV's hardware H.264 encoder (720p only) is not used in paired mode. See
[b5-media-inventory.md](b5-media-inventory.md).

## In the browser

The static player lives in `apps/paired/web/` and can be hosted on the
published site or served locally with `woscap player`.

- **Controls.** The page pairs or signs in directly to the TV, sends remote
  and playback commands, and shows status and diagnostics.
- **Video.** A module worker reassembles media, decodes JPEG tiles with
  WebAssembly or H.264 with WebCodecs, and draws with WebGL2. The renderer
  provides deblocking, bicubic scaling and FSR 1.
- **Audio.** PCM passes through a shared ring to an AudioWorklet.
- **Development bridge.** `woscap browser TV_IP` retains a native connection
  to the TV and relays media over WebTransport for local browser testing.
  The CLI and bridge remain available; the SDL desktop application has
  been removed.

See [browser playback](browser-client.md) and [browser pairing](browser-pairing.md).

## Security model

- **Identities.** Native CLI peers use Ed25519 keys with mutual key pinning.
  Browsers use P-256 keys and verify TV-signed transport certificate hashes
  over WebTransport.
- **Pairing.** The user opens **Pair a device** on the TV, which shows three
  words. A three-message CPace exchange, bound to the TLS exporter, proves that
  both sides know the words and pins both keys. The window lasts two minutes
  and allows five attempts. The words are never sent. Browser pairing uses its WebTransport transcript
  binding; see the browser pairing design.
- **Authorization.** Only pinned clients can use control commands. A started
  stream's UDP port accepts only the requesting client's key. Developers use
  root SSH separately for updates.
- Protocol details: [Paired protocol version 1](protocol.md).

## Repository map

| Path | Contents |
| --- | --- |
| `apps/paired/web/` | Browser player, media worker, renderer and audio worklet |
| `apps/paired/` | Go paired helper, controller and worker |
| `apps/tv/webos-app/` | webOS app, `manage.sh`, `startup.sh`, `services.json` |
| `apps/tv/capture/` | Native capture service |
| `tools/dev/` | Build, package, deploy, check and TV helper scripts |
| `tools/diagnostics/` | Encoders, capture probes, benchmarks and experiments. Each has a README |
| `docs/` | This page, development guide, handoff, hardware inventory, credits |
| `build/` | Git-ignored outputs, logs, captures and SDKs |
