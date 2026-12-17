# TV Stream patch to quic-go v0.66.0

`third_party/quic-go.patch` adds one option to quic-go v0.66.0 (MIT).
`tools/dev/quic-go.sh` downloads that release, checks it against its go.sum
hash, applies the patch and writes the result to `build/quic-go`, which
`apps/go.mod` uses through a `replace` directive. `tv.sh build`,
`client`, `test` and `build-ipk` run the script. Run `tools/dev/go-modules.sh` yourself before using
`go` directly in `apps`.

`Config.DisableCongestionControl` makes a connection send whenever data is
queued, ignoring the Reno congestion window and the pacer. TV Stream sets it
on its media connections because the TV worker already paces video at
82 Mbps (`WOSCAP_PACE_MBPS`). Measured through the browser bridge on
2026-12-11, the window and pacer held media datagrams for 2–7 ms at a time.
Amplification limits, loss detection, probe packets and the tracked-packet
limits still apply. quic-go has no setting for this: the Reno sender is
created inside `internal/ackhandler`, which other modules cannot reach.

Changed files: `interface.go` and `config.go` (the option),
`connection.go` (`disableCongestionControl`), and
`internal/ackhandler/sent_packet_handler.go` (`SendMode`, `TimeUntilSend`,
`DisableCongestionControl`). Search for "TV Stream patch".

To update quic-go, apply the patch to the new release, fix any rejects,
regenerate the patch with paths relative to the module root (`a/config.go`),
and update `version` and `sum` in `tools/dev/quic-go.sh` and this note. Take
the `h1:` hash from `go mod download -json github.com/quic-go/quic-go@VERSION`.
