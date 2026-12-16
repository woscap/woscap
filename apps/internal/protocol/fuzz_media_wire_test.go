package protocol

import (
	"bytes"
	"encoding/binary"
	"testing"
)

func FuzzReassembly(f *testing.F) {
	seed := func(parts ...[]byte) []byte {
		var out []byte
		for _, p := range parts {
			out = binary.BigEndian.AppendUint16(out, uint16(len(p)))
			out = append(out, p...)
		}
		return out
	}
	chunk := bytes.Repeat([]byte{1}, ChunkBytes)
	f.Add(seed(append([]byte{0, 0, 0, 0, 1, 0, 2}, chunk...), append([]byte{0, 0, 0, 0, 1, 1, 2}, 7, 7)))
	f.Add(seed(append([]byte{0, 0xff, 0xff, 0xff, 0xff, 3, 4}, chunk...)))
	f.Fuzz(func(t *testing.T, stream []byte) {
		var r Reassembly
		for len(stream) >= 2 {
			n := int(binary.BigEndian.Uint16(stream))
			stream = stream[2:]
			if n > len(stream) {
				n = len(stream)
			}
			packet := stream[:n]
			stream = stream[n:]
			if len(packet) < MediaHeader {
				continue
			}
			out := r.Accept(binary.BigEndian.Uint32(packet[1:5]), int(packet[5]), int(packet[6]), packet[7:])
			if len(out) > MaxMediaPacket {
				t.Fatalf("reassembled %d bytes, limit %d", len(out), MaxMediaPacket)
			}
			if len(r.pending) > 66 {
				t.Fatalf("pending map grew to %d entries", len(r.pending))
			}
		}
	})
}
