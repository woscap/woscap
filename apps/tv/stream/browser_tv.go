package stream

// The TV's own browser endpoint (docs/browser-pairing.md).
//
// A browser page reaches the controller over WebTransport on UDP 45821,
// pinning the hash of one of the TV's short transport certificates
// (transport.go). It either pairs, proving with CPace that it knows the
// three words on the TV screen, or signs in with the P-256 key it made at
// pairing. Then it uses the same JSON-line operations as the PC bridge.
//
// While the TV's pairing window is open, plain HTTP on TCP 45822 redirects
// a browser to the player page with the TV's address and certificate
// hashes. That redirect carries no secret: a changed hash only makes the
// CPace exchange or the TV's signature fail, because both cover the hashes
// the browser pinned.

import (
	"bufio"
	"bytes"
	"context"
	"crypto/ecdsa"
	"crypto/ed25519"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/sha256"
	"crypto/tls"
	"crypto/x509"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"html"
	"io"
	"log"
	"math/big"
	"net"
	"net/http"
	"net/url"
	"os"
	"path/filepath"
	"regexp"
	"slices"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"time"
	"unicode"

	"github.com/mendsec/cpace"
	"github.com/quic-go/quic-go"
	"github.com/quic-go/quic-go/http3"
	"github.com/quic-go/webtransport-go"

	"woscap/internal/buildinfo"
	"woscap/internal/protocol"
)

// Player origins the TV accepts until the owner sets others. The dedicated
// release site is first, so pairing redirects there by default.
var defaultPlayerOrigins = []string{"https://woscap.github.io", "http://localhost:45830", "http://127.0.0.1:45830"}

const (
	browserLineLimit = 16 << 10
	browserNameLimit = 40
	// Sessions in all, and sessions per address that have not signed in
	// yet. Signed-in pages (tabs, the installed app) only count in the first.
	browserSlots       = 32
	browserSlotsPerIP  = 4
	browserAuthVersion = "woscap/browser-auth/1"
)

var errUnpaired = errors.New("This browser is not paired with the TV.")

type browserRecord struct {
	Name     string             `json:"name"`
	Origin   string             `json:"origin"`
	Key      protocol.Base64URL `json:"key"` // P-256 SPKI
	Added    int64              `json:"added"`
	LastSeen int64              `json:"lastSeen"`
}

func browserID(key []byte) string {
	sum := sha256.Sum256(key)
	return hex.EncodeToString(sum[:])
}

func browserOwner(id string) string { return "browser:" + id }

func parseBrowserKey(spki []byte) (*ecdsa.PublicKey, error) {
	parsed, err := x509.ParsePKIXPublicKey(spki)
	if err != nil {
		return nil, errors.New("invalid browser key")
	}
	key, ok := parsed.(*ecdsa.PublicKey)
	if !ok || key.Curve != elliptic.P256() {
		return nil, errors.New("the browser key must be ECDSA P-256")
	}
	return key, nil
}

// verifyP1363 checks a Web Crypto ECDSA signature, which is r‖s (64 bytes)
// over SHA-256 of the message, not ASN.1.
func verifyP1363(key *ecdsa.PublicKey, message, signature []byte) bool {
	if len(signature) != 64 {
		return false
	}
	digest := sha256.Sum256(message)
	r, s := new(big.Int).SetBytes(signature[:32]), new(big.Int).SetBytes(signature[32:])
	return ecdsa.Verify(key, digest[:], r, s)
}

// browserPairCI is CPace's channel identifier for browser pairing. It
// carries what the browser pinned, in place of the TLS exporter that native
// pairing uses and page scripts cannot read.
func browserPairCI(origin string, pins [][]byte) []byte {
	return slices.Concat([]byte("woscap/browser-pair/1\x00"), field([]byte(origin)), field(pinList(pins)))
}

// browserAuthTranscript is R in docs/browser-pairing.md.
func browserAuthTranscript(origin string, tv ed25519.PublicKey, pins [][]byte, browserKey, browserNonce, tvNonce []byte) []byte {
	h := sha256.New()
	for _, part := range [][]byte{[]byte(browserAuthVersion), []byte(origin), tv, pinList(pins), browserKey, browserNonce, tvNonce} {
		h.Write(field(part))
	}
	return h.Sum(nil)
}

func cleanBrowserName(name string) string {
	name = strings.Join(strings.FieldsFunc(name, func(r rune) bool {
		return unicode.IsSpace(r) || unicode.IsControl(r) || !unicode.IsPrint(r)
	}), " ")
	if runes := []rune(name); len(runes) > browserNameLimit {
		name = string(runes[:browserNameLimit])
	}
	if name == "" {
		name = "Browser"
	}
	return name
}

