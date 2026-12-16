#ifdef NDEBUG
#error "This diagnostic requires runtime assertions"
#endif
#include "../gpu-mpeg2/vk-common.h"
#include "rans.h"
#include "layout.h"
#include "rate.h"
#include "vk.h"
#include "encode.h"

// "PWH2". PWH1 files used different quantizer steps.
enum { MAGIC = 0x32485750 };
struct header {
    unsigned magic, w, h, wave, frames, delta;
};
static void transfer(FILE *f, void *buf, size_t n, int writing)
{
    if (n && (writing ? fwrite(buf, 1, n, f) : fread(buf, 1, n, f)) != n) {
        fprintf(stderr, "short file or write error\n");
        exit(1);
    }
}
#ifndef __arm__
// Independent CPU inverse, with whole-sample symmetry at plane edges.
static void undo(float *a, int n, int pitch, int columns, int wave)
{
    if (wave == WAVE_HAAR_53) {
        for (int i = 0; i < n; i += 2)
            for (int x = 0; x < columns; x++) {
                float *low = &a[i * pitch + x], *high = &a[(i + 1) * pitch + x];
                *low -= 0.5f * *high;
                *high += *low;
            }
        return;
    }
    const float k = 1.230174104914001f;
    const float coef97[] = {-1.586134342f, -0.052980119f, 0.882911076f, 0.443506852f};
    const float coef53[] = {-0.5f, 0.25f};
    if (wave == 97)
        for (int i = 0; i < n; i += 2) {
            for (int x = 0; x < columns; x++) {
                a[i * pitch + x] *= k;
                a[(i + 1) * pitch + x] /= k;
            }
        }
    for (int j = wave == 97 ? 3 : 1; j >= 0; j--) {
        float f = wave == 97 ? coef97[j] : coef53[j];
        for (int i = 1 - (j & 1); i < n; i += 2) {
            int lo = i ? i - 1 : 1, hi = i + 1 < n ? i + 1 : i - 1;
            for (int x = 0; x < columns; x++)
                a[i * pitch + x] -= f * (a[lo * pitch + x] + a[hi * pitch + x]);
        }
    }
}

static void reconstruct(const int8_t *q, uint8_t *output, int wave)
{
    for (int c = 0; c < 3; c++) {
        int pitch = param[0][c].w;
        float *buf = calloc(pitch * param[0][c].h, sizeof(float));
        assert(buf);
        for (int l = DEPTH - 1; l >= 0; l--) {
            struct params p = param[l][c];
            int size = band_size(p);
            float deq[2][256];
            for (int i = 0; i < 256; i++) {
                int v = (int8_t)i;
                float f = v ? v + copysignf(0.24f, v) : 0;
                deq[0][i] = f / p.inv;
                deq[1][i] = f / p.hh;
            }
            for (int y = p.h / 2 - 1; y >= 0; y--)
                for (int x = p.w / 2 - 1; x >= 0; x--) {
                    int block = (y / 16) * ((p.w + 31) / 32) + x / 16;
                    const int8_t *v = q + p.base + block * 256 + 16 * (y % 16) + x % 16;
                    float *d = buf + 2 * y * pitch + 2 * x;
                    d[0] = l == DEPTH - 1 ? v[3 * size] / p.dc : buf[y * pitch + x];
                    d[1] = deq[0][(uint8_t)v[0]];
                    d[pitch] = deq[0][(uint8_t)v[size]];
                    d[pitch + 1] = deq[1][(uint8_t)v[2 * size]];
                }
            // Complete a lifting step across adjacent columns before the next step.
            const int transform = wave == WAVE_HAAR_53 && l > 0 ? WAVE_53 : wave;
            undo(buf, p.h, pitch, p.w, transform);
            for (int y = 0; y < p.h; y++)
                undo(buf + y * pitch, p.w, 1, 1, transform);
        }
        for (int y = 0; y < (height >> (c != 0)); y++)
            for (int x = 0; x < (width >> (c != 0)); x++) {
                int v = lrintf(buf[y * pitch + x] + 128.f);
                *output++ = v < 0 ? 0 : v > 255 ? 255 : v;
            }
        free(buf);
    }
}

