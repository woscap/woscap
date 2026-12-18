#pragma once

// Conditional-replenishment tiles over baseline JPEG.
//
// The encoder compares each tile of a 4:2:0 frame against the pixels it last
// sent for that tile. Changed tiles are sent at the base quality. Tiles that
// stay still for a while are sent once more at the refine quality. A few
// tiles per frame are re-sent in rotation so a lost update heals itself.
//
// Sent tiles are packed row-major into one or more atlas images. Each atlas
// is an ordinary baseline 4:2:0 JPEG, so tile edges coincide with JPEG block
// edges and tiles never share a DCT block.
//
// Update container, big-endian:
//   0  "TVT1"
//   4  u16 frame width, u16 frame height
//   8  u16 tile size, u16 part count
//   12 u32 flags (bit 0: every tile is present)
//   16 parts, each:
//        u32 JPEG bytes, u16 tile count, u16 atlas columns, u8 class, u8 quality,
//        u16 reserved, tile count x u16 tile index (row * columns + column),
//        JPEG bytes
// The decoder keeps the composed frame and overwrites only the listed tiles.

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#if defined(__aarch64__) || defined(__ARM_NEON)
#include <arm_neon.h>
#endif

enum {
    TILE_MAGIC = 0x54565431, // "TVT1"
    TILE_HEADER_BYTES = 16,
    TILE_PART_HEADER_BYTES = 12,
    TILE_MAX_PARTS = 8,
    TILE_FLAG_KEY = 1,
    TILE_CLASS_BASE = 0,
    TILE_CLASS_REFINE = 1,
};

enum tile_comparison {
    TILE_COMPARE_UNKNOWN, TILE_COMPARE_COPY, TILE_COMPARE_STILL, TILE_COMPARE_CHANGED
};

struct tile_params {
    int tile;              // 16, 32 or 64
    int base_quality, base_chroma_quality;
    int refine_quality, refine_chroma_quality;
    int refine_after;      // still frames before a refine
    int refine_per_frame;  // most refine tiles in one update
    int refresh_per_frame; // tiles re-sent in rotation each update
    int sad_threshold;     // mean absolute luma change, in 1/16 levels
    int max_threshold;     // largest single-sample change in any plane
    int base_parts;        // split changed tiles across this many atlases
    int protected_quality; // quality offset for edge and dark tiles, or zero
};

static inline struct tile_params tile_default_params(void)
{
    return (struct tile_params){
        .tile = 64, .base_quality = 50, .base_chroma_quality = 45,
        .refine_quality = 85, .refine_chroma_quality = 80,
        .refine_after = 6, .refine_per_frame = 48, .refresh_per_frame = 4,
        .sad_threshold = 16, .max_threshold = 10, .base_parts = 3,
    };
}

struct tile_state {
    uint16_t still;
    uint8_t level; // 0 never sent, 1 base, 2 refined
    uint8_t mark;  // per-update scratch: 0 none, 1 base, 2 refine
};

struct tile_part {
    int class_id, quality, chroma_quality;
    int count, columns, rows;
    uint16_t *indices;   // tile indices in atlas order
    uint8_t *planes[3];  // atlas I420, columns * tile wide
    int strides[3];
};

struct tile_encoder {
    struct tile_params p;
    int width, height, columns, rows, count;
    uint8_t *reference; // I420 copy of the last sent pixels, width x height
    struct tile_state *tiles;
    unsigned int refresh_cursor, refine_cursor, frames;
    bool need_key, key;
    int part_count;
    struct tile_part parts[TILE_MAX_PARTS];
    uint16_t *base_list, *refine_list;
    size_t update_budget, base_tile_bytes, refine_tile_bytes;
    // Statistics of the most recent plan.
    int changed, refined, refreshed;
};

static inline void tile_free_parts(struct tile_encoder *e)
{
    for (int i = 0; i < TILE_MAX_PARTS; ++i) {
        free(e->parts[i].planes[0]);
        free(e->parts[i].indices);
        memset(&e->parts[i], 0, sizeof(e->parts[i]));
    }
}

static inline void tile_encoder_destroy(struct tile_encoder *e)
{
    tile_free_parts(e);
    free(e->reference);
    free(e->tiles);
    free(e->base_list);
    free(e->refine_list);
    memset(e, 0, sizeof(*e));
}