func validOrigin(origin string) bool {
	u, err := url.Parse(origin)
	if err != nil || u.Host == "" || u.Path != "" || u.RawQuery != "" || u.Fragment != "" || u.User != nil {
		return false
	}
	host := u.Hostname()
	// Browsers treat only https and loopback http as secure contexts.
	return u.Scheme == "https" || (u.Scheme == "http" && (host == "localhost" || host == "127.0.0.1"))
}

func (c *controller) loadBrowsers() error {
	c.browsers = map[string]browserRecord{}
	if err := protocol.ReadState(filepath.Join(c.dir, "browsers.json"), &c.browsers); err != nil && !os.IsNotExist(err) {
		return err
	}
	if c.browsers == nil {
		return errors.New("invalid browser state")
	}
	c.origins = slices.Clone(defaultPlayerOrigins)
	var origins []string
	if err := protocol.ReadState(filepath.Join(c.dir, "browser-origins.json"), &origins); err == nil && len(origins) > 0 {
		c.origins = slices.DeleteFunc(origins, func(o string) bool { return !validOrigin(o) })
	} else if err != nil && !os.IsNotExist(err) {
		return err
	}
	c.browserSessions = map[string]map[*context.CancelFunc]struct{}{}
	return nil
}

func (c *controller) originAllowed(origin string) bool {
	c.mu.Lock()
	defer c.mu.Unlock()
	return slices.Contains(c.origins, origin)
}

// ---- Redirect while pairing is open ---------------------------------------

// openCallbackLocked starts the plain-HTTP page that sends browsers on to
// the player: on TCP 80 so the address needs no port, or on 45822 when 80 is
// taken or the controller is not root (development). It stays open; while
// pairing is closed it asks for Pair a device and reloads itself. The
// caller holds c.mu.
func (c *controller) openCallbackLocked() {
	if c.callback != nil || c.transport == nil {
		return
	}
	var listener net.Listener
	var err error
	for _, port := range []int{c.callbackPort, mustPort(browserCallbackFallback)} {
		if listener, err = net.Listen("tcp4", net.JoinHostPort(c.bindHost, strconv.Itoa(port))); err == nil {
			c.callbackPort = port
			break
		}
		log.Printf("Browser pairing address on port %d unavailable: %v", port, err)
	}
	if listener == nil {
		return
	}
	server := &http.Server{
		Handler:           http.HandlerFunc(c.serveCallback),
		ReadHeaderTimeout: 5 * time.Second,
		ReadTimeout:       5 * time.Second,
		WriteTimeout:      5 * time.Second,
		MaxHeaderBytes:    8 << 10,
	}
	c.callback = server
	go func() { _ = server.Serve(listener) }()
}

// endPairingLocked closes the pairing window. The caller holds c.mu.
func (c *controller) endPairingLocked() {
	c.pairing.clear()
}

// browserAddresses lists what the TV shows for the redirect: the mDNS host
// name first, then each address. Port 80 needs no port in the address.
func (c *controller) browserAddressesLocked(addresses []string) []string {
	if c.callback == nil {
		return nil
	}
	port := ""
	if c.callbackPort != 80 {
		port = ":" + strconv.Itoa(c.callbackPort)
	}
	var out []string
	if c.hostName != "" {
		out = append(out, "http://"+c.hostName+port)
	}
	for _, address := range addresses {
		if port == "" {
			out = append(out, "http://"+address)
		} else {
			out = append(out, "http://"+protocol.Endpoint(address, port[1:]))
		}
	}
	return out
}

// pairingLink is one row of the TV's pairing table: where a browser can
// reach the redirect on one interface.
type pairingLink struct {
	Interface string `json:"interface"`      // eth0
	Label     string `json:"label"`          // Wired, Wi-Fi
	Host      string `json:"host,omitempty"` // http://tv-eth0.local
	Address   string `json:"address"`        // http://192.168.1.20
}

// browserLinksLocked lists, per interface with an IPv4 address, its own
// host name and its address, for the TV's pairing screen.
func (c *controller) browserLinksLocked(interfaces []networkInterface) []pairingLink {
	if c.callback == nil {
		return nil
	}
	port := ""
	if c.callbackPort != 80 {
		port = ":" + strconv.Itoa(c.callbackPort)
	}
	var out []pairingLink
	for _, network := range interfaces {
		for _, address := range network.Addresses {
			link := pairingLink{Interface: network.Name, Label: network.Label}
			if port == "" {
				link.Address = "http://" + address
			} else {
				link.Address = "http://" + protocol.Endpoint(address, port[1:])
			}
			if host := c.interfaceHosts[network.Name]; host != "" {
				link.Host = "http://" + host + port
			}
			out = append(out, link)
		}
	}
	return out
}

