// Keep one picture of reordering headroom. Only the oldest picture may stage
// coefficients in the decoder, and only a complete picture can commit them.
export const WAVELET_SLICES = 6;

export class WaveletPictures {
  constructor(chunkBytes, maxPicture, onComplete, onLoss) {
    this.chunkBytes = chunkBytes;
    this.maxPicture = maxPicture;
    this.onComplete = onComplete;
    this.onLoss = onLoss;
    this.reset();
  }

  reset() {
    this.next = 1; // The live sender starts each stream at picture one.
    this.pending = new Map();
  }

  accept(decoder, number, index, size, offset, payload, firstAt, captureUs, stages) {
    const delta = (number - this.next) | 0;
    if (delta < 0) return;
    if (delta > 1) {
      let incomplete = 0;
      for (const key of this.pending.keys()) {
        if (((number - key) | 0) > 1) {
          this.pending.delete(key);
          incomplete++;
        }
      }
      this.next = (number - 1) >>> 0;
      this.onLoss(number, incomplete, delta - 1 - incomplete);
      this.drain(decoder);
    }

    const sliced = index !== null;
    let picture = this.pending.get(number);
    if (!picture) {
      picture = { sliced, firstAt, parts: [], total: 0, done: 0, applied: 0, damaged: false };
      this.pending.set(number, picture);
    }
    if (sliced !== picture.sliced) return;

    index ??= 0;
    let part = picture.parts[index];
    if (!part) {
      if (size + picture.total > this.maxPicture) return;
      const count = Math.ceil(size / this.chunkBytes);
      part = { bytes: new Uint8Array(size), seen: new Uint8Array(count), remaining: count };
      picture.parts[index] = part;
      picture.total += size;
    }
    const chunk = offset / this.chunkBytes;
    if (part.bytes.length !== size || part.seen[chunk]) return;
    picture.firstAt = Math.min(picture.firstAt, firstAt);
    if (captureUs !== undefined) {
      picture.captureUs = captureUs;
      picture.stages = stages;
    }
    part.seen[chunk] = 1;
    part.bytes.set(payload, offset);
    if (--part.remaining !== 0) return;
    if (++picture.done === (sliced ? WAVELET_SLICES : 1)) picture.completeAt = performance.now();

    this.drain(decoder);
  }

  drain(decoder) {
    for (;;) {
      const number = this.next;
      const picture = this.pending.get(number);
      if (!picture) return;
      const count = picture.sliced ? WAVELET_SLICES : 1;
      if (decoder && picture.sliced && !picture.damaged &&
          (picture.applied || picture.parts[0]?.remaining === 0)) {
        for (let i = 0; i < count; i++) {
          const bit = 1 << i, part = picture.parts[i];
          if ((picture.applied & bit) || part?.remaining !== 0) continue;
          if (!decoder.applySlice(part.bytes, i, number)) {
            picture.damaged = true;
            break;
          }
          picture.applied |= bit;
        }
      }
      if (picture.done !== count) return;
      this.pending.delete(number);
      this.next = (number + 1) >>> 0;
      const result = !decoder ? undefined : picture.damaged ? 0 : picture.sliced
        ? decoder.commit()
        : decoder.apply(picture.parts[0].bytes, number);
      this.onComplete(picture, number, result);
    }
  }
}
