import io, os, struct, sys
from PIL import Image
out = sys.argv[1]
os.makedirs(out, exist_ok=True)
def jpeg(w, h, q=80, seed=0):
    img = Image.new("RGB", (w, h))
    px = img.load()
    for y in range(h):
        for x in range(w):
            px[x, y] = ((x * 7 + seed) & 255, (y * 5) & 255, ((x ^ y) * 3) & 255)
    b = io.BytesIO(); img.save(b, "JPEG", quality=q, subsampling=2); return b.getvalue()
def tvt1(w, h, tile, parts, flags):
    body = b""
    for indices, cols, j in parts:
        body += struct.pack(">IHHI", len(j), len(indices), cols, 0) + b"".join(struct.pack(">H", i) for i in indices) + j
    return struct.pack(">IHHHHI", 0x54565431, w, h, tile, len(parts), flags) + body
def tvm1(prev, dx, dy, copies, update):
    return struct.pack(">IIHHHH", 0x54564d31, prev, dx + 32, dy + 32, len(copies), 0) + b"".join(struct.pack(">H", c) for c in copies) + update
def frames(*fs): return b"".join(struct.pack(">I", len(f)) + f for f in fs)
full = jpeg(64, 64)
key = tvt1(128, 64, 32, [(list(range(8)), 4, jpeg(128, 64))], 1)
delta = tvt1(128, 64, 32, [([1, 6], 2, jpeg(64, 32, 60, 9))], 0)
seeds = {
  "full": frames(full),
  "tvt1-key": frames(key),
  "tvt1-key-delta": frames(key, delta),
  "tvm1-key-motion": frames(tvm1(0, 0, 0, [], key), tvm1(1, 2, -2, [5, 6], delta)),
  "tvt1-16": frames(tvt1(32, 32, 16, [([0, 1, 2, 3], 2, jpeg(32, 32))], 1)),
}
for k, v in seeds.items():
    open(os.path.join(out, k), "wb").write(v)