// waitingPage is what the redirect shows while pairing is closed. It
// reloads itself, so opening Pair a device on the TV moves it on.
const waitingPage = `<!doctype html>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<meta http-equiv="refresh" content="2">
<title>woscap</title>
<style>body{font:20px system-ui,sans-serif;margin:12vh 8vw;max-width:36em;color:#10171e}a{color:#08746c}</style>
<h1>woscap</h1>
<p>On the TV, open <b>woscap</b> and choose <b>Pair a device</b>.
This page continues by itself when you do.</p>
<p>Already paired this browser? <a href="%s">Open the player</a>.</p>
`

var hostName = regexp.MustCompile(`^[A-Za-z0-9.-]{1,253}$`)

func (c *controller) serveCallback(w http.ResponseWriter, r *http.Request) {
	h := w.Header()
	h.Set("Cache-Control", "no-store")
	h.Set("Referrer-Policy", "no-referrer")
	h.Set("X-Content-Type-Options", "nosniff")
	h.Set("Content-Security-Policy", "default-src 'none'")
	if r.Method != http.MethodGet && r.Method != http.MethodHead {
		http.Error(w, "Method not allowed", http.StatusMethodNotAllowed)
		return
	}
	if r.URL.Path != "/" {
		http.NotFound(w, r)
		return
	}
	c.mu.Lock()
	open := time.Now().Before(c.pairing.expires) && c.pairing.remaining > 0
	origins := slices.Clone(c.origins)
	c.mu.Unlock()
	if len(origins) == 0 {
		http.Error(w, "No player page is allowed on this TV.", http.StatusNotFound)
		return
	}
	// The address the browser used reaches the TV, even through forwarding.
	host := r.Host
	if h, _, err := net.SplitHostPort(r.Host); err == nil {
		host = h
	}
	if net.ParseIP(host) == nil && !hostName.MatchString(host) {
		http.Error(w, "Bad address", http.StatusBadRequest)
		return
	}
	if !open {
		h.Set("Content-Security-Policy", "default-src 'none'; style-src 'unsafe-inline'")
		h.Set("Content-Type", "text/html; charset=utf-8")
		w.WriteHeader(http.StatusOK)
		fmt.Fprintf(w, waitingPage, html.EscapeString(origins[0]+"/"))
		return
	}
	// A name such as tv.local resolved once, here; give the page the
	// address it reached, so WebTransport does not depend on the browser
	// resolving .local names too.
	if net.ParseIP(host) == nil {
		if local, ok := r.Context().Value(http.LocalAddrContextKey).(*net.TCPAddr); ok && local.IP.To4() != nil {
			host = local.IP.To4().String()
		}
	}
	origin := origins[0]
	if to := r.URL.Query().Get("to"); to != "" {
		if !slices.Contains(origins, to) {
			http.Error(w, "That player page is not allowed on this TV.", http.StatusBadRequest)
			return
		}
		origin = to
	}
	var hashes []string
	for _, cert := range c.transport.current(time.Now()) {
		hashes = append(hashes, base64.RawURLEncoding.EncodeToString(cert.hash()))
	}
	if len(hashes) == 0 {
		http.Error(w, "The TV has no valid certificate. Check its clock.", http.StatusServiceUnavailable)
		return
	}
	fragment := url.Values{"v": {"1"}, "a": {net.JoinHostPort(host, strconv.Itoa(c.browserPort))}, "c": {strings.Join(hashes, ",")}}
	target := origin + "/#" + fragment.Encode()
	h.Set("Location", target)
	h.Set("Content-Type", "text/html; charset=utf-8")
	w.WriteHeader(http.StatusSeeOther)
	fmt.Fprintf(w, "<!doctype html><meta charset=\"utf-8\"><title>woscap</title><p><a href=\"%s\">Continue to woscap</a></p>\n", html.EscapeString(target))
}

// ---- WebTransport endpoint -------------------------------------------------

