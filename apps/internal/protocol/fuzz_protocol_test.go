package protocol

import (
	"bytes"
	"testing"
)

func FuzzReadJSON(f *testing.F) {
	f.Add([]byte{0, 0, 0, 2, '{', '}'})
	f.Add(append([]byte{0, 0, 0, 13}, []byte(`{"op":"pair"}`)...))
	f.Add([]byte{0xff, 0xff, 0xff, 0xff})
	f.Fuzz(func(t *testing.T, data []byte) {
		var req Request
		_ = ReadJSON(bytes.NewReader(data), &req)
		var reply Response
		_ = ReadJSON(bytes.NewReader(data), &reply)
	})
}

// Desktop reassembly of TV media datagrams (client.go reassembly.accept).
// Input is a list of 7-byte media headers + payload slices.
