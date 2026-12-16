// Tile selection and entropy coding of one picture, on three threads. Shared by the
// file benchmark (bench.c) and the live sender (live.c).
#pragma once
#include <pthread.h>
#include <stdatomic.h>
struct job {
    struct packet pkt;
    uint8_t mask[CHUNK / 256 / 8];
    uint8_t predict[CHUNK / 256 / 8];
    unsigned copied, predicted, sent, all;
};
static struct job jobs[MAX_JOBS];
static pthread_barrier_t begin, end;
static atomic_int next;
static const int8_t *current;
static int8_t *previous;
static uint16_t costs[MAX_JOBS * CHUNK / 256]; // Intra cost of each tile as last sent.
static int skip, verify, phase;
static void (*packed)(int); // Called by the packing thread after each block, if set.
static int refreshed = 1; // Phases refreshed per picture. Recovery after a loss uses more.
// Each tile is sent whole once per REFRESH frames. Striding by tile index spreads
// the cost over every frame, band and entropy block.
enum { REFRESH = 60 };

// Rate proxy for choosing between intra coefficients and temporal differences.
// The costs go to out[0] and out[1].
// Wrap differences modulo 256 so even a -128 residual fits in one signed byte.
static void compare_tile(const int8_t *a, const int8_t *b, int8_t *res, uint32_t *out)
{
#ifdef __ARM_NEON
    uint16x8_t cost = vdupq_n_u16(0), diff = cost;
    for (int i = 0; i < 256; i += 16) {
        int8x16_t x = vld1q_s8(a + i), d = vsubq_s8(x, vld1q_s8(b + i));
        vst1q_s8(res + i, d);
        uint8x16_t ax = vreinterpretq_u8_s8(vabsq_s8(x));
        uint8x16_t ad = vreinterpretq_u8_s8(vabsq_s8(d));
        cost = vpadalq_u8(cost, vaddq_u8(ax, vandq_u8(vcgtq_u8(ax, vdupq_n_u8(0)), vdupq_n_u8(6))));
        diff = vpadalq_u8(diff, vaddq_u8(ad, vandq_u8(vcgtq_u8(ad, vdupq_n_u8(0)), vdupq_n_u8(6))));
    }
    uint32x4_t c = vpaddlq_u16(cost), d = vpaddlq_u16(diff);
    uint32x2_t sums = vpadd_u32(vadd_u32(vget_low_u32(c), vget_high_u32(c)),
                                vadd_u32(vget_low_u32(d), vget_high_u32(d)));
    vst1_u32(out, sums);
#else
    int cost = 0, diff = 0;
    for (int i = 0; i < 256; i++) {
        res[i] = (int8_t)(a[i] - b[i]);
        cost += abs(a[i]) + 6 * (a[i] != 0);
        diff += abs(res[i]) + 6 * (res[i] != 0);
    }
    out[0] = cost;
    out[1] = diff;
#endif
}

static void process(void)
{
    int8_t compact[CHUNK], checkbuf[CHUNK];
    for (;;) {
        int j = atomic_fetch_add(&next, 1), off = j * CHUNK;
        if (off >= samples)
            break;
        int n = samples - off < CHUNK ? samples - off : CHUNK;
        struct job *job = jobs + j;
        const int8_t *src = current + off;
        job->copied = job->predicted = job->sent = job->all = 0;
        if (skip) {
            memset(job->mask, 0, sizeof(job->mask));
            memset(job->predict, 0, sizeof(job->predict));
            int m = 0;
            for (int i = 0; i < n; i += 256) {
                int tile = (off + i) / 256;
                int refresh = (tile + REFRESH - phase) % REFRESH < refreshed;
                if (skip >= 2 && !refresh && !memcmp(previous + off + i, src + i, 256)) {
                    job->mask[i / 2048] |= 1u << ((i / 256) & 7);
                    job->copied++;
                } else {
                    uint32_t cost[2];
                    compare_tile(src + i, previous + off + i, compact + m, cost);
                    costs[tile] = cost[0];
                    if (skip == 3 && !refresh && cost[1] < cost[0]) {
                        job->predict[i / 2048] |= 1u << ((i / 256) & 7);
                        job->predicted++;
                        job->sent += cost[1];
                    } else {
                        job->sent += cost[0];
                        memcpy(compact + m, src + i, 256);
                    }
                    memcpy(previous + off + i, src + i, 256);
                    m += 256;
                }
                job->all += costs[tile];
            }
            src = compact;
            n = m;
        }
        pack(&job->pkt, src, n);
        if (verify) {
            unpack(checkbuf, n, &job->pkt);
            assert(!memcmp(src, checkbuf, n));
        }
        if (packed)
            packed(j);
    }
}
static void *worker(void *unused)
{
    (void)unused;
    for (;;) {
        pthread_barrier_wait(&begin);
        if (!current)
            break;
        process();
        pthread_barrier_wait(&end);
    }
    return NULL;
}
