package main

import (
	"bufio"
	"bytes"
	"context"
	"crypto/ed25519"
	"crypto/rand"
	"crypto/tls"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"os"
	"path/filepath"
	"regexp"
	"sort"
	"strconv"
	"strings"
	"syscall"
	"time"
	"unicode"

	"github.com/grandcat/zeroconf"
	"github.com/mendsec/cpace"
	"github.com/miekg/dns"
	"github.com/quic-go/quic-go"
)

type savedTV struct {
	Name string `json:"-"`
	// All advertised addresses, best first (discovery only).
	Candidates []string `json:"-"`
	Address    string   `json:"address"`
	Key        []byte   `json:"key"`
	MAC        string   `json:"mac,omitempty"`
}

func clientDirectory() (string, error) {
	root, err := os.UserConfigDir()
	if err != nil {
		return "", err
	}
	return filepath.Join(root, "tv-stream", "paired"), nil
}

func knownTVs() ([]string, error) {
	dir, err := clientDirectory()
	if err != nil {
		return nil, err
	}
	entries, err := os.ReadDir(dir)
	if os.IsNotExist(err) {
		return nil, nil
	}
	if err != nil {
		return nil, err
	}
	var addresses []string
	for _, entry := range entries {
		ip, ok := strings.CutSuffix(entry.Name(), ".json")
		if !ok || net.ParseIP(ip).To4() == nil {
			continue
		}
		var tv savedTV
		if readState(filepath.Join(dir, entry.Name()), &tv) == nil && len(tv.Key) == ed25519.PublicKeySize {
			addresses = append(addresses, ip)
		}
	}
	return addresses, nil
}

func loadTV(dir, ip string) (savedTV, error) {
	if net.ParseIP(ip).To4() == nil {
		return savedTV{}, errors.New("select a TV IPv4 address")
	}
	var tv savedTV
	if err := readState(filepath.Join(dir, ip+".json"), &tv); err != nil {
		if os.IsNotExist(err) {
			if known, ok := findPairedAddress(dir, ip); ok {
				return known, nil
			}
			return tv, errors.New("TV is not paired. Open TV Stream on the TV and choose Pair a device.")
		}
		return tv, err
	}
	if len(tv.Key) != ed25519.PublicKeySize {
		return tv, errors.New("invalid paired TV identity")
	}
	return tv, nil
}

func findPairedAddress(dir, ip string) (savedTV, bool) {
	entries, _ := os.ReadDir(dir)
	known := map[string]savedTV{}
	for _, entry := range entries {
		address, ok := strings.CutSuffix(entry.Name(), ".json")
		if !ok || net.ParseIP(address).To4() == nil {
			continue
		}
		var tv savedTV
		if readState(filepath.Join(dir, entry.Name()), &tv) == nil && len(tv.Key) == ed25519.PublicKeySize {
			known[fingerprint(tv.Key)] = tv
		}
	}
	if len(known) == 0 {
		return savedTV{}, false
	}
	devices, _ := browse(context.Background())
	for _, device := range devices {
		if tv, ok := known[fingerprint(device.Key)]; ok && device.Address == ip {
			tv.Address = ip
			return tv, true
		}
	}
	return savedTV{}, false
}

func browse(ctx context.Context) ([]savedTV, error) {
	ctx, cancel := context.WithTimeout(ctx, 2*time.Second)
	defer cancel()
	resolver, err := zeroconf.NewResolver(zeroconf.SelectIPTraffic(zeroconf.IPv4))
	if err != nil {
		return nil, err
	}
	ch := make(chan *zeroconf.ServiceEntry, 16)
	if err := resolver.Browse(ctx, discovery, "local.", ch); err != nil {
		return nil, err
	}
	var found []savedTV
	local := localPrefixes()
	for entry := range ch {
		if len(entry.AddrIPv4) == 0 || strconv.Itoa(entry.Port) != controlPort {
			continue
		}
		var candidates []string
		for _, ip := range entry.AddrIPv4 {
			candidates = append(candidates, ip.String())
		}
		// Prefer an address the computer reaches directly over a wired TV link.
		candidates = rankAddresses(candidates, parseAddressTXT(entry.Text), local)
		for _, note := range entry.Text {
			if id, ok := strings.CutPrefix(note, "id="); ok {
				key, err := hex.DecodeString(id)
				if err == nil && len(key) == ed25519.PublicKeySize {
					found = append(found, savedTV{Name: entry.Instance, Address: candidates[0], Candidates: candidates, Key: key})
				}
			}
		}
	}
	return found, nil
}

