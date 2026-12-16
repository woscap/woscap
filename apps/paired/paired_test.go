package main

import (
	"bytes"
	"context"
	"encoding/binary"
	"encoding/json"
	"net"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/quic-go/quic-go"
)

func TestPairAndControl(t *testing.T) {
	t.Setenv("XDG_CONFIG_HOME", t.TempDir())
	// Keep the Unix-domain socket path below the Linux limit.
	dir, err := os.MkdirTemp("", "tv-test-")
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { os.RemoveAll(dir) })
	ctx, cancel := context.WithCancel(context.Background())
	done := make(chan error, 1)
	const ip = "127.0.0.1"
	serveAddr := endpoint(ip, controlPort)
	go func() { done <- runServer(ctx, dir, dir, serveAddr) }()
	t.Cleanup(func() {
		cancel()
		if err := <-done; err != nil {
			t.Error(err)
		}
	})
	socket := filepath.Join(dir, "control.sock")
	local := func(operation string, message []byte) response {
		t.Helper()
		var conn net.Conn
		var err error
		for i := 0; i < 50; i++ {
			conn, err = net.Dial("unix", socket)
			if err == nil {
				break
			}
			time.Sleep(20 * time.Millisecond)
		}
		if err != nil {
			t.Fatal(err)
		}
		defer conn.Close()
		if err = sendJSON(conn, request{Op: operation, Message: message}); err != nil {
			t.Fatal(err)
		}
		reply, err := readResponse(conn)
		if err != nil {
			t.Fatal(err)
		}
		return reply
	}
	words := func(operation string) string {
		t.Helper()
		reply := local(operation, nil)
		var data struct {
			Words string `json:"words"`
		}
		if err := json.Unmarshal(reply.Data, &data); err != nil || len(strings.Fields(data.Words)) != 3 {
			t.Fatalf("invalid pairing words: %v", err)
		}
		return data.Words
	}
	phrase := words("pair")
	if err := pairTV(ctx, ip, "wrong words here"); err == nil {
		t.Fatal("wrong words paired")
	}
	if err := pairTV(ctx, ip, strings.ToUpper(strings.ReplaceAll(phrase, " ", "-"))); err != nil {
		t.Fatal(err)
	}
	if err := pairTV(ctx, ip, phrase); err == nil {
		t.Fatal("used phrase paired twice")
	}
	if err := requestTV(ctx, ip, []string{"status"}); err != nil {
		t.Fatal(err)
	}
	mockHDMILuna(t)
	t.Setenv("FOREGROUND_APP", "com.webos.app.hdmi2")
	if err := requestTV(ctx, ip, []string{"--hdmi-status"}); err != nil {
		t.Fatal(err)
	}
	if err := requestTV(ctx, ip, []string{"--set-hdmi", "2"}); err != nil {
		t.Fatal(err)
	}

	clientDir, err := clientDirectory()
	if err != nil {
		t.Fatal(err)
	}
	id, err := loadIdentity(clientDir)
	if err != nil {
		t.Fatal(err)
	}
	tv, err := loadTV(clientDir, ip)
	if err != nil {
		t.Fatal(err)
	}
	for _, operation := range []string{"deploy", "rollback"} {
		conn, _, err := connectTV(ctx, id, tv)
		if err != nil {
			t.Fatal(err)
		}
		if err := sendJSON(conn, request{Op: operation, Codec: "mjpeg"}); err != nil {
			conn.Close()
			t.Fatal(err)
		}
		_, err = readResponse(conn)
		conn.Close()
		if err == nil || err.Error() != "unknown woscap operation" {
			t.Fatalf("%s was not rejected as an unsupported operation: %v", operation, err)
		}
	}
	conn, _, err := connectTV(ctx, id, tv)
	if err != nil {
		t.Fatal(err)
	}
	if err := sendJSON(conn, request{Op: "start", Codec: "mjpeg", Input: 2, Session: make([]byte, 16)}); err != nil {
		conn.Close()
		t.Fatal(err)
	}
	_, err = readResponse(conn)
	conn.Close()
	if err == nil || !strings.Contains(err.Error(), "Select the HDMI input on the TV") {
		t.Fatalf("playback accepted an input switch: %v", err)
	}
	local("forget", []byte(fingerprint(id.public())))
	if err := requestTV(ctx, ip, []string{"status"}); err == nil {
		t.Fatal("forgotten identity still authorized")
	}
	if err := requestTV(ctx, ip, []string{"--set-hdmi", "2"}); err == nil || err.Error() != "computer is not paired" {
		t.Fatalf("forgotten identity could switch HDMI: %v", err)
	}
}

