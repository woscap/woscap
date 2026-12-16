// WebGL2 picture output for the worker: optional deblocking, then scaling
// to the canvas. The shaders are ported from the former native desktop client
// in GLSL ES 3.00. WebGL's framebuffer origin is bottom-left while textures
// keep the picture's top row first, so only the final pass flips.

const VERTEX = `#version 300 es
void main() {
  // One triangle that covers the viewport; no vertex buffers.
  vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}`;

const HEADER = `#version 300 es
precision highp float;
precision highp int;
precision highp sampler2D;
uniform sampler2D source_image;
out vec4 output_color;
`;

// Adaptive H.264 deblocking: work in source pixels and touch only
// the two pixels on either side of an 8x8 boundary, favouring 16x16 edges.
const DEBLOCK = HEADER + `
vec3 correction(ivec2 p, ivec2 axis, int coordinate, int extent) {
  int phase = coordinate & 7;
  if (phase >= 2 && phase < 6) return vec3(0);
  int distance = phase < 2 ? phase : 7 - phase;
  int edge = coordinate + (phase < 2 ? -distance : distance + 1);
  if (edge < 3 || edge + 2 >= extent) return vec3(0);
  ivec2 step_to_edge = phase < 2 ? -axis : axis;
  ivec2 a = p + distance * step_to_edge;
  vec3 a0 = texelFetch(source_image, a, 0).rgb;
  vec3 a1 = texelFetch(source_image, a - step_to_edge, 0).rgb;
  vec3 b0 = texelFetch(source_image, a + step_to_edge, 0).rgb;
  vec3 b1 = texelFetch(source_image, a + 2 * step_to_edge, 0).rgb;
  vec3 variation = max(abs(a0 - a1), abs(b0 - b1)) * 255.0;
  vec3 jump = abs(b0 - a0) * 255.0;
  float activity = max(variation.r, max(variation.g, variation.b));
  float contrast = max(jump.r, max(jump.g, jump.b));
  float weight = (1.0 - smoothstep(3.0, 11.0, activity)) * (1.0 - smoothstep(9.0, 24.0, contrast));
  if ((edge & 15) != 0) weight *= 0.7;
  vec3 delta = (3.0 * (b0 - a0) + a1 - b1) * 0.125;
  if (distance == 1) delta *= 0.35;
  return weight * clamp(delta, vec3(-4.0 / 255.0), vec3(4.0 / 255.0));
}
void main() {
  ivec2 p = ivec2(gl_FragCoord.xy); // offscreen pass: texture orientation
  ivec2 size = textureSize(source_image, 0);
  vec4 c = texelFetch(source_image, p, 0);
  vec3 d = correction(p, ivec2(1, 0), p.x, size.x) + correction(p, ivec2(0, 1), p.y, size.y);
  output_color = vec4(c.rgb + clamp(d, vec3(-5.0 / 255.0), vec3(5.0 / 255.0)), 1.0);
}`;

// YUV to RGB, into the source texture. Software-decoded frames arrive as
// I420 (or NV12) in CPU memory; uploading those planes and converting here
// avoids Chrome's slow CPU conversion inside texSubImage2D(VideoFrame).
const YUV = HEADER + `
uniform sampler2D plane_y;
uniform sampler2D plane_u;
uniform sampler2D plane_v;
uniform int nv12;
uniform vec3 range;   // luma offset, luma scale, chroma scale
uniform vec4 matrix;  // Cr to R, Cb to G, Cr to G, Cb to B
void main() {
  ivec2 p = ivec2(gl_FragCoord.xy); // offscreen pass: texture orientation
  float y = (texelFetch(plane_y, p, 0).r - range.x) * range.y;
  vec2 uv = (vec2(p) + 0.5) / vec2(textureSize(plane_y, 0));
  vec2 c = nv12 == 1 ? texture(plane_u, uv).rg : vec2(texture(plane_u, uv).r, texture(plane_v, uv).r);
  c = (c - 128.0 / 255.0) * range.z;
  vec3 rgb = vec3(y + matrix.x * c.y, y - matrix.y * c.x - matrix.z * c.y, y + matrix.w * c.x);
  output_color = vec4(clamp(rgb, 0.0, 1.0), 1.0);
}`;

