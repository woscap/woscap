const FRAGMENT_BYTES = 1100; // QUIC fragment payload (apps/tv/stream/media.go)
const MAX_PACKET = 4096;

export class Fragments {
  constructor() { this.pending = new Map(); this.newest = 0; this.started = false; }

  accept(sequence, index, count, payload, arrived) {
    // The TV sends a whole packet in one datagram when the path allows it,
    // and splits into 1100-byte fragments only when it does not.
    if (count < 1 || count > 4 || index >= count || payload.length === 0 || payload.length > MAX_PACKET) return null;
    if (count === 1) {
      this.firstAt = arrived;
      return payload;
    }
    if (payload.length > FRAGMENT_BYTES) return null;
    if (!this.started || ((sequence - this.newest) | 0) > 0) {
      this.started = true;
      this.newest = sequence;
      for (const old of this.pending.keys()) {
        if (((this.newest - old) | 0) > 64) this.pending.delete(old);
      }
    }
    if (((this.newest - sequence) | 0) > 64) return null;
    let item = this.pending.get(sequence);
    if (!item) {
      if (this.pending.size >= 65) return null;
      item = { count, chunks: new Array(count), received: 0, firstAt: arrived };
      this.pending.set(sequence, item);
    }
    if (item.count !== count || item.chunks[index] || (index < count - 1 && payload.length !== FRAGMENT_BYTES)) return null;
    item.chunks[index] = payload;
    if (++item.received !== count) return null;
    this.pending.delete(sequence);
    const size = item.chunks.reduce((sum, chunk) => sum + chunk.length, 0);
    if (size > MAX_PACKET) return null;
    const joined = new Uint8Array(size);
    let at = 0;
    for (const chunk of item.chunks) { joined.set(chunk, at); at += chunk.length; }
    this.firstAt = item.firstAt;
    return joined;
  }
}
