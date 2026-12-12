#include <jpeglib.h>
#include <jpegint.h>

static uint64_t now_us(void);

enum { gather_sample_stride = 17 };

struct huffman_profile {
    boolean (*gather)(j_compress_ptr, JBLOCKROW *);
    void (*finish_gather)(j_compress_ptr);
    uint64_t setup_us, input_us, gather_us, tables_us, finish_us, mcus, gather_samples;
};

static boolean profile_gather(j_compress_ptr c, JBLOCKROW *blocks)
{
    struct huffman_profile *profile = c->client_data;
    if (++profile->mcus % gather_sample_stride != 0)
        return profile->gather(c, blocks);
    uint64_t start = now_us();
    boolean result = profile->gather(c, blocks);
    profile->gather_us += now_us() - start;
    ++profile->gather_samples;
    return result;
}

static void profile_tables(j_compress_ptr c)
{
    struct huffman_profile *profile = c->client_data;
    uint64_t start = now_us();
    profile->finish_gather(c);
    profile->tables_us += now_us() - start;
}

static void init_optimized(struct jpeg_compress_struct *c, struct jpeg_error_mgr *error,
                           int width, int height, int quality)
{
    c->err = jpeg_std_error(error);
    jpeg_create_compress(c);
    c->image_width = width;
    c->image_height = height;
    c->input_components = 3;
    c->in_color_space = JCS_YCbCr;
    jpeg_set_defaults(c);
    jpeg_set_quality(c, quality, TRUE);
    c->raw_data_in = TRUE;
    c->optimize_coding = TRUE;
    c->dct_method = JDCT_IFAST;
}

static void compress_optimized(struct jpeg_compress_struct *c, const unsigned char **planes,
                               unsigned char **output, unsigned long *size,
                               struct huffman_profile *profile)
{
    const uint64_t start = profile ? now_us() : 0;
    jpeg_mem_dest(c, output, size);
    jpeg_start_compress(c, TRUE);
    const uint64_t setup_done = profile ? now_us() : 0;
    if (profile) {
        profile->setup_us = setup_done - start;
        profile->gather = c->entropy->encode_mcu;
        profile->finish_gather = c->entropy->finish_pass;
        c->client_data = profile;
        c->entropy->encode_mcu = profile_gather;
        c->entropy->finish_pass = profile_tables;
    }
    unsigned int width = c->image_width, height = c->image_height;
    while (c->next_scanline < height) {
        JSAMPROW y[16], cb[8], cr[8];
        JSAMPARRAY rows[] = {y, cb, cr};
        for (unsigned int i = 0; i < 16; ++i) {
            unsigned int row = c->next_scanline + i;
            y[i] = (JSAMPROW)planes[0] + (row < height ? row : height - 1) * width;
        }
        for (unsigned int i = 0; i < 8; ++i) {
            unsigned int row = c->next_scanline / 2 + i;
            if (row >= height / 2)
                row = height / 2 - 1;
            cb[i] = (JSAMPROW)planes[1] + row * (width / 2);
            cr[i] = (JSAMPROW)planes[2] + row * (width / 2);
        }
        jpeg_write_raw_data(c, rows, 16);
    }
    const uint64_t input_done = profile ? now_us() : 0;
    jpeg_finish_compress(c);
    if (profile) {
        profile->input_us = input_done - setup_done;
        profile->finish_us = now_us() - input_done;
        c->client_data = NULL;
    }
}