// Motion search runs once per pair on a 24-pixel grid. Each vector stores
// half the displacement, measured around the midpoint of the two pictures.
const MOTION = HEADER + `
uniform sampler2D next_image;
const vec3 luma = vec3(0.2126, 0.7152, 0.0722);
const vec2 taps[5] = vec2[5](vec2(0), vec2(-6,-6), vec2(6,-6), vec2(-6,6), vec2(6,6));
float match_error(vec2 center, vec2 offset, vec2 pixel) {
  float sum = 0.0;
  for (int i = 0; i < 5; i++) {
    vec2 p = center + taps[i] * pixel;
    vec3 a = texture(source_image, p - offset * pixel).rgb;
    vec3 b = texture(next_image, p + offset * pixel).rgb;
    sum += abs(dot(a - b, luma));
  }
  return sum * 0.2 + 0.0006 * length(offset);
}
void main() {
  vec2 pixel = 1.0 / vec2(textureSize(source_image, 0));
  vec2 center = gl_FragCoord.xy * 24.0 * pixel;
  vec2 best = vec2(0);
  float cost = match_error(center, best, pixel);
  if (cost > 0.008) {
    for (int stepSize = 16; stepSize > 0; stepSize /= 2) {
      vec2 origin = best;
      for (int y = -1; y <= 1; y++) {
        for (int x = -1; x <= 1; x++) {
          if (x == 0 && y == 0) continue;
          vec2 candidate = origin + vec2(x, y) * float(stepSize);
          float value = match_error(center, candidate, pixel);
          if (value < cost) {
            cost = value;
            best = candidate;
          }
        }
      }
    }
  }
  output_color = vec4((best + 31.0) / 255.0, cost, 1.0);
}`;

const INTERPOLATE = HEADER + `
uniform sampler2D next_image;
uniform sampler2D motion_grid;
uniform float fraction;
void main() {
  vec2 size = vec2(textureSize(source_image, 0));
  vec2 uv = gl_FragCoord.xy / size;
  vec2 gridSize = vec2(textureSize(motion_grid, 0)) * 24.0;
  vec3 motion = texture(motion_grid, gl_FragCoord.xy / gridSize).rgb;
  vec2 displacement = 2.0 * (motion.rg * 255.0 - 31.0) / size;
  vec3 a = texture(source_image, uv - fraction * displacement).rgb;
  vec3 b = texture(next_image, uv + (1.0 - fraction) * displacement).rgb;
  vec3 delta = abs(a - b);
  if (motion.b > 0.08 || max(delta.r, max(delta.g, delta.b)) > 0.22) {
    output_color = vec4(fraction < 0.5 ? texture(source_image, uv).rgb : texture(next_image, uv).rgb, 1.0);
    return;
  }
  output_color = vec4(mix(a, b, fraction), 1.0);
}`;

// JPEG deblocking: tools/diagnostics/jpeg-tiles/deblock.h, which the desktop
// applies to every JPEG mode, as a fragment shader on one I420 plane. One
// pass filters the edges across one axis: vertical edges first (axis x),
// then horizontal ones on the result, as deblock.h does. An edge every 8
// pixels reads three pixels each side and writes at most two, so edges never
// overlap and each pixel computes its own result. Integer arithmetic on
// 0-255 values matches the C code exactly (checked against it by
// apps/player/webtest/tiles-test.mjs).
const JPEG_DEBLOCK = HEADER + `
uniform sampler2D steps; // quantizer step per 16x16 luma area
uniform int cell;        // plane pixels per step: 16 luma, 8 chroma
uniform int across_y;    // 0: vertical edges, 1: horizontal edges
uniform ivec2 plane_size; // the source texture can be larger (scratch)
int value(ivec2 p) { return int(texelFetch(source_image, p, 0).r * 255.0 + 0.5); }
int step_at(ivec2 p) { return int(texelFetch(steps, p / cell, 0).r * 255.0 + 0.5); }
void main() {
  ivec2 p = ivec2(gl_FragCoord.xy);
  ivec2 size = plane_size;
  int self = value(p);
  output_color = vec4(float(self) / 255.0);
  ivec2 axis = across_y == 1 ? ivec2(0, 1) : ivec2(1, 0);
  int position = across_y == 1 ? p.y : p.x, extent = across_y == 1 ? size.y : size.x;
  // The edge whose p1 p0 | q0 q1 span covers this pixel, if any.
  int edge = (position + 2) / 8 * 8, k = position - edge;
  if (k > 1 || edge < 8 || edge + 2 >= extent) return;
  ivec2 q = p - k * axis;
  int s = max(step_at(q - axis), step_at(q));
  int alpha = min(s, 64), beta = min(s / 4, 18), tc = min(s / 8, 12);
  if (alpha == 0) return;
  int p0 = value(q - axis), p1 = value(q - 2 * axis), p2 = value(q - 3 * axis);
  int q0 = value(q), q1 = value(q + axis), q2 = value(q + 2 * axis);
  if (abs(p0 - q0) >= alpha || abs(p1 - p0) >= beta || abs(q1 - q0) >= beta) return;
  bool ap = abs(p2 - p0) < beta, aq = abs(q2 - q0) < beta;
  int tc2 = tc + int(ap) + int(aq);
  int delta = clamp(((q0 - p0) * 4 + (p1 - q1) + 4) >> 3, -tc2, tc2);
  int mean = (p0 + q0 + 1) >> 1, result = self;
  // The C code stores p1 and q1 through uint8_t casts, which wrap.
  if (k == -2 && ap && tc > 0) result = (p1 + clamp((p2 + mean - 2 * p1) >> 1, -tc, tc)) & 255;
  if (k == 1 && aq && tc > 0) result = (q1 + clamp((q2 + mean - 2 * q1) >> 1, -tc, tc)) & 255;
  if (k == -1) result = clamp(p0 + delta, 0, 255);
  if (k == 0) result = clamp(q0 - delta, 0, 255);
  output_color = vec4(float(result) / 255.0);
}`;

