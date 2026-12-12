#pragma once

// Baseline JPEG encoder for raw 4:2:0 planes with selectable quantization
// tables and cached per-stream Huffman tables. Every output is a complete
// baseline JPEG that carries its own DQT and DHT segments, so any decoder
// can read it.

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <jpeglib.h>

enum jenc_tables {
    JENC_TABLES_ANNEX_K,  // ITU T.81 Annex K, as used by libjpeg and TurboJPEG
    JENC_TABLES_ROBIDOUX, // N. Robidoux's table, the default in mozjpeg
    JENC_TABLE_COUNT,
};

enum jenc_huffman {
    JENC_HUFFMAN_STANDARD,  // Annex K Huffman tables
    JENC_HUFFMAN_CACHED,    // optimal tables from a recent frame, completed for every symbol
    JENC_HUFFMAN_OPTIMIZED, // two-pass optimal tables on every frame
};

static const unsigned int jenc_luma_tables[JENC_TABLE_COUNT][64] = {
    {
        16, 11, 10, 16, 24, 40, 51, 61,
        12, 12, 14, 19, 26, 58, 60, 55,
        14, 13, 16, 24, 40, 57, 69, 56,
        14, 17, 22, 29, 51, 87, 80, 62,
        18, 22, 37, 56, 68, 109, 103, 77,
        24, 35, 55, 64, 81, 104, 113, 92,
        49, 64, 78, 87, 103, 121, 120, 101,
        72, 92, 95, 98, 112, 100, 103, 99,
    },
    {
        16, 16, 16, 18, 25, 37, 56, 85,
        16, 17, 20, 27, 34, 40, 53, 75,
        16, 20, 24, 31, 43, 62, 91, 135,
        18, 27, 31, 40, 53, 74, 106, 156,
        25, 34, 43, 53, 69, 94, 131, 189,
        37, 40, 62, 74, 94, 124, 169, 238,
        56, 53, 91, 106, 131, 169, 226, 311,
        85, 75, 135, 156, 189, 238, 311, 418,
    },
};

static const unsigned int jenc_chroma_tables[JENC_TABLE_COUNT][64] = {
    {
        17, 18, 24, 47, 99, 99, 99, 99,
        18, 21, 26, 66, 99, 99, 99, 99,
        24, 26, 56, 99, 99, 99, 99, 99,
        47, 66, 99, 99, 99, 99, 99, 99,
        99, 99, 99, 99, 99, 99, 99, 99,
        99, 99, 99, 99, 99, 99, 99, 99,
        99, 99, 99, 99, 99, 99, 99, 99,
        99, 99, 99, 99, 99, 99, 99, 99,
    },
    {
        16, 16, 16, 18, 25, 37, 56, 85,
        16, 17, 20, 27, 34, 40, 53, 75,
        16, 20, 24, 31, 43, 62, 91, 135,
        18, 27, 31, 40, 53, 74, 106, 156,
        25, 34, 43, 53, 69, 94, 131, 189,
        37, 40, 62, 74, 94, 124, 169, 238,
        56, 53, 91, 106, 131, 169, 226, 311,
        85, 75, 135, 156, 189, 238, 311, 418,
    },
};

struct jenc {
    struct jpeg_compress_struct c;
    struct jpeg_error_mgr error;
    int tables, huffman;
    unsigned int refresh_interval, since_refresh;
    int quality, chroma_quality, cache_quality;
    bool have_cache;
    JHUFF_TBL dc[2], ac[2];
    unsigned int optimized_encodes, encodes;
    unsigned char *buffer;
    unsigned long capacity;
};