func (c *controller) serveBrowsers(ctx context.Context) error {
	udp, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.ParseIP(c.bindHost), Port: c.browserPort})
	if err != nil {
		return err
	}
	tlsConf := http3.ConfigureTLSConfig(&tls.Config{MinVersion: tls.VersionTLS13, GetCertificate: c.transport.getCertificate})
	wt := &webtransport.Server{
		H3: &http3.Server{
			TLSConfig:  tlsConf,
			QUICConfig: &quic.Config{MaxIdleTimeout: 30 * time.Second, KeepAlivePeriod: 5 * time.Second},
		},
		CheckOrigin: func(r *http.Request) bool { return c.originAllowed(r.Header.Get("Origin")) },
	}
	slots := make(chan struct{}, browserSlots)
	var perIPMu sync.Mutex
	perIP := map[string]int{}
	mux := http.NewServeMux()
	mux.HandleFunc("/tv", func(w http.ResponseWriter, r *http.Request) {
		select {
		case slots <- struct{}{}:
			defer func() { <-slots }()
		default:
			w.WriteHeader(http.StatusServiceUnavailable)
			return
		}
		ip, _, _ := net.SplitHostPort(r.RemoteAddr)
		perIPMu.Lock()
		if perIP[ip] >= browserSlotsPerIP {
			perIPMu.Unlock()
			w.WriteHeader(http.StatusTooManyRequests)
			return
		}
		perIP[ip]++
		perIPMu.Unlock()
		var once sync.Once
		signedIn := func() {
			once.Do(func() {
				perIPMu.Lock()
				if perIP[ip]--; perIP[ip] == 0 {
					delete(perIP, ip)
				}
				perIPMu.Unlock()
			})
		}
		defer signedIn()
		origin := r.Header.Get("Origin")
		session, err := wt.Upgrade(w, r)
		if err != nil {
			w.WriteHeader(http.StatusBadRequest)
			return
		}
		c.serveBrowser(ctx, session, origin, ip, signedIn)
	})
	wt.H3.Handler = mux
	// Closing the socket ends Serve. Close the server only after that:
	// webtransport-go races if Close runs while Serve is starting.
	go func() { <-ctx.Done(); udp.Close() }()
	err = wt.Serve(udp)
	wt.Close()
	if ctx.Err() != nil {
		return nil
	}
	return err
}

func mustPort(port string) int {
	var n int
	fmt.Sscan(port, &n)
	return n
}

// browserLink is one signed-in or pairing browser's control stream.
type browserLink struct {
	session *webtransport.Session
	lines   *bufio.Scanner
	stream  *webtransport.Stream
	mu      sync.Mutex
	encoder *json.Encoder
}

func (l *browserLink) send(event protocol.BrowserEvent) error {
	l.mu.Lock()
	defer l.mu.Unlock()
	return l.encoder.Encode(event)
}

func browserRecords(input io.Reader) *bufio.Scanner {
	lines := bufio.NewScanner(input)
	lines.Buffer(make([]byte, 1024), browserLineLimit)
	return lines
}

func (l *browserLink) read() (protocol.BrowserMessage, error) {
	var message protocol.BrowserMessage
	if !l.lines.Scan() {
		if err := l.lines.Err(); err != nil {
			return message, err
		}
		return message, errors.New("the browser closed the connection")
	}
	if err := json.Unmarshal(l.lines.Bytes(), &message); err != nil {
		return message, errors.New("invalid message")
	}
	return message, nil
}

func pinsOf(values []protocol.Base64URL) [][]byte {
	out := make([][]byte, 0, len(values))
	for _, v := range values {
		out = append(out, []byte(v))
	}
	return out
}

func validPins(pins [][]byte) bool {
	if len(pins) == 0 || len(pins) > 16 {
		return false
	}
	for _, pin := range pins {
		if len(pin) != sha256.Size {
			return false
		}
	}
	return true
}

