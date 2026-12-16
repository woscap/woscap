# Security review

Source review and host regression evidence for the 2026-12-13 design actions.
Physical capture, webOS role enforcement and deployed browser origins remain
release acceptance items.

## Trust boundaries

| Boundary | Authority and controls | Source |
| --- | --- | --- |
| Unauthenticated LAN | Native TLS discovery and pairing, HTTP redirect, browser WebTransport pairing. Native admission and pairing attempts have per-address and global limits. The redirect supplies connection parameters, while trusted identity comes from CPace and signed records. | [Native controller](../apps/tv/stream/server.go), [browser redirect and admission](../apps/tv/stream/browser_tv.go) |
| Paired LAN peer | A pinned native identity may control TV UI, may replace playback and can request diagnostic data. The controller uses allow-listed operations and encoder options. Native media pins the initiating peer. | [Dispatch](../apps/tv/stream/server.go), [sender arguments](../apps/tv/stream/media.go), [report actions](../apps/tv/stream/report.go) |
| Browser and origin | A permitted origin still needs CPace for pairing or a P-256 key for sign-in. The signed challenge binds both identities, origin, pin list and nonces. Origin code can act with credentials the browser stores for that origin. | [Browser authentication](../apps/tv/stream/browser_tv.go), [client key and pin handling](../apps/player/web/tvlink.js) |
| Browser media | Ticket and exact origin authorize one worker session. An atomic claim prevents repeat use, and a listener that receives no accepted request expires after ten seconds. Decoders treat media as untrusted input within a paired connection. | [Media worker](../apps/tv/stream/browser_media.go), [packet assembly](../apps/player/web/fragments.js), [WASM wrapper](../apps/player/wasm/tiles.c) |
| Local processes | The booted controller runs in the rooted app environment, serves a mode-0600 Unix socket and stores credentials in a private state directory. The native capture executable needs its installer-generated Luna role and firmware device access. Sender children need their ring, local media sockets and codec/device access. A hardware-backed privilege inventory for those children remains open. | [Controller setup](../apps/tv/stream/server.go), [identity storage](../apps/internal/protocol/protocol.go), [launcher](../apps/tv/webos-app/manage.sh) |
| Distribution | The package executes native TV code and the browser origin serves active code. The package build pins upstream archives and verifies Go modules. Release provenance also depends on the workflow, the committed WASM file and the source origin's publishing credentials. | [Container inputs](../tools/tv-build/Containerfile), [module patch](../tools/dev/quic-go.sh), [WASM build](../apps/player/wasm/build.sh), [release checks](../.github/workflows/tv-release.yml) |

## Confirmed from source and regressions

- A rejected start previously stopped the active stream. A paired peer could
  interrupt playback with invalid session or sender settings. Both transports
  now share validation before replacement. Concurrent starts and failed worker
  launch are covered by the controller role test. Starts recheck ownership
  under the lifecycle lock so revocation and replacement serialize.
  [Replacement](../apps/tv/stream/server.go), [rejection regression](../apps/tv/stream/stream_replacement_test.go),
  [lifecycle regression](../apps/tv/stream/stream_replacement_control_test.go)
- Browser authentication and session registration were separate lock sections.
  Revocation during that interval could miss a just-authenticated session.
  Registration now rechecks the pairing record under the same lock used by
  revocation. The existing browser integration test checks sign-in and forget.
  Add coverage that controls the exact registration/revocation interleaving.
  [Session registration and forget](../apps/tv/stream/browser_tv.go),
  [browser integration](../apps/tv/stream/browser_tv_test.go)
- The browser reassembler only pruned by serial-number age and had no
  independent pending-entry cap. Browser and native paths now cap pending
  entries and enforce the complete packet size. This bounds retained
  fragment state for a media peer regardless of sequence order.
  [Browser implementation](../apps/player/web/fragments.js),
  [native implementation](../apps/cli/client.go),
  [browser regression](../apps/player/webtest/fragments.test.mjs)
- The public issue URL included recent event text and a TV name. A user
  opening the issue link could send LAN identifiers in the request URL before
  saving an issue. Prefill now uses selected settings, versions and statistics.
  The local event log remains available for review. Add a browser regression
  with sensitive sentinel values in the event log and the displayed TV name.
  [Issue link](../apps/player/web/main.js)

The older `FINDING` comments in `security_poc_test.go` describe the pre-fix
pairing-attempt and connection-slot problems. The current assertions verify
legitimate pairing and status under pressure from another address. The suite
also verifies pinned media, refusal of an unpaired key and CPace relay failure.
Browser tests cover wrong origins, wrong tickets, consumed tickets, certificate
scheduling and redirect behavior. [Native regressions](../apps/tv/stream/security_poc_test.go),
[Browser regressions](../apps/tv/stream/browser_tv_test.go), [media regressions](../apps/tv/stream/browser_media_test.go)

## Open findings and assumptions

- Browser control dispatch creates a goroutine per accepted start, stop or
  one-shot operation. A paired browser can queue work faster than the TV
  processes it, and a stalled browser may delay replies. Add bounded,
  ordered admission per control session and a response deadline. Verify
  that disconnect drains pending work and that another paired client retains
  service. The browser media handler has per-request deadlines and needs a
  measured concurrent admission budget during its short unauthenticated window.
  [Browser dispatch](../apps/tv/stream/browser_tv.go), [media admission](../apps/tv/stream/browser_media.go)
- Native pointer streams check pairing on open. The long-lived pointer loop
  does not recheck it on a move, and native forget signals the worker only.
  An existing authorized pointer session may continue after its peer is
  removed. Close or revoke tracked control sessions on forget and assert that
  an open pointer stream stops dispatching after revocation.
  [Native control and forget](../apps/tv/stream/server.go)
- The diagnostic script limits requested fields but passes some firmware
  replies through as text. Extra fields or errors from another firmware may
  include identifiers. Fixture-test unexpected Luna fields and emit a fixed
  schema before claiming reports are scrubbed. Review diagnostics and
  credential storage on a physical B5.
  [Probe](../apps/tv/probe/woscap-probe.sh), [report storage](../apps/tv/stream/report.go)
- The custom QUIC patch disables built-in congestion control for media. The
  worker's fixed pacer is a LAN deployment assumption. Measure burst behavior,
  competing flows and loss feedback on a physical TV before extending the
  supported network scope.
  [QUIC configuration](../apps/tv/stream/media.go), [patch rationale](../third_party/quic-go.md)
- Ports, installed Luna roles, boot-hook cleanup, binary replacement and
  artifact identity must be checked together on the B5. The capture
  and codec notice inventory is incomplete. Track both in the
  [release checklist](release-review.md) and [credits](credits.md).
