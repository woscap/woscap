#define _POSIX_C_SOURCE 200809L
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef TTR_ZSTD
#include <zstd.h>
#endif

enum {
    WIDTH = 1920, HEIGHT = 1080, TILE = 64,
    COLUMNS = (WIDTH + TILE - 1) / TILE, ROWS = (HEIGHT + TILE - 1) / TILE,
    TILES = COLUMNS * ROWS, REFRESH = 30, MOTION_RADIUS = 16,
    FRAME_BYTES = WIDTH * HEIGHT * 3 / 2,
    TILE_BYTES = TILE * TILE * 3 / 2,
    MAX_TILE_PAYLOAD = TILE_BYTES * 3 + TILE_BYTES / 64,
    MAX_FRAME_PAYLOAD = TILES * (3 + MAX_TILE_PAYLOAD),
    DCT_SCALE = 128,
};
enum Mode { COPY, RESIDUAL, INTRA, MOTION, MODE_COUNT };
enum Policy { TEMPORAL, COPY_INTRA, INTRA_ONLY, SEARCH_MOTION, FAST_MOTION };
struct Motion { int x, y; };

enum Phase {
    COPY_TRIAL, MOTION_SEARCH, RESIDUAL_TRIAL, INTRA_TRIAL, TILE_OUTPUT,
    FRAME_PACK, ZSTD_PACK, FORWARD_SAMPLE, RECONSTRUCT_SAMPLE,
    FORWARD_CLOCK, RECONSTRUCT_CLOCK, PHASE_COUNT
};
enum { PROFILE_BLOCK_PERIOD = 16 };
struct Profile {
    uint64_t ns[PHASE_COUNT];
    size_t stopped[MODE_COUNT], skipped_blocks[MODE_COUNT];
};

static uint64_t profile_start(const struct Profile *profile)
{
    if (!profile)
        return 0;
    struct timespec time;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &time);
    return (uint64_t)time.tv_sec * 1000000000 + time.tv_nsec;
}

static void profile_end(struct Profile *profile, enum Phase phase, uint64_t start)
{
    if (profile)
        profile->ns[phase] += profile_start(profile) - start;
}

static uint64_t sample_start(struct Profile *profile, enum Phase clock_phase)
{
    if (!profile)
        return 0;
    /* Pair each short measurement with the cost of an empty clock interval. */
    uint64_t before = profile_start(profile);
    uint64_t start = profile_start(profile);
    profile->ns[clock_phase] += start - before;
    return start;
}

/* Orthonormal DCT-II basis, rounded to multiples of 1/128. */
static const int basis[8][8] = {
    {45,45,45,45,45,45,45,45},
    {63,53,36,12,-12,-36,-53,-63},
    {59,24,-24,-59,-59,-24,24,59},
    {53,-12,-63,-36,36,63,12,-53},
    {45,-45,-45,45,45,-45,-45,45},
    {36,-63,12,53,-53,-12,63,-36},
    {24,-59,59,-24,-24,59,-59,24},
    {12,-36,53,-63,63,-53,36,-12},
};

static int rounded_div(int value, int divisor)
{
    return value >= 0 ? (value + divisor / 2) / divisor :
                        -((-value + divisor / 2) / divisor);
}

static int quantize_forward(int value, uint32_t divisor, uint32_t reciprocal)
{
    uint32_t magnitude = value < 0 ? 0u - (uint32_t)value : (uint32_t)value;
    uint32_t rounded = magnitude + divisor / 2;
    uint32_t quotient = (uint32_t)((uint64_t)rounded * reciprocal >> 32);
    /* A reciprocal rounded down to Q32 can underestimate by at most one. */
    quotient += rounded - quotient * divisor >= divisor;
    return value < 0 ? -(int)quotient : (int)quotient;
}

static void transform(const int input[64], int output[64], int divisor, int inverse,
                      uint32_t reciprocal)
{
    int intermediate[64];
    for (int y = 0; y < 8; ++y)
        for (int u = 0; u < 8; ++u) {
            int sum = 0;
            for (int x = 0; x < 8; ++x)
                sum += input[y * 8 + x] * (inverse ? basis[x][u] : basis[u][x]);
            intermediate[y * 8 + u] = sum;
        }
    for (int v = 0; v < 8; ++v)
        for (int u = 0; u < 8; ++u) {
            int sum = 0;
            for (int y = 0; y < 8; ++y)
                sum += intermediate[y * 8 + u] * (inverse ? basis[y][v] : basis[v][y]);
            output[v * 8 + u] = inverse ? rounded_div(sum, divisor) :
                                         quantize_forward(sum, (uint32_t)divisor, reciprocal);
        }
}

