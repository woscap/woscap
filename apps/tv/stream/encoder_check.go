package stream

// Encoder and capture checks for the TV report (docs/tv-capabilities.md).
// woscap-probe --checks runs "woscap-worker check ASSETS NAME" once per check,
// each in its own process. An encoder gets generated moving pictures through
// the capture ring, with the arguments a real stream uses. A capture check
// counts the pictures the installed capture program writes into the ring. No
// picture is saved or leaves the TV.
//
// The last line is "result: ...". It says what was measured, not whether the
// picture looks right: only a person watching a stream can tell that.

import (
	"bytes"
	"context"
	"encoding/binary"
	"errors"
	"fmt"
	"image/jpeg"
	"io"
	"math/rand"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"sync/atomic"
	"syscall"
	"time"
	"unsafe"

	"golang.org/x/sys/unix"

	"woscap/internal/protocol"
)

// The shared ring's layout: tools/diagnostics/x264-shared/frame-ring.h, 1080p.
const (
	ringWidth      = 1920
	ringHeight     = 1080
	ringSlots      = 3
	ringPicture    = ringWidth * ringHeight * 3 / 2
	ringHeader     = 24
	ringSlotHeader = 16
	ringSlotBytes  = ringSlotHeader + ringPicture
	ringBytes      = ringHeader + ringSlots*ringSlotBytes
	ringMagic      = 0x54565358

	ringFree    = 0
	ringWriting = 1
	ringReady   = 2
	ringReading = 3
)

// The encoders the report tries, by the name woscap-probe uses.
var checkedEncoders = map[string]protocol.Request{
	"jpeg-tiles":    {Codec: "mjpeg-tiles-adaptive", Quality: 80, Bitrate: 40},
	"mjpeg":         {Codec: "mjpeg", Quality: 50, Bitrate: 40},
	"h264-gpu":      {Codec: "h264-gpu-60", Quality: 50, Bitrate: 40},
	"h264-software": {Codec: "h264-software-60", Quality: 50, Bitrate: 40},
}

const (
	checkFPS     = 60
	checkStart   = 10 * time.Second // GPU setup compiles shaders
	checkWarmup  = time.Second
	checkMeasure = 3 * time.Second
	checkLimit   = 25 * time.Second
)

type captureRing struct{ mem []byte }

func openRing(path string) (*captureRing, error) {
	file, err := os.OpenFile(path, os.O_RDWR, 0)
	if err != nil {
		return nil, err
	}
	defer file.Close()
	info, err := file.Stat()
	if err != nil {
		return nil, err
	}
	if info.Size() != ringBytes {
		return nil, fmt.Errorf("the capture ring has %d bytes, expected %d", info.Size(), ringBytes)
	}
	mem, err := unix.Mmap(int(file.Fd()), 0, ringBytes, unix.PROT_READ|unix.PROT_WRITE, unix.MAP_SHARED)
	return &captureRing{mem}, err
}

func (r *captureRing) close() { _ = unix.Munmap(r.mem) }

// The header's fields, then each slot's state and sequence, are 32-bit words.
func (r *captureRing) word(offset int) *uint32 { return (*uint32)(unsafe.Pointer(&r.mem[offset])) }
func (r *captureRing) magic() *uint32          { return r.word(0) }
func (r *captureRing) sequence() *uint32       { return r.word(4) }
func (r *captureRing) wake() *uint32           { return r.word(8) }
func (r *captureRing) stopped() *uint32        { return r.word(20) }
func (r *captureRing) state(slot int) *uint32  { return r.word(ringHeader + slot*ringSlotBytes) }
func (r *captureRing) slot(slot int) []byte {
	start := ringHeader + slot*ringSlotBytes
	return r.mem[start : start+ringSlotBytes]
}

