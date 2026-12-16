enum { DEPTH = 4, PLANES = 3, MAX_JOBS = 512 };
enum { WAVE_53 = 53, WAVE_HAAR_53 = 54 };
struct params {
    int w, h, level, src, ll, base;
    float inv, hh, dc;
};
static struct params param[DEPTH][PLANES];
static int width, height, raw_bytes, samples, scratch;
static int band_size(struct params p) { return ((p.w + 31) / 32) * ((p.h + 31) / 32) * 256; }
static int align_up(int v, int n) { return (v + n - 1) / n * n; }
static void layout(float step, int wave)
{
    // Totals are stored once: the live sender reads samples from another thread.
    int coefs = 0, lows = 0, raw = 0;
    for (int c = 0; c < 3; c++) {
        int w = align_up(width >> (c != 0), 64), h = align_up(height >> (c != 0), 16), src = raw;
        raw += w * h;
        for (int l = 0; l < DEPTH; l++, w /= 2, h /= 2) {
            float unit = step * (c ? 1.4f : 1.f) / (1 << l);
            // 9/7 normalizes the low band to unity DC gain.
            float detail = wave == 97 ? unit : unit * 0.85f;
            // Coarse detail steps shrink with level. Without a floor, small steps
            // saturate the signed bytes on ordinary edges.
            float least = wave == 97 ? 1.f : 1.4f;
            float hh = fmaxf(least, detail * (wave == 97 ? 2.f : 1.6f));
            detail = fmaxf(least, detail);
            struct params p = {w,
                               h,
                               l,
                               src,
                               lows,
                               coefs,
                               1 / detail,
                               1 / hh,
                               1 / fmaxf(1.1f, unit * 0.45f)};
            param[l][c] = p;
            src = lows;
            lows += w * h / 4;
            coefs += band_size(p) * (l == DEPTH - 1 ? 4 : 3);
        }
    }
    assert(coefs <= CHUNK * MAX_JOBS);
    samples = coefs;
    scratch = lows;
    raw_bytes = raw;
}

static void pad(const uint8_t *input, uint8_t *dst)
{
    for (int c = 0; c < 3; c++) {
        struct params p = param[0][c];
        int w = width >> (c != 0), h = height >> (c != 0);
        for (int y = 0; y < p.h; y++) {
            const uint8_t *s = input + (y < h ? y : h - 1) * w;
            memcpy(dst, s, w);
            memset(dst + w, s[w - 1], p.w - w);
            dst += p.w;
        }
        input += w * h;
    }
}
