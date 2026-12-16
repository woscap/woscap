import assert from "node:assert/strict";
import { test } from "node:test";
import { Fragments } from "../web/fragments.js";

test("fragments reassemble in index order across wrap and ignore duplicates", () => {
  const fragments = new Fragments();
  const first = new Uint8Array(1100).fill(3);
  const last = Uint8Array.of(4);
  assert.equal(fragments.accept(0xffffffff, 1, 2, last, 100), null);
  assert.equal(fragments.accept(0, 0, 2, first, 103), null);
  assert.equal(fragments.accept(0xffffffff, 1, 2, last, 105), null);
  assert.deepEqual(fragments.accept(0xffffffff, 0, 2, first, 120), Uint8Array.of(...first, ...last));
  assert.equal(fragments.firstAt, 100);
  assert.deepEqual(fragments.accept(0, 1, 2, last, 125), Uint8Array.of(...first, ...last));
  assert.equal(fragments.firstAt, 103);
  assert.equal(fragments.accept(1, 0, 1, last, 130), last);
  assert.equal(fragments.firstAt, 130);
});

test("fragment state and result size stay bounded under reordered input", () => {
  const fragments = new Fragments();
  const chunk = new Uint8Array(1100);
  for (let index = 0; index < 4; index++) {
    assert.equal(fragments.accept(0, index, 4, chunk), null);
  }
  assert.equal(fragments.accept(1, 0, 2, chunk.subarray(1)), null);
  let state = 20261213;
  for (let index = 0; index < 8192; index++) {
    state = (Math.imul(state, 1664525) + 1013904223) >>> 0;
    const result = fragments.accept(state, state % 4, 1 + (state >>> 8) % 5, chunk);
    assert.ok(result === null || result.length <= 4096);
    assert.ok(fragments.pending.size <= 65);
  }
});
