import { PyroDecoder } from "./pyro.js";

const WIDTH = 2560, HEIGHT = 1440;
const TICK = 1000 / 60;
const BUFFER_MS = 100;
const sleep = (ms) => new Promise((done) => setTimeout(done, Math.max(0, ms)));

const SHADER = `
@group(0) @binding(0) var luma: texture_2d<f32>;
@group(0) @binding(1) var cb: texture_2d<f32>;
@group(0) @binding(2) var cr: texture_2d<f32>;
@group(0) @binding(3) var linear_filter: sampler;
@group(0) @binding(4) var rgb: texture_storage_2d<rgba8unorm, write>;
@compute @workgroup_size(16,8)
fn convert(@builtin(global_invocation_id) id: vec3u) {
  let uv = (vec2f(id.xy) + .5) / vec2f(textureDimensions(luma));
  let y = (textureLoad(luma, vec2i(id.xy), 0).r - 16.0/255.0) * (255.0/219.0);
  let u = (textureSampleLevel(cb, linear_filter, uv, 0).r - 128.0/255.0) * (255.0/224.0);
  let v = (textureSampleLevel(cr, linear_filter, uv, 0).r - 128.0/255.0) * (255.0/224.0);
  textureStore(rgb, vec2i(id.xy), vec4f(y + 1.5748*v, y - .1873*u - .4681*v, y + 1.8556*u, 1));
}
`;

const DRAW = `
@group(0) @binding(0) var image: texture_2d<f32>;
@group(0) @binding(1) var linear_filter: sampler;
@vertex fn vertex(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {
  let xy = vec2f(vec2u((i << 1u) & 2u, i & 2u));
  return vec4f(xy*2 - 1, 0, 1);
}
@fragment fn fragment(@builtin(position) p: vec4f) -> @location(0) vec4f {
  return textureSample(image, linear_filter, p.xy / vec2f(textureDimensions(image)));
}
`;

async function framesFromReplay() {
  const response = await fetch("wavelet-1440.bin");
  if (!response.ok) throw new Error("No 1440p Wavelet fixture");
  const data = new Uint8Array(await response.arrayBuffer());
  const view = new DataView(data.buffer);
  const frames = [];
  for (let offset = 0; offset < data.length;) {
    const slices = [];
    for (let i = 0; i < 6; i++) {
      const length = view.getUint32(offset, true);
      offset += 4;
      if (!length || offset + length > data.length) throw new Error("Truncated Wavelet fixture");
      slices.push(data.subarray(offset, offset + length));
      offset += length;
    }
    frames.push(slices);
  }
  return frames;
}

function captureSlots(burst) {
  const slots = [0];
  for (let group = 0; group < 30; group++) {
    if (!burst || group % 5 !== 4) slots.push(3*group + 2);
    slots.push(3*group + 3);
  }
  return slots;
}