static inline bool tile_encoder_init(struct tile_encoder *e, int width, int height, struct tile_params p)
{
    memset(e, 0, sizeof(*e));
    if ((p.tile != 16 && p.tile != 32 && p.tile != 64) || width % 2 || height % 2 ||
        p.base_parts < 1 || p.base_parts > TILE_MAX_PARTS - 1)
        return false;
    e->p = p;
    e->width = width;
    e->height = height;
    e->columns = (width + p.tile - 1) / p.tile;
    e->rows = (height + p.tile - 1) / p.tile;
    e->count = e->columns * e->rows;
    e->reference = calloc((size_t)width * height * 3 / 2, 1);
    e->tiles = calloc((size_t)e->count, sizeof(*e->tiles));
    e->base_list = malloc((size_t)e->count * sizeof(uint16_t));
    e->refine_list = malloc((size_t)e->count * sizeof(uint16_t));
    const size_t atlas_luma = (size_t)e->columns * p.tile * e->rows * p.tile;
    for (int i = 0; i < TILE_MAX_PARTS; ++i) {
        e->parts[i].planes[0] = malloc(atlas_luma * 3 / 2);
        e->parts[i].indices = malloc((size_t)e->count * sizeof(uint16_t));
        if (!e->parts[i].planes[0] || !e->parts[i].indices) {
            tile_encoder_destroy(e);
            return false;
        }
    }
    if (!e->reference || !e->tiles || !e->base_list || !e->refine_list) {
        tile_encoder_destroy(e);
        return false;
    }
    e->need_key = true;
    return true;
}

// Mean absolute luma difference (in 1/16 levels) and largest difference in
// any plane between the current frame and the reference, for one tile.
static inline void tile_measure_offset(const struct tile_encoder *e, const uint8_t *const cur[3],
                                       const int strides[3], int index, int dx, int dy,
                                       unsigned int *mean16, unsigned int *peak)
{
    const int t = e->p.tile, x0 = index % e->columns * t, y0 = index / e->columns * t;
    const int w = x0 + t <= e->width ? t : e->width - x0;
    const int h = y0 + t <= e->height ? t : e->height - y0;
    const uint8_t *ref_y = e->reference;
    const uint8_t *ref_u = ref_y + (size_t)e->width * e->height;
    const uint8_t *ref_v = ref_u + (size_t)e->width * e->height / 4;
    uint64_t sad = 0;
    unsigned int max = 0;
#if defined(__aarch64__) || defined(__ARM_NEON)
    if (w % 16 == 0) {
        uint8x16_t vmax = vdupq_n_u8(0);
        uint32x4_t vsad = vdupq_n_u32(0);
        for (int y = 0; y < h; ++y) {
            const uint8_t *a = cur[0] + (size_t)(y0 + y) * strides[0] + x0;
            const uint8_t *b = ref_y + (size_t)(y0 + dy + y) * e->width + x0 + dx;
            uint16x8_t row = vdupq_n_u16(0);
            for (int x = 0; x < w; x += 16) {
                uint8x16_t d = vabdq_u8(vld1q_u8(a + x), vld1q_u8(b + x));
                vmax = vmaxq_u8(vmax, d);
                row = vpadalq_u8(row, d);
            }
            vsad = vpadalq_u16(vsad, row);
        }
        for (int plane = 1; plane < 3; ++plane) {
            const uint8_t *ref = plane == 1 ? ref_u : ref_v;
            for (int y = 0; y < h / 2; ++y) {
                const uint8_t *a = cur[plane] + (size_t)(y0 / 2 + y) * strides[plane] + x0 / 2;
                const uint8_t *b = ref + (size_t)((y0 + dy) / 2 + y) * (e->width / 2) + (x0 + dx) / 2;
                for (int x = 0; x < w / 2; x += 8)
                    vmax = vcombine_u8(vmax_u8(vget_low_u8(vmax), vabd_u8(vld1_u8(a + x), vld1_u8(b + x))),
                                       vget_high_u8(vmax));
            }
        }
#if defined(__aarch64__)
        sad = vaddvq_u32(vsad);
        max = vmaxvq_u8(vmax);
#else // 32-bit NEON has no across-vector instructions.
        const uint64x2_t sums = vpaddlq_u32(vsad);
        sad = vgetq_lane_u64(sums, 0) + vgetq_lane_u64(sums, 1);
        uint8x8_t peaks = vpmax_u8(vget_low_u8(vmax), vget_high_u8(vmax));
        for (int i = 0; i < 3; ++i)
            peaks = vpmax_u8(peaks, peaks);
        max = vget_lane_u8(peaks, 0);
#endif
    } else
#endif
    {
        for (int y = 0; y < h; ++y) {
            const uint8_t *a = cur[0] + (size_t)(y0 + y) * strides[0] + x0;
            const uint8_t *b = ref_y + (size_t)(y0 + dy + y) * e->width + x0 + dx;
            for (int x = 0; x < w; ++x) {
                const unsigned int d = (unsigned int)abs(a[x] - b[x]);
                sad += d;
                if (d > max)
                    max = d;
            }
        }
        for (int plane = 1; plane < 3; ++plane) {
            const uint8_t *ref = plane == 1 ? ref_u : ref_v;
            for (int y = 0; y < h / 2; ++y) {
                const uint8_t *a = cur[plane] + (size_t)(y0 / 2 + y) * strides[plane] + x0 / 2;
                const uint8_t *b = ref + (size_t)((y0 + dy) / 2 + y) * (e->width / 2) + (x0 + dx) / 2;
                for (int x = 0; x < w / 2; ++x) {
                    const unsigned int d = (unsigned int)abs(a[x] - b[x]);
                    if (d > max)
                        max = d;
                }
            }
        }
    }
    *mean16 = (unsigned int)(sad * 16 / ((uint64_t)w * h));
    *peak = max;
}

