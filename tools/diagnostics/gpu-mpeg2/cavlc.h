// H.264 Constrained Baseline bitstream writer for the output of h264.glsl:
// P16x16, P_Skip and Intra16x16 macroblocks, CAVLC, deblocking off, one slice per NAL unit.
// Reference 0 is the previous picture; reference 1 is the flat grey IDR picture,
// kept as a long-term reference.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "cavlc-tables.h"
#include "picture-size.h"

enum { GREY = 0x7fff7fff, INTRA = 0x7fff7ff8 };

struct bits { uint8_t *out; uint64_t cache; int count; };

static inline void put(struct bits *b, int n, uint32_t v)
{
    b->cache = b->cache << n | v;
    b->count += n;
    if (b->count >= 32) {
        b->count -= 32;
        const uint32_t w = __builtin_bswap32((uint32_t)(b->cache >> b->count));
        memcpy(b->out, &w, 4);
        b->out += 4;
    }
}

static inline void put_ue(struct bits *b, uint32_t v)
{
    const int n = 31 - __builtin_clz(v + 1);
    put(b, 2 * n + 1, v + 1);
}

static inline void put_se(struct bits *b, int v) { put_ue(b, v > 0 ? 2 * (uint32_t)v - 1 : 2 * (uint32_t)-v); }

static void finish(struct bits *b)
{
    put(b, 1, 1);
    while (b->count & 7)
        put(b, 1, 0);
    while (b->count) {
        b->count -= 8;
        *b->out++ = (uint8_t)(b->cache >> b->count);
    }
}

// Writes a start code, NAL header and the payload with emulation prevention.
static size_t write_nal(uint8_t *out, int header, const uint8_t *in, size_t size)
{
    uint8_t *o = out;
    *o++ = 0; *o++ = 0; *o++ = 0; *o++ = 1;
    *o++ = (uint8_t)header;
    int zeros = 0;
    for (size_t i = 0; i < size; ++i) {
        if (zeros == 2 && in[i] <= 3) {
            *o++ = 3;
            zeros = 0;
        }
        zeros = in[i] ? 0 : zeros + 1;
        *o++ = in[i];
    }
    return (size_t)(o - out);
}

// Codes count levels in scan order. context is 0-3, or 4 for chroma DC.
// Returns the number of nonzero levels.
static inline int put_levels(struct bits *b, const int8_t *levels, const int16_t *wide, int count, int context)
{
    int value[16], run[16], total = 0, zeros = 0;
    for (int i = 0; i < count; ++i) {
        const int level = wide ? wide[i] : levels[i];
        if (!level) {
            ++zeros;
            continue;
        }
        value[total] = level;
        run[total++] = zeros;
        zeros = 0;
    }
    int ones = 0;
    while (ones < 3 && ones < total && abs(value[total - 1 - ones]) == 1)
        ++ones;
    const int token = 4 * total + ones;
    if (context == 4)
        put(b, chroma_dc_coeff_token_len[token], chroma_dc_coeff_token_bits[token]);
    else
        put(b, coeff_token_len[context][token], coeff_token_bits[context][token]);
    if (!total)
        return 0;
    for (int i = 0; i < ones; ++i)
        put(b, 1, value[total - 1 - i] < 0);
    int suffix = total > 10 && ones < 3;
    for (int i = total - 1 - ones; i >= 0; --i) {
        const int v = value[i], magnitude = abs(v);
        int code = v > 0 ? 2 * v - 2 : -2 * v - 1;
        if (i == total - 1 - ones && ones < 3)
            code -= 2;
        if (!suffix) {
            if (code < 14)
                put(b, code + 1, 1);
            else if (code < 30)
                put(b, 19, 16 | (uint32_t)(code - 14));
            else
                put(b, 28, 4096 | (uint32_t)(code - 30));
        } else if (code < 15 << suffix) {
            put(b, (code >> suffix) + 1 + suffix, 1u << suffix | ((uint32_t)code & ((1u << suffix) - 1)));
        } else {
            put(b, 28, 4096 | (uint32_t)(code - (15 << suffix)));
        }
        if (!suffix)
            suffix = 1;
        if (magnitude > 3 << (suffix - 1) && suffix < 6)
            ++suffix;
    }
    int left = count - total - zeros;  // trailing zeros have no run code
    if (total < count) {
        if (context == 4)
            put(b, chroma_dc_total_zeros_len[total - 1][left], chroma_dc_total_zeros_bits[total - 1][left]);
        else
            put(b, total_zeros_len[total - 1][left], total_zeros_bits[total - 1][left]);
    }
    for (int i = total - 1; i > 0 && left > 0; --i) {
        const int table = (left > 7 ? 7 : left) - 1;
        put(b, run_len[table][run[i]], run_bits[table][run[i]]);
        left -= run[i];
    }
    return total;
}

