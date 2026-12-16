package cli

// Browser player prototype (docs/browser-client.md).
//
// The proposal has the TV terminate WebTransport. Before that, this bridge
// tests the browser half on the PC: woscap keeps the native,
// pinned connection to the TV and relays the TV's media datagrams unchanged
// to a browser on the same computer over WebTransport. The browser therefore
// does the same reassembly, decoding and loss feedback it would do against a
// TV endpoint, and the TV needs no change and no new browser handshake.
//
// Both listeners bind to loopback only. The page and the WebTransport
// endpoint share 127.0.0.1:PORT (TCP for the page, UDP for HTTP/3). A random
// token in the printed URL's fragment authorizes the browser, and the
// WebTransport certificate is authenticated by its SHA-256 hash.

import (
	"bufio"
	"context"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/sha256"
	"crypto/subtle"
	"crypto/tls"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io/fs"
	"math/big"
	"net"
	"net/http"
	"os"
	"strconv"
	"sync"
	"sync/atomic"
	"time"

	"github.com/quic-go/quic-go"
	"github.com/quic-go/quic-go/http3"
	"github.com/quic-go/webtransport-go"

	"woscap/internal/buildinfo"
	"woscap/internal/protocol"
	"woscap/player"
)

const defaultBrowserPort = 45830

// logLine prints a timestamped line to the bridge's terminal, in the same
// clock format as the page's event log.
func logLine(format string, args ...any) {
	fmt.Fprintf(os.Stderr, "%s  %s\n", time.Now().Format("15:04:05.000"), fmt.Sprintf(format, args...))
}

type browserBridge struct {
	id    protocol.Identity
	tv    savedTV
	token string

	mu     sync.Mutex
	cancel context.CancelFunc
	done   chan struct{}
}

func runBrowserBridge(ctx context.Context, ip string, args []string) error {
	port := defaultBrowserPort
	if len(args) == 2 && args[0] == "--port" {
		n, err := strconv.Atoi(args[1])
		if err != nil || n < 1024 || n > 65535 {
			return errors.New("invalid --port")
		}
		port = n
	} else if len(args) != 0 {
		return errors.New("usage: woscap browser TV_IP [--port PORT]")
	}
	dir, err := ClientDirectory()
	if err != nil {
		return err
	}
	id, err := protocol.LoadIdentity(dir)
	if err != nil {
		return err
	}
	tv, err := LoadTV(dir, ip)
	if err != nil {
		return err
	}
	cert, hash, err := browserCertificate()
	if err != nil {
		return err
	}
	secret := make([]byte, 16)
	if _, err := rand.Read(secret); err != nil {
		return err
	}
	b := &browserBridge{id: id, tv: tv, token: hex.EncodeToString(secret)}

	addr := net.JoinHostPort("127.0.0.1", strconv.Itoa(port))
	origin := "http://" + addr
	tlsConf := http3.ConfigureTLSConfig(&tls.Config{Certificates: []tls.Certificate{cert}, MinVersion: tls.VersionTLS13})
	wt := &webtransport.Server{
		H3: &http3.Server{
			Addr:      addr,
			TLSConfig: tlsConf,
			// Loopback to the browser: the TV's pacing already shaped the media.
			QUICConfig: &quic.Config{MaxIdleTimeout: 15 * time.Second, KeepAlivePeriod: 5 * time.Second,
				DisableCongestionControl: true},
		},
		CheckOrigin: func(r *http.Request) bool { return r.Header.Get("Origin") == origin },
	}
	wtMux := http.NewServeMux()
	wtMux.HandleFunc("/wt", func(w http.ResponseWriter, r *http.Request) {
		session, err := wt.Upgrade(w, r)
		if err != nil {
			w.WriteHeader(http.StatusBadRequest)
			return
		}
		b.serve(session)
	})
	wt.H3.Handler = wtMux

	static, err := fs.Sub(player.Files, "web")
	if err != nil {
		return err
	}
	files := http.FileServerFS(static)
	// 'wasm-unsafe-eval' lets the page compile its JPEG decoder (web/tiles.wasm);
	// JavaScript eval stays blocked.
	csp := "default-src 'none'; script-src 'self' 'wasm-unsafe-eval'; worker-src 'self'; style-src 'self'; img-src 'self' data:; " +
		"connect-src 'self' https://" + addr + "; base-uri 'none'; form-action 'none'; frame-ancestors 'none'"
	page := &http.Server{
		Addr:              addr,
		ReadHeaderTimeout: 5 * time.Second,
		Handler: http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			// Refuse other Host names so a rebound DNS name cannot load the page.
			if r.Host != addr || (r.Method != http.MethodGet && r.Method != http.MethodHead) {
				http.Error(w, "forbidden", http.StatusForbidden)
				return
			}
			h := w.Header()
			// Cross-origin isolation enables SharedArrayBuffer for the audio ring.
			h.Set("Cross-Origin-Opener-Policy", "same-origin")
			h.Set("Cross-Origin-Embedder-Policy", "require-corp")
			h.Set("Content-Security-Policy", csp)
			h.Set("Referrer-Policy", "no-referrer")
			h.Set("X-Content-Type-Options", "nosniff")
			h.Set("Cache-Control", "no-store")
			if serveVersion(w, r) {
				return
			}
			files.ServeHTTP(w, r)
		}),
	}
	listener, err := net.Listen("tcp4", addr)
	if err != nil {
		return err
	}
	udp, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1), Port: port})
	if err != nil {
		listener.Close()
		return err
	}
	failed := make(chan error, 2)
	go func() { failed <- page.Serve(listener) }()
	go func() { failed <- wt.Serve(udp) }()

	fmt.Printf("Open this address in Firefox, Chrome or Edge on this computer:\n\n  %s/#h=%s&t=%s\n\n", origin, hex.EncodeToString(hash), b.token)
	fmt.Println("The address contains a secret. Press Ctrl+C to stop.")

	select {
	case <-ctx.Done():
	case err = <-failed:
	}
	page.Close()
	wt.Close()
	udp.Close()
	b.replace(nil, nil)
	if errors.Is(err, http.ErrServerClosed) {
		return nil
	}
	return err
}