static inline bool tile_protect_quality(const struct tile_encoder *e, const uint8_t *luma,
                                        int stride, int index)
{
    const int tile = e->p.tile;
    const int x0 = index % e->columns * tile, y0 = index / e->columns * tile;
    const int x_end = x0 + tile < e->width ? x0 + tile : e->width;
    const int y_end = y0 + tile < e->height ? y0 + tile : e->height;
    int samples = 0, dark = 0, flat = 0, edges = 0;
    for (int y = y0; y + 1 < y_end; y += 4) {
        const uint8_t *row = luma + (size_t)y * stride;
        for (int x = x0; x + 1 < x_end; x += 4) {
            const int v = row[x];
            const int gradient = abs(v - row[x + 1]) + abs(v - row[x + stride]);
            dark += v >= 20 && v < 64;
            flat += gradient <= 4;
            edges += gradient >= 24;
            ++samples;
        }
    }
    return samples && ((dark * 2 >= samples && flat * 2 >= samples) ||
                       (edges * 20 >= samples && flat * 2 >= samples));
}

// Copy one tile from the frame into an atlas slot and into the reference.
// Rows and columns past the frame edge repeat the edge pixels.
static inline void tile_copy(struct tile_encoder *e, const uint8_t *const cur[3], const int strides[3],
                             int index, struct tile_part *part, int slot)
{
    const int t = e->p.tile, x0 = index % e->columns * t, y0 = index / e->columns * t;
    const int w = x0 + t <= e->width ? t : e->width - x0;
    const int h = y0 + t <= e->height ? t : e->height - y0;
    const int ax = slot % part->columns * t, ay = slot / part->columns * t;
    uint8_t *ref[3] = {e->reference, e->reference + (size_t)e->width * e->height, NULL};
    ref[2] = ref[1] + (size_t)e->width * e->height / 4;
    for (int plane = 0; plane < 3; ++plane) {
        const int s = plane ? 2 : 1, ts = t / s, ws = w / s, hs = h / s;
        const int ref_stride = e->width / s;
        for (int y = 0; y < ts; ++y) {
            const int sy = y < hs ? y : hs - 1;
            const uint8_t *src = cur[plane] + (size_t)(y0 / s + sy) * strides[plane] + x0 / s;
            uint8_t *dst = part->planes[plane] + (size_t)(ay / s + y) * part->strides[plane] + ax / s;
            memcpy(dst, src, (size_t)ws);
            if (ws < ts)
                memset(dst + ws, src[ws - 1], (size_t)(ts - ws));
            if (y < hs)
                memcpy(ref[plane] + (size_t)(y0 / s + y) * ref_stride + x0 / s, src, (size_t)ws);
        }
    }
}

