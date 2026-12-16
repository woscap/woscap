import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import test from "node:test";
import { APPLY_FAILED, PyroDecoder } from "../web/pyro.js";
import { WaveletPictures, WAVELET_SLICES } from "../web/wavelet-pictures.js";

const wasm = readFileSync(new URL("../web/pyro.wasm", import.meta.url));
const chunk = 31;
const width = 2560, height = 1440;
const align = (n, to) => Math.ceil(n / to) * to;
let tiles = 0;
for (const scale of [1, 2, 2]) {
  let w = align(width / scale, 64), h = align(height / scale, 16);
  for (let level = 0; level < 4; level++, w /= 2, h /= 2) {
    tiles += Math.ceil(w / 32) * Math.ceil(h / 32) * (level === 3 ? 4 : 3);
  }
}
const blocks = Math.ceil(tiles / 128);

// A zero rANS payload represents all-zero coefficients. A skip mask refers
// to the preceding picture, even when its level bytes would also be zero.
function frame(step, skip = false) {
  return Array.from({ length: WAVELET_SLICES }, (_, index) => {
    const start = Math.floor(blocks * index / WAVELET_SLICES);
    const end = Math.floor(blocks * (index + 1) / WAVELET_SLICES);
    const header = index === 0 ? 16 : 0;
    const bytes = new Uint8Array(header + 36 * (end - start));
    if (header) {
      const view = new DataView(bytes.buffer);
      view.setUint32(0, 0x314c5750, true);
      view.setUint16(4, width, true);
      view.setUint16(6, height, true);
      view.setUint16(8, 53, true);
      view.setFloat32(12, step, true);
    }
    if (skip) {
      for (let offset = header; offset < bytes.length; offset += 36)
        bytes.fill(255, offset, offset + 16);
    }
    return bytes;
  });
}

async function setup() {
  const decoder = await PyroDecoder.create(wasm);
  const complete = [], lost = [], staged = [];
  const applySlice = decoder.applySlice.bind(decoder);
  decoder.applySlice = (bytes, index, seq) => {
    staged.push([seq, index]);
    return applySlice(bytes, index, seq);
  };
  const pictures = new WaveletPictures(chunk, 1 << 20,
    (picture, seq, result) => complete.push([seq, result, decoder.ready]),
    (...args) => lost.push(args));
  function send(seq, parts, indices = parts.keys()) {
    for (const index of indices) {
      const bytes = parts[index];
      // Reverse fragments inside each slice and deliver duplicates.
      for (let offset = Math.floor((bytes.length - 1) / chunk) * chunk; offset >= 0; offset -= chunk) {
        const payload = bytes.subarray(offset, offset + chunk);
        for (let copy = 0; copy < 2; copy++)
          pictures.accept(decoder, seq, index, bytes.length, offset, payload, performance.now());
      }
    }
  }
  return { decoder, complete, lost, staged, send };
}

test("stages slices early and commits adjacent pictures in sequence despite reordering", async () => {
  const { decoder, complete, lost, staged, send } = await setup();
  const first = frame(4), second = frame(5, true);
  send(2, second);
  send(1, first, [4, 2]);
  assert.deepEqual(staged, []);
  send(1, first, [0, 1, 3]);
  assert.deepEqual(staged, [[1, 0], [1, 2], [1, 4], [1, 1], [1, 3]]);
  assert.equal(decoder.ready, false);
  assert.deepEqual(complete, []);
  send(1, first, [5]);
  assert.deepEqual(complete, [[1, 2, true], [2, 2, true]]);
  assert.deepEqual(lost, []);
  assert.ok(decoder.picture().data.every((value) => value === 128));
});

test("retains the display across a loss and ignores late and malformed slices", async () => {
  const { decoder, complete, lost, staged, send } = await setup();
  const first = frame(4), delta = frame(5, true);
  send(1, first);
  const output = decoder.picture().data.slice();
  send(2, delta, [0, 2, 4]);
  send(3, delta);
  send(4, delta);
  assert.deepEqual(lost, [[4, 1, 0]]);
  assert.deepEqual(complete.map(([seq, , ready]) => [seq, ready]), [[1, true], [3, true], [4, true]]);
  assert.deepEqual(decoder.picture().data, output);
  const stagedCount = staged.length;
  send(2, delta);
  assert.equal(staged.length, stagedCount);

  const broken = frame(6);
  broken[5][32] = 1; // The first block claims a one-byte rANS payload.
  send(5, broken);
  assert.deepEqual(complete.at(-1), [5, APPLY_FAILED, true]);
  assert.deepEqual(decoder.picture().data, output);
  send(6, first);
  assert.deepEqual(complete.at(-1), [6, 2, true]);
  assert.deepEqual(decoder.picture().data, output);
});

test("draws repaired tiles after a loss at the new step and keeps stale tiles at their old step", async () => {
  const { decoder, complete, send } = await setup();
  const first = frame(4);
  const [header, blockHeader] = [16, 36];
  // rANS payload for +10 at the first coefficient of each of two adjacent LH tiles.
  const levels = Buffer.from("0300800227a74400ff0f010027a744007b1513004080", "hex");
  const packet = first[0];
  first[0] = Buffer.concat([packet.subarray(0, header + blockHeader), levels,
    packet.subarray(header + blockHeader)]);
  const firstView = new DataView(first[0].buffer, first[0].byteOffset, first[0].byteLength);
  firstView.setUint16(8, 54, true);
  firstView.setUint32(header + 32, levels.length, true);
  send(1, first);
  const output = decoder.picture().data.slice();
  assert.notEqual(output[0], 128);
  assert.equal(output[0], output[32]);

  const repaired = frame(12, true);
  new DataView(repaired[0].buffer).setUint16(8, 54, true);
  repaired[0][header] &= 254; // Refresh only the first LH tile, as absolute zero.
  send(3, repaired);
  send(4, repaired);
  assert.deepEqual(complete.at(-2), [3, 2, true]);
  assert.equal(decoder.picture().data[0], 128);
  assert.equal(decoder.picture().data[32], output[32]);
});

test("accepts compact maps alongside legacy pictures and rejects truncated maps", async () => {
  const { decoder, complete, send } = await setup();
  send(1, frame(4));
  const pixels = decoder.picture().data.slice();
  const compact = frame(4, true).map((original, slice) => {
    const header = slice === 0 ? 16 : 0;
    const count = (original.length - header) / 36;
    const data = new Uint8Array(header + 5 * count);
    data.set(original.subarray(0, header));
    if (header) new DataView(data.buffer).setUint16(10, 2, true);
    // All tiles skipped and none carry a delta. The rANS payload is empty.
    for (let at = header; at < data.length; at += 5) data[at] = 0x12;
    return data;
  });
  send(2, compact);
  assert.deepEqual(complete.at(-1), [2, 1, true]);
  assert.deepEqual(decoder.picture().data, pixels);

  compact[5] = Uint8Array.of(0x13, 1); // A sparse map needs two position bytes.
  send(3, compact);
  assert.deepEqual(complete.at(-1), [3, APPLY_FAILED, true]);
});
