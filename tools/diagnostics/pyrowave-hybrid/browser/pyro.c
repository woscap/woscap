// Browser decoder for the live stream (../live.h), built for WebAssembly by build.sh.
// Input comes from the network: every length is checked and errors never trap.
// The inverse uses 16-bit fixed point with four fraction bits. Prediction
// works on coefficients, so its rounding never accumulates between pictures.
#include <stdlib.h>
#include <string.h>
#include "../live.h"
#include "../tile-maps.h"
#include "../rans.h"
#include "../layout.h"

#define EXPORT(name) __attribute__((export_name(#name), used)) name
enum { FAILED, SAME, CHANGED };
enum { FRACTION = 4, MAX_INPUT = 4 << 20, MAX_W = 2560, MAX_H = 1440 };

static uint8_t input[MAX_INPUT];
static int8_t *levels, *pending;
static uint8_t *valid;
static int *stale_units;
static uint8_t masks[MAX_JOBS][CHUNK / 2048], predictions[MAX_JOBS][CHUNK / 2048];
static struct live_header header;
static int pending_samples, slice_mask, active;
static uint32_t pending_sequence;
static float shown, reference_step;
static uint8_t *output;
static int16_t *low[2];      // A level's low band, and the next one being written.
static int16_t *rows;        // Synthesis row buffers.
static int whole, valid_tiles, have_reference, reference_wave;
static uint32_t last;

struct token { uint16_t f, bias; uint8_t code; };
static struct token tables[64][SCALE];

uint8_t *EXPORT(pyro_input)(unsigned size) { return size <= MAX_INPUT ? input : NULL; }
int EXPORT(pyro_width)(void) { return width; }
int EXPORT(pyro_height)(void) { return height; }
int EXPORT(pyro_ready)(void) { return whole; }
uint8_t *EXPORT(pyro_picture)(void) { return output; }

int EXPORT(pyro_init)(void)
{
    if (!levels) {
        init_models();
        for (int t = 0; t < 64; t++)
            for (int i = 0; i < SCALE; i++) {
                const struct model *m = &models[t / 32][t % 32];
                int code = m->lut[i];
                tables[t][i] = (struct token){m->sym[code].f, i - m->sym[code].start, code};
            }
        width = MAX_W;
        height = MAX_H;
        layout(1, WAVE_53);
        levels = malloc(samples);
        pending = malloc(samples);
        valid = malloc(samples / 256);
        stale_units = malloc(samples / 256 * sizeof(*stale_units));
        output = malloc(MAX_W * MAX_H * 3 / 2);
        low[0] = malloc(2 * (MAX_W + 64) * (MAX_H + 16));
        low[1] = malloc(2 * (MAX_W + 64) * (MAX_H + 16));
        rows = malloc(2 * 8 * (MAX_W + 128));
        if (!levels || !pending || !valid || !stale_units || !output || !low[0] || !low[1] || !rows)
            return 0;
    }
    width = height = whole = have_reference = active = 0;
    return 1;
}

// Identifies the probability tables, which libm rounding could change.
uint32_t EXPORT(pyro_tables)(void)
{
    uint32_t h = 2166136261u;
    for (int kind = 0; kind < 2; kind++)
        for (int t = 0; t < 32; t++)
            for (int i = 0; i < 256; i++)
                h = (h ^ models[kind][t].sym[i].f) * 16777619u;
    return h;
}

// The packet format of rans.h with checks in place of assertions.
static int read_block(int8_t *restrict out, int n, const uint8_t *data, unsigned size)
{
    memset(out, 0, n);
    if (!size)
        return 1;
    if (size < 20 || size & 1)
        return 0;
    const uint8_t *p = data + 20, *limit = data + size;
    uint16_t count, id;
    uint32_t state[4];
    memcpy(&count, data, 2);
    memcpy(&id, data + 2, 2);
    memcpy(state, data + 4, 16);
    if (count > n || id >= 1024)
        return 0;
    const struct token *a = tables[id % 32], *b = tables[32 + id / 32];
    int pos = 0;
    for (unsigned i = 0; i < count; i += 4) {
        uint8_t token[2][4];
        // Eight renormalizations at most, two bytes each.
        if (limit - p >= 16) {
#define STEP(table, t, j) { \
            struct token k = table[state[j] % SCALE]; \
            token[t][j] = k.code; \
            uint32_t s = k.f * (state[j] / SCALE) + k.bias; \
            uint16_t w; \
            memcpy(&w, p, 2); \
            int more = s < LOW; \
            state[j] = more ? s << 16 | w : s; \
            p += 2 * more; }
            STEP(a, 0, 0) STEP(a, 0, 1) STEP(a, 0, 2) STEP(a, 0, 3)
            STEP(b, 1, 0) STEP(b, 1, 1) STEP(b, 1, 2) STEP(b, 1, 3)
        } else
            for (int t = 0; t < 2; t++)
                for (int j = 0; j < 4; j++) {
                    struct token k = (t ? b : a)[state[j] % SCALE];
                    token[t][j] = k.code;
                    state[j] = k.f * (state[j] / SCALE) + k.bias;
                    if (state[j] < LOW) {
                        uint16_t w;
                        if (limit - p < 2)
                            return 0;
                        memcpy(&w, p, 2);
                        p += 2;
                        state[j] = state[j] << 16 | w;
                    }
                }
        for (unsigned j = 0; j < 4 && i + j < count; j++) {
            pos += token[0][j];
            if (token[0][j] == 255)
                continue;
            if (pos >= n)
                return 0;
            int v = token[1][j];
            out[pos++] = (int8_t)(v & 1 ? -(v / 2 + 1) : v / 2 + 1);
        }
    }
    return p == limit && state[0] == LOW && state[1] == LOW && state[2] == LOW && state[3] == LOW;
}

