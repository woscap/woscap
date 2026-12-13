# Paired protocol version 1

- Discovery uses DNS-SD `_tv-stream._tcp.local.`. The instance advertises
  version and public identity as hints. Peers authenticate the public identity
  through pairing or a previously pinned key.
- Control on TCP 45820 uses TLS 1.3 with ALPN `tv-stream-control/1` and Ed25519 client and TV
  identities. Each connection opens with a four-byte big-endian length
  followed by a UTF-8 JSON request, up to 128 KiB. Responses use the same
  framing and report failures in `error`. Commands include `status`, `inputs`,
  `panel`, `hdmi-status`, `set-hdmi`, `button`, `pointer-stream`, `start`, `stop`,
  `logs`, `report` and `report-status`. `button` accepts only the [allowed remote buttons](../apps/paired/remote_buttons.go).
- `report` starts a [TV report](tv-capabilities.md#tv-report-community-data-collection) and
  returns at once. Its `report` field holds the options: `probe`, optionally with
  `hw-encoder`. The TV refuses while a stream runs. `report-status` returns `state`
  (`idle`, `running`, `done` or `failed`), the current `step`, and at the end the
  report `text`, at most 64 KiB. `tv-stream-connect TV_IP --report DIR [--report-hw-encoder]`
  saves it as `tv-report-MODEL-DATE.txt`.
- `hdmi-status` returns the foreground HDMI port (`current`, with `0` for
  Home or apps) and webOS's input labels, cable state, and signal state.
  `set-hdmi` accepts an `input` from 1 through 4 and confirms the requested
  input reached the foreground. It does not start playback.
- The three-message CPace exchange is only available during the two-minute
  local pairing window and is limited to five attempts. Its channel binding
  includes the TLS exporter and the playback label. Associated data
  binds the long-term keys to the exchange. Normal operations require a
  pinned key. The one-time phrase is never sent as a control field.
- The helper sends `start-capture` for Auto or UI and `start` for HDMI.
  Both return a UDP port on success for a single worker, scoped to the
  requesting client key. The worker uses QUIC with ALPN `tv-stream-media/1`,
  mutual public-key pinning, and no early data. Video and audio use datagrams.
  The media prefix holds track (one byte), packet sequence (four bytes,
  big-endian), fragment index (one byte), and fragment count (one byte).
  Tracks 0 and 1 carry existing video and PCM packets. A feedback datagram
  uses track byte 2 followed by the existing four-byte loss notification.
  Startup datagrams carry track byte 3 and one byte identifying a waiting
  HDMI port (1–4), or 0 when capture is starting. The worker reports terminal
  startup failures through the QUIC application close reason.
  Workers shut down on Stop, QUIC closure, or 30 seconds of connection
  inactivity. The client generates a 16-byte session ID for each start. A late
  stop from an earlier session cannot stop its replacement.
- Paired clients can control playback. Developers upload builds over SSH.

## GPU H.264 slice delivery

A receiver that supports both formats can send `"gpuSlices":true` in the
start request for `h264-gpu-60`. Omit it for whole pictures. Older workers
ignore this field. Both copies of the initial headers and grey IDR still
use whole pictures. The QUIC media prefix and loss feedback are unchanged.

Each reassembled video packet begins with three big-endian uint32 fields.
The first is the picture sequence. If bit 31 of the second field is clear,
that field is the whole picture length. If set, bits 30–28 hold the slice
index (0–5) and bits 27–0 hold that slice's byte length (1 to 1 MiB).
The third field is the byte offset within the picture or slice. Offsets
are multiples of 1200 and payloads are 1200 bytes except for the last
fragment of each picture or slice.

All six slices share a sequence. Accept them in any order, ignore duplicates
and enforce the aggregate picture limit. Concatenate the complete Annex B
NAL units in index order for one decoder input. Discard an incomplete
picture when a newer one arrives and report loss as for whole pictures.

## Remote input

Desktop buttons reuse an active pointer stream. Without one the desktop
sends a separate button request. The helper reports `hdmi` or `ui` over
`TVSTREAM_STATUS_FD` so the desktop can disable pointer input on HDMI.

The controller drives the TV's `networkinput` pointer socket (32-bit big-endian
length prefix, then `type:move`, `type:click` or `type:button` text). webOS
accelerates each move message on each axis separately, regardless of timing, and
caps one message at 58 px. Measured on the B5 in the TV's 1920×1080 UI
coordinates: a move of 2 goes 2 px, 5 goes 11, 10 goes 31, and 20 or more goes
58. `apps/paired/pointer.go` therefore builds each movement from those steps,
tracks the cursor's position, and pins it to the top-left corner first, and
again after 5 s without movement. After 15 s idle it first sends a 1-unit wake
move and waits 150 ms. Measured on the B5: after 20 to 30 s idle, webOS merges
the first queued events into one movement, so an immediate re-pin fell 264 px
short and every later move was off. 100 ms after a wake move was enough. Bursts
are exact otherwise; the TV app hook measured all targets within 1 px. After a
remote button (UP, DOWN, LEFT, RIGHT tested), webOS shows the cursor at the
screen centre (960, 540). The first move after the key then loses its
horizontal part if it also has a vertical one, so the controller sets its
position to the centre and sends a 2 px horizontal step first. When the app in
front changes, for example after a key on the TV's own remote, which the
controller does not see, the next move pins the cursor again. Other firmware may
scale differently.
Re-measure with a temporary `mousemove` hook in the TV app's page, which reports
the cursor's coordinates. It needs the app in the foreground and nobody using
the remote. `com.webos.service.mrcu/cursor/setPosition` (`posX`, `posY`) answers
"Magic Remote is not Ready" without an active Magic Remote.
