// Offline H.264 encoder: motion search, prediction, transform and reconstruction
// on the GPU (h264.glsl), entropy coding on the CPU (cavlc.h).
// gpu-h264 INPUT.nv12 SHADER_DIR [--frames N] [--qp QP] [--mbps N] [--refresh]
//          [--threads N] [--copy] [--fps N] [--rate-fps N] [--out FILE.h264] [--recon FILE.yuv]
//          [--lose N] [--search NAME=VALUE,...]
// --mbps raises QP above --qp to hold a bitrate. --refresh codes one macroblock
// row per picture without motion. --copy uploads through a staging buffer
// instead of a dma-buf. --fps delivers frames on a clock; the default is as fast
// as possible. --rate-fps is the picture rate --mbps assumes (default 60). --recon
// saves the GPU's I420 reference pictures at the built size (slow);
// a decoder must reproduce them exactly, after the grey first picture. --lose
// leaves picture N out of --out, to test recovery. --search overrides
// settings in gpu-encoder.h.
#include "gpu-encoder.h"
#include <sys/stat.h>

static const char *const names[] = {"input", "pyramid", "wide", "coarse", "search", "smooth", "smooth 2", "luma", "chroma", "intra"};
static int frames = 60, lose = -1;
static double *arrival, *submitted, *finished, *coded, *begun, *gpu_ms[END + 1];
static size_t *sizes;
static int *qps;
static FILE *out, *recon;
static struct rate_control rate;
static int next_qp;

static void *finish_all(void *unused)
{
    (void)unused;
    for (int n = 0; n < frames; ++n) {
        while (sem_wait(&enc.slots[n % SLOTS].ready)) {}
        const struct encoded e = encoder_finish(n, encoder_wait_gpu(n));
        finished[n] = e.gpu_done_ms;
        coded[n] = e.coded_ms;
        for (int i = 0; i <= END; ++i)
            gpu_ms[i][n] = e.gpu_ms[i];
        sizes[n] = e.size;
        qps[n] = e.qp;
        rate_update(&rate, e.size);
        __atomic_store_n(&next_qp, rate_qp(&rate), __ATOMIC_RELEASE);
        if (out && n != lose)
            fwrite(e.data, 1, e.size, out);
        if (recon) {
            fwrite(e.recon, 1, W * H, recon);
            fwrite(e.recon + W * PH, 1, W * H / 4, recon);
            fwrite(e.recon + W * PH + W / 2 * (PH / 2), 1, W * H / 4, recon);
            encoder_release(n);
        }
    }
    return NULL;
}

