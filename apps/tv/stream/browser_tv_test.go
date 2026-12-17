package stream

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
	"encoding/json"
	"errors"
	"net"
	"net/http"
	"net/http/httptest"
	"net/url"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"testing"
	"time"

	"github.com/mendsec/cpace"
	"github.com/quic-go/quic-go/http3"
	"github.com/quic-go/webtransport-go"

	"woscap/internal/protocol"
)

const testOrigin = "http://localhost:45830"

func TestTransportSchedule(t *testing.T) {
	dir := t.TempDir()
	id, err := protocol.LoadIdentity(dir)
	if err != nil {
		t.Fatal(err)
	}
	store := &transportStore{path: dir + "/transport.json", id: id, tls: map[string]*tls.Certificate{}}
	if err := store.ensure(time.Date(1970, 1, 2, 0, 0, 0, 0, time.UTC)); err == nil {
		t.Fatal("made certificates from an unset clock")
	}
	start := time.Date(2026, 12, 12, 10, 0, 0, 0, time.UTC)
	if err := store.ensure(start); err != nil {
		t.Fatal(err)
	}
	first := append([]transportCert(nil), store.certs...)
	for at := start; at.Before(start.Add(transportAhead)); at = at.Add(time.Hour) {
		if len(store.current(at)) == 0 {
			t.Fatalf("no valid certificate at %v", at)
		}
	}
	for _, cert := range store.certs {
		parsed, err := x509.ParseCertificate(cert.DER)
		if err != nil {
			t.Fatal(err)
		}
		if parsed.NotAfter.Sub(parsed.NotBefore) > 14*24*time.Hour {
			t.Fatalf("certificate valid for %v; browsers accept at most 14 days", parsed.NotAfter.Sub(parsed.NotBefore))
		}
		if _, ok := parsed.PublicKey.(*ecdsa.PublicKey); !ok {
			t.Fatal("certificate key is not ECDSA")
		}
	}
	// A month later the schedule grows from its end and keeps every
	// certificate a browser may already hold.
	later := start.Add(30 * 24 * time.Hour)
	if err := store.ensure(later); err != nil {
		t.Fatal(err)
	}
	for _, old := range first {
		if time.Unix(old.NotAfter, 0).Add(transportGrace).Before(later) {
			continue
		}
		found := false
		for _, cert := range store.certs {
			found = found || bytes.Equal(cert.DER, old.DER)
		}
		if !found {
			t.Fatal("a scheduled certificate was replaced")
		}
	}
	if len(store.current(later.Add(transportAhead-time.Hour))) == 0 {
		t.Fatal("the schedule did not extend")
	}
	for _, record := range store.records(later) {
		if !ed25519.Verify(id.Public(), certRecordMessage(record.Hash, record.NotBefore, record.NotAfter), record.Signature) {
			t.Fatal("certificate record signature does not verify")
		}
	}
	// The worker reads the same schedule.
	reader, err := openTransport(dir, id, true)
	if err != nil {
		t.Fatal(err)
	}
	if len(reader.certs) != len(store.certs) {
		t.Fatal("the worker sees a different schedule")
	}
}