static int dequant_unit(float step)
{
    return (int)(step * (1 << (FRACTION + 8)) + 0.5f);
}

// Keep the previous quantizer for tiles whose reference becomes unknown.
static void freeze_reference(void)
{
    layout(reference_step, reference_wave);
    for (int c = 0; c < PLANES; c++)
        for (int l = 0; l < DEPTH; l++) {
            const struct params p = param[l][c];
            const int count = band_size(p) / 256;
            const int first = p.base / 256;
            const int units[] = {dequant_unit(1 / p.inv), dequant_unit(1 / p.inv),
                                 dequant_unit(1 / p.hh), (int)(256 * (1 << FRACTION) / p.dc + 0.5f)};
            for (int band = 0; band < (l == DEPTH - 1 ? 4 : 3); band++)
                for (int tile = first + band * count; tile < first + (band + 1) * count; tile++)
                    if (valid[tile])
                        stale_units[tile] = units[band];
        }
    layout(header.step, header.wave);
}

// One band row, dequantized to fixed point. Rounds as the reference: v +- 0.24 steps.
static void dequant(int16_t *restrict out, const int8_t *band, int row, int n, float step)
{
    const int normal_unit = dequant_unit(step);
    const int normal_bias = (int)(normal_unit * 0.24f);
    const int8_t *v = band + row / 16 * ((n + 15) / 16) * 256 + 16 * (row % 16);
    for (int x = 0; x < n; x += 16, v += 256, out += 16) {
        if (empty16(v)) {
            memset(out, 0, 32);
            continue;
        }
        const int stale_unit = stale_units[(v - levels) / 256];
        const int unit = stale_unit ? stale_unit : normal_unit;
        const int bias = stale_unit ? (int)(stale_unit * 0.24f) : normal_bias;
        for (int i = 0; i < 16; i++) {
            int q = v[i], f = q * unit + (q > 0 ? bias : q < 0 ? -bias : 0);
            f = (f + 128) >> 8;
            out[i] = (int16_t)(f > 32767 ? 32767 : f < -32768 ? -32768 : f);
        }
    }
}

// Undoes one horizontal 5/3 step: n low and n high samples give 2n. Both inputs
// have writable space at -1 and n.
static void join(int16_t *restrict out, int16_t *restrict lo, int16_t *restrict hi, int n)
{
    hi[-1] = hi[0];
    for (int x = 0; x < n; x++)
        lo[x] = (int16_t)(lo[x] - ((hi[x - 1] + hi[x] + 2) >> 2));
    lo[n] = lo[n - 1];
    for (int x = 0; x < n; x++) {
        int16_t e = lo[x], o = (int16_t)(hi[x] + ((lo[x] + lo[x + 1] + 1) >> 1));
        out[2 * x] = e;
        out[2 * x + 1] = o;
    }
}

static void to_bytes(uint8_t *restrict out, const int16_t *restrict in, int n)
{
    for (int x = 0; x < n; x++) {
        int v = (in[x] + (128 << FRACTION) + (1 << (FRACTION - 1))) >> FRACTION;
        out[x] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
    }
}

