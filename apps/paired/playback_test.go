package main

import (
	"net"
	"strconv"
	"syscall"
	"testing"
	"time"
)

// inherited returns a descriptor for a loopback UDP socket connected to
// port, as the desktop app passes it, and the socket's source port.
func inherited(t *testing.T, port int) (int, int) {
	t.Helper()
	conn, err := net.DialUDP("udp4", nil, &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1), Port: port})
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { conn.Close() })
	file, err := conn.File()
	if err != nil {
		t.Fatal(err)
	}
	// playbackConn takes ownership of the descriptor, so hand it a copy
	// that no os.File will close again.
	fd, err := syscall.Dup(int(file.Fd()))
	file.Close()
	if err != nil {
		t.Fatal(err)
	}
	return fd, conn.LocalAddr().(*net.UDPAddr).Port
}

func TestPlaybackConnUsesInheritedSocket(t *testing.T) {
	player, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		t.Fatal(err)
	}
	defer player.Close()
	port := player.LocalAddr().(*net.UDPAddr).Port
	fd, source := inherited(t, port)
	t.Setenv("TVSTREAM_MEDIA_FDS", strconv.Itoa(fd)+",0")

	conn, err := playbackConn(0, port)
	if err != nil {
		t.Fatal(err)
	}
	defer conn.Close()
	if _, err := conn.Write([]byte("frame")); err != nil {
		t.Fatal(err)
	}
	player.SetReadDeadline(time.Now().Add(2 * time.Second))
	buffer := make([]byte, 16)
	n, from, err := player.ReadFromUDP(buffer)
	if err != nil {
		t.Fatal(err)
	}
	if string(buffer[:n]) != "frame" || from.Port != source {
		t.Fatalf("got %q from port %d, want \"frame\" from %d", buffer[:n], from.Port, source)
	}
}

func TestPlaybackConnRejectsMisdirectedSocket(t *testing.T) {
	fd, _ := inherited(t, 9)
	t.Setenv("TVSTREAM_MEDIA_FDS", strconv.Itoa(fd)+",0")
	if conn, err := playbackConn(0, 5600); err == nil {
		conn.Close()
		t.Fatal("accepted a socket connected to another port")
	}
	for _, list := range []string{"3", "x,4", "1,4", "3,4,5"} {
		t.Setenv("TVSTREAM_MEDIA_FDS", list)
		if conn, err := playbackConn(0, 5600); err == nil {
			conn.Close()
			t.Fatalf("accepted TVSTREAM_MEDIA_FDS=%q", list)
		}
	}
}
