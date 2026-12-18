// Which encoders can be chosen. The TV reports what it can stream when the
// browser signs in (docs/protocol.md); the browser adds its own limits.

const needsWebGL = (codec) => codec === "mjpeg-tiles-adaptive" || codec.startsWith("wavelet-");

// Why a codec cannot be used, or "". TVs from before 0.2.19 report no modes:
// everything is offered then, as it was when those versions came out.
export function encoderProblem(codec, { webgl = true, modes, unavailable } = {}) {
  if (!webgl && needsWebGL(codec)) return "This browser has no WebGL2.";
  if (!Array.isArray(modes) || modes.includes(codec)) return "";
  return unavailable?.[codec] || "This TV does not support it.";
}

// The codec to use: the viewer's choice when it works, else the first in the
// player's order that does, else the choice, so that starting explains why.
export function usableCodec(chosen, codecs, support) {
  if (!encoderProblem(chosen, support)) return chosen;
  return codecs.find((codec) => !encoderProblem(codec, support)) ?? chosen;
}