// The Haar pass reconstructs a row pair using only its own four subbands.
static void rebuild_haar(uint8_t *plane, int width, int height, struct params p,
                         const int8_t *band, const int16_t *low)
{
    const int n = p.w / 2, size = band_size(p);
    const int stride = MAX_W + 128;
    int16_t *lh = rows, *hl = lh + stride, *hh = hl + stride;
    int16_t *top = hh + stride, *bottom = top + stride;
    for (int y = 0; y < height; y += 2, low += n) {
        dequant(lh, band, y / 2, n, 1 / p.inv);
        dequant(hl, band + size, y / 2, n, 1 / p.inv);
        dequant(hh, band + 2 * size, y / 2, n, 1 / p.hh);
        for (int x = 0; x < n; x++) {
            const int top_low = low[x] - ((hl[x] + 1) >> 1);
            const int top_high = lh[x] - ((hh[x] + 1) >> 1);
            const int bottom_low = top_low + hl[x];
            const int bottom_high = top_high + hh[x];
            top[2 * x] = (int16_t)(top_low - ((top_high + 1) >> 1));
            top[2 * x + 1] = (int16_t)(top[2 * x] + top_high);
            bottom[2 * x] = (int16_t)(bottom_low - ((bottom_high + 1) >> 1));
            bottom[2 * x + 1] = (int16_t)(bottom[2 * x] + bottom_high);
        }
        to_bytes(plane + y * width, top, width);
        if (y + 1 < height)
            to_bytes(plane + (y + 1) * width, bottom, width);
    }
}

static void rebuild(void)
{
    uint8_t *plane = output;
    const int stride = MAX_W + 128;
    for (int c = 0; c < PLANES; c++) {
        const int pw = width >> (c != 0), ph = height >> (c != 0);
        for (int l = DEPTH - 1; l >= 0; l--) {
            const struct params p = param[l][c];
            const int w = p.w, n = w / 2, m = p.h / 2, size = band_size(p);
            const int8_t *band = levels + p.base;
            const int16_t *from = low[l & 1];
            if (l == 0 && header.wave == WAVE_HAAR_53) {
                rebuild_haar(plane, pw, ph, p, band, from);
                break;
            }
            int16_t *to = low[!(l & 1)];
            int16_t *lo = rows + 32, *hi = lo + stride;
            int16_t *even = hi + stride, *next = even + stride, *high = next + stride, *above = high + stride;
            int16_t *odd = above + stride;
            // Row k needs low rows k and k+1 and high rows k-1 to k+1.
            for (int k = 0; k <= m; k++) {
                if (k < m) {
                    if (l == DEPTH - 1)
                        for (int x = 0; x < n; x += 16) {
                            const int8_t *v = band + 3 * size + k / 16 * ((w + 31) / 32) * 256 + x * 16 + 16 * (k % 16);
                            const int stale_unit = stale_units[(v - levels) / 256];
                            const int unit = stale_unit ? stale_unit : (int)(256 * (1 << FRACTION) / p.dc + 0.5f);
                            for (int i = 0; i < 16; i++)
                                lo[x + i] = (int16_t)((v[i] * unit + 128) >> 8);
                        }
                    else
                        memcpy(lo, from + k * n, 2 * n);
                    dequant(hi, band, k, n, 1 / p.inv);
                    join(next, lo, hi, n);
                    dequant(lo, band + size, k, n, 1 / p.inv);
                    dequant(hi, band + 2 * size, k, n, 1 / p.hh);
                    join(odd, lo, hi, n); // High row k, still to be lifted.
                    const int16_t *up = k ? high : odd;
                    for (int x = 0; x < w; x++)
                        next[x] = (int16_t)(next[x] - ((up[x] + odd[x] + 2) >> 2));
                }
                if (k) {
                    // even and high hold row k-1. Its odd output needs even row k.
                    const int16_t *down = k < m ? next : even;
                    for (int x = 0; x < w; x++)
                        above[x] = (int16_t)(high[x] + ((even[x] + down[x] + 1) >> 1));
                    const int y = 2 * (k - 1);
                    if (l) {
                        memcpy(to + y * w, even, 2 * w);
                        memcpy(to + (y + 1) * w, above, 2 * w);
                    } else {
                        if (y < ph)
                            to_bytes(plane + y * pw, even, pw);
                        if (y + 1 < ph)
                            to_bytes(plane + (y + 1) * pw, above, pw);
                    }
                }
                int16_t *t = even;
                even = next;
                next = t;
                t = high;
                high = odd;
                odd = t;
            }
        }
        plane += pw * ph;
    }
}

int EXPORT(pyro_begin)(unsigned size, uint32_t sequence)
{
    active = 0;
    if (!levels || size < sizeof(header) || size > MAX_INPUT)
        return 0;
    memcpy(&header, input, sizeof(header));
    if (header.magic != LIVE_MAGIC || (header.wave != WAVE_53 && header.wave != WAVE_HAAR_53) ||
        !header.width || !header.height ||
        header.width > MAX_W || header.height > MAX_H || header.width % 2 || header.height % 2 ||
        !(header.step >= 1 && header.step <= 256))
        return 0;

    const int previous_width = width, previous_height = height;
    width = header.width;
    height = header.height;
    layout(header.step, header.wave);
    pending_samples = samples;
    width = previous_width;
    height = previous_height;
    pending_sequence = sequence;
    slice_mask = 0;
    return active = 1;
}

