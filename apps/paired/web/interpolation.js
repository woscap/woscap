export const LOOKAHEAD_MS = 100;
const INTERVAL = 1000 / 60;
const MAX_GAP_MS = 100;
const QUEUE_LIMIT = 8;

// Map capture time to display slots. Keep decoding in order even when several
// decoded pictures become ready together or arrive too late to show directly.
export class InterpolationQueue {
  constructor(release) {
    this.release = release;
    this.pending = [];
    this.reset();
  }

  reset() {
    for (const frame of this.pending) this.release(frame);
    if (this.previous) this.release(this.previous);
    this.pending.length = 0;
    this.previous = this.captureOrigin = this.start = undefined;
    this.lastSlot = 0;
    this.nextSlot = 0;
  }

  add(frame) {
    const { captureUs, decodedAt } = frame;
    if (this.start === undefined) this.start = decodedAt + LOOKAHEAD_MS;
    const elapsed = decodedAt + LOOKAHEAD_MS - this.start;
    if (captureUs && this.captureOrigin === undefined) this.captureOrigin = captureUs / 1000 - elapsed;
    const at = captureUs ? captureUs / 1000 - this.captureOrigin : elapsed;
    // Re-anchor after a clock discontinuity. Never wait on an implausible stamp.
    if (Math.abs(at - elapsed) > 4 * LOOKAHEAD_MS) {
      this.reset();
      this.add(frame);
      return;
    }
    frame.slot = this.lastSlot = Math.max(this.lastSlot, Math.round(at / INTERVAL));
    this.pending.push(frame);
    if (this.pending.length > QUEUE_LIMIT) this.release(this.pending.shift());
  }

  deadline() {
    if (!this.pending.length) return undefined;
    const slot = this.previous ? this.nextSlot : Math.max(this.nextSlot, this.pending[0].slot);
    return this.start + slot * INTERVAL;
  }

  take(now) {
    const deadline = this.deadline();
    if (deadline === undefined || now < deadline) return null;
    const slot = Math.floor((now - this.start + 0.00001) / INTERVAL);
    this.nextSlot = slot + 1;
    let real = false;
    while (this.pending.length && this.pending[0].slot <= slot) {
      if (this.previous) this.release(this.previous);
      this.previous = this.pending.shift();
      real = true;
    }
    if (real) return { previous: this.previous, mix: 0 };
    const next = this.pending[0];
    const gap = next.slot - this.previous.slot;
    if (gap * INTERVAL > MAX_GAP_MS) return null;
    return { previous: this.previous, next, mix: (slot - this.previous.slot) / gap };
  }
}
