package main

import (
	"bytes"
	"context"
	"crypto/ed25519"
	"encoding/binary"
	"encoding/hex"
	"errors"
	"fmt"
	"log"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"syscall"
	"time"

	"github.com/quic-go/quic-go"
	"golang.org/x/sys/unix"
)

const (
	mediaIdle         = 30 * time.Second
	maxMediaPacket    = 4096
	chunkBytes        = 1100
	mediaHeader       = 7
	captureClockTrack = 4
)

type workerConfig struct {
	Request request
	Peer    string
	// Set when a browser plays the stream over WebTransport.
	Browser *browserMedia `json:",omitempty"`
}

const x2641440p = "h264-software-1440p"
const mjpeg1440p = "mjpeg-1440p"

// Experimental: tools/diagnostics/pyrowave-hybrid/live.c.
const (
	wavelet      = "wavelet-60"
	wavelet1440p = "wavelet-1440p"
)

var jpegMode = map[string]string{
	"mjpeg": "0", "mjpeg-adaptive": "2", "mjpeg-optimized": "1", "mjpeg-tiles": "3",
	"mjpeg-tiles-adaptive": "4", "htj2k": "5",
	mjpeg1440p: "2",
}

func scaledCapture(codec string) bool {
	return codec == x2641440p || codec == mjpeg1440p || codec == wavelet1440p
}

func senderFilename(codec string) string {
	switch codec {
	case "h264-gpu-60":
		return "gpu-shared"
	case "h264-software", "h264-software-60":
		return "x264-shared"
	case x2641440p:
		return "x264-1440p"
	case mjpeg1440p:
		return "jpeg-1440p"
	case wavelet:
		return "pyro-shared"
	case wavelet1440p:
		return "pyro-1440p"
	case "htj2k":
		return "htj2k-shared"
	default:
		if _, ok := jpegMode[codec]; ok {
			return "jpeg-shared"
		}
		return ""
	}
}

func senderEnv(req request) []string {
	env := []string{"WOSCAP_PACE_MBPS=82"}
	if req.X264Direct || req.Codec == x2641440p {
		env = append(env, "X264_DIRECT=1")
	}
	if req.TileMotion {
		env = append(env, "JPEG_TILE_MOTION=1")
	}
	// Older gpu-shared binaries ignore the capability and send whole pictures.
	if req.Codec == "h264-gpu-60" {
		env = append(env, "H264_GPU_SLICES="+strconv.FormatBool(req.GPUSlices))
	}
	return env
}

func senderArgs(req request, ring string, port int) ([]string, error) {
	if err := validateCaptureSource(req); err != nil {
		return nil, err
	}
	if req.Input < 0 || req.Input > 4 || req.Quality < 1 || req.Quality > 100 ||
		req.Bitrate < 1 || req.Bitrate > 100 || senderFilename(req.Codec) == "" {
		return nil, errors.New("unsupported format or stream settings")
	}
	if req.Transport != "" && req.Transport != "frames" && req.Transport != "mpegts" {
		return nil, errors.New("unsupported media transport")
	}
	if req.Transport == "mpegts" && (req.X264Direct || (req.Codec != "h264-software" && req.Codec != "h264-software-60")) {
		return nil, errors.New("MPEG-TS requires the FFmpeg x264 sender")
	}
	bitrate := strconv.Itoa(req.Bitrate)
	if mode, ok := jpegMode[req.Codec]; ok {
		budget := "60"
		fps := "60"
		if req.Codec == mjpeg1440p {
			fps = "30"
		}
		if req.Codec == "htj2k" {
			if req.Bitrate > 60 {
				return nil, errors.New("HTJ2K supports up to 60 Mbps")
			}
			budget = bitrate
		}
		audio := "0"
		if req.Audio {
			audio = "1"
		}
		return []string{ring, "127.0.0.1", strconv.Itoa(port), strconv.Itoa(req.Quality), mode, "0", fps, budget, "86400", audio}, nil
	}
	fps, threads, params := "60", "4", "cabac=0:nf=1:merange=4:intra-refresh=1:keyint=60:vbv-bufsize="+strconv.Itoa(req.Bitrate*1000/30)
	if req.Codec == x2641440p {
		fps = "30"
		params = "deblock=1:cabac=1:keyint=30:vbv-bufsize=" + strconv.Itoa(req.Bitrate*1000/15)
	} else if req.Codec == "h264-software" {
		fps = "30"
		params = "deblock=1:cabac=1:intra-refresh=1:keyint=30:vbv-bufsize=" + strconv.Itoa(req.Bitrate*1000/15)
	} else if req.Codec == wavelet {
		params = ""
	} else if req.Codec == wavelet1440p {
		fps = "30"
		params = ""
	} else if req.Codec == "h264-gpu-60" {
		threads = "3" // leaves a core for capture, sending and the relay
		params = "half=0:qp=14"
		if req.GPUOptions != "" {
			for _, option := range strings.Split(req.GPUOptions, ":") {
				key, raw, _ := strings.Cut(option, "=")
				value, err := strconv.Atoi(raw)
				if err != nil || !(key == "half" && value >= 0 && value <= 1 ||
					key == "refresh" && value >= 0 && value <= 2 || key == "qp" && value >= 12 && value <= 42 ||
					key == "latency" && value >= 0 && value <= 100 ||
					key == "direct" && option == "direct=1") {
					return nil, errors.New("invalid GPU sender option")
				}
			}
			params = req.GPUOptions
		}
	}
	destination := "frames://" + endpoint("127.0.0.1", strconv.Itoa(port))
	if req.Transport == "mpegts" {
		destination = "udp://" + endpoint("127.0.0.1", strconv.Itoa(port)) + "?pkt_size=1316"
	}
	return []string{ring, destination, fps, bitrate, threads, "ultrafast", "zerolatency", "86400", params}, nil
}