// browserCertificate makes the short-lived ECDSA P-256 certificate that
// serverCertificateHashes requires (validity at most 14 days).
func browserCertificate() (tls.Certificate, []byte, error) {
	key, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		return tls.Certificate{}, nil, err
	}
	serial, err := rand.Int(rand.Reader, new(big.Int).Lsh(big.NewInt(1), 127))
	if err != nil {
		return tls.Certificate{}, nil, err
	}
	now := time.Now()
	template := &x509.Certificate{
		SerialNumber: serial,
		Subject:      pkix.Name{CommonName: "woscap browser bridge"},
		NotBefore:    now.Add(-time.Minute),
		NotAfter:     now.Add(10 * 24 * time.Hour),
		KeyUsage:     x509.KeyUsageDigitalSignature,
		ExtKeyUsage:  []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth},
		IPAddresses:  []net.IP{net.IPv4(127, 0, 0, 1)},
	}
	der, err := x509.CreateCertificate(rand.Reader, template, template, &key.PublicKey, key)
	if err != nil {
		return tls.Certificate{}, nil, err
	}
	sum := sha256.Sum256(der)
	return tls.Certificate{Certificate: [][]byte{der}, PrivateKey: key}, sum[:], nil
}

// replace ends the current browser session, waiting for it to stop its TV
// stream, and records the next one. A new tab takes over from an old one.
func (b *browserBridge) replace(cancel context.CancelFunc, done chan struct{}) {
	b.mu.Lock()
	defer b.mu.Unlock()
	if b.cancel != nil {
		b.cancel()
		<-b.done
	}
	b.cancel, b.done = cancel, done
}