func discoveryDisplayName(instance string) string {
	// Zeroconf returns the DNS presentation form of a single instance label.
	// Packing recovers its original bytes, including spaces and UTF-8.
	var wire [65]byte // length, up to 63 label bytes, and a root terminator
	n, err := dns.PackDomainName(instance+".", wire[:], 0, nil, false)
	if err == nil && n > 2 && int(wire[0]) == n-2 {
		name := strings.ToValidUTF8(string(wire[1:n-1]), "�")
		name = strings.Join(strings.FieldsFunc(name, func(r rune) bool {
			return unicode.IsSpace(r) || unicode.IsControl(r)
		}), " ")
		if name != "" {
			return name
		}
	}
	return "TV Stream"
}

func dial(ctx context.Context, id identity, addr string, pinned []byte) (*tls.Conn, error) {
	dialer := tls.Dialer{Config: tlsConfig(id, controlALPN, false, pinned)}
	c, err := dialer.DialContext(ctx, "tcp4", endpoint(addr, controlPort))
	if err != nil {
		return nil, err
	}
	conn := c.(*tls.Conn)
	conn.SetDeadline(time.Now().Add(controlWait))
	return conn, nil
}

func connectTV(ctx context.Context, id identity, tv savedTV) (*tls.Conn, string, error) {
	attempt, cancel := context.WithTimeout(ctx, 2*time.Second)
	conn, err := dial(attempt, id, tv.Address, tv.Key)
	cancel()
	if err == nil {
		return conn, tv.Address, nil
	}
	// Discovery only supplies addresses. The pinned TLS key authenticates them.
	found, _ := browse(ctx)
	var candidates []string
	for _, candidate := range found {
		if bytes.Equal(candidate.Key, tv.Key) {
			for _, address := range candidate.Candidates {
				if address != tv.Address {
					candidates = append(candidates, address)
				}
			}
		}
	}
	if len(candidates) == 0 {
		return nil, "", err
	}
	return raceDial(ctx, candidates, 250*time.Millisecond, func(ctx context.Context, address string) (*tls.Conn, error) {
		attempt, cancel := context.WithTimeout(ctx, 2*time.Second)
		defer cancel()
		return dial(attempt, id, address, tv.Key)
	})
}

func readResponse(conn io.Reader) (response, error) {
	var reply response
	err := readJSON(conn, &reply)
	if err == nil && reply.Error != "" {
		err = errors.New(reply.Error)
	}
	return reply, err
}

