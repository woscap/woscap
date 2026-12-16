package main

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
var browserCodecs = map[string]bool{"h264-gpu-60": true, "mjpeg": true, "mjpeg-tiles-adaptive": true, wavelet: true, wavelet1440p: true}

type browserMessage struct {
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
	Start     b64u   `json:"start,omitempty"`   // CPace first message
	Confirm   b64u   `json:"confirm,omitempty"` // CPace confirmation
	SID       b64u   `json:"sid,omitempty"`
	Key       b64u   `json:"key,omitempty"` // the browser's P-256 key, SPKI
	Name      string `json:"name,omitempty"`
	Browser   string `json:"browser,omitempty"` // hex SHA-256 of Key
	Nonce     b64u   `json:"nonce,omitempty"`
	Pins      []b64u `json:"pins,omitempty"` // certificate hashes the browser pinned
	Signature b64u   `json:"signature,omitempty"`
	Ticket    b64u   `json:"ticket,omitempty"` // media session ticket
}

// browserEvent reports to the page. Error ends the stream; Notice does not.
type browserEvent struct {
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
	// Progress and result of the diagnostic, with State "report".
	Report *reportState `json:"report,omitempty"`
	// A line for the page's event log; logLine also prints it here.
	Log string `json:"log,omitempty"`

	// Pairing and sign-in with the TV (browser_tv.go).
	Reply        b64u         `json:"reply,omitempty"`
	TV           b64u         `json:"tv,omitempty"`
	TVName       string       `json:"tvName,omitempty"`
	TVVersion    string       `json:"tvVersion,omitempty"`
	Nonce        b64u         `json:"nonce,omitempty"`
	Signature    b64u         `json:"signature,omitempty"`
	Certificates []certRecord `json:"certificates,omitempty"`
	Unpaired     bool         `json:"unpaired,omitempty"`
	// Where the stream's media session waits, and its single-use ticket.
	Port   int  `json:"port,omitempty"`
	Ticket b64u `json:"ticket,omitempty"`
}

// pointerQueue holds what the browser wants the TV pointer to do. Moves
// coalesce: only the newest position waits while the TV answers the
// previous message. Clicks and buttons keep their order, and a click first
// takes any pending move with it, so it lands where the user clicked.
type pointerQueue struct {
	mu     sync.Mutex
	open   bool
	target *request
	queue  []request
	wake   chan struct{}
}

func newPointerQueue() *pointerQueue { return &pointerQueue{wake: make(chan struct{}, 1)} }

func (p *pointerQueue) signal() {
	select {
	case p.wake <- struct{}{}:
	default:
	}
}

func (p *pointerQueue) move(x, y int) {
	p.mu.Lock()
	defer p.mu.Unlock()
	if !p.open {
		return
	}
	p.target = &request{Absolute: true, X: x, Y: y}
	p.signal()
}

// push queues a click or button. It returns false when no pointer stream
// is open.
func (p *pointerQueue) push(item request) bool {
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

func (p *pointerQueue) next() (request, bool) {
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
	return request{}, false
}

func (p *pointerQueue) setOpen(open bool) {
	p.mu.Lock()
	defer p.mu.Unlock()
	p.open = open
	p.target, p.queue = nil, nil
}
