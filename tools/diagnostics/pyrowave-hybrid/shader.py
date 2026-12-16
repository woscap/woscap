"""Retain PyroWave's lifting and shared-memory layout, replace input and output."""
from pathlib import Path
import sys

source = Path(sys.argv[1])
here = Path(__file__).parent
s = (source / "dwt.comp").read_text()
body = s[s.index("void forward_transform8x2"):s.index("    ivec2 local_coord = unswizzle8x8(local_index);", s.index("void main()"))]
if sys.argv[2] == "53":
    body = body.replace("ALPHA *", "FLOAT(-0.5) *").replace("BETA *", "FLOAT(0.25) *")
    body = body.replace("i = 3; i < PADDED_SIZE - 3", "i = 3; i < 0")
    body = body.replace("i = 4; i < PADDED_SIZE - 4", "i = 4; i < 0")
    body = body.replace("a *= inv_K;", "").replace("b *= K;", "")
print(s[:s.index("layout(set")].replace("#version 450", "#version 450\n#extension GL_GOOGLE_include_directive : require"))
print((here / "io.glsl").read_text())
print(body)
print((here / "store.glsl").read_text())