export async function replayWavelet(device, flow, canvas) {
  const frames = await framesFromReplay();
  const decoder = await PyroDecoder.create();
  const sampler = device.createSampler({ minFilter: "linear", magFilter: "linear" });
  const viewOf = (texture) => texture.createView();
  const planes = [1,2,2].map((scale) => device.createTexture({
    size: [WIDTH/scale, HEIGHT/scale],
    format: "r8unorm", usage: GPUTextureUsage.COPY_DST | GPUTextureUsage.TEXTURE_BINDING,
  }));
  const originals = [0,1].map(() => device.createTexture({
    size: [WIDTH,HEIGHT], format: "rgba8unorm",
    usage: GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.STORAGE_BINDING,
  }));
  const convert = await device.createComputePipelineAsync({
    layout: "auto", compute: { module: device.createShaderModule({ code: SHADER }), entryPoint: "convert" },
  });
  const format = navigator.gpu.getPreferredCanvasFormat();
  const render = device.createShaderModule({ code: DRAW });
  const draw = await device.createRenderPipelineAsync({
    layout: "auto", vertex: { module: render }, fragment: { module: render, targets: [{ format }] },
  });
  const ctx = canvas.getContext("webgpu");
  ctx.configure({ device, format });
  const bind = (pipeline, resources) => device.createBindGroup({
    layout: pipeline.getBindGroupLayout(0),
    entries: resources.map((resource, binding) => ({ binding, resource })),
  });
  const convertBindings = originals.map((texture) => bind(convert, [...planes.map(viewOf), sampler, viewOf(texture)]));
  const drawBindings = new Map();
  const drawPicture = (commands, texture) => {
    if (!drawBindings.has(texture)) drawBindings.set(texture, bind(draw, [viewOf(texture), sampler]));
    const pass = commands.beginRenderPass({ colorAttachments: [{
      view: ctx.getCurrentTexture().createView(), loadOp: "clear", storeOp: "store",
    }] });
    pass.setPipeline(draw);
    pass.setBindGroup(0, drawBindings.get(texture));
    pass.draw(3);
    pass.end();
  };
  const decode = (index) => {
    const sequence = index + 1, slices = frames[index];
    for (let i = 0; i < slices.length; i++) {
      if (!decoder.applySlice(slices[i], i, sequence)) throw new Error(`Picture ${sequence} slice ${i} failed`);
    }
    if (!decoder.commit()) throw new Error(`Picture ${sequence} failed`);
    const { width, height, data } = decoder.picture();
    if (width !== WIDTH || height !== HEIGHT) throw new Error("Unexpected replay dimensions");
    const luma = width * height, offsets = [0, luma, 5*luma/4];
    for (let i = 0; i < planes.length; i++) {
      const pitch = i ? width/2 : width;
      device.queue.writeTexture({ texture: planes[i] }, data,
        { offset: offsets[i], bytesPerRow: pitch }, [pitch, i ? height/2 : height]);
    }
    const commands = device.createCommandEncoder();
    const pass = commands.beginComputePass();
    pass.setPipeline(convert);
    const destination = index % originals.length;
    pass.setBindGroup(0, convertBindings[destination]);
    pass.dispatchWorkgroups(WIDTH/16, HEIGHT/8);
    pass.end();
    drawPicture(commands, originals[destination]);
    device.queue.submit([commands.finish()]);
    return originals[destination];
  };

  const runs = [];
  const warm = decode(0);
  for (let i = 0; i < 3; i++) {
    flow.interpolate(warm, warm, .5);
    await device.queue.onSubmittedWorkDone();
  }
  for (const burst of [false, true]) {
    decoder.reset();
    const slots = captureSlots(burst);
    const began = performance.now() + 50;
    let previous;
    const jobs = [];
    const pending = new Set();
    for (let i = 0; i < slots.length; i++) {
      await sleep(began + slots[i]*TICK - performance.now());
      const current = decode(i);
      if (previous) {
        const gap = slots[i] - slots[i-1];
        for (let index = 1; index < gap; index++) {
          const slot = slots[i-1]+index;
          const start = performance.now();
          const deadline = began + slot*TICK + BUFFER_MS;
          const job = { slot, ms: null, late: true, skipped: true };
          jobs.push(job);
          // Keep decoding source frames through a GPU stall. Once at capacity,
          // leave the gap unfilled rather than queueing work for an old slot.
          if (pending.size >= 2 || start >= deadline) continue;
          job.skipped = false;
          const output = flow.interpolate(previous, current, index/gap);
          const commands = device.createCommandEncoder();
          drawPicture(commands, output);
          device.queue.submit([commands.finish()]);
          const completed = device.queue.onSubmittedWorkDone().then(() => {
            const end = performance.now();
            job.ms = end-start;
            job.late = end > deadline;
            pending.delete(completed);
          });
          pending.add(completed);
        }
      }
      previous = current;
    }
    await Promise.all(pending);
    await device.queue.onSubmittedWorkDone();
    runs.push({ burst, originals: slots.length, jobs });
  }
  ctx.unconfigure();
  for (const texture of [...planes, ...originals]) texture.destroy();
  return runs;
}