func runPointerStream(ctx context.Context, ip string) error {
	dir, err := clientDirectory()
	if err != nil {
		return err
	}
	id, err := loadIdentity(dir)
	if err != nil {
		return err
	}
	tv, err := loadTV(dir, ip)
	if err != nil {
		return err
	}
	conn, _, err := connectTV(ctx, id, tv)
	if err != nil {
		return err
	}
	defer conn.Close()
	if err := sendJSON(conn, request{Op: "pointer-stream"}); err != nil {
		return err
	}
	if _, err := readResponse(conn); err != nil {
		return err
	}
	// Read moves from the desktop on stdin. Send an empty keep-alive while
	// the mouse is still so the TV keeps the stream open.
	lines := make(chan []byte)
	readErr := make(chan error, 1)
	go func() {
		scanner := bufio.NewScanner(os.Stdin)
		scanner.Buffer(make([]byte, 256), 4096)
		for scanner.Scan() {
			lines <- append([]byte(nil), scanner.Bytes()...)
		}
		readErr <- scanner.Err()
	}()
	// TVSTREAM_STATUS_FD names a pipe from the desktop for pointer state.
	var status *os.File
	if fd, err := strconv.Atoi(os.Getenv("TVSTREAM_STATUS_FD")); err == nil && fd > 2 {
		status = os.NewFile(uintptr(fd), "pointer status")
		defer status.Close()
	}
	lastState := ""
	keepAlive := time.NewTicker(pointerStreamKeepAlive)
	defer keepAlive.Stop()
	for {
		var move request
		select {
		case <-ctx.Done():
			return ctx.Err()
		case err := <-readErr:
			return err
		case line := <-lines:
			if err := json.Unmarshal(line, &move); err != nil {
				return err
			}
			keepAlive.Reset(pointerStreamKeepAlive)
		case <-keepAlive.C:
		}
		move.Op = "pointer"
		conn.SetDeadline(time.Now().Add(controlWait))
		if err := sendJSON(conn, move); err != nil {
			return err
		}
		reply, err := readResponse(conn)
		if err != nil {
			return err
		}
		// Report HDMI and TV UI changes to the desktop, one line each.
		var state struct {
			HDMI bool `json:"hdmi"`
		}
		if status != nil && json.Unmarshal(reply.Data, &state) == nil && (lastState == "" || state.HDMI != (lastState == "hdmi")) {
			lastState = "ui"
			if state.HDMI {
				lastState = "hdmi"
			}
			if _, err := fmt.Fprintln(status, lastState); err != nil {
				status = nil
			}
		}
	}
}

func pairTV(ctx context.Context, ip, phrase string) error {
	if net.ParseIP(ip).To4() == nil {
		return errors.New("enter the TV IPv4 address")
	}
	phrase = strings.Join(strings.Fields(strings.ToLower(strings.ReplaceAll(phrase, "-", " "))), " ")
	if len(strings.Fields(phrase)) != 3 {
		return errors.New("enter the three words shown on the TV")
	}
	dir, err := clientDirectory()
	if err != nil {
		return err
	}
	id, err := loadIdentity(dir)
	if err != nil {
		return err
	}
	ctx, cancel := context.WithTimeout(ctx, controlWait)
	defer cancel()
	conn, err := dial(ctx, id, ip, nil)
	if err != nil {
		return err
	}
	defer conn.Close()
	state := conn.ConnectionState()
	exporter, err := state.ExportKeyingMaterial("TV Stream pairing v1", nil, 32)
	if err != nil {
		return err
	}
	session := make([]byte, 16)
	_, err = rand.Read(session)
	if err != nil {
		return err
	}
	name, _ := os.Hostname()
	if len(name) > 80 {
		name = name[:80]
	}
	details := peer{Name: name, Key: id.public()}
	associated, err := json.Marshal(details)
	if err != nil {
		return err
	}
	prs := []byte(phrase)
	defer clear(prs) // the library keeps a reference until Finish; wipe afterwards
	init, hello, err := cpace.NewInitiator(cpace.Config{
		PRS: prs, CI: append([]byte("tv-stream/playback/1\x00"), exporter...), SID: session, AD: associated,
	})
	if err != nil {
		return err
	}
	if err := sendJSON(conn, request{Op: "pair", Session: session, Message: hello}); err != nil {
		return err
	}
	reply, err := readResponse(conn)
	if err != nil {
		return err
	}
	confirm, proof, err := init.Finish(reply.Message)
	if err != nil || !bytes.Equal(proof.PeerAD, peerKey(state)) {
		return errors.New("wrong pairing words or unexpected TV identity")
	}
	if err := sendJSON(conn, request{Op: "confirm", Message: confirm}); err != nil {
		return err
	}
	finished, err := readResponse(conn)
	if err != nil {
		return err
	}
	var info struct {
		MAC string `json:"mac"`
	}
	_ = json.Unmarshal(finished.Data, &info)
	return writeState(filepath.Join(dir, ip+".json"), savedTV{Address: ip, Key: proof.PeerAD, MAC: info.MAC})
}

