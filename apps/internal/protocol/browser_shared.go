package protocol

// Types and helpers shared by the PC browser bridge (browser_bridge.go) and
// the TV's own browser endpoint (browser_tv.go). Both speak the same JSON
// lines to the page, so one page works with either.

import (
	"encoding/json"
	"sync"
)

// Codecs the browser player can decode: GPU H.264 through WebCodecs, and
// fixed MJPEG and adaptive JPEG tiles through its WebAssembly JPEG decoder
// (web/tiles.js).
var BrowserCodecs = map[string]bool{"h264-gpu-60": true, "mjpeg": true, "mjpeg-tiles-adaptive": true, Wavelet: true, Wavelet1440p: true, Wavelet1440p60: true}

type BrowserMessage struct {
	Op      string `json:"op"`
	Token   string `json:"token,omitempty"`
	Codec   string `json:"codec,omitempty"`
	Bitrate int    `json:"bitrate,omitempty"`
	Quality int    `json:"quality,omitempty"`
	Audio   bool   `json:"audio,omitempty"`
	Button  string `json:"button,omitempty"`

	CaptureTiming bool `json:"captureTiming,omitempty"`

	// Pointer position in the TV's 1920x1080 UI coordinates, or a click.
	X     int  `json:"x,omitempty"`
	Y     int  `json:"y,omitempty"`
	Click bool `json:"click,omitempty"`
	Input int  `json:"input,omitempty"`
	On    bool `json:"on,omitempty"`

	// Pairing and sign-in with the TV (browser_tv.go).
	Start     Base64URL   `json:"start,omitempty"`   // CPace first message
	Confirm   Base64URL   `json:"confirm,omitempty"` // CPace confirmation
	SID       Base64URL   `json:"sid,omitempty"`
	Key       Base64URL   `json:"key,omitempty"` // the browser's P-256 key, SPKI
	Name      string      `json:"name,omitempty"`
	Browser   string      `json:"browser,omitempty"` // hex SHA-256 of Key
	Nonce     Base64URL   `json:"nonce,omitempty"`
	Pins      []Base64URL `json:"pins,omitempty"` // certificate hashes the browser pinned
	Signature Base64URL   `json:"signature,omitempty"`
	Ticket    Base64URL   `json:"ticket,omitempty"` // media session ticket
}

// browserEvent reports to the page. Error ends the stream; Notice does not.
type BrowserEvent struct {
	State      string          `json:"state,omitempty"`
	Input      int             `json:"input,omitempty"`
	Error      string          `json:"error,omitempty"`
	Notice     string          `json:"notice,omitempty"`
	Pointer    string          `json:"pointer,omitempty"`
	Inputs     json.RawMessage `json:"inputs,omitempty"`
	On         *bool           `json:"on,omitempty"`
	Sent       uint64          `json:"sent,omitempty"`
	Dropped    uint64          `json:"dropped,omitempty"`
	RelayMaxUs uint64          `json:"relayMaxUs,omitempty"`
	// What this TV can do beyond the first browser release, sent with
	// "ready". The page offers only what is listed (docs/compatibility.md).
	Features []string `json:"features,omitempty"`
	// The codecs this TV can stream, and why it cannot stream the others,
	// sent with "ready". TVs from before 0.2.19 send neither.
	Modes       []string          `json:"modes,omitempty"`
	Unavailable map[string]string `json:"unavailable,omitempty"`
	// Progress and result of the diagnostic, with State "report".
	Report *ReportState `json:"report,omitempty"`
	// A line for the page's event log; logLine also prints it here.
	Log string `json:"log,omitempty"`

	// Pairing and sign-in with the TV (browser_tv.go).
	Reply        Base64URL    `json:"reply,omitempty"`
	TV           Base64URL    `json:"tv,omitempty"`
	TVName       string       `json:"tvName,omitempty"`
	TVVersion    string       `json:"tvVersion,omitempty"`
	Nonce        Base64URL    `json:"nonce,omitempty"`
	Signature    Base64URL    `json:"signature,omitempty"`
	Certificates []CertRecord `json:"certificates,omitempty"`
	Unpaired     bool         `json:"unpaired,omitempty"`
	// Where the stream's media session waits, and its single-use ticket.
	Port   int       `json:"port,omitempty"`
	Ticket Base64URL `json:"ticket,omitempty"`
}

// pointerQueue holds what the browser wants the TV pointer to do. Moves
// coalesce: only the newest position waits while the TV answers the
// previous message. Clicks and buttons keep their order, and a click first
// takes any pending move with it, so it lands where the user clicked.
type PointerQueue struct {
	mu     sync.Mutex
	open   bool
	target *Request
	queue  []Request
	Wake   chan struct{}
}

func NewPointerQueue() *PointerQueue { return &PointerQueue{Wake: make(chan struct{}, 1)} }

func (p *PointerQueue) signal() {
	select {
	case p.Wake <- struct{}{}:
	default:
	}
}

func (p *PointerQueue) Move(x, y int) {
	p.mu.Lock()
	defer p.mu.Unlock()
	if !p.open {
		return
	}
	p.target = &Request{Absolute: true, X: x, Y: y}
	p.signal()
}

// push queues a click or button. It returns false when no pointer stream
// is open.
func (p *PointerQueue) Push(item Request) bool {
	p.mu.Lock()
	defer p.mu.Unlock()
	if !p.open || len(p.queue) >= 16 {
		return p.open
	}
	if item.Click && p.target != nil {
		p.queue = append(p.queue, *p.target)
		p.target = nil
	}
	p.queue = append(p.queue, item)
	p.signal()
	return true
}

func (p *PointerQueue) Next() (Request, bool) {
	p.mu.Lock()
	defer p.mu.Unlock()
	if len(p.queue) > 0 {
		item := p.queue[0]
		p.queue = p.queue[1:]
		return item, true
	}
	if p.target != nil {
		item := *p.target
		p.target = nil
		return item, true
	}
	return Request{}, false
}

func (p *PointerQueue) SetOpen(open bool) {
	p.mu.Lock()
	defer p.mu.Unlock()
	p.open = open
	p.target, p.queue = nil, nil
}