static int read_blocks(const uint8_t *p, const uint8_t *end, int first, int limit)
{
    for (int block = first; block < limit; block++) {
        const int off = block * CHUNK;
        const int n = pending_samples - off < CHUNK ? pending_samples - off : CHUNK;
        if (header.flags & LIVE_COMPACT_MAPS) {
            p = read_tile_maps(p, end, masks[block], predictions[block]);
        } else {
            if (end - p < CHUNK / 1024)
                return 0;
            memcpy(masks[block], p, CHUNK / 2048);
            memcpy(predictions[block], p + CHUNK / 2048, CHUNK / 2048);
            p += CHUNK / 1024;
        }
        if (!p || end - p < 4)
            return 0;
        uint32_t bytes;
        memcpy(&bytes, p, 4);
        p += 4;
        if (bytes > (size_t)(end - p))
            return 0;
        int m = 0;
        for (int j = 0; j < n / 256; j++)
            m += !(masks[block][j / 8] >> (j % 8) & 1);
        if (!read_block(pending + off, m * 256, p, bytes))
            return 0;
        p += bytes;
    }
    return p == end;
}

int EXPORT(pyro_slice)(unsigned size, unsigned index)
{
    if (!active || index >= LIVE_SLICES || size > MAX_INPUT || (slice_mask & (1 << index)))
        return 0;
    const int blocks = (pending_samples + CHUNK - 1) / CHUNK;
    const unsigned start = index ? 0 : sizeof(header);
    if (size < start || !read_blocks(input + start, input + size,
                                    index * blocks / LIVE_SLICES, (index + 1) * blocks / LIVE_SLICES)) {
        active = 0;
        return 0;
    }
    slice_mask |= 1 << index;
    return 1;
}

int EXPORT(pyro_commit)(void)
{
    if (!active || slice_mask != (1 << LIVE_SLICES) - 1)
        return FAILED;
    active = 0;
    const int reset = !have_reference || header.width != width || header.height != height ||
                      header.wave != reference_wave;
    if (reset) {
        width = header.width;
        height = header.height;
        memset(levels, 0, pending_samples);
        memset(stale_units, 0, pending_samples / 256 * sizeof(*stale_units));
        whole = 0;
    } else if (pending_sequence != last + 1 && whole) {
        freeze_reference();
    }
    // Stop applying deltas to unknown tiles, but keep drawing fresh absolute
    // tiles over the last known coefficients once an opening picture is ready.
    if (reset || pending_sequence != last + 1) {
        memset(valid, 0, pending_samples / 256);
        valid_tiles = 0;
    }
    int changed = !whole || header.step != shown;
    for (int off = 0; off < pending_samples; off += CHUNK) {
        const int block = off / CHUNK;
        const int limit = pending_samples - off < CHUNK ? pending_samples - off : CHUNK;
        const int8_t *src = pending + off;
        for (int j = 0; j < limit / 256; j++) {
            const int bit = 1 << (j % 8);
            if (masks[block][j / 8] & bit)
                continue;
            int8_t *dst = levels + off + j * 256;
            uint8_t *known = valid + off / 256 + j;
            if (predictions[block][j / 8] & bit) {
                if (*known) {
                    for (int i = 0; i < 256; i++)
                        dst[i] = (int8_t)(dst[i] + src[i]);
                    changed = 1;
                }
            } else {
                if (!*known) {
                    *known = 1;
                    valid_tiles++;
                    stale_units[known - valid] = 0;
                    changed = 1;
                }
                if (!changed)
                    changed = memcmp(dst, src, 256) != 0;
                memcpy(dst, src, 256);
            }
            src += 256;
        }
    }
    have_reference = 1;
    reference_wave = header.wave;
    reference_step = header.step;
    last = pending_sequence;
    whole |= valid_tiles == pending_samples / 256;
    if (whole && changed) {
        rebuild();
        shown = header.step;
    }
    return changed ? CHANGED : SAME;
}

int EXPORT(pyro_apply)(unsigned size, uint32_t sequence)
{
    if (!pyro_begin(size, sequence))
        return FAILED;
    if (!read_blocks(input + sizeof(header), input + size, 0, (pending_samples + CHUNK - 1) / CHUNK)) {
        active = 0;
        return FAILED;
    }
    slice_mask = (1 << LIVE_SLICES) - 1;
    return pyro_commit();
}
