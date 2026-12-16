package stream

// Native Go fuzz targets for the paired protocol's parsers.
// Run one at a time, for example:
//   go test -run '^$' -fuzz '^FuzzReassembly$' -fuzztime 60s

import (
	"bytes"
	"encoding/json"
	"strings"
	"testing"

	"github.com/mendsec/cpace"

	"woscap/internal/protocol"
)

// readJSON is the first code an unauthenticated TLS peer reaches on the
// control port (server.go control -> readJSON before the paired check).
// senderArgs is the only place peer-supplied fields become argv for the TV's
// native senders. Assert that nothing outside the allow-list reaches argv.
func FuzzSenderArgs(f *testing.F) {
	f.Add("h264-gpu-60", "half=0:qp=14:direct=1", "", 50, 40, 0, false)
	f.Add("h264-software", "", "mpegts", 50, 20, 0, false)
	f.Add("mjpeg-tiles-adaptive", "", "", 90, 60, 2, true)
	f.Add("h264-gpu-60", "qp=14:--help", "", 1, 1, 0, false)
	f.Fuzz(func(t *testing.T, codec, gpu, transport string, quality, bitrate, input int, direct bool) {
		req := protocol.Request{Op: "start", Codec: codec, GPUOptions: gpu, Transport: transport,
			Quality: quality, Bitrate: bitrate, Input: input, X264Direct: direct}
		args, err := senderArgs(req, "/tmp/ring", 40000)
		if err != nil {
			return
		}
		if senderFilename(codec) == "" {
			t.Fatalf("unknown codec %q accepted", codec)
		}
		for _, a := range args {
			if strings.HasPrefix(a, "-") || strings.ContainsAny(a, " \t\n;|&$`'\"\\") {
				t.Fatalf("suspicious argv element %q", a)
			}
		}
		if codec == "h264-gpu-60" && gpu != "" {
			for _, option := range strings.Split(args[len(args)-1], ":") {
				key, _, _ := strings.Cut(option, "=")
				switch key {
				case "half", "refresh", "qp", "latency", "direct":
				default:
					t.Fatalf("GPU option %q passed the allow-list", option)
				}
			}
		}
	})
}

// CPace messages arrive from an unauthenticated peer during the pairing window.
func FuzzCPaceResponder(f *testing.F) {
	ini, hello, err := cpace.NewInitiator(cpace.Config{PRS: []byte("a b c"), CI: []byte("ci"), SID: make([]byte, 16), AD: []byte("x")})
	if err != nil {
		f.Fatal(err)
	}
	_ = ini
	f.Add(hello, []byte{3, 64})
	f.Fuzz(func(t *testing.T, start, confirm []byte) {
		r, reply, err := cpace.NewResponder(cpace.Config{PRS: []byte("abandon ability able"), CI: []byte("ci"), SID: make([]byte, 16), AD: make([]byte, 32)}, start)
		if err != nil {
			return
		}
		if len(reply) == 0 {
			t.Fatal("empty reply")
		}
		if _, err := r.Finish(confirm); err == nil {
			t.Fatalf("fuzzer forged a CPace confirmation: start=%x confirm=%x", start, confirm)
		}
	})
}

func FuzzBrowserRecords(f *testing.F) {
	f.Add([]byte("{\"op\":\"hello\"}\n{\"op\":\"start\"}\n"))
	f.Add([]byte("{\"op\":"))
	f.Add(bytes.Repeat([]byte{' '}, browserLineLimit+1))
	f.Fuzz(func(t *testing.T, stream []byte) {
		link := browserLink{lines: browserRecords(bytes.NewReader(stream))}
		for records := 0; ; records++ {
			if _, err := link.read(); err != nil {
				return
			}
			if records >= len(stream) {
				t.Fatal("browser record reader stopped consuming input")
			}
		}
	})
}

func FuzzBrowserMediaTicket(f *testing.F) {
	ticket := bytes.Repeat([]byte{1}, 32)
	message, err := json.Marshal(protocol.BrowserMessage{Op: "media", Ticket: ticket})
	if err != nil || !validMediaHello(message, ticket) {
		f.Fatal("valid media request rejected")
	}
	f.Add(message)
	f.Add(message[:len(message)-1])
	f.Add([]byte(`{"op":"media"}`))
	f.Fuzz(func(t *testing.T, line []byte) {
		if validMediaHello(line, ticket) {
			other := bytes.Clone(ticket)
			other[0] ^= 1
			if validMediaHello(line, other) || validMediaHello(line, ticket[:31]) {
				t.Fatal("media request accepted for another ticket")
			}
		}
	})
}
