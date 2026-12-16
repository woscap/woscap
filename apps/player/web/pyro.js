// Wraps pyro.wasm. Same interface as apps/player/web/tiles.js, so the player's
// worker can treat both decoders alike.
export const APPLY_FAILED = 0, APPLY_SAME = 1, APPLY_CHANGED = 2;

const stub = () => 8; // WASI "bad file descriptor": the decoder uses no files.

export class PyroDecoder {
  static async create(source = new URL("pyro.wasm", import.meta.url)) {
    const bytes = source instanceof URL ? await (await fetch(source)).arrayBuffer() : source;
    const module = await WebAssembly.compile(bytes);
    const imports = {};
    for (const { module: from, name } of WebAssembly.Module.imports(module)) (imports[from] ??= {})[name] = stub;
    return new PyroDecoder(await WebAssembly.instantiate(module, imports));
  }

  constructor(instance) {
    this.exports = instance.exports;
    this.exports._initialize();
    if (!this.exports.pyro_init()) throw new Error("wavelet decoder did not initialise");
  }

  reset() { this.exports.pyro_init(); }

  load(bytes) {
    const e = this.exports, pointer = e.pyro_input(bytes.length);
    if (!pointer) return false;
    new Uint8Array(e.memory.buffer, pointer, bytes.length).set(bytes);
    return true;
  }

  apply(bytes, sequence) {
    return this.load(bytes) ? this.exports.pyro_apply(bytes.length, sequence >>> 0) : APPLY_FAILED;
  }

  applySlice(bytes, index, sequence) {
    if (!this.load(bytes)) return false;
    const e = this.exports;
    if (index === 0 && !e.pyro_begin(bytes.length, sequence >>> 0)) return false;
    return e.pyro_slice(bytes.length, index) === 1;
  }

  commit() { return this.exports.pyro_commit(); }

  // True once every tile of this stream has arrived whole at least once.
  get ready() { return this.exports.pyro_ready() === 1; }

  // I420 planes back to back. A view into the module's memory, valid until the next call.
  picture() {
    const e = this.exports, width = e.pyro_width(), height = e.pyro_height();
    return { width, height, data: new Uint8Array(e.memory.buffer, e.pyro_picture(), width * height * 3 / 2), steps: null };
  }
}