static int put_block(struct bits *b, const int8_t *levels, int count, int context)
{
    return put_levels(b, levels, NULL, count, context);
}

enum { BASE_QP = 26 };

static size_t write_headers(uint8_t *out)
{
    uint8_t raw[64];
    struct bits b = {.out = raw};
    put(&b, 8, 66);    // Baseline
    put(&b, 8, 0xc0);  // and Constrained Baseline
    put(&b, 8, MB_W * MB_H <= 8704 ? 42 : 51);  // level 4.2, or 5.1 above 1080p
    put_ue(&b, 0);
    put_ue(&b, 4);     // 8-bit frame_num
    put_ue(&b, 2);     // output order is decoding order
    put_ue(&b, 2);     // reference frames
    put(&b, 1, 0);
    put_ue(&b, MB_W - 1);
    put_ue(&b, MB_H - 1);
    put(&b, 1, 1);     // progressive
    put(&b, 1, 1);
    put(&b, 1, PH != H);  // crop the padding, such as 1088 to 1080 lines
    if (PH != H) {
        put_ue(&b, 0); put_ue(&b, 0); put_ue(&b, 0); put_ue(&b, (PH - H) / 2);
    }
    put(&b, 1, 1);     // VUI: only tell decoders that pictures are never reordered
    put(&b, 8, 0);     // aspect, overscan, signal, chroma, timing, two HRDs, pic_struct
    put(&b, 1, 1);
    put(&b, 1, 1);
    put_ue(&b, 0); put_ue(&b, 0); put_ue(&b, 10); put_ue(&b, 10);
    put_ue(&b, 0);
    put_ue(&b, 2);
    finish(&b);
    size_t size = write_nal(out, 0x67, raw, (size_t)(b.out - raw));
    b = (struct bits){.out = raw};
    put_ue(&b, 0); put_ue(&b, 0);
    put(&b, 1, 0);     // CAVLC
    put(&b, 1, 0);
    put_ue(&b, 0);
    put_ue(&b, 1);     // two references by default
    put_ue(&b, 0);
    put(&b, 3, 0);     // no weighted prediction
    put_se(&b, BASE_QP - 26);
    put_se(&b, 0); put_se(&b, 0);
    put(&b, 1, 1);     // slices control deblocking
    put(&b, 2, 0);
    finish(&b);
    return size + write_nal(out + size, 0x68, raw, (size_t)(b.out - raw));
}

// DC-predicted macroblocks without residual decode to 128 everywhere.
static size_t write_grey_idr(uint8_t *out, int id)
{
    static uint8_t raw[MB_W * MB_H + 64];
    struct bits b = {.out = raw};
    put_ue(&b, 0); put_ue(&b, 7); put_ue(&b, 0);
    put(&b, 8, 0);
    put_ue(&b, (uint32_t)id);
    put(&b, 2, 1);     // keep as a long-term reference
    put_se(&b, 0);
    put_ue(&b, 1);     // deblocking off
    for (int i = 0; i < MB_W * MB_H; ++i) {
        put_ue(&b, 3); // Intra16x16, DC prediction, no AC
        put_ue(&b, 0);
        put_se(&b, 0);
        put(&b, 1, 1); // no DC levels
    }
    finish(&b);
    return write_nal(out, 0x65, raw, (size_t)(b.out - raw));
}

struct picture {
    const int32_t *vectors;  // half-pel x and y, GREY, or INTRA + prediction mode
    const uint32_t *masks;
    const int8_t *levels;
    int number;              // 1 for the first picture after the IDR
    int qp;
};

struct vector { int x, y, ref; bool present; };  // ref is -1 for intra or not present
struct slice_state {
    // Nonzero counts for the row above (index 0) and the current row.
    uint8_t luma[5][MB_W * 4], chroma[2][3][MB_W * 2];
    uint8_t raw[1 << 20];
};