func quicConfig() *quic.Config {
	// The worker paces video itself (WOSCAP_PACE_MBPS), so quic-go's
	// congestion window and pacer only delay pictures. This option comes
	// from our quic-go patch (third_party/quic-go.md).
	return &quic.Config{EnableDatagrams: true, MaxIdleTimeout: mediaIdle, KeepAlivePeriod: 5 * time.Second, MaxIncomingStreams: 1,
		DisableCongestionControl: true}
}

func listenRelay() (*net.UDPConn, *net.UDPConn, error) {
	for tries := 0; tries < 8; tries++ {
		video, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
		if err != nil {
			return nil, nil, err
		}
		port := video.LocalAddr().(*net.UDPAddr).Port
		if port < 65535 {
			audio, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1), Port: port + 1})
			if err == nil {
				return video, audio, nil
			}
		}
		video.Close()
	}
	return nil, nil, errors.New("could not reserve local media ports")
}

func startChild(ctx context.Context, path string, args ...string) (<-chan error, error) {
	return startChildWithEnv(ctx, path, nil, nil, nil, args...)
}

func startChildWithEnv(ctx context.Context, path string, env []string, files []*os.File, input *os.File, args ...string) (<-chan error, error) {
	cmd := exec.Command(path, args...)
	if input != nil {
		cmd.Stdin = input
	}
	cmd.ExtraFiles = files
	if len(env) > 0 {
		cmd.Env = append(os.Environ(), env...)
	}
	cmd.SysProcAttr = &syscall.SysProcAttr{Pdeathsig: syscall.SIGTERM}
	cmd.Stderr, cmd.Stdout = os.Stderr, os.Stderr
	if err := cmd.Start(); err != nil {
		return nil, err
	}
	done := make(chan error, 1)
	exited := make(chan struct{})
	go func() { done <- cmd.Wait(); close(done); close(exited) }()
	go func() {
		select {
		case <-ctx.Done():
			_ = cmd.Process.Signal(syscall.SIGTERM)
			select {
			case <-exited:
			case <-time.After(3 * time.Second):
				_ = cmd.Process.Kill()
			}
		case <-exited:
		}
	}()
	return done, nil
}

func processStart(pid string) (string, error) {
	if n, err := strconv.Atoi(pid); err != nil || n < 1 {
		return "", errors.New("invalid capture lock owner")
	}
	stat, err := os.ReadFile(filepath.Join("/proc", pid, "stat"))
	if err != nil {
		return "", err
	}
	end := bytes.LastIndexByte(stat, ')')
	if end < 0 {
		return "", errors.New("invalid process stat")
	}
	fields := strings.Fields(string(stat[end+1:]))
	if len(fields) < 20 {
		return "", errors.New("invalid process stat")
	}
	return fields[19], nil
}

func clearStaleCaptureLock(path string) {
	ownerPath := filepath.Join(path, "owner")
	owner, err := os.ReadFile(ownerPath)
	if err != nil {
		return
	}
	fields := strings.Fields(string(owner))
	if len(fields) != 2 {
		return
	}
	start, err := processStart(fields[0])
	if !os.IsNotExist(err) && (err != nil || start == fields[1]) {
		return
	}
	// Match the legacy runner's owner and start-time check. An ownerless
	// directory may be in the process of being acquired, so leave it alone.
	current, err := os.ReadFile(ownerPath)
	if err != nil || string(current) != string(owner) {
		return
	}
	_ = os.Remove(ownerPath)
	_ = os.Remove(filepath.Join(path, "stage"))
	_ = os.Remove(path)
}

