// Live sender. Takes NV12 pictures from the shared capture ring and sends framed UDP.
// The arguments match gpu-shared and x264-shared, so the same worker starts it:
//   RING frames://IPV4:PORT FPS MBPS THREADS PRESET TUNE SECONDS [OPTIONS]
// THREADS, PRESET, TUNE and OPTIONS are ignored. Stream format: live.h.
#define _GNU_SOURCE
#define EMBED_SHADERS
#include "../gpu-mpeg2/vk-common.h"
#include "rans.h"
#include "layout.h"
#include "rate.h"
#include "vk.h"
#include "encode.h"
#include "live.h"
#include "tile-maps.h"
#include "../x264-shared/frame-ring.h"
#include "../x264-shared/capture-timing.h"
#include "../jpeg-tiles/pacer.h"
#include "../x264-shared/realtime.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/futex.h>
#include <netinet/in.h>
#include <poll.h>
#include <semaphore.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

// GPU buffers are free once packed, so sending a large picture does not hold up the next.
enum { CAPTURE_THREADS = 32, SLOTS = 2, QUEUED = 3, PACKET = 1200, WARMUP_US = 8000000, WINDOW = 128,
       SLICES = LIVE_SLICES };

static volatile sig_atomic_t interrupted;
static int capture_timing;
static int compact_maps;
static int wave = WAVE_HAAR_53;
static void stop(int number) { (void)number; interrupted = 1; }

// One picture moves through capture, GPU, packing and sending in order.
static struct picture {
    uint64_t capture_us, started_us, coded_us;
    float step, moved;
    double prepare, gpu, pack;
    double dispatch_ms[DWT_DISPATCHES];
    size_t size;
    // Each slice holds a run of blocks and is sent once its last block is packed,
    // while later ones are still being packed.
    struct slice {
        uint8_t *data;
        size_t size;
        sem_t ready;
    } slices[SLICES];
} pictures[QUEUED];
static struct picture *packing;
static atomic_int unpacked[SLICES];
static int recovery = 6; // Phases per picture after a loss, for about 0.17 s.
static int realtime = 1; // PYRO_RT=0 keeps normal priority.
static sem_t empty, gpu_free, submitted, coded;
static int total = -1; // Pictures submitted once capture has ended.
static pthread_mutex_t rate_lock = PTHREAD_MUTEX_INITIALIZER;
static float next_step = 14;
static int udp = -1;
static struct pacer pacer;
static int lost = -1; // Newest picture the receiver reported a loss at.
static unsigned skipped, failures;

static void wait_for(sem_t *s)
{
    while (sem_wait(s)) {}
}

static void pad_nv12(const uint8_t *restrict in, uint8_t *restrict out)
{
    for (int c = 0; c < 2; c++) {
        const struct params p = param[0][c];
        const int w = width >> c, h = height >> c, chroma = p.w * p.h;
        for (int y = 0; y < p.h; y++, out += p.w) {
            const uint8_t *s = in + (y < h ? y : h - 1) * width;
            if (!c) {
                memcpy(out, s, w);
                memset(out + w, s[w - 1], p.w - w);
                continue;
            }
            uint8_t *u = out, *v = out + chroma;
            int x = 0;
#ifdef __ARM_NEON
            for (; x + 16 <= w; x += 16) {
                uint8x16x2_t uv = vld2q_u8(s + 2 * x);
                vst1q_u8(u + x, uv.val[0]);
                vst1q_u8(v + x, uv.val[1]);
            }
#endif
            for (; x < w; x++) {
                u[x] = s[2 * x];
                v[x] = s[2 * x + 1];
            }
            memset(u + w, u[w - 1], p.w - w);
            memset(v + w, v[w - 1], p.w - w);
        }
        in += width * height;
    }
}

static int block_count(void) { return (samples + CHUNK - 1) / CHUNK; }
static int first_block(int slice) { return slice * block_count() / SLICES; }

// Runs on whichever thread packs a block. The last one in a slice assembles it.
static void finish_block(int j)
{
    int k = SLICES - 1;
    while (j < first_block(k))
        k--;
    if (atomic_fetch_sub(unpacked + k, 1) != 1)
        return;
    struct slice *s = packing->slices + k;
    uint8_t *out = s->data + (k ? 0 : sizeof(struct live_header)); // Already written.
    for (int i = first_block(k); i < first_block(k + 1); i++) {
        const struct job *a = jobs + i;
        if (compact_maps) {
            out = write_tile_maps(out, a->mask, a->predict);
        } else {
            memcpy(out, a->mask, sizeof(a->mask));
            out += sizeof(a->mask);
            memcpy(out, a->predict, sizeof(a->predict));
            out += sizeof(a->predict);
        }
        memcpy(out, &a->pkt.size, 4);
        out += 4;
        if (a->pkt.size) // pack() leaves begin alone for an empty block.
            memcpy(out, a->pkt.begin, a->pkt.size);
        out += a->pkt.size;
    }
    s->size = out - s->data;
    sem_post(&s->ready);
}