const MATRICES = {
  bt709: [1.5748, 0.1873, 0.4681, 1.8556],
  smpte170m: [1.402, 0.344136, 0.714136, 1.772],
  bt470bg: [1.402, 0.344136, 0.714136, 1.772],
  "bt2020-ncl": [1.4746, 0.16455, 0.57135, 1.8814],
};

// Native upscale shader port without FSR: 0 copy, 1 bicubic,
// 2 bicubic with anti-ringing, 3 bilinear (needs a linear sampler).
const SCALE = HEADER + `
uniform vec2 output_size;
uniform int mode;
vec4 cubic_weights(float t) {
  return vec4(-t + 2.0 * t * t - t * t * t, 2.0 - 5.0 * t * t + 3.0 * t * t * t,
              t + 4.0 * t * t - 3.0 * t * t * t, -t * t + t * t * t) * 0.5;
}
vec3 bicubic(vec2 position, ivec2 size, bool anti_ringing) {
  ivec2 origin = ivec2(floor(position));
  vec4 wx = cubic_weights(fract(position.x));
  vec4 wy = cubic_weights(fract(position.y));
  vec3 result = vec3(0.0), local_min = vec3(1.0), local_max = vec3(0.0);
  for (int y = 0; y < 4; ++y) {
    for (int x = 0; x < 4; ++x) {
      ivec2 p = clamp(origin + ivec2(x - 1, y - 1), ivec2(0), size - 1);
      vec3 s = texelFetch(source_image, p, 0).rgb;
      result += s * wx[x] * wy[y];
      if (anti_ringing && x >= 1 && x <= 2 && y >= 1 && y <= 2) {
        local_min = min(local_min, s);
        local_max = max(local_max, s);
      }
    }
  }
  // Keep the cubic's negative lobes from overshooting the nearest texels.
  return anti_ringing ? clamp(result, local_min, local_max) : clamp(result, 0.0, 1.0);
}
void main() {
  ivec2 size = textureSize(source_image, 0);
  vec2 frag = vec2(gl_FragCoord.x, output_size.y - gl_FragCoord.y);
  if (mode == 0) {
    output_color = vec4(texelFetch(source_image, ivec2(frag * vec2(size) / output_size), 0).rgb, 1.0);
  } else if (mode == 3) {
    output_color = vec4(texture(source_image, frag / output_size).rgb, 1.0);
  } else {
    output_color = vec4(bicubic(frag / output_size * vec2(size) - 0.5, size, mode == 2), 1.0);
  }
}`;

// Edge anti-aliasing in the manner of FXAA: find edges by luma contrast, follow
// each one to both ends, and shift the sample across it by how near an end is.
// Works best before scaling, while the steps are still sharp. Spreading the samples
// to match an enlargement left dotted edges. It keeps the input's orientation.
const FXAA = HEADER + `
float luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }
void main() {
  vec2 px = 1.0 / vec2(textureSize(source_image, 0)), uv = gl_FragCoord.xy * px;
  vec3 color = texture(source_image, uv).rgb;
  output_color = vec4(color, 1.0);
#define AT(x, y) luma(texture(source_image, uv + px * vec2(x, y)).rgb)
  float m = luma(color), n = AT(0, -1), s = AT(0, 1), w = AT(-1, 0), e = AT(1, 0);
  float high = max(m, max(max(n, s), max(w, e))), low = min(m, min(min(n, s), min(w, e)));
  float contrast = high - low;
  if (contrast < max(0.0312, high * 0.125)) return;
  float nw = AT(-1, -1), ne = AT(1, -1), sw = AT(-1, 1), se = AT(1, 1);
  bool horizontal =
    abs(nw + sw - 2.0 * w) + 2.0 * abs(n + s - 2.0 * m) + abs(ne + se - 2.0 * e) >=
    abs(nw + ne - 2.0 * n) + 2.0 * abs(w + e - 2.0 * m) + abs(sw + se - 2.0 * s);
  float before = horizontal ? n : w, after = horizontal ? s : e;
  bool back = abs(before - m) >= abs(after - m);
  float gradient = max(abs(before - m), abs(after - m)) * 0.25;
  vec2 across = (horizontal ? vec2(0, px.y) : vec2(px.x, 0)) * (back ? -1.0 : 1.0);
  vec2 along = horizontal ? vec2(px.x, 0) : vec2(0, px.y);
  float edge = 0.5 * (m + (back ? before : after));
  vec2 start = uv + across * 0.5;
  float end[2], far[2];
  for (int side = 0; side < 2; ++side) {
    far[side] = 0.0;
    for (int i = 0; i < 10; ++i) {
      far[side] += i < 5 ? 1.0 : i < 8 ? 2.0 : 4.0;
      end[side] = luma(texture(source_image, start + along * (side == 0 ? -far[side] : far[side])).rgb) - edge;
      if (abs(end[side]) >= gradient) break;
    }
  }
  int nearest = far[0] < far[1] ? 0 : 1;
  // Only move if the near end turns away from this pixel's side of the edge.
  float shift = (end[nearest] < 0.0) != (m < edge) ? 0.5 - far[nearest] / (far[0] + far[1]) : 0.0;
  float average = (2.0 * (n + s + w + e) + nw + ne + sw + se) / 12.0;
  float single = smoothstep(0.0, 1.0, clamp(abs(average - m) / contrast, 0.0, 1.0));
  shift = max(shift, single * single * 0.75);
  output_color = vec4(texture(source_image, uv + across * shift).rgb, 1.0);
}`;

