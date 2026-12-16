import assert from "node:assert/strict";
import { test } from "node:test";
import { CaptureClock, TRACK_CLOCK } from "../web/capture-clock.js";

function reply(probe, tvMs) {
  const packet = new Uint8Array(13);
  packet.set(probe);
  new DataView(packet.buffer).setBigUint64(5, BigInt(tvMs * 1000));
  return packet;
}

test("the lowest recent round trip maps TV capture times into the browser clock", () => {
  const clock = new CaptureClock();
  // Use a TV uptime large enough that the timestamp needs both 32-bit words.
  const tvMs = 12345678;
  const probe = clock.probe(100);
  assert.equal(probe[0], TRACK_CLOCK);
  clock.accept(reply(probe, tvMs), 104);
  clock.accept(reply(clock.probe(1100), tvMs + 1010), 1120);
  assert.deepEqual(clock.estimate(1120), { at: 104, offset: 102 - tvMs, error: 2 });
  assert.equal(clock.estimate(8105).at, 1120);
  assert.equal(clock.estimate(9121), null);
});

test("late replies cannot calibrate a replacement stream", () => {
  const clock = new CaptureClock();
  const old = clock.probe(100);
  clock.reset();
  const current = clock.probe(200);
  clock.accept(reply(old, 300), 202);
  assert.equal(clock.estimate(202), null);
  clock.accept(reply(current, 400), 206);
  assert.deepEqual(clock.estimate(206), { at: 206, offset: -197, error: 3 });
});