// publish hands one picture to the encoder, as the capture program does. It
// returns false when every slot is busy.
func (r *captureRing) publish(number uint32, fill func(picture []byte)) bool {
	atomic.StoreUint32(r.sequence(), number)
	for i := 0; i < ringSlots; i++ {
		if !atomic.CompareAndSwapUint32(r.state(i), ringFree, ringWriting) {
			continue
		}
		slot := r.slot(i)
		fill(slot[ringSlotHeader:])
		var now unix.Timespec
		_ = unix.ClockGettime(unix.CLOCK_MONOTONIC, &now)
		// Both processes are little-endian ARM (or x86 in tests).
		binary.LittleEndian.PutUint64(slot[8:], uint64(now.Nano()/1000))
		atomic.StoreUint32((*uint32)(unsafe.Pointer(&slot[4])), number)
		atomic.StoreUint32(r.state(i), ringReady)
		atomic.StoreUint32(r.wake(), number)
		const futexWake = 1
		_, _, _ = unix.Syscall(unix.SYS_FUTEX, uintptr(unsafe.Pointer(r.wake())), futexWake, 1)
		return true
	}
	return false
}

// testPicture is a wide generated picture that slides sideways: soft shading,
// texture and hard edges, the same on every TV. Everything moves in every
// picture, which is harder than most games and much harder than a menu.
type testPicture struct{ luma, chroma []byte }

const testWidth = 2 * ringWidth

func newTestPicture() *testPicture {
	random := rand.New(rand.NewSource(1))
	p := &testPicture{make([]byte, testWidth*ringHeight), make([]byte, testWidth*ringHeight/2)}
	const block = 120
	across, down := testWidth/block, ringHeight/block
	shade, texture, tint := make([]int, across*down), make([]int, across*down), make([]byte, 2*across*down)
	for i := range shade {
		shade[i], texture[i] = 50+random.Intn(130), []int{0, 0, 3, 8}[random.Intn(4)]
		tint[2*i], tint[2*i+1] = byte(98+random.Intn(60)), byte(98+random.Intn(60))
	}
	for y := 0; y < ringHeight; y++ {
		for x := 0; x < testWidth; x++ {
			b := y/block*across + x/block
			value := shade[b] + x%block/4 + y%block/6
			if texture[b] > 0 {
				value += random.Intn(2*texture[b]+1) - texture[b]
			}
			p.luma[y*testWidth+x] = byte(value)
		}
	}
	for y := 0; y < ringHeight/2; y++ {
		for x := 0; x < testWidth; x++ {
			p.chroma[y*testWidth+x] = tint[2*(y*2/block*across+x/block)+x%2]
		}
	}
	return p
}

func (p *testPicture) draw(number uint32, picture []byte) {
	shift := int(number) * 4 % ringWidth
	for y := 0; y < ringHeight; y++ {
		copy(picture[y*ringWidth:(y+1)*ringWidth], p.luma[y*testWidth+shift:])
	}
	chroma := picture[ringWidth*ringHeight:]
	for y := 0; y < ringHeight/2; y++ {
		copy(chroma[y*ringWidth:(y+1)*ringWidth], p.chroma[y*testWidth+shift:])
	}
}

// pictureCounter reassembles the senders' packets: sequence, picture length
// and offset as big-endian words, then the payload (docs/protocol.md).
type pictureCounter struct {
	partial  map[uint32]*partialPicture // parallel workers interleave packets
	last     []byte
	complete int
	bytes    uint64
}

type partialPicture struct {
	data []byte
	have int
}

func (p *pictureCounter) packet(data []byte) bool {
	if len(data) <= 12 {
		return false
	}
	sequence, length, offset := binary.BigEndian.Uint32(data), binary.BigEndian.Uint32(data[4:]), binary.BigEndian.Uint32(data[8:])
	if length == 0 || length > 4<<20 || offset >= length {
		return false
	}
	picture := p.partial[sequence]
	if picture == nil || len(picture.data) != int(length) {
		for old := range p.partial {
			if old+8 < sequence {
				delete(p.partial, old)
			}
		}
		picture = &partialPicture{data: make([]byte, length)}
		p.partial[sequence] = picture
	}
	picture.have += copy(picture.data[offset:], data[12:])
	if picture.have < len(picture.data) {
		return false
	}
	delete(p.partial, sequence)
	p.last = picture.data
	p.complete++
	p.bytes += uint64(length)
	return true
}