static inline void tile_layout_part(struct tile_encoder *e, struct tile_part *part, int class_id,
                                    const uint16_t *indices, int count)
{
    const int t = e->p.tile;
    part->class_id = class_id;
    part->quality = class_id == TILE_CLASS_REFINE ? e->p.refine_quality : e->p.base_quality;
    part->chroma_quality = class_id == TILE_CLASS_REFINE ? e->p.refine_chroma_quality : e->p.base_chroma_quality;
    part->count = count;
    part->columns = count < e->columns ? count : e->columns;
    part->rows = (count + part->columns - 1) / part->columns;
    const int width = part->columns * t, height = part->rows * t;
    part->strides[0] = width;
    part->strides[1] = part->strides[2] = width / 2;
    part->planes[1] = part->planes[0] + (size_t)width * height;
    part->planes[2] = part->planes[1] + (size_t)width * height / 4;
    memcpy(part->indices, indices, (size_t)count * sizeof(uint16_t));
    // Fill unused slots in the last row with flat grey, which costs a few bits.
    const int used = count % part->columns;
    if (used) {
        for (int plane = 0; plane < 3; ++plane) {
            const int s = plane ? 2 : 1;
            for (int y = (part->rows - 1) * t / s; y < height / s; ++y)
                memset(part->planes[plane] + (size_t)y * part->strides[plane] + used * t / s, 128,
                       (size_t)(part->columns - used) * t / s);
        }
    }
}

static inline void tile_layout_base(struct tile_encoder *e, int *parts, const uint16_t *indices,
                                     int count, int part_limit, int quality_offset)
{
    if (!count)
        return;
    int split = (count + e->columns * 2 - 1) / (e->columns * 2);
    if (split > part_limit)
        split = part_limit;
    for (int k = 0, start = 0; k < split; ++k) {
        const int end = count * (k + 1) / split;
        struct tile_part *part = &e->parts[(*parts)++];
        tile_layout_part(e, part, TILE_CLASS_BASE, indices + start, end - start);
        const int quality = part->quality + quality_offset;
        const int chroma = part->chroma_quality + quality_offset;
        part->quality = quality < 1 ? 1 : quality > 100 ? 100 : quality;
        part->chroma_quality = chroma < 1 ? 1 : chroma > 100 ? 100 : chroma;
        start = end;
    }
}

// Decide which tiles this update carries and copy them into the part atlases.
// The frame planes may be released once this returns. Returns the number of
// parts, which may be zero when nothing changed.
static inline int tile_plan_with_motion(struct tile_encoder *e, const uint8_t *const cur[3],
                                         const int strides[3], const uint8_t *comparisons)
{
    int base = 0, refine = 0;
    e->changed = e->refined = e->refreshed = 0;
    const bool key = e->need_key;
    e->need_key = false;
    e->key = key;
    for (int i = 0; i < e->count; ++i) {
        struct tile_state *s = &e->tiles[i];
        s->mark = 0;
        bool changed = key || !s->level;
        if (!changed) {
            const int comparison = comparisons ? comparisons[i] : TILE_COMPARE_UNKNOWN;
            if (comparison == TILE_COMPARE_UNKNOWN) {
                unsigned int mean16, peak;
                tile_measure_offset(e, cur, strides, i, 0, 0, &mean16, &peak);
                changed = mean16 > (unsigned int)e->p.sad_threshold || peak > (unsigned int)e->p.max_threshold;
            } else {
                changed = comparison == TILE_COMPARE_CHANGED;
            }
        }
        if (changed) {
            s->mark = 1;
            s->level = 1;
            s->still = 0;
            e->base_list[base++] = (uint16_t)i;
        } else if (s->still < 0xffff) {
            ++s->still;
        }
    }
    e->changed = base;
    // Refine still tiles, giving way to motion: busy updates refine fewer.
    int refine_budget = e->p.refine_per_frame;
    refine_budget -= refine_budget * base / (e->count > 0 ? e->count : 1) * 2;
    if (e->update_budget && e->refine_tile_bytes) {
        const size_t reserved = (base + e->p.refresh_per_frame) * e->base_tile_bytes;
        const size_t headroom = reserved < e->update_budget ? e->update_budget - reserved : 0;
        if (refine_budget > 0 && headroom / e->refine_tile_bytes < (size_t)refine_budget)
            refine_budget = (int)(headroom / e->refine_tile_bytes);
    }
    for (int n = 0; n < e->count && refine < refine_budget; ++n) {
        const int i = (int)((e->refine_cursor + (unsigned int)n) % (unsigned int)e->count);
        struct tile_state *s = &e->tiles[i];
        if (!s->mark && s->level == 1 && s->still >= e->p.refine_after) {
            s->mark = 2;
            s->level = 2;
            e->refine_list[refine++] = (uint16_t)i;
            e->refine_cursor = (unsigned int)i + 1;
        }
    }
    e->refined = refine;
    // Rotate through all tiles to repair losses at their current level.
    for (int n = 0, sent = 0; n < e->count && sent < e->p.refresh_per_frame; ++n) {
        const int i = (int)(e->refresh_cursor % (unsigned int)e->count);
        ++e->refresh_cursor;
        struct tile_state *s = &e->tiles[i];
        if (s->mark)
            continue;
        ++sent;
        if (s->level == 2) {
            s->mark = 2;
            e->refine_list[refine++] = (uint16_t)i;
        } else {
            s->mark = 1;
            e->base_list[base++] = (uint16_t)i;
        }
    }
    e->refreshed = base + refine - e->changed - e->refined;

    // Split base tiles into balanced atlases for parallel encoding. Small
    // updates stay in one atlas to avoid repeating the JPEG headers.
    int parts = 0;
    int normal = base;
    if (e->p.protected_quality && e->p.base_parts >= 2) {
        normal = 0;
        for (int i = 0; i < base; ++i) {
            const uint16_t index = e->base_list[i];
            if (!tile_protect_quality(e, cur[0], strides[0], index)) {
                e->base_list[i] = e->base_list[normal];
                e->base_list[normal++] = index;
            }
        }
    }
    if (normal && normal < base) {
        int normal_parts = e->p.base_parts * normal / base;
        if (normal_parts < 1)
            normal_parts = 1;
        tile_layout_base(e, &parts, e->base_list, normal, normal_parts, -e->p.protected_quality / 2);
        tile_layout_base(e, &parts, e->base_list + normal, base - normal,
                         e->p.base_parts - normal_parts, e->p.protected_quality);
    } else {
        tile_layout_base(e, &parts, e->base_list, base, e->p.base_parts, 0);
    }
    if (refine)
        tile_layout_part(e, &e->parts[parts++], TILE_CLASS_REFINE, e->refine_list, refine);
    for (int k = 0; k < parts; ++k)
        for (int slot = 0; slot < e->parts[k].count; ++slot)
            tile_copy(e, cur, strides, e->parts[k].indices[slot], &e->parts[k], slot);
    e->part_count = parts;
    ++e->frames;
    return parts;
}

