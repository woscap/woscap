// A layout tag followed by the skip and prediction maps for one rANS block.
#pragma once
#include <stdint.h>
#include <string.h>

enum { TILE_MAP_BYTES = 16, TILE_MAP_PACKET_MAX = 1 + 2 * TILE_MAP_BYTES };
enum { MAP_LITERAL, MAP_ZERO, MAP_FULL, MAP_SPARSE_ZERO, MAP_SPARSE_FULL };

static inline int write_tile_map(uint8_t **out, const uint8_t *map)
{
    unsigned zeros = 0, ones = 0;
    for (int i = 0; i < TILE_MAP_BYTES; i++) {
        zeros += map[i] == 0;
        ones += map[i] == 255;
    }
    if (zeros == TILE_MAP_BYTES || ones == TILE_MAP_BYTES)
        return zeros ? MAP_ZERO : MAP_FULL;
    if (zeros <= 2 && ones <= 2) {
        memcpy(*out, map, TILE_MAP_BYTES);
        *out += TILE_MAP_BYTES;
        return MAP_LITERAL;
    }
    uint8_t *positions = *out;
    *out += 2;
    unsigned bits = 0;
    const int fill = zeros >= ones ? 0 : 255;
    for (int i = 0; i < TILE_MAP_BYTES; i++)
        if (map[i] != fill) {
            bits |= 1u << i;
            *(*out)++ = map[i];
        }
    positions[0] = bits;
    positions[1] = bits >> 8;
    return fill ? MAP_SPARSE_FULL : MAP_SPARSE_ZERO;
}

static inline uint8_t *write_tile_maps(uint8_t *out, const uint8_t *skipped, const uint8_t *predict)
{
    uint8_t *tag = out++;
    const int s = write_tile_map(&out, skipped), p = write_tile_map(&out, predict);
    *tag = s | p << 4;
    return out;
}

static inline const uint8_t *read_tile_map(const uint8_t *p, const uint8_t *limit, uint8_t *map, int mode)
{
    switch (mode) {
    case MAP_LITERAL:
        if (limit - p < TILE_MAP_BYTES) return NULL;
        memcpy(map, p, TILE_MAP_BYTES);
        return p + TILE_MAP_BYTES;
    case MAP_ZERO:
    case MAP_FULL:
        memset(map, mode == MAP_ZERO ? 0 : 255, TILE_MAP_BYTES);
        return p;
    case MAP_SPARSE_ZERO:
    case MAP_SPARSE_FULL: {
        if (limit - p < 2) return NULL;
        unsigned bits = p[0] | (unsigned)p[1] << 8;
        p += 2;
        if (limit - p < __builtin_popcount(bits)) return NULL;
        const int fill = mode == MAP_SPARSE_ZERO ? 0 : 255;
        for (int i = 0; i < TILE_MAP_BYTES; i++)
            map[i] = (bits >> i) & 1 ? *p++ : fill;
        return p;
    }
    default:
        return NULL;
    }
}

static inline const uint8_t *read_tile_maps(const uint8_t *p, const uint8_t *limit, uint8_t *skipped, uint8_t *predict)
{
    if (p == limit) return NULL;
    const int tag = *p++;
    p = read_tile_map(p, limit, skipped, tag & 15);
    return p ? read_tile_map(p, limit, predict, tag >> 4) : NULL;
}