async function fetchText(name) {
  const reply = await fetch(`fsr/${name}`);
  if (!reply.ok) throw new Error(`could not load ${name}`);
  return reply.text();
}

// FSR 1 EASU from AMD's headers. WebGL2 has no textureGather, so gather is
// four texel fetches with the same component order (x: 0,1  y: 1,1
// z: 1,0  w: 0,0), and the two GLSL bit-field helpers that need ES 3.1
// take the portable forms from the same header's HLSL path.
export async function fsrSource(load = fetchText) {
  let [a, fsr] = await Promise.all([load("ffx_a.h"), load("ffx_fsr1.h")]);
  const replace = (from, to) => {
    if (!a.includes(from)) throw new Error("unexpected ffx_a.h");
    a = a.replace(from, to);
  };
  replace(" AU1 ABfe(AU1 src,AU1 off,AU1 bits){return bitfieldExtract(src,ASU1(off),ASU1(bits));}",
    " AU1 ABfe(AU1 src,AU1 off,AU1 bits){AU1 mask=(1u<<bits)-1u;return (src>>off)&mask;}");
  replace(" AU1 ABfiM(AU1 src,AU1 ins,AU1 bits){return bitfieldInsert(src,ins,0,ASU1(bits));}",
    " AU1 ABfiM(AU1 src,AU1 ins,AU1 bits){AU1 mask=(1u<<bits)-1u;return (ins&mask)|(src&(~mask));}");
  // GLSL ES has no implicit int to uint conversion: the setup functions
  // zero their uint constants with plain 0.
  const zeroed = /(con\d?\[\d\](?:=con\d?\[\d\])*)=0;/g;
  if (!zeroed.test(fsr)) throw new Error("unexpected ffx_fsr1.h");
  fsr = fsr.replace(zeroed, "$1=0u;");
  return HEADER + `
uniform vec2 output_size;
#define A_GPU 1
#define A_GLSL 1
#define A_SKIP_EXT 1
${a}
#define FSR_EASU_F 1
vec4 gather(vec2 p, int c) {
  ivec2 size = textureSize(source_image, 0);
  ivec2 i = ivec2(floor(p * vec2(size) - 0.5));
  ivec2 hi = size - 1;
  return vec4(texelFetch(source_image, clamp(i + ivec2(0, 1), ivec2(0), hi), 0)[c],
              texelFetch(source_image, clamp(i + ivec2(1, 1), ivec2(0), hi), 0)[c],
              texelFetch(source_image, clamp(i + ivec2(1, 0), ivec2(0), hi), 0)[c],
              texelFetch(source_image, clamp(i, ivec2(0), hi), 0)[c]);
}
AF4 FsrEasuRF(AF2 p) { return gather(p, 0); }
AF4 FsrEasuGF(AF2 p) { return gather(p, 1); }
AF4 FsrEasuBF(AF2 p) { return gather(p, 2); }
${fsr}
void main() {
  ivec2 size = textureSize(source_image, 0);
  uvec4 con0, con1, con2, con3;
  FsrEasuCon(con0, con1, con2, con3, float(size.x), float(size.y), float(size.x), float(size.y),
             output_size.x, output_size.y);
  vec3 color;
  FsrEasuF(color, uvec2(uint(gl_FragCoord.x), uint(output_size.y - gl_FragCoord.y)), con0, con1, con2, con3);
  output_color = vec4(color, 1.0);
}`;
}

export class GlRenderer {
  // Returns null when the browser has no WebGL2; the caller then uses 2D.
  static create(canvas, onNotice, onLog = () => {}) {
    const gl = canvas.getContext("webgl2", {
      alpha: false, antialias: false, depth: false, stencil: false,
      desynchronized: true, powerPreference: "high-performance", preserveDrawingBuffer: false,
    });
    return gl ? new GlRenderer(canvas, gl, onNotice, onLog) : null;
  }

  constructor(canvas, gl, onNotice, onLog) {
    this.canvas = canvas;
    this.gl = gl;
    this.notice = onNotice;
    this.log = onLog;
    this.fsr = null;        // compiled on first use
    this.fsrFailed = false;
    canvas.addEventListener("webglcontextlost", (event) => {
      event.preventDefault();
      this.lost = true;
      this.log("WebGL context lost: nothing is drawn until the browser restores it");
    });
    canvas.addEventListener("webglcontextrestored", () => {
      this.lost = false;
      this.setup();
      this.log("WebGL context restored");
    });
    this.setup();
  }