func wakeTV(mac string) error {
	address, err := net.ParseMAC(mac)
	if err != nil || len(address) != 6 {
		return errors.New("no Ethernet wake address is available for this TV")
	}
	conn, err := net.ListenUDP("udp4", &net.UDPAddr{})
	if err != nil {
		return err
	}
	defer conn.Close()
	raw, err := conn.SyscallConn()
	if err != nil {
		return err
	}
	var socketErr error
	if err := raw.Control(func(fd uintptr) {
		socketErr = syscall.SetsockoptInt(int(fd), syscall.SOL_SOCKET, syscall.SO_BROADCAST, 1)
	}); err != nil {
		return err
	}
	if socketErr != nil {
		return socketErr
	}
	packet := append(bytes.Repeat([]byte{0xff}, 6), bytes.Repeat(address, 16)...)
	_, err = conn.WriteToUDP(packet, &net.UDPAddr{IP: net.IPv4bcast, Port: 9})
	return err
}

func parseSenderArgs(args []string) (request, error) {
	req := request{Op: "start", Quality: 50, Bitrate: 20, Audio: true, Codec: "mjpeg-tiles-adaptive"}
	for len(args) > 0 {
		key := args[0]
		args = args[1:]
		switch key {
		case "--send-only", "--shared-pcm":
			continue
		case "--video-only":
			req.Audio = false
			continue
		case "--list-inputs":
			req.Op = "inputs"
			continue
		case "--hdmi-status":
			req.Op = "hdmi-status"
			continue
		case "--report-hw-encoder":
			req.Report = "hw-encoder"
			continue
		}
		if len(args) == 0 {
			return req, fmt.Errorf("missing value for %s", key)
		}
		value := args[0]
		args = args[1:]
		switch key {
		case "--codec":
			req.Codec = value
		case "--source":
			req.Source = value
		case "--resolution": // The codec describes the resolution in paired mode.
		case "--input", "--quality", "--bitrate":
			n, err := strconv.Atoi(value)
			if err != nil {
				return req, fmt.Errorf("invalid %s", key)
			}
			switch key {
			case "--input":
				req.Input = n
			case "--quality":
				req.Quality = n
			case "--bitrate":
				req.Bitrate = n
			}
		case "--panel":
			if value != "on" && value != "off" {
				return req, errors.New("invalid panel setting")
			}
			req.Op, req.On = "panel", value == "on"
		case "--set-hdmi":
			port, err := strconv.Atoi(value)
			if err != nil || port < 1 || port > 4 {
				return req, errors.New("Select HDMI 1 through HDMI 4.")
			}
			req.Op, req.Input = "set-hdmi", port
		case "--button":
			if !remoteButtons[value] {
				return req, fmt.Errorf("unknown remote button %s", value)
			}
			req.Op, req.Button = "button", value
		case "--report":
			req.Op, req.reportPath = "report", value
		default:
			return req, fmt.Errorf("unknown option %s", key)
		}
	}
	return req, nil
}

