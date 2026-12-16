// Hierarchical block matching estimates flow in both directions. The final
// pass samples the original RGB textures at full output resolution.
const BLOCK = 8;
const FACTORS = [8, 4, 2, 1];

const REDUCE = `
@group(0) @binding(0) var input_image: texture_2d<f32>;
@group(0) @binding(1) var linear_filter: sampler;
@group(0) @binding(2) var reduced: texture_storage_2d<rgba8unorm, write>;
@compute @workgroup_size(16, 8)
fn reduce(@builtin(global_invocation_id) id: vec3u) {
  let size = textureDimensions(reduced);
  if (any(id.xy >= size)) { return; }
  let uv = (vec2f(id.xy) + .5) * 2.0 / vec2f(textureDimensions(input_image));
  let rgb = textureSampleLevel(input_image, linear_filter, uv, 0).rgb;
  let luma = dot(rgb, vec3f(.2126, .7152, .0722));
  textureStore(reduced, vec2i(id.xy), vec4f(vec3f(luma), 1));
}`;

const MATCH = `
override factor: f32;
override coarse: bool;
@group(0) @binding(0) var source: texture_2d<f32>;
@group(0) @binding(1) var target_image: texture_2d<f32>;
@group(0) @binding(2) var parent: texture_2d<f32>;
@group(0) @binding(3) var linear_filter: sampler;
@group(0) @binding(4) var vectors: texture_storage_2d<rgba16float, write>;

const luminance = vec3f(.2126, .7152, .0722);
const taps = array<vec2f, 9>(vec2f(0,0), vec2f(-3,0), vec2f(3,0), vec2f(0,-3),
  vec2f(0,3), vec2f(-3,-3), vec2f(3,-3), vec2f(-3,3), vec2f(3,3));
var<private> reference: array<f32, 9>;

fn error(point: vec2f, displacement: vec2f, size: vec2f) -> f32 {
  let shifted = point + displacement;
  if (any(shifted < vec2f(0)) || any(shifted > size)) { return 1.0; }
  var sum = 0.0;
  for (var i = 0u; i < 9u; i++) {
    let value = dot(textureSampleLevel(target_image, linear_filter, (shifted + taps[i]) / size, 0).rgb, luminance);
    sum += abs(reference[i] - value);
  }
  return sum / 9.0;
}

@compute @workgroup_size(8, 4)
fn match_flow(@builtin(global_invocation_id) id: vec3u) {
  let grid = textureDimensions(vectors);
  if (any(id.xy >= grid)) { return; }
  let size = vec2f(textureDimensions(source));
  let point = min((vec2f(id.xy) + .5) * ${BLOCK}.0, size - .5);
  for (var i = 0u; i < 9u; i++) {
    reference[i] = dot(textureSampleLevel(source, linear_filter, (point + taps[i]) / size, 0).rgb, luminance);
  }
  var seed = vec2f(0);
  if (!coarse) {
    let parent_extent = vec2f(textureDimensions(parent)) * ${BLOCK * 2}.0;
    seed = textureSampleLevel(parent, linear_filter, point / parent_extent, 0).rg / factor;
    // A bilinear sample can average two objects into a motion vector that
    // belongs to neither. At the last level, try the surrounding vectors too.
    if (factor == 1.0) {
      let cell = vec2i(floor(point / ${BLOCK * 2}.0 - .5));
      let limit = vec2i(textureDimensions(parent)) - 1;
      var seed_score = error(point, seed, size);
      for (var y = 0; y < 2; y++) {
        for (var x = 0; x < 2; x++) {
          let position = clamp(cell + vec2i(x,y), vec2i(0), limit);
          let candidate = textureLoad(parent, position, 0).rg;
          let score = error(point, candidate, size) + .002;
          if (score < seed_score) { seed = candidate; seed_score = score; }
        }
      }
    }
  }
  let radius = select(1, 4, coarse);
  let step = select(1.0, 2.0, coarse);
  var best = seed;
  let zero_error = error(point, vec2f(0), size);
  var best_error = error(point, seed, size);
  var score = best_error + .0002 * length(seed);
  // Reconsider zero when the coarse estimate crosses a motion boundary.
  if (zero_error < score) { best = vec2f(0); best_error = zero_error; score = zero_error; }
  if (score > .004) {
    for (var y = -radius; y <= radius; y++) {
      for (var x = -radius; x <= radius; x++) {
        let delta = vec2f(f32(x), f32(y)) * step;
        let candidate = seed + delta;
        let residual = error(point, candidate, size);
        let candidate_score = residual + .001 * length(delta) + .0002 * length(candidate);
        if (candidate_score < score) {
          best = candidate;
          best_error = residual;
          score = candidate_score;
        }
      }
    }
    if (coarse) {
      let origin = best;
      for (var y = -1; y <= 1; y++) {
        for (var x = -1; x <= 1; x++) {
          let candidate = origin + vec2f(f32(x), f32(y));
          let residual = error(point, candidate, size);
          let candidate_score = residual + .0012 * length(candidate);
          if (candidate_score < score) {
            best = candidate;
            best_error = residual;
            score = candidate_score;
          }
        }
      }
    }
  }
  textureStore(vectors, vec2i(id.xy), vec4f(best * factor, best_error, 0));
}`;

