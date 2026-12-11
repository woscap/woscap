#!/usr/bin/env python3
"""Use neon-quant.h in an FFmpeg 7.1 source tree: patch-ffmpeg.py SOURCE HEADER"""
import pathlib
import sys

source, header = map(pathlib.Path, sys.argv[1:])


def patch(name, changes):
    path = source / "libavcodec" / name
    text = path.read_text()
    for old, new in changes:
        if text.count(old) != 1:
            sys.exit(f"{name}: expected one match for {old!r}, found {text.count(old)}")
        text = text.replace(old, new)
    path.write_text(text)


(source / "libavcodec/neon-quant.h").write_text(header.read_text())
patch("mpegvideo_enc.c", [
    ('#include "mpegvideoenc.h"\n', '#include "mpegvideoenc.h"\n#include "neon-quant.h"\n'),
    ("    threshold1= (1<<QMAT_SHIFT) - bias - 1;\n    threshold2= (threshold1<<1);\n"
     "    for(i=63;i>=start_i;i--) {\n        j = scantable[i];\n        level = block[j] * qmat[j];\n\n"
     "        if(((unsigned)(level+threshold1))>threshold2){\n            last_non_zero = i;\n            break;\n",
     "    if (scantable == ff_zigzag_direct && s->idsp.perm_type == FF_IDCT_PERM_PARTTRANS) {\n"
     "        const int16_t dc = block[0];\n"
     "        if (start_i)\n            block[0] = 0;\n"
     "        const int last = neon_quantize(block, qmat, bias, QMAT_SHIFT, &max);\n"
     "        last_non_zero = FFMAX(last_non_zero, last);\n"
     "        if (start_i)\n            block[0] = dc;\n"
     "        *overflow = s->max_qcoeff < max;\n"
     "        if (last_non_zero > 0)\n            neon_permute(block);\n"
     "        return last_non_zero;\n    }\n"
     "    threshold1= (1<<QMAT_SHIFT) - bias - 1;\n    threshold2= (threshold1<<1);\n"
     "    for(i=63;i>=start_i;i--) {\n        j = scantable[i];\n        level = block[j] * qmat[j];\n\n"
     "        if(((unsigned)(level+threshold1))>threshold2){\n            last_non_zero = i;\n            break;\n"),
])
text = (source / "libavcodec/mpegvideo.c").read_text()
start = text.index("static void dct_unquantize_mpeg2_inter_c(")
end = text.index("\n}\n", start) + 3
text = text[:start] + '''static void dct_unquantize_mpeg2_inter_c(MpegEncContext *s,
                                   int16_t *block, int n, int qscale)
{
    neon_unquantize_inter(block, s->inter_matrix,
                          s->q_scale_type ? ff_mpeg2_non_linear_qscale[qscale] : qscale << 1);
}
''' + text[end:]
text = text.replace('#include "mpegvideo.h"\n', '#include "mpegvideo.h"\n#include "neon-quant.h"\n', 1)
(source / "libavcodec/mpegvideo.c").write_text(text)
