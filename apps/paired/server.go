package main

import (
	"bytes"
	"context"
	"crypto/ed25519"
	"crypto/rand"
	"crypto/tls"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"log"
	"math/big"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"time"

	"github.com/babbaj/go-bip39/wordlists"
	"github.com/grandcat/zeroconf"
	"github.com/mendsec/cpace"
)

const pairingLifetime = 2 * time.Minute
const pairingAttempts = 5

// Unauthenticated peers get a short deadline and a per-address share of the
// control slots, so idle sockets cannot starve paired computers.
const (
	preAuthWait     = 3 * time.Second
	slotsPerAddress = 4
	attemptsPerAddr = 2
)

type peer struct {
	Name string `json:"name"`
	Key  []byte `json:"key"`
}

type pairingState struct {
	words     []byte // zeroed when the window closes
	expires   time.Time
	remaining int
	perAddr   map[string]int
}

func (p *pairingState) clear() {
	clear(p.words)
	*p = pairingState{}
}

type controller struct {
	id            identity
	dir, assets   string
	mu            sync.Mutex
	peers         map[string]peer
	pairing       pairingState
	worker        *exec.Cmd
	workerDone    chan error
	workerOwner   string
	workerSession []byte
}

func writeResponse(conn net.Conn, reply response, err error) error {
	if err != nil {
		reply.Error = err.Error()
	}
	return sendJSON(conn, reply)
}