// This verifier accepts only local benchmark files.
static void decode(FILE *f, FILE *raw)
{
    struct header h;
    transfer(f, &h, sizeof(h), 0);
    assert(h.magic == MAGIC && h.w <= 4096 && h.h <= 4096 && h.w && h.h);
    assert(!(h.w % 2) && !(h.h % 2) && h.delta <= 2 &&
           (h.wave == WAVE_53 || h.wave == WAVE_HAAR_53 || h.wave == 97));
    width = h.w;
    height = h.h;
    layout(1, h.wave);
    int8_t *q = calloc(samples, 1);
    uint8_t *output = malloc(raw_bytes);
    for (unsigned i = 0; i < h.frames; i++) {
        float step;
        transfer(f, &step, 4, 0);
        assert(isfinite(step) && step > 0 && step <= 1024);
        layout(step, h.wave);
        for (int off = 0; off < samples; off += CHUNK) {
            int n = samples - off < CHUNK ? samples - off : CHUNK;
            struct job *job = jobs;
            memset(job->mask, 0, sizeof(job->mask));
            memset(job->predict, 0, sizeof(job->predict));
            if (h.delta)
                transfer(f, job->mask, sizeof(job->mask), 0);
            if (h.delta == 2)
                transfer(f, job->predict, sizeof(job->predict), 0);
            transfer(f, &job->pkt.size, 4, 0);
            assert(job->pkt.size <= sizeof(job->pkt.words));
            job->pkt.begin = job->pkt.words;
            transfer(f, job->pkt.words, job->pkt.size, 0);
            int8_t compact[CHUNK];
            int m = 0;
            for (int j = 0; j < n; j += 256)
                if (!(job->mask[j / 2048] & (1u << ((j / 256) & 7))))
                    m += 256;
            unpack(compact, m, &job->pkt);
            m = 0;
            for (int j = 0; j < n; j += 256)
                if (!(job->mask[j / 2048] & (1u << ((j / 256) & 7)))) {
                    if (job->predict[j / 2048] & (1u << ((j / 256) & 7))) {
                        for (int k = 0; k < 256; k++)
                            q[off + j + k] = (int8_t)(q[off + j + k] + compact[m + k]);
                    } else
                        memcpy(q + off + j, compact + m, 256);
                    m += 256;
                }
        }
        reconstruct(q, output, h.wave);
        transfer(raw, output, width * height * 3 / 2, 1);
    }
    assert(fgetc(f) == EOF);
    free(output);
    free(q);
}
#endif