struct Blocks {
    int tile_x, tile_y, plane, width, height, x, y;
};

static int next_block(struct Blocks *b, int *offset, int *step)
{
    if (b->plane == 3)
        return 0;
    *step = b->plane ? 2 : 1;
    if (b->plane)
        *offset = WIDTH * HEIGHT + (b->tile_y / 2 + b->y) * WIDTH +
                  b->tile_x + b->x * 2 + b->plane - 1;
    else
        *offset = (b->tile_y + b->y) * WIDTH + b->tile_x + b->x;

    b->x += 8;
    if (b->x == (b->plane ? b->width / 2 : b->width)) {
        b->x = 0;
        b->y += 8;
        if (b->y >= (b->plane ? b->height / 2 : b->height)) {
            b->y = 0;
            ++b->plane;
        }
    }
    return 1;
}

/* The last 1080p chroma block has four real rows and four repeated rows. */
static int block_rows(const struct Blocks *b)
{
    int remaining = (b->plane ? b->height / 2 : b->height) - b->y;
    return remaining < 8 ? remaining : 8;
}

static struct Blocks tile_blocks(int tile)
{
    int x = tile % COLUMNS * TILE;
    int y = tile / COLUMNS * TILE;
    return (struct Blocks){x, y, 0, TILE, HEIGHT - y < TILE ? HEIGHT - y : TILE, 0, 0};
}

static int valid_motion(struct Blocks tile, struct Motion motion)
{
    return abs(motion.x) <= MOTION_RADIUS && abs(motion.y) <= MOTION_RADIUS &&
           motion.x % 2 == 0 && motion.y % 2 == 0 &&
           tile.tile_x + motion.x >= 0 && tile.tile_x + motion.x + tile.width <= WIDTH &&
           tile.tile_y + motion.y >= 0 && tile.tile_y + motion.y + tile.height <= HEIGHT;
}

static int motion_offset(struct Motion motion, int chroma)
{
    return motion.x + (chroma ? motion.y / 2 : motion.y) * WIDTH;
}

static unsigned sampled_sad(struct Blocks tile, const uint8_t *source,
                            const uint8_t *reference, struct Motion motion)
{
    int origin = tile.tile_y * WIDTH + tile.tile_x;
    const uint8_t *a = source + origin;
    const uint8_t *b = reference + (origin + motion_offset(motion, 0));
    unsigned sad = 0;
    for (int y = 4; y < tile.height; y += 8)
        for (int x = 4; x < tile.width; x += 8)
            sad += (unsigned)abs(a[y * WIDTH + x] - b[y * WIDTH + x]);
    return sad;
}

static struct Motion search_motion(struct Blocks tile, const uint8_t *source,
                                   const uint8_t *reference, struct Profile *profile)
{
    uint64_t start = profile_start(profile);
    struct Motion best = {0, 0};
    unsigned best_sad = sampled_sad(tile, source, reference, best);
    for (int step = 8; step >= 2; step /= 2) {
        struct Motion center = best;
        for (int dy = -2 * step; dy <= 2 * step; dy += step)
            for (int dx = -2 * step; dx <= 2 * step; dx += step) {
                struct Motion candidate = {center.x + dx, center.y + dy};
                if (!valid_motion(tile, candidate))
                    continue;
                unsigned sad = sampled_sad(tile, source, reference, candidate);
                if (sad < best_sad) {
                    best = candidate;
                    best_sad = sad;
                }
            }
    }
    profile_end(profile, MOTION_SEARCH, start);
    return best;
}

static unsigned reconstruct(const int coeff[64], int quant, int nonzero,
                            const uint8_t *ref, const uint8_t *source,
                            uint8_t *out, int stride, int step, int rows)
{
    int values[64] = {0};
    if (nonzero) {
        int scaled[64];
        for (int i = 0; i < 64; ++i)
            scaled[i] = coeff[i] * quant;
        transform(scaled, values, DCT_SCALE * DCT_SCALE, 1, 0);
    }
    unsigned error = 0;
    for (int y = 0; y < rows; ++y)
        for (int x = 0; x < 8; ++x) {
            int i = y * stride + x * step;
            int value = values[y * 8 + x] + (ref ? ref[i] : 128);
            value = value < 0 ? 0 : value > 255 ? 255 : value;
            out[i] = (uint8_t)value;
            if (source) {
                int diff = value - source[i];
                error += diff * diff;
            }
        }
    return error;
}