func requestTV(ctx context.Context, ip string, args []string) error {
	dir, err := clientDirectory()
	if err != nil {
		return err
	}
	id, err := loadIdentity(dir)
	if err != nil {
		return err
	}
	tv, err := loadTV(dir, ip)
	if err != nil {
		return err
	}
	if len(args) == 1 && args[0] == "wake" {
		return wakeTV(tv.MAC)
	}
	var req request
	if len(args) == 1 && (args[0] == "stop" || args[0] == "status" || args[0] == "logs") {
		req.Op = args[0]
	} else {
		req, err = parseSenderArgs(args)
		if err != nil {
			return err
		}
	}
	if req.Op == "report" {
		return requestReport(ctx, id, tv, req)
	}
	if req.Op == "start" {
		if req.Source == "" {
			req.Source = os.Getenv("TVSTREAM_CAPTURE_SOURCE")
		}
		req.Session = make([]byte, 16)
		if _, err := rand.Read(req.Session); err != nil {
			return err
		}
		switch req.Codec {
		case "h264-gpu-60":
			req.GPUOptions = os.Getenv("H264_GPU_PARAMS")
			req.GPUSlices = os.Getenv("TVSTREAM_H264_SLICES") == "1"
		case "h264-software", "h264-software-60":
			req.Transport = os.Getenv("X264_TRANSPORT")
			req.X264Direct = os.Getenv("X264_DIRECT") == "1"
		case "mjpeg", "mjpeg-adaptive", "mjpeg-optimized", "mjpeg-tiles", "mjpeg-tiles-adaptive":
			req.TileMotion = os.Getenv("JPEG_TILE_MOTION") == "1"
		}
		if err := validateCaptureSource(req); err != nil {
			return err
		}
	}
	conn, address, err := connectTV(ctx, id, tv)
	if err != nil && req.Op == "start" && tv.MAC != "" && wakeTV(tv.MAC) == nil {
		fmt.Println("Waking TV on the local network")
		wakeCtx, cancel := context.WithTimeout(ctx, 25*time.Second)
		defer cancel()
		for err != nil && wakeCtx.Err() == nil {
			conn, address, err = connectTV(wakeCtx, id, tv)
			if err != nil {
				select {
				case <-wakeCtx.Done():
				case <-time.After(time.Second):
				}
			}
		}
	}
	if err != nil {
		return err
	}
	wireRequest := req
	if req.Op == "start" && (req.Source == "auto" || req.Source == "ui") {
		wireRequest.Op = "start-capture"
	}
	if err := sendJSON(conn, wireRequest); err != nil {
		conn.Close()
		return err
	}
	reply, err := readResponse(conn)
	conn.Close()
	if err != nil {
		if wireRequest.Op == "start-capture" && err.Error() == "unknown TV Stream operation" {
			return errors.New("Update the TV Stream app on the TV to use Auto or TV UI capture.")
		}
		if (req.Op == "hdmi-status" || req.Op == "set-hdmi") && err.Error() == "unknown TV Stream operation" {
			return errors.New("Update the app on the TV to TV Stream 0.2.5 or later for HDMI remote control.")
		}
		return err
	}
	switch req.Op {
	case "start":
		playbackErr := play(ctx, id, tv.Key, address, reply.Port, req.Audio)
		// End the TV session before the desktop starts a replacement stream.
		stopContext, cancel := context.WithTimeout(context.Background(), 8*time.Second)
		defer cancel()
		if stopConn, err := dial(stopContext, id, address, tv.Key); err == nil {
			defer stopConn.Close()
			stopConn.SetDeadline(time.Now().Add(8 * time.Second))
			if sendJSON(stopConn, request{Op: "stop", Session: req.Session}) == nil {
				_, _ = readResponse(stopConn)
			}
		}
		var remote *quic.ApplicationError
		if errors.As(playbackErr, &remote) && remote.ErrorMessage == "HDMI capture exited: exit status 1" &&
			legacyHDMIConfigurationFailed(ctx, id, tv, address) {
			return errors.New("Could not configure HDMI capture.")
		}
		return playbackErr
	case "inputs":
		return printInputs(reply.Data)
	case "hdmi-status":
		var status hdmiSnapshot
		if err := json.Unmarshal(reply.Data, &status); err != nil {
			return err
		}
		fmt.Printf("TV_CURRENT\t%d\n", status.Current)
		for _, device := range status.Devices {
			if device.Port < 1 || device.Port > 4 {
				continue
			}
			state := ""
			if device.Connected != nil && !*device.Connected {
				state = "unplugged"
			} else if device.Signal != nil && !*device.Signal {
				state = "no signal"
			}
			fmt.Printf("TV_INPUT\t%d\t%s\t\t%s\n", device.Port, strings.Join(strings.Fields(device.Label), " "), state)
		}
	case "status":
		fmt.Println(string(reply.Data))
	case "logs":
		var logText string
		if err := json.Unmarshal(reply.Data, &logText); err != nil {
			return err
		}
		fmt.Print(logText)
	}
	return nil
}