static inline struct vector load_vector(const struct picture *p, int x, int y, int first_row)
{
    if (x < 0 || x >= MB_W || y < first_row)
        return (struct vector){0, 0, -1, false};
    const int32_t v = p->vectors[y * MB_W + x];
    if (v == GREY)
        return (struct vector){0, 0, 1, true};
    if ((v & ~3) == INTRA)
        return (struct vector){0, 0, -1, true};
    return (struct vector){(int16_t)v * 2, (v >> 16) * 2, 0, true};
}

static inline int median(int a, int b, int c)
{
    const int low = a < b ? a : b, high = a < b ? b : a;
    return c < low ? low : c > high ? high : c;
}

static inline int nonzero_context(int a, int b)
{
    // Counts are -1 when the neighbour is outside the slice.
    const int n = a < 0 ? (b < 0 ? 0 : b) : b < 0 ? a : (a + b + 1) >> 1;
    return n < 2 ? 0 : n < 4 ? 1 : n < 8 ? 2 : 3;
}

// Returns the size of the NAL unit written to out. Rows are [row, end).
static size_t write_slice(const struct picture *p, int row, int end, struct slice_state *s, uint8_t *out)
{
    static const uint8_t block_x[16] = {0, 1, 0, 1, 2, 3, 2, 3, 0, 1, 0, 1, 2, 3, 2, 3};
    static const uint8_t block_y[16] = {0, 0, 1, 1, 0, 0, 1, 1, 2, 2, 3, 3, 2, 2, 3, 3};
    uint8_t cbp_code[48];
    for (int i = 0; i < 48; ++i)
        cbp_code[golomb_to_inter_cbp[i]] = (uint8_t)i;
    const bool only_grey = p->number == 1;
    const int first_row = row;
    struct bits b = {.out = s->raw};
    put_ue(&b, (uint32_t)(row * MB_W));
    put_ue(&b, 5);
    put_ue(&b, 0);
    put(&b, 8, (uint32_t)p->number & 255);
    put(&b, 1, only_grey);
    if (only_grey)
        put_ue(&b, 0);
    put(&b, 1, 0);     // default reference order
    put(&b, 1, 0);     // sliding window
    put_se(&b, p->qp - BASE_QP);
    put_ue(&b, 1);     // deblocking off
    uint32_t skipped = 0;
    memset(s->luma, 0, sizeof(s->luma));
    memset(s->chroma, 0, sizeof(s->chroma));
    for (; row < end; ++row) {
        const bool top = row == first_row;
        for (int x = 0; x < MB_W; ++x) {
            const int index = row * MB_W + x;
            const uint32_t luma = p->masks[index];
            const uint32_t chroma = p->masks[MB_W * MB_H + index / 2] >> (x & 1) * 16 & 0xffff;
            struct vector own = load_vector(p, x, row, first_row);
            struct vector a = load_vector(p, x - 1, row, first_row), v = load_vector(p, x, row - 1, first_row);
            struct vector c = load_vector(p, x + 1, row - 1, first_row);
            if (!c.present)
                c = load_vector(p, x - 1, row - 1, first_row);
            if (only_grey) {
                // Grey is the only reference, so it has index 0.
                own.ref = own.ref < 0 ? -1 : 0;
                a.ref = a.ref < 0 ? -1 : 0;
                v.ref = v.ref < 0 ? -1 : 0;
                c.ref = c.ref < 0 ? -1 : 0;
            }
            int px, py;
            const int same = (a.ref == own.ref) + (v.ref == own.ref) + (c.ref == own.ref);
            if (!v.present && !c.present && a.present) {
                px = a.x;
                py = a.y;
            } else if (same == 1) {
                const struct vector *only = a.ref == own.ref ? &a : v.ref == own.ref ? &v : &c;
                px = only->x;
                py = only->y;
            } else {
                px = median(a.x, v.x, c.x);
                py = median(a.y, v.y, c.y);
            }
            const bool still = !a.present || !v.present || (!a.ref && !a.x && !a.y) || (!v.ref && !v.x && !v.y);
            if (!luma && !chroma && !own.ref && own.x == (still ? 0 : px) && own.y == (still ? 0 : py)) {
                ++skipped;
                for (int i = 1; i < 5; ++i)
                    memset(&s->luma[i][x * 4], 0, 4);
                for (int i = 0; i < 2; ++i)
                    for (int k = 1; k < 3; ++k)
                        memset(&s->chroma[i][k][x * 2], 0, 2);
                continue;
            }
            put_ue(&b, skipped);
            skipped = 0;
            const bool intra = own.ref < 0;
            const uint32_t cbp = intra ? (luma ? 15 : 0) | (chroma & 0xff ? 32 : chroma ? 16 : 0) : (luma & 0x0033 ? 1 : 0) | (luma & 0x00cc ? 2 : 0) | (luma & 0x3300 ? 4 : 0) |
                                 (luma & 0xcc00 ? 8 : 0) | (chroma & 0xff ? 32 : chroma ? 16 : 0);
            if (intra) {
                static const uint8_t chroma_mode[] = {2, 1, 0};
                static const uint8_t scan[16] = {0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15};
                const uint32_t mode = (uint32_t)p->vectors[index] & 3;
                put_ue(&b, 5 + 1 + mode + 4 * (cbp >> 4) + (luma ? 12 : 0));
                put_ue(&b, chroma_mode[mode]);
                put_se(&b, 0);
                const int16_t *raster = (const int16_t *)(p->levels + (size_t)MB_W * MB_H * 384) + index * 16;
                int16_t dc[16];
                for (int i = 0; i < 16; ++i)
                    dc[i] = raster[scan[i]];
                put_levels(&b, NULL, dc, 16, nonzero_context(x ? s->luma[1][x * 4 - 1] : -1, top ? -1 : s->luma[0][x * 4]));
            } else {
                put_ue(&b, 0);
                if (!only_grey)
                    put(&b, 1, own.ref == 0);
                put_se(&b, own.x - px);
                put_se(&b, own.y - py);
                put_ue(&b, cbp_code[cbp]);
                if (cbp)
                    put_se(&b, 0);
            }
            static const int8_t none[16];
            for (int i = 0; i < 16; ++i) {
                const int bx = block_x[i], by = block_y[i], column = x * 4 + bx;
                uint8_t *count = &s->luma[by + 1][column];
                *count = 0;
                if (!(cbp >> (i >> 2) & 1))
                    continue;
                const int context = nonzero_context(column ? count[-1] : -1, top && !by ? -1 : s->luma[by][column]);
                const bool coded = luma >> (by * 4 + bx) & 1;
                if (!coded) {
                    put(&b, coeff_token_len[context][0], coeff_token_bits[context][0]);
                    continue;
                }
                // Intra DC levels were sent above.
                *count = (uint8_t)put_block(&b, p->levels + ((size_t)(row * 4 + by) * MB_W * 4 + (size_t)column) * 16 + intra,
                                            16 - intra, context);
            }
            if (!(cbp & 32)) {
                // No chroma AC. Clear both rows for subsequent contexts.
                for (int k = 0; k < 2; ++k)
                    for (int i = 1; i <= 2; ++i)
                        memset(&s->chroma[k][i][x * 2], 0, 2);
                if (!(cbp >> 4))
                    continue;
            }
            const int8_t *block[2][4];
            for (int k = 0; k < 2; ++k)
                for (int i = 0; i < 4; ++i)
                    block[k][i] = chroma >> (k * 4 + i) & 0x101 ? p->levels + ((size_t)MB_W * MB_H * 16 +
                        ((size_t)(row * 2 + (i >> 1)) * MB_W * 2 + (size_t)(x * 2 + (i & 1))) * 2 + (size_t)k) * 16 : none;
            for (int k = 0; k < 2; ++k) {
                const int8_t dc[4] = {block[k][0][0], block[k][1][0], block[k][2][0], block[k][3][0]};
                put_block(&b, dc, 4, 4);
            }
            if (!(cbp & 32))
                continue;
            for (int k = 0; k < 2; ++k)
                for (int i = 0; i < 4; ++i) {
                    const int column = x * 2 + (i & 1), by = i >> 1;
                    uint8_t *count = &s->chroma[k][by + 1][column];
                    *count = 0;
                    const int context = nonzero_context(column ? count[-1] : -1, top && !by ? -1 : s->chroma[k][by][column]);
                    if (chroma >> (k * 4 + i) & 1)
                        *count = (uint8_t)put_block(&b, block[k][i] + 1, 15, context);
                    else
                        put(&b, coeff_token_len[context][0], coeff_token_bits[context][0]);
                }
        }
        memcpy(s->luma[0], s->luma[4], sizeof(s->luma[0]));
        for (int k = 0; k < 2; ++k)
            memcpy(s->chroma[k][0], s->chroma[k][2], sizeof(s->chroma[k][0]));
    }
    if (skipped)
        put_ue(&b, skipped);
    finish(&b);
    return write_nal(out, 0x41, s->raw, (size_t)(b.out - s->raw));
}