func (b *browserBridge) serve(session *webtransport.Session) {
	defer session.CloseWithError(0, "")
	ctx, cancel := context.WithCancel(session.Context())
	defer cancel()

	accept, stop := context.WithTimeout(ctx, 5*time.Second)
	control, err := session.AcceptStream(accept)
	stop()
	if err != nil {
		return
	}
	lines := bufio.NewScanner(control)
	lines.Buffer(make([]byte, 1024), 4096)
	var hello protocol.BrowserMessage
	if !lines.Scan() || json.Unmarshal(lines.Bytes(), &hello) != nil || hello.Op != "hello" ||
		subtle.ConstantTimeCompare([]byte(hello.Token), []byte(b.token)) != 1 {
		logLine("Refused a browser with an old or wrong address")
		session.CloseWithError(1, "This address has expired. Open the address printed by woscap.")
		return
	}
	logLine("Browser connected")
	defer logLine("Browser disconnected")

	done := make(chan struct{})
	defer close(done)
	b.replace(cancel, done)

	events := make(chan protocol.BrowserEvent, 64)
	go func() {
		encoder := json.NewEncoder(control)
		for {
			select {
			case <-ctx.Done():
				return
			case event := <-events:
				if encoder.Encode(event) != nil {
					cancel()
					return
				}
			}
		}
	}()
	send := func(event protocol.BrowserEvent) {
		select {
		case events <- event:
		case <-ctx.Done():
		}
	}

	pointer := protocol.NewPointerQueue()
	var streamCancel context.CancelFunc
	var streamDone chan struct{}
	endStream := func() {
		if streamCancel != nil {
			streamCancel()
			<-streamDone
			streamCancel = nil
		}
	}
	defer endStream()

	// The scanner blocks in Read, so read messages on their own goroutine.
	messages := make(chan protocol.BrowserMessage)
	go func() {
		defer cancel()
		for lines.Scan() {
			var message protocol.BrowserMessage
			if json.Unmarshal(lines.Bytes(), &message) != nil {
				return
			}
			select {
			case messages <- message:
			case <-ctx.Done():
				return
			}
		}
	}()

	// One-shot control requests run off the message loop, so a slow TV
	// reply never delays pointer moves.
	oneShot := func(name string, req protocol.Request, reply func(protocol.Response)) {
		go func() {
			ctx, cancel := context.WithTimeout(ctx, 12*time.Second)
			defer cancel()
			result, _, err := b.request(ctx, req)
			if ctx.Err() != nil && err != nil {
				return
			}
			if err != nil {
				send(protocol.BrowserEvent{Notice: name + ": " + err.Error()})
				return
			}
			if reply != nil {
				reply(result)
			}
		}()
	}
	hdmiStatus := func() {
		oneShot("Inputs", protocol.Request{Op: "hdmi-status"}, func(r protocol.Response) {
			send(protocol.BrowserEvent{Inputs: r.Data})
		})
	}

	for {
		select {
		case <-ctx.Done():
			return
		case message := <-messages:
			switch message.Op {
			case "start":
				logLine("Start: %s, %d Mb/s, quality %d, audio %t", message.Codec, message.Bitrate, message.Quality, message.Audio)
				endStream()
				if !protocol.BrowserCodecs[message.Codec] || message.Bitrate < 1 || message.Bitrate > 80 ||
					message.Quality < 1 || message.Quality > 100 {
					send(protocol.BrowserEvent{Error: "Unsupported stream settings."})
					continue
				}
				streamCtx, cancelStream := context.WithCancel(ctx)
				streamCancel = cancelStream
				streamDone = make(chan struct{})
				go func(ctx context.Context, done chan struct{}) {
					defer close(done)
					pointerDone := make(chan struct{})
					go func() {
						defer close(pointerDone)
						b.pointerLoop(ctx, pointer, send)
					}()
					err := b.stream(ctx, session, message, send)
					<-pointerDone
					if ctx.Err() != nil {
						return
					}
					var remote *quic.ApplicationError
					if errors.As(err, &remote) && remote.ErrorMessage != "" {
						err = errors.New(remote.ErrorMessage)
					}
					if err != nil {
						logLine("Stream ended: %v", err)
						send(protocol.BrowserEvent{Error: err.Error()})
					} else {
						logLine("Stream ended by the TV")
						send(protocol.BrowserEvent{State: "stopped"})
					}
				}(streamCtx, streamDone)
			case "stop":
				logLine("Stop")
				endStream()
				send(protocol.BrowserEvent{State: "stopped"})
			case "button":
				if !protocol.RemoteButtons[message.Button] {
					continue
				}
				// A running pointer stream carries buttons without a new
				// TLS connection; otherwise open one.
				if !pointer.Push(protocol.Request{Button: message.Button}) {
					oneShot("Remote button", protocol.Request{Op: "button", Button: message.Button}, nil)
				}
			case "pointer":
				if message.Click {
					pointer.Push(protocol.Request{Click: true})
				} else if message.X >= 0 && message.X < protocol.PointerWidth && message.Y >= 0 && message.Y < protocol.PointerHeight {
					pointer.Move(message.X, message.Y)
				}
			case "hdmi-status":
				hdmiStatus()
			case "set-hdmi":
				if message.Input < 1 || message.Input > 4 {
					continue
				}
				input := message.Input
				oneShot("Input", protocol.Request{Op: "set-hdmi", Input: input}, func(protocol.Response) {
					send(protocol.BrowserEvent{State: "input-set", Input: input})
					hdmiStatus()
				})
			case "panel":
				on := message.On
				oneShot("TV panel", protocol.Request{Op: "panel", On: on}, func(protocol.Response) {
					send(protocol.BrowserEvent{State: "panel", On: &on})
				})
			}
		}
	}
}

