package stream

import (
	"bytes"
	"context"
	"encoding/binary"
	"errors"
	"image"
	"image/jpeg"
	"net"
	"os"
	"path/filepath"
	"strings"
	"sync/atomic"
	"testing"
	"time"
	"unsafe"
)

func noLock(context.Context) (func(), error) { return func() {}, nil }

func check(t *testing.T, assets, name string) string {
	t.Helper()
	var out bytes.Buffer
	runCheck(t.Context(), assets, name, noLock, &out)
	t.Log(out.String())
	lines := strings.Split(strings.TrimSpace(out.String()), "\n")
	result, found := strings.CutPrefix(lines[len(lines)-1], "result: ")
	if !found {
		t.Fatalf("the last line is not the result:\n%s", out.String())
	}
	return result
}

// The tests stand in for an encoder with this test binary, started through a
// small script that has the encoder's file name.
func TestMain(m *testing.M) {
	if kind := os.Getenv("WOSCAP_FAKE_ENCODER"); kind != "" {
		fakeEncoder(kind, os.Args[1:])
		return
	}
	os.Exit(m.Run())
}

func fakeEncoder(kind string, args []string) {
	if kind == "capture" {
		ring, err := openRing(args[0])
		if err != nil {
			os.Exit(1)
		}
		picture := newTestPicture()
		for number := uint32(1); ; number++ {
			ring.publish(number, func(p []byte) { picture.draw(number, p) })
			time.Sleep(time.Second / 30)
		}
	}
	// The senders' arguments: ring, address and port, ...
	os.Truncate(args[0], ringBytes)
	ring, err := openRing(args[0])
	if err != nil {
		os.Exit(1)
	}
	atomic.StoreUint32(ring.magic(), ringMagic)
	udp, err := net.Dial("udp4", net.JoinHostPort(args[1], args[2]))
	if err != nil {
		os.Exit(1)
	}
	var encoded bytes.Buffer
	_ = jpeg.Encode(&encoded, image.NewGray(image.Rect(0, 0, ringWidth, ringHeight)), nil)
	data := encoded.Bytes()
	if kind == "garbage" {
		data = bytes.Repeat([]byte{1}, 5000)
	}
	for sequence := uint32(1); ; {
		for i := 0; i < ringSlots; i++ {
			if !atomic.CompareAndSwapUint32(ring.state(i), ringReady, ringReading) {
				continue
			}
			for offset := 0; offset < len(data); offset += 1200 {
				packet := binary.BigEndian.AppendUint32(nil, sequence)
				packet = binary.BigEndian.AppendUint32(packet, uint32(len(data)))
				packet = binary.BigEndian.AppendUint32(packet, uint32(offset))
				_, _ = udp.Write(append(packet, data[offset:min(offset+1200, len(data))]...))
			}
			sequence++
			if kind == "slow" {
				time.Sleep(100 * time.Millisecond)
			}
			atomic.StoreUint32(ring.state(i), ringFree)
		}
		time.Sleep(time.Millisecond)
	}
}

func fakeAssets(t *testing.T, name, kind string) string {
	t.Helper()
	self, err := os.Executable()
	if err != nil {
		t.Fatal(err)
	}
	dir := t.TempDir()
	script := "#!/bin/sh\necho starting >&2\nWOSCAP_FAKE_ENCODER=" + kind + " exec '" + self + "' \"$@\"\n"
	if kind == "broken" {
		script = "#!/bin/sh\necho 'No Vulkan device' >&2\nexit 1\n"
	}
	if err := os.WriteFile(filepath.Join(dir, name), []byte(script), 0o755); err != nil {
		t.Fatal(err)
	}
	return dir
}

func TestCheckEncoder(t *testing.T) {
	for _, test := range []struct{ kind, want string }{
		{"good", "works: "},
		{"slow", "too slow: "},
		{"garbage", "failed: the picture does not decode"},
		{"broken", "failed: stopped while starting (exit status 1): No Vulkan device"},
	} {
		t.Run(test.kind, func(t *testing.T) {
			t.Parallel()
			if result := check(t, fakeAssets(t, "jpeg-shared", test.kind), "mjpeg"); !strings.HasPrefix(result, test.want) {
				t.Errorf("got %q, want %q", result, test.want)
			}
		})
	}
}

func TestCheckMissingEncoder(t *testing.T) {
	if result := check(t, t.TempDir(), "h264-gpu"); result != "not checked: this encoder is not installed" {
		t.Errorf("got %q", result)
	}
}

func TestCheckCapture(t *testing.T) {
	dir := fakeAssets(t, "woscapd", "capture")
	t.Setenv("WOSCAP_CAPTURE_EXECUTABLE", filepath.Join(dir, "woscapd"))
	if result := check(t, dir, "ui"); !strings.HasPrefix(result, "works: ") {
		t.Errorf("got %q", result)
	}
}

func TestCheckNeedsCaptureLock(t *testing.T) {
	var out bytes.Buffer
	runCheck(t.Context(), t.TempDir(), "mjpeg", func(context.Context) (func(), error) {
		return nil, errors.New("capture lock is held")
	}, &out)
	if out.String() != "result: not checked: capture lock is held\n" {
		t.Errorf("got %q", out.String())
	}
}

// The layout must match frame-ring.h, which asserts the same offsets.
func TestRingLayout(t *testing.T) {
	ring := &captureRing{make([]byte, ringBytes)}
	if at := uintptr(unsafe.Pointer(ring.state(1))) - uintptr(unsafe.Pointer(&ring.mem[0])); at != 24+16+1920*1080*3/2 {
		t.Errorf("slot 1 is at %d", at)
	}
}
