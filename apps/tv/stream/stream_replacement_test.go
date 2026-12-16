package stream

import (
	"context"
	"os/exec"
	"strings"
	"testing"

	"woscap/internal/protocol"
)

func TestRejectedReplacementKeepsStream(t *testing.T) {
	// Deliberately has no Process. A rejection must precede any stop attempt.
	active := &exec.Cmd{}
	c := &controller{worker: active}
	req := protocol.Request{Op: "start-capture", Codec: "h264-gpu-60", Quality: 80, Bitrate: 20, Session: make([]byte, 16)}
	cases := []struct {
		name string
		edit func(*protocol.Request)
		want string
	}{
		{"session", func(r *protocol.Request) { r.Session = nil }, "invalid stream session"},
		{"input", func(r *protocol.Request) { r.Input = 1 }, "Select the HDMI"},
		{"sender", func(r *protocol.Request) { r.Quality = 0 }, "unsupported format"},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			bad := req
			tc.edit(&bad)
			_, err := c.replaceStream(context.Background(), "native", bad, nil)
			if err == nil || !strings.Contains(err.Error(), tc.want) || c.worker != active {
				t.Fatalf("replacement returned %v, active worker changed: %v", err, c.worker != active)
			}
		})
	}
	if _, err := c.replaceStream(context.Background(), "revoked", req, nil); err == nil ||
		!strings.Contains(err.Error(), "no longer paired") || c.worker != active {
		t.Fatalf("revoked owner returned %v, active worker changed: %v", err, c.worker != active)
	}
	_, _, err := c.startBrowserStream(context.Background(), "browser", "https://example.test",
		protocol.BrowserMessage{Codec: req.Codec, Bitrate: req.Bitrate})
	if err == nil || !strings.Contains(err.Error(), "unsupported format") || c.worker != active {
		t.Fatalf("browser replacement returned %v, active worker changed: %v", err, c.worker != active)
	}
}
