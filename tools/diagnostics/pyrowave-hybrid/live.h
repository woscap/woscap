// Header of one picture in the live stream. The tile data that follows is laid out
// as in mode 2 of a PWH2 file. Little-endian, as on the TV and in WebAssembly.
#pragma once
#include <stdint.h>
enum { LIVE_SLICES = 6 };
enum { LIVE_MAGIC = 0x314c5750 /* "PWL1" */, LIVE_WHOLE = 1 /* every tile sent whole */ };
struct live_header {
    uint32_t magic;
    uint16_t width, height, wave, flags;
    float step;
};
_Static_assert(sizeof(struct live_header) == 16, "wire format");