struct Candidate {
    uint8_t payload[MAX_TILE_PAYLOAD];
    uint8_t pixels[TILE_BYTES];
    size_t size;
    unsigned error;
};

static int tile_block_count(struct Blocks blocks)
{
    return (blocks.width / 8) * ((blocks.height + 7) / 8) +
           2 * (blocks.width / 16) * ((blocks.height / 2 + 7) / 8);
}

static uint64_t rate_cost(int quant, size_t bytes)
{
    return (uint64_t)quant * quant * bytes / 4;
}

static uint64_t candidate_cost(const struct Candidate *candidate, int quant, enum Mode mode)
{
    return candidate->error + rate_cost(quant, candidate->size) +
           (mode == MOTION ? rate_cost(quant, 2) : 0);
}

/* Return true only when the candidate is complete and beats the incumbent. */
static int encode_tile(struct Blocks blocks, const uint8_t *source, const uint8_t *ref,
                       int quant, uint32_t reciprocal, enum Mode mode, struct Motion motion,
                       struct Candidate *candidate, uint64_t incumbent, struct Profile *profile,
                       unsigned sample)
{
    uint64_t start = profile_start(profile);
    int bounded = incumbent != UINT64_MAX;
    int remaining = bounded ? tile_block_count(blocks) : 0;
    uint64_t vector_cost = mode == MOTION ? rate_cost(quant, 2) : 0;
    int wins = 1;
    candidate->size = 0;
    candidate->error = 0;
    uint8_t *pixels = candidate->pixels;
    while (blocks.plane < 3) {
        struct Profile *sampled = profile && sample++ % PROFILE_BLOCK_PERIOD == 0 ? profile : NULL;
        int offset, step;
        int rows = block_rows(&blocks);
        int shift = motion_offset(motion, blocks.plane != 0);
        next_block(&blocks, &offset, &step);
        const uint8_t *input = source + offset;
        const uint8_t *prediction = mode == INTRA ? NULL : ref + (offset + shift);
        int coeff[64] = {0};
        int nonzero = 0;
        if (mode != COPY) {
            int delta[64], any = 0;
            for (int y = 0; y < 8; ++y)
                for (int x = 0; x < 8; ++x) {
                    int i = (y < rows ? y : rows - 1) * WIDTH + x * step;
                    int diff = input[i] - (prediction ? prediction[i] : 128);
                    delta[y * 8 + x] = diff;
                    any |= diff;
                }
            if (any) {
                uint64_t forward = sample_start(sampled, FORWARD_CLOCK);
                transform(delta, coeff, DCT_SCALE * DCT_SCALE * quant, 0, reciprocal);
                profile_end(sampled, FORWARD_SAMPLE, forward);
            }
            for (int i = 0; i < 64; ++i) {
                int c = coeff[i];
                if (!c)
                    continue;
                nonzero = 1;
                unsigned value = c < 0 ? (unsigned)(-2 * c - 1) : (unsigned)(2 * c);
                candidate->payload[candidate->size++] = (uint8_t)(i + 1);
                if (value >= 128) {
                    candidate->payload[candidate->size++] = (uint8_t)(128 | (value & 127));
                    value >>= 7;
                }
                candidate->payload[candidate->size++] = (uint8_t)value;
            }
            candidate->payload[candidate->size++] = 0;
        }
        /* Gather one predictor block to use the same reconstruction as decode. */
        uint8_t packed_ref[64], packed_src[64];
        for (int y = 0; y < rows; ++y)
            for (int x = 0; x < 8; ++x) {
                packed_src[y * 8 + x] = input[y * WIDTH + x * step];
                if (prediction)
                    packed_ref[y * 8 + x] = prediction[y * WIDTH + x * step];
            }
        uint64_t inverse = sample_start(mode == COPY ? NULL : sampled, RECONSTRUCT_CLOCK);
        candidate->error += reconstruct(coeff, quant, nonzero, prediction ? packed_ref : NULL,
                                        packed_src, pixels, 8, 1, rows);
        if (mode != COPY)
            profile_end(sampled, RECONSTRUCT_SAMPLE, inverse);
        pixels += rows * 8;

        /* Remaining coded blocks each need at least an end-of-block byte.
           Distortion can only increase. A tie keeps the existing candidate. */
        if (bounded && (--remaining % 4 == 0 || blocks.plane == 3) &&
            candidate->error + rate_cost(quant, candidate->size + remaining) + vector_cost >= incumbent) {
            wins = 0;
            if (profile && remaining) {
                ++profile->stopped[mode];
                profile->skipped_blocks[mode] += remaining;
            }
            break;
        }
    }
    profile_end(profile, mode == COPY ? COPY_TRIAL : mode == INTRA ? INTRA_TRIAL : RESIDUAL_TRIAL,
                start);
    return wins;
}