int main(int argc, char **argv)
{
    init_models();
#ifndef __arm__
    if (argc == 4 && !strcmp(argv[1], "decode")) {
        FILE *src = fopen(argv[2], "rb"), *dst = fopen(argv[3], "wb");
        assert(src && dst);
        decode(src, dst);
        fclose(src);
        return fclose(dst);
    }
#endif
    if (argc != 10) {
        fprintf(stderr,
                "usage: bench width height frames wave step skip target_bytes input.i420 out.pwh\n");
        return 1;
    }
    width = atoi(argv[1]);
    height = atoi(argv[2]);
    int count = atoi(argv[3]), wave = atoi(argv[4]), delta = atoi(argv[6]), target = atoi(argv[7]);
    float step = atof(argv[5]);
    assert(width > 0 && width <= 4096 && height > 0 && height <= 4096 && !(width % 2) && !(height % 2));
    assert(count > 0 && count <= 10000 && step > 0 && step <= 1024 &&
           (wave == WAVE_53 || wave == WAVE_HAAR_53 || wave == 97));
    assert(delta >= 0 && delta <= 2 && target >= 0);
    verify = getenv("VERIFY") != NULL;
    layout(step, wave);
    setup(wave);
    FILE *input = fopen(argv[8], "rb"), *out = fopen(argv[9], "wb");
    assert(input && out);
    int size = width * height * 3 / 2;
    uint8_t *raw = malloc(size);
    previous = calloc(samples, 1);
    pthread_t pool[2];
    pthread_barrier_init(&begin, NULL, 3);
    pthread_barrier_init(&end, NULL, 3);
    for (int i = 0; i < 2; i++)
        assert(!pthread_create(pool + i, NULL, worker, NULL));
    struct header h = {MAGIC, width, height, wave, count, delta};
    transfer(out, &h, sizeof(h), 1);
    unsigned long long total = sizeof(h);
    double gpu = 0, cpu = 0, latency = 0;
    double dispatch_totals[DWT_DISPATCHES] = {0};
    int peak = 0, copied = 0, over = 0, predicted = 0;
    float steps[2], moved[2];
    rate.target = target;
    double start = now_ms();
    for (int i = 0; i <= count; i++) {
        if (i < count) {
            if (fread(raw, 1, size, input) != (size_t)size) {
                assert(feof(input));
                rewind(input);
                transfer(input, raw, size, 0);
            }
            if (delta && target) {
                moved[i % 2] = motion(raw);
                step = rate_begin(step, moved[i % 2]);
            }
            layout(step, wave);
            steps[i % 2] = step;
            submit(frames + i % 2, raw);
        }
        if (!i)
            continue;
        int ix = (i - 1) % 2;
        struct slot *s = frames + ix;
        double dispatch_ms[DWT_DISPATCHES];
        gpu += finish(s, dispatch_ms);
        if (profile_dwt)
            for (int d = 0; d < DWT_DISPATCHES; d++)
                dispatch_totals[d] += dispatch_ms[d];
        double t = now_ms();
        current = s->levels;
        skip = delta ? (i == 1 ? 1 : delta + 1) : 0;
        phase = (i - 1) % REFRESH;
        atomic_store(&next, 0);
        pthread_barrier_wait(&begin);
        process();
        pthread_barrier_wait(&end);
        cpu += now_ms() - t;
        unsigned bytes = 4, sent = 0, all = 0;
        transfer(out, &steps[ix], 4, 1);
        for (int j = 0; j * CHUNK < samples; j++) {
            struct job *a = jobs + j;
            if (delta) {
                transfer(out, a->mask, sizeof(a->mask), 1);
                bytes += sizeof(a->mask);
            }
            if (delta == 2) {
                transfer(out, a->predict, sizeof(a->predict), 1);
                bytes += sizeof(a->predict);
            }
            predicted += a->predicted;
            transfer(out, &a->pkt.size, 4, 1);
            transfer(out, a->pkt.begin, a->pkt.size, 1);
            bytes += 4 + a->pkt.size;
            copied += a->copied;
            sent += a->sent;
            all += a->all;
        }
        if (target) {
            step = delta ? rate_end(step, steps[ix], moved[ix], bytes, sent, all)
                         : adjust(step, (float)bytes / target);
            if (getenv("TRACE"))
                fprintf(stderr, "%d bytes=%u step=%.2f moved=%.3f full=%.0f\n", i - 1, bytes, steps[ix],
                        delta ? moved[ix] : 1, rate.full);
            over += bytes > (unsigned)target;
        }
        total += bytes;
        if ((int)bytes > peak)
            peak = bytes;
        latency += now_ms() - s->start;
    }
    assert(!fclose(out));
    double elapsed = now_ms() - start;
    current = NULL;
    pthread_barrier_wait(&begin);
    for (int i = 0; i < 2; i++)
        pthread_join(pool[i], NULL);
    printf("%d frames wave=%d bytes=%.1f peak=%d over=%d skip=%.2f%% predict=%.2f%% gpu=%.3f cpu=%.3f "
           "latency=%.3f fps=%.2f\n",
           count, wave, (double)total / count, peak, over, 25600. * copied / samples / count,
           25600. * predicted / samples / count, gpu / count, cpu / count, latency / count,
           1000 * count / elapsed);
    if (profile_dwt) {
        for (int level = 0; level < DEPTH; level++) {
            const double *plane = dispatch_totals + level * PLANES;
            printf("DWT level %d mean ms: Y=%.3f U=%.3f V=%.3f\n",
                   level + 1, plane[0] / count, plane[1] / count, plane[2] / count);
        }
    }
    return 0;
}