func mockHDMILuna(t *testing.T) {
	t.Helper()
	dir := t.TempDir()
	script := `#!/bin/sh
case "$5" in
  */getForegroundAppInfo) printf '{"returnValue":true,"appId":"%s"}' "$FOREGROUND_APP" ;;
  */getAllInputStatus) printf '{"returnValue":true,"devices":[{"port":1},{"port":2,"label":"Switch 2","hdmiSignalExist":false},{"port":3,"hdmiSignalExist":true}]}' ;;
  */launch)
    [ "$6" = '{"id":"com.webos.app.hdmi2"}' ] || exit 1
    printf '{"returnValue":true}' ;;
  *) exit 1 ;;
esac
`
	if err := os.WriteFile(filepath.Join(dir, "luna-send"), []byte(script), 0700); err != nil {
		t.Fatal(err)
	}
	t.Setenv("PATH", dir)
}

func TestCurrentHDMI(t *testing.T) {
	mockHDMILuna(t)
	t.Setenv("FOREGROUND_APP", "com.webos.app.home")
	if _, err := currentHDMI(context.Background()); err == nil || err.Error() != hdmiUnavailable {
		t.Fatalf("expected the Home screen to require HDMI: %v", err)
	}
	data, err := hdmiStatus(context.Background())
	var snapshot hdmiSnapshot
	if err != nil || json.Unmarshal(data, &snapshot) != nil || snapshot.Current != 0 ||
		len(snapshot.Devices) != 3 || snapshot.Devices[1].Label != "Switch 2" {
		t.Fatalf("unexpected HDMI snapshot on Home: %s (%v)", data, err)
	}
	t.Setenv("FOREGROUND_APP", "com.webos.app.hdmi2")
	if err := switchHDMI(context.Background(), 2); err != nil {
		t.Fatalf("expected the HDMI switch to succeed: %v", err)
	}
	if err := switchHDMI(context.Background(), 5); err == nil || err.Error() != "Select HDMI 1 through HDMI 4." {
		t.Fatalf("expected an out-of-range port to be rejected: %v", err)
	}
	if port, err := currentHDMI(context.Background()); err != nil || port != 2 {
		t.Fatalf("expected the current HDMI port: %d, %v", port, err)
	}
	for port, want := range map[int]bool{1: true, 2: false, 3: true} {
		if signal, err := hdmiSignal(context.Background(), port); err != nil || signal != want {
			t.Errorf("HDMI %d signal = %v, want %v (error %v)", port, signal, want, err)
		}
	}
}

func TestDiscoveryDisplayName(t *testing.T) {
	for _, tc := range []struct{ instance, want string }{
		{`woscap\ 013b6934`, "woscap 013b6934"},
		{`Salle\032Cin\195\169ma\.\032TV\\2`, `Salle Cinéma. TV\2`},
		{`Living\009Room\010TV\027`, "Living Room TV"},
		{``, "woscap"},
		{`unexpected.multiple.labels`, "woscap"},
	} {
		if got := discoveryDisplayName(tc.instance); got != tc.want {
			t.Errorf("discoveryDisplayName(%q) = %q, want %q", tc.instance, got, tc.want)
		}
	}
}

