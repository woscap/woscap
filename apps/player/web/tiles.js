// JPEG and tile decoding in WebAssembly (tiles.wasm, built from
// apps/player/wasm/tiles.c with the desktop's tile-decoder.h).
//
// Plain JPEG pictures and TVT1/TVM1 tile updates both go through it. It
// returns raw I420 planes, without colour conversion or chroma upsampling,
// so the renderer converts them like H.264. createImageBitmap would apply
// JPEG's own BT.601 full-range conversion and blend chroma across atlas
// neighbours.

// The module needs a few WASI calls from libc. None matter here: there is
// no environment, no files, and libjpeg's messages are discarded.
const BADF = 8;
function wasiStubs(memory) {
  const u32 = (pointer, value) => new DataView(memory().buffer).setUint32(pointer, value, true);
  return {
    environ_sizes_get: (count, bytes) => { u32(count, 0); u32(bytes, 0); return 0; },
    environ_get: () => 0,
    poll_oneoff: () => 52, // Not supported. The C library only polls when a write would block.
    clock_time_get: (id, precision, out) => {
      new DataView(memory().buffer).setBigUint64(out, BigInt(Math.round(performance.now() * 1e6)), true);
      return 0;
    },
    fd_close: () => BADF,
    fd_seek: () => BADF,
    fd_write: () => BADF,
    proc_exit: (code) => { throw new Error(`tile decoder exited (${code})`); },
  };
}

export const APPLY_FAILED = 0, APPLY_SAME = 1, APPLY_CHANGED = 2;

let compiled = null;

export class TileDecoder {
  // Loads tiles.wasm once and gives each decoder its own instance.
  static async create(url = new URL("tiles.wasm", import.meta.url)) {
    compiled ??= (async () => {
      const response = await fetch(url);
      if (!response.ok) throw new Error(`tiles.wasm: HTTP ${response.status}`);
      return WebAssembly.compile(await response.arrayBuffer());
    })();
    compiled.catch(() => { compiled = null; });
    // The stubs read memory only when called, after instantiation.
    const holder = {};
    holder.instance = await WebAssembly.instantiate(await compiled, {
      wasi_snapshot_preview1: wasiStubs(() => holder.instance.exports.memory),
    });
    return new TileDecoder(holder.instance);
  }

  constructor(instance) {
    this.exports = instance.exports;
    this.exports._initialize();
    if (!this.exports.tiles_init()) throw new Error("libjpeg did not initialise");
  }

  // Forgets the composed picture, for a new stream.
  reset() {
    this.exports.tiles_init();
  }

  // Applies one complete picture or tile update. Returns APPLY_FAILED when
  // it was malformed or does not follow the previous update (the sender's
  // rotating refresh repairs the picture), APPLY_SAME when no pixel changed,
  // and APPLY_CHANGED otherwise.
  apply(bytes, sequence) {
    const e = this.exports;
    const pointer = e.tiles_input(bytes.length);
    if (!pointer) throw new Error("tile decoder out of memory");
    new Uint8Array(e.memory.buffer, pointer, bytes.length).set(bytes);
    return e.tiles_apply(bytes.length, sequence >>> 0);
  }

  // True once a whole picture has been composed.
  get ready() { return this.exports.tiles_ready() === 1; }

  // The picture as I420 planes back to back, with the quantizer step of
  // each 16x16 area for the renderer's deblocking. Views into the module's
  // memory: valid until the next call into the decoder. cpuDeblock returns
  // a copy filtered by deblock.h instead, the reference for tests.
  picture({ cpuDeblock = false } = {}) {
    const e = this.exports;
    const pointer = e.tiles_picture(cpuDeblock ? 1 : 0);
    if (!pointer) return null;
    const width = e.tiles_width(), height = e.tiles_height();
    const cells = e.tiles_cells(), rows = e.tiles_cell_rows();
    const bytes = (at, length) => new Uint8Array(e.memory.buffer, at, length);
    return {
      width, height, data: bytes(pointer, width * height * 3 / 2),
      steps: { cells, rows, luma: bytes(e.tiles_luma_steps(), cells * rows), chroma: bytes(e.tiles_chroma_steps(), cells * rows) },
    };
  }
}
