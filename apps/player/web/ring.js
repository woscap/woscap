// Single-producer, single-consumer stereo sample ring in shared memory.
// The worker writes decoded PCM; the AudioWorklet reads it. Neither side
// locks or waits, and the main thread is not involved.
//
// control: [write frame, read frame, underruns, overflow drops, extra delay in frames]

export const RATE = 48000;
export const CAPACITY = RATE / 2; // 500 ms of stereo frames

export function createRing() {
  return {
    control: new SharedArrayBuffer(5 * Int32Array.BYTES_PER_ELEMENT),
    samples: new SharedArrayBuffer(CAPACITY * 2 * Float32Array.BYTES_PER_ELEMENT),
  };
}

export class Ring {
  constructor({ control, samples }) {
    this.control = new Int32Array(control);
    this.samples = new Float32Array(samples);
  }

  buffered() {
    const write = Atomics.load(this.control, 0);
    const read = Atomics.load(this.control, 1);
    return (write - read + CAPACITY) % CAPACITY;
  }

  setDelay(ms) {
    Atomics.store(this.control, 4, Math.round(ms * RATE / 1000));
  }

  // Appends S16LE stereo frames. Drops the whole packet when full.
  writePcm(bytes) {
    const frames = bytes.length >> 2;
    if (this.buffered() + frames >= CAPACITY) {
      Atomics.add(this.control, 3, 1);
      return;
    }
    const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
    let write = Atomics.load(this.control, 0);
    for (let i = 0; i < frames; i++) {
      const at = write * 2;
      this.samples[at] = view.getInt16(i * 4, true) / 32768;
      this.samples[at + 1] = view.getInt16(i * 4 + 2, true) / 32768;
      write = write + 1 === CAPACITY ? 0 : write + 1;
    }
    Atomics.store(this.control, 0, write);
  }
}