func (c *controller) serveBrowser(parent context.Context, session *webtransport.Session, origin, ip string, signedIn func()) {
	defer session.CloseWithError(0, "")
	ctx, cancel := context.WithCancel(session.Context())
	defer cancel()
	stop := context.AfterFunc(parent, cancel)
	defer stop()

	accept, stopAccept := context.WithTimeout(ctx, preAuthWait)
	stream, err := session.AcceptStream(accept)
	stopAccept()
	if err != nil {
		return
	}
	lines := browserRecords(stream)
	link := &browserLink{session: session, lines: lines, stream: stream, encoder: json.NewEncoder(stream)}

	// Unauthenticated browsers get the native control limits: a short
	// deadline for the whole exchange.
	_ = stream.SetReadDeadline(time.Now().Add(preAuthWait))
	first, err := link.read()
	if err != nil {
		return
	}
	var id string
	switch first.Op {
	case "pair":
		id, err = c.pairBrowser(ctx, link, first, origin, ip)
	case "hello":
		id, err = c.authBrowser(link, first, origin)
	default:
		err = errors.New("sign in first")
	}
	if err != nil {
		// Let the page read why before the session closes.
		_ = link.send(protocol.BrowserEvent{Error: err.Error(), Unpaired: errors.Is(err, errUnpaired)})
		_ = stream.Close()
		select {
		case <-session.Context().Done():
		case <-time.After(2 * time.Second):
		}
		session.CloseWithError(1, err.Error())
		return
	}
	_ = stream.SetReadDeadline(time.Time{})
	signedIn()

	// Forget on the TV cancels this context, which must also end the
	// blocked read below.
	closeOnCancel := context.AfterFunc(ctx, func() {
		session.CloseWithError(2, "The TV closed this connection.")
	})
	defer closeOnCancel()
	c.mu.Lock()
	if record, paired := c.browsers[id]; !paired || record.Origin != origin {
		c.mu.Unlock()
		return
	}
	sessions := c.browserSessions[id]
	if sessions == nil {
		sessions = map[*context.CancelFunc]struct{}{}
		c.browserSessions[id] = sessions
	}
	sessions[&cancel] = struct{}{}
	c.mu.Unlock()
	defer func() {
		c.mu.Lock()
		delete(c.browserSessions[id], &cancel)
		if len(c.browserSessions[id]) == 0 {
			delete(c.browserSessions, id)
		}
		c.mu.Unlock()
	}()

	if err := c.transport.ensure(time.Now()); err != nil {
		log.Printf("Browser certificates: %v", err)
	}
	available, unavailable := c.browserModes()
	if link.send(protocol.BrowserEvent{State: "ready", TV: protocol.Base64URL(c.id.Public()), TVName: c.tvName(), TVVersion: buildinfo.Version,
		Features:     []string{"report"},
		Modes:        available,
		Unavailable:  unavailable,
		Certificates: c.transport.records(time.Now())}) != nil {
		return
	}
	c.browserControls(ctx, link, id, origin)
}

func (c *controller) tvName() string { return "woscap " + protocol.Fingerprint(c.id.Public())[:8] }

