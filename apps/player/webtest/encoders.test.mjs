import assert from "node:assert/strict";
import test from "node:test";
import { encoderProblem, usableCodec } from "../web/encoders.js";

const codecs = ["mjpeg-tiles-adaptive", "h264-gpu-60", "mjpeg", "wavelet-60"];
const noVulkan = { modes: ["mjpeg", "mjpeg-tiles-adaptive"], unavailable: { "h264-gpu-60": "No Vulkan." } };

test("older TVs offer everything the browser can show", () => {
  for (const codec of codecs) assert.equal(encoderProblem(codec, { webgl: true }), "");
  assert.match(encoderProblem("wavelet-60", { webgl: false }), /WebGL2/);
  assert.equal(encoderProblem("h264-gpu-60", { webgl: false }), "");
});

test("the TV's reason is shown", () => {
  assert.equal(encoderProblem("mjpeg", noVulkan), "");
  assert.equal(encoderProblem("h264-gpu-60", noVulkan), "No Vulkan.");
  assert.match(encoderProblem("wavelet-60", noVulkan), /does not support/);
});

test("keeps the viewer's choice while it works", () => {
  assert.equal(usableCodec("mjpeg", codecs, noVulkan), "mjpeg");
  assert.equal(usableCodec("h264-gpu-60", codecs, noVulkan), "mjpeg-tiles-adaptive");
  assert.equal(usableCodec("h264-gpu-60", codecs, { ...noVulkan, webgl: false }), "mjpeg");
  assert.equal(usableCodec("h264-gpu-60", codecs, { modes: [] }), "h264-gpu-60");
});
