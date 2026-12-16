// Splits a mode 2 PWH2 file into live packets.
import { readFileSync } from "node:fs";
const align = (v, k) => Math.ceil(v / k) * k;
export function packets(path) {
  const file = readFileSync(path), at = (o) => file.readUInt32LE(o);
  const [magic, w, h, wave, frames, delta] = [0, 4, 8, 12, 16, 20].map(at);
  if (magic !== 0x32485750 || delta !== 2) throw new Error("needs a mode 2 PWH2 file");
  let samples = 0;
  for (let c = 0; c < 3; c++) {
    let W = align(w >> (c > 0), 64), H = align(h >> (c > 0), 16);
    for (let l = 0; l < 4; l++, W /= 2, H /= 2) samples += Math.ceil(W / 32) * Math.ceil(H / 32) * 256 * (l === 3 ? 4 : 3);
  }
  const out = [];
  let o = 24;
  for (let i = 0; i < frames; i++) {
    const start = o;
    o += 4;
    for (let j = 0; j < Math.ceil(samples / 32768); j++) o += 36 + at(o + 32);
    const head = Buffer.alloc(16);
    head.writeUInt32LE(0x314c5750, 0);
    [w, h, wave, i === 0 ? 1 : 0].forEach((v, k) => head.writeUInt16LE(v, 4 + 2 * k));
    file.copy(head, 12, start, start + 4);
    out.push(new Uint8Array(Buffer.concat([head, file.subarray(start + 4, o)])));
  }
  return { w, h, out };
}