func (c *controller) pair(conn *tls.Conn, req request, key ed25519.PublicKey) error {
	if len(req.Session) != 16 || len(req.Message) > 2048 {
		return errors.New("invalid pairing request")
	}
	addr, _, _ := net.SplitHostPort(conn.RemoteAddr().String())
	c.mu.Lock()
	if time.Now().After(c.pairing.expires) || c.pairing.remaining <= 0 {
		c.pairing.clear()
		c.mu.Unlock()
		return errors.New("open pairing on the TV")
	}
	if c.pairing.perAddr[addr] >= attemptsPerAddr {
		c.mu.Unlock()
		return errors.New("too many pairing attempts from this computer")
	}
	c.pairing.perAddr[addr]++
	c.pairing.remaining--
	current := c.pairing
	current.words = bytes.Clone(c.pairing.words)
	c.mu.Unlock()
	defer clear(current.words)
	state := conn.ConnectionState()
	binding, err := state.ExportKeyingMaterial("TV Stream pairing v1", nil, 32)
	if err != nil {
		return err
	}
	pairID := append([]byte("tv-stream/playback/1\x00"), binding...)
	responder, reply, err := cpace.NewResponder(cpace.Config{
		PRS: current.words, CI: pairID, SID: req.Session, AD: c.id.public(),
	}, req.Message)
	if err != nil {
		return errors.New("invalid pairing exchange")
	}
	if err := sendJSON(conn, response{Message: reply}); err != nil {
		return err
	}
	var confirm request
	if err := readJSON(conn, &confirm); err != nil {
		return err
	}
	result, err := responder.Finish(confirm.Message)
	if err != nil || confirm.Op != "confirm" {
		return errors.New("pairing confirmation failed")
	}
	var details peer
	if err := json.Unmarshal(result.PeerAD, &details); err != nil ||
		!bytes.Equal(details.Key, key) || len(details.Name) > 80 {
		return errors.New("invalid computer identity")
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	if !bytes.Equal(c.pairing.words, current.words) || c.pairing.expires != current.expires || time.Now().After(current.expires) {
		return errors.New("pairing expired")
	}
	id := fingerprint(key)
	old, had := c.peers[id]
	c.peers[id] = details
	if err := writeState(filepath.Join(c.dir, "peers.json"), c.peers); err != nil {
		if had {
			c.peers[id] = old
		} else {
			delete(c.peers, id)
		}
		return err
	}
	c.pairing.clear()
	data, _ := json.Marshal(map[string]string{"mac": localMAC(conn.LocalAddr().(*net.TCPAddr).IP)})
	return sendJSON(conn, response{Data: data})
}

func localMAC(ip net.IP) string {
	interfaces, _ := net.Interfaces()
	for _, iface := range interfaces {
		if len(iface.HardwareAddr) != 6 {
			continue
		}
		addrs, _ := iface.Addrs()
		for _, address := range addrs {
			if local, _, err := net.ParseCIDR(address.String()); err == nil && local.Equal(ip) {
				return iface.HardwareAddr.String()
			}
		}
	}
	return ""
}

type boundedLog struct {
	file *os.File
	size int
}

func (l *boundedLog) Write(p []byte) (int, error) {
	if l.size+len(p) > 1<<20 {
		if err := l.file.Truncate(0); err != nil {
			return 0, err
		}
		if _, err := l.file.Seek(0, io.SeekStart); err != nil {
			return 0, err
		}
		l.size = 0
	}
	n, err := l.file.Write(p)
	l.size += n
	return n, err
}

func (c *controller) senderLog() (json.RawMessage, error) {
	f, err := os.Open(filepath.Join(c.dir, "sender.log"))
	if os.IsNotExist(err) {
		return json.Marshal("")
	}
	if err != nil {
		return nil, err
	}
	defer f.Close()
	stat, err := f.Stat()
	if err != nil {
		return nil, err
	}
	if _, err := f.Seek(max(stat.Size()-16*1024, 0), io.SeekStart); err != nil {
		return nil, err
	}
	data, err := io.ReadAll(io.LimitReader(f, 16*1024))
	if err != nil {
		return nil, err
	}
	return json.Marshal(string(data))
}

func (c *controller) newPairing() (response, error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	words := make([]string, 3)
	for i := range words {
		n, err := rand.Int(rand.Reader, big.NewInt(int64(len(wordlists.English))))
		if err != nil {
			return response{}, err
		}
		words[i] = wordlists.English[n.Int64()]
	}
	c.pairing.clear()
	c.pairing = pairingState{[]byte(strings.Join(words, " ")), time.Now().Add(pairingLifetime), pairingAttempts, map[string]int{}}
	data, _ := json.Marshal(struct {
		Words     string   `json:"words"`
		Addresses []string `json:"addresses"`
	}{string(c.pairing.words), localAddresses()})
	return response{Data: data}, nil
}

func localAddresses() []string {
	var addresses []string
	networks, _ := net.InterfaceAddrs()
	for _, a := range networks {
		ip, _, err := net.ParseCIDR(a.String())
		if err == nil && ip.To4() != nil && !ip.IsLoopback() && !ip.IsLinkLocalUnicast() {
			addresses = append(addresses, ip.String())
		}
	}
	return addresses
}

type networkInterface struct {
	Name      string   `json:"name"`
	Label     string   `json:"label"`
	Addresses []string `json:"addresses"`
}

func localInterfaces() []networkInterface {
	interfaces, _ := net.Interfaces()
	networks := []networkInterface{}
	for _, iface := range interfaces {
		if iface.Flags&net.FlagLoopback != 0 || strings.HasPrefix(iface.Name, "p2p") {
			continue
		}
		network := networkInterface{Name: iface.Name, Label: interfaceLabel(iface.Name), Addresses: []string{}}
		addresses, _ := iface.Addrs()
		for _, address := range addresses {
			ip, _, err := net.ParseCIDR(address.String())
			if err == nil && ip.To4() != nil && ip.IsGlobalUnicast() {
				network.Addresses = append(network.Addresses, ip.String())
			}
		}
		if network.Label != "" || len(network.Addresses) != 0 {
			networks = append(networks, network)
		}
	}
	return networks
}

func interfaceLabel(name string) string {
	device := filepath.Join("/sys/class/net", name)
	_, wirelessErr := os.Stat(filepath.Join(device, "wireless"))
	_, phyErr := os.Stat(filepath.Join(device, "phy80211"))
	if wirelessErr == nil || phyErr == nil || strings.HasPrefix(name, "wlan") || strings.HasPrefix(name, "wlp") {
		return "Wi-Fi"
	}
	if strings.HasPrefix(name, "eth") || strings.HasPrefix(name, "en") || strings.HasPrefix(name, "usb") {
		path, _ := filepath.EvalSymlinks(filepath.Join(device, "device"))
		if strings.Contains(path, "/usb") || strings.HasPrefix(name, "usb") {
			return "USB Ethernet"
		}
		if name == "eth0" {
			return "Built-in Ethernet"
		}
		return "Ethernet"
	}
	return ""
}

func (c *controller) local(conn net.Conn) {
	defer conn.Close()
	conn.SetDeadline(time.Now().Add(controlWait))
	var req request
	if readJSON(conn, &req) != nil {
		return
	}
	var result response
	var err error
	switch req.Op {
	case "pair":
		result, err = c.newPairing()
	case "computers":
		c.mu.Lock()
		result.Data, _ = json.Marshal(c.peers)
		c.mu.Unlock()
	case "forget":
		key := string(req.Message)
		c.mu.Lock()
		old, found := c.peers[key]
		delete(c.peers, key)
		err = writeState(filepath.Join(c.dir, "peers.json"), c.peers)
		if err != nil && found {
			c.peers[key] = old
		}
		if err == nil && c.workerOwner == key && c.worker != nil {
			_ = c.worker.Process.Signal(syscall.SIGTERM)
		}
		c.mu.Unlock()
	default:
		err = errors.New("unknown local operation")
	}
	_ = writeResponse(conn, result, err)
}

func (c *controller) control(ctx context.Context, conn *tls.Conn) {
	defer conn.Close()
	conn.SetDeadline(time.Now().Add(preAuthWait))
	if conn.HandshakeContext(ctx) != nil {
		return
	}
	key := peerKey(conn.ConnectionState())
	var req request
	if readJSON(conn, &req) != nil {
		return
	}
	conn.SetDeadline(time.Now().Add(controlWait))
	if req.Op == "pair" {
		if err := c.pair(conn, req, key); err != nil {
			_ = writeResponse(conn, response{}, err)
		}
		return
	}
	who := fingerprint(key)
	c.mu.Lock()
	_, paired := c.peers[who]
	c.mu.Unlock()
	if !paired {
		_ = writeResponse(conn, response{}, errors.New("computer is not paired"))
		return
	}
	var result response
	var err error
	switch req.Op {
	case "status":
		c.mu.Lock()
		result.Data, _ = json.Marshal(map[string]bool{"streaming": c.worker != nil})
		c.mu.Unlock()
	case "inputs":
		result.Data, err = luna(ctx, "com.webos.service.eim/getAllInputStatus", nil)
	case "hdmi-status":
		result.Data, err = hdmiStatus(ctx)
	case "set-hdmi":
		err = switchHDMI(ctx, req.Input)
	case "panel":
		method := "turnOffScreen"
		if req.On {
			method = "turnOnScreen"
		}
		_, err = luna(ctx, "com.webos.service.tvpower/power/"+method, nil)
	case "start":
		result, err = c.startWorker(ctx, who, req)
	case "stop":
		err = c.stopWorker(ctx, who, req.Session)
	case "logs":
		result.Data, err = c.senderLog()
	default:
		err = errors.New("unknown TV Stream operation")
	}
	_ = writeResponse(conn, result, err)
}

func runServer(ctx context.Context, dir, assets, listen string) error {
	id, err := loadIdentity(dir)
	if err != nil {
		return err
	}
	lock, err := os.OpenFile(filepath.Join(dir, "control.lock"), os.O_CREATE|os.O_RDWR, 0600)
	if err != nil {
		return err
	}
	defer lock.Close()
	if err := syscall.Flock(int(lock.Fd()), syscall.LOCK_EX|syscall.LOCK_NB); err != nil {
		return errors.New("TV Stream control service is already running")
	}
	c := &controller{id: id, dir: dir, assets: assets, peers: map[string]peer{}}
	if err := readState(filepath.Join(dir, "peers.json"), &c.peers); err != nil && !os.IsNotExist(err) {
		return err
	}
	if c.peers == nil {
		return errors.New("invalid pairing state")
	}
	unixPath := filepath.Join(dir, "control.sock")
	_ = os.Remove(unixPath) // Protected by the service lock and the private state directory.
	local, err := net.Listen("unix", unixPath)
	if err != nil {
		return err
	}
	defer local.Close()
	if err := os.Chmod(unixPath, 0600); err != nil {
		return err
	}
	lan, err := tls.Listen("tcp4", listen, tlsConfig(id, controlALPN, true, nil))
	if err != nil {
		return err
	}
	defer lan.Close()
	installedState, err := os.Stat(dir)
	if err != nil {
		return err
	}
	if port := lan.Addr().(*net.TCPAddr).Port; lan.Addr().(*net.TCPAddr).IP.IsUnspecified() {
		name := "TV Stream " + fingerprint(id.public())[:8]
		advert, err := zeroconf.Register(name, discovery, "local.", port, append([]string{"v=1", "id=" + fingerprint(id.public())}, addressTXT()...), nil)
		if err == nil {
			defer advert.Shutdown()
		} else {
			log.Print("Discovery unavailable: ", err)
		}
	}
	go func() { <-ctx.Done(); lan.Close(); local.Close() }()
	go func() {
		for {
			conn, err := local.Accept()
			if err != nil {
				return
			}
			go c.local(conn)
		}
	}()
	defer c.stopWorker(context.Background(), "", nil)
	slots := make(chan struct{}, 16)
	var perAddrMu sync.Mutex
	perAddr := map[string]int{}
	for {
		conn, err := lan.Accept()
		if err != nil {
			if ctx.Err() != nil {
				return nil
			}
			return err
		}
		if current, err := os.Stat(dir); err != nil || !os.SameFile(installedState, current) {
			conn.Close()
			return nil
		}
		host, _, _ := net.SplitHostPort(conn.RemoteAddr().String())
		perAddrMu.Lock()
		if perAddr[host] >= slotsPerAddress {
			perAddrMu.Unlock()
			conn.Close()
			continue
		}
		perAddr[host]++
		perAddrMu.Unlock()
		release := func() {
			perAddrMu.Lock()
			if perAddr[host]--; perAddr[host] == 0 {
				delete(perAddr, host)
			}
			perAddrMu.Unlock()
		}
		select {
		case slots <- struct{}{}:
			go func() { defer func() { <-slots; release() }(); c.control(ctx, conn.(*tls.Conn)) }()
		default:
			release()
			conn.Close()
		}
	}
}

func luna(ctx context.Context, method string, params any) (json.RawMessage, error) {
	if params == nil {
		params = struct{}{}
	}
	data, err := json.Marshal(params)
	if err != nil {
		return nil, err
	}
	callCtx, cancel := context.WithTimeout(ctx, 7*time.Second)
	defer cancel()
	cmd := exec.CommandContext(callCtx, "luna-send", "-n", "1", "-w", "5000", "luna://"+method, string(data))
	// The webOS CLI stops waiting for replies when its interactive stdin closes.
	stdin, err := cmd.StdinPipe()
	if err != nil {
		return nil, err
	}
	defer stdin.Close()
	out, err := cmd.Output()
	if err != nil {
		return nil, fmt.Errorf("TV rejected %s: %w", method, err)
	}
	var result struct {
		ReturnValue bool   `json:"returnValue"`
		ErrorText   string `json:"errorText"`
	}
	if json.Unmarshal(out, &result) != nil || !result.ReturnValue {
		return nil, fmt.Errorf("TV rejected %s: %s", method, result.ErrorText)
	}
	return out, nil
}

func (c *controller) startWorker(ctx context.Context, who string, req request) (response, error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.worker != nil {
		return response{}, errors.New("capture is already active")
	}
	if len(req.Session) != 16 {
		return response{}, errors.New("invalid stream session ID")
	}
	if req.Input != 0 {
		return response{}, errors.New("Select the HDMI input on the TV, then start playback.")
	}
	if _, err := senderArgs(req, "", 0); err != nil {
		return response{}, err
	}
	executable := filepath.Join(c.assets, "tv-stream-worker")
	if buildRole == "desktop" {
		// The host binary can exercise the entire protocol in the local smoke test.
		var err error
		executable, err = os.Executable()
		if err != nil {
			return response{}, err
		}
	}
	cmd := exec.Command(executable, "worker", c.dir, c.assets)
	cmd.SysProcAttr = &syscall.SysProcAttr{Pdeathsig: syscall.SIGTERM}
	logFile, err := os.OpenFile(filepath.Join(c.dir, "sender.log"), os.O_CREATE|os.O_WRONLY|os.O_TRUNC, 0600)
	if err != nil {
		return response{}, err
	}
	cmd.Stderr = &boundedLog{file: logFile}
	input, err := cmd.StdinPipe()
	if err != nil {
		logFile.Close()
		return response{}, err
	}
	output, err := cmd.StdoutPipe()
	if err != nil {
		input.Close()
		logFile.Close()
		return response{}, err
	}
	if err := cmd.Start(); err != nil {
		input.Close()
		output.Close()
		logFile.Close()
		return response{}, err
	}
	done := make(chan error, 1)
	c.worker, c.workerOwner, c.workerDone = cmd, who, done
	c.workerSession = req.Session
	// Read the single readiness response before reaping the process and closing its stdout.
	ready := make(chan response, 1)
	go func() {
		var reply response
		if err := readJSON(output, &reply); err != nil {
			reply.Error = "streaming process exited before opening its listener"
		}
		ready <- reply
		_ = output.Close()
		done <- cmd.Wait()
		logFile.Close()
		close(done)
		c.mu.Lock()
		if c.worker == cmd {
			c.worker, c.workerOwner, c.workerDone = nil, "", nil
			c.workerSession = nil
		}
		c.mu.Unlock()
	}()
	err = sendJSON(input, workerConfig{Request: req, Peer: who})
	_ = input.Close()
	if err != nil {
		_ = cmd.Process.Kill()
		return response{}, err
	}
	select {
	case reply := <-ready:
		if reply.Error != "" {
			return response{}, errors.New(reply.Error)
		}
		return reply, nil
	case <-ctx.Done():
	case <-time.After(5 * time.Second):
	}
	_ = cmd.Process.Signal(syscall.SIGTERM)
	return response{}, errors.New("streaming process did not open its listener")
}

func (c *controller) stopWorker(ctx context.Context, who string, session []byte) error {
	c.mu.Lock()
	cmd, done, owner := c.worker, c.workerDone, c.workerOwner
	requested := len(session) == 0 || bytes.Equal(session, c.workerSession)
	c.mu.Unlock()
	if cmd == nil || !requested {
		return nil
	}
	if who != "" && who != owner {
		return errors.New("stream belongs to another computer")
	}
	_ = cmd.Process.Signal(syscall.SIGTERM)
	select {
	case <-done:
		c.mu.Lock()
		if c.worker == cmd {
			c.worker, c.workerOwner, c.workerDone = nil, "", nil
			c.workerSession = nil
		}
		c.mu.Unlock()
		return nil
	case <-time.After(10 * time.Second):
		_ = cmd.Process.Kill()
		return errors.New("capture did not shut down cleanly")
	case <-ctx.Done():
		return ctx.Err()
	}
}

func foregroundHDMI(ctx context.Context) (int, error) {
	out, err := luna(ctx, "com.webos.applicationManager/getForegroundAppInfo", nil)
	if err != nil {
		return 0, fmt.Errorf("Could not determine the current TV input: %w", err)
	}
	var info struct {
		AppID string `json:"appId"`
	}
	if err := json.Unmarshal(out, &info); err != nil {
		return 0, err
	}
	match := hdmiName.FindStringSubmatch(info.AppID)
	if len(match) == 0 {
		return 0, nil
	}
	return strconv.Atoi(match[1])
}

const hdmiUnavailable = "No current HDMI input to capture."

func currentHDMI(ctx context.Context) (int, error) {
	port, err := foregroundHDMI(ctx)
	if err == nil && port == 0 {
		err = errors.New(hdmiUnavailable)
	}
	return port, err
}

type hdmiInput struct {
	Port      int    `json:"port"`
	Label     string `json:"label"`
	Connected *bool  `json:"hdmiPlugIn"`
	Signal    *bool  `json:"hdmiSignalExist"`
}

type hdmiSnapshot struct {
	Current int         `json:"current"`
	Devices []hdmiInput `json:"devices"`
}

func readHDMIInputs(ctx context.Context) ([]hdmiInput, error) {
	data, err := luna(ctx, "com.webos.service.eim/getAllInputStatus", nil)
	if err != nil {
		return nil, fmt.Errorf("Could not read HDMI inputs: %w", err)
	}
	var status hdmiSnapshot
	if err := json.Unmarshal(data, &status); err != nil {
		return nil, err
	}
	return status.Devices, nil
}

func hdmiStatus(ctx context.Context) (json.RawMessage, error) {
	ctx, cancel := context.WithTimeout(ctx, 4*time.Second)
	defer cancel()
	port, err := foregroundHDMI(ctx)
	if err != nil {
		return nil, err
	}
	inputs, err := readHDMIInputs(ctx)
	if err != nil {
		return nil, err
	}
	return json.Marshal(hdmiSnapshot{Current: port, Devices: inputs})
}

func switchHDMI(ctx context.Context, port int) error {
	if port < 1 || port > 4 {
		return errors.New("Select HDMI 1 through HDMI 4.")
	}
	ctx, cancel := context.WithTimeout(ctx, 8*time.Second)
	defer cancel()
	app := "com.webos.app.hdmi" + strconv.Itoa(port)
	if _, err := luna(ctx, "com.webos.applicationManager/launch", map[string]string{"id": app}); err != nil {
		return fmt.Errorf("Could not switch to HDMI %d: %w", port, err)
	}
	for {
		current, err := foregroundHDMI(ctx)
		if err == nil && current == port {
			return nil
		}
		select {
		case <-ctx.Done():
			return fmt.Errorf("The TV did not switch to HDMI %d.", port)
		case <-time.After(250 * time.Millisecond):
		}
	}
}

func hdmiSignal(ctx context.Context, port int) (bool, error) {
	devices, err := readHDMIInputs(ctx)
	if err != nil {
		return false, err
	}
	for _, device := range devices {
		if device.Port == port && device.Signal != nil {
			return *device.Signal, nil
		}
	}
	// Some firmware omits signal status. Let capture determine availability.
	return true, nil
}
