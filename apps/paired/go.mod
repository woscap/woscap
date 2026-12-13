module woscap/paired

go 1.26.0

require (
	github.com/babbaj/go-bip39 v1.1.0
	github.com/grandcat/zeroconf v1.0.0
	github.com/mendsec/cpace v0.1.0
	github.com/miekg/dns v1.1.27
	github.com/quic-go/quic-go v0.66.0
	github.com/quic-go/webtransport-go v0.14.0
)

require (
	filippo.io/edwards25519 v1.2.0 // indirect
	github.com/cenkalti/backoff v2.2.1+incompatible // indirect
	github.com/dunglas/httpsfv v1.1.1 // indirect
	github.com/gtank/ristretto255 v0.2.0 // indirect
	github.com/quic-go/qpack v0.6.0 // indirect
	golang.org/x/crypto v0.61.0 // indirect
	golang.org/x/net v0.65.0
	golang.org/x/sys v0.51.0 // indirect
	golang.org/x/text v0.45.0 // indirect
)

// quic-go with Config.DisableCongestionControl, written by tools/dev/quic-go.sh
// from third_party/quic-go.patch. See third_party/quic-go.md.
replace github.com/quic-go/quic-go => ../../build/quic-go
