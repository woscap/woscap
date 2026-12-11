#pragma once

// Post-decode deblocking for baseline JPEG, modelled on the H.264 loop
// filter.
//
// JPEG quantizes each 8x8 block independently, so smooth areas show steps
// at block edges. Across each edge the filter looks at three pixels on each
// side (p2 p1 p0 | q0 q1 q2). It filters only when the step at the edge is
// small (below alpha) and both sides are locally flat (below beta). A large
// step is treated as a real edge, such as text or an outline, and left
// alone. The correction is clipped to tc.
//
// Strength follows the quantizer: alpha, beta and tc scale with the step
// size of the DC and two lowest AC coefficients, which govern how far
// neighbouring blocks drift apart. A Q90 table barely filters; a Q40 table
// filters hard. Strengths are kept per 16x16 area so tile updates encoded
// at different qualities are each filtered appropriately.

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

// Tuned with tools/diagnostics/jpeg-tiles/rd-sweep.py; see the README.
#ifndef DEBLOCK_ALPHA_X16
#define DEBLOCK_ALPHA_X16 16 // alpha = step * 16 / 16
#endif
#ifndef DEBLOCK_BETA_X16
#define DEBLOCK_BETA_X16 4
#endif
#ifndef DEBLOCK_TC_X16
#define DEBLOCK_TC_X16 2
#endif

struct deblock_strength {
    int alpha, beta, tc;
};

// step: mean of the DC, (0,1) and (1,0) quantizer entries.
static inline struct deblock_strength deblock_strength_from_step(int step)
{
    struct deblock_strength s;
    s.alpha = step * DEBLOCK_ALPHA_X16 / 16;
    s.beta = step * DEBLOCK_BETA_X16 / 16;
    s.tc = step * DEBLOCK_TC_X16 / 16;
    if (s.alpha > 64)
        s.alpha = 64;
    if (s.beta > 18)
        s.beta = 18;
    if (s.tc > 12)
        s.tc = 12;
    return s;
}

// The three quantizer entries in a DQT table stored in zigzag order are
// the DC, (0,1) and (1,0) frequencies.
static inline int deblock_step_from_zigzag(const uint16_t *zigzag)
{
    return (zigzag[0] + zigzag[1] + zigzag[2] + 1) / 3;
}

static inline int deblock_clip(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

// Filter one edge position; q points at q0, and step moves across the edge.
static inline void deblock_edge(uint8_t *q, ptrdiff_t step, const struct deblock_strength *s)
{
    const int p0 = q[-step], p1 = q[-2 * step], p2 = q[-3 * step];
    const int q0 = q[0], q1 = q[step], q2 = q[2 * step];
    if (abs(p0 - q0) >= s->alpha || abs(p1 - p0) >= s->beta || abs(q1 - q0) >= s->beta)
        return;
    const int ap = abs(p2 - p0) < s->beta, aq = abs(q2 - q0) < s->beta;
    const int tc = s->tc + ap + aq;
    const int delta = deblock_clip((((q0 - p0) * 4) + (p1 - q1) + 4) >> 3, -tc, tc);
    if (ap && s->tc)
        q[-2 * step] = (uint8_t)(p1 + deblock_clip((p2 + ((p0 + q0 + 1) >> 1) - 2 * p1) >> 1, -s->tc, s->tc));
    if (aq && s->tc)
        q[step] = (uint8_t)(q1 + deblock_clip((q2 + ((p0 + q0 + 1) >> 1) - 2 * q1) >> 1, -s->tc, s->tc));
    q[-step] = (uint8_t)deblock_clip(p0 + delta, 0, 255);
    q[0] = (uint8_t)deblock_clip(q0 - delta, 0, 255);
}

// Deblock one plane in place. steps holds one quantizer step per 16x16
// area of the luma frame (cells across, rows down), which covers 8x8 in a
// 4:2:0 chroma plane; subsample is 1 for luma and 2 for chroma. Edges
// between areas with different steps use the larger.
static inline void deblock_plane(uint8_t *plane, int stride, int width, int height, const uint8_t *steps,
                                 int cells, int subsample)
{
    const int cell = 16 / subsample; // plane pixels per step cell
    struct deblock_strength table[256];
    for (int i = 0; i < 256; ++i)
        table[i] = deblock_strength_from_step(i);
    // Vertical edges, then horizontal ones, as in H.264.
    for (int y = 0; y < height; ++y) {
        uint8_t *row = plane + (size_t)y * stride;
        const uint8_t *cell_row = steps + (size_t)(y / cell) * cells;
        for (int x = 8; x + 2 < width; x += 8) {
            const int left = cell_row[(x - 1) / cell], right = cell_row[x / cell];
            const struct deblock_strength *s = &table[left > right ? left : right];
            if (s->alpha)
                deblock_edge(row + x, 1, s);
        }
    }
    for (int y = 8; y + 2 < height; y += 8) {
        uint8_t *row = plane + (size_t)y * stride;
        const uint8_t *above = steps + (size_t)((y - 1) / cell) * cells;
        const uint8_t *below = steps + (size_t)(y / cell) * cells;
        for (int x = 0; x < width; ++x) {
            const int a = above[x / cell], b = below[x / cell];
            const struct deblock_strength *s = &table[a > b ? a : b];
            if (s->alpha)
                deblock_edge(row + x, stride, s);
        }
    }
}

// Deblock a packed I420 frame using per-16x16 luma and chroma step maps.
static inline void deblock_i420(uint8_t *frame, int width, int height, const uint8_t *luma_steps,
                                const uint8_t *chroma_steps)
{
    const int cells = (width + 15) / 16;
    uint8_t *u = frame + (size_t)width * height, *v = u + (size_t)width * height / 4;
    deblock_plane(frame, width, width, height, luma_steps, cells, 1);
    deblock_plane(u, width / 2, width / 2, height / 2, chroma_steps, cells, 2);
    deblock_plane(v, width / 2, width / 2, height / 2, chroma_steps, cells, 2);
}

// Read the luma and chroma steps from a baseline JPEG's DQT segments.
// Returns 0 when no 8-bit tables are found before the first SOS.
static inline int deblock_steps_from_jpeg(const uint8_t *data, size_t size, int *luma, int *chroma)
{
    int found = 0;
    *luma = *chroma = 0;
    size_t at = 2;
    if (size < 4 || data[0] != 0xff || data[1] != 0xd8)
        return 0;
    while (at + 4 <= size) {
        if (data[at] != 0xff)
            return found;
        const uint8_t marker = data[at + 1];
        const size_t length = (size_t)data[at + 2] << 8 | data[at + 3];
        if (marker == 0xda || length < 2 || at + 2 + length > size)
            return found;
        if (marker == 0xdb) {
            for (size_t p = at + 4; p + 65 <= at + 2 + length;) {
                const int precision = data[p] >> 4, id = data[p] & 15;
                if (precision != 0)
                    return found;
                uint16_t zigzag[3] = {data[p + 1], data[p + 2], data[p + 3]};
                const int step = deblock_step_from_zigzag(zigzag);
                if (id == 0)
                    *luma = step;
                else if (id == 1)
                    *chroma = step;
                found = 1;
                p += 65;
            }
        }
        at += 2 + length;
    }
    if (found && !*chroma)
        *chroma = *luma;
    return found;
}

#ifdef __cplusplus
}
#endif
