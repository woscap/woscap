#pragma once

// Shifted-copy predictor used by the live sender and offline benchmark.
// The offline reconstruction can apply the selections without sending the live wrapper.
enum { motion_range = 32, motion_record_bytes = 8 };

struct tile_motion {
    uint8_t *previous_raw, *previous_decoded, *selected;
    int dx, dy;
};

static inline unsigned int motion_score(const struct tile_encoder *e, const uint8_t *luma,
                                        int stride, int dx, int dy)
{
    unsigned int sad = 0;
    for (int y = motion_range; y < e->height - motion_range; y += 23) {
        const uint8_t *candidate = e->reference + (size_t)(y + dy) * e->width + motion_range + dx;
        const uint8_t *current = luma + (size_t)y * stride + motion_range;
        for (int x = 0; x < e->width - 2 * motion_range; x += 29)
            sad += (unsigned int)abs(current[x] - candidate[x]);
    }
    return sad;
}

static inline bool motion_estimate(const struct tile_encoder *e, const uint8_t *luma,
                                    int stride, struct tile_motion *motion)
{
    const unsigned int still = motion_score(e, luma, stride, 0, 0);
    if (!still)
        return false;
    if (motion->dx || motion->dy) {
        const unsigned int predicted = motion_score(e, luma, stride, motion->dx, motion->dy);
        if (predicted <= still / 4)
            return true;
    }
    unsigned int best = still;
    motion->dx = motion->dy = 0;
    // A confident axis-aligned match avoids a two-dimensional search on pans.
    for (int offset = -motion_range; offset <= motion_range; offset += 2) {
        if (!offset)
            continue;
        const unsigned int horizontal = motion_score(e, luma, stride, offset, 0);
        if (horizontal < best) {
            best = horizontal;
            motion->dx = offset;
            motion->dy = 0;
        }
        const unsigned int vertical = motion_score(e, luma, stride, 0, offset);
        if (vertical < best) {
            best = vertical;
            motion->dx = 0;
            motion->dy = offset;
        }
    }
    if (best <= still / 4)
        return true;
    for (int dy = -motion_range; dy <= motion_range; dy += 4)
        for (int dx = -motion_range; dx <= motion_range; dx += 4) {
            if (!dx || !dy)
                continue;
            const unsigned int score = motion_score(e, luma, stride, dx, dy);
            if (score < best) {
                best = score;
                motion->dx = dx;
                motion->dy = dy;
            }
        }
    const int center_x = motion->dx, center_y = motion->dy;
    for (int dy = center_y - 2; dy <= center_y + 2; dy += 2)
        for (int dx = center_x - 2; dx <= center_x + 2; dx += 2) {
            if (abs(dx) > motion_range || abs(dy) > motion_range)
                continue;
            const unsigned int score = motion_score(e, luma, stride, dx, dy);
            if (score < best) {
                best = score;
                motion->dx = dx;
                motion->dy = dy;
            }
        }
    return best * 4 < still * 3;
}

// Check the actual decoded reference as well as the encoder's raw reference.
// A cap on reconstructed error prevents repeated near matches from drifting.
static inline bool motion_reference_ok(const struct tile_encoder *e, const uint8_t *const cur[3],
                                        const int strides[3], const uint8_t *decoded,
                                        int x0, int y0, int w, int h, int dx, int dy)
{
    for (int p = 0; p < 3; ++p) {
        const int scale = p ? 2 : 1;
        const int pitch = e->width / scale;
        unsigned int sad = 0, samples = 0;
        for (int y = 0; y < h / scale; y += 4) {
            const uint8_t *old = decoded + (size_t)((y0 + dy) / scale + y) * pitch + (x0 + dx) / scale;
            const uint8_t *now = cur[p] + (size_t)(y0 / scale + y) * strides[p] + x0 / scale;
            for (int x = 0; x < w / scale; x += 4) {
                const unsigned int error = (unsigned int)abs(now[x] - old[x]);
                if (error > 40)
                    return false;
                sad += error;
                ++samples;
            }
        }
        if (sad > 5 * samples)
            return false;
        decoded += (size_t)pitch * (e->height / scale);
    }
    return true;
}

static inline void tile_atlas_blit(const struct tile_encoder *e, uint8_t *dst,
                                   int x0, int y0, int w, int h, const uint8_t *const src[3],
                                   const int strides[3], int ax, int ay)
{
    for (int p = 0; p < 3; ++p) {
        const int scale = p ? 2 : 1;
        const int pitch = e->width / scale;
        for (int y = 0; y < h / scale; ++y)
            memcpy(dst + (size_t)(y0 / scale + y) * pitch + x0 / scale,
                   src[p] + (size_t)(ay / scale + y) * strides[p] + ax / scale, (size_t)(w / scale));
        dst += (size_t)pitch * (e->height / scale);
    }
}