// pairBrowser runs CPace with the words of the open pairing window. The
// browser is the initiator; the TV's associated data is its identity, so
// the browser learns it authenticated.
func (c *controller) pairBrowser(ctx context.Context, link *browserLink, first protocol.BrowserMessage, origin, ip string) (string, error) {
	pins := pinsOf(first.Pins)
	if len(first.SID) != 16 || len(first.Start) == 0 || len(first.Start) > 2048 || !validPins(pins) {
		return "", errors.New("invalid pairing request")
	}
	if !c.transport.known(pins) {
		return "", errors.New("The TV does not recognise this connection. Open the address shown on the TV again.")
	}
	c.mu.Lock()
	if time.Now().After(c.pairing.expires) || c.pairing.remaining <= 0 {
		c.endPairingLocked()
		c.mu.Unlock()
		return "", errors.New("Pairing is not open. Open woscap on the TV and choose Pair a device.")
	}
	if c.pairing.perAddr[ip] >= attemptsPerAddr {
		c.mu.Unlock()
		return "", errors.New("Too many pairing attempts from this computer. Open pairing on the TV again.")
	}
	c.pairing.perAddr[ip]++
	c.pairing.remaining--
	current := c.pairing
	current.words = bytes.Clone(c.pairing.words)
	c.mu.Unlock()
	defer clear(current.words)

	responder, reply, err := cpace.NewResponder(cpace.Config{
		PRS: current.words, CI: browserPairCI(origin, pins), SID: first.SID, AD: c.id.Public(),
	}, first.Start)
	if err != nil {
		return "", errors.New("invalid pairing exchange")
	}
	if err := link.send(protocol.BrowserEvent{State: "pair-reply", Reply: reply}); err != nil {
		return "", err
	}
	confirm, err := link.read()
	if err != nil {
		return "", err
	}
	if confirm.Op != "pair-confirm" {
		return "", errors.New("pairing confirmation failed")
	}
	result, err := responder.Finish(confirm.Confirm)
	if err != nil {
		return "", errors.New("The words did not match. Check them on the TV and try again.")
	}
	var details struct {
		Name string             `json:"name"`
		Key  protocol.Base64URL `json:"key"`
	}
	if err := json.Unmarshal(result.PeerAD, &details); err != nil {
		return "", errors.New("invalid browser details")
	}
	if _, err := parseBrowserKey(details.Key); err != nil {
		return "", err
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	if !bytes.Equal(c.pairing.words, current.words) || c.pairing.expires != current.expires || time.Now().After(current.expires) {
		return "", errors.New("Pairing expired. Open pairing on the TV again.")
	}
	id := browserID(details.Key)
	now := time.Now().Unix()
	old, had := c.browsers[id]
	c.browsers[id] = browserRecord{Name: cleanBrowserName(details.Name), Origin: origin, Key: details.Key, Added: now, LastSeen: now}
	if err := protocol.WriteState(filepath.Join(c.dir, "browsers.json"), c.browsers); err != nil {
		if had {
			c.browsers[id] = old
		} else {
			delete(c.browsers, id)
		}
		return "", err
	}
	c.endPairingLocked()
	log.Printf("Paired browser %s from %s", c.browsers[id].Name, origin)
	return id, nil
}

// authBrowser signs in a paired browser. The TV signs the transcript first,
// so the browser can check the TV before proving its own key.
func (c *controller) authBrowser(link *browserLink, hello protocol.BrowserMessage, origin string) (string, error) {
	pins := pinsOf(hello.Pins)
	if len(hello.Nonce) != 32 || !validPins(pins) || len(hello.Browser) != 64 {
		return "", errors.New("invalid sign-in request")
	}
	c.mu.Lock()
	record, ok := c.browsers[hello.Browser]
	c.mu.Unlock()
	if !ok {
		return "", errUnpaired
	}
	if record.Origin != origin {
		return "", errors.New("This browser was paired from another page.")
	}
	if !c.transport.known(pins) {
		return "", errors.New("The TV does not recognise this connection. Open the address shown on the TV again.")
	}
	key, err := parseBrowserKey(record.Key)
	if err != nil {
		return "", err
	}
	tvNonce := make([]byte, 32)
	if _, err := rand.Read(tvNonce); err != nil {
		return "", err
	}
	transcript := browserAuthTranscript(origin, c.id.Public(), pins, record.Key, hello.Nonce, tvNonce)
	signature := ed25519.Sign(c.id.Key, append([]byte(browserAuthVersion+"/tv"), transcript...))
	if err := link.send(protocol.BrowserEvent{State: "challenge", TV: protocol.Base64URL(c.id.Public()), Nonce: tvNonce, Signature: signature}); err != nil {
		return "", err
	}
	proof, err := link.read()
	if err != nil {
		return "", err
	}
	if proof.Op != "auth" || !verifyP1363(key, append([]byte(browserAuthVersion+"/browser"), transcript...), proof.Signature) {
		return "", errors.New("The browser's sign-in signature is wrong.")
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	if current, ok := c.browsers[hello.Browser]; ok && time.Now().Unix()-current.LastSeen > 3600 {
		current.LastSeen = time.Now().Unix()
		c.browsers[hello.Browser] = current
		if err := protocol.WriteState(filepath.Join(c.dir, "browsers.json"), c.browsers); err != nil {
			log.Printf("Could not record browser sign-in: %v", err)
		}
	}
	return hello.Browser, nil
}

// browserControls handles a signed-in browser's operations until it leaves.
func (c *controller) browserControls(ctx context.Context, link *browserLink, id, origin string) {
	who := browserOwner(id)
	ctx, cancelControls := context.WithCancel(ctx)
	send := func(event protocol.BrowserEvent) { _ = link.send(event) }
	defer func() {
		cancelControls()
		stopCtx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
		defer cancel()
		_ = c.stopWorker(stopCtx, who, nil)
	}()

	pointer := protocol.NewPointerQueue()
	pointer.SetOpen(true)
	go c.browserPointer(ctx, who, pointer, send)

	// Starts and stops run in order, off the message loop.
	var streamMu sync.Mutex
	oneShot := func(name string, run func(context.Context) error) {
		go func() {
			ctx, cancel := context.WithTimeout(ctx, 12*time.Second)
			defer cancel()
			if err := run(ctx); err != nil && ctx.Err() == nil {
				send(protocol.BrowserEvent{Notice: name + ": " + err.Error()})
			}
		}()
	}
	hdmi := func(ctx context.Context) error {
		data, err := hdmiStatus(ctx)
		if err == nil {
			send(protocol.BrowserEvent{Inputs: data})
		}
		return err
	}

	for {
		message, err := link.read()
		if err != nil || ctx.Err() != nil {
			return
		}
		switch message.Op {
		case "start":
			if !protocol.BrowserCodecs[message.Codec] || message.Bitrate < 1 || message.Bitrate > 80 ||
				message.Quality < 1 || message.Quality > 100 {
				send(protocol.BrowserEvent{Error: "Unsupported stream settings."})
				continue
			}
			go func(message protocol.BrowserMessage) {
				streamMu.Lock()
				defer streamMu.Unlock()
				startCtx, cancel := context.WithTimeout(ctx, 30*time.Second)
				defer cancel()
				port, ticket, err := c.startBrowserStream(startCtx, who, origin, message)
				if err != nil {
					if ctx.Err() == nil {
						send(protocol.BrowserEvent{Error: err.Error()})
					}
					return
				}
				send(protocol.BrowserEvent{State: "media", Port: port, Ticket: ticket})
				pointer.Push(protocol.Request{}) // report whether HDMI is in front
			}(message)
		case "stop":
			go func() {
				streamMu.Lock()
				defer streamMu.Unlock()
				stopCtx, cancel := context.WithTimeout(ctx, 12*time.Second)
				defer cancel()
				if err := c.stopWorker(stopCtx, who, nil); err != nil {
					send(protocol.BrowserEvent{Notice: "Stop: " + err.Error()})
				}
				send(protocol.BrowserEvent{State: "stopped"})
			}()
		case "button":
			if !protocol.RemoteButtons[message.Button] {
				continue
			}
			button := message.Button
			oneShot("Remote button", func(ctx context.Context) error { return c.pressButton(ctx, button) })
		case "pointer":
			if message.Click {
				pointer.Push(protocol.Request{Click: true})
			} else if message.X >= 0 && message.X < protocol.PointerWidth && message.Y >= 0 && message.Y < protocol.PointerHeight {
				pointer.Move(message.X, message.Y)
			}
		case "hdmi-status":
			oneShot("Inputs", hdmi)
		case "set-hdmi":
			if message.Input < 1 || message.Input > 4 {
				continue
			}
			input := message.Input
			oneShot("Input", func(ctx context.Context) error {
				if err := switchHDMI(ctx, input); err != nil {
					return err
				}
				send(protocol.BrowserEvent{State: "input-set", Input: input})
				return hdmi(ctx)
			})
		case "panel":
			on := message.On
			oneShot("TV panel", func(ctx context.Context) error {
				method := "turnOffScreen"
				if on {
					method = "turnOnScreen"
				}
				if _, err := luna(ctx, "com.webos.service.tvpower/power/"+method, nil); err != nil {
					return err
				}
				send(protocol.BrowserEvent{State: "panel", On: &on})
				return nil
			})
		case "report":
			go func() {
				streamMu.Lock()
				err := c.startBrowserReport(ctx, who)
				streamMu.Unlock()
				if err != nil {
					send(protocol.BrowserEvent{State: "report", Report: &protocol.ReportState{State: "failed", Error: err.Error()}})
					return
				}
				followReport(ctx, send)
			}()
		case "unpair":
			// Closing the sessions tells the page that it worked. The page
			// waits for that, since closing first could drop this message.
			if err := c.forgetBrowser(id); err != nil {
				log.Printf("Forget browser: %v", err)
				send(protocol.BrowserEvent{Error: "The TV could not save the change."})
				continue
			}
			return
		}
	}
}

// startBrowserReport starts the diagnostic. It stops this browser's own
// stream first, but never another device's. If one is already running, the
// page follows that one.
func (c *controller) startBrowserReport(ctx context.Context, who string) error {
	stopCtx, cancel := context.WithTimeout(ctx, 12*time.Second)
	defer cancel()
	_ = c.stopWorker(stopCtx, who, nil) // startReport explains a stream that is still running
	_, err := c.startReport(protocol.Request{Report: "probe checks"})
	return err
}

// followReport sends the page the diagnostic's progress and its result.
func followReport(ctx context.Context, send func(protocol.BrowserEvent)) {
	tick := time.NewTicker(500 * time.Millisecond)
	defer tick.Stop()
	var sent protocol.ReportState
	for {
		state := currentReport()
		if state != sent {
			send(protocol.BrowserEvent{State: "report", Report: &state})
			sent = state
		}
		if state.State != "running" {
			return
		}
		select {
		case <-ctx.Done():
			return
		case <-tick.C:
		}
	}
}

// browserMedia tells the stream worker to serve WebTransport to one browser.
type browserMedia struct {
	Ticket protocol.Base64URL `json:"ticket"`
	Origin string             `json:"origin"`
	Host   string             `json:"host"`
}

func (c *controller) startBrowserStream(ctx context.Context, who, origin string, message protocol.BrowserMessage) (int, []byte, error) {
	req := protocol.Request{Op: "start-capture", Codec: message.Codec, Source: "auto", Bitrate: message.Bitrate,
		Quality: message.Quality, Audio: message.Audio, Session: make([]byte, 16),
		GPUSlices: message.Codec == "h264-gpu-60", CaptureTiming: message.CaptureTiming}
	ticket := make([]byte, 32)
	if _, err := rand.Read(ticket); err != nil {
		return 0, nil, err
	}
	if _, err := rand.Read(req.Session); err != nil {
		return 0, nil, err
	}
	reply, err := c.replaceStream(ctx, who, req, &browserMedia{Ticket: ticket, Origin: origin, Host: c.bindHost})
	if err != nil {
		return 0, nil, err
	}
	if _, err := luna(ctx, "com.webos.service.tvpower/power/turnOnScreen", nil); err != nil {
		log.Printf("could not wake TV display before playback: %v", err)
	}
	return reply.Port, ticket, nil
}

// streamingTo reports whether who owns the running stream.
func (c *controller) streamingTo(who string) bool {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.worker != nil && c.workerOwner == who
}

// browserPointer moves the TV pointer for one browser. Moves apply only
// while the TV's own screens are in front, as for the desktop. While this
// browser streams, it also reports when those screens come and go: the mouse
// may be still then, and the browser sends no moves while HDMI is in front.
func (c *controller) browserPointer(ctx context.Context, who string, p *protocol.PointerQueue, send func(protocol.BrowserEvent)) {
	defer p.SetOpen(false)
	reported := ""
	poll := time.NewTicker(pointerForegroundCheck / 2)
	defer poll.Stop()
	checked := make(chan struct{}, 1)
	wake := func() {
		select {
		case checked <- struct{}{}:
		default:
		}
	}
	for {
		item, ok := p.Next()
		if !ok {
			select {
			case <-ctx.Done():
				return
			case <-p.Wake:
				continue
			case <-checked:
			case <-poll.C:
				if !c.streamingTo(who) {
					continue
				}
			}
		} else if !item.Click && !item.Absolute {
			reported = "" // A new stream: the page has forgotten the last report.
		}
		if err := c.openPointerSocket(ctx); err != nil {
			if reported != "unavailable" {
				reported = "unavailable"
				send(protocol.BrowserEvent{State: "pointer", Pointer: "unavailable", Notice: "TV pointer unavailable: " + err.Error()})
			}
			continue
		}
		hdmi := c.pointerForeground(ctx, wake)
		if (item.Click || item.Absolute) && !hdmi {
			if err := c.sendPointer(item); err != nil {
				log.Printf("Browser pointer: %v", err)
			}
		}
		mode := "ui"
		if hdmi {
			mode = "hdmi"
		}
		if mode != reported {
			reported = mode
			send(protocol.BrowserEvent{State: "pointer", Pointer: mode})
		}
	}
}

// forgetBrowser removes a browser, closes its sessions and stops its stream.
func (c *controller) forgetBrowser(id string) error {
	c.streamMu.Lock()
	defer c.streamMu.Unlock()
	c.mu.Lock()
	defer c.mu.Unlock()
	old, found := c.browsers[id]
	delete(c.browsers, id)
	if err := protocol.WriteState(filepath.Join(c.dir, "browsers.json"), c.browsers); err != nil {
		if found {
			c.browsers[id] = old
		}
		return err
	}
	for cancel := range c.browserSessions[id] {
		(*cancel)()
	}
	if c.workerOwner == browserOwner(id) && c.worker != nil {
		_ = c.worker.Process.Signal(syscall.SIGTERM)
	}
	return nil
}

// browserList is what the TV app shows: no keys.
func (c *controller) browserList() json.RawMessage {
	c.mu.Lock()
	defer c.mu.Unlock()
	type entry struct {
		Name     string `json:"name"`
		Origin   string `json:"origin"`
		Added    int64  `json:"added"`
		LastSeen int64  `json:"lastSeen"`
	}
	list := map[string]entry{}
	for id, record := range c.browsers {
		list[id] = entry{record.Name, record.Origin, record.Added, record.LastSeen}
	}
	data, _ := json.Marshal(list)
	return data
}

func (c *controller) setOrigins(raw []byte) (json.RawMessage, error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	if len(raw) > 0 {
		var origins []string
		if err := json.Unmarshal(raw, &origins); err != nil || len(origins) == 0 || len(origins) > 8 {
			return nil, errors.New("give a JSON list of player origins")
		}
		for _, origin := range origins {
			if !validOrigin(origin) {
				return nil, fmt.Errorf("invalid player origin %q", origin)
			}
		}
		if err := protocol.WriteState(filepath.Join(c.dir, "browser-origins.json"), origins); err != nil {
			return nil, err
		}
		c.origins = origins
	}
	return json.Marshal(c.origins)
}
