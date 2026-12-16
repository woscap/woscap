package stream

import (
	"io"
	"net"
	"path/filepath"
	"testing"

	"woscap/internal/protocol"
)

func TestPointerAxis(t *testing.T) {
	out := map[int]int{}
	for _, step := range pointerSteps {
		out[step.in], out[-step.in] = step.out, -step.out
	}
	for _, distance := range []int{0, 1, 2, 3, 11, 30, 31, 57, 58, 59, 200, 1919, -1, -45, -1919} {
		inputs, covered := pointerAxis(distance)
		sum := 0
		for _, input := range inputs {
			sum += out[input]
		}
		if sum != covered || covered-distance > 1 || distance-covered > 1 {
			t.Errorf("distance %d: inputs %v cover %d (reported %d)", distance, inputs, sum, covered)
		}
	}
}

// After a remote button webOS shows the cursor at the screen centre, so the
// controller moves from there without pinning it again.
func TestPointerButtonRecentres(t *testing.T) {
	path := filepath.Join(t.TempDir(), "pointer.sock")
	listener, err := net.ListenUnix("unix", &net.UnixAddr{Name: path, Net: "unix"})
	if err != nil {
		t.Fatal(err)
	}
	defer listener.Close()
	go func() {
		conn, err := listener.Accept()
		if err == nil {
			_, _ = io.Copy(io.Discard, conn)
		}
	}()
	socket, err := net.DialUnix("unix", nil, &net.UnixAddr{Name: path, Net: "unix"})
	if err != nil {
		t.Fatal(err)
	}
	defer socket.Close()
	c := &controller{pointerSocket: socket}
	if err := c.sendPointer(protocol.Request{Absolute: true, X: 300, Y: 200}); err != nil {
		t.Fatal(err)
	}
	if err := c.sendPointer(protocol.Request{Button: "DOWN"}); err != nil {
		t.Fatal(err)
	}
	if !c.pointer.known || c.pointer.x != pointerCentreX || c.pointer.y != pointerCentreY {
		t.Fatalf("after a button the pointer is %+v, want the known centre", c.pointer)
	}
	if !c.pointer.afterButton {
		t.Fatal("the next move does not know that a button re-centred the cursor")
	}
	if err := c.sendPointer(protocol.Request{Absolute: true, X: 900, Y: 500}); err != nil {
		t.Fatal(err)
	}
	if c.pointer.afterButton || c.pointer.x < 899 || c.pointer.x > 901 || c.pointer.y < 499 || c.pointer.y > 501 {
		t.Fatalf("after the move the pointer is %+v, want 900, 500", c.pointer)
	}
}
