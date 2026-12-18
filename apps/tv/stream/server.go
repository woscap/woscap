package stream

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
	"net/http"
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

	"woscap/internal/buildinfo"
	"woscap/internal/protocol"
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
	host          bool
	id            protocol.Identity
	dir, assets   string
	gpuMu         sync.Mutex
	gpuResult     map[string]string // gpuProblems
	mu            sync.Mutex
	peers         map[string]protocol.Peer
	pairing       pairingState
	streamMu      sync.Mutex // Serializes stream starts and stops.
	worker        *exec.Cmd
	workerDone    chan error
	workerOwner   string
	workerSession []byte
	pointerMu     sync.Mutex
	pointerSocket *net.UnixConn
	pointer       pointerState
	// Whether an HDMI input is in front, for the pointer stream. HDMI capture
	// does not show the webOS UI, so the pointer does nothing there.
	pointerHDMI     bool
	pointerApp      string
	pointerChecked  time.Time
	pointerChecking bool

	// Browsers (browser_tv.go). bindHost is the address the control
	// listener uses, for the browser endpoints too.
	bindHost        string
	browserPort     int // UDP, browserControlPort unless a test sets another
	callbackPort    int // TCP, browserCallbackPort unless a test sets another
	transport       *transportStore
	browsers        map[string]browserRecord
	origins         []string
	browserSessions map[string]map[*context.CancelFunc]struct{}
	callback        *http.Server
	hostName        string            // mDNS host name such as tv.local, "" without one
	interfaceHosts  map[string]string // interface -> its own mDNS name, such as tv-eth0.local
}

func writeResponse(conn net.Conn, reply protocol.Response, err error) error {
	if err != nil {
		reply.Error = err.Error()
	}
	return protocol.SendJSON(conn, reply)
}