// startChecked runs a program for a check. Its messages go to a file, so the
// report can quote the end of them when something fails.
func startChecked(ctx context.Context, dir, path string, env []string, args ...string) (done <-chan error, said func() string, err error) {
	logPath := filepath.Join(dir, filepath.Base(path)+".log")
	logFile, err := os.Create(logPath)
	if err != nil {
		return nil, nil, err
	}
	cmd := exec.CommandContext(ctx, path, args...)
	cmd.Env = append(os.Environ(), env...)
	cmd.Stdout, cmd.Stderr = logFile, logFile
	cmd.SysProcAttr = &syscall.SysProcAttr{Pdeathsig: syscall.SIGKILL}
	cmd.Cancel = func() error { return cmd.Process.Signal(syscall.SIGTERM) }
	cmd.WaitDelay = 3 * time.Second
	err = cmd.Start()
	logFile.Close()
	if err != nil {
		return nil, nil, err
	}
	exited := make(chan error, 1)
	go func() { exited <- cmd.Wait() }()
	return exited, func() string {
		data, _ := os.ReadFile(logPath)
		lines := strings.Split(strings.TrimSpace(string(data)), "\n")
		if len(lines) > 4 {
			lines = lines[len(lines)-4:]
		}
		text := strings.ReplaceAll(strings.Join(lines, " | "), dir, "")
		if len(text) > 600 {
			text = text[len(text)-600:]
		}
		return text
	}, nil
}

func failed(reason, said string) string {
	if said != "" {
		return "failed: " + reason + ": " + said
	}
	return "failed: " + reason
}

func rate(pictures, want float64) string {
	switch {
	case pictures < 5:
		return "failed: "
	case pictures < want*0.75:
		return "too slow: "
	default:
		return "works: "
	}
}