// request sends one control request and returns the reply and the address
// that answered.
func (b *browserBridge) request(ctx context.Context, req protocol.Request) (protocol.Response, string, error) {
	conn, address, err := ConnectTV(ctx, b.id, b.tv)
	if err != nil {
		return protocol.Response{}, "", err
	}
	defer conn.Close()
	if deadline, ok := ctx.Deadline(); ok {
		conn.SetDeadline(deadline)
	}
	if err := protocol.SendJSON(conn, req); err != nil {
		return protocol.Response{}, "", err
	}
	reply, err := protocol.ReadResponse(conn)
	return reply, address, err
}

// pointerLoop keeps one pointer stream open while a stream plays, and
// reconnects after two seconds if it drops, as the desktop does. The TV
// answers each message with whether HDMI is in front; the browser sends
// moves only while the TV UI is.
func (b *browserBridge) pointerLoop(ctx context.Context, p *protocol.PointerQueue, send func(protocol.BrowserEvent)) {
	defer p.SetOpen(false)
	reported := ""
	for ctx.Err() == nil {
		err := b.pointerStream(ctx, p, send, &reported)
		p.SetOpen(false)
		if ctx.Err() != nil {
			return
		}
		if err != nil && reported != "error" {
			reported = "error"
			send(protocol.BrowserEvent{State: "pointer", Pointer: "unavailable", Notice: "TV pointer unavailable: " + err.Error()})
		}
		select {
		case <-ctx.Done():
		case <-time.After(2 * time.Second):
		}
	}
}

func (b *browserBridge) pointerStream(ctx context.Context, p *protocol.PointerQueue, send func(protocol.BrowserEvent), reported *string) error {
	connectCtx, cancel := context.WithTimeout(ctx, 5*time.Second)
	conn, _, err := ConnectTV(connectCtx, b.id, b.tv)
	cancel()
	if err != nil {
		return err
	}
	defer conn.Close()
	stop := context.AfterFunc(ctx, func() { conn.Close() })
	defer stop()
	conn.SetDeadline(time.Now().Add(protocol.ControlWait))
	if err := protocol.SendJSON(conn, protocol.Request{Op: "pointer-stream"}); err != nil {
		return err
	}
	if _, err := protocol.ReadResponse(conn); err != nil {
		return err
	}
	p.SetOpen(true)
	keepAlive := time.NewTicker(protocol.PointerStreamKeepAlive)
	defer keepAlive.Stop()
	for {
		item, ok := p.Next()
		if !ok {
			select {
			case <-ctx.Done():
				return nil
			case <-p.Wake:
				continue
			case <-keepAlive.C:
			}
		}
		keepAlive.Reset(protocol.PointerStreamKeepAlive)
		item.Op = "pointer"
		conn.SetDeadline(time.Now().Add(protocol.ControlWait))
		if err := protocol.SendJSON(conn, item); err != nil {
			return err
		}
		reply, err := protocol.ReadResponse(conn)
		if err != nil {
			return err
		}
		var state struct {
			HDMI bool `json:"hdmi"`
		}
		if json.Unmarshal(reply.Data, &state) == nil {
			mode := "ui"
			if state.HDMI {
				mode = "hdmi"
			}
			if mode != *reported {
				*reported = mode
				send(protocol.BrowserEvent{State: "pointer", Pointer: mode})
			}
		}
	}
}