static void store_tile(struct Blocks blocks, const uint8_t *pixels, uint8_t *frame)
{
    while (blocks.plane < 3) {
        int offset, step;
        int rows = block_rows(&blocks);
        next_block(&blocks, &offset, &step);
        for (int y = 0; y < rows; ++y)
            for (int x = 0; x < 8; ++x)
                frame[offset + y * WIDTH + x * step] = *pixels++;
    }
}

struct EncodeFrame {
    const uint8_t *source, *reference;
    uint8_t *picture;
    int quant;
    uint32_t reciprocal;
    size_t sequence;
    enum Policy policy;
    struct Profile *profile;
};

static size_t encode_one_tile(const struct EncodeFrame *frame, int tile, uint8_t *packet,
                              struct Profile *profile)
{
    const uint8_t *source = frame->source, *reference = frame->reference;
    int quant = frame->quant;
    uint32_t reciprocal = frame->reciprocal;
    size_t sequence = frame->sequence;
    unsigned sample = (unsigned)((sequence + tile) % PROFILE_BLOCK_PERIOD);
    enum Policy policy = frame->policy;
    const struct Motion zero = {0, 0};
    uint8_t *write = packet;
    struct Blocks blocks = tile_blocks(tile);
    struct Candidate candidates[2];
    struct Candidate *best = &candidates[0], *trial = &candidates[1];
    enum Mode mode = INTRA;
    struct Motion motion = zero;
    if (policy != INTRA_ONLY && sequence && tile % REFRESH != (int)(sequence % REFRESH)) {
        mode = COPY;
        encode_tile(blocks, source, reference, quant, reciprocal, COPY, zero, best, UINT64_MAX,
                    profile, sample);
        uint64_t best_cost = candidate_cost(best, quant, COPY);
        /* Every coded block costs at least one end-of-block byte. */
        if (best_cost > rate_cost(quant, tile_block_count(blocks))) {
            if (policy == FAST_MOTION)
                motion = search_motion(blocks, source, reference, profile);
            if (policy != COPY_INTRA) {
                enum Mode predicted = motion.x || motion.y ? MOTION : RESIDUAL;
                if (encode_tile(blocks, source, reference, quant, reciprocal, predicted, motion,
                                trial, best_cost, profile, sample)) {
                    mode = predicted;
                    best = &candidates[1];
                    best_cost = candidate_cost(best, quant, mode);
                    trial = &candidates[0];
                }
            }
            if (encode_tile(blocks, source, reference, quant, reciprocal, INTRA, zero, trial,
                            best_cost, profile, sample)) {
                mode = INTRA;
                struct Candidate *previous = best;
                best = trial;
                best_cost = candidate_cost(best, quant, mode);
                trial = previous;
            }
            if (policy == SEARCH_MOTION) {
                motion = search_motion(blocks, source, reference, profile);
                if ((motion.x || motion.y) &&
                    encode_tile(blocks, source, reference, quant, reciprocal, MOTION, motion,
                                trial, best_cost, profile, sample)) {
                    mode = MOTION;
                    best = trial;
                }
            }
        }
    } else {
        encode_tile(blocks, source, reference, quant, reciprocal, INTRA, zero, best, UINT64_MAX,
                    profile, sample);
    }
    uint64_t output = profile_start(profile);
    *write++ = (uint8_t)mode;
    if (mode == MOTION) {
        *write++ = (uint8_t)(motion.x + MOTION_RADIUS);
        *write++ = (uint8_t)(motion.y + MOTION_RADIUS);
    }
    memcpy(write, best->payload, best->size);
    write += best->size;
    store_tile(blocks, best->pixels, frame->picture);
    profile_end(profile, TILE_OUTPUT, output);
    return (size_t)(write - packet);
}

enum { MAX_WORKERS = 4, TILE_BATCH = 4 };

struct TilePacket {
    size_t size;
    struct Profile profile;
    uint8_t bytes[MAX_TILE_PAYLOAD + 3];
};