// Older workers report a generic exit status and keep the specific failure in the log.
func legacyHDMIConfigurationFailed(ctx context.Context, id identity, tv savedTV, address string) bool {
	logCtx, cancel := context.WithTimeout(ctx, 2*time.Second)
	defer cancel()
	conn, err := dial(logCtx, id, address, tv.Key)
	if err != nil {
		return false
	}
	defer conn.Close()
	_ = conn.SetDeadline(time.Now().Add(2 * time.Second))
	if err := sendJSON(conn, request{Op: "logs"}); err != nil {
		return false
	}
	reply, err := readResponse(conn)
	if err != nil {
		return false
	}
	var log string
	return json.Unmarshal(reply.Data, &log) == nil && strings.Contains(log, "Could not configure HDMI capture (LG status ")
}

type partialPacket struct {
	chunks          [4][]byte
	count, received int
}

type reassembly struct {
	pending map[uint32]*partialPacket
	newest  uint32
	started bool
}

func (r *reassembly) accept(seq uint32, index, count int, payload []byte) []byte {
	if len(payload) == 0 || len(payload) > maxMediaPacket || count < 1 || count > 4 || index >= count {
		return nil
	}
	if count == 1 {
		return payload
	}
	if !r.started || int32(seq-r.newest) > 0 {
		r.started, r.newest = true, seq
	}
	if int32(r.newest-seq) > 64 {
		return nil
	}
	if r.pending == nil {
		r.pending = make(map[uint32]*partialPacket)
	}
	for old := range r.pending {
		if int32(r.newest-old) > 64 {
			delete(r.pending, old)
		}
	}
	item := r.pending[seq]
	if item == nil {
		item = &partialPacket{count: count}
		r.pending[seq] = item
	}
	if item.count != count || item.chunks[index] != nil || len(payload) > chunkBytes ||
		(index < count-1 && len(payload) != chunkBytes) {
		return nil
	}
	item.chunks[index] = payload
	item.received++
	if item.received != count {
		return nil
	}
	delete(r.pending, seq)
	answer := bytes.Join(item.chunks[:count], nil)
	if len(answer) > maxMediaPacket {
		return nil
	}
	return answer
}

func play(ctx context.Context, id identity, pinned []byte, ip string, port int, audio bool) error {
	if port < 1 || port > 65535 {
		return errors.New("invalid stream port")
	}
	wait, cancel := context.WithTimeout(ctx, 8*time.Second)
	conn, err := quic.DialAddr(wait, endpoint(ip, strconv.Itoa(port)), tlsConfig(id, mediaALPN, false, pinned), quicConfig())
	cancel()
	if err != nil {
		return err
	}
	defer conn.CloseWithError(0, "desktop stopped")
	if !conn.ConnectionState().SupportsDatagrams.Local || !conn.ConnectionState().SupportsDatagrams.Remote {
		return errors.New("encrypted media datagrams were not negotiated")
	}
	playbackPort := 5600
	if raw := os.Getenv("STREAM_PORT"); raw != "" {
		playbackPort, err = strconv.Atoi(raw)
		if err != nil || playbackPort < 1 || playbackPort > 65534 {
			return errors.New("invalid desktop UDP port")
		}
	}
	var udp [2]*net.UDPConn
	for i := range udp {
		if i == 1 && !audio {
			break
		}
		udp[i], err = playbackConn(i, playbackPort+i)
		if err != nil {
			return err
		}
		defer udp[i].Close()
	}
	go func() {
		var feedback [5]byte
		feedback[0] = 2
		for {
			n, err := udp[0].Read(feedback[1:])
			if err != nil {
				return
			}
			if n == 4 {
				_ = conn.SendDatagram(feedback[:])
			}
		}
	}()
	var pending [2]reassembly
	var waitingPort byte
	var startingCapture bool
	for {
		packet, err := conn.ReceiveDatagram(ctx)
		if err != nil {
			if ctx.Err() != nil {
				return nil
			}
			return err
		}
		if len(packet) == 2 && packet[0] == hdmiProgressTrack && packet[1] <= 4 {
			if packet[1] == 0 && !startingCapture {
				startingCapture = true
				fmt.Println("Startup: Starting stream")
			} else if !startingCapture && packet[1] != waitingPort {
				waitingPort = packet[1]
				fmt.Printf("Startup: Waiting for HDMI %d signal\n", waitingPort)
			}
			continue
		}
		if len(packet) < mediaHeader || packet[0] > 1 {
			continue
		}
		track := packet[0]
		if udp[track] == nil {
			continue
		}
		data := pending[track].accept(binary.BigEndian.Uint32(packet[1:5]), int(packet[5]), int(packet[6]), packet[7:])
		if data != nil {
			_, _ = udp[track].Write(data)
		}
	}
}