static inline int tile_plan(struct tile_encoder *e, const uint8_t *const cur[3], const int strides[3])
{
    return tile_plan_with_motion(e, cur, strides, NULL);
}

// Mark every tile as needing a resend, for example after a send failure.
static inline void tile_request_key(struct tile_encoder *e)
{
    e->need_key = true;
}

static inline uint8_t *tile_put16(uint8_t *p, unsigned int v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
    return p + 2;
}

static inline uint8_t *tile_put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
    return p + 4;
}

static inline size_t tile_container_bytes(const struct tile_encoder *e, const unsigned long *jpeg_sizes)
{
    size_t total = TILE_HEADER_BYTES;
    for (int k = 0; k < e->part_count; ++k)
        total += TILE_PART_HEADER_BYTES + 2 * (size_t)e->parts[k].count + jpeg_sizes[k];
    return total;
}

// Write the update container. out must hold tile_container_bytes().
static inline size_t tile_write_container(const struct tile_encoder *e,
                                          const unsigned char *const *jpegs, const unsigned long *jpeg_sizes,
                                          uint8_t *out)
{
    uint8_t *p = tile_put32(out, TILE_MAGIC);
    p = tile_put16(p, (unsigned int)e->width);
    p = tile_put16(p, (unsigned int)e->height);
    p = tile_put16(p, (unsigned int)e->p.tile);
    p = tile_put16(p, (unsigned int)e->part_count);
    p = tile_put32(p, e->key ? TILE_FLAG_KEY : 0);
    for (int k = 0; k < e->part_count; ++k) {
        const struct tile_part *part = &e->parts[k];
        p = tile_put32(p, (uint32_t)jpeg_sizes[k]);
        p = tile_put16(p, (unsigned int)part->count);
        p = tile_put16(p, (unsigned int)part->columns);
        *p++ = (uint8_t)part->class_id;
        *p++ = (uint8_t)part->quality;
        p = tile_put16(p, 0);
        for (int i = 0; i < part->count; ++i)
            p = tile_put16(p, part->indices[i]);
        memcpy(p, jpegs[k], jpeg_sizes[k]);
        p += jpeg_sizes[k];
    }
    return (size_t)(p - out);
}