static int compare(const void *a, const void *b)
{
    const double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

// Skips the first pictures, which include warm-up and have no motion reference.
static void report(const char *name, const double *to, const double *from)
{
    const int skip = 3, count = frames - skip;
    double *v = malloc((size_t)count * sizeof(*v)), sum = 0;
    for (int i = 0; i < count; ++i)
        sum += v[i] = to[i + skip] - (from ? from[i + skip] : 0);
    qsort(v, (size_t)count, sizeof(*v), compare);
    printf("%-18s mean %6.2f  p50 %6.2f  p95 %6.2f  max %6.2f ms\n", name, sum / count, v[(count - 1) / 2],
           v[(count - 1) * 95 / 100], v[count - 1]);
    free(v);
}

int main(int argc, char **argv)
{
    bool copy = false, refresh = false;
    int qp = 24, threads = 3, fps = 0, rate_fps = 60;
    double mbps = 0;
    if (argc < 3)
        return 2;
    for (int i = 3; i < argc; ++i) {
        const char *v = i + 1 < argc ? argv[i + 1] : "";
        if (!strcmp(argv[i], "--copy")) { copy = true; continue; }
        if (!strcmp(argv[i], "--refresh")) { refresh = true; continue; }
        if (!strcmp(argv[i], "--frames")) frames = atoi(v);
        else if (!strcmp(argv[i], "--qp")) qp = atoi(v);
        else if (!strcmp(argv[i], "--mbps")) mbps = atof(v);
        else if (!strcmp(argv[i], "--threads")) threads = atoi(v);
        else if (!strcmp(argv[i], "--fps")) fps = atoi(v);
        else if (!strcmp(argv[i], "--rate-fps")) rate_fps = atoi(v);
        else if (!strcmp(argv[i], "--lose")) lose = atoi(v);
        else if (!strcmp(argv[i], "--search")) {
            char list[512];
            snprintf(list, sizeof(list), "%s", v);
            for (char *rest = list, *o; (o = strtok_r(rest, ",", &rest));) {
                char *value = strchr(o, '=');
                if (!value)
                    return 2;
                *value++ = 0;
                if (!strcmp(o, "half"))
                    set_half(atoi(value));
                else if (!strcmp(o, "saving"))  // fixed instead of automatic
                    enc.forced_saving = atoi(value) + 1;
                else
                    set_option(o, atoi(value));
            }
        }
        else if (!strcmp(argv[i], "--out")) out = fopen(v, "wb");
        else if (!strcmp(argv[i], "--recon")) recon = fopen(v, "wb");
        else return 2;
        ++i;
    }
    if (frames < 5 || frames > 5000 || qp < MIN_QP || qp > MAX_QP || threads < 1 || threads > SLICES || fps < 0 || rate_fps < 1 || mbps < 0)
        return 2;
    const int fd = open(argv[1], O_RDONLY);
    struct stat info;
    if (fd < 0 || fstat(fd, &info) || info.st_size < FRAME)
        return 1;
    const int count = (int)(info.st_size / FRAME);
    const uint8_t *input = mmap(NULL, (size_t)count * FRAME, PROT_READ, MAP_PRIVATE | MAP_POPULATE, fd, 0);
    if (input == MAP_FAILED)
        return 1;
    encoder_open(argv[2], threads, copy, recon != NULL, fps ? fps : rate_fps);
    enc.stage_times = getenv("GPU_STAGE_TIMES") == NULL || atoi(getenv("GPU_STAGE_TIMES")) != 0;
    rate = rate_open(mbps, rate_fps, qp);
    next_qp = rate_qp(&rate);

    double **const series[] = {&arrival, &submitted, &finished, &coded, &begun};
    for (size_t i = 0; i < sizeof(series) / sizeof(series[0]); ++i)
        *series[i] = calloc((size_t)frames, sizeof(double));
    for (int i = 0; i <= END; ++i)
        gpu_ms[i] = calloc((size_t)frames, sizeof(double));
    sizes = calloc((size_t)frames, sizeof(*sizes));
    qps = calloc((size_t)frames, sizeof(*qps));
    static uint8_t header[16384];
    size_t header_size = write_headers(header);
    header_size += write_grey_idr(header + header_size, 0);
    if (out)
        fwrite(header, 1, header_size, out);
    pthread_t finisher;
    pthread_create(&finisher, NULL, finish_all, NULL);

    const double begin_ms = now_ms() + 5;
    for (int n = 0; n < frames; ++n) {
        if (fps) {
            arrival[n] = begin_ms + n * 1000.0 / fps;
            const double delay = arrival[n] - now_ms();
            if (delay > 0)
                usleep((useconds_t)(delay * 1000));
        }
        encoder_begin(n);
        begun[n] = now_ms();
        if (!fps)
            arrival[n] = begun[n];
        encoder_load(n, input + (size_t)((n / count) % 2 ? count - 1 - n % count : n % count) * FRAME);
        encoder_submit(n, __atomic_load_n(&next_qp, __ATOMIC_ACQUIRE), refresh && n ? (n - 1) % MB_H : -1);
        submitted[n] = now_ms();
    }
    pthread_join(finisher, NULL);
    vkDeviceWaitIdle(device);
    if (out)
        fclose(out);
    if (recon)
        fclose(recon);

    printf("device=%s qp=%d mbps=%g refresh=%d threads=%d frames=%d %s fps=%d\n", properties.deviceName, qp, mbps,
           refresh, threads, frames, copy ? "copy" : "dmabuf", fps);
    for (int i = 0; i < END; ++i)
        report(names[i], gpu_ms[i], NULL);
    report("GPU total", gpu_ms[END], NULL);
    report("load and submit", submitted, begun);
    report("entropy coding", coded, finished);
    report("arrival to coded", coded, arrival);
    double *interval = calloc((size_t)frames, sizeof(double)), qp_sum = 0;
    size_t total = 0, largest = 0;
    int late = 0;
    for (int i = 1; i < frames; ++i) {
        interval[i] = coded[i] - coded[i - 1];
        total += sizes[i];
        qp_sum += qps[i];
        if (sizes[i] > largest)
            largest = sizes[i];
        late += fps && begun[i] - arrival[i] > 1;
    }
    report("frame interval", interval, NULL);
    printf("throughput=%.1ffps mbps60=%.2f mean_qp=%.1f first=%zuB largest=%zuB waited_for_slot=%d\n",
           (frames - 4) * 1000.0 / (coded[frames - 1] - coded[3]), (double)total * 8 * 60 / (frames - 1) / 1e6,
           qp_sum / (frames - 1), sizes[0], largest, late);
    return 0;
}
