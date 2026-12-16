package stream

// Security proof-of-concept tests (claude-security review, 2026-12-10).
// They run the real controller on loopback and act as a LAN attacker.
// Run: go test -run 'TestSec' -v -count=1

import (
	"context"
	"crypto/rand"
	"crypto/tls"
	"encoding/json"
	"errors"
	"io"
	"net"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/mendsec/cpace"
	"github.com/quic-go/quic-go"

	"woscap/cli"
	"woscap/internal/protocol"
)

type testTV struct {
	dir   string
	local func(op string, msg []byte) protocol.Response
}

func startTestTV(t *testing.T, ip string) testTV {
	t.Helper()
	t.Setenv("XDG_CONFIG_HOME", t.TempDir())
	dir, err := os.MkdirTemp("", "tv-sec-")
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { os.RemoveAll(dir) })
	ctx, cancel := context.WithCancel(context.Background())
	done := make(chan error, 1)
	go func() { done <- runServer(ctx, dir, dir, protocol.Endpoint(ip, protocol.ControlPort), true) }()
	t.Cleanup(func() { cancel(); <-done })
	socket := filepath.Join(dir, "control.sock")
	local := func(op string, msg []byte) protocol.Response {
		t.Helper()
		var conn net.Conn
		for i := 0; i < 100; i++ {
			if conn, err = net.Dial("unix", socket); err == nil {
				break
			}
			time.Sleep(20 * time.Millisecond)
		}
		if err != nil {
			t.Fatal(err)
		}
		defer conn.Close()
		if err := protocol.SendJSON(conn, protocol.Request{Op: op, Message: msg}); err != nil {
			t.Fatal(err)
		}
		reply, err := protocol.ReadResponse(conn)
		if err != nil {
			t.Fatal(err)
		}
		return reply
	}
	// Wait for the TCP listener as well.
	for i := 0; i < 100; i++ {
		if c, err := net.Dial("tcp4", protocol.Endpoint(ip, protocol.ControlPort)); err == nil {
			c.Close()
			break
		}
		time.Sleep(20 * time.Millisecond)
	}
	return testTV{dir: dir, local: local}
}

func openPairing(t *testing.T, tv testTV) string {
	t.Helper()
	var data struct {
		Words string `json:"words"`
	}
	if err := json.Unmarshal(tv.local("pair", nil).Data, &data); err != nil {
		t.Fatal(err)
	}
	return data.Words
}

