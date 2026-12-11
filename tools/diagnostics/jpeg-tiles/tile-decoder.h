#pragma once

// Decoder for the TVT1 tile container in tile-codec.h and for plain baseline
// 4:2:0 JPEGs. It keeps a persistent I420 frame and decodes to raw planes
// without colour conversion or chroma upsampling, so atlas neighbours never
// bleed into each other.

#include <setjmp.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <jpeglib.h>

#ifdef __cplusplus
extern "C" {
#endif

// Largest picture the receiver accepts; bounds every allocation below.
#ifndef TILE_DECODER_MAX_WIDTH
#define TILE_DECODER_MAX_WIDTH 3840
#endif
#ifndef TILE_DECODER_MAX_HEIGHT
#define TILE_DECODER_MAX_HEIGHT 2160
#endif

struct tile_decoder_error {
    struct jpeg_error_mgr pub;
    jmp_buf jump;
};

struct tile_decoder {
    struct jpeg_decompress_struct d;
    struct tile_decoder_error error;
    int width, height;
    uint8_t *frame; // I420, width x height
    uint8_t *scratch;
    size_t scratch_bytes;
    uint8_t *motion_reference;
    size_t motion_reference_bytes;
    uint32_t motion_sequence;
    bool have_motion_reference;
    bool have_frame; // a full picture has been composed since the last reset
    bool ready;      // libjpeg initialised
    // Quantizer step of the most recent data in each 16x16 area, for
    // deblock.h: luma and chroma, cells across and rows down.
    uint8_t *luma_steps, *chroma_steps;
    int cells, cell_rows;
    unsigned long updates, parts, tiles, failures;
};

static void tile_decoder_error_exit(j_common_ptr info)
{
    struct tile_decoder_error *error = (struct tile_decoder_error *)info->err;
    longjmp(error->jump, 1);
}

static void tile_decoder_quiet(j_common_ptr info, int level)
{
    (void)info;
    (void)level;
}

// Returns false if libjpeg rejects initialisation, for example when the
// jpeglib.h used to compile does not match the linked library.
static inline bool tile_decoder_init(struct tile_decoder *t)
{
    memset(t, 0, sizeof(*t));
    t->d.err = jpeg_std_error(&t->error.pub);
    t->error.pub.error_exit = tile_decoder_error_exit;
    t->error.pub.emit_message = tile_decoder_quiet;
    if (setjmp(t->error.jump)) {
        fprintf(stderr, "libjpeg initialisation failed (header and library mismatch?)\n");
        memset(&t->d, 0, sizeof(t->d));
        return false;
    }
    jpeg_create_decompress(&t->d);
    t->ready = true;
    return true;
}

static inline void tile_decoder_destroy(struct tile_decoder *t)
{
    if (t->ready)
        jpeg_destroy_decompress(&t->d);
    free(t->frame);
    free(t->scratch);
    free(t->motion_reference);
    free(t->luma_steps);
    free(t->chroma_steps);
    memset(t, 0, sizeof(*t));
}

static inline bool tile_decoder_resize(struct tile_decoder *t, int width, int height)
{
    if (t->frame && t->width == width && t->height == height)
        return true;
    free(t->frame);
    free(t->luma_steps);
    free(t->chroma_steps);
    t->cells = (width + 15) / 16;
    t->cell_rows = (height + 15) / 16;
    t->frame = (uint8_t *)calloc((size_t)width * height * 3 / 2, 1);
    t->luma_steps = (uint8_t *)calloc((size_t)t->cells * t->cell_rows, 1);
    t->chroma_steps = (uint8_t *)calloc((size_t)t->cells * t->cell_rows, 1);
    const bool ok = t->frame && t->luma_steps && t->chroma_steps;
    t->width = ok ? width : 0;
    t->height = ok ? height : 0;
    t->have_frame = false;
    return ok;
}

// Decode a baseline 4:2:0 JPEG into I420 planes padded to whole 16x16 MCUs.
// Returns the padded planes in t->scratch and the image size.
static inline int tile_decoder_step(const JQUANT_TBL *table)
{
    if (!table)
        return 0;
    // quantval is in natural order: DC, (0,1) and (1,0).
    const int step = (table->quantval[0] + table->quantval[1] + table->quantval[8] + 1) / 3;
    return step > 255 ? 255 : step;
}

static inline void tile_decoder_mark(struct tile_decoder *t, int x0, int y0, int w, int h, int luma, int chroma)
{
    for (int cy = y0 / 16; cy < (y0 + h + 15) / 16 && cy < t->cell_rows; ++cy)
        for (int cx = x0 / 16; cx < (x0 + w + 15) / 16 && cx < t->cells; ++cx) {
            t->luma_steps[(size_t)cy * t->cells + cx] = (uint8_t)luma;
            t->chroma_steps[(size_t)cy * t->cells + cx] = (uint8_t)chroma;
        }
}

static inline bool tile_decoder_jpeg(struct tile_decoder *t, const uint8_t *data, size_t size,
                                     int *width, int *height, int strides[3], uint8_t *planes[3],
                                     int *luma_step, int *chroma_step)
{
    *luma_step = *chroma_step = 0;
    struct jpeg_decompress_struct *d = &t->d;
    if (!t->ready)
        return false;
    if (setjmp(t->error.jump)) {
        jpeg_abort_decompress(d);
        return false;
    }
    jpeg_mem_src(d, data, (unsigned long)size);
    if (jpeg_read_header(d, TRUE) != JPEG_HEADER_OK || d->num_components != 3 ||
        d->comp_info[0].h_samp_factor != 2 || d->comp_info[0].v_samp_factor != 2 ||
        d->comp_info[1].h_samp_factor != 1 || d->comp_info[1].v_samp_factor != 1 ||
        d->comp_info[2].h_samp_factor != 1 || d->comp_info[2].v_samp_factor != 1) {
        jpeg_abort_decompress(d);
        return false;
    }
    // quant_tbl_no comes straight from the SOF marker (0..255); libjpeg only
    // range-checks it later, in jpeg_start_decompress.
    if (d->comp_info[0].quant_tbl_no < 0 || d->comp_info[0].quant_tbl_no >= NUM_QUANT_TBLS ||
        d->comp_info[1].quant_tbl_no < 0 || d->comp_info[1].quant_tbl_no >= NUM_QUANT_TBLS ||
        d->image_width > TILE_DECODER_MAX_WIDTH || d->image_height > TILE_DECODER_MAX_HEIGHT) {
        jpeg_abort_decompress(d);
        return false;
    }
    *luma_step = tile_decoder_step(d->quant_tbl_ptrs[d->comp_info[0].quant_tbl_no]);
    *chroma_step = tile_decoder_step(d->quant_tbl_ptrs[d->comp_info[1].quant_tbl_no]);
    d->raw_data_out = TRUE;
    d->out_color_space = JCS_YCbCr;
    d->dct_method = JDCT_ISLOW;
    d->do_fancy_upsampling = FALSE;
    jpeg_start_decompress(d);
    const int w = (int)d->image_width, h = (int)d->image_height;
    const int pw = (w + 15) & ~15, ph = (h + 15) & ~15;
    const size_t need = (size_t)pw * ph * 3 / 2;
    if (need > t->scratch_bytes) {
        free(t->scratch);
        t->scratch = (uint8_t *)malloc(need);
        t->scratch_bytes = t->scratch ? need : 0;
        if (!t->scratch) {
            jpeg_abort_decompress(d);
            return false;
        }
    }
    planes[0] = t->scratch;
    planes[1] = planes[0] + (size_t)pw * ph;
    planes[2] = planes[1] + (size_t)pw * ph / 4;
    strides[0] = pw;
    strides[1] = strides[2] = pw / 2;
    while (d->output_scanline < d->output_height) {
        JSAMPROW y[16], u[8], v[8];
        JSAMPARRAY rows[] = {y, u, v};
        const int line = (int)d->output_scanline;
        for (int i = 0; i < 16; ++i)
            y[i] = planes[0] + (size_t)(line + i) * pw;
        for (int i = 0; i < 8; ++i) {
            u[i] = planes[1] + (size_t)(line / 2 + i) * (pw / 2);
            v[i] = planes[2] + (size_t)(line / 2 + i) * (pw / 2);
        }
        if (jpeg_read_raw_data(d, rows, 16) == 0)
            break;
    }
    jpeg_finish_decompress(d);
    *width = w;
    *height = h;
    return true;
}

static inline unsigned int tile_get16(const uint8_t *p)
{
    return (unsigned int)p[0] << 8 | p[1];
}

static inline uint32_t tile_get32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static inline bool tile_decoder_is_container(const uint8_t *data, size_t size)
{
    return size >= 16 && tile_get32(data) == 0x54565431u;
}

enum { TILE_MOTION_MAGIC = 0x54564d31u, TILE_MOTION_HEADER = 16 };

static inline bool tile_decoder_is_motion(const uint8_t *data, size_t size)
{
    return size >= TILE_MOTION_HEADER && tile_get32(data) == TILE_MOTION_MAGIC;
}

// Decode a whole-frame JPEG into the persistent frame.
static inline bool tile_decoder_full(struct tile_decoder *t, const uint8_t *data, size_t size)
{
    int w, h, strides[3], luma_step, chroma_step;
    uint8_t *planes[3];
    if (!tile_decoder_jpeg(t, data, size, &w, &h, strides, planes, &luma_step, &chroma_step) || w % 2 || h % 2 ||
        !tile_decoder_resize(t, w, h)) {
        ++t->failures;
        return false;
    }
    uint8_t *dst = t->frame;
    for (int plane = 0; plane < 3; ++plane) {
        const int s = plane ? 2 : 1;
        for (int y = 0; y < h / s; ++y)
            memcpy(dst + (size_t)y * (w / s), planes[plane] + (size_t)y * strides[plane], (size_t)(w / s));
        dst += (size_t)(w / s) * (h / s);
    }
    tile_decoder_mark(t, 0, 0, w, h, luma_step, chroma_step);
    t->have_frame = true;
    ++t->updates;
    return true;
}

// Apply one update. Returns false for a malformed update; parts decoded
// before an error remain applied.
static inline bool tile_decoder_update(struct tile_decoder *t, const uint8_t *data, size_t size)
{
    if (!tile_decoder_is_container(data, size))
        return tile_decoder_full(t, data, size);
    const int width = (int)tile_get16(data + 4), height = (int)tile_get16(data + 6);
    const int tile = (int)tile_get16(data + 8), part_count = (int)tile_get16(data + 10);
    const uint32_t flags = tile_get32(data + 12);
    if (!width || !height || width % 2 || height % 2 || (tile != 16 && tile != 32 && tile != 64) ||
        width > TILE_DECODER_MAX_WIDTH || height > TILE_DECODER_MAX_HEIGHT ||
        !tile_decoder_resize(t, width, height)) {
        ++t->failures;
        return false;
    }
    const int columns = (width + tile - 1) / tile, rows = (height + tile - 1) / tile;
    size_t at = 16;
    uint8_t *frame[3] = {t->frame, t->frame + (size_t)width * height, NULL};
    frame[2] = frame[1] + (size_t)width * height / 4;
    for (int k = 0; k < part_count; ++k) {
        if (size - at < 12) {
            ++t->failures;
            return false;
        }
        const uint32_t jpeg_bytes = tile_get32(data + at);
        const int count = (int)tile_get16(data + at + 4), atlas_columns = (int)tile_get16(data + at + 6);
        at += 12;
        if (!count || !atlas_columns || (size - at) / 2 < (size_t)count ||
            size - at - 2 * (size_t)count < jpeg_bytes) {
            ++t->failures;
            return false;
        }
        const uint8_t *indices = data + at;
        at += 2 * (size_t)count;
        int aw, ah, strides[3], luma_step, chroma_step;
        uint8_t *planes[3];
        if (!tile_decoder_jpeg(t, data + at, jpeg_bytes, &aw, &ah, strides, planes, &luma_step, &chroma_step) ||
            aw < atlas_columns * tile || ah < (count + atlas_columns - 1) / atlas_columns * tile) {
            ++t->failures;
            return false;
        }
        at += jpeg_bytes;
        for (int slot = 0; slot < count; ++slot) {
            const int index = (int)tile_get16(indices + 2 * slot);
            if (index >= columns * rows)
                continue;
            const int x0 = index % columns * tile, y0 = index / columns * tile;
            const int ax = slot % atlas_columns * tile, ay = slot / atlas_columns * tile;
            const int w = x0 + tile <= width ? tile : width - x0;
            const int h = y0 + tile <= height ? tile : height - y0;
            tile_decoder_mark(t, x0, y0, w, h, luma_step, chroma_step);
            for (int plane = 0; plane < 3; ++plane) {
                const int s = plane ? 2 : 1, fs = width / s;
                for (int y = 0; y < h / s; ++y)
                    memcpy(frame[plane] + (size_t)(y0 / s + y) * fs + x0 / s,
                           planes[plane] + (size_t)(ay / s + y) * strides[plane] + ax / s, (size_t)(w / s));
            }
        }
        ++t->parts;
        t->tiles += (unsigned long)count;
    }
    if (flags & 1)
        t->have_frame = true;
    ++t->updates;
    return true;
}

// TVM1 wraps one TVT1 update with a reference sequence and a list of tile
// destinations that copy from one shifted, immutable prior picture.
static inline bool tile_decoder_stream_update(struct tile_decoder *t, const uint8_t *data,
                                              size_t size, uint32_t sequence)
{
    if (!tile_decoder_is_motion(data, size)) {
        t->have_motion_reference = false;
        return tile_decoder_update(t, data, size);
    }
    const bool have_reference = t->have_motion_reference;
    t->have_motion_reference = false;
    const uint32_t previous = tile_get32(data + 4);
    const int dx = (int)tile_get16(data + 8) - 32, dy = (int)tile_get16(data + 10) - 32;
    const unsigned int copies = tile_get16(data + 12);
    const size_t overhead = TILE_MOTION_HEADER + 2 * copies;
    if (overhead > size || !tile_decoder_is_container(data + overhead, size - overhead) ||
        tile_get16(data + 14) || dx < -32 || dx > 32 || dy < -32 || dy > 32 ||
        dx % 2 || dy % 2 || (copies && !dx && !dy))
        return false;
    const uint8_t *update = data + overhead;
    const int width = (int)tile_get16(update + 4), height = (int)tile_get16(update + 6);
    const int tile = (int)tile_get16(update + 8);
    if (!width || !height || width > 1920 || height > 1080 || width % 2 || height % 2 ||
        (tile != 16 && tile != 32 && tile != 64))
        return false;
    const int columns = (width + tile - 1) / tile, rows = (height + tile - 1) / tile;
    const unsigned int count = (unsigned int)(columns * rows);
    const bool key = (tile_get32(update + 12) & 1) != 0;
    if (key) {
        if (copies || !tile_get16(update + 10))
            return false;
        // Require a complete, unique tile list before accepting a refresh.
        uint8_t seen[120 * 68] = {0};
        unsigned int total = 0;
        size_t at = 16;
        for (unsigned int p = 0; p < tile_get16(update + 10); ++p) {
            if (size - overhead - at < 12)
                return false;
            const size_t jpeg = tile_get32(update + at);
            const unsigned int tiles = tile_get16(update + at + 4);
            at += 12;
            if (2 * tiles > size - overhead - at || jpeg > size - overhead - at - 2 * tiles)
                return false;
            for (unsigned int i = 0; i < tiles; ++i) {
                const unsigned int index = tile_get16(update + at + 2 * i);
                if (index >= count || seen[index])
                    return false;
                seen[index] = 1;
                ++total;
            }
            at += 2 * tiles + jpeg;
        }
        if (total != count)
            return false;
    } else if (!have_reference || previous != t->motion_sequence || sequence != previous + 1u ||
               t->width != width || t->height != height) {
        return false;
    }
    for (unsigned int i = 0; i < copies; ++i) {
        const unsigned int index = tile_get16(data + TILE_MOTION_HEADER + 2 * i);
        const int x = (int)(index % (unsigned int)columns) * tile;
        const int y = (int)(index / (unsigned int)columns) * tile;
        const int w = x + tile <= width ? tile : width - x;
        const int h = y + tile <= height ? tile : height - y;
        if (index >= count || copies > count || x + dx < 0 || y + dy < 0 ||
            x + dx + w > width || y + dy + h > height)
            return false;
    }
    if (copies) {
        const size_t pitch = (size_t)width * height * 3 / 2;
        if (t->motion_reference_bytes < pitch) {
            uint8_t *buffer = (uint8_t *)realloc(t->motion_reference, pitch);
            if (!buffer)
                return false;
            t->motion_reference = buffer;
            t->motion_reference_bytes = pitch;
        }
        memcpy(t->motion_reference, t->frame, pitch);
        for (unsigned int i = 0; i < copies; ++i) {
            const unsigned int index = tile_get16(data + TILE_MOTION_HEADER + 2 * i);
            const int x = (int)(index % (unsigned int)columns) * tile;
            const int y = (int)(index / (unsigned int)columns) * tile;
            const int w = x + tile <= width ? tile : width - x;
            const int h = y + tile <= height ? tile : height - y;
            uint8_t *out = t->frame;
            const uint8_t *prior = t->motion_reference;
            for (int p = 0; p < 3; ++p) {
                const int scale = p ? 2 : 1, stride = width / scale;
                for (int row = 0; row < h / scale; ++row)
                    memcpy(out + (size_t)(y / scale + row) * stride + x / scale,
                           prior + (size_t)((y + dy) / scale + row) * stride + (x + dx) / scale,
                           (size_t)(w / scale));
                out += (size_t)stride * (height / scale);
                prior += (size_t)stride * (height / scale);
            }
            // Shifted block edges can be off the JPEG filter grid.
            tile_decoder_mark(t, x, y, w, h, 0, 0);
        }
    }
    if (!tile_decoder_update(t, update, size - overhead))
        return false;
    t->motion_sequence = sequence;
    t->have_motion_reference = true;
    return true;
}

#ifdef __cplusplus
}
#endif