const CUT = `
@group(0) @binding(0) var flow: texture_2d<f32>;
@group(0) @binding(1) var<storage, read_write> cut: u32;
var<workgroup> votes: array<u32, 128>;
@compute @workgroup_size(128)
fn detect_cut(@builtin(local_invocation_index) lane: u32) {
  let size = textureDimensions(flow);
  let pixels = size.x * size.y;
  var count = 0u;
  for (var i = lane; i < pixels; i += 128u) {
    if (textureLoad(flow, vec2i(vec2u(i % size.x, i / size.x)), 0).b > .15) { count++; }
  }
  votes[lane] = count;
  workgroupBarrier();
  for (var step = 64u; step > 0u; step >>= 1u) {
    if (lane < step) { votes[lane] += votes[lane+step]; }
    workgroupBarrier();
  }
  if (lane == 0u) { cut = u32(votes[0] * 4u > pixels * 3u); }
}`;

const WARP = `
@group(0) @binding(0) var left_image: texture_2d<f32>;
@group(0) @binding(1) var right_image: texture_2d<f32>;
@group(0) @binding(2) var forward: texture_2d<f32>;
@group(0) @binding(3) var backward: texture_2d<f32>;
@group(0) @binding(4) var linear_filter: sampler;
@group(0) @binding(5) var<uniform> fraction: f32;
@group(0) @binding(6) var<storage, read> cut: u32;
@group(0) @binding(7) var output_image: texture_storage_2d<rgba8unorm, write>;

fn flow_at(field: texture_2d<f32>, point: vec2f) -> vec3f {
  return textureSampleLevel(field, linear_filter, point / (vec2f(textureDimensions(field)) * ${BLOCK}.0), 0).rgb;
}
fn color_at(image: texture_2d<f32>, point: vec2f, size: vec2f) -> vec3f {
  return textureSampleLevel(image, linear_filter, point/size, 0).rgb;
}
fn confidence(motion: vec3f, reverse: vec3f) -> f32 {
  let closure = length(motion.xy + reverse.xy);
  return (1.0 - smoothstep(.025, .12, motion.z)) *
    (1.0 - smoothstep(1.5, 5.0 + .12*length(motion.xy), closure));
}
fn warp_point(field: texture_2d<f32>, point: vec2f, t: f32) -> vec2f {
  var candidate = point - t*flow_at(field, point).xy;
  candidate = mix(candidate, point - t*flow_at(field, candidate).xy, .75);
  return mix(candidate, point - t*flow_at(field, candidate).xy, .75);
}
@compute @workgroup_size(16, 8)
fn warp(@builtin(global_invocation_id) id: vec3u) {
  let extents = textureDimensions(output_image);
  if (any(id.xy >= extents)) { return; }
  let size = vec2f(extents);
  let p = vec2f(id.xy) + .5;
  var fallback = color_at(left_image, p, size);
  var output_color = fallback;
  if (cut == 0u) {
    let unwarped_right = color_at(right_image, p, size);
    let nearly_static = 1.0 - smoothstep(.03, .16, length(fallback - unwarped_right));
    fallback = mix(fallback, unwarped_right, fraction * nearly_static);
    output_color = fallback;
    let x = warp_point(forward, p, fraction);
    let y = warp_point(backward, p, 1.0-fraction);
    let v = flow_at(forward, x);
    let w = flow_at(backward, y);
    let a = color_at(left_image, x, size);
    let b = color_at(right_image, y, size);
    let ca = confidence(v, flow_at(backward, x + v.xy));
    let cb = confidence(w, flow_at(forward, y + w.xy));
    let wa = (1.0-fraction)*ca;
    let wb = fraction*cb;
    let difference = length(a-b);
    if (wa+wb > .05) {
      let merged = (wa*a + wb*b) / (wa+wb);
      let sharper = select(a, b, wb > wa);
      output_color = mix(fallback, mix(merged, sharper, smoothstep(.08,.28,difference)), smoothstep(.05,.30,wa+wb));
    }
  }
  textureStore(output_image, vec2i(id.xy), vec4f(output_color, 1));
}`;

