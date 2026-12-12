// Offline benchmark for whole-frame JPEG options and TVT1 tile updates.
// Reads raw 4:2:0 frames, encodes them as the TV sender would, decodes the
// result as the desktop would and reports sizes and timings. With --recon,
// writes the decoded frames as I420 for comparison with the source.

#define _GNU_SOURCE
#include "jpeg-encoder.h"
#include "tile-codec.h"
#include "tile-decoder.h"
#include "deblock.h"
#include "tile-experiment.h"
#ifdef TVSTREAM_WEBP_BENCH
#include "webp-atlas.h"
#endif
#ifdef TVSTREAM_JXL_BENCH
#include "jxl-atlas.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static int compare_ulong(const void *a, const void *b)
{
    const unsigned long x = *(const unsigned long *)a, y = *(const unsigned long *)b;
    return x < y ? -1 : x > y;
}

static void usage(void)
{
    fprintf(stderr,
        "usage: jpeg-bench [options] input\n"
        "  --size WxH (1920x1080)  --format i420|nv12 (i420)  --frames N  --repeat R\n"
        "  --mode full|tiles  --tables 0|1  --huffman std|cached|opt  --refresh N\n"
        "  --q Q --qc Q  (full frame, or tile base quality)\n"
        "  --tile N --refine-q Q --refine-qc Q --refine-after N --refine-per-frame N\n"
        "  --refresh-per-frame N --sad N --max N --parts N\n"
        "  --aq N --budget-bytes N --motion\n"
#ifdef TVSTREAM_WEBP_BENCH
        "  --webp-method 0..6 --webp-threads\n"
#endif
#ifdef TVSTREAM_JXL_BENCH
        "  --jxl-effort 1..9\n"
#endif
        "  --recon FILE  --sizes FILE  --deblock (apply deblock.h to --recon output)\n");
    exit(2);
}

int main(int argc, char **argv)
{
    int width = 1920, height = 1080, frames = 0, repeat = 1, nv12 = 0, tiles = 0;
    int tables = JENC_TABLES_ANNEX_K, huffman = JENC_HUFFMAN_STANDARD, refresh = 60;
    int quality = 50, chroma_quality = -1, deblock = 0;
    int motion_enabled = 0, budget = 0;
#ifdef TVSTREAM_WEBP_BENCH
    int webp_method = -1, webp_threads = 0;
#endif
#ifdef TVSTREAM_JXL_BENCH
    int jxl_effort = 0;
#endif
    const char *input = NULL, *recon_path = NULL, *sizes_path = NULL;
    struct tile_params params = tile_default_params();
    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];
        const char *v = i + 1 < argc ? argv[i + 1] : NULL;
#define OPT(name) (!strcmp(a, name) && v && ++i)
        if (OPT("--size")) { if (sscanf(v, "%dx%d", &width, &height) != 2) usage(); }
        else if (OPT("--format")) nv12 = !strcmp(v, "nv12");
        else if (OPT("--frames")) frames = atoi(v);
        else if (OPT("--repeat")) repeat = atoi(v);
        else if (OPT("--mode")) tiles = !strcmp(v, "tiles");
        else if (OPT("--tables")) tables = atoi(v);
        else if (OPT("--huffman")) huffman = !strcmp(v, "opt") ? JENC_HUFFMAN_OPTIMIZED : !strcmp(v, "cached") ? JENC_HUFFMAN_CACHED : JENC_HUFFMAN_STANDARD;
        else if (OPT("--refresh")) refresh = atoi(v);
        else if (OPT("--q")) quality = atoi(v);
        else if (OPT("--qc")) chroma_quality = atoi(v);
        else if (OPT("--tile")) params.tile = atoi(v);
        else if (OPT("--refine-q")) params.refine_quality = atoi(v);
        else if (OPT("--refine-qc")) params.refine_chroma_quality = atoi(v);
        else if (OPT("--refine-after")) params.refine_after = atoi(v);
        else if (OPT("--refine-per-frame")) params.refine_per_frame = atoi(v);
        else if (OPT("--refresh-per-frame")) params.refresh_per_frame = atoi(v);
        else if (OPT("--sad")) params.sad_threshold = atoi(v);
        else if (OPT("--max")) params.max_threshold = atoi(v);
        else if (OPT("--parts")) params.base_parts = atoi(v);
        else if (OPT("--aq")) params.protected_quality = atoi(v);
        else if (OPT("--budget-bytes")) budget = atoi(v);
        else if (!strcmp(a, "--motion")) motion_enabled = 1;
#ifdef TVSTREAM_WEBP_BENCH
        else if (OPT("--webp-method")) {
            webp_method = atoi(v);
            if (webp_method < 0 || webp_method > 6)
                usage();
        } else if (!strcmp(a, "--webp-threads")) webp_threads = 1;
