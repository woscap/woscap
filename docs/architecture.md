# Architecture

The TV captures HDMI or the webOS interface, encodes video and sends
media to one paired browser. The browser reassembles, decodes and displays
video, buffers audio and handles optional upscaling.
This division keeps playback work off the B5's four Cortex-A73 cores.

## System overview

```mermaid
flowchart LR
  subgraph PC["Browser"]
    UI["Player controls<br/>apps/player/web/main.js"]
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
| Browser player | `apps/player/web/` | Browser | Menus, decoding, display, audio and upscaling |
| Paired helper `woscap` | `apps/cli/` | PC | Discovery, pairing, control requests, QUIC media receive, CLI |
| Controller `woscap-control` | `apps/tv/control/` | TV, ARM64, started at boot | Paired TLS control server, mDNS advert, pairing window, HDMI status and switching, remote buttons and pointer (webOS `networkinput` socket), starts workers |
| Worker `woscap-worker` | `apps/tv/worker/` | TV, ARM64, one per stream | QUIC media server, capture lock, launches capture, encoder and PCM sender, relays their packets |
| Capture `woscapd` | `apps/tv/capture/` | TV, ARM32 native Luna service | Loads LG's 32-bit `libvtcapture.so.1`, copies NV12 frames into the shared ring or GPU input planes. `capture-1440p.so` adds the 4K→1440p downscale |
| Encoders | `tools/diagnostics/{jpeg-shared,x264-shared,gpu-mpeg2,htj2k}` | TV; GPU sender is ARM32 (32-bit `libmali.so`), the rest ARM64 | Read the ring, encode, send framed UDP to the worker |
| PCM sender | `apps/tv/audio/` | TV, ARM64 | Captures audio and sends raw PCM packets |
| webOS app | `apps/tv/webos-app/` | TV launcher | Pairing screen, setup check, boot hook (`startup.sh` → `manage.sh boot`) |

The Go module lives in `apps/`. The CLI, controller, and worker have separate
entry points. The common wire types and framing live in `apps/internal/protocol/`.
The PC binary embeds the browser assets from `apps/player/` for local serving.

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

- **Self-restart** (`apps/tv/stream/self_update.go`, controllers after 0.2.12).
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
  K->>K: validate request, serialize replacement, stop current stream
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

- **One stream.** Native and browser starts share request validation. A rejected
  start leaves playback intact. Valid starts and explicit stops serialize at
  the controller. Each accepted start replaces the previous stream once it
  acquires the lock. An unsuccessful launch leaves the controller idle after
  cleanup. The previous session is lost once stopped.
- **Capture lock.** Only one capture may run at a time. The worker, and
  every deploy, install or restart, takes
  `/var/lib/webosbrew/woscap/.capture-test.lock`. Deploys, installs and
  restarts stop an active stream first.
- **Sources.** The browser uses Auto. It captures HDMI while the
  foreground input has signal, and otherwise captures the TV UI. HDMI uses
  `libvtcapture`, or `libdile_vt` on firmware without it (1080p shared memory only).
  UI capture tries `libhalgal`, `libgm`, then Luna screenshots. The encoder and
  QUIC session stay up during the handoff.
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
  `tools/dev/tv.sh logs`.

See the [wire protocol](protocol.md) for codec IDs, the
[production dependency map](production-dependencies.md) for encoder and capture
interfaces, and the [browser media pipeline](browser-client.md) for decoding.
[Compatibility](compatibility.md) is the plan for other TV models and for players and
TVs of different versions.

## Security model

Native peers pin Ed25519 keys and use CPace bound to the TLS exporter at
pairing. The browser pins TV-signed short-lived transport certificates and
uses its own P-256 identity bound to its origin. Native media authenticates the
requesting peer key, and browser media requires a single-use ticket and matching
origin. Root SSH and the local Unix socket form separate management boundaries.
See [native protocol](protocol.md), [browser pairing](browser-pairing.md) and
[security review](security-review.md).

## Repository map

| Path | Contents |
| --- | --- |
| `apps/player/web/` | Browser player, media worker, renderer and audio worklet |
| `apps/cli/` | PC CLI and local browser bridge |
| `apps/tv/stream/` | TV controller and stream worker implementation |
| `apps/internal/protocol/` | Protocol shared by the CLI and TV services |
| `apps/tv/webos-app/` | webOS app, `manage.sh`, `startup.sh`, `services.json` |
| `apps/tv/capture/` | Native capture service |
| `tools/dev/` | Build, package, deploy, check and TV helper scripts |
| `tools/diagnostics/` | Encoders, capture probes, benchmarks and experiments. Each has a README |
| `docs/` | This page, development guide, handoff, hardware inventory, credits |
| `build/` | Git-ignored outputs, logs, captures and SDKs |