const textureUsage = () => GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.STORAGE_BINDING;

async function compile(device, code, entryPoint, constants) {
  const module = device.createShaderModule({ code, label: entryPoint });
  const diagnostics = await module.getCompilationInfo();
  const errors = diagnostics.messages.filter(({ type }) => type === "error");
  if (errors.length) throw new Error(errors.map(({ message }) => message).join("\n"));
  return device.createComputePipelineAsync({ label: entryPoint, layout: "auto", compute: { module, entryPoint, constants } });
}

export class PyramidFlow {
  static async create(device, width, height) {
    const [reduce, cut, warp, ...match] = await Promise.all([
      compile(device, REDUCE, "reduce"),
      compile(device, CUT, "detect_cut"),
      compile(device, WARP, "warp"),
      ...FACTORS.map((factor, index) => compile(device, MATCH, "match_flow", { factor, coarse: index === 0 ? 1 : 0 })),
    ]);
    return new PyramidFlow(device, width, height, { reduce, cut, warp, match });
  }

  constructor(device, width, height, pipelines) {
    this.device = device;
    this.width = width;
    this.height = height;
    this.pipeline = pipelines;
    this.sampler = device.createSampler({ minFilter: "linear", magFilter: "linear" });
    const texture = (width, height, format = "rgba8unorm", extraUsage = 0) => {
      const object = device.createTexture({ size: [width, height], format, usage: textureUsage() | extraUsage });
      return { object, view: object.createView(), width, height };
    };
    this.output = texture(width, height, "rgba8unorm", GPUTextureUsage.COPY_SRC);
    this.levels = FACTORS.map((factor) => {
      const w = Math.ceil(width / factor), h = Math.ceil(height / factor);
      return {
        images: factor > 1 ? [texture(w, h), texture(w, h)] : [],
        flows: [0, 1].map(() => texture(Math.ceil(w / BLOCK), Math.ceil(h / BLOCK), "rgba16float")),
      };
    });
    this.cut = device.createBuffer({ size: 4, usage: GPUBufferUsage.STORAGE });
    this.fraction = device.createBuffer({ size: 4, usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST });
  }

  pass(encoder, pipeline, resources, width, height, groupWidth = 16, groupHeight = 8) {
    const group = this.device.createBindGroup({
      layout: pipeline.getBindGroupLayout(0),
      entries: resources.map((resource, binding) => ({ binding, resource })),
    });
    const pass = encoder.beginComputePass();
    pass.setPipeline(pipeline);
    pass.setBindGroup(0, group);
    pass.dispatchWorkgroups(Math.ceil(width / groupWidth), Math.ceil(height / groupHeight));
    pass.end();
  }

  interpolate(left, right, fraction) {
    const device = this.device;
    device.queue.writeBuffer(this.fraction, 0, new Float32Array([fraction]));
    const encoder = device.createCommandEncoder({ label: "hierarchical optical flow" });
    const originals = [left.createView(), right.createView()];
    let inputs = originals;
    for (const level of this.levels.slice(0, -1).reverse()) {
      level.images.forEach(({ view, width, height }, i) => {
        this.pass(encoder, this.pipeline.reduce, [inputs[i], this.sampler, view], width, height);
      });
      inputs = level.images.map(({ view }) => view);
    }
    this.levels.forEach(({ images, flows }, level) => {
      const views = images.length ? images.map(({ view }) => view) : originals;
      flows.forEach(({ view, width, height }, direction) => {
        const parent = this.levels[level - 1]?.flows[direction].view ?? this.levels[1].flows[direction].view;
        this.pass(encoder, this.pipeline.match[level],
          [views[direction], views[1 - direction], parent, this.sampler, view], width, height, 8, 4);
      });
      if (level === 0) this.pass(encoder, this.pipeline.cut, [flows[0].view, { buffer: this.cut }], 1, 1);
    });
    this.pass(encoder, this.pipeline.warp,
      [...originals, ...this.levels.at(-1).flows.map(({ view }) => view), this.sampler,
        { buffer: this.fraction }, { buffer: this.cut }, this.output.view], this.width, this.height);
    device.queue.submit([encoder.finish()]);
    return this.output.object;
  }

  destroy() {
    this.output.object.destroy();
    for (const { images, flows } of this.levels) {
      for (const { object } of [...images, ...flows]) object.destroy();
    }
    this.cut.destroy();
    this.fraction.destroy();
  }
}