// stream starts capture on the TV and relays media until ctx ends.
// Datagrams pass through unchanged, so the browser parses exactly what a TV
// endpoint would send, including loss feedback and clock probes.
func (b *browserBridge) stream(ctx context.Context, session *webtransport.Session, message protocol.BrowserMessage, send func(protocol.BrowserEvent)) error {
	source := os.Getenv("WOSCAP_CAPTURE_SOURCE")
	if source == "" {
		source = "auto"
	}
	req := protocol.Request{Op: "start-capture", Codec: message.Codec, Source: source, Bitrate: message.Bitrate,
		Quality: message.Quality, Audio: message.Audio, Session: make([]byte, 16), CaptureTiming: message.CaptureTiming}
	if source == "hdmi" {
		req.Op = "start"
	}
	if message.Codec == "h264-gpu-60" {
		req.GPUOptions = os.Getenv("H264_GPU_PARAMS")
		// Each slice leaves the TV as soon as it is coded, so coding and
		// sending overlap (protocol.md, GPU H.264 slice delivery).
		req.GPUSlices = os.Getenv("WOSCAP_H264_SLICES") != "0"
	}
	if err := protocol.ValidateCaptureSource(req); err != nil {
		return err
	}
	if _, err := rand.Read(req.Session); err != nil {
		return err
	}
	send(protocol.BrowserEvent{State: "connecting"})
	startCtx, cancel := context.WithTimeout(ctx, 30*time.Second)
	reply, address, err := b.request(startCtx, req)
	cancel()
	if err != nil {
		return err
	}
	defer func() {
		stopCtx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
		defer cancel()
		_, _, _ = b.request(stopCtx, protocol.Request{Op: "stop", Session: req.Session})
	}()
	if reply.Port < 1 || reply.Port > 65535 {
		return errors.New("invalid stream port")
	}
	dialCtx, cancel := context.WithTimeout(ctx, 8*time.Second)
	media, err := quic.DialAddr(dialCtx, protocol.Endpoint(address, strconv.Itoa(reply.Port)), protocol.TLSConfig(b.id, protocol.MediaALPN, false, b.tv.Key), protocol.QUICConfig())
	cancel()
	if err != nil {
		return err
	}
	defer media.CloseWithError(0, "browser stopped")
	if !media.ConnectionState().SupportsDatagrams.Remote {
		return errors.New("encrypted media datagrams were not negotiated")
	}

	logLine("Media connected to the TV at %s", media.RemoteAddr())
	// Lines that matter for playback go to the page's log as well.
	note := func(format string, args ...any) {
		text := fmt.Sprintf(format, args...)
		logLine("%s", text)
		send(protocol.BrowserEvent{Log: text})
	}

	// Loss feedback: track byte 2 and a four-byte picture sequence.
	var reported atomic.Uint64
	go func() {
		for {
			packet, err := session.ReceiveDatagram(ctx)
			if err != nil {
				return
			}
			if len(packet) == 5 && packet[0] == 2 {
				reported.Add(1)
				_ = media.SendDatagram(packet)
			}
			if req.CaptureTiming && len(packet) == 5 && packet[0] == protocol.CaptureClockTrack {
				_ = media.SendDatagram(packet)
			}
		}
	}()

	// Relay cost per datagram: from quic-go handing over the TV's datagram
	// to WebTransport accepting it for the browser.
	var sent, dropped, slowest atomic.Uint64
	go func() {
		ticker := time.NewTicker(time.Second)
		defer ticker.Stop()
		var lastDropped, lastReported uint64
		for {
			select {
			case <-ctx.Done():
				return
			case <-ticker.C:
				worst := slowest.Swap(0)
				send(protocol.BrowserEvent{State: "relay", Sent: sent.Load(), Dropped: dropped.Load(), RelayMaxUs: worst})
				if d := dropped.Load(); d != lastDropped {
					note("Could not pass %d datagrams to the browser in the last second", d-lastDropped)
					lastDropped = d
				}
				// The page sends each loss report twice.
				if r := reported.Load(); r != lastReported {
					note("The browser reported %d lost pictures in the last second", (r-lastReported+1)/2)
					lastReported = r
				}
				if worst > 20000 {
					note("Relaying one datagram took %d ms", worst/1000)
				}
			}
		}
	}()

	playing := false
	var waiting byte
	var lastVideo time.Time
	for {
		packet, err := media.ReceiveDatagram(ctx)
		if err != nil {
			if ctx.Err() != nil {
				return nil
			}
			return err
		}
		received := time.Now()
		if req.CaptureTiming && len(packet) == 13 && packet[0] == protocol.CaptureClockTrack {
			_ = session.SendDatagram(packet)
			continue
		}
		if len(packet) == 2 && packet[0] == protocol.HdmiProgressTrack && packet[1] <= 4 {
			if packet[1] == 0 {
				send(protocol.BrowserEvent{State: "starting"})
			} else if packet[1] != waiting {
				waiting = packet[1]
				logLine("Waiting for a signal on HDMI %d", waiting)
				send(protocol.BrowserEvent{State: "waiting", Input: int(waiting)})
			}
			continue
		}
		if len(packet) < protocol.MediaHeader || packet[0] > 1 || packet[6] == 0 {
			continue
		}
		if !playing {
			playing = true
			logLine("Video playing")
			send(protocol.BrowserEvent{State: "playing"})
		}
		if packet[0] == 0 {
			if !lastVideo.IsZero() && received.Sub(lastVideo) > 100*time.Millisecond {
				note("No video from the TV for %d ms", received.Sub(lastVideo).Milliseconds())
			}
			lastVideo = received
		}
		if session.SendDatagram(packet) != nil {
			dropped.Add(1)
		} else {
			sent.Add(1)
		}
		if took := uint64(time.Since(received).Microseconds()); took > slowest.Load() {
			slowest.Store(took)
		}
	}
}