func attackerIdentity(t *testing.T) protocol.Identity {
	t.Helper()
	id, err := protocol.LoadIdentity(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	return id
}

// One CPace attempt with a guessed phrase from an attacker identity.
func guessPairing(ctx context.Context, id protocol.Identity, ip, guess string) error {
	d := tls.Dialer{NetDialer: &net.Dialer{LocalAddr: &net.TCPAddr{IP: net.ParseIP("127.0.0.2")}},
		Config: protocol.TLSConfig(id, protocol.ControlALPN, false, nil)}
	raw, err := d.DialContext(ctx, "tcp4", protocol.Endpoint(ip, protocol.ControlPort))
	if err != nil {
		return err
	}
	conn := raw.(*tls.Conn)
	defer conn.Close()
	state := conn.ConnectionState()
	exporter, err := state.ExportKeyingMaterial("woscap pairing v1", nil, 32)
	if err != nil {
		return err
	}
	session := make([]byte, 16)
	_, _ = rand.Read(session)
	ad, _ := json.Marshal(protocol.Peer{Name: "attacker", Key: id.Public()})
	init, hello, err := cpace.NewInitiator(cpace.Config{PRS: []byte(guess),
		CI: append([]byte("woscap/playback/1\x00"), exporter...), SID: session, AD: ad})
	if err != nil {
		return err
	}
	if err := protocol.SendJSON(conn, protocol.Request{Op: "pair", Session: session, Message: hello}); err != nil {
		return err
	}
	reply, err := protocol.ReadResponse(conn)
	if err != nil {
		return err
	}
	if _, _, err := init.Finish(reply.Message); err != nil {
		return err
	}
	return errors.New("guess accepted (unexpected)")
}

// FINDING: any LAN host can burn the five pairing attempts the moment the TV
// opens its pairing window, so the legitimate user cannot pair (DoS).
func TestSecPairingAttemptExhaustion(t *testing.T) {
	const ip = "127.0.0.1"
	tv := startTestTV(t, ip)
	phrase := openPairing(t, tv)
	ctx := context.Background()
	attacker := attackerIdentity(t)
	for i := 0; i < pairingAttempts; i++ {
		_ = guessPairing(ctx, attacker, ip, "wrong guess here")
	}
	if err := cli.PairTV(ctx, ip, phrase); err != nil {
		t.Fatal("PATCHED: legitimate pairing should survive one attacker address:", err)
	}
}

// FINDING: 16 idle unauthenticated TCP connections occupy every control slot
// for up to controlWait (12 s); a paired desktop is refused meanwhile.
func TestSecControlSlotExhaustion(t *testing.T) {
	const ip = "127.0.0.1"
	tv := startTestTV(t, ip)
	phrase := openPairing(t, tv)
	ctx := context.Background()
	if err := cli.PairTV(ctx, ip, phrase); err != nil {
		t.Fatal(err)
	}
	if err := cli.RequestTV(ctx, ip, []string{"status"}); err != nil {
		t.Fatal("baseline status failed:", err)
	}
	var idle []net.Conn
	for i := 0; i < 16; i++ {
		c, err := (&net.Dialer{LocalAddr: &net.TCPAddr{IP: net.ParseIP("127.0.0.2")}}).Dial("tcp4", protocol.Endpoint(ip, protocol.ControlPort))
		if err != nil {
			t.Fatal(err)
		}
		idle = append(idle, c)
	}
	defer func() {
		for _, c := range idle {
			c.Close()
		}
	}()
	time.Sleep(200 * time.Millisecond)
	if err := cli.RequestTV(ctx, ip, []string{"status"}); err != nil {
		t.Fatal("PATCHED: paired status should succeed despite one address holding sockets:", err)
	}
}

// An unpaired key that completes TLS is refused for every privileged op.
func TestSecUnpairedKeyRejected(t *testing.T) {
	const ip = "127.0.0.1"
	startTestTV(t, ip)
	attacker := attackerIdentity(t)
	for _, op := range []protocol.Request{{Op: "status"}, {Op: "set-hdmi", Input: 2}, {Op: "panel"}, {Op: "logs"},
		{Op: "start", Codec: "mjpeg", Quality: 50, Bitrate: 20, Session: make([]byte, 16)}, {Op: "stop"}, {Op: "forget"}} {
		conn, err := cli.Dial(context.Background(), attacker, ip, nil)
		if err != nil {
			t.Fatal(err)
		}
		if err := protocol.SendJSON(conn, op); err != nil {
			t.Fatal(err)
		}
		_, err = protocol.ReadResponse(conn)
		conn.Close()
		if err == nil || !strings.Contains(err.Error(), "not paired") {
			t.Fatalf("%s: expected 'not paired', got %v", op.Op, err)
		}
	}
}

// A TLS-terminating man in the middle relays the CPace messages between a
// victim desktop and the real TV. Channel binding (TLS exporter in CI) makes
// it fail on both ends; it only costs the TV one attempt.
func TestSecPairingMITMFails(t *testing.T) {
	const tvIP, mitmIP = "127.0.0.1", "127.0.0.2"
	if l, err := net.Listen("tcp4", protocol.Endpoint(mitmIP, "0")); err != nil {
		t.Skip("127.0.0.2 not usable:", err)
	} else {
		l.Close()
	}
	tv := startTestTV(t, tvIP)
	phrase := openPairing(t, tv)
	mitmID := attackerIdentity(t)
	lis, err := tls.Listen("tcp4", protocol.Endpoint(mitmIP, protocol.ControlPort), protocol.TLSConfig(mitmID, protocol.ControlALPN, true, nil))
	if err != nil {
		t.Fatal(err)
	}
	defer lis.Close()
	go func() {
		victim, err := lis.Accept()
		if err != nil {
			return
		}
		defer victim.Close()
		upstream, err := cli.Dial(context.Background(), mitmID, tvIP, nil)
		if err != nil {
			return
		}
		defer upstream.Close()
		// Relay framed messages both ways at the application layer.
		go io.Copy(upstream, victim)
		io.Copy(victim, upstream)
	}()
	err = cli.PairTV(context.Background(), mitmIP, phrase)
	if err == nil {
		t.Fatal("MITM pairing succeeded: channel binding is broken")
	}
	computers := tv.local("computers", nil)
	if string(computers.Data) != "{}" {
		t.Fatalf("TV recorded a peer through the MITM: %s", computers.Data)
	}
	t.Logf("VERIFIED: MITM relay rejected (%v); TV peers=%s", err, computers.Data)
}

// The media listener only completes QUIC with the pinned requester key.
func TestSecMediaPinning(t *testing.T) {
	tvID, owner, other := attackerIdentity(t), attackerIdentity(t), attackerIdentity(t)
	ln, err := quic.ListenAddr("127.0.0.1:0", protocol.TLSConfig(tvID, protocol.MediaALPN, true, owner.Public()), protocol.QUICConfig())
	if err != nil {
		t.Fatal(err)
	}
	defer ln.Close()
	addr := ln.Addr().String()
	accepted := make(chan struct{}, 4)
	go func() {
		for {
			c, err := ln.Accept(context.Background())
			if err != nil {
				return
			}
			_ = c
			accepted <- struct{}{}
		}
	}()
	ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
	defer cancel()
	// TLS 1.3: the client finishes before the server checks its certificate, so
	// DialAddr can succeed; the server must then close it and never Accept it.
	if c, err := quic.DialAddr(ctx, addr, protocol.TLSConfig(other, protocol.MediaALPN, false, tvID.Public()), protocol.QUICConfig()); err == nil {
		select {
		case <-c.Context().Done():
			t.Logf("non-owner connection closed by TV: %v", context.Cause(c.Context()))
		case <-time.After(2 * time.Second):
			t.Fatal("non-owner connection stayed open")
		}
	}
	select {
	case <-accepted:
		t.Fatal("worker accepted a non-owner key")
	case <-time.After(300 * time.Millisecond):
	}
	if _, err := quic.DialAddr(ctx, addr, protocol.TLSConfig(owner, protocol.MediaALPN, false, other.Public()), protocol.QUICConfig()); err == nil {
		t.Fatal("client accepted a TV key it did not pin")
	}
	c, err := quic.DialAddr(ctx, addr, protocol.TLSConfig(owner, protocol.MediaALPN, false, tvID.Public()), protocol.QUICConfig())
	if err != nil {
		t.Fatal("owner rejected:", err)
	}
	c.CloseWithError(0, "")
}
