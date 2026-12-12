// Picture size, fixed at build time. build-gpu.sh passes TV_WIDTH and TV_HEIGHT
// (default 1920x1080) to the C code and the matching sizes to the shaders.
#pragma once

#ifndef TV_WIDTH
#define TV_WIDTH 1920
#endif
#ifndef TV_HEIGHT
#define TV_HEIGHT 1080
#endif

// PH is the height rounded up to whole macroblocks: 1088 for 1080p.
enum { W = TV_WIDTH, H = TV_HEIGHT, PH = (TV_HEIGHT + 15) / 16 * 16, MB_W = W / 16, MB_H = PH / 16 };
_Static_assert(W % 64 == 0 && H % 8 == 0, "the motion search pyramid needs a width divisible by 64 and a height by 8");