func TestEncryptedMediaRelay(t *testing.T) {
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	sender, err := loadIdentity(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	receiver, err := loadIdentity(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	listener, err := quic.ListenAddr("127.0.0.1:0", tlsConfig(sender, mediaALPN, true, receiver.public()), quicConfig())
	if err != nil {
		t.Fatal(err)
	}
	defer listener.Close()
	client, err := quic.DialAddr(ctx, listener.Addr().String(), tlsConfig(receiver, mediaALPN, false, sender.public()), quicConfig())
	if err != nil {
		t.Fatal(err)
	}
	defer client.CloseWithError(0, "test complete")
	server, err := listener.Accept(ctx)
	if err != nil {
		t.Fatal(err)
	}
	defer server.CloseWithError(0, "test complete")
	udp, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		t.Fatal(err)
	}
	defer udp.Close()
	go relayMedia(udp, server, 0, nil)
	local, err := net.DialUDP("udp4", nil, udp.LocalAddr().(*net.UDPAddr))
	if err != nil {
		t.Fatal(err)
	}
	defer local.Close()
	var pending reassembly
	for _, size := range []int{188, 1212, 1316, 4096} {
		want := bytes.Repeat([]byte{byte(size)}, size)
		if _, err := local.Write(want); err != nil {
			t.Fatal(err)
		}
		for {
			datagram, err := client.ReceiveDatagram(ctx)
			if err != nil {
				t.Fatalf("media %d: %v", size, err)
			}
			if len(datagram) < mediaHeader || datagram[0] != 0 {
				t.Fatal("invalid media header")
			}
			got := pending.accept(binary.BigEndian.Uint32(datagram[1:5]), int(datagram[5]), int(datagram[6]), datagram[7:])
			if got == nil {
				continue
			}
			if !bytes.Equal(got, want) {
				t.Fatalf("wrong media packet at size %d", size)
			}
			break
		}
	}
}

func TestWaveletSenderCadence(t *testing.T) {
	for _, codec := range []string{wavelet, wavelet1440p} {
		t.Run(codec, func(t *testing.T) {
			args, err := senderArgs(request{Codec: codec, Quality: 50, Bitrate: 60}, "ring", 5600)
			if err != nil {
				t.Fatal(err)
			}
			if args[2] != "60" || streamFPS(codec) != 60 {
				t.Fatalf("expected 60 fps for sender and capture: %q", args)
			}
			if scaledCapture(codec) != (codec == wavelet1440p) {
				t.Fatal("wrong capture size")
			}
		})
	}
}

func TestGPUSenderDefaults(t *testing.T) {
	req := request{Codec: "h264-gpu-60", Quality: 50, Bitrate: 60}
	args, err := senderArgs(req, "ring", 5600)
	if err != nil {
		t.Fatal(err)
	}
	if args[4] != "3" || args[len(args)-1] != "half=0:qp=14" {
		t.Fatalf("unexpected GPU sender arguments: %q", args)
	}
	req.GPUOptions = "half=0:qp=14:direct=1"
	args, err = senderArgs(req, "ring", 5600)
	if err != nil || args[len(args)-1] != req.GPUOptions {
		t.Fatalf("direct GPU option not propagated: %q, %v", args, err)
	}
	if env := senderEnv(req); env[len(env)-1] != "H264_GPU_SLICES=false" {
		t.Fatal("enabled slices without receiver support")
	}
	req.GPUSlices = true
	if env := senderEnv(req); env[len(env)-1] != "H264_GPU_SLICES=true" {
		t.Fatal("missing negotiated slices")
	}
	req.GPUOptions = "slices=1"
	if _, err := senderArgs(req, "ring", 5600); err == nil {
		t.Fatal("accepted slice framing via encoder options")
	}
	req.GPUOptions = "direct=2"
	if _, err := senderArgs(req, "ring", 5600); err == nil {
		t.Fatal("accepted an invalid direct GPU option")
	}
	req.GPUOptions = "half=0:qp=43"
	if _, err := senderArgs(req, "ring", 5600); err == nil {
		t.Fatal("accepted a QP the sender rejects")
	}
}

func TestReceiveDrops(t *testing.T) {
	video, audio, err := listenRelay()
	if err != nil {
		t.Fatal(err)
	}
	defer video.Close()
	defer audio.Close()
	if drops, err := receiveDrops(video); err != nil || drops != "0" {
		t.Fatalf("drops=%q err=%v", drops, err)
	}
	_ = video.SetReadBuffer(4096)
	for range 100 {
		if _, err := audio.WriteTo(make([]byte, 1200), video.LocalAddr()); err != nil {
			t.Fatal(err)
		}
	}
	if drops, err := receiveDrops(video); err != nil || drops == "0" {
		t.Fatalf("overflow not counted: drops=%q err=%v", drops, err)
	}
}