func acquireCapture(ctx context.Context) (func(), error) {
	const path = "/var/lib/webosbrew/woscap/.capture-test.lock"
	if err := os.MkdirAll(filepath.Dir(path), 0700); err != nil {
		return nil, err
	}
	for attempt := 0; ; attempt++ {
		err := os.Mkdir(path, 0700)
		if err == nil {
			break
		}
		if !os.IsExist(err) {
			return nil, err
		}
		if attempt == 12 {
			return nil, errors.New("capture lock is held")
		}
		clearStaleCaptureLock(path)
		select {
		case <-ctx.Done():
			return nil, ctx.Err()
		case <-time.After(250 * time.Millisecond):
		}
	}
	cleanup := func() { _ = os.Remove(filepath.Join(path, "owner")); _ = os.Remove(path) }
	pid := strconv.Itoa(os.Getpid())
	start, err := processStart(pid)
	if err == nil {
		err = os.WriteFile(filepath.Join(path, "owner"), []byte(pid+" "+start+"\n"), 0600)
	}
	if err != nil {
		cleanup()
		return nil, err
	}
	if _, err := os.Stat("/var/lib/webosbrew/woscap/.capture-recovery.lock"); !os.IsNotExist(err) {
		cleanup()
		return nil, errors.New("capture recovery is active")
	}
	if err := ctx.Err(); err != nil {
		cleanup()
		return nil, err
	}
	return cleanup, nil
}

// mediaConn carries media datagrams to one client: a QUIC connection for
// native clients, a WebTransport session for browsers.
type mediaConn interface {
	SendDatagram([]byte) error
	ReceiveDatagram(context.Context) ([]byte, error)
}

func runWorker(ctx context.Context, dir, assets string) (result error) {
	var config workerConfig
	if err := readJSON(os.Stdin, &config); err != nil {
		return err
	}
	if err := validateStreamRequest(config.Request); err != nil {
		return err
	}
	if config.Browser != nil {
		return runBrowserWorker(ctx, dir, assets, config)
	}
	key, err := hex.DecodeString(config.Peer)
	if err != nil || len(key) != ed25519.PublicKeySize {
		return errors.New("invalid streaming identity")
	}
	id, err := loadIdentity(dir)
	if err != nil {
		return err
	}
	listener, err := quic.ListenAddr("0.0.0.0:0", tlsConfig(id, mediaALPN, true, key), quicConfig())
	if err != nil {
		return err
	}
	defer listener.Close()
	if err := sendJSON(os.Stdout, response{Port: listener.Addr().(*net.UDPAddr).Port}); err != nil {
		return err
	}
	wait, stopWait := context.WithTimeout(ctx, 10*time.Second)
	conn, err := listener.Accept(wait)
	stopWait()
	if err != nil {
		return err
	}
	defer func() {
		if result != nil && ctx.Err() == nil && !errors.Is(result, context.Canceled) {
			_ = conn.CloseWithError(1, result.Error())
		} else {
			_ = conn.CloseWithError(0, "stream stopped")
		}
	}()
	if !conn.ConnectionState().SupportsDatagrams.Local || !conn.ConnectionState().SupportsDatagrams.Remote {
		return errors.New("peer did not negotiate encrypted media datagrams")
	}
	captureCtx, stopCapture := context.WithCancel(ctx)
	defer stopCapture()
	go func() {
		select {
		case <-conn.Context().Done():
			stopCapture()
		case <-captureCtx.Done():
		}
	}()
	return capture(captureCtx, conn, config, assets)
}

const hdmiProgressTrack = 3

func waitForHDMI(ctx context.Context, conn mediaConn) error {
	const signalWait = 5 * time.Second
	deadline := time.Now().Add(signalWait)
	for {
		port, err := currentHDMI(ctx)
		if err != nil {
			return err
		}
		ready, err := hdmiSignal(ctx, port)
		if err != nil {
			return err
		}
		if ready {
			_ = conn.SendDatagram([]byte{hdmiProgressTrack, 0})
			return nil
		}
		if time.Now().After(deadline) {
			return fmt.Errorf("No signal on HDMI %d. Wake the HDMI source and try again.", port)
		}
		_ = conn.SendDatagram([]byte{hdmiProgressTrack, byte(port)})
		select {
		case <-ctx.Done():
			return ctx.Err()
		case <-time.After(500 * time.Millisecond):
		}
	}
}