static void *pack_all(void *unused)
{
    (void)unused;
    // Helpers inherit this.
    if (realtime)
        rt_set_fifo(0, RT_ENCODER_PRIORITY, 0, "packing");
    packed = finish_block;
    pthread_t helpers[2];
    pthread_barrier_init(&begin, NULL, 3);
    pthread_barrier_init(&end, NULL, 3);
    for (int i = 0; i < 2; i++)
        pthread_create(helpers + i, NULL, worker, NULL);
    int recovering = 0, recovered = -1, previous_phase = 0;
    for (int n = 0;; n++) {
        wait_for(&submitted);
        if (__atomic_load_n(&total, __ATOMIC_ACQUIRE) == n)
            break;
        struct picture *p = pictures + n % QUEUED;
        struct slot *s = frames + n % SLOTS;
        p->gpu = finish(s, p->dispatch_ms);
        const double t = now_ms();
        // After a loss, send every tile whole within a few pictures, not a second.
        const int report = __atomic_load_n(&lost, __ATOMIC_ACQUIRE);
        if (!recovering && report > recovered) {
            recovering = REFRESH / recovery;
            recovered = n;
            fprintf(stderr, "Loss reported at picture %d; refreshing from %d\n", report, n);
        }
        refreshed = recovering ? recovery : 1;
        recovering -= recovering > 0;
        phase = previous_phase;
        previous_phase = (phase + refreshed) % REFRESH;
        skip = n ? 3 : 1;
        current = s->levels;
        packing = p;
        for (int k = 0; k < SLICES; k++)
            atomic_store(unpacked + k, first_block(k + 1) - first_block(k));
        atomic_store(&next, 0);
        const unsigned flags = (n ? 0 : LIVE_WHOLE) | (compact_maps ? LIVE_COMPACT_MAPS : 0);
        const struct live_header h = {LIVE_MAGIC, width, height, wave, flags, p->step};
        memcpy(p->slices[0].data, &h, sizeof(h));
        pthread_barrier_wait(&begin);
        process();
        pthread_barrier_wait(&end);

        unsigned sent = 0, all = 0;
        for (int j = 0; j < block_count(); j++) {
            sent += jobs[j].sent;
            all += jobs[j].all;
        }
        p->size = 0;
        for (int k = 0; k < SLICES; k++)
            p->size += p->slices[k].size;
        pthread_mutex_lock(&rate_lock);
        next_step = rate_end(next_step, p->step, p->moved, p->size, sent, all);
        pthread_mutex_unlock(&rate_lock);
        p->pack = now_ms() - t;
        sem_post(&gpu_free);
        p->coded_us = ring_now_us();
        sem_post(&coded);
    }
    current = NULL;
    pthread_barrier_wait(&begin);
    for (int i = 0; i < 2; i++)
        pthread_join(helpers[i], NULL);
    sem_post(&pictures[total % QUEUED].slices[0].ready);
    return NULL;
}

static int send_slice(const struct slice *p, uint32_t number, uint32_t index, const struct capture_stages *stages)
{
    int ok = 1;
    uint64_t first_sent = 0;
    for (size_t at = 0; at < p->size; at += PACKET) {
        const size_t length = p->size - at < PACKET ? p->size - at : PACKET;
        uint32_t header[] = {htonl(number), htonl(0x80000000u | index << 28 | p->size), htonl(at)};
        uint32_t stamp[CAPTURE_STAMP_WORDS];
        const size_t extra = capture_timing_size(stages, p->size - at);
        struct iovec parts[] = {{header, sizeof(header)}, {p->data + at, length}, {stamp, extra}};
        const struct msghdr message = {.msg_iov = parts, .msg_iovlen = extra ? 3 : 2};
        pacer_wait(&pacer, sizeof(header) + length + extra);
        if (!at)
            first_sent = ring_now_us();
        if (extra)
            capture_timing_fill(stamp, stages, first_sent);
        for (int attempt = 0; sendmsg(udp, &message, 0) < 0; attempt++) {
            if ((errno != EAGAIN && errno != ENOBUFS && errno != EINTR) || attempt == 200) {
                ok = 0;
                break;
            }
            usleep(200);
        }
    }
    return ok;
}

