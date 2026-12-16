package protocol

import (
	"bytes"
)

type partialPacket struct {
	chunks          [4][]byte
	count, received int
}

type Reassembly struct {
	pending map[uint32]*partialPacket
	newest  uint32
	started bool
}

func (r *Reassembly) Accept(seq uint32, index, count int, payload []byte) []byte {
	if len(payload) == 0 || len(payload) > MaxMediaPacket || count < 1 || count > 4 || index >= count {
		return nil
	}
	if count == 1 {
		return payload
	}
	if !r.started || int32(seq-r.newest) > 0 {
		r.started, r.newest = true, seq
	}
	if int32(r.newest-seq) > 64 {
		return nil
	}
	if r.pending == nil {
		r.pending = make(map[uint32]*partialPacket)
	}
	for old := range r.pending {
		if int32(r.newest-old) > 64 {
			delete(r.pending, old)
		}
	}
	item := r.pending[seq]
	if item == nil {
		if len(r.pending) >= 65 {
			return nil
		}
		item = &partialPacket{count: count}
		r.pending[seq] = item
	}
	if item.count != count || item.chunks[index] != nil || len(payload) > ChunkBytes ||
		(index < count-1 && len(payload) != ChunkBytes) {
		return nil
	}
	item.chunks[index] = payload
	item.received++
	if item.received != count {
		return nil
	}
	delete(r.pending, seq)
	answer := bytes.Join(item.chunks[:count], nil)
	if len(answer) > MaxMediaPacket {
		return nil
	}
	return answer
}
