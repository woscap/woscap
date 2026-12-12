// Per-packet CPU cost of the media path on the TV: AEAD alone, plain UDP, and
// quic-go datagrams. Build for the TV and run with a packet rate (17000 is
// about 150 Mbps of 1,100-byte packets). GODEBUG=cpu.aes=off,cpu.pmull=off
// imitates a CPU without AES instructions.
//
//	CGO_ENABLED=0 GOOS=linux GOARCH=arm64 go build -trimpath -o cryptobench-arm64 .
//	ssh root@TV_IP /tmp/cryptobench 4500
package main

import (
	"context"
	"crypto/aes"
	"crypto/cipher"
	"crypto/ed25519"
	"crypto/rand"
	"crypto/tls"
	"crypto/x509"
	"fmt"
	"math/big"
	"net"
	"os"
	"strconv"
	"syscall"
	"time"

	"github.com/quic-go/quic-go"
	"golang.org/x/crypto/chacha20poly1305"
)

const size = 1100

func cpu() time.Duration {
	var r syscall.Rusage
	syscall.Getrusage(syscall.RUSAGE_SELF, &r)
	return time.Duration(r.Utime.Nano() + r.Stime.Nano())
}

func aead(name string, a cipher.AEAD, n int) {
	buf, nonce, out := make([]byte, size), make([]byte, a.NonceSize()), make([]byte, 0, size+32)
	t := time.Now()
	for i := 0; i < n; i++ {
		nonce[0] = byte(i)
		out = a.Seal(out[:0], nonce, buf, nil)
	}
	d := time.Since(t)
	fmt.Printf("%-18s %6.2f us/packet  %6.0f MB/s\n", name, float64(d.Microseconds())/float64(n), float64(n*size)/d.Seconds()/1e6)
}

// pace sends n packets at rate per second and reports CPU per packet of the whole process.
func pace(name string, n, rate int, send func([]byte) error, received func() int) {
	buf := make([]byte, size)
	c0, t0 := cpu(), time.Now()
	for i := 0; i < n; i++ {
		if err := send(buf); err != nil {
			fmt.Println(name, "send:", err)
			return
		}
		if i%64 == 63 {
			if ahead := time.Duration(i+1)*time.Second/time.Duration(rate) - time.Since(t0); ahead > 0 {
				time.Sleep(ahead)
			}
		}
	}
	time.Sleep(300 * time.Millisecond)
	c, wall := cpu()-c0, time.Since(t0)
	fmt.Printf("%-18s %6.2f us/packet  %5.1f%% of one core at %d pkt/s (%.0f Mbps), received %d/%d\n",
		name, float64(c.Microseconds())/float64(n), 100*c.Seconds()/wall.Seconds(), rate, float64(rate*size*8)/1e6, received(), n)
}

func plainUDP(n, rate int) {
	r, _ := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	r.SetReadBuffer(4 << 20)
	got := 0
	go func() {
		b := make([]byte, 2048)
		for {
			if _, err := r.Read(b); err != nil {
				return
			}
			got++
		}
	}()
	s, _ := net.DialUDP("udp4", nil, r.LocalAddr().(*net.UDPAddr))
	pace("plain UDP", n, rate, func(b []byte) error { _, err := s.Write(b); return err }, func() int { return got })
	s.Close()
	r.Close()
}

func quicDatagrams(n, rate int) {
	pub, key, _ := ed25519.GenerateKey(rand.Reader)
	tmpl := &x509.Certificate{SerialNumber: big.NewInt(1), NotAfter: time.Now().Add(time.Hour)}
	der, _ := x509.CreateCertificate(rand.Reader, tmpl, tmpl, pub, key)
	srvTLS := &tls.Config{Certificates: []tls.Certificate{{Certificate: [][]byte{der}, PrivateKey: key}}, NextProtos: []string{"b"}}
	cliTLS := &tls.Config{InsecureSkipVerify: true, NextProtos: []string{"b"}}
	qc := &quic.Config{EnableDatagrams: true, MaxIdleTimeout: 30 * time.Second}
	l, err := quic.ListenAddr("127.0.0.1:0", srvTLS, qc)
	if err != nil {
		fmt.Println(err)
		return
	}
	got := 0
	go func() {
		c, err := l.Accept(context.Background())
		if err != nil {
			return
		}
		for {
			if _, err := c.ReceiveDatagram(context.Background()); err != nil {
				return
			}
			got++
		}
	}()
	c, err := quic.DialAddr(context.Background(), l.Addr().String(), cliTLS, qc)
	if err != nil {
		fmt.Println(err)
		return
	}
	name := "QUIC " + tls.CipherSuiteName(c.ConnectionState().TLS.CipherSuite)[4:]
	if len(name) > 18 {
		name = name[:18]
	}
	pace(name, n, rate, c.SendDatagram, func() int { return got })
	c.CloseWithError(0, "")
	l.Close()
}

func main() {
	n, rate := 100000, 17000 // ~150 Mbps, the GPU encoder's QP 14 peak
	if len(os.Args) > 1 {
		rate, _ = strconv.Atoi(os.Args[1])
		n = rate * 6
	}
	k := make([]byte, 32)
	b, _ := aes.NewCipher(k[:16])
	g, _ := cipher.NewGCM(b)
	cc, _ := chacha20poly1305.New(k)
	aead("AES-128-GCM", g, 200000)
	aead("ChaCha20-Poly1305", cc, 200000)
	plainUDP(n, rate)
	quicDatagrams(n, rate)
}