// checkEncoder runs one installed encoder and describes what it produced.
func checkEncoder(ctx context.Context, assets, name string, out io.Writer) string {
	req, ok := checkedEncoders[name]
	if !ok {
		return "not checked: unknown encoder"
	}
	binary := installed(assets, modes[req.Codec].sender)
	if !fileExists(binary) {
		return "not checked: this encoder is not installed"
	}
	if problem := cannotRun(binary); problem != "" {
		return "unsupported: " + problem
	}
	dir, err := os.MkdirTemp("", "woscap-check-")
	if err != nil {
		return failed(err.Error(), "")
	}
	defer os.RemoveAll(dir)
	ringPath := filepath.Join(dir, "capture")
	if err := os.WriteFile(ringPath, nil, 0600); err != nil {
		return failed(err.Error(), "")
	}
	udp, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		return failed(err.Error(), "")
	}
	defer udp.Close()
	enlargeReceiveBuffer(udp, 4<<20)
	args, err := senderArgs(req, ringPath, udp.LocalAddr().(*net.UDPAddr).Port)
	if err != nil {
		return failed(err.Error(), "")
	}
	source := newTestPicture()

	ctx, cancel := context.WithCancel(ctx)
	// Pacing would measure the network limit. This measures the encoder.
	exited, said, err := startChecked(ctx, dir, binary, append(senderEnv(req), "WOSCAP_PACE_MBPS=900"), args...)
	if err != nil {
		cancel()
		return failed("could not start", err.Error())
	}
	stopped := false
	defer func() {
		cancel()
		if !stopped {
			<-exited
		}
	}()

	var ring *captureRing
	deadline := time.Now().Add(checkStart)
	for ring == nil {
		select {
		case err := <-exited:
			stopped = true
			return failed(fmt.Sprintf("stopped while starting (%v)", err), said())
		case <-ctx.Done():
			return failed("did not finish in time", said())
		case <-time.After(20 * time.Millisecond):
		}
		if info, err := os.Stat(ringPath); err == nil && info.Size() > 0 {
			opened, err := openRing(ringPath)
			if err != nil {
				return failed(err.Error(), "")
			}
			if atomic.LoadUint32(opened.magic()) == ringMagic {
				ring = opened
				break
			}
			opened.close()
		}
		if time.Now().After(deadline) {
			return failed("did not become ready", said())
		}
	}
	defer ring.close()

	// Feed pictures until this function returns.
	feeding, stopFeeding := context.WithCancel(ctx)
	fed := make(chan struct{})
	var offered atomic.Int64
	go func() {
		defer close(fed)
		tick := time.NewTicker(time.Second / checkFPS)
		defer tick.Stop()
		for number := uint32(1); ; number++ {
			select {
			case <-feeding.Done():
				return
			case <-tick.C:
				ring.publish(number, func(picture []byte) { source.draw(number, picture) })
				offered.Add(1)
			}
		}
	}()
	defer func() { stopFeeding(); <-fed }()

	pictures := &pictureCounter{partial: map[uint32]*partialPicture{}}
	packet := make([]byte, protocol.MaxMediaPacket)
	var began, measureFrom time.Time
	var offeredFrom int64
	ready := time.Now()
	for measureFrom.IsZero() || time.Since(measureFrom) < checkMeasure {
		_ = udp.SetReadDeadline(time.Now().Add(200 * time.Millisecond))
		n, _, err := udp.ReadFromUDP(packet)
		if err == nil && pictures.packet(packet[:n]) && began.IsZero() {
			began = time.Now()
		}
		if measureFrom.IsZero() && !began.IsZero() && time.Since(began) >= checkWarmup {
			measureFrom = time.Now()
			offeredFrom = offered.Load()
			pictures.complete, pictures.bytes = 0, 0
		}
		select {
		case err := <-exited:
			stopped = true
			return failed(fmt.Sprintf("stopped while encoding (%v)", err), said())
		default:
		}
		if ctx.Err() != nil {
			return failed("did not finish in time", said())
		}
		if began.IsZero() && time.Since(ready) > checkStart {
			return failed("no picture came out", said())
		}
	}
	seconds := time.Since(measureFrom).Seconds()
	fps := float64(pictures.complete) / seconds
	fmt.Fprintf(out, "first_picture: %d ms\n", began.Sub(ready).Milliseconds())
	fmt.Fprintf(out, "offered: %.1f pictures per second\n", float64(offered.Load()-offeredFrom)/seconds)
	fmt.Fprintf(out, "encoded: %.1f pictures per second\n", fps)
	if pictures.complete > 0 {
		fmt.Fprintf(out, "picture_size: %d bytes, %.1f Mb/s\n", pictures.bytes/uint64(pictures.complete),
			float64(pictures.bytes)*8/seconds/1e6)
	}
	if message := said(); message != "" {
		fmt.Fprintf(out, "encoder_log: %s\n", message)
	}
	if name == "mjpeg" && pictures.last != nil {
		decoded, err := jpeg.DecodeConfig(bytes.NewReader(pictures.last))
		if err == nil {
			_, err = jpeg.Decode(bytes.NewReader(pictures.last))
		}
		if err != nil || decoded.Width != ringWidth || decoded.Height != ringHeight {
			return failed(fmt.Sprintf("the picture does not decode (%dx%d, %v)", decoded.Width, decoded.Height, err), "")
		}
		fmt.Fprintln(out, "picture: decodes")
	} else {
		fmt.Fprintln(out, "picture: not checked")
	}
	return rate(fps, checkFPS) + fmt.Sprintf("%.0f of %d pictures per second", fps, checkFPS)
}