struct EncoderPool {
    pthread_mutex_t mutex;
    pthread_cond_t start, done;
    pthread_t threads[MAX_WORKERS - 1];
    int count, pending, stopping;
    size_t generation;
    atomic_int next_tile;
    struct EncodeFrame frame;
    struct TilePacket *tiles;
};

static void encode_tile_batches(struct EncoderPool *pool)
{
    for (;;) {
        int first = atomic_fetch_add_explicit(&pool->next_tile, TILE_BATCH, memory_order_relaxed);
        if (first >= TILES)
            return;
        for (int tile = first; tile < first + TILE_BATCH && tile < TILES; ++tile) {
            struct TilePacket *result = &pool->tiles[tile];
            struct Profile *profile = pool->frame.profile ? &result->profile : NULL;
            if (profile)
                *profile = (struct Profile){0};
            result->size = encode_one_tile(&pool->frame, tile, result->bytes, profile);
        }
    }
}

static void *tile_worker(void *context)
{
    struct EncoderPool *pool = context;
    size_t seen = 0;
    pthread_mutex_lock(&pool->mutex);
    for (;;) {
        while (!pool->stopping && seen == pool->generation)
            pthread_cond_wait(&pool->start, &pool->mutex);
        if (pool->stopping)
            break;
        seen = pool->generation;
        pthread_mutex_unlock(&pool->mutex);
        encode_tile_batches(pool);
        pthread_mutex_lock(&pool->mutex);
        if (--pool->pending == 0)
            pthread_cond_signal(&pool->done);
    }
    pthread_mutex_unlock(&pool->mutex);
    return NULL;
}

static int start_pool(struct EncoderPool *pool, int workers)
{
    if (workers == 1)
        return 1;
    pool->tiles = malloc(TILES * sizeof(*pool->tiles));
    if (!pool->tiles)
        return 0;
    for (; pool->count < workers - 1; ++pool->count) {
        int result = pthread_create(&pool->threads[pool->count], NULL, tile_worker, pool);
        if (result) {
            fprintf(stderr, "Cannot start tile worker: %s\n", strerror(result));
            return 0;
        }
    }
    return 1;
}

static void stop_pool(struct EncoderPool *pool)
{
    if (pool->count) {
        pthread_mutex_lock(&pool->mutex);
        pool->stopping = 1;
        pthread_cond_broadcast(&pool->start);
        pthread_mutex_unlock(&pool->mutex);
        for (int i = 0; i < pool->count; ++i)
            pthread_join(pool->threads[i], NULL);
    }
    pthread_cond_destroy(&pool->done);
    pthread_cond_destroy(&pool->start);
    pthread_mutex_destroy(&pool->mutex);
    free(pool->tiles);
}

static size_t encode_frame(struct EncoderPool *pool, struct EncodeFrame frame,
                           uint8_t *packet, size_t modes[MODE_COUNT])
{
    uint8_t *write = packet;
    if (!pool->count) {
        for (int tile = 0; tile < TILES; ++tile) {
            size_t size = encode_one_tile(&frame, tile, write, frame.profile);
            ++modes[*write];
            write += size;
        }
        return (size_t)(write - packet);
    }

    pthread_mutex_lock(&pool->mutex);
    pool->frame = frame;
    pool->pending = pool->count;
    atomic_store_explicit(&pool->next_tile, 0, memory_order_relaxed);
    ++pool->generation;
    pthread_cond_broadcast(&pool->start);
    pthread_mutex_unlock(&pool->mutex);

    encode_tile_batches(pool);
    pthread_mutex_lock(&pool->mutex);
    while (pool->pending)
        pthread_cond_wait(&pool->done, &pool->mutex);
    pthread_mutex_unlock(&pool->mutex);

    /* Pack in raster order after all workers finish writing their tiles. */
    uint64_t pack = profile_start(frame.profile);
    for (int tile = 0; tile < TILES; ++tile) {
        const struct TilePacket *result = &pool->tiles[tile];
        ++modes[result->bytes[0]];
        memcpy(write, result->bytes, result->size);
        write += result->size;
    }
    profile_end(frame.profile, FRAME_PACK, pack);
    if (frame.profile) {
        for (int tile = 0; tile < TILES; ++tile) {
            const struct Profile *result = &pool->tiles[tile].profile;
            for (int phase = 0; phase < PHASE_COUNT; ++phase)
                frame.profile->ns[phase] += result->ns[phase];
            for (int mode = 0; mode < MODE_COUNT; ++mode) {
                frame.profile->stopped[mode] += result->stopped[mode];
                frame.profile->skipped_blocks[mode] += result->skipped_blocks[mode];
            }
        }
    }
    return (size_t)(write - packet);
}

