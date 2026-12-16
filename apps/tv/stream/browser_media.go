package stream

// The stream worker's WebTransport media endpoint for browsers
// (docs/browser-pairing.md). The controller signs the browser in; the worker
// only accepts the first session from the same origin that presents the
// single-use ticket the controller gave that browser. Media datagrams use
// the native framing unchanged.

import (
	"bufio"
	"context"
	"crypto/subtle"
	"crypto/tls"
	"encoding/json"
	"errors"
	"net"
	"net/http"
	"os"
	"sync/atomic"
	"time"

	"github.com/quic-go/quic-go"
	"github.com/quic-go/quic-go/http3"
	"github.com/quic-go/webtransport-go"

	"woscap/internal/protocol"
)

func validMediaHello(line, ticket []byte) bool {
	var hello protocol.BrowserMessage
	return json.Unmarshal(line, &hello) == nil && hello.Op == "media" &&
		len(ticket) == 32 && subtle.ConstantTimeCompare(hello.Ticket, ticket) == 1
}

func runBrowserWorker(ctx context.Context, dir, assets string, config workerConfig) (result error) {
	media := config.Browser
	if len(media.Ticket) != 32 || !validOrigin(media.Origin) {
		return errors.New("invalid browser stream")
	}
	id, err := protocol.LoadIdentity(dir)
	if err != nil {
		return err
	}
	certs, err := openTransport(dir, id, true)
	if err != nil {
		return err
	}
	udp, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.ParseIP(media.Host), Port: browserMediaPort})
	if err != nil {
		return err
	}
	defer udp.Close()
	// A scene cut arrives as a burst; give the socket room as the native
	// path does for its loopback relay.
	enlargeReceiveBuffer(udp, 1<<20)

	type mediaSession struct {
		session *webtransport.Session
		stream  *webtransport.Stream
	}
	sessions := make(chan mediaSession, 1)
	// Closed once the session's close reason has been sent.
	finished := make(chan struct{})
	var taken atomic.Bool
	wt := &webtransport.Server{
		H3: &http3.Server{
			TLSConfig: http3.ConfigureTLSConfig(&tls.Config{MinVersion: tls.VersionTLS13, GetCertificate: certs.getCertificate}),
			// The worker paces video itself, as on the native path.
			QUICConfig: &quic.Config{MaxIdleTimeout: protocol.MediaIdle, KeepAlivePeriod: 5 * time.Second, DisableCongestionControl: true},
		},
		CheckOrigin: func(r *http.Request) bool { return r.Header.Get("Origin") == media.Origin },
	}
	mux := http.NewServeMux()
	mux.HandleFunc("/media", func(w http.ResponseWriter, r *http.Request) {
		if taken.Load() {
			w.WriteHeader(http.StatusConflict)
			return
		}
		session, err := wt.Upgrade(w, r)
		if err != nil {
			w.WriteHeader(http.StatusBadRequest)
			return
		}
		accept, cancel := context.WithTimeout(session.Context(), preAuthWait)
		stream, err := session.AcceptStream(accept)
		cancel()
		if err != nil {
			session.CloseWithError(1, "no media request")
			return
		}
		_ = stream.SetReadDeadline(time.Now().Add(preAuthWait))
		lines := bufio.NewScanner(stream)
		lines.Buffer(make([]byte, 256), 4096)
		if !lines.Scan() || !validMediaHello(lines.Bytes(), media.Ticket) || !taken.CompareAndSwap(false, true) {
			session.CloseWithError(1, "This stream belongs to another page.")
			return
		}
		_ = stream.SetReadDeadline(time.Time{})
		sessions <- mediaSession{session, stream}
		// Keep the request open until the worker has closed the session:
		// returning ends the request stream, and with it the capsule that
		// carries the close reason.
		<-finished
	})
	wt.H3.Handler = mux
	// Closing the socket ends Serve; close the server only after that, as
	// webtransport-go races if Close runs while Serve is starting.
	served := make(chan struct{})
	go func() { _ = wt.Serve(udp); close(served) }()
	defer func() {
		udp.Close()
		<-served
		wt.Close()
	}()

	defer func() {
		select {
		case <-finished:
		default:
			close(finished)
		}
	}()
	if err := protocol.SendJSON(os.Stdout, protocol.Response{Port: browserMediaPort}); err != nil {
		return err
	}
	var accepted mediaSession
	select {
	case accepted = <-sessions:
	case <-ctx.Done():
		return ctx.Err()
	case <-time.After(10 * time.Second):
		return errors.New("the browser did not open the stream")
	}
	session := accepted.session
	defer func() {
		if result != nil && ctx.Err() == nil && !errors.Is(result, context.Canceled) {
			// Chrome reports a closed session as "Connection lost" rather
			// than with its reason, so say why on the stream first. Closing
			// the session resets its streams, so give the page a moment to
			// read the line; it closes the session when it has.
			_ = accepted.stream.SetWriteDeadline(time.Now().Add(time.Second))
			_ = json.NewEncoder(accepted.stream).Encode(protocol.BrowserEvent{Error: result.Error()})
			_ = accepted.stream.Close()
			select {
			case <-session.Context().Done():
			case <-time.After(time.Second):
			}
			_ = session.CloseWithError(1, result.Error())
		} else {
			_ = session.CloseWithError(0, "stream stopped")
		}
		// The close reason travels in a capsule on the session's stream.
		// Closing the server at once would drop it, and the page would only
		// see "Connection lost".
		time.Sleep(300 * time.Millisecond)
		close(finished)
	}()
	captureCtx, stopCapture := context.WithCancel(ctx)
	defer stopCapture()
	go func() {
		select {
		case <-session.Context().Done():
			stopCapture()
		case <-captureCtx.Done():
		}
	}()
	return capture(captureCtx, session, config, assets)
}