// checkCapture counts the pictures the installed capture program delivers.
func checkCapture(ctx context.Context, assets string, hdmi bool, out io.Writer) string {
	fps, mode := checkFPS, "keep-ring"
	if hdmi {
		port, err := readyHDMI(ctx)
		if err != nil {
			return "not checked: " + err.Error()
		}
		if port == 0 {
			return "not checked: show an HDMI input with a picture, then run the diagnostic again"
		}
	} else {
		fps, mode = 30, "ui-framebuffer"
	}
	program := os.Getenv("WOSCAP_CAPTURE_EXECUTABLE")
	if program == "" {
		program = filepath.Join(assets, "woscapd")
	}
	dir, err := os.MkdirTemp("", "woscap-check-")
	if err != nil {
		return failed(err.Error(), "")
	}
	defer os.RemoveAll(dir)
	path := filepath.Join(dir, "capture")
	// An encoder normally creates the ring.
	if err := os.WriteFile(path, nil, 0600); err == nil {
		err = errors.Join(os.Truncate(path, ringBytes), os.Chmod(path, 0666))
	}
	if err != nil {
		return failed(err.Error(), "")
	}
	ring, err := openRing(path)
	if err != nil {
		return failed(err.Error(), "")
	}
	defer ring.close()
	atomic.StoreUint32(ring.magic(), ringMagic)

	ctx, cancel := context.WithCancel(ctx)
	exited, said, err := startChecked(ctx, dir, program, nil, path, strconv.Itoa(fps), mode)
	if err != nil {
		cancel()
		return failed("could not start", err.Error())
	}
	stopped := false
	defer func() {
		cancel()
		if !stopped {
			<-exited
		}
	}()
	start := time.Now()
	var first time.Time
	count, darkest, brightest := 0, byte(255), byte(0)
	for first.IsZero() || time.Since(first) < checkMeasure {
		for i := 0; i < ringSlots; i++ {
			if !atomic.CompareAndSwapUint32(ring.state(i), ringReady, ringReading) {
				continue
			}
			if first.IsZero() {
				first = time.Now()
			} else {
				count++
			}
			luma := ring.slot(i)[ringSlotHeader : ringSlotHeader+ringWidth*ringHeight]
			for at := 0; at < len(luma); at += 997 {
				darkest, brightest = min(darkest, luma[at]), max(brightest, luma[at])
			}
			atomic.StoreUint32(ring.state(i), ringFree)
		}
		select {
		case err := <-exited:
			stopped = true
			return failed(fmt.Sprintf("capture stopped (%v)", err), said())
		case <-ctx.Done():
			return failed("did not finish in time", said())
		case <-time.After(2 * time.Millisecond):
		}
		if first.IsZero() && time.Since(start) > checkStart/2 {
			return failed("no picture arrived", said())
		}
	}
	got := float64(count) / time.Since(first).Seconds()
	fmt.Fprintf(out, "captured: %.1f pictures per second\n", got)
	if message := said(); message != "" {
		fmt.Fprintf(out, "capture_log: %s\n", message)
	}
	// Protected sources are captured as black.
	if int(brightest)-int(darkest) < 4 {
		fmt.Fprintf(out, "picture: one flat colour (luma %d)\n", darkest)
		return fmt.Sprintf("unclear: %.0f pictures per second, but all one colour. The source may be blank or copy protected", got)
	}
	fmt.Fprintln(out, "picture: has content")
	return rate(got, float64(fps)) + fmt.Sprintf("%.0f of %d pictures per second", got, fps)
}

// runCheck does one check while holding the capture lock, so it never runs
// beside a stream, a deployment or a development test.
func runCheck(ctx context.Context, assets, name string, lock func(context.Context) (func(), error), out io.Writer) {
	ctx, cancel := context.WithTimeout(ctx, checkLimit)
	defer cancel()
	result := ""
	if release, err := lock(ctx); err != nil {
		result = "not checked: " + err.Error()
	} else {
		switch name {
		case "hdmi", "ui":
			result = checkCapture(ctx, assets, name == "hdmi", out)
		default:
			result = checkEncoder(ctx, assets, name, out)
		}
		release()
	}
	fmt.Fprintln(out, "result: "+strings.ReplaceAll(result, "\n", " "))
}