static int decode_frame(const uint8_t *data, size_t size, const uint8_t *reference,
                        uint8_t *picture, int quant, int allow_motion)
{
    const uint8_t *end = data + size;
    for (int tile = 0; tile < TILES; ++tile) {
        if (data == end)
            return 0;
        unsigned mode = *data++;
        if (mode > (allow_motion ? MOTION : INTRA) || (mode != INTRA && !reference))
            return 0;
        struct Blocks blocks = tile_blocks(tile);
        struct Motion motion = {0, 0};
        if (mode == MOTION) {
            if (end - data < 2)
                return 0;
            motion.x = *data++ - MOTION_RADIUS;
            motion.y = *data++ - MOTION_RADIUS;
            if (!valid_motion(blocks, motion))
                return 0;
        }
        while (blocks.plane < 3) {
            int offset, step, coeff[64] = {0}, last = 0;
            int rows = block_rows(&blocks);
            int shift = motion_offset(motion, blocks.plane != 0);
            next_block(&blocks, &offset, &step);
            if (mode != COPY) {
                for (;;) {
                    if (data == end)
                        return 0;
                    int index = *data++;
                    if (!index)
                        break;
                    if (index <= last || index > 64 || data == end)
                        return 0;
                    last = index;
                    unsigned value = *data++;
                    if (value >= 128) {
                        if (data == end || !*data || *data >= 128)
                            return 0;
                        value = (value & 127) | ((unsigned)*data++ << 7);
                    }
                    if (!value || value > 4096 || ((value + 1) / 2) * (unsigned)quant > 2304)
                        return 0;
                    coeff[index - 1] = value & 1 ? -(int)((value + 1) / 2) : (int)(value / 2);
                }
            }
            reconstruct(coeff, quant, last, mode == INTRA ? NULL : reference + (offset + shift),
                        NULL, picture + offset, WIDTH, step, rows);
        }
    }
    return data == end;
}

static double now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

static int compare_time(const void *a, const void *b)
{
    double left = *(const double *)a, right = *(const double *)b;
    return (left > right) - (left < right);
}

static size_t compress_frame(uint8_t *output, const uint8_t *packet, size_t size)
{
#ifdef TTR_ZSTD
    /* Keep the literal payload if the compressed frame would be larger. */
    size_t packed = ZSTD_compress(output, size, packet, size, 1);
    return !ZSTD_isError(packed) && packed < size ? packed : 0;
#else
    (void)output;
    (void)packet;
    (void)size;
    return 0;
#endif
}

static size_t decompress_frame(uint8_t *packet, const uint8_t *input, size_t size)
{
#ifdef TTR_ZSTD
    size_t unpacked = ZSTD_decompress(packet, MAX_FRAME_PAYLOAD, input, size);
    return ZSTD_isError(unpacked) ? 0 : unpacked;
#else
    (void)packet;
    (void)input;
    (void)size;
    return 0;
#endif
}