#endif
#ifdef TVSTREAM_JXL_BENCH
        else if (OPT("--jxl-effort")) {
            jxl_effort = atoi(v);
            if (jxl_effort < 1 || jxl_effort > 9)
                usage();
        }
#endif
        else if (OPT("--recon")) recon_path = v;
        else if (OPT("--sizes")) sizes_path = v;
        else if (!strcmp(a, "--deblock")) deblock = 1;
        else if (a[0] != '-' && !input) input = a;
        else usage();
#undef OPT
    }
    if (!input || repeat < 1 || width <= 0 || height <= 0 || width % 2 || height % 2 ||
        budget < 0 || params.protected_quality < 0 || params.protected_quality > 30 ||
        (!tiles && (motion_enabled || budget || params.protected_quality)) ||
        (motion_enabled && deblock))
        usage();
#ifdef TVSTREAM_WEBP_BENCH
    if ((webp_method >= 0 && (!tiles || deblock || chroma_quality >= 0)) ||
        (webp_threads && webp_method < 0))
        usage();
#endif
#ifdef TVSTREAM_JXL_BENCH
    if (jxl_effort && (!tiles || deblock || chroma_quality >= 0 || quality < 1 || quality > 100
#ifdef TVSTREAM_WEBP_BENCH
                       || webp_method >= 0
#endif
                      ))
        usage();
#endif
    if (chroma_quality < 0)
        chroma_quality = quality;
    params.base_quality = quality;
    params.base_chroma_quality = chroma_quality;

    FILE *in = fopen(input, "rb");
    if (!in) {
        perror(input);
        return 1;
    }
    const size_t frame_bytes = (size_t)width * height * 3 / 2;
    fseek(in, 0, SEEK_END);
    const long file_bytes = ftell(in);
    fseek(in, 0, SEEK_SET);
    const int available = (int)(file_bytes / (long)frame_bytes);
    if (!frames || frames > available)
        frames = available;
    uint8_t *raw = malloc(frame_bytes), *frame = malloc(frame_bytes), *frame_out = malloc(frame_bytes);
    FILE *recon = recon_path ? fopen(recon_path, "wb") : NULL;
    FILE *sizes_out = sizes_path ? fopen(sizes_path, "w") : NULL;
    const int total = frames * repeat;
    unsigned long *sizes = calloc((size_t)total, sizeof(unsigned long));
    if (!raw || !frame || !sizes || (recon_path && !recon) || (sizes_path && !sizes_out))
        return 1;

    enum { workers = TILE_MAX_PARTS };
    struct jenc enc[workers][2];
    for (int w = 0; w < workers; ++w)
        for (int c = 0; c < 2; ++c)
            jenc_init(&enc[w][c], tables, huffman, (unsigned int)refresh);
    const unsigned char *jpeg[TILE_MAX_PARTS] = {0};
    unsigned long jpeg_size[TILE_MAX_PARTS] = {0};
    uint8_t *container = malloc(frame_bytes * 2);
    struct tile_encoder tiler;
    if (tiles && !tile_encoder_init(&tiler, width, height, params)) {
        fprintf(stderr, "bad tile parameters\n");
        return 2;
    }
    if (!container)
        return 1;
    struct tile_decoder dec;
    if (!tile_decoder_init(&dec))
        return 1;
    struct tile_motion motion = {0};
    if (motion_enabled) {
        motion.previous_raw = malloc(frame_bytes);
        motion.previous_decoded = malloc(frame_bytes);
        motion.selected = malloc((size_t)tiler.count);
        if (!motion.previous_raw || !motion.previous_decoded || !motion.selected)
            return 1;
    }
    if (tiles) {
        tiler.update_budget = (size_t)budget;
        tiler.base_tile_bytes = tiler.refine_tile_bytes = 512;
    }
#ifdef TVSTREAM_WEBP_BENCH
    WebPMemoryWriter webp[TILE_MAX_PARTS];
    uint8_t *webp_scratch = NULL;
    if (webp_method >= 0) {
        webp_scratch = malloc((size_t)tiler.columns * params.tile * tiler.rows * params.tile * 3 / 2);
        if (!webp_scratch)
            return 1;
    }
#endif

#ifdef TVSTREAM_JXL_BENCH
    struct jxl_atlas jxl[TILE_MAX_PARTS];
    uint8_t *jxl_rgb = NULL, *jxl_yuv = NULL;
    if (jxl_effort) {
        const size_t pixels = (size_t)tiler.columns * params.tile * tiler.rows * params.tile;
        jxl_rgb = malloc(pixels * 3);
        jxl_yuv = malloc(pixels * 3 / 2);
        if (!jxl_rgb || !jxl_yuv)
            return 1;
    }