// Build a length-limited Huffman table from symbol frequencies, following
// ITU T.81 section K.2 as implemented by the IJG library.
static void jenc_huffman_from_frequencies(JHUFF_TBL *table, const long *input)
{
    enum { max_length = 32 };
    uint8_t bits[max_length + 1] = {0};
    int code_size[257] = {0}, others[257];
    long frequency[257];
    memcpy(frequency, input, 256 * sizeof(long));
    frequency[256] = 1; // reserve the all-ones code point
    for (int i = 0; i < 257; ++i)
        others[i] = -1;
    for (;;) {
        int c1 = -1, c2 = -1;
        long v = 1000000000L;
        for (int i = 0; i <= 256; ++i)
            if (frequency[i] && frequency[i] <= v) {
                v = frequency[i];
                c1 = i;
            }
        v = 1000000000L;
        for (int i = 0; i <= 256; ++i)
            if (frequency[i] && frequency[i] <= v && i != c1) {
                v = frequency[i];
                c2 = i;
            }
        if (c2 < 0)
            break;
        frequency[c1] += frequency[c2];
        frequency[c2] = 0;
        ++code_size[c1];
        while (others[c1] >= 0) {
            c1 = others[c1];
            ++code_size[c1];
        }
        others[c1] = c2;
        ++code_size[c2];
        while (others[c2] >= 0) {
            c2 = others[c2];
            ++code_size[c2];
        }
    }
    for (int i = 0; i <= 256; ++i)
        if (code_size[i])
            ++bits[code_size[i]];
    int i;
    for (i = max_length; i > 16; --i) {
        while (bits[i] > 0) {
            int j = i - 2;
            while (bits[j] == 0)
                --j;
            bits[i] -= 2;
            ++bits[i - 1];
            bits[j + 1] += 2;
            --bits[j];
        }
    }
    while (bits[i] == 0)
        --i;
    --bits[i];
    memset(table->bits, 0, sizeof(table->bits));
    memcpy(table->bits, bits, 17);
    int p = 0;
    for (int length = 1; length <= max_length; ++length)
        for (int symbol = 0; symbol <= 255; ++symbol)
            if (code_size[symbol] == length)
                table->huffval[p++] = (UINT8)symbol;
    table->sent_table = FALSE;
}

// Keep the code lengths of an optimal table but give every symbol that a
// baseline 8-bit encoder can emit a code, so later frames can reuse it.
static void jenc_complete_table(JHUFF_TBL *out, const JHUFF_TBL *optimal, bool ac)
{
    long frequency[256] = {0};
    int p = 0;
    for (int length = 1; length <= 16; ++length)
        for (int n = 0; n < optimal->bits[length]; ++n)
            frequency[optimal->huffval[p++]] = 1L << (20 - length);
    if (ac) {
        if (!frequency[0x00]) frequency[0x00] = 1;
        if (!frequency[0xf0]) frequency[0xf0] = 1;
        for (int run = 0; run < 16; ++run)
            for (int size = 1; size <= 10; ++size)
                if (!frequency[run << 4 | size])
                    frequency[run << 4 | size] = 1;
    } else {
        for (int size = 0; size <= 11; ++size)
            if (!frequency[size])
                frequency[size] = 1;
    }
    jenc_huffman_from_frequencies(out, frequency);
}

static void jenc_init(struct jenc *e, int tables, int huffman, unsigned int refresh_interval)
{
    memset(e, 0, sizeof(*e));
    e->c.err = jpeg_std_error(&e->error);
    jpeg_create_compress(&e->c);
    e->c.image_width = 16;
    e->c.image_height = 16;
    e->c.input_components = 3;
    e->c.in_color_space = JCS_YCbCr;
    jpeg_set_defaults(&e->c);
    e->c.raw_data_in = TRUE;
    e->c.dct_method = JDCT_IFAST;
    e->tables = tables >= 0 && tables < JENC_TABLE_COUNT ? tables : JENC_TABLES_ANNEX_K;
    e->huffman = huffman;
    e->refresh_interval = refresh_interval ? refresh_interval : 60;
    e->quality = e->chroma_quality = e->cache_quality = -1;
}

static void jenc_destroy(struct jenc *e)
{
    jpeg_destroy_compress(&e->c);
    free(e->buffer);
    e->buffer = NULL;
}