func capture(ctx context.Context, conn mediaConn, config workerConfig, assets string) error {
	release, err := acquireCapture(ctx)
	if err != nil {
		return err
	}
	defer release()
	useUI := config.Request.Source == "ui" || config.Request.Source == "auto"
	if !useUI {
		if err := waitForHDMI(ctx, conn); err != nil {
			return err
		}
	}
	dir, err := os.MkdirTemp("", "woscap-ring-")
	if err != nil {
		return err
	}
	defer os.RemoveAll(dir)
	ring := filepath.Join(dir, "capture")
	if err := os.WriteFile(ring, nil, 0600); err != nil {
		return err
	}
	video, audio, err := listenRelay()
	if err != nil {
		return err
	}
	defer video.Close()
	defer audio.Close()
	// A scene cut can be over 700 KB. Dropping any of it corrupts later pictures,
	// so go past the TV's 512 KB limit, which root may do.
	enlargeReceiveBuffer(video, 4<<20)
	defer logDrops(video)
	port := video.LocalAddr().(*net.UDPAddr).Port
	args, err := senderArgs(config.Request, ring, port)
	if err != nil {
		return err
	}
	senderBinary := filepath.Join(assets, senderFilename(config.Request.Codec))
	var senderFiles, captureFiles []*os.File
	if config.Request.Codec == "h264-gpu-60" && strings.Contains(":"+config.Request.GPUOptions+":", ":direct=1:") {
		pair, err := syscall.Socketpair(syscall.AF_UNIX, syscall.SOCK_SEQPACKET|syscall.SOCK_CLOEXEC, 0)
		if err != nil {
			return fmt.Errorf("Could not open GPU input channel: %w", err)
		}
		senderFiles = []*os.File{os.NewFile(uintptr(pair[0]), "gpu-sender")}
		captureFiles = []*os.File{os.NewFile(uintptr(pair[1]), "gpu-capture")}
		defer senderFiles[0].Close()
		defer captureFiles[0].Close()
	}
	children, cancel := context.WithCancel(ctx)
	var processes []<-chan error
	defer func() {
		cancel()
		for _, done := range processes {
			select {
			case <-done:
			case <-time.After(4 * time.Second):
			}
		}
	}()
	env := senderEnv(config.Request)
	env = append(env, "WOSCAP_CAPTURE_TIMING="+strconv.FormatBool(config.Request.CaptureTiming))
	sender, err := startChildWithEnv(children, senderBinary, env, senderFiles, nil, args...)
	if len(senderFiles) != 0 {
		_ = senderFiles[0].Close()
	}
	if err != nil {
		return err
	}
	processes = append(processes, sender)
	if config.Request.Audio && jpegMode[config.Request.Codec] == "" {
		pcm, err := startChild(children, filepath.Join(assets, "pcm-sender"), "127.0.0.1", strconv.Itoa(port+1))
		if err != nil {
			return err
		}
		processes = append(processes, pcm)
	}
	// The sender creates the shared ring before the capture service opens it.
	ready := time.NewTicker(25 * time.Millisecond)
	defer ready.Stop()
	deadline := time.NewTimer(4 * time.Second)
	defer deadline.Stop()
waiting:
	for {
		select {
		case <-ctx.Done():
			return ctx.Err()
		case <-sender:
			return errors.New("sender exited before capture was ready")
		case <-deadline.C:
			return errors.New("sender did not initialize capture")
		case <-ready.C:
			if info, err := os.Stat(ring); err == nil && info.Size() > 0 && info.Mode().Perm()&0022 == 0022 {
				break waiting
			}
		}
	}
	fps := 60
	if codec := config.Request.Codec; codec == "h264-software" || scaledCapture(codec) {
		fps = 30
	}
	captureBinary := os.Getenv("WOSCAP_CAPTURE_EXECUTABLE")
	if captureBinary == "" {
		captureBinary = filepath.Join(assets, "woscapd")
	}
	captureArgs := []string{ring, strconv.Itoa(fps)}
	if scaledCapture(config.Request.Codec) {
		captureArgs = append(captureArgs, "1440p", filepath.Join(filepath.Dir(captureBinary), "capture-1440p.so"))
	}
	if len(captureFiles) != 0 {
		captureArgs = append(captureArgs, "direct")
	}
	videoSource := make(chan *net.UDPAddr, 1)
	go relayMedia(video, conn, 0, videoSource)
	go relayMedia(audio, conn, 1, nil)
	go relayFeedback(ctx, conn, video, videoSource, config.Request.CaptureTiming)
	if useUI {
		return runCaptureSources(children, sender, config.Request.Source, captureBinary, captureArgs, dir)
	}
	captureProcess, err := startChildWithEnv(children, captureBinary, nil, captureFiles, nil, captureArgs...)
	if len(captureFiles) != 0 {
		_ = captureFiles[0].Close()
	}
	if err != nil {
		return err
	}
	processes = append(processes, captureProcess)
	select {
	case <-ctx.Done():
		return ctx.Err()
	case err := <-captureProcess:
		if err != nil {
			var exit *exec.ExitError
			if errors.As(err, &exit) && exit.ExitCode() == 3 {
				return errors.New("Could not configure HDMI capture.")
			}
			return fmt.Errorf("HDMI capture exited: %w", err)
		}
		return nil
	case err := <-sender:
		if err != nil {
			return fmt.Errorf("sender exited: %w", err)
		}
		return nil
	}
}

