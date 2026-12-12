#define _POSIX_C_SOURCE 200809L
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include <jpeglib.h>
#include <turbojpeg.h>

enum { WIDTH = 1920, HEIGHT = 1080, Y_BYTES = WIDTH * HEIGHT,
       FRAME_BYTES = Y_BYTES * 3 / 2 };

static uint64_t now_ns(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000000 + now.tv_nsec;
}

static void configure(struct jpeg_compress_struct *c)
{
    c->image_width = WIDTH;
    c->image_height = HEIGHT;
    c->input_components = 3;
    c->in_color_space = JCS_YCbCr;
    jpeg_set_defaults(c);
    c->raw_data_in = TRUE;
    c->comp_info[0].h_samp_factor = 2;
    c->comp_info[0].v_samp_factor = 2;
    c->comp_info[1].h_samp_factor = c->comp_info[1].v_samp_factor = 1;
    c->comp_info[2].h_samp_factor = c->comp_info[2].v_samp_factor = 1;
}

static void raw_rows(struct jpeg_compress_struct *c, uint8_t *pixels)
{
    while (c->next_scanline < HEIGHT) {
        JSAMPROW y[16], u[8], v[8];
        JSAMPARRAY rows[] = { y, u, v };
        for (unsigned i = 0; i < 16; ++i) {
            unsigned line = c->next_scanline + i;
            y[i] = pixels + (line < HEIGHT ? line : HEIGHT - 1) * WIDTH;
        }
        for (unsigned i = 0; i < 8; ++i) {
            unsigned line = c->next_scanline / 2 + i;
            if (line >= HEIGHT / 2)
                line = HEIGHT / 2 - 1;
            u[i] = pixels + Y_BYTES + line * (WIDTH / 2);
            v[i] = u[i] + Y_BYTES / 4;
        }
        jpeg_write_raw_data(c, rows, 16);
    }
}

static int compare_time(const void *left, const void *right)
{
    const uint64_t a = *(const uint64_t *)left, b = *(const uint64_t *)right;
    return (a > b) - (a < b);
}

int main(int argc, char **argv)
{
    if (argc != 8)
        return 2;
    const int fast = atoi(argv[2]), optimize = atoi(argv[3]);
    const int luma = atoi(argv[4]), chroma = atoi(argv[5]);
    const int repeats = atoi(argv[6]);
    FILE *input = fopen(argv[1], "rb");
    FILE *output = fopen(argv[7], "wb");
    uint8_t *pixels = malloc(FRAME_BYTES);
    if (!input || !output || !pixels || repeats < 1)
        return 1;

    struct jpeg_compress_struct c;
    struct jpeg_error_mgr error;
    c.err = jpeg_std_error(&error);
    jpeg_create_compress(&c);
    configure(&c);
    unsigned long capacity = tjBufSize(WIDTH, HEIGHT, TJSAMP_420);
    unsigned char *buf = malloc(capacity);
    tjhandle turbo = fast == 2 ? tjInitCompress() : NULL;
    if (!buf || (fast == 2 && !turbo))
        return 1;

    if (fseek(input, 0, SEEK_END) != 0)
        return 1;
    const long input_size = ftell(input);
    if (input_size <= 0 || input_size % FRAME_BYTES)
        return 1;
    const size_t sample_count = (size_t)(input_size / FRAME_BYTES) * (repeats > 1 ? repeats - 1 : 1);
    uint64_t *times = calloc(sample_count, sizeof(*times));
    if (!times)
        return 1;

    uint64_t sum = 0, worst = 0, total = 0;
    unsigned long peak = 0;
    unsigned count = 0;
    for (int r = 0; r < repeats; ++r) {
        rewind(input);
        while (fread(pixels, 1, FRAME_BYTES, input) == FRAME_BYTES) {
            unsigned long size = capacity;
            const uint64_t start = now_ns();
            if (turbo) {
                const unsigned char *planes[] = { pixels, pixels + Y_BYTES, pixels + Y_BYTES * 5 / 4 };
                if (tjCompressFromYUVPlanes(turbo, planes, WIDTH, NULL, HEIGHT, TJSAMP_420,
                    &buf, &size, luma, TJFLAG_FASTDCT | TJFLAG_NOREALLOC))
                    return 1;
            } else {
                c.dct_method = fast ? JDCT_IFAST : JDCT_ISLOW;
                c.optimize_coding = optimize;
                c.q_scale_factor[0] = jpeg_quality_scaling(luma);
                c.q_scale_factor[1] = jpeg_quality_scaling(chroma);
                jpeg_default_qtables(&c, TRUE);
                jpeg_mem_dest(&c, &buf, &size);
                jpeg_start_compress(&c, TRUE);
                raw_rows(&c, pixels);
                jpeg_finish_compress(&c);
            }
            const uint64_t elapsed = now_ns() - start;
            if (r > 0 || repeats == 1) {
                sum += elapsed;
                if (elapsed > worst) worst = elapsed;
                if (count >= sample_count)
                    return 1;
                times[count++] = elapsed;
            }
            if (!r) {
                if (fwrite(buf, 1, size, output) != size)
                    return 1;
                total += size;
                if (size > peak) peak = size;
            }
        }
        if (ferror(input))
            return 1;
    }
    if (!count || !total)
        return 1;
    qsort(times, count, sizeof(*times), compare_time);
    printf("JPEG ABI=%d mean_ms=%.3f p95_ms=%.3f max_ms=%.3f total_bytes=%llu peak_bytes=%lu\n",
           JPEG_LIB_VERSION, sum / (1e6 * count), times[((size_t)count * 95 + 99) / 100 - 1] / 1e6,
           worst / 1e6, (unsigned long long)total, peak);
    free(times);
    if (turbo) tjDestroy(turbo);
    free(buf);
    jpeg_destroy_compress(&c);
    fclose(input);
    return fclose(output) != 0;
}
