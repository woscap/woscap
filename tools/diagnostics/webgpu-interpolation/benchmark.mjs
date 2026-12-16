import { PyramidFlow } from "./flow.mjs";
import { replayWavelet } from "./replay.mjs";

const W = 2560, H = 1440;

async function colorTexture(device, frame) {
  const image = await createImageBitmap(await (await fetch(frame)).blob(), { colorSpaceConversion: "none" });
  const texture = device.createTexture({
    size: [image.width, image.height], format: "rgba8unorm",
    usage: GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.COPY_DST | GPUTextureUsage.RENDER_ATTACHMENT,
  });
  device.queue.copyExternalImageToTexture({ source: image }, { texture }, [image.width, image.height]);
  image.close();
  return texture;
}

async function metrics(device) {
  const module = device.createShaderModule({ code: `
    @group(0) @binding(0) var predicted: texture_2d<f32>;
    @group(0) @binding(1) var reference: texture_2d<f32>;
    @group(0) @binding(2) var<storage, read_write> totals: array<f32>;
    var<workgroup> tile: array<f32, 128>;
    @compute @workgroup_size(16,8)
    fn compare(@builtin(global_invocation_id) id: vec3u,
               @builtin(local_invocation_index) index: u32,
               @builtin(workgroup_id) group_id: vec3u) {
      let a = textureLoad(predicted, vec2i(id.xy), 0).rgb;
      let b = textureLoad(reference, vec2i(id.xy), 0).rgb;
      let d = (a-b) * 255.0;
      tile[index] = dot(d, d)/3.0;
      workgroupBarrier();
      for (var n = 64u; n > 0u; n >>= 1u) {
        if (index < n) { tile[index] += tile[index+n]; }
        workgroupBarrier();
      }
      if (index == 0u) { totals[group_id.y*${W/16}u+group_id.x] = tile[0]; }
    }` });
  const pipeline = await device.createComputePipelineAsync({ layout: "auto", compute: { module, entryPoint: "compare" } });
  const size = W*H/128*4;
  const totals = device.createBuffer({ size, usage: GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_SRC });
  const cpu = device.createBuffer({ size, usage: GPUBufferUsage.COPY_DST | GPUBufferUsage.MAP_READ });
  return async (predicted, reference) => {
    const commands = device.createCommandEncoder();
    const pass = commands.beginComputePass();
    pass.setPipeline(pipeline);
    pass.setBindGroup(0, device.createBindGroup({
      layout: pipeline.getBindGroupLayout(0),
      entries: [
        { binding: 0, resource: predicted.createView() },
        { binding: 1, resource: reference.createView() },
        { binding: 2, resource: { buffer: totals } },
      ],
    }));
    pass.dispatchWorkgroups(W/16, H/8);
    pass.end();
    commands.copyBufferToBuffer(totals, 0, cpu, 0, size);
    device.queue.submit([commands.finish()]);
    await cpu.mapAsync(GPUMapMode.READ);
    const sum = new Float32Array(cpu.getMappedRange()).reduce((whole, partial) => whole + partial, 0);
    cpu.unmap();
    return sum / (W*H);
  };
}

async function cutCheck(device, flow, mse) {
  const createSolid = (gray) => {
    const canvas = new OffscreenCanvas(W, H);
    const ctx = canvas.getContext("2d");
    ctx.fillStyle = gray;
    ctx.fillRect(0, 0, W, H);
    const texture = device.createTexture({
      size: [W,H], format: "rgba8unorm",
      usage: GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.COPY_DST | GPUTextureUsage.RENDER_ATTACHMENT,
    });
    device.queue.copyExternalImageToTexture({ source: canvas }, { texture }, [W,H]);
    return texture;
  };
  const black = createSolid("black"), white = createSolid("white");
  for (const [left, right, fraction, want] of [[black, black, .5, black],
    [black, white, 1/3, black], [black, white, 2/3, black]]) {
    const error = await mse(flow.interpolate(left, right, fraction), want);
    if (error !== 0) throw new Error(`Static or scene-cut check failed: MSE ${error}`);
  }
  black.destroy();
  white.destroy();
}

window.run = async () => {
  const adapter = await navigator.gpu?.requestAdapter({ powerPreference: "high-performance" });
  if (!adapter || adapter.info.isFallbackAdapter) throw new Error("Hardware WebGPU adapter required");
  const { vendor, architecture } = adapter.info;
  const device = await adapter.requestDevice();
  const errors = [];
  device.addEventListener("uncapturederror", (event) => { errors.push(event.error.message); });
  const flow = await PyramidFlow.create(device, W, H);
  const mse = await metrics(device);
  device.pushErrorScope("validation");
  await cutCheck(device, flow, mse);
  const validation = await device.popErrorScope();
  if (validation) throw new Error(validation.message);
  const rows = [];
  for (const clip of ["game1", "game2", "pan"]) {
    const load = (i) => colorTexture(device, `${clip}-${String(i).padStart(2,"0")}.png`);
    for (let i = 0; i < 9; i++) {
      const start = 3*i, span = i % 3 ? 2 : 3;
      const left = await load(start), right = await load(start+span);
      for (let gap = 1; gap < span; gap++) {
        const fraction = gap/span, frame = start+gap, reference = await load(frame);
        await device.queue.onSubmittedWorkDone();
        // Warm pipelines for the first pair on each clip before measuring it.
        if (i === 0 && gap === 1) {
          for (let j = 0; j < 3; j++) {
            flow.interpolate(left, right, fraction);
            await device.queue.onSubmittedWorkDone();
          }
        }
        const began = performance.now();
        const result = flow.interpolate(left, right, fraction);
        await device.queue.onSubmittedWorkDone();
        const ms = performance.now() - began;
        rows.push({ clip, frame, fraction, ms, mse: await mse(result, reference) });
        reference.destroy();
      }
      left.destroy();
      right.destroy();
    }
    console.log(clip, rows.length, "frames");
  }
  const replay = await replayWavelet(device, flow, document.querySelector("canvas"));
  flow.destroy();
  if (errors.length) throw new Error(errors.join("\n"));
  return { vendor, architecture, cutAndStaticCheck: true, rows, replay };
};