func (c *controller) pair(conn *tls.Conn, req protocol.Request, key ed25519.PublicKey) error {
	if len(req.Session) != 16 || len(req.Message) > 2048 {
		return errors.New("invalid pairing request")
	}
	addr, _, _ := net.SplitHostPort(conn.RemoteAddr().String())
	c.mu.Lock()
	if time.Now().After(c.pairing.expires) || c.pairing.remaining <= 0 {
		c.endPairingLocked()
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
	binding, err := state.ExportKeyingMaterial("woscap pairing v1", nil, 32)
	if err != nil {
		return err
	}
	pairID := append([]byte("woscap/playback/1\x00"), binding...)
	responder, reply, err := cpace.NewResponder(cpace.Config{
		PRS: current.words, CI: pairID, SID: req.Session, AD: c.id.Public(),
	}, req.Message)
	if err != nil {
		return errors.New("invalid pairing exchange")
	}
	if err := protocol.SendJSON(conn, protocol.Response{Message: reply}); err != nil {
		return err
	}
	var confirm protocol.Request
	if err := protocol.ReadJSON(conn, &confirm); err != nil {
		return err
	}
	result, err := responder.Finish(confirm.Message)
	if err != nil || confirm.Op != "confirm" {
		return errors.New("pairing confirmation failed")
	}
	var details protocol.Peer
	if err := json.Unmarshal(result.PeerAD, &details); err != nil ||
		!bytes.Equal(details.Key, key) || len(details.Name) > 80 {
		return errors.New("invalid computer identity")
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	if !bytes.Equal(c.pairing.words, current.words) || c.pairing.expires != current.expires || time.Now().After(current.expires) {
		return errors.New("pairing expired")
	}
	id := protocol.Fingerprint(key)
	old, had := c.peers[id]
	c.peers[id] = details
	if err := protocol.WriteState(filepath.Join(c.dir, "peers.json"), c.peers); err != nil {
		if had {
			c.peers[id] = old
		} else {
			delete(c.peers, id)
		}
		return err
	}
	c.endPairingLocked()
	data, _ := json.Marshal(map[string]string{"mac": localMAC(conn.LocalAddr().(*net.TCPAddr).IP)})
	return protocol.SendJSON(conn, protocol.Response{Data: data})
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

func (c *controller) newPairing() (protocol.Response, error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	words := make([]string, 3)
	for i := range words {
		n, err := rand.Int(rand.Reader, big.NewInt(int64(len(wordlists.English))))
		if err != nil {
			return protocol.Response{}, err
		}
		words[i] = wordlists.English[n.Int64()]
	}
	c.pairing.clear()
	c.pairing = pairingState{[]byte(strings.Join(words, " ")), time.Now().Add(pairingLifetime), pairingAttempts, map[string]int{}}
	// Browsers pair with the same words, through the redirect page. It
	// normally opened at start; try again in case its port was busy then.
	c.openCallbackLocked()
	expires := c.pairing.expires
	time.AfterFunc(pairingLifetime+time.Second, func() {
		c.mu.Lock()
		defer c.mu.Unlock()
		if c.pairing.expires.Equal(expires) {
			c.endPairingLocked()
		}
	})
	addresses := localAddresses()
	browserAddresses := c.browserAddressesLocked(addresses)
	data, _ := json.Marshal(struct {
		Words     string        `json:"words"`
		Addresses []string      `json:"addresses"`
		Browser   []string      `json:"browser,omitempty"`
		Links     []pairingLink `json:"links,omitempty"`
	}{string(c.pairing.words), addresses, browserAddresses, c.browserLinksLocked(localInterfaces())})
	return protocol.Response{Data: data}, nil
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
	conn.SetDeadline(time.Now().Add(protocol.ControlWait))
	var req protocol.Request
	if protocol.ReadJSON(conn, &req) != nil {
		return
	}
	var result protocol.Response
	var err error
	switch req.Op {
	case "pair":
		result, err = c.newPairing()
	case "pair-cancel":
		// The TV app's Cancel: the words stop working at once.
		c.mu.Lock()
		c.endPairingLocked()
		c.mu.Unlock()
	case "computers":
		c.mu.Lock()
		result.Data, _ = json.Marshal(c.peers)
		c.mu.Unlock()
	case "forget":
		key := string(req.Message)
		c.streamMu.Lock()
		c.mu.Lock()
		old, found := c.peers[key]
		delete(c.peers, key)
		err = protocol.WriteState(filepath.Join(c.dir, "peers.json"), c.peers)
		if err != nil && found {
			c.peers[key] = old
		}
		if err == nil && c.workerOwner == key && c.worker != nil {
			_ = c.worker.Process.Signal(syscall.SIGTERM)
		}
		c.mu.Unlock()
		c.streamMu.Unlock()
	case "browsers":
		result.Data = c.browserList()
	case "browser-forget":
		err = c.forgetBrowser(string(req.Message))
	case "browser-origins":
		result.Data, err = c.setOrigins(req.Message)
	case "version":
		result.Data, _ = json.Marshal(map[string]string{"version": buildinfo.Version})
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
	key := protocol.PeerKey(conn.ConnectionState())
	var req protocol.Request
	if protocol.ReadJSON(conn, &req) != nil {
		return
	}
	conn.SetDeadline(time.Now().Add(protocol.ControlWait))
	if req.Op == "pair" {
		if err := c.pair(conn, req, key); err != nil {
			_ = writeResponse(conn, protocol.Response{}, err)
		}
		return
	}
	who := protocol.Fingerprint(key)
	c.mu.Lock()
	_, paired := c.peers[who]
	c.mu.Unlock()
	if !paired {
		_ = writeResponse(conn, protocol.Response{}, errors.New("computer is not paired"))
		return
	}
	if req.Op == "pointer-stream" {
		if err := c.openPointerSocket(ctx); err != nil {
			_ = writeResponse(conn, protocol.Response{}, err)
			return
		}
		_ = writeResponse(conn, protocol.Response{}, nil)
		for {
			// The client sends a keep-alive while the mouse is still.
			conn.SetDeadline(time.Now().Add(pointerStreamIdle))
			var move protocol.Request
			if protocol.ReadJSON(conn, &move) != nil || move.Op != "pointer" {
				return
			}
			conn.SetDeadline(time.Now().Add(protocol.ControlWait))
			hdmi := c.pointerForeground(ctx, nil)
			var err error
			moves := move.Absolute || move.Click || move.DX != 0 || move.DY != 0
			if move.Button != "" || (moves && !hdmi) {
				err = c.sendPointer(move)
			}
			// Tell the desktop whether the pointer applies to the picture.
			state := json.RawMessage(`{"hdmi":false}`)
			if hdmi {
				state = json.RawMessage(`{"hdmi":true}`)
			}
			_ = writeResponse(conn, protocol.Response{Data: state}, err)
		}
	}
	var result protocol.Response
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
	case "button":
		err = c.pressButton(ctx, req.Button)
	case "panel":
		method := "turnOffScreen"
		if req.On {
			method = "turnOnScreen"
		}
		_, err = luna(ctx, "com.webos.service.tvpower/power/"+method, nil)
	case "start", "start-capture":
		result, err = c.replaceStream(ctx, who, req, nil)
		// Starting playback is an explicit user action. Wake the display so
		// the TV UI and its pointer are visible even if the panel was idle.
		// A failed wake must not prevent streaming.
		if err == nil && req.Op == "start-capture" {
			if _, wakeErr := luna(ctx, "com.webos.service.tvpower/power/turnOnScreen", nil); wakeErr != nil {
				log.Printf("could not wake TV display before playback: %v", wakeErr)
			}
		}
	case "stop":
		err = c.stopWorker(ctx, who, req.Session)
	case "logs":
		result.Data, err = c.senderLog()
	case "report":
		result.Data, err = c.startReport(req)
	case "report-status":
		result.Data, err = c.reportStatus()
	default:
		err = errors.New("unknown woscap operation")
	}
	_ = writeResponse(conn, result, err)
}

func (c *controller) openPointerSocket(ctx context.Context) error {
	c.pointerMu.Lock()
	defer c.pointerMu.Unlock()
	if c.pointerSocket != nil {
		return nil
	}
	data, err := luna(ctx, "com.webos.service.networkinput/getPointerInputSocket", nil)
	if err != nil {
		return err
	}
	var reply struct {
		SocketPath string `json:"socketPath"`
	}
	if err := json.Unmarshal(data, &reply); err != nil || reply.SocketPath == "" {
		return errors.New("TV did not provide a pointer input socket")
	}
	address := &net.UnixAddr{Name: reply.SocketPath, Net: "unix"}
	socket, err := net.DialUnix("unix", nil, address)
	if err != nil {
		return fmt.Errorf("connect to TV pointer input: %w", err)
	}
	c.pointerSocket = socket
	// The position is unknown until the next absolute move pins the cursor.
	c.pointer = pointerState{}
	app, port, err := foregroundApp(ctx)
	c.pointerHDMI, c.pointerApp, c.pointerChecked = err == nil && port > 0, app, time.Now()
	return nil
}

// pointerForeground reports whether an HDMI input was in front at the last
// check, and starts a new check when that is more than a second old. When the
// app in front changes, the cursor is pinned again: webOS may have moved or
// hidden it, for example after a key on the TV's own remote. checked, when not
// nil, runs after a check this call started, so its result need not wait for
// the next call.
func (c *controller) pointerForeground(ctx context.Context, checked func()) bool {
	c.pointerMu.Lock()
	defer c.pointerMu.Unlock()
	if !c.pointerChecking && time.Since(c.pointerChecked) > pointerForegroundCheck {
		c.pointerChecking = true
		go func() {
			app, port, err := foregroundApp(ctx)
			if checked != nil {
				defer checked() // after the unlock below
			}
			c.pointerMu.Lock()
			defer c.pointerMu.Unlock()
			if err == nil {
				if app != c.pointerApp {
					c.pointer.known = false
				}
				c.pointerHDMI, c.pointerApp = port > 0, app
			}
			c.pointerChecked, c.pointerChecking = time.Now(), false
		}()
	}
	return c.pointerHDMI
}

func (c *controller) sendPointer(move protocol.Request) error {
	command := "type:click\n\n"
	if move.Button != "" {
		if !protocol.RemoteButtons[move.Button] {
			return errors.New("unknown remote button")
		}
		command = "type:button\nname:" + move.Button + "\n\n"
	} else if !move.Click {
		command = fmt.Sprintf("type:move\ndx:%d\ndy:%d\ndown:0\n\n", move.DX, move.DY)
	}
	c.pointerMu.Lock()
	defer c.pointerMu.Unlock()
	if c.pointerSocket == nil {
		return errors.New("TV pointer socket is closed")
	}
	if move.Absolute {
		return c.movePointerTo(move.X, move.Y)
	}
	if !move.Click && move.Button == "" {
		c.pointer.known = false // A relative move with webOS acceleration.
	}
	if err := c.writePointerMessage(command); err != nil {
		return err
	}
	if move.Button != "" && c.pointer.known {
		c.pointer.x, c.pointer.y = pointerCentreX, pointerCentreY
		c.pointer.afterButton = true
	}
	return nil
}

// writePointerMessage sends one length-prefixed message. The caller holds
// pointerMu and has checked that the socket is open.
func (c *controller) writePointerMessage(command string) error {
	payload := []byte(command)
	frame := append([]byte{byte(len(payload) >> 24), byte(len(payload) >> 16), byte(len(payload) >> 8), byte(len(payload))}, payload...)
	_ = c.pointerSocket.SetWriteDeadline(time.Now().Add(time.Second))
	if err := writePointerFrame(c.pointerSocket, frame); err != nil {
		c.pointerSocket.Close()
		c.pointerSocket = nil
		return fmt.Errorf("send TV pointer input: %w", err)
	}
	return nil
}

func writePointerFrame(socket *net.UnixConn, frame []byte) error {
	for len(frame) > 0 {
		n, err := socket.Write(frame)
		if err != nil {
			return err
		}
		frame = frame[n:]
	}
	return nil
}

func runServer(ctx context.Context, dir, assets, listen string, host bool) error {
	id, err := protocol.LoadIdentity(dir)
	if err != nil {
		return err
	}
	lock, err := os.OpenFile(filepath.Join(dir, "control.lock"), os.O_CREATE|os.O_RDWR, 0600)
	if err != nil {
		return err
	}
	defer lock.Close()
	if err := syscall.Flock(int(lock.Fd()), syscall.LOCK_EX|syscall.LOCK_NB); err != nil {
		return errors.New("woscap control service is already running")
	}
	c := &controller{host: host, id: id, dir: dir, assets: assets, peers: map[string]protocol.Peer{},
		browserPort: mustPort(browserControlPort), callbackPort: mustPort(browserCallbackPort)}
	if err := protocol.ReadState(filepath.Join(dir, "peers.json"), &c.peers); err != nil && !os.IsNotExist(err) {
		return err
	}
	if c.peers == nil {
		return errors.New("invalid pairing state")
	}
	if err := c.loadBrowsers(); err != nil {
		return err
	}
	c.bindHost, _, err = net.SplitHostPort(listen)
	if err != nil {
		return err
	}
	// Browsers are optional: without a set clock or a free port, native
	// clients still work.
	if c.transport, err = openTransport(dir, id, false); err != nil {
		log.Printf("Browser access unavailable: %v", err)
		c.transport = nil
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
	lan, err := tls.Listen("tcp4", listen, protocol.TLSConfig(id, protocol.ControlALPN, true, nil))
	if err != nil {
		return err
	}
	defer lan.Close()
	installedState, err := os.Stat(dir)
	if err != nil {
		return err
	}
	if port := lan.Addr().(*net.TCPAddr).Port; lan.Addr().(*net.TCPAddr).IP.IsUnspecified() {
		name := "woscap " + protocol.Fingerprint(id.Public())[:8]
		advert, err := zeroconf.Register(name, protocol.Discovery, "local.", port, append([]string{"v=1", "id=" + protocol.Fingerprint(id.Public())}, addressTXT()...), nil)
		if err == nil {
			defer advert.Shutdown()
		} else {
			log.Print("Discovery unavailable: ", err)
		}
		if host, err := startMDNSHost(ctx); err == nil {
			c.mu.Lock()
			c.hostName = host.Name()
			c.interfaceHosts = map[string]string{}
			for iface := range host.interfaces {
				c.interfaceHosts[iface] = host.InterfaceName(iface)
				log.Printf("Host name %s for %s", host.InterfaceName(iface), iface)
			}
			c.mu.Unlock()
			log.Printf("Host name %s", host.Name())
		} else {
			log.Print("Host name unavailable: ", err)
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
	go c.restartWhenReplaced(ctx)
	if c.transport != nil {
		c.mu.Lock()
		c.openCallbackLocked()
		c.mu.Unlock()
		go func() {
			if err := c.serveBrowsers(ctx); err != nil {
				log.Printf("Browser access unavailable: %v", err)
			}
		}()
		go func() {
			// Keep the certificate schedule three months ahead. Check every
			// minute until the clock is set, then every six hours.
			wait := time.Minute
			for {
				select {
				case <-ctx.Done():
					return
				case <-time.After(wait):
					if err := c.transport.ensure(time.Now()); err != nil {
						log.Printf("Browser certificates: %v", err)
						wait = time.Minute
					} else {
						wait = 6 * time.Hour
					}
				}
			}
		}()
	}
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
	cmd := exec.CommandContext(callCtx, lunaSendExecutable(), "-n", "1", "-w", "5000", "luna://"+method, string(data))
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

// webOS app services can run with a minimal PATH that omits /usr/bin, even
// though luna-send is installed there on the TV. Prefer PATH for development
// and tests, then check the standard system locations used by webOS.
func lunaSendExecutable() string {
	if path, err := exec.LookPath("luna-send"); err == nil {
		return path
	}
	for _, path := range []string{"/usr/bin/luna-send", "/usr/sbin/luna-send", "/bin/luna-send"} {
		if info, err := os.Stat(path); err == nil && info.Mode().IsRegular() && info.Mode()&0111 != 0 {
			return path
		}
	}
	return "luna-send"
}

func validateStreamRequest(req protocol.Request) error {
	if len(req.Session) != 16 {
		return errors.New("invalid stream session ID")
	}
	if req.Input != 0 {
		return errors.New("Select the HDMI input on the TV, then start playback.")
	}
	_, err := senderArgs(req, "", 0)
	return err
}

func (c *controller) replaceStream(ctx context.Context, who string, req protocol.Request, browser *browserMedia) (protocol.Response, error) {
	if err := validateStreamRequest(req); err != nil {
		return protocol.Response{}, err
	}
	c.streamMu.Lock()
	defer c.streamMu.Unlock()
	if err := ctx.Err(); err != nil {
		return protocol.Response{}, err
	}
	c.mu.Lock()
	_, paired := c.peers[who]
	if browser != nil {
		record, found := c.browsers[strings.TrimPrefix(who, "browser:")]
		paired = found && record.Origin == browser.Origin
	}
	c.mu.Unlock()
	if !paired {
		return protocol.Response{}, errors.New("stream owner is no longer paired")
	}
	if reportRunning() {
		return protocol.Response{}, errors.New("The TV is running the diagnostic. Try again when it has finished.")
	}
	// Before the current stream stops, so a refusal leaves it playing.
	if problem := c.modeProblem(req.Codec); problem != "" {
		return protocol.Response{}, errors.New(problem)
	}
	if err := c.stopWorkerLocked(ctx, "", nil); err != nil {
		return protocol.Response{}, err
	}
	if err := ctx.Err(); err != nil {
		return protocol.Response{}, err
	}
	return c.startWorker(ctx, who, req, browser)
}

// startWorker runs with streamMu held after the previous worker has exited.
func (c *controller) startWorker(ctx context.Context, who string, req protocol.Request, browser *browserMedia) (protocol.Response, error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	executable := installed(c.assets, "woscap-worker")
	if c.host {
		// The host binary can exercise the entire protocol in the local smoke test.
		var err error
		executable, err = os.Executable()
		if err != nil {
			return protocol.Response{}, err
		}
	}
	cmd := exec.Command(executable, "worker", c.dir, c.assets)
	cmd.SysProcAttr = &syscall.SysProcAttr{Pdeathsig: syscall.SIGTERM}
	logFile, err := os.OpenFile(filepath.Join(c.dir, "sender.log"), os.O_CREATE|os.O_WRONLY|os.O_TRUNC, 0600)
	if err != nil {
		return protocol.Response{}, err
	}
	cmd.Stderr = &boundedLog{file: logFile}
	input, err := cmd.StdinPipe()
	if err != nil {
		logFile.Close()
		return protocol.Response{}, err
	}
	output, err := cmd.StdoutPipe()
	if err != nil {
		input.Close()
		logFile.Close()
		return protocol.Response{}, err
	}
	if err := cmd.Start(); err != nil {
		input.Close()
		output.Close()
		logFile.Close()
		return protocol.Response{}, err
	}
	done := make(chan error, 1)
	c.worker, c.workerOwner, c.workerDone = cmd, who, done
	c.workerSession = req.Session
	// Read the single readiness response before reaping the process and closing its stdout.
	ready := make(chan protocol.Response, 1)
	go func() {
		var reply protocol.Response
		if err := protocol.ReadJSON(output, &reply); err != nil {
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
	// A failing startup may still have a live process. Reap it before the
	// next replacement can acquire streamMu.
	abort := func() {
		_ = cmd.Process.Kill()
		<-done
		c.worker, c.workerOwner, c.workerDone = nil, "", nil
		c.workerSession = nil
	}
	err = protocol.SendJSON(input, workerConfig{Request: req, Peer: who, Browser: browser})
	_ = input.Close()
	if err != nil {
		abort()
		return protocol.Response{}, err
	}
	select {
	case reply := <-ready:
		if reply.Error != "" {
			abort()
			return protocol.Response{}, errors.New(reply.Error)
		}
		return reply, nil
	case <-ctx.Done():
	case <-time.After(5 * time.Second):
	}
	abort()
	return protocol.Response{}, errors.New("streaming process did not open its listener")
}

func (c *controller) stopWorker(ctx context.Context, who string, session []byte) error {
	c.streamMu.Lock()
	defer c.streamMu.Unlock()
	return c.stopWorkerLocked(ctx, who, session)
}

func (c *controller) stopWorkerLocked(ctx context.Context, who string, session []byte) error {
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
	_, port, err := foregroundApp(ctx)
	return port, err
}

// foregroundApp returns the app in front, and its HDMI port when it is an HDMI
// input (0 otherwise).
func foregroundApp(ctx context.Context) (string, int, error) {
	out, err := luna(ctx, "com.webos.applicationManager/getForegroundAppInfo", nil)
	if err != nil {
		return "", 0, fmt.Errorf("Could not determine the current TV input: %w", err)
	}
	var info struct {
		AppID string `json:"appId"`
	}
	if err := json.Unmarshal(out, &info); err != nil {
		return "", 0, err
	}
	match := protocol.HDMIName.FindStringSubmatch(info.AppID)
	if len(match) == 0 {
		return info.AppID, 0, nil
	}
	port, err := strconv.Atoi(match[1])
	return info.AppID, port, err
}

const hdmiUnavailable = "No current HDMI input to capture."

func currentHDMI(ctx context.Context) (int, error) {
	port, err := foregroundHDMI(ctx)
	if err == nil && port == 0 {
		err = errors.New(hdmiUnavailable)
	}
	return port, err
}

func readHDMIInputs(ctx context.Context) ([]protocol.HDMIInput, error) {
	data, err := luna(ctx, "com.webos.service.eim/getAllInputStatus", nil)
	if err != nil {
		return nil, fmt.Errorf("Could not read HDMI inputs: %w", err)
	}
	var status protocol.HDMISnapshot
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
	return json.Marshal(protocol.HDMISnapshot{Current: port, Devices: inputs})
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