// playbackConn returns the loopback socket that sends a track (0 video,
// 1 audio) to the local player. The desktop app creates these sockets and
// passes them as the descriptors listed in TVSTREAM_MEDIA_FDS. It accepts
// media only from their source ports, which no other process can bind. When
// the variable is unset, for example when testing with another player, a new
// loopback socket is opened instead.
func playbackConn(track, port int) (*net.UDPConn, error) {
	list := os.Getenv("TVSTREAM_MEDIA_FDS")
	if list == "" {
		return net.DialUDP("udp4", nil, &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1), Port: port})
	}
	fields := strings.Split(list, ",")
	if len(fields) != 2 {
		return nil, errors.New("TVSTREAM_MEDIA_FDS must list two descriptors")
	}
	fd, err := strconv.Atoi(fields[track])
	if err != nil || fd < 3 {
		return nil, errors.New("invalid descriptor in TVSTREAM_MEDIA_FDS")
	}
	file := os.NewFile(uintptr(fd), "media")
	if file == nil {
		return nil, errors.New("invalid descriptor in TVSTREAM_MEDIA_FDS")
	}
	conn, err := net.FileConn(file)
	file.Close()
	if err != nil {
		return nil, fmt.Errorf("media descriptor %d: %w", fd, err)
	}
	udp, ok := conn.(*net.UDPConn)
	local, _ := conn.LocalAddr().(*net.UDPAddr)
	remote, _ := conn.RemoteAddr().(*net.UDPAddr)
	if !ok || local == nil || remote == nil || !local.IP.IsLoopback() || !remote.IP.IsLoopback() || remote.Port != port {
		conn.Close()
		return nil, fmt.Errorf("media descriptor %d is not a loopback UDP socket connected to port %d", fd, port)
	}
	return udp, nil
}

var hdmiName = regexp.MustCompile(`(?i)^(?:com\.webos\.app\.hdmi|HDMI_?)([1-4])$`)

func printInputs(data []byte) error {
	var document any
	if err := json.Unmarshal(data, &document); err != nil {
		return err
	}
	rows := map[string]string{}
	var walk func(any)
	walk = func(value any) {
		switch item := value.(type) {
		case map[string]any:
			for _, key := range []string{"appId", "id", "inputId", "deviceId", "deviceID"} {
				name, _ := item[key].(string)
				match := hdmiName.FindStringSubmatch(name)
				if len(match) == 0 {
					continue
				}
				port := match[1]
				if _, exists := rows[port]; !exists {
					label, _ := item["label"].(string)
					label = strings.Join(strings.Fields(label), " ")
					connected, _ := item["hdmiPlugIn"].(bool)
					status := ""
					if _, present := item["hdmiPlugIn"].(bool); present && !connected {
						status = "unplugged"
					}
					rows[port] = fmt.Sprintf("TV_INPUT\t%s\t%s\t\t%s", port, label, status)
				}
				break
			}
			for _, child := range item {
				walk(child)
			}
		case []any:
			for _, child := range item {
				walk(child)
			}
		}
	}
	walk(document)
	ports := make([]string, 0, len(rows))
	for port := range rows {
		ports = append(ports, port)
	}
	sort.Strings(ports)
	for _, port := range ports {
		fmt.Println(rows[port])
	}
	return nil
}