static int run(FILE *in, FILE *out, int encode, int quant, enum Policy policy, int workers,
               int packed_stream, int profile_enabled)
{
    struct Profile totals = {0};
    struct Profile *profile = profile_enabled ? &totals : NULL;
    struct EncoderPool pool = {
        .mutex = PTHREAD_MUTEX_INITIALIZER,
        .start = PTHREAD_COND_INITIALIZER,
        .done = PTHREAD_COND_INITIALIZER,
    };
    atomic_init(&pool.next_tile, 0);
    uint8_t *source = malloc(FRAME_BYTES), *picture = malloc(FRAME_BYTES);
    uint8_t *reference = malloc(FRAME_BYTES), *verified = malloc(FRAME_BYTES);
    uint8_t *packet = malloc(MAX_FRAME_PAYLOAD);
    uint8_t *packed = NULL;
    if (!source || !picture || !reference || !verified || !packet || !start_pool(&pool, workers))
        goto fail;

    int allow_motion = policy == SEARCH_MOTION || policy == FAST_MOTION;
    uint8_t header[5] = {'T', 'T', 'R', packed_stream ? '3' : allow_motion ? '2' : '1',
                         (uint8_t)quant};
    if (encode) {
        if (fwrite(header, 1, sizeof(header), out) != sizeof(header))
            goto fail;
    } else {
        if (fread(header, 1, sizeof(header), in) != sizeof(header) ||
            memcmp(header, "TTR", 3) || header[3] < '1' || header[3] > '3' || !header[4])
            goto fail;
        quant = header[4];
        allow_motion = header[3] >= '2';
        packed_stream = header[3] == '3';
    }
    if (packed_stream) {
#ifndef TTR_ZSTD
        fprintf(stderr, "TTR3 requires a build with Zstandard support\n");
        goto fail;
#endif
        packed = malloc(MAX_FRAME_PAYLOAD);
        if (!packed)
            goto fail;
    }

    size_t sequence = 0, total = sizeof(header), peak = 0, modes[MODE_COUNT] = {0};
    uint32_t reciprocal = (uint32_t)((UINT64_C(1) << 32) / (DCT_SCALE * DCT_SCALE * quant));
    double *times = NULL;
    size_t capacity = 0;
    for (;;) {
        uint8_t length[4];
        size_t size;
        if (encode) {
            size_t got = fread(source, 1, FRAME_BYTES, in);
            if (!got && feof(in))
                break;
            if (got != FRAME_BYTES)
                goto stream_fail;
            if (sequence == capacity) {
                capacity = capacity ? capacity * 2 : 128;
                double *grown = realloc(times, capacity * sizeof(*times));
                if (!grown)
                    goto stream_fail;
                times = grown;
            }
            double start = now_ms();
            size = encode_frame(&pool, (struct EncodeFrame){source, reference, picture,
                                quant, reciprocal, sequence, policy, profile}, packet, modes);
            size_t packed_size = 0;
            if (packed_stream) {
                uint64_t compress = profile_start(profile);
                packed_size = compress_frame(packed, packet, size);
                profile_end(profile, ZSTD_PACK, compress);
            }
            times[sequence] = now_ms() - start;
            if (packed_size && decompress_frame(packet, packed, packed_size) != size)
                goto stream_fail;
            if (!decode_frame(packet, size, sequence ? reference : NULL, verified, quant, allow_motion) ||
                memcmp(verified, picture, FRAME_BYTES)) {
                fprintf(stderr, "Reconstruction mismatch at frame %zu\n", sequence);
                goto stream_fail;
            }
            const uint8_t *payload = packed_size ? packed : packet;
            if (packed_size)
                size = packed_size;
            for (int i = 0; i < 4; ++i)
                length[i] = (uint8_t)(size >> (8 * i));
            if (packed_size)
                length[3] |= 0x80;
            if (fwrite(length, 1, 4, out) != 4 || fwrite(payload, 1, size, out) != size)
                goto stream_fail;
        } else {
            size_t got = fread(length, 1, 4, in);
            if (!got && feof(in))
                break;
            if (got != 4)
                goto stream_fail;
            int compressed = packed_stream && (length[3] & 0x80);
            if (compressed)
                length[3] &= 0x7f;
            size = 0;
            for (int i = 0; i < 4; ++i)
                size |= (size_t)length[i] << (8 * i);
            uint8_t *payload = compressed ? packed : packet;
            if (size > MAX_FRAME_PAYLOAD || fread(payload, 1, size, in) != size)
                goto stream_fail;
            size_t unpacked = compressed ? decompress_frame(packet, packed, size) : size;
            if (!unpacked ||
                !decode_frame(packet, unpacked, sequence ? reference : NULL, picture, quant, allow_motion) ||
                fwrite(picture, 1, FRAME_BYTES, out) != FRAME_BYTES)
                goto stream_fail;
        }
        total += size + 4;
        if (size + 4 > peak)
            peak = size + 4;
        uint8_t *swap = picture;
        picture = reference;
        reference = swap;
        ++sequence;
    }
    if (!sequence || fflush(out))
        goto stream_fail;
    if (encode) {
        qsort(times, sequence, sizeof(*times), compare_time);
        printf("workers=%d frames=%zu bytes=%zu Mbps_at_30=%.3f max_frame_bytes=%zu "
               "encode_median_ms=%.2f encode_p95_ms=%.2f copy=%zu residual=%zu intra=%zu motion=%zu\n",
               workers, sequence, total, total * 240.0 / (1e6 * sequence), peak,
               times[sequence / 2], times[sequence - sequence / 20 - 1],
               modes[COPY], modes[RESIDUAL], modes[INTRA], modes[MOTION]);
        if (profile) {
            double scale = 1e6 * sequence;
            printf("profile_cpu_ms_per_frame copy=%.2f motion_search=%.2f residual_trial=%.2f "
                   "intra_trial=%.2f tile_output=%.2f frame_pack=%.2f zstd=%.2f\n",
                   totals.ns[COPY_TRIAL] / scale, totals.ns[MOTION_SEARCH] / scale,
                   totals.ns[RESIDUAL_TRIAL] / scale, totals.ns[INTRA_TRIAL] / scale,
                   totals.ns[TILE_OUTPUT] / scale, totals.ns[FRAME_PACK] / scale,
                   totals.ns[ZSTD_PACK] / scale);
            printf("sampled_cpu_ms_per_frame forward_dct_quant=%.2f inverse_dct_reconstruction=%.2f "
                   "block_stride=%d\n",
                   ((double)totals.ns[FORWARD_SAMPLE] - totals.ns[FORWARD_CLOCK]) /
                       scale * PROFILE_BLOCK_PERIOD,
                   ((double)totals.ns[RECONSTRUCT_SAMPLE] - totals.ns[RECONSTRUCT_CLOCK]) /
                       scale * PROFILE_BLOCK_PERIOD, PROFILE_BLOCK_PERIOD);
            printf("stopped_trials residual=%zu intra=%zu motion=%zu "
                   "skipped_blocks_residual=%zu skipped_blocks_intra=%zu skipped_blocks_motion=%zu\n",
                   totals.stopped[RESIDUAL], totals.stopped[INTRA], totals.stopped[MOTION],
                   totals.skipped_blocks[RESIDUAL], totals.skipped_blocks[INTRA],
                   totals.skipped_blocks[MOTION]);
        }
    } else {
        printf("decoded_frames=%zu\n", sequence);
    }
    free(times);
    stop_pool(&pool);
    free(source);
    free(picture);
    free(reference);
    free(verified);
    free(packet);
    free(packed);
    return 0;

stream_fail:
    fprintf(stderr, "Stream processing failed at frame %zu\n", sequence);
    free(times);
fail:
    stop_pool(&pool);
    free(source);
    free(picture);
    free(reference);
    free(verified);
    free(packet);
    free(packed);
    return 1;
}