  describe() {
    const gl = this.gl;
    const info = gl.getExtension("WEBGL_debug_renderer_info");
    return String(gl.getParameter(info ? info.UNMASKED_RENDERER_WEBGL : gl.RENDERER));
  }

  setup() {
    const gl = this.gl;
    this.programs = {
      yuv: this.program(YUV), deblock: this.program(DEBLOCK), scale: this.program(SCALE),
      jpegDeblock: this.program(JPEG_DEBLOCK), fxaa: this.program(FXAA),
    };
    this.smooth = gl.createSampler();
    gl.samplerParameteri(this.smooth, gl.TEXTURE_MIN_FILTER, gl.LINEAR);
    gl.samplerParameteri(this.smooth, gl.TEXTURE_MAG_FILTER, gl.LINEAR);
    gl.samplerParameteri(this.smooth, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
    gl.samplerParameteri(this.smooth, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
    this.passes = {}; // output textures of the optional anti-aliasing passes
    this.bufferedTextures = [];
    this.motionPair = null;
    const yuv = this.programs.yuv;
    for (const name of ["plane_y", "plane_u", "plane_v", "nv12", "range", "matrix"]) {
      yuv[name] = gl.getUniformLocation(yuv.program, name);
    }
    const jpeg = this.programs.jpegDeblock;
    for (const name of ["steps", "cell", "across_y", "plane_size"]) jpeg[name] = gl.getUniformLocation(jpeg.program, name);
    this.planes = [this.texture(), this.texture(gl.LINEAR), this.texture(gl.LINEAR)];
    // JPEG deblocking: luma and chroma step maps, the half-filtered plane,
    // and the filtered planes the YUV pass then reads.
    this.stepMaps = [this.texture(), this.texture()];
    this.halfFiltered = this.texture();
    this.filtered = [this.texture(), this.texture(gl.LINEAR), this.texture(gl.LINEAR)];
    this.planeSize = this.stepSize = this.filteredSize = "";
    this.staged = null;
    if (this.fsr) this.fsr = null, this.loadFsr();
    this.vao = gl.createVertexArray();
    this.source = this.texture();
    this.deblocked = this.texture();
    this.framebuffer = gl.createFramebuffer();
    this.width = this.height = 0;
  }

  texture(filter = this.gl.NEAREST) {
    const gl = this.gl;
    const texture = gl.createTexture();
    gl.bindTexture(gl.TEXTURE_2D, texture);
    for (const [name, value] of [[gl.TEXTURE_MIN_FILTER, filter], [gl.TEXTURE_MAG_FILTER, filter],
      [gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE], [gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE]]) {
      gl.texParameteri(gl.TEXTURE_2D, name, value);
    }
    return texture;
  }

  program(fragment) {
    const gl = this.gl;
    const compile = (type, source) => {
      const shader = gl.createShader(type);
      gl.shaderSource(shader, source);
      gl.compileShader(shader);
      if (!gl.getShaderParameter(shader, gl.COMPILE_STATUS)) {
        throw new Error(gl.getShaderInfoLog(shader) || "shader did not compile");
      }
      return shader;
    };
    const program = gl.createProgram();
    gl.attachShader(program, compile(gl.VERTEX_SHADER, VERTEX));
    gl.attachShader(program, compile(gl.FRAGMENT_SHADER, fragment));
    gl.linkProgram(program);
    if (!gl.getProgramParameter(program, gl.LINK_STATUS)) {
      throw new Error(gl.getProgramInfoLog(program) || "shader did not link");
    }
    return {
      program,
      source: gl.getUniformLocation(program, "source_image"),
      outputSize: gl.getUniformLocation(program, "output_size"),
      mode: gl.getUniformLocation(program, "mode"),
    };
  }

  loadFsr() {
    if (this.fsr || this.fsrLoading || this.fsrFailed) return;
    this.fsrLoading = fsrSource()
      .then((source) => { this.fsr = this.program(source); })
      .catch((error) => {
        this.fsrFailed = true;
        this.notice(`FSR is unavailable in this browser (${error.message.split("\n")[0]}). Using bicubic.`);
      })
      .finally(() => { this.fsrLoading = null; });
  }

  // True for frames whose planes stage() can copy: CPU-backed I420 or NV12.
  canStage(frame) {
    return !this.lost && (frame.format === "I420" || frame.format === "NV12");
  }

  // Copies a frame's YUV planes into a reused buffer. The caller closes the
  // frame afterwards and then calls draw(null, ...).
  async stage(frame) {
    const bytes = frame.allocationSize();
    if (!this.buffer || this.buffer.byteLength < bytes) this.buffer = new Uint8Array(bytes);
    const layout = await frame.copyTo(this.buffer);
    const { width, height } = frame.visibleRect;
    const space = frame.colorSpace ?? {};
    this.staged = {
      nv12: frame.format === "NV12", width, height, layout,
      matrix: MATRICES[space.matrix] ?? (height >= 720 ? MATRICES.bt709 : MATRICES.smpte170m),
      fullRange: space.fullRange === true,
    };
  }

  // Stages a JPEG picture from tiles.js: I420 planes back to back, BT.709
  // limited range like the desktop's default colour profile. The sender puts
  // the captured YCbCr into the JPEG unchanged. With steps, the planes are
  // deblocked first. Nothing is copied: call draw(null, ...) before the data
  // changes.
  stageI420({ width, height, data, steps }, deblock) {
    const luma = width * height, chroma = luma / 4;
    this.staged = {
      nv12: false, width, height, source: data,
      layout: [{ offset: 0, stride: width }, { offset: luma, stride: width / 2 }, { offset: luma + chroma, stride: width / 2 }],
      matrix: MATRICES.bt709, fullRange: false, steps: deblock ? steps : null,
    };
  }

  // Filters the uploaded I420 planes into this.filtered (JPEG_DEBLOCK).
  deblockPlanes(f, cw, ch) {
    const gl = this.gl, program = this.programs.jpegDeblock;
    const size = `${f.steps.cells}x${f.steps.rows}`;
    [f.steps.luma, f.steps.chroma].forEach((map, i) => {
      gl.bindTexture(gl.TEXTURE_2D, this.stepMaps[i]);
      if (size !== this.stepSize) gl.texImage2D(gl.TEXTURE_2D, 0, gl.R8, f.steps.cells, f.steps.rows, 0, gl.RED, gl.UNSIGNED_BYTE, null);
      gl.texSubImage2D(gl.TEXTURE_2D, 0, 0, 0, f.steps.cells, f.steps.rows, gl.RED, gl.UNSIGNED_BYTE, map);
    });
    this.stepSize = size;
    const planeSize = `${f.width}x${f.height}`;
    if (planeSize !== this.filteredSize) {
      this.filteredSize = planeSize;
      [[this.halfFiltered, f.width, f.height], [this.filtered[0], f.width, f.height],
        [this.filtered[1], cw, ch], [this.filtered[2], cw, ch]].forEach(([texture, w, h]) => {
        gl.bindTexture(gl.TEXTURE_2D, texture);
        gl.texImage2D(gl.TEXTURE_2D, 0, gl.R8, w, h, 0, gl.RED, gl.UNSIGNED_BYTE, null);
      });
    }
    gl.useProgram(program.program);
    gl.uniform1i(program.source, 0);
    gl.uniform1i(program.steps, 1);
    gl.bindFramebuffer(gl.FRAMEBUFFER, this.framebuffer);
    for (let i = 0; i < 3; i++) {
      const [w, h] = i ? [cw, ch] : [f.width, f.height];
      gl.viewport(0, 0, w, h);
      gl.uniform1i(program.cell, i ? 8 : 16);
      gl.uniform2i(program.plane_size, w, h);
      gl.activeTexture(gl.TEXTURE1);
      gl.bindTexture(gl.TEXTURE_2D, this.stepMaps[i ? 1 : 0]);
      // The half-filtered texture is luma-sized; chroma uses its corner.
      for (const [axis, from, to] of [[0, this.planes[i], this.halfFiltered], [1, this.halfFiltered, this.filtered[i]]]) {
        gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, to, 0);
        gl.activeTexture(gl.TEXTURE0);
        gl.bindTexture(gl.TEXTURE_2D, from);
        gl.uniform1i(program.across_y, axis);
        gl.drawArrays(gl.TRIANGLES, 0, 3);
      }
    }
    gl.bindFramebuffer(gl.FRAMEBUFFER, null);
    return this.filtered;
  }

  uploadStaged(target = this.source) {
    const gl = this.gl, f = this.staged;
    this.staged = null;
    const cw = Math.ceil(f.width / 2), ch = Math.ceil(f.height / 2);
    const size = `${f.width}x${f.height}${f.nv12 ? "n" : "i"}`;
    const formats = [
      [gl.R8, gl.RED, f.width, f.height, 1],
      f.nv12 ? [gl.RG8, gl.RG, cw, ch, 2] : [gl.R8, gl.RED, cw, ch, 1],
      [gl.R8, gl.RED, cw, ch, 1],
    ];
    gl.pixelStorei(gl.UNPACK_ALIGNMENT, 1);
    for (let i = 0; i < (f.nv12 ? 2 : 3); i++) {
      const [internal, format, w, h, bytesPerPixel] = formats[i];
      gl.bindTexture(gl.TEXTURE_2D, this.planes[i]);
      if (size !== this.planeSize) gl.texImage2D(gl.TEXTURE_2D, 0, internal, w, h, 0, format, gl.UNSIGNED_BYTE, null);
      gl.pixelStorei(gl.UNPACK_ROW_LENGTH, f.layout[i].stride / bytesPerPixel);
      gl.texSubImage2D(gl.TEXTURE_2D, 0, 0, 0, w, h, format, gl.UNSIGNED_BYTE, f.source ?? this.buffer, f.layout[i].offset);
    }
    gl.pixelStorei(gl.UNPACK_ROW_LENGTH, 0);
    this.planeSize = size;
    const planes = f.steps ? this.deblockPlanes(f, cw, ch) : this.planes;

    const yuv = this.programs.yuv;
    gl.bindFramebuffer(gl.FRAMEBUFFER, this.framebuffer);
    gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, target, 0);
    gl.viewport(0, 0, f.width, f.height);
    gl.useProgram(yuv.program);
    for (let i = 0; i < 3; i++) {
      gl.activeTexture(gl.TEXTURE0 + i);
      gl.bindTexture(gl.TEXTURE_2D, planes[f.nv12 && i === 2 ? 1 : i]);
    }
    gl.uniform1i(yuv.plane_y, 0);
    gl.uniform1i(yuv.plane_u, 1);
    gl.uniform1i(yuv.plane_v, 2);
    gl.uniform1i(yuv.nv12, f.nv12 ? 1 : 0);
    if (f.fullRange) gl.uniform3f(yuv.range, 0, 1, 1);
    else gl.uniform3f(yuv.range, 16 / 255, 255 / 219, 255 / 224);
    gl.uniform4fv(yuv.matrix, f.matrix);
    gl.drawArrays(gl.TRIANGLES, 0, 3);
    gl.bindFramebuffer(gl.FRAMEBUFFER, null);
    gl.activeTexture(gl.TEXTURE0);
  }

