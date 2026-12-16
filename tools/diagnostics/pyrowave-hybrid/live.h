// Header of one picture in the live stream. The tile data that follows is laid out
// as in mode 2 of a PWH2 file, with optional compact maps. Little-endian.
#pragma once
#include <stdint.h>
enum { LIVE_SLICES = 6 };
enum { LIVE_MAGIC = 0x314c5750 /* "PWL1" */, LIVE_WHOLE = 1 /* every tile sent whole */ };
enum { LIVE_COMPACT_MAPS = 2 };
struct live_header {
    uint32_t magic;
    // wave identifies the transforms used for the coefficient bands.
    uint16_t width, height, wave, flags;
    float step;
};
_Static_assert(sizeof(struct live_header) == 16, "wire format");