#if defined(TVSTREAM_WEBP_BENCH) || defined(TVSTREAM_JXL_BENCH)
static inline void tile_atlas_compose(const struct tile_encoder *e, struct tile_decoder *dec,
                                     const struct tile_part *part, const uint8_t *const planes[3],
                                     const int strides[3])
{
    const int tile = e->p.tile;
    for (int slot = 0; slot < part->count; ++slot) {
        const int index = part->indices[slot];
        const int x = index % e->columns * tile, y = index / e->columns * tile;
        const int w = x + tile <= e->width ? tile : e->width - x;
        const int h = y + tile <= e->height ? tile : e->height - y;
        const int ax = slot % part->columns * tile, ay = slot / part->columns * tile;
        tile_atlas_blit(e, dec->frame, x, y, w, h, planes, strides, ax, ay);
    }
}
#endif

static inline void motion_blit(const struct tile_encoder *e, uint8_t *dst,
                               const uint8_t *previous, int index, int dx, int dy)
{
    const int tile = e->p.tile;
    const int x = index % e->columns * tile, y = index / e->columns * tile;
    const int w = x + tile <= e->width ? tile : e->width - x;
    const int h = y + tile <= e->height ? tile : e->height - y;
    const size_t luma = (size_t)e->width * e->height;
    const uint8_t *planes[] = { previous, previous + luma, previous + luma + luma / 4 };
    const int strides[] = { e->width, e->width / 2, e->width / 2 };
    tile_atlas_blit(e, dst, x, y, w, h, planes, strides, x + dx, y + dy);
}

static inline void motion_plan(struct tile_motion *motion, struct tile_encoder *e,
                               const uint8_t *const cur[3], const int strides[3],
                               const struct tile_decoder *dec)
{
    memset(motion->selected, 0, (size_t)e->count);
    if (e->need_key || !dec->have_frame || !motion_estimate(e, cur[0], strides[0], motion))
        return;
    const int dx = motion->dx, dy = motion->dy, tile = e->p.tile;
    int selected = 0;
    for (int i = 0; i < e->count; ++i) {
        const int x = i % e->columns * tile, y = i / e->columns * tile;
        const int w = x + tile <= e->width ? tile : e->width - x;
        const int h = y + tile <= e->height ? tile : e->height - y;
        if (x + dx < 0 || y + dy < 0 || x + dx + w > e->width || y + dy + h > e->height)
            continue;
        unsigned int mean16, peak;
        tile_measure_offset(e, cur, strides, i, 0, 0, &mean16, &peak);
        if (mean16 <= (unsigned int)e->p.sad_threshold && peak <= (unsigned int)e->p.max_threshold) {
            motion->selected[i] = TILE_COMPARE_STILL;
            continue;
        }
        motion->selected[i] = TILE_COMPARE_CHANGED;
        tile_measure_offset(e, cur, strides, i, dx, dy, &mean16, &peak);
        if (mean16 <= (unsigned int)e->p.sad_threshold && peak <= (unsigned int)e->p.max_threshold &&
            motion_reference_ok(e, cur, strides, dec->frame, x, y, w, h, dx, dy)) {
            motion->selected[i] = TILE_COMPARE_COPY;
            ++selected;
        }
    }
    if (!selected)
        return;
    const size_t frame_bytes = (size_t)e->width * e->height * 3 / 2;
    memcpy(motion->previous_raw, e->reference, frame_bytes);
    if (motion->previous_decoded)
        memcpy(motion->previous_decoded, dec->frame, frame_bytes);
    for (int i = 0; i < e->count; ++i)
        if (motion->selected[i] == TILE_COMPARE_COPY)
            motion_blit(e, e->reference, motion->previous_raw, i, dx, dy);
}

static inline int motion_apply(const struct tile_motion *motion, const struct tile_encoder *e,
                               struct tile_decoder *dec)
{
    int count = 0;
    for (int i = 0; i < e->count; ++i)
        if (motion->selected[i] == TILE_COMPARE_COPY && !e->tiles[i].mark) {
            motion_blit(e, dec->frame, motion->previous_decoded, i, motion->dx, motion->dy);
            ++count;
        }
    return count;
}