struct series { float v[WINDOW]; int n; };
static void add(struct series *s, double v)
{
    if (s->n < WINDOW)
        s->v[s->n++] = v;
}
static int compare(const void *a, const void *b)
{
    const float x = *(const float *)a, y = *(const float *)b;
    return (x > y) - (x < y);
}
static const char *ranks(struct series *s, char *text)
{
    qsort(s->v, s->n, sizeof(float), compare);
    sprintf(text, "%.1f/%.1f/%.1f", s->v[(s->n - 1) / 2], s->v[(s->n - 1) * 95 / 100], s->v[s->n - 1]);
    s->n = 0;
    return text;
}

static void *send_all(void *unused)
{
    (void)unused;
    static struct series prepare, gpu_times, pack_times, encode, wire, latency;
    static struct series dispatch[DWT_DISPATCHES];
    if (realtime)
        rt_set_fifo(0, RT_IO_PRIORITY, 0, "sending");
    // Loopback packets wait in a queue per CPU. If this thread moved, later packets could
    // overtake earlier ones on their way to the relay, and the player drops late ones.
    if (!getenv("PYRO_NO_PIN")) {
        cpu_set_t one;
        CPU_ZERO(&one);
        CPU_SET(sched_getcpu(), &one);
        if (sched_setaffinity(0, sizeof(one), &one))
            perror("Could not keep the sending thread on one CPU");
    }
    uint64_t window = ring_now_us(), bytes = 0;
    size_t largest = 0;
    unsigned count = 0;
    for (int n = 0;; n++) {
        struct picture *p = pictures + n % QUEUED;
        uint64_t start = 0;
        int ok = 1;
        for (int k = 0; k < SLICES; k++) {
            wait_for(&p->slices[k].ready);
            if (!k) {
                if (__atomic_load_n(&total, __ATOMIC_ACQUIRE) == n)
                    return NULL;
                start = ring_now_us();
            }
            // Slice zero is sent as soon as it is packed, before the rest of
            // the picture is coded, so its readiness ends the encode stage.
            struct capture_stages stages = {p->capture_us, p->started_us, start};
            ok &= send_slice(p->slices + k, n + 1, k, k == 0 && capture_timing ? &stages : NULL);
        }
        failures += !ok;
        wait_for(&coded); // The packing thread is done with this picture.
        const uint64_t now = ring_now_us();
        add(&prepare, p->prepare);
        add(&gpu_times, p->gpu);
        if (profile_dwt)
            for (int i = 0; i < DWT_DISPATCHES; i++)
                add(&dispatch[i], p->dispatch_ms[i]);
        add(&pack_times, p->pack);
        add(&encode, (p->coded_us - p->capture_us) / 1e3);
        add(&wire, (now - start) / 1e3);
        add(&latency, (now - p->capture_us) / 1e3);
        bytes += p->size;
        largest = p->size > largest ? p->size : largest;
        count++;
        const float step = p->step;
        sem_post(&empty);
        if (now - window < 1000000)
            continue;
        char t[6][48];
        const double seconds = (now - window) / 1e6;
        fprintf(stderr, "Wavelet: fps=%.1f skipped=%u mbps=%.1f largest=%zuKB step=%.1f | p50/p95/max ms: prepare=%s gpu=%s pack=%s "
                "capture_to_coded=%s send=%s capture_to_sent=%s | failures=%u\n",
                count / seconds, __atomic_exchange_n(&skipped, 0, __ATOMIC_RELAXED), bytes * 8 / seconds / 1e6,
                largest / 1000, step, ranks(&prepare, t[5]), ranks(&gpu_times, t[0]), ranks(&pack_times, t[1]), ranks(&encode, t[2]), ranks(&wire, t[3]),
                ranks(&latency, t[4]), failures);
        if (profile_dwt) {
            fprintf(stderr, "Wavelet GPU intervals (p50/p95/max ms):");
            for (int i = 0; i < DWT_DISPATCHES; i++)
                fprintf(stderr, " L%d%c=%s", 1 + i / PLANES, "YUV"[i % PLANES], ranks(&dispatch[i], t[0]));
            fputc('\n', stderr);
        }
        window = now;
        bytes = largest = count = 0;
    }
}