static void jenc_set_quality(struct jenc *e, int quality, int chroma_quality)
{
    if (quality == e->quality && chroma_quality == e->chroma_quality)
        return;
    jpeg_add_quant_table(&e->c, 0, jenc_luma_tables[e->tables], jpeg_quality_scaling(quality), TRUE);
    jpeg_add_quant_table(&e->c, 1, jenc_chroma_tables[e->tables], jpeg_quality_scaling(chroma_quality), TRUE);
    e->quality = quality;
    e->chroma_quality = chroma_quality;
}

// Encode width x height pixels of 4:2:0 planes. Rows past the bottom edge
// repeat the last row. Width must be even. Returns the JPEG, which stays
// valid until the next call on the same encoder.
static const unsigned char *jenc_encode(struct jenc *e, const uint8_t *const planes[3], const int strides[3],
                                        int width, int height, int quality, int chroma_quality,
                                        unsigned long *size)
{
    // Worst case for 4:2:0 baseline, as in tjBufSize, plus headers.
    const unsigned long bound = (unsigned long)(((width + 15) & ~15) * ((height + 15) & ~15)) * 3 + 2048;
    if (e->capacity < bound) {
        free(e->buffer);
        e->buffer = (unsigned char *)malloc(bound);
        e->capacity = e->buffer ? bound : 0;
        if (!e->buffer) {
            *size = 0;
            return NULL;
        }
    }
    unsigned char *output = e->buffer;
    unsigned long written = e->capacity;
    struct jpeg_compress_struct *c = &e->c;
    jenc_set_quality(e, quality, chroma_quality);
    c->image_width = (JDIMENSION)width;
    c->image_height = (JDIMENSION)height;
    bool optimize = e->huffman == JENC_HUFFMAN_OPTIMIZED;
    if (e->huffman == JENC_HUFFMAN_CACHED) {
        const int drift = quality > e->cache_quality ? quality - e->cache_quality : e->cache_quality - quality;
        optimize = !e->have_cache || e->since_refresh >= e->refresh_interval || drift > 8;
        if (!optimize) {
            for (int i = 0; i < 2; ++i) {
                *c->dc_huff_tbl_ptrs[i] = e->dc[i];
                *c->ac_huff_tbl_ptrs[i] = e->ac[i];
            }
            ++e->since_refresh;
        }
    }
    c->optimize_coding = optimize ? TRUE : FALSE;
    jpeg_mem_dest(c, &output, &written);
    jpeg_start_compress(c, TRUE);
    const int chroma_height = (height + 1) / 2;
    while (c->next_scanline < c->image_height) {
        JSAMPROW y[16], cb[8], cr[8];
        JSAMPARRAY rows[] = {y, cb, cr};
        for (int i = 0; i < 16; ++i) {
            int row = (int)c->next_scanline + i;
            if (row >= height)
                row = height - 1;
            y[i] = (JSAMPROW)planes[0] + (size_t)row * strides[0];
        }
        for (int i = 0; i < 8; ++i) {
            int row = (int)c->next_scanline / 2 + i;
            if (row >= chroma_height)
                row = chroma_height - 1;
            cb[i] = (JSAMPROW)planes[1] + (size_t)row * strides[1];
            cr[i] = (JSAMPROW)planes[2] + (size_t)row * strides[2];
        }
        jpeg_write_raw_data(c, rows, 16);
    }
    jpeg_finish_compress(c);
    ++e->encodes;
    if (optimize) {
        ++e->optimized_encodes;
        if (e->huffman == JENC_HUFFMAN_CACHED) {
            for (int i = 0; i < 2; ++i) {
                jenc_complete_table(&e->dc[i], c->dc_huff_tbl_ptrs[i], false);
                jenc_complete_table(&e->ac[i], c->ac_huff_tbl_ptrs[i], true);
            }
            e->have_cache = true;
            e->cache_quality = quality;
            // Statistics from a small image are noisy: relearn soon.
            e->since_refresh = width * height < 256 * 256 && e->refresh_interval > 8 ? e->refresh_interval - 8 : 0;
        }
    }
    if (output != e->buffer) {
        // libjpeg grew the buffer; adopt it.
        free(e->buffer);
        e->buffer = output;
        e->capacity = written;
    }
    *size = written;
    return output;
}