func freePort(t *testing.T, network string) int {
	t.Helper()
	if network == "udp" {
		conn, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
		if err != nil {
			t.Fatal(err)
		}
		defer conn.Close()
		return conn.LocalAddr().(*net.UDPAddr).Port
	}
	listener, err := net.Listen("tcp4", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	defer listener.Close()
	return listener.Addr().(*net.TCPAddr).Port
}

func testBrowserController(t *testing.T) *controller {
	t.Helper()
	dir := t.TempDir()
	id, err := protocol.LoadIdentity(dir)
	if err != nil {
		t.Fatal(err)
	}
	c := &controller{id: id, dir: dir, assets: dir, peers: map[string]protocol.Peer{}, bindHost: "127.0.0.1",
		browserPort: freePort(t, "udp"), callbackPort: freePort(t, "tcp")}
	if err := c.loadBrowsers(); err != nil {
		t.Fatal(err)
	}
	if c.transport, err = openTransport(dir, id, false); err != nil {
		t.Fatal(err)
	}
	ctx, cancel := context.WithCancel(context.Background())
	done := make(chan error, 1)
	go func() { done <- c.serveBrowsers(ctx) }()
	t.Cleanup(func() {
		cancel()
		<-done
		c.mu.Lock()
		c.endPairingLocked()
		c.mu.Unlock()
	})
	return c
}

// testBrowser plays the page's part, as tvlink.js does.
type testBrowser struct {
	key     *ecdsa.PrivateKey
	spki    []byte
	session *webtransport.Session
	lines   *bufio.Scanner
	stream  *webtransport.Stream
}

func (c *controller) pins() [][]byte {
	var pins [][]byte
	for _, cert := range c.transport.current(time.Now()) {
		pins = append(pins, cert.hash())
	}
	return pins
}

func (b *testBrowser) dial(t *testing.T, c *controller, origin string) error {
	t.Helper()
	if b.session != nil {
		// Each test browser keeps one session, as the TV limits them per address.
		b.session.CloseWithError(0, "")
		<-b.session.Context().Done()
		time.Sleep(50 * time.Millisecond)
	}
	pins := c.pins()
	transport := &webtransport.Transport{TLSClientConfig: &tls.Config{
		NextProtos: []string{http3.NextProtoH3}, InsecureSkipVerify: true,
		// serverCertificateHashes: accept only a pinned certificate.
		VerifyConnection: func(state tls.ConnectionState) error {
			sum := sha256.Sum256(state.PeerCertificates[0].Raw)
			for _, pin := range pins {
				if bytes.Equal(pin, sum[:]) {
					return nil
				}
			}
			return errors.New("certificate not pinned")
		},
	}}
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	_, session, err := transport.Dial(ctx, "https://"+net.JoinHostPort("127.0.0.1", strconv.Itoa(c.browserPort))+"/tv",
		http.Header{"Origin": {origin}})
	if err != nil {
		return err
	}
	stream, err := session.OpenStreamSync(ctx)
	if err != nil {
		return err
	}
	b.session, b.stream = session, stream
	b.lines = bufio.NewScanner(stream)
	b.lines.Buffer(make([]byte, 1024), 1<<20)
	t.Cleanup(func() { session.CloseWithError(0, "") })
	return nil
}

func (b *testBrowser) send(t *testing.T, message any) {
	t.Helper()
	data, _ := json.Marshal(message)
	if _, err := b.stream.Write(append(data, '\n')); err != nil {
		t.Fatal(err)
	}
}

func (b *testBrowser) event(t *testing.T) protocol.BrowserEvent {
	t.Helper()
	_ = b.stream.SetReadDeadline(time.Now().Add(5 * time.Second))
	if !b.lines.Scan() {
		t.Fatalf("no event: %v", b.lines.Err())
	}
	var event protocol.BrowserEvent
	if err := json.Unmarshal(b.lines.Bytes(), &event); err != nil {
		t.Fatal(err)
	}
	return event
}

func newTestBrowser(t *testing.T) *testBrowser {
	t.Helper()
	key, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	spki, err := x509.MarshalPKIXPublicKey(&key.PublicKey)
	if err != nil {
		t.Fatal(err)
	}
	return &testBrowser{key: key, spki: spki}
}

func openBrowserPairing(t *testing.T, c *controller) string {
	t.Helper()
	reply, err := c.newPairing()
	if err != nil {
		t.Fatal(err)
	}
	var data struct{ Words string }
	if err := json.Unmarshal(reply.Data, &data); err != nil {
		t.Fatal(err)
	}
	return data.Words
}

// pair runs CPace as tvlink.js does. It returns the TV's final event, or
// the initiator's error when the TV does not hold the words.
func (b *testBrowser) pair(t *testing.T, c *controller, words, origin string) (protocol.BrowserEvent, error) {
	t.Helper()
	pins := c.pins()
	sid := make([]byte, 16)
	rand.Read(sid)
	ad, _ := json.Marshal(map[string]any{"name": "Test\x00 browser", "key": protocol.Base64URL(b.spki)})
	initiator, start, err := cpace.NewInitiator(cpace.Config{PRS: []byte(words), CI: browserPairCI(origin, pins), SID: sid, AD: ad})
	if err != nil {
		t.Fatal(err)
	}
	var wirePins []protocol.Base64URL
	for _, pin := range pins {
		wirePins = append(wirePins, pin)
	}
	b.send(t, protocol.BrowserMessage{Op: "pair", Start: start, SID: sid, Pins: wirePins})
	reply := b.event(t)
	if reply.Error != "" {
		return reply, errors.New(reply.Error)
	}
	confirm, result, err := initiator.Finish(reply.Reply)
	if err != nil {
		return reply, err
	}
	if !bytes.Equal(result.PeerAD, c.id.Public()) {
		t.Fatal("CPace did not authenticate the TV's identity")
	}
	b.send(t, protocol.BrowserMessage{Op: "pair-confirm", Confirm: confirm})
	return b.event(t), nil
}

func p1363(t *testing.T, key *ecdsa.PrivateKey, message []byte) []byte {
	t.Helper()
	digest := sha256.Sum256(message)
	r, s, err := ecdsa.Sign(rand.Reader, key, digest[:])
	if err != nil {
		t.Fatal(err)
	}
	signature := make([]byte, 64)
	r.FillBytes(signature[:32])
	s.FillBytes(signature[32:])
	return signature
}

// signIn runs the challenge as tvlink.js does. A non-nil forged signature
// replaces the browser's own.
func (b *testBrowser) signIn(t *testing.T, c *controller, origin string, forged []byte) (protocol.BrowserEvent, []byte) {
	t.Helper()
	pins := c.pins()
	var wirePins []protocol.Base64URL
	for _, pin := range pins {
		wirePins = append(wirePins, pin)
	}
	nonce := make([]byte, 32)
	rand.Read(nonce)
	b.send(t, protocol.BrowserMessage{Op: "hello", Browser: browserID(b.spki), Nonce: nonce, Pins: wirePins})
	challenge := b.event(t)
	if challenge.State != "challenge" {
		return challenge, nil
	}
	transcript := browserAuthTranscript(origin, ed25519.PublicKey(challenge.TV), pins, b.spki, nonce, challenge.Nonce)
	if !ed25519.Verify(c.id.Public(), append([]byte(browserAuthVersion+"/tv"), transcript...), challenge.Signature) {
		t.Fatal("the TV's challenge signature does not verify")
	}
	signature := p1363(t, b.key, append([]byte(browserAuthVersion+"/browser"), transcript...))
	if forged != nil {
		signature = forged
	}
	b.send(t, protocol.BrowserMessage{Op: "auth", Signature: signature})
	return b.event(t), signature
}

func TestBrowserPairSignInAndForget(t *testing.T) {
	c := testBrowserController(t)
	browser := newTestBrowser(t)

	// Without an open pairing window the TV refuses.
	if err := browser.dial(t, c, testOrigin); err != nil {
		t.Fatal(err)
	}
	if _, err := browser.pair(t, c, "abandon ability able", testOrigin); err == nil || !strings.Contains(err.Error(), "not open") {
		t.Fatalf("paired without a window: %v", err)
	}

	words := openBrowserPairing(t, c)
	// Wrong words: the browser's CPace check fails, and nothing is stored.
	if err := browser.dial(t, c, testOrigin); err != nil {
		t.Fatal(err)
	}
	if _, err := browser.pair(t, c, "zoo zoo zoo", testOrigin); !errors.Is(err, cpace.ErrAuthFailed) {
		t.Fatalf("wrong words: %v", err)
	}
	c.mu.Lock()
	stored := len(c.browsers)
	c.mu.Unlock()
	if stored != 0 {
		t.Fatal("a browser was stored after wrong words")
	}

	if err := browser.dial(t, c, testOrigin); err != nil {
		t.Fatal(err)
	}
	ready, err := browser.pair(t, c, words, testOrigin)
	if err != nil || ready.State != "ready" {
		t.Fatalf("pairing: %v %+v", err, ready)
	}
	if !bytes.Equal(ready.TV, c.id.Public()) || len(ready.Certificates) < 7 {
		t.Fatalf("ready event: tv %x, %d certificates", ready.TV, len(ready.Certificates))
	}
	id := browserID(browser.spki)
	c.mu.Lock()
	record, ok := c.browsers[id]
	c.mu.Unlock()
	if !ok || record.Origin != testOrigin || record.Name != "Test browser" {
		t.Fatalf("stored browser: %+v", record)
	}
	// Pairing closes the window, so the words cannot be used again.
	c.mu.Lock()
	open := c.pairing.remaining > 0
	c.mu.Unlock()
	if open {
		t.Fatal("pairing window still open")
	}

	// Sign in with the saved key.
	if err := browser.dial(t, c, testOrigin); err != nil {
		t.Fatal(err)
	}
	signedIn, oldSignature := browser.signIn(t, c, testOrigin, nil)
	if signedIn.State != "ready" {
		t.Fatalf("sign-in: %+v", signedIn)
	}
	live := browser.session
	browser.session = nil // stays open until Forget

	// A replayed signature fails: the TV's nonce is new.
	other := &testBrowser{key: browser.key, spki: browser.spki}
	if err := other.dial(t, c, testOrigin); err != nil {
		t.Fatal(err)
	}
	if event, _ := other.signIn(t, c, testOrigin, oldSignature); event.Error == "" {
		t.Fatal("a replayed sign-in signature was accepted")
	}

	// Another key cannot sign in as this browser.
	thief := newTestBrowser(t)
	thief.spki = browser.spki
	if err := thief.dial(t, c, testOrigin); err != nil {
		t.Fatal(err)
	}
	if event, _ := thief.signIn(t, c, testOrigin, nil); event.Error == "" {
		t.Fatal("a different key signed in")
	}

	// The same key from another allowed page is refused.
	if err := other.dial(t, c, "http://127.0.0.1:45830"); err != nil {
		t.Fatal(err)
	}
	if event, _ := other.signIn(t, c, "http://127.0.0.1:45830", nil); !strings.Contains(event.Error, "another page") {
		t.Fatalf("signed in from another origin: %+v", event)
	}

	// Signed-in pages do not use up the per-address limit, which is for
	// sessions that have not signed in: six tabs at once all work.
	for tab := 0; tab < 6; tab++ {
		page := &testBrowser{key: browser.key, spki: browser.spki}
		if err := page.dial(t, c, testOrigin); err != nil {
			t.Fatalf("tab %d: %v", tab, err)
		}
		if event, _ := page.signIn(t, c, testOrigin, nil); event.State != "ready" {
			t.Fatalf("tab %d: %+v", tab, event)
		}
	}

	// Forget closes the signed-in session, and the browser must pair again.
	if err := c.forgetBrowser(id); err != nil {
		t.Fatal(err)
	}
	select {
	case <-live.Context().Done():
	case <-time.After(5 * time.Second):
		t.Fatal("forget left the session open")
	}
	if err := browser.dial(t, c, testOrigin); err != nil {
		t.Fatal(err)
	}
	if event, _ := browser.signIn(t, c, testOrigin, nil); !event.Unpaired {
		t.Fatalf("forgotten browser: %+v", event)
	}
}

func TestBrowserRefusals(t *testing.T) {
	c := testBrowserController(t)
	browser := newTestBrowser(t)
	// Pages the TV does not list cannot even connect.
	if err := browser.dial(t, c, "https://example.com"); err == nil {
		t.Fatal("an unlisted origin connected")
	}
	// A pin the TV never made means the connection reached something else.
	words := openBrowserPairing(t, c)
	if err := browser.dial(t, c, testOrigin); err != nil {
		t.Fatal(err)
	}
	stranger := make([]byte, 32)
	rand.Read(stranger)
	browser.send(t, protocol.BrowserMessage{Op: "pair", Start: []byte{1, 32}, SID: make([]byte, 16), Pins: []protocol.Base64URL{stranger}})
	if event := browser.event(t); !strings.Contains(event.Error, "does not recognise") {
		t.Fatalf("unknown pin: %+v", event)
	}
	// CPace covers the origin: a browser on another page cannot complete it.
	if err := browser.dial(t, c, testOrigin); err != nil {
		t.Fatal(err)
	}
	if _, err := browser.pair(t, c, words, "http://127.0.0.1:45830"); !errors.Is(err, cpace.ErrAuthFailed) {
		t.Fatalf("pairing with a mismatched origin: %v", err)
	}
	// Nothing but pair and hello runs before sign-in.
	if err := browser.dial(t, c, testOrigin); err != nil {
		t.Fatal(err)
	}
	browser.send(t, protocol.BrowserMessage{Op: "button", Button: "HOME"})
	if event := browser.event(t); event.Error == "" {
		t.Fatal("an operation ran before sign-in")
	}
}

func TestBrowserCallback(t *testing.T) {
	c := testBrowserController(t)
	get := func(target, host string) *httptest.ResponseRecorder {
		request := httptest.NewRequest(http.MethodGet, target, nil)
		request.Host = host
		recorder := httptest.NewRecorder()
		c.serveCallback(recorder, request)
		return recorder
	}
	if got := get("/", "192.168.1.20"); got.Code != http.StatusOK || got.Header().Get("Location") != "" ||
		!strings.Contains(got.Body.String(), "Pair a device") || !strings.Contains(got.Body.String(), `http-equiv="refresh"`) {
		t.Fatalf("redirect with pairing closed: %d %q", got.Code, got.Body)
	}
	openBrowserPairing(t, c)
	got := get("/", "192.168.1.20:45822")
	if got.Code != http.StatusSeeOther {
		t.Fatalf("redirect: %d %s", got.Code, got.Body)
	}
	location, err := url.Parse(got.Header().Get("Location"))
	if err != nil || location.Scheme+"://"+location.Host != defaultPlayerOrigins[0] || location.Path != "/" {
		t.Fatalf("redirect target %q", got.Header().Get("Location"))
	}
	fragment, _ := url.ParseQuery(location.Fragment)
	if fragment.Get("v") != "1" || fragment.Get("a") != net.JoinHostPort("192.168.1.20", strconv.Itoa(c.browserPort)) {
		t.Fatalf("fragment %q", location.Fragment)
	}
	for _, hash := range strings.Split(fragment.Get("c"), ",") {
		var pin protocol.Base64URL
		if pin.UnmarshalJSON([]byte(`"`+hash+`"`)) != nil || !c.transport.known([][]byte{pin}) {
			t.Fatalf("redirect carries unknown hash %q", hash)
		}
	}
	if strings.Contains(got.Header().Get("Location"), "words") {
		t.Fatal("the redirect carries the words")
	}
	if got := get("/?to=https://example.com", "192.168.1.20:45822"); got.Code != http.StatusBadRequest {
		t.Fatalf("redirect to an unlisted page: %d", got.Code)
	}
	if got := get("/", "bad host<>:45822"); got.Code != http.StatusBadRequest {
		t.Fatalf("bad Host: %d", got.Code)
	}
	// Reached by host name: the page gets the address the name resolved to.
	request := httptest.NewRequest(http.MethodGet, "/", nil)
	request.Host = "tv.local"
	request = request.WithContext(context.WithValue(request.Context(), http.LocalAddrContextKey,
		&net.TCPAddr{IP: net.ParseIP("192.168.1.30"), Port: 80}))
	recorder := httptest.NewRecorder()
	c.serveCallback(recorder, request)
	location, _ = url.Parse(recorder.Header().Get("Location"))
	fragment, _ = url.ParseQuery(location.Fragment)
	if fragment.Get("a") != net.JoinHostPort("192.168.1.30", strconv.Itoa(c.browserPort)) {
		t.Fatalf("by name: fragment %q", location.Fragment)
	}
}

func TestBrowserAddresses(t *testing.T) {
	c := &controller{callback: &http.Server{}, callbackPort: 80, hostName: "tv.local"}
	got := strings.Join(c.browserAddressesLocked([]string{"192.168.1.30"}), " ")
	if got != "http://tv.local http://192.168.1.30" {
		t.Fatalf("port 80: %q", got)
	}
	c.callbackPort, c.hostName = 45822, ""
	if got := strings.Join(c.browserAddressesLocked([]string{"192.168.1.30"}), " "); got != "http://192.168.1.30:45822" {
		t.Fatalf("fallback port: %q", got)
	}
}

func TestVerifyP1363(t *testing.T) {
	key, _ := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	signature := p1363(t, key, []byte("message"))
	if !verifyP1363(&key.PublicKey, []byte("message"), signature) {
		t.Fatal("valid signature refused")
	}
	if verifyP1363(&key.PublicKey, []byte("other"), signature) || verifyP1363(&key.PublicKey, []byte("message"), signature[:63]) {
		t.Fatal("bad signature accepted")
	}
	if _, err := parseBrowserKey([]byte("not a key")); err == nil {
		t.Fatal("malformed key accepted")
	}
}

func TestBrowserLinks(t *testing.T) {
	c := &controller{callback: &http.Server{}, callbackPort: 80, interfaceHosts: map[string]string{"eth0": "tv-eth0.local"}}
	links := c.browserLinksLocked([]networkInterface{
		{Name: "eth0", Label: "Wired", Addresses: []string{"192.168.1.20"}},
		{Name: "wlan0", Label: "Wi-Fi", Addresses: []string{"192.168.1.21"}},
		{Name: "p2p0", Addresses: []string{}},
	})
	if len(links) != 2 || links[0].Host != "http://tv-eth0.local" || links[0].Address != "http://192.168.1.20" ||
		links[1].Host != "" || links[1].Address != "http://192.168.1.21" || links[1].Label != "Wi-Fi" {
		t.Fatalf("links %+v", links)
	}
	c.callbackPort = 45822
	if links = c.browserLinksLocked([]networkInterface{{Name: "eth0", Addresses: []string{"192.168.1.20"}}}); links[0].Host != "http://tv-eth0.local:45822" ||
		links[0].Address != "http://192.168.1.20:45822" {
		t.Fatalf("links with port %+v", links)
	}
	c.callback = nil
	if c.browserLinksLocked([]networkInterface{{Name: "eth0", Addresses: []string{"192.168.1.20"}}}) != nil {
		t.Fatal("links without the redirect")
	}
}

// Forget in the page removes the browser here and closes its session, which
// is how the page knows. A failed save keeps the pairing and says so.
func TestBrowserUnpairs(t *testing.T) {
	c := testBrowserController(t)
	browser := newTestBrowser(t)
	words := openBrowserPairing(t, c)
	if err := browser.dial(t, c, testOrigin); err != nil {
		t.Fatal(err)
	}
	if ready, err := browser.pair(t, c, words, testOrigin); err != nil || ready.State != "ready" {
		t.Fatalf("pairing: %v %+v", err, ready)
	}
	id := browserID(browser.spki)
	paired := func() bool {
		c.mu.Lock()
		defer c.mu.Unlock()
		_, found := c.browsers[id]
		return found
	}

	c.mu.Lock()
	dir := c.dir
	c.dir = filepath.Join(dir, "missing", "state")
	c.mu.Unlock()
	browser.send(t, map[string]string{"op": "unpair"})
	if event := browser.event(t); event.Error == "" || !paired() {
		t.Fatalf("failed save: %+v, paired %v", event, paired())
	}

	c.mu.Lock()
	c.dir = dir
	c.mu.Unlock()
	browser.send(t, map[string]string{"op": "unpair"})
	select {
	case <-browser.session.Context().Done():
	case <-time.After(5 * time.Second):
		t.Fatal("the TV left the session open")
	}
	saved, err := os.ReadFile(filepath.Join(dir, "browsers.json"))
	if err != nil || paired() || bytes.Contains(saved, []byte(id)) {
		t.Fatalf("still paired: %v %s (%v)", paired(), saved, err)
	}
}
