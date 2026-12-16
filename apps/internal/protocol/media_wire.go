package protocol

import (
	"time"

	"github.com/quic-go/quic-go"
)

func QUICConfig() *quic.Config {
	// The worker paces video itself (WOSCAP_PACE_MBPS), so quic-go's
	// congestion window and pacer only delay pictures. This option comes
	// from our quic-go patch (third_party/quic-go.md).
	return &quic.Config{EnableDatagrams: true, MaxIdleTimeout: MediaIdle, KeepAlivePeriod: 5 * time.Second, MaxIncomingStreams: 1,
		DisableCongestionControl: true}
}

const (
	MediaIdle         = 30 * time.Second
	MaxMediaPacket    = 4096
	ChunkBytes        = 1100
	MediaHeader       = 7
	CaptureClockTrack = 4
)

const HdmiProgressTrack = 3