int main(int argc, char **argv)
{
    int encode = argc >= 2 && !strcmp(argv[1], "encode");
    int profile_enabled = encode && argc >= 6 && !strcmp(argv[argc - 1], "--profile");
    argc -= profile_enabled;
    int packed_stream = encode && argc >= 6 && !strcmp(argv[argc - 1], "--zstd");
    argc -= packed_stream;
#ifndef TTR_ZSTD
    if (packed_stream) {
        fprintf(stderr, "--zstd requires a build with Zstandard support\n");
        return 2;
    }
#endif
    int quant = 0, workers = 1;
    if (encode && argc >= 7 && !strcmp(argv[argc - 2], "--workers")) {
        char *end;
        long value = strtol(argv[argc - 1], &end, 10);
        workers = !*end && value >= 1 && value <= MAX_WORKERS ? (int)value : 0;
        argc -= 2;
    }
    enum Policy policy = TEMPORAL;
    if (argc == 6 && !strcmp(argv[5], "intra"))
        policy = INTRA_ONLY;
    if (argc == 6 && !strcmp(argv[5], "copy-intra"))
        policy = COPY_INTRA;
    if (argc == 6 && !strcmp(argv[5], "motion"))
        policy = SEARCH_MOTION;
    if (argc == 6 && !strcmp(argv[5], "fast-motion"))
        policy = FAST_MOTION;
    if (encode && (argc == 5 || policy != TEMPORAL)) {
        char *end;
        long value = strtol(argv[4], &end, 10);
        if (!*end && value >= 1 && value <= 255)
            quant = (int)value;
    }
    if ((encode && (!quant || !workers)) || (!encode && (argc != 4 || strcmp(argv[1], "decode")))) {
        fprintf(stderr, "usage: %s encode IN.nv12 OUT.ttr QUANT [intra|copy-intra|motion|fast-motion] "
                        "[--workers N] [--zstd] [--profile]\n"
                        "       %s decode IN.ttr OUT.nv12\n", argv[0], argv[0]);
        return 2;
    }
    FILE *in = fopen(argv[2], "rb");
    if (!in) {
        perror(argv[2]);
        return 1;
    }
    FILE *out = fopen(argv[3], "wb");
    if (!out) {
        perror(argv[3]);
        fclose(in);
        return 1;
    }
    int result = run(in, out, encode, quant, policy, workers, packed_stream, profile_enabled);
    if (fclose(out))
        result = 1;
    fclose(in);
    return result;
}
