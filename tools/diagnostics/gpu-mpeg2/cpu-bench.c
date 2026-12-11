// CPU baseline: FFmpeg's MPEG-2 encoder on saved 1080p NV12 frames.
// cpu-bench INPUT.nv12 THREADS QSCALE FRAMES [OUTPUT.m2v]
// MOTION=zero skips motion search. PROFILE=FILE samples program counters at
// 1 ms of CPU time; resolve them with profile.py.
// Timings cover NV12 to planar conversion and encoding, not file I/O.
#define _GNU_SOURCE
#include <fcntl.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <ucontext.h>
#include <libavcodec/avcodec.h>
#include <libavutil/opt.h>
#ifdef __aarch64__
#include <arm_neon.h>
#endif

enum { W = 1920, H = 1080, FRAME = W * H * 3 / 2 };

static double now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static uintptr_t samples[65536];
static atomic_uint sample_count;

static void sample(int signal_number, siginfo_t *info, void *context)
{
    (void)signal_number;
    (void)info;
#ifdef __aarch64__
    const unsigned i = atomic_fetch_add(&sample_count, 1);
    if (i < 65536)
        samples[i] = (uintptr_t)((ucontext_t *)context)->uc_mcontext.pc;
#else
    (void)context;
#endif
}

static int compare(const void *a, const void *b)
{
    const double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static void keep(void *opaque, uint8_t *data)
{
    (void)opaque;
    (void)data;
}

// Luma is passed through; FFmpeg makes its own padded copy.
static void planar(AVFrame *f, const uint8_t *in)
{
    for (int y = 0; y < H / 2; ++y) {
        const uint8_t *uv = in + W * H + y * W;
        uint8_t *u = f->data[1] + y * f->linesize[1], *v = f->data[2] + y * f->linesize[2];
        int x = 0;
#ifdef __aarch64__
        for (; x < W / 2; x += 16) {
            const uint8x16x2_t p = vld2q_u8(uv + 2 * x);
            vst1q_u8(u + x, p.val[0]);
            vst1q_u8(v + x, p.val[1]);
        }
#endif
        for (; x < W / 2; ++x) {
            u[x] = uv[2 * x];
            v[x] = uv[2 * x + 1];
        }
    }
}

int main(int argc, char **argv)
{
    if (argc < 5)
        return 2;
    const int threads = atoi(argv[2]), q = atoi(argv[3]), frames = atoi(argv[4]);
    const int fd = open(argv[1], O_RDONLY);
    struct stat info;
    if (fd < 0 || fstat(fd, &info) || info.st_size < FRAME || frames < 2 || threads < 1 || q < 1)
        return 1;
    const int count = (int)(info.st_size / FRAME);
    const uint8_t *input = mmap(NULL, (size_t)count * FRAME, PROT_READ, MAP_PRIVATE | MAP_POPULATE, fd, 0);
    if (input == MAP_FAILED)
        return 1;
    FILE *out = argc > 5 ? fopen(argv[5], "wb") : NULL;
    const AVCodec *codec = avcodec_find_encoder(AV_CODEC_ID_MPEG2VIDEO);
    AVCodecContext *c = codec ? avcodec_alloc_context3(codec) : NULL;
    if (!c)
        return 1;
    c->width = W;
    c->height = H;
    c->pix_fmt = AV_PIX_FMT_YUV420P;
    c->time_base = (AVRational){1, 60};
    c->framerate = (AVRational){60, 1};
    c->gop_size = 600;
    c->max_b_frames = 0;
    c->thread_count = threads;
    c->thread_type = FF_THREAD_SLICE;
    c->slices = threads;
    c->flags |= AV_CODEC_FLAG_QSCALE | AV_CODEC_FLAG_LOW_DELAY;
    c->global_quality = q * FF_QP2LAMBDA;
    av_opt_set_int(c, "sc_threshold", 1000000000, AV_OPT_SEARCH_CHILDREN);
    if (getenv("MOTION") && av_opt_set(c, "motion_est", getenv("MOTION"), AV_OPT_SEARCH_CHILDREN) < 0)
        return 1;
    if (avcodec_open2(c, codec, NULL) < 0)
        return 1;
    AVFrame *f = av_frame_alloc();
    AVPacket *p = av_packet_alloc();
    f->format = c->pix_fmt;
    f->width = W;
    f->height = H;
    f->linesize[0] = W;
    f->linesize[1] = f->linesize[2] = W / 2;
    f->buf[0] = av_buffer_create((uint8_t *)input, (size_t)count * FRAME, keep, NULL, AV_BUFFER_FLAG_READONLY);
    f->buf[1] = av_buffer_alloc(W * H / 2);
    if (!f->buf[0] || !f->buf[1])
        return 1;
    f->data[1] = f->buf[1]->data;
    f->data[2] = f->data[1] + W * H / 4;
    double *encode = calloc((size_t)frames, sizeof(double)), convert = 0;
    size_t bytes = 0, largest = 0;
    int packets = 0;
    const char *profile = getenv("PROFILE");
    if (profile) {
        const struct sigaction action = {.sa_sigaction = sample, .sa_flags = SA_SIGINFO | SA_RESTART};
        const struct itimerval interval = {{0, 1000}, {0, 1000}};
        sigaction(SIGPROF, &action, NULL);
        setitimer(ITIMER_PROF, &interval, NULL);
    }
    for (int i = 0; i < frames; ++i) {
        // Forwards then backwards, so the loop has no scene cut.
        const int k = (i / count) % 2 ? count - 1 - i % count : i % count;
        const double start = now_ms();
        f->data[0] = (uint8_t *)input + (size_t)k * FRAME;
        planar(f, f->data[0]);
        const double converted = now_ms();
        f->pts = i;
        f->quality = c->global_quality;
        if (avcodec_send_frame(c, f) < 0)
            return 1;
        while (avcodec_receive_packet(c, p) >= 0) {
            if (packets++) {
                bytes += (size_t)p->size;
                if ((size_t)p->size > largest)
                    largest = (size_t)p->size;
            }
            if (out)
                fwrite(p->data, 1, (size_t)p->size, out);
            av_packet_unref(p);
        }
        encode[i] = now_ms() - start;
        convert += converted - start;
    }
    if (profile) {
        const struct itimerval off = {0};
        setitimer(ITIMER_PROF, &off, NULL);
        FILE *file = fopen(profile, "w");
        const unsigned n = atomic_load(&sample_count);
        for (unsigned i = 0; file && i < n && i < 65536; ++i)
            fprintf(file, "%lx\n", (unsigned long)samples[i]);
        if (file)
            fclose(file);
    }
    if (out)
        fclose(out);
    // Leave the first, intra picture out of the statistics.
    qsort(encode + 1, (size_t)frames - 1, sizeof(double), compare);
    printf("cpu-mpeg2 threads=%d q=%d frames=%d p50=%.2fms p95=%.2fms max=%.2fms convert=%.2fms "
           "mbps60=%.1f largest=%zuB\n", threads, q, packets, encode[1 + (frames - 2) / 2],
           encode[1 + (frames - 2) * 95 / 100], encode[frames - 1], convert / frames,
           bytes * 8.0 * 60 / (packets - 1) / 1e6, largest);
    return 0;
}