func enlargeReceiveBuffer(udp *net.UDPConn, size int) {
	_ = udp.SetReadBuffer(size)
	if raw, err := udp.SyscallConn(); err == nil {
		_ = raw.Control(func(fd uintptr) {
			_ = syscall.SetsockoptInt(int(fd), syscall.SOL_SOCKET, syscall.SO_RCVBUFFORCE, size)
		})
	}
}

// receiveDrops returns how many packets Linux discarded because the relay fell behind.
func receiveDrops(udp *net.UDPConn) (string, error) {
	table, err := os.ReadFile("/proc/net/udp")
	if err != nil {
		return "", err
	}
	port := fmt.Sprintf(":%04X", udp.LocalAddr().(*net.UDPAddr).Port)
	for _, line := range strings.Split(string(table), "\n") {
		fields := strings.Fields(line)
		if len(fields) > 12 && strings.HasSuffix(fields[1], port) {
			return fields[len(fields)-1], nil
		}
	}
	return "", errors.New("relay socket not found")
}

func logDrops(udp *net.UDPConn) {
	if drops, err := receiveDrops(udp); err == nil {
		log.Printf("Video relay: packets dropped before encryption: %s", drops)
	}
}

func relayMedia(udp *net.UDPConn, conn mediaConn, track byte, firstSource chan<- *net.UDPAddr) {
	var sequence uint32
	var source *net.UDPAddr
	packet := make([]byte, maxMediaPacket+1)
	for {
		n, src, err := udp.ReadFromUDP(packet)
		if err != nil {
			return
		}
		if n == 0 || n > maxMediaPacket {
			continue
		}
		// Only the first local sender (the child we started) may feed this
		// track; other TV processes cannot inject into the encrypted stream.
		if source == nil {
			source = src
			if firstSource != nil {
				firstSource <- src
				firstSource = nil
			}
		} else if !src.IP.Equal(source.IP) || src.Port != source.Port {
			continue
		}
		sequence++
		// Use one datagram when the path MTU permits, split only as needed.
		header := binary.BigEndian.AppendUint32([]byte{track}, sequence)
		datagram := append(append(header, 0, 1), packet[:n]...)
		err = conn.SendDatagram(datagram)
		var sizeError *quic.DatagramTooLargeError
		if !errors.As(err, &sizeError) {
			if err != nil {
				return
			}
			continue
		}
		count := (n + chunkBytes - 1) / chunkBytes
		for i := 0; i < count; i++ {
			datagram := append(append(append([]byte{}, header...), byte(i), byte(count)), packet[i*chunkBytes:min((i+1)*chunkBytes, n)]...)
			if err := conn.SendDatagram(datagram); err != nil {
				log.Print("media datagram: ", err)
				return
			}
		}
	}
}

func relayFeedback(ctx context.Context, conn mediaConn, udp *net.UDPConn, source <-chan *net.UDPAddr, captureTiming bool) {
	var destination *net.UDPAddr
	var lastProbe time.Time
	for {
		packet, err := conn.ReceiveDatagram(ctx)
		if err != nil {
			return
		}
		select {
		case destination = <-source:
		default:
		}
		if destination != nil && len(packet) == 5 && packet[0] == 2 {
			_, _ = udp.WriteToUDP(packet[1:], destination)
		}
		if captureTiming && len(packet) == 5 && packet[0] == captureClockTrack && time.Since(lastProbe) >= 250*time.Millisecond {
			lastProbe = time.Now()
			// The ring timestamps use the TV's CLOCK_MONOTONIC, independent
			// of time of day and shared with the native capture process.
			var stamp unix.Timespec
			if unix.ClockGettime(unix.CLOCK_MONOTONIC, &stamp) == nil {
				var reply [13]byte
				copy(reply[:5], packet)
				binary.BigEndian.PutUint64(reply[5:], uint64(stamp.Nano()/1000))
				_ = conn.SendDatagram(reply[:])
			}
		}
	}
}