// runPlayerPage serves the player page on its own, as the release site will:
// the page then pairs with the TV directly (browser_tv.go). Its origin,
// http://localhost:PORT, is one the TV accepts by default.
func runPlayerPage(ctx context.Context, args []string) error {
	port := defaultBrowserPort
	if len(args) == 2 && args[0] == "--port" {
		n, err := strconv.Atoi(args[1])
		if err != nil || n < 1024 || n > 65535 {
			return errors.New("invalid --port")
		}
		port = n
	} else if len(args) != 0 {
		return errors.New("usage: woscap player [--port PORT]")
	}
	static, err := fs.Sub(player.Files, "web")
	if err != nil {
		return err
	}
	files := http.FileServerFS(static)
	addr := net.JoinHostPort("127.0.0.1", strconv.Itoa(port))
	hosts := map[string]bool{addr: true, net.JoinHostPort("localhost", strconv.Itoa(port)): true}
	// The page reaches TVs at addresses it learns at run time.
	// 'wasm-unsafe-eval' lets the page compile its JPEG decoder (web/tiles.wasm);
	// JavaScript eval stays blocked.
	csp := "default-src 'none'; script-src 'self' 'wasm-unsafe-eval'; worker-src 'self'; style-src 'self'; img-src 'self' data:; " +
		"connect-src 'self' https:; base-uri 'none'; form-action 'none'; frame-ancestors 'none'"
	page := &http.Server{
		Addr:              addr,
		ReadHeaderTimeout: 5 * time.Second,
		Handler: http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			if !hosts[r.Host] || (r.Method != http.MethodGet && r.Method != http.MethodHead) {
				http.Error(w, "forbidden", http.StatusForbidden)
				return
			}
			h := w.Header()
			h.Set("Cross-Origin-Opener-Policy", "same-origin")
			h.Set("Cross-Origin-Embedder-Policy", "require-corp")
			h.Set("Content-Security-Policy", csp)
			h.Set("Referrer-Policy", "no-referrer")
			h.Set("X-Content-Type-Options", "nosniff")
			h.Set("Cache-Control", "no-store")
			if serveVersion(w, r) {
				return
			}
			files.ServeHTTP(w, r)
		}),
	}
	listener, err := net.Listen("tcp4", addr)
	if err != nil {
		return err
	}
	go func() { <-ctx.Done(); page.Close() }()
	fmt.Printf("Player page: http://localhost:%d/\n", port)
	fmt.Println("On the TV, set the gear's Streaming client URL to the local development client, choose Pair a device and open the address it shows. Press Ctrl+C to stop.")
	if err := page.Serve(listener); !errors.Is(err, http.ErrServerClosed) {
		return err
	}
	return nil
}

// serveVersion answers /version.json with this helper's version. The player
// page shows it; the published site gets the same file from
// tools/release/build-site.py.
func serveVersion(w http.ResponseWriter, r *http.Request) bool {
	if r.URL.Path != "/version.json" {
		return false
	}
	w.Header().Set("Content-Type", "application/json")
	_ = json.NewEncoder(w).Encode(map[string]string{"version": buildinfo.Version})
	return true
}