// Raises the capture process that writes our ring. If it is held up, the TV replaces
// the picture during the copy and capture has to discard it. Runs at normal priority,
// because a source switch starts a new process and finding it means reading /proc.
static void *raise_capture(void *path)
{
    pid_t raised = 0;
    for (;; usleep(500000)) {
        char name[64], text[512];
        snprintf(name, sizeof(name), "/proc/%d", (int)raised);
        if (raised && !access(name, F_OK))
            continue;
        raised = 0;
        DIR *all = opendir("/proc");
        for (struct dirent *e; all && !raised && (e = readdir(all));) {
            const pid_t pid = atoi(e->d_name);
            snprintf(name, sizeof(name), "/proc/%d/cmdline", (int)pid);
            if (pid <= 0 || !rt_read(name, text, sizeof(text)))
                continue;
            const size_t length = strlen(text);
            if (length < 7 || length + 1 >= sizeof(text) || strcmp(text + length - 7, "woscapd") ||
                strcmp(text + length + 1, path))
                continue;
            snprintf(name, sizeof(name), "/proc/%d/task", (int)pid);
            DIR *tasks = opendir(name);
            int count = 0;
            for (struct dirent *t; tasks && (t = readdir(tasks)) && count < CAPTURE_THREADS;) {
                const pid_t tid = atoi(t->d_name);
                if (tid > 0 && sched_getscheduler(tid) == SCHED_OTHER)
                    count += rt_set_fifo(tid, RT_IO_PRIORITY, SCHED_RESET_ON_FORK, "capture");
            }
            if (tasks)
                closedir(tasks);
            raised = pid;
            fprintf(stderr, "Real-time priority for %d capture threads\n", count);
        }
        if (all)
            closedir(all);
    }
    return NULL;
}

static struct frame_slot *latest_frame(struct frame_ring *ring, uint32_t last)
{
    struct frame_slot *best = NULL;
    for (int i = 0; i < RING_SLOTS; i++) {
        struct frame_slot *slot = &ring->slots[i];
        if (!ring_claim(slot, RING_READY, RING_READING))
            continue;
        const uint32_t number = ring_load(&slot->sequence);
        struct frame_slot *drop = slot;
        if (number > last) {
            drop = best;
            best = slot;
            last = number;
        }
        if (drop)
            ring_store(&drop->state, RING_FREE);
    }
    return best;
}

