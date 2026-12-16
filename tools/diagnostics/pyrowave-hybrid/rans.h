// Independent blocks. Four interleaved 32-bit rANS states, 16-bit renormalization.
// Private benchmark format. The verifier only reads packets generated here.
#include <assert.h>
#include <math.h>
#include <stdint.h>
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif
enum { CHUNK = 32768, SCALE = 4096, LOW = 65536 };
struct symbol {
    uint32_t f, start, reciprocal;
};
struct model {
    struct symbol sym[256];
    uint8_t lut[SCALE];
};
static struct model models[2][32];

static void init_models(void)
{
    // Shared geometric tables. A small long-tail component covers outliers.
    for (int kind = 0; kind < 2; kind++)
        for (int t = 0; t < 32; t++) {
            double mean = pow(2., (t - 12) / 3.);
            double p = 1. / (1 + mean), tail = 1. / (1 + 8 * mean);
            struct model *m = &models[kind][t];
            double weights[256], sum = 0;
            for (int i = 0; i < 256; i++) {
                int j = kind ? i / 2 : i;
                weights[i] = 0.93 * p * pow(1 - p, j) + 0.07 * tail * pow(1 - tail, j);
                sum += weights[i];
            }
            double cum = 0;
            unsigned start = 0;
            for (int i = 0; i < 256; i++) {
                cum += weights[i];
                unsigned end = i + 1 + (unsigned)((SCALE - 256) * cum / sum + 0.5);
                unsigned freq = end - start;
                m->sym[i] = (struct symbol){freq, start, UINT32_MAX / freq};
                memset(m->lut + start, i, freq);
                start = end;
            }
            assert(start == SCALE);
        }
}

static unsigned table_id(unsigned total, unsigned count, float center)
{
    if (!total)
        return 0;
    int id = (int)(center + 3 * log2f((float)total / count));
    return id < 0 ? 0 : id > 31 ? 31 : id;
}

struct packet {
    unsigned size;
    uint16_t *begin;
    uint16_t words[2 * CHUNK + 32];
};
static inline int empty16(const int8_t *p)
{
#ifdef __ARM_NEON
    uint8x16_t x = vld1q_u8((const uint8_t *)p);
    return vget_lane_u64(vreinterpret_u64_u8(vorr_u8(vget_low_u8(x), vget_high_u8(x))), 0) == 0;
#else
    uint64_t a, b;
    memcpy(&a, p, 8);
    memcpy(&b, p + 8, 8);
    return !(a | b);
#endif
}

static inline void put4(uint32_t *state, uint16_t **ptr, struct model *m, const uint8_t *tokens)
{
    uint32_t f[4], recip[4], base[4];
    for (int i = 3; i >= 0; i--) {
        struct symbol s = m->sym[tokens[i]];
        if (state[i] >= (s.f << 20)) {
            *--(*ptr) = (uint16_t)state[i];
            state[i] >>= 16;
        }
        f[i] = s.f;
        recip[i] = s.reciprocal;
        base[i] = s.start;
    }
#if defined(__ARM_NEON) && !defined(SCALAR)
    uint32x4_t x = vld1q_u32(state), r = vld1q_u32(recip), freq = vld1q_u32(f);
    uint32x4_t q = vcombine_u32(vshrn_n_u64(vmull_u32(vget_low_u32(x), vget_low_u32(r)), 32),
                                vshrn_n_u64(vmull_u32(vget_high_u32(x), vget_high_u32(r)), 32));
    uint32x4_t rem = vmlsq_u32(x, q, freq);
    q = vsubq_u32(q, vcgeq_u32(rem, freq));
    vst1q_u32(state, vmlaq_u32(vaddq_u32(x, vld1q_u32(base)), q, vsubq_u32(vdupq_n_u32(SCALE), freq)));
#else
    for (int i = 0; i < 4; i++) {
        uint32_t q = ((uint64_t)state[i] * recip[i]) >> 32;
        q += state[i] - q * f[i] >= f[i];
        state[i] += q * (SCALE - f[i]) + base[i];
    }
#endif
}

static void pack(struct packet *pkt, const int8_t *src, int n)
{
    uint8_t run[CHUNK + 4], val[CHUNK + 4];
    unsigned zeros = 0, extra = 0;
    int k = 0, gap = 0;
    for (int i = 0; i < n;) {
        if (i + 16 <= n && empty16(src + i)) {
            gap += 16;
            i += 16;
        } else {
            int end = i + 16 < n ? i + 16 : n;
            for (; i < end; i++) {
                int v = src[i];
                if (!v) {
                    gap++;
                    continue;
                }
                while (gap >= 255) {
                    run[k] = 255;
                    val[k++] = 0;
                    gap -= 255;
                }
                zeros += gap;
                extra += abs(v) - 1;
                run[k] = gap;
                val[k++] = 2 * (abs(v) - 1) + (v < 0);
                gap = 0;
            }
        }
    }
    if (!k) {
        pkt->size = 0;
        return;
    }
    // The long-tail component gives the tables more weight at large
    // values. Fit a tighter core to observed zero runs and magnitudes.
    unsigned a = table_id(zeros, k, 7.5f), b = table_id(extra, k, 10.5f);
    int end = (k + 3) & ~3;
    for (int i = k; i < end; i++)
        run[i] = val[i] = 0;
    uint32_t state[4] = {LOW, LOW, LOW, LOW};
    uint16_t *top = pkt->words + 2 * CHUNK + 32, *p = top;
    for (int i = end - 4; i >= 0; i -= 4) {
        put4(state, &p, &models[1][b], val + i);
        put4(state, &p, &models[0][a], run + i);
    }
    p -= 8;
    memcpy(p, state, 16);
    *--p = a + 32 * b;
    *--p = k;
    pkt->begin = p;
    pkt->size = (top - p) * 2;
}

static void unpack(int8_t *out, int n, const struct packet *pkt)
{
    memset(out, 0, n);
    if (!pkt->size)
        return;
    assert(pkt->size >= 20 && !(pkt->size & 1));
    const uint16_t *p = pkt->begin;
    unsigned count = *p++, id = *p++;
    assert(count <= (unsigned)n && id < 1024);
    const struct model *m[2] = {&models[0][id % 32], &models[1][id / 32]};
    uint32_t state[4];
    memcpy(state, p, 16);
    p += 8;
    int pos = 0;
    for (unsigned i = 0; i < count; i += 4) {
        int token[2][4];
        for (int t = 0; t < 2; t++)
            for (int j = 0; j < 4; j++) {
                unsigned k = state[j] % SCALE;
                int code = token[t][j] = m[t]->lut[k];
                struct symbol s = m[t]->sym[code];
                state[j] = s.f * (state[j] / SCALE) + k - s.start;
                if (state[j] < LOW) {
                    assert(p < pkt->begin + pkt->size / 2);
                    state[j] = (state[j] << 16) | *p++;
                }
            }
        for (unsigned j = 0; j < 4 && i + j < count; j++) {
            pos += token[0][j];
            if (token[0][j] == 255)
                continue;
            int v = token[1][j];
            assert(pos < n);
            out[pos++] = (v & 1) ? -(v / 2 + 1) : v / 2 + 1;
        }
    }
    assert((size_t)(p - pkt->begin) * 2 == pkt->size);
    for (int i = 0; i < 4; i++)
        assert(state[i] == LOW);
}