  // Makes the named pass texture the draw target, (re)allocating it on a new size.
  target(name, width, height) {
    const gl = this.gl;
    const pass = this.passes[name] ??= { texture: this.texture() };
    gl.bindTexture(gl.TEXTURE_2D, pass.texture);
    if (pass.width !== width || pass.height !== height) {
      gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA8, width, height, 0, gl.RGBA, gl.UNSIGNED_BYTE, null);
      Object.assign(pass, { width, height });
    }
    gl.bindFramebuffer(gl.FRAMEBUFFER, this.framebuffer);
    gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, pass.texture, 0);
    return pass.texture;
  }

  antialias(input, width, height) {
    const gl = this.gl, program = this.programs.fxaa;
    gl.viewport(0, 0, width, height);
    gl.useProgram(program.program);
    gl.bindTexture(gl.TEXTURE_2D, input);
    gl.bindSampler(0, this.smooth);
    gl.uniform1i(program.source, 0);
    gl.drawArrays(gl.TRIANGLES, 0, 3);
    gl.bindSampler(0, null);
  }

  bufferI420(image) {
    if (this.lost) return null;
    const gl = this.gl;
    gl.activeTexture(gl.TEXTURE0);
    const { width, height } = image;
    const pool = this.bufferedTextures;
    const buffer = pool.pop() ?? { texture: this.texture(gl.LINEAR) };
    if (buffer.width !== width || buffer.height !== height) {
      gl.bindTexture(gl.TEXTURE_2D, buffer.texture);
      gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA8, width, height, 0, gl.RGBA, gl.UNSIGNED_BYTE, null);
      Object.assign(buffer, { width, height });
    }
    this.stageI420(image, false);
    gl.bindVertexArray(this.vao);
    this.uploadStaged(buffer.texture);
    return { pool, buffer, width, height };
  }

  releaseBuffered(frame) {
    if (frame.pool === this.bufferedTextures) frame.pool.push(frame.buffer);
  }

  clearBuffered() {
    for (const { texture } of this.bufferedTextures) this.gl.deleteTexture(texture);
    this.bufferedTextures.length = 0;
    this.motionPair = null;
    for (const name of ["motion", "interpolated"]) {
      if (this.passes[name]) this.gl.deleteTexture(this.passes[name].texture);
      delete this.passes[name];
    }
  }

  drawBuffered(previous, next, fraction, view) {
    if (this.lost || previous.pool !== this.bufferedTextures) return false;
    const gl = this.gl;
    const { width, height } = previous;
    gl.bindVertexArray(this.vao);
    let input = previous.buffer.texture;
    if (next?.pool === previous.pool && width === next.width && height === next.height) {
      if (!this.programs.motion) {
        const motion = this.programs.motion = this.program(MOTION);
        const interpolate = this.programs.interpolate = this.program(INTERPOLATE);
        for (const p of [motion, interpolate]) p.next = gl.getUniformLocation(p.program, "next_image");
        interpolate.grid = gl.getUniformLocation(interpolate.program, "motion_grid");
        interpolate.fraction = gl.getUniformLocation(interpolate.program, "fraction");
      }
      const { motion, interpolate } = this.programs;
      gl.activeTexture(gl.TEXTURE1);
      gl.bindTexture(gl.TEXTURE_2D, next.buffer.texture);
      gl.activeTexture(gl.TEXTURE0);
      if (this.motionPair?.previous !== previous || this.motionPair.next !== next) {
        const cols = Math.ceil(width / 24), rows = Math.ceil(height / 24);
        this.target("motion", cols, rows);
        gl.viewport(0, 0, cols, rows);
        gl.useProgram(motion.program);
        gl.uniform1i(motion.source, 0);
        gl.uniform1i(motion.next, 1);
        gl.bindTexture(gl.TEXTURE_2D, input);
        gl.drawArrays(gl.TRIANGLES, 0, 3);
        this.motionPair = { previous, next };
      }
      const output = this.target("interpolated", width, height);
      gl.viewport(0, 0, width, height);
      gl.useProgram(interpolate.program);
      gl.uniform1i(interpolate.source, 0);
      gl.uniform1i(interpolate.next, 1);
      gl.uniform1i(interpolate.grid, 2);
      gl.uniform1f(interpolate.fraction, fraction);
      gl.activeTexture(gl.TEXTURE2);
      gl.bindTexture(gl.TEXTURE_2D, this.passes.motion.texture);
      gl.bindSampler(2, this.smooth);
      gl.activeTexture(gl.TEXTURE0);
      gl.bindTexture(gl.TEXTURE_2D, input);
      gl.drawArrays(gl.TRIANGLES, 0, 3);
      gl.bindSampler(2, null);
      gl.bindFramebuffer(gl.FRAMEBUFFER, null);
      input = output;
    }
    return this.present(input, width, height, view);
  }

  // antialias is "off", "before" or "after" scaling. Sizes in device pixels. output is the picture's area on screen. With
  // image null, draws the frame stage() or stageI420() staged.
  draw(image, width, height, view) {
    if (this.lost) return false;
    const gl = this.gl;
    if (width !== this.width || height !== this.height) {
      this.width = width;
      this.height = height;
      for (const texture of [this.source, this.deblocked]) {
        gl.bindTexture(gl.TEXTURE_2D, texture);
        gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA8, width, height, 0, gl.RGBA, gl.UNSIGNED_BYTE, null);
      }
    }
    gl.bindVertexArray(this.vao);
    gl.activeTexture(gl.TEXTURE0);
    if (image) {
      gl.bindTexture(gl.TEXTURE_2D, this.source);
      gl.texSubImage2D(gl.TEXTURE_2D, 0, 0, 0, gl.RGBA, gl.UNSIGNED_BYTE, image);
    } else if (this.staged) {
      this.uploadStaged();
    } else {
      return false;
    }

    let input = this.source;
    if (view.deblock) {
      gl.bindFramebuffer(gl.FRAMEBUFFER, this.framebuffer);
      gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, this.deblocked, 0);
      gl.viewport(0, 0, width, height);
      gl.useProgram(this.programs.deblock.program);
      gl.uniform1i(this.programs.deblock.source, 0);
      gl.drawArrays(gl.TRIANGLES, 0, 3);
      gl.bindFramebuffer(gl.FRAMEBUFFER, null);
      input = this.deblocked;
    }

    return this.present(input, width, height, view);
  }

  present(input, width, height, { scaling, antialias = "off", outputWidth, outputHeight }) {
    const gl = this.gl;
    if (antialias === "before") {
      const smoothed = this.target("before", width, height);
      this.antialias(input, width, height);
      gl.bindFramebuffer(gl.FRAMEBUFFER, null);
      input = smoothed;
    }

    // Linear lets the compositor scale the source-sized canvas, which
    // draws the fewest pixels. The other filters draw at screen size.
    const enlarge = outputWidth > width || outputHeight > height;
    if (scaling === "fsr" && enlarge) this.loadFsr();
    let program = this.programs.scale, mode = 0;
    let outW = width, outH = height;
    // Anti-aliasing after scaling needs the enlarged picture here.
    const bilinear = scaling === "linear" && antialias === "after";
    if ((scaling !== "linear" || bilinear) && outputWidth > 0 && outputHeight > 0) {
      outW = outputWidth;
      outH = outputHeight;
      mode = bilinear ? 3 : scaling === "bicubic-ar" ? 2 : 1;
      if (scaling === "fsr" && enlarge && this.fsr) program = this.fsr;
    }
    if (this.canvas.width !== outW || this.canvas.height !== outH) {
      this.canvas.width = outW;
      this.canvas.height = outH;
    }
    const scaled = antialias === "after" ? this.target("scaled", outW, outH) : null;
    gl.viewport(0, 0, outW, outH);
    gl.useProgram(program.program);
    gl.bindTexture(gl.TEXTURE_2D, input);
    gl.uniform1i(program.source, 0);
    gl.uniform2f(program.outputSize, outW, outH);
    if (program.mode) gl.uniform1i(program.mode, mode);
    if (bilinear) gl.bindSampler(0, this.smooth);
    gl.drawArrays(gl.TRIANGLES, 0, 3);
    gl.bindSampler(0, null);
    if (scaled) {
      gl.bindFramebuffer(gl.FRAMEBUFFER, null);
      this.antialias(scaled, outW, outH);
    }
    return true;
  }

  clear() {
    if (this.lost) return;
    const gl = this.gl;
    gl.bindFramebuffer(gl.FRAMEBUFFER, null);
    gl.viewport(0, 0, this.canvas.width, this.canvas.height);
    gl.clearColor(0, 0, 0, 1);
    gl.clear(gl.COLOR_BUFFER_BIT);
  }
}
