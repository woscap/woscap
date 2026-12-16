export const TRACK_CLOCK = 4;
export const readMicros = (view, offset) => view.getUint32(offset) * 0x100000000 + view.getUint32(offset + 4);

// Relate the TV's monotonic clock to performance.now() by bracketing
// each TV timestamp with the browser's send and receive times.
export class CaptureClock {
  sequence = 0;
  pending = null;
  samples = [];

  reset() {
    this.pending = null;
    this.samples.length = 0;
  }

  probe(now) {
    const packet = new Uint8Array(5);
    packet[0] = TRACK_CLOCK;
    const id = this.sequence = (this.sequence + 1) >>> 0;
    new DataView(packet.buffer).setUint32(1, id);
    this.pending = { id, now };
    return packet;
  }

  accept(packet, now) {
    if (packet.length !== 13 || !this.pending) return;
    const view = new DataView(packet.buffer, packet.byteOffset, packet.byteLength);
    if (view.getUint32(1) !== this.pending.id) return;
    const sent = this.pending.now;
    this.pending = null;
    const rtt = now - sent;
    const tv = readMicros(view, 5);
    if (rtt < 0 || rtt > 100 || !tv || !Number.isSafeInteger(tv)) return;
    this.samples.push({ at: now, offset: (sent + now) / 2 - tv / 1000, error: rtt / 2 });
    if (this.samples.length > 8) this.samples.shift();
  }

  estimate(now) {
    let best = null;
    for (const sample of this.samples) {
      if (now - sample.at <= 8000 && (!best || sample.error <= best.error)) best = sample;
    }
    return best;
  }
}
