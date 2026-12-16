package stream

import (
	"bufio"
	"context"
	"crypto/rand"
	"crypto/tls"
	"encoding/json"
	"net/http"
	"strings"
	"testing"
	"time"

	"github.com/quic-go/quic-go/http3"
	"github.com/quic-go/webtransport-go"

	"woscap/internal/protocol"
)

// The worker's media endpoint takes one session with the right ticket and
// origin, and tells the page why the stream ended before closing.
func TestBrowserMediaSession(t *testing.T) {
	dir := t.TempDir()
	id, err := protocol.LoadIdentity(dir)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := openTransport(dir, id, false); err != nil {
		t.Fatal(err)
	}
	ticket := make([]byte, 32)
	rand.Read(ticket)
	config := workerConfig{
		Request: protocol.Request{Op: "start-capture", Codec: "mjpeg", Source: "auto", Bitrate: 40, Quality: 50, Session: make([]byte, 16)},
		Peer:    browserOwner("test"),
		Browser: &browserMedia{Ticket: ticket, Origin: testOrigin, Host: "127.0.0.1"},
	}
	// Capture cannot start here: the TV's lock directory does not exist.
	done := make(chan error, 1)
	go func() { done <- runBrowserWorker(context.Background(), dir, dir, config) }()
	time.Sleep(200 * time.Millisecond)

	dial := func(origin string, ticket []byte) (*webtransport.Session, *bufio.Scanner, error) {
		transport := &webtransport.Transport{TLSClientConfig: &tls.Config{NextProtos: []string{http3.NextProtoH3}, InsecureSkipVerify: true}}
		t.Cleanup(func() { _ = transport.Close() })
		ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
		defer cancel()
		_, session, err := transport.Dial(ctx, "https://127.0.0.1:45823/media", http.Header{"Origin": {origin}})
		if err != nil {
			return nil, nil, err
		}
		stream, err := session.OpenStreamSync(ctx)
		if err != nil {
			return nil, nil, err
		}
		line, _ := json.Marshal(protocol.BrowserMessage{Op: "media", Ticket: ticket})
		stream.Write(append(line, '\n'))
		return session, bufio.NewScanner(stream), nil
	}
	if _, _, err := dial("https://example.com", ticket); err == nil {
		t.Fatal("another origin opened the media session")
	}
	wrong, _, err := dial(testOrigin, make([]byte, 32))
	if err != nil {
		t.Fatal(err)
	}
	select {
	case <-wrong.Context().Done():
	case <-time.After(5 * time.Second):
		t.Fatal("a wrong ticket was accepted")
	}
	session, lines, err := dial(testOrigin, ticket)
	if err != nil {
		t.Fatal(err)
	}
	if !lines.Scan() {
		t.Fatalf("no reason before the session closed: %v", lines.Err())
	}
	var event protocol.BrowserEvent
	if json.Unmarshal(lines.Bytes(), &event) != nil || event.Error == "" {
		t.Fatalf("reason line %q", lines.Text())
	}
	if replay, _, err := dial(testOrigin, ticket); err == nil {
		_ = replay.CloseWithError(0, "")
		t.Fatal("a consumed ticket opened another session")
	}
	session.CloseWithError(0, "") // as the page does once it has the reason
	if err := <-done; err == nil || !strings.Contains(event.Error, err.Error()) {
		t.Fatalf("worker returned %v; page was told %q", err, event.Error)
	}
}
