package stream

import (
	"context"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"testing"
	"time"

	"woscap/internal/protocol"
)

// The page hears about every switch between the TV's screens and HDMI, even
// when it sends nothing, and again after each stream start.
func TestBrowserPointerReportsForegroundWithoutMoves(t *testing.T) {
	dir := t.TempDir()
	socket := filepath.Join(dir, "pointer")
	listener, err := net.Listen("unix", socket)
	if err != nil {
		t.Fatal(err)
	}
	defer listener.Close()
	foreground := filepath.Join(dir, "app")
	show := func(app string) {
		t.Helper()
		if err := os.WriteFile(foreground+".new", []byte(app+"\n"), 0600); err != nil {
			t.Fatal(err)
		}
		if err := os.Rename(foreground+".new", foreground); err != nil {
			t.Fatal(err)
		}
	}
	script := `#!/bin/sh
case "$5" in
  */getPointerInputSocket) printf '{"returnValue":true,"socketPath":"` + socket + `"}' ;;
  */getForegroundAppInfo) read -r app <"` + foreground + `"; printf '{"returnValue":true,"appId":"%s"}' "$app" ;;
  *) exit 1 ;;
esac
`
	if err := os.WriteFile(filepath.Join(dir, "luna-send"), []byte(script), 0700); err != nil {
		t.Fatal(err)
	}
	t.Setenv("PATH", dir)
	show("com.webos.app.home")

	const who = "browser:test"
	c := &controller{worker: &exec.Cmd{}, workerOwner: who}
	ctx, cancel := context.WithCancel(context.Background())
	events := make(chan protocol.BrowserEvent, 16)
	queue := protocol.NewPointerQueue()
	queue.SetOpen(true)
	finished := make(chan struct{})
	go func() {
		defer close(finished)
		c.browserPointer(ctx, who, queue, func(event protocol.BrowserEvent) { events <- event })
	}()
	defer func() { cancel(); <-finished }()
	expect := func(step, mode string) {
		t.Helper()
		select {
		case event := <-events:
			if event.Pointer != mode {
				t.Fatalf("%s: reported %+v, want %s", step, event, mode)
			}
		case <-time.After(5 * time.Second):
			t.Fatalf("%s: no report, want %s", step, mode)
		}
	}

	queue.Push(protocol.Request{})
	expect("stream start on Home", "ui")
	show("com.webos.app.hdmi2")
	expect("switch to HDMI", "hdmi")
	show("com.webos.app.home")
	expect("back to Home", "ui")
	queue.Push(protocol.Request{})
	expect("stream restart", "ui")

	// Without a stream for this browser the TV is left alone.
	c.mu.Lock()
	c.workerOwner = "browser:other"
	c.mu.Unlock()
	time.Sleep(pointerForegroundCheck)
	show("com.webos.app.hdmi2")
	select {
	case event := <-events:
		t.Fatalf("reported %+v without a stream", event)
	case <-time.After(2 * pointerForegroundCheck):
	}
}