#endif

    double cpu_ms = 0, critical_ms = 0, plan_ms = 0, worst_critical = 0;
    uint64_t changed = 0, refined = 0, refreshed = 0, parts_total = 0, empty = 0;
    unsigned long long total_bytes = 0, moved_tiles = 0;
    int n = 0;
    for (int f = 0; f < frames; ++f) {
        if (fread(raw, 1, frame_bytes, in) != frame_bytes)
            break;
        const size_t luma = (size_t)width * height;
        if (nv12) {
            memcpy(frame, raw, luma);
            uint8_t *u = frame + luma, *v = u + luma / 4;
            const uint8_t *uv = raw + luma;
            for (size_t i = 0; i < luma / 4; ++i) {
                u[i] = uv[2 * i];
                v[i] = uv[2 * i + 1];
            }
        } else {
            memcpy(frame, raw, frame_bytes);
        }
        const uint8_t *planes[3] = {frame, frame + luma, frame + luma + luma / 4};
        const int strides[3] = {width, width / 2, width / 2};
        for (int r = 0; r < repeat; ++r, ++n) {
            size_t bytes = 0;
            if (!tiles) {
                const double start = now_ms();
                jpeg[0] = jenc_encode(&enc[0][0], planes, strides, width, height, quality, chroma_quality, &jpeg_size[0]);
                const double took = now_ms() - start;
                cpu_ms += took;
                critical_ms += took;
                if (took > worst_critical)
                    worst_critical = took;
                bytes = jpeg_size[0];
                if (!tile_decoder_full(&dec, jpeg[0], jpeg_size[0])) {
                    fprintf(stderr, "decode failed at frame %d\n", n);
                    return 1;
                }
            } else {
                const double start = now_ms();
                if (motion_enabled)
                    motion_plan(&motion, &tiler, planes, strides, &dec);
                const int parts = motion_enabled
                    ? tile_plan_with_motion(&tiler, planes, strides, motion.selected)
                    : tile_plan(&tiler, planes, strides);
                const double planned = now_ms();
                plan_ms += planned - start;
                double longest = 0;
                size_t class_bytes[2] = {0}, class_tiles[2] = {0};
                for (int k = 0; k < parts; ++k) {
                    const struct tile_part *part = &tiler.parts[k];
                    const uint8_t *atlas[3] = {part->planes[0], part->planes[1], part->planes[2]};
                    const double t0 = now_ms();
#ifdef TVSTREAM_WEBP_BENCH
                    if (webp_method >= 0) {
                        if (!webp_encode_atlas(part, params.tile, webp_method, webp_threads, &webp[k])) {
                            fprintf(stderr, "WebP encode failed at frame %d part %d\n", n, k);
                            return 1;
                        }
                        jpeg_size[k] = webp[k].size;
                    } else
#endif
#ifdef TVSTREAM_JXL_BENCH
                    if (jxl_effort) {
                        jxl[k] = (struct jxl_atlas){0};
                        if (!jxl_encode_atlas(part, params.tile, jxl_effort, jxl_rgb, &jxl[k])) {
                            fprintf(stderr, "JPEG XL encode failed at frame %d part %d\n", n, k);
                            return 1;
                        }
                        jpeg_size[k] = jxl[k].size;
                    } else
#endif
                    {
                        jpeg[k] = jenc_encode(&enc[k][part->class_id], atlas, part->strides, part->columns * params.tile,
                                              part->rows * params.tile, part->quality, part->chroma_quality, &jpeg_size[k]);
                        if (!jpeg[k])
                            return 1;
                    }
                    class_bytes[part->class_id] += jpeg_size[k] + TILE_PART_HEADER_BYTES + 2 * (size_t)part->count;
                    class_tiles[part->class_id] += (size_t)part->count;
                    const double took = now_ms() - t0;
                    cpu_ms += took;
                    if (took > longest)
                        longest = took;
                }
                critical_ms += (planned - start) + longest;
                if ((planned - start) + longest > worst_critical)
                    worst_critical = (planned - start) + longest;
                changed += (uint64_t)tiler.changed;
                refined += (uint64_t)tiler.refined;
                refreshed += (uint64_t)tiler.refreshed;
                parts_total += (uint64_t)parts;
                if (budget) {
                    if (class_tiles[TILE_CLASS_BASE])
                        tiler.base_tile_bytes = (tiler.base_tile_bytes + class_bytes[TILE_CLASS_BASE] /
                                                 class_tiles[TILE_CLASS_BASE]) / 2;
                    if (class_tiles[TILE_CLASS_REFINE])
                        tiler.refine_tile_bytes = (tiler.refine_tile_bytes + class_bytes[TILE_CLASS_REFINE] /
                                                   class_tiles[TILE_CLASS_REFINE]) / 2;
                }
                const int copied = motion_enabled ? motion_apply(&motion, &tiler, &dec) : 0;
                moved_tiles += (unsigned int)copied;
                if (parts) {
#ifdef TVSTREAM_WEBP_BENCH
                    if (webp_method >= 0) {
                        bytes = tile_container_bytes(&tiler, jpeg_size);
                        if (!tile_decoder_resize(&dec, width, height))
                            return 1;
                        for (int k = 0; k < parts; ++k) {
                            if (!webp_decode_atlas(&tiler, &dec, &tiler.parts[k], &webp[k], webp_scratch)) {
                                fprintf(stderr, "WebP decode failed at frame %d part %d\n", n, k);
                                return 1;
                            }
                            WebPMemoryWriterClear(&webp[k]);
                        }
                        dec.have_frame = true;
                    } else
#endif
#ifdef TVSTREAM_JXL_BENCH
                    if (jxl_effort) {
                        bytes = tile_container_bytes(&tiler, jpeg_size);
                        if (!tile_decoder_resize(&dec, width, height))
                            return 1;
                        for (int k = 0; k < parts; ++k) {
                            if (!jxl_decode_atlas(&tiler, &dec, &tiler.parts[k], &jxl[k], jxl_rgb, jxl_yuv)) {
                                fprintf(stderr, "JPEG XL decode failed at frame %d part %d\n", n, k);
                                return 1;
                            }
                            free(jxl[k].bytes);
                        }
                        dec.have_frame = true;
                    } else
#endif
                    {
                        bytes = tile_container_bytes(&tiler, jpeg_size);
                        uint8_t *packet = container;
                        if (bytes > frame_bytes * 2)
                            packet = malloc(bytes);
                        if (!packet)
                            return 1;
                        tile_write_container(&tiler, jpeg, jpeg_size, packet);
                        const bool decoded = tile_decoder_update(&dec, packet, bytes);
                        if (packet != container)
                            free(packet);
                        if (!decoded) {
                            fprintf(stderr, "tile decode failed at frame %d\n", n);
                            return 1;
                        }
                    }
                } else if (!copied) {
                    ++empty;
                }
                if (copied)
                    bytes += motion_record_bytes + 2 * (size_t)copied;
            }
            sizes[n] = bytes;
            total_bytes += bytes;
            if (sizes_out)
                fprintf(sizes_out, "%d %zu %d %d %d\n", n, bytes, tiles ? tiler.changed : 0,
                        tiles ? tiler.refined : 0, tiles ? tiler.part_count : 1);
            if (recon) {
                // The client deblocks a copy at display time; do the same.
                const uint8_t *out = dec.frame;
                if (deblock) {
                    memcpy(frame_out, dec.frame, frame_bytes);
                    deblock_i420(frame_out, width, height, dec.luma_steps, dec.chroma_steps);
                    out = frame_out;
                }
                if (fwrite(out, 1, frame_bytes, recon) != frame_bytes)
                    return 1;
            }
        }
    }
    if (!n)
        return 1;
    qsort(sizes, (size_t)n, sizeof(*sizes), compare_ulong);
    unsigned int optimized = 0;
    for (int w = 0; w < workers; ++w)
        for (int c = 0; c < 2; ++c)
            optimized += enc[w][c].optimized_encodes;
    printf("frames=%d mean_bytes=%.0f p50=%lu p95=%lu max=%lu mbps60=%.2f cpu_ms=%.2f critical_ms=%.2f "
           "worst_ms=%.2f plan_ms=%.2f optimized_encodes=%u",
           n, (double)total_bytes / n, sizes[n / 2], sizes[(n * 95) / 100 < n ? (n * 95) / 100 : n - 1], sizes[n - 1],
           total_bytes * 8.0 * 60 / n / 1e6, cpu_ms / n, critical_ms / n, worst_critical, plan_ms / n, optimized);
    if (tiles)
        printf(" changed=%.1f refined=%.1f refreshed=%.1f parts=%.2f empty=%llu",
               (double)changed / n, (double)refined / n, (double)refreshed / n, (double)parts_total / n,
               (unsigned long long)empty);
    if (motion_enabled)
        printf(" motion_tiles=%.1f", (double)moved_tiles / n);
    printf("\n");
    free(motion.previous_raw);
    free(motion.previous_decoded);
    free(motion.selected);
    free(container);
#ifdef TVSTREAM_WEBP_BENCH
    free(webp_scratch);
#endif
#ifdef TVSTREAM_JXL_BENCH
    free(jxl_rgb);
    free(jxl_yuv);
#endif
    free(raw);
    free(frame);
    free(frame_out);
    free(sizes);
    fclose(in);
    tile_decoder_destroy(&dec);
    for (int w = 0; w < workers; ++w)
        for (int c = 0; c < 2; ++c)
            jenc_destroy(&enc[w][c]);
    if (tiles)
        tile_encoder_destroy(&tiler);
    if (recon)
        fclose(recon);
    if (sizes_out)
        fclose(sizes_out);
    return 0;
}