static struct frame_ring *open_ring(const char *path)
{
    const int fd = open(path, O_RDWR | O_NOFOLLOW | O_CLOEXEC);
    struct stat info;
    if (fd < 0 || fstat(fd, &info) || !S_ISREG(info.st_mode) || info.st_size ||
        ftruncate(fd, sizeof(struct frame_ring)) || fchmod(fd, 0666)) {
        fprintf(stderr, "Cannot prepare ring %s: %s\n", path, strerror(errno));
        return NULL;
    }
    struct frame_ring *ring = mmap(NULL, sizeof(*ring), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    return ring == MAP_FAILED ? NULL : ring;
}

static int open_socket(const char *url)
{
    char host[64];
    int port = 0;
    struct sockaddr_in address = {.sin_family = AF_INET};
    if (sscanf(url, "frames://%63[0-9.]:%d", host, &port) != 2 || port < 1 || port > 65535 ||
        inet_pton(AF_INET, host, &address.sin_addr) != 1)
        return 0;
    address.sin_port = htons(port);
    udp = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (udp < 0 || connect(udp, (const struct sockaddr *)&address, sizeof(address)) < 0)
        return 0;
    const int buffer = 4 << 20, on = 1;
    if (setsockopt(udp, SOL_SOCKET, SO_SNDBUFFORCE, &buffer, sizeof(buffer)))
        setsockopt(udp, SOL_SOCKET, SO_SNDBUF, &buffer, sizeof(buffer));
    setsockopt(udp, IPPROTO_IP, IP_RECVERR, &on, sizeof(on));
    pacer_init(&pacer, 82);
    return 1;
}

static void read_reports(void)
{
    uint32_t number;
    for (int i = 0; i < 16; i++)
        if (recv(udp, &number, sizeof(number), MSG_DONTWAIT) == sizeof(number)) {
            const int n = (int)ntohl(number) - 1;
            if (n > lost)
                __atomic_store_n(&lost, n, __ATOMIC_RELEASE);
        }
}

int main(int argc, char **argv)
{
    if (argc != 9 && argc != 10)
        return 2;
    const int fps = atoi(argv[3]), seconds = atoi(argv[8]);
    const double mbps = atof(argv[4]);
    const char *transform = getenv("PYRO_FIRST_LEVEL");
    if (transform && !strcmp(transform, "53"))
        wave = WAVE_53;
    else if (transform && strcmp(transform, "haar")) {
        fprintf(stderr, "PYRO_FIRST_LEVEL must be 53 or haar.\n");
        return 2;
    }
    capture_timing = capture_timing_enabled();
    const char *maps = getenv("PYRO_COMPACT_MAPS");
    compact_maps = maps && atoi(maps);
    const char *rt = getenv("PYRO_RT");
    realtime = !rt || atoi(rt);
    recovery = fps == 30 ? 12 : 6;
    if ((fps != 30 && fps != 60) || mbps < 1 || mbps > 100 || seconds < 1 || !open_socket(argv[2]))
        return 2;
    // Capture starts once the ring exists, so create it before the slow GPU setup.
    struct frame_ring *ring = open_ring(argv[1]);
    if (!ring)
        return 1;
    ring_store(&ring->magic, RING_MAGIC);
    width = RING_WIDTH;
    height = RING_HEIGHT;
    init_models();
    layout(next_step, wave);
    setup(wave);
    rate.target = mbps * 1e6 / 8 / fps;
    previous = calloc(samples, 1);
    if (!previous)
        return 1;
    for (int i = 0; i < QUEUED; i++) {
        // Room for the worst case of every block. Pages are only used once touched.
        for (int k = 0; k < SLICES; k++) {
            struct slice *s = pictures[i].slices + k;
            s->data = malloc(sizeof(struct live_header) +
                             (first_block(k + 1) - first_block(k)) *
                             (TILE_MAP_PACKET_MAX + 4 + sizeof(jobs[0].pkt.words)));
            if (!s->data)
                return 1;
            sem_init(&s->ready, 0, 0);
        }
    }
    sem_init(&empty, 0, QUEUED);
    sem_init(&gpu_free, 0, SLOTS);
    sem_init(&submitted, 0, 0);
    sem_init(&coded, 0, 0);
    fprintf(stderr, "Wavelet sender ready on %s: %dx%d fps=%d mbps=%g\n", properties.deviceName, width, height, fps, mbps);
    signal(SIGINT, stop);
    signal(SIGTERM, stop);
    pthread_t packer, sender;
    if (realtime && !getenv("PYRO_NO_CAPTURE_RT")) {
        pthread_t raiser;
        pthread_create(&raiser, NULL, raise_capture, argv[1]);
        pthread_detach(raiser);
    }
    pthread_create(&packer, NULL, pack_all, NULL);
    pthread_create(&sender, NULL, send_all, NULL);

    if (realtime)
        rt_set_fifo(0, RT_ENCODER_PRIORITY, 0, "preparing");
    const uint64_t startup = ring_now_us();
    uint64_t first = 0;
    uint32_t last = 0;
    int n = 0, holding = 0;
    while (!interrupted && !ring_load(&ring->stopped)) {
        if (!holding) {
            wait_for(&empty);
            wait_for(&gpu_free);
        }
        holding = 1;
        const uint64_t now = ring_now_us();
        if (first ? now - first >= (uint64_t)seconds * 1000000 : now - startup > WARMUP_US)
            break;
        const uint32_t wake = ring_load(&ring->wake);
        struct frame_slot *slot = latest_frame(ring, last);
        if (!slot) {
            const struct timespec delay = {0, 20000000};
            syscall(SYS_futex, &ring->wake, FUTEX_WAIT, wake, &delay, NULL, 0);
            continue;
        }
        const uint32_t sequence = slot->sequence;
        if (first && sequence > last + 1)
            __atomic_fetch_add(&skipped, sequence - last - 1, __ATOMIC_RELAXED);
        first = first ? first : now;
        last = sequence;
        read_reports();
        struct picture *p = pictures + n % QUEUED;
        p->capture_us = slot->capture_us;
        p->moved = motion(slot->data);
        pthread_mutex_lock(&rate_lock);
        p->step = next_step = rate_begin(next_step, p->moved);
        pthread_mutex_unlock(&rate_lock);
        layout(p->step, wave);
        pad_nv12(slot->data, frames[n % SLOTS].pixels);
        ring_store(&slot->state, RING_FREE);
        p->started_us = ring_now_us(); // the GPU takes the picture from here
        submit(frames + n % SLOTS, NULL);
        p->prepare = (ring_now_us() - p->capture_us) / 1e3;
        n++;
        holding = 0;
        sem_post(&submitted);
    }
    __atomic_store_n(&total, n, __ATOMIC_RELEASE);
    sem_post(&submitted);
    pthread_join(packer, NULL);
    pthread_join(sender, NULL);
    vkDeviceWaitIdle(device);
    fprintf(stderr, "Wavelet sender finished: pictures=%d ring_dropped=%u failures=%u\n", n, ring_load(&ring->dropped), failures);
    return n ? 0 : 1;
}
