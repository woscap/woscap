import { Ring, CAPACITY, RATE } from "./ring.js";

const MS = RATE / 1000;
const PRIME = 20 * MS;  // wait for this much before playing
const TARGET = 30 * MS; // trim back to this when the buffer grows
const LIMIT = 80 * MS;  // more than this is latency, not jitter

class PcmPlayer extends AudioWorkletProcessor {
  constructor(options) {
    super();
    this.ring = new Ring(options.processorOptions);
    this.priming = true;
    this.delay = 0;
  }

  process(_inputs, outputs) {
    const [left, right] = outputs[0];
    const control = this.ring.control;
    const samples = this.ring.samples;
    const write = Atomics.load(control, 0);
    let read = Atomics.load(control, 1);
    let available = (write - read + CAPACITY) % CAPACITY;
    const delay = Atomics.load(control, 4);
    if (delay !== this.delay) {
      this.delay = delay;
      this.priming = true;
    }

    if (this.priming) {
      if (available < PRIME + delay) return true; // outputs are already silent
      this.priming = false;
    }
    if (available > LIMIT + delay) {
      available = TARGET + delay;
      read = (write - available + CAPACITY) % CAPACITY;
      Atomics.add(control, 3, 1);
    }
    const frames = Math.min(left.length, available);
    for (let i = 0; i < frames; i++) {
      left[i] = samples[read * 2];
      right[i] = samples[read * 2 + 1];
      read = read + 1 === CAPACITY ? 0 : read + 1;
    }
    Atomics.store(control, 1, read);
    if (frames < left.length) {
      Atomics.add(control, 2, 1);
      this.priming = true;
    }
    return true;
  }
}

registerProcessor("pcm-player", PcmPlayer);
