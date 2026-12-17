// Live GPU H.264 sender. Takes NV12 from the shared capture ring and sends
// framed UDP. The arguments match x264-shared, so the same runner starts it:
//   RING frames://IPV4:PORT FPS MBPS THREADS PRESET TUNE SECONDS [OPTIONS]
// PRESET and TUNE are ignored. OPTIONS is a colon-separated list: qp=N sets the
// best quality used (12-42, default 24; the launchers pass 14); refresh=N sets
// error recovery: 0 off, 1 constant, 2 (default) when the receiver reports a loss by
// sending back the 4-byte sequence number of the newest picture; half=0 limits motion to whole pixels, which saves about 3 ms of GPU time.
// stamps=1 times every GPU stage, for the motion, luma and chroma columns of the log;
// without it they read 0, since timestamps between stages can serialize the GPU.
// latency=N caps each picture at what CPU entropy coding and the paced send
// handle in N ms together (default 0, off; rejected as too soft at 20). The bitrate still
// sets the quality of easier scenes; the cap raises QP in busy ones.
#define EMBED_SHADERS
#include "gpu-encoder.h"
#include "../x264-shared/frame-ring.h"
#include "../x264-shared/capture-timing.h"
#include "../x264-shared/gpu-input.h"
#include "../jpeg-tiles/pacer.h"
#include <arpa/inet.h>
#include <linux/futex.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>

_Static_assert(RING_WIDTH == TV_WIDTH && RING_HEIGHT == TV_HEIGHT, "capture and encoder sizes must match");
_Static_assert((int)GPU_INPUT_SLOTS == (int)SLOTS, "capture fills the encoder's slots in order");

static volatile sig_atomic_t interrupted;
static void stop(int signal_number) { (void)signal_number; interrupted = 1; }

enum { SAMPLES = 128, QUEUE = 3, CHUNK = 1200 };
struct series { float v[SAMPLES]; int count; };

static void add(struct series *s, double v)
{
    if (s->count < SAMPLES)
        s->v[s->count++] = (float)v;
}

static int compare(const void *a, const void *b)
{
    const float x = *(const float *)a, y = *(const float *)b;
    return (x > y) - (x < y);
}

static const char *ranks(struct series *s, char *text, size_t size)
{
    qsort(s->v, (size_t)s->count, sizeof(float), compare);
    if (s->count)
        snprintf(text, size, "%.1f/%.1f/%.1f", s->v[(s->count - 1) / 2], s->v[(s->count - 1) * 95 / 100], s->v[s->count - 1]);
    else
        snprintf(text, size, "-");
    s->count = 0;
    return text;
}

// Encoded pictures wait here in order. None is ever dropped, because later
// pictures depend on it; a slow link delays picking the next capture instead.
struct unit {
    struct slice_batch batch;
    sem_t coded;
    bool end;
    size_t size;
    uint64_t capture_us, started_us, coded_us;
    int qp, saving;
    double gpu[END + 1], entropy, encode;
};
static bool early_slices, capture_timing;
_Static_assert(SLICES == 6, "slice framing v1 carries six slices");
static struct unit units[QUEUE];
static sem_t filled, room;
static int udp = -1;
static struct pacer pacer;
static uint32_t sent_sequence;
static unsigned retries, failures;
static uint64_t sent_total, bytes_total;
static uint32_t skipped;  // captures never encoded, since the last report
static uint64_t wait_us;  // time without a new capture, since the last report

static struct { uint64_t capture_us, started_us; struct frame_slot *direct; } in_flight[SLOTS];
static int submitted = -1;  // pictures submitted once capture ends, or -1
static struct rate_control rate;
static struct latency_cap cap;
static uint32_t capped;  // pictures whose QP the latency cap raised, since the last report
static int next_qp;

static bool send_part(const uint8_t *data, size_t size, uint32_t tag, const struct capture_stages *stages)
{
    bool ok = true;
    uint64_t first_sent = 0;
    for (size_t offset = 0; offset < size; offset += CHUNK) {
        const size_t length = size - offset < CHUNK ? size - offset : CHUNK;
        uint32_t header[] = {htonl(sent_sequence), htonl(tag | (uint32_t)size), htonl((uint32_t)offset)};
        uint32_t stamp[CAPTURE_STAMP_WORDS];
        const size_t extra = capture_timing_size(stages, size - offset);
        struct iovec vectors[] = {{header, sizeof(header)}, {(void *)(data + offset), length}, {stamp, extra}};
        const struct msghdr message = {.msg_iov = vectors, .msg_iovlen = extra ? 3 : 2};
        pacer_wait(&pacer, sizeof(header) + length + extra);
        if (!offset)
            first_sent = ring_now_us();
        if (extra)
            capture_timing_fill(stamp, stages, first_sent);
        for (int attempt = 0; sendmsg(udp, &message, 0) < 0; ++attempt) {
            if ((errno != EAGAIN && errno != ENOBUFS && errno != EINTR) || attempt == 200) {
                ok = false;
                break;
            }
            ++retries;
            struct pollfd wait = {.fd = udp, .events = POLLOUT};
            poll(&wait, 1, 1);
            usleep(200);
        }
    }
    return ok;
}

static void *send_all(void *unused)
{
    (void)unused;
    struct series total = {0}, motion = {0}, luma = {0}, chroma = {0}, entropy = {0}, encode = {0}, latency = {0}, gap = {0}, wire = {0};
    uint64_t window = ring_now_us(), last = 0, bytes = 0, qp_sum = 0, saving_sum = 0;
    unsigned count = 0;
    for (int n = 0;; ++n) {
        while (sem_wait(&filled)) {}
        struct unit *u = &units[n % QUEUE];
        if (u->end)
            return NULL;
        ++sent_sequence;
        uint64_t begin = 0;
        bool ok = true;
        if (early_slices) {
            for (int k = 0; k < SLICES; ++k) {
                while (sem_wait(&u->batch.available)) {}
                if (!k)
                    begin = ring_now_us();
                // One consumer. Each post guarantees at least one unsent bit.
                unsigned ready = __atomic_load_n(&u->batch.ready, __ATOMIC_ACQUIRE);
                unsigned i = (unsigned)__builtin_ctz(ready);
                __atomic_fetch_and(&u->batch.ready, ~(1u << i), __ATOMIC_RELAXED);
                // Slice zero leaves before the picture is fully coded: its own
                // readiness is the end of encoding here.
                struct capture_stages stages = {u->capture_us, u->started_us, begin};
                ok &= send_part(u->batch.data + i * (ACCESS_UNIT / SLICES), u->batch.sizes[i],
                                0x80000000u | (i << 28), i == 0 && capture_timing ? &stages : NULL);
            }
            while (sem_wait(&u->coded)) {}  // stats and rate control finished
        } else {
            begin = ring_now_us();
            struct capture_stages stages = {u->capture_us, u->started_us, u->coded_us};
            ok = send_part(u->batch.data, u->size, 0, capture_timing ? &stages : NULL);
        }
        if (!ok)
            ++failures;
        const uint64_t now = ring_now_us();
        ++count;
        ++sent_total;
        bytes += u->size;
        bytes_total += u->size;
        qp_sum += (uint64_t)u->qp;
        saving_sum += (uint64_t)u->saving;
        add(&total, u->gpu[END]);
        add(&motion, u->gpu[PYRAMID] + u->gpu[WIDE] + u->gpu[COARSE] + u->gpu[MOTION] + u->gpu[SMOOTH] + u->gpu[SMOOTH2]);
        add(&luma, u->gpu[LUMA]);
        add(&chroma, u->gpu[CHROMA]);
        add(&entropy, u->entropy);
        add(&encode, u->encode);
        add(&wire, (now - begin) / 1000.0);
        add(&latency, (now - u->capture_us) / 1000.0);
        if (last)
            add(&gap, (now - last) / 1000.0);
        last = now;
        sem_post(&room);
        if (now - window < 1000000)
            continue;
        const double seconds = (now - window) / 1e6;
        char t[9][40];
        fprintf(stderr, "GPU H.264: fps=%.1f skipped=%u mbps=%.1f qp=%.1f saving=%.1f | p50/p95/max ms: gpu=%s (motion=%s luma=%s chroma=%s) cpu=%s "
                "capture_to_coded=%s send=%s capture_to_sent=%s gap=%s | idle=%.0f%% retries=%u failures=%u "
                "cap=%.0fKB capped=%u\n",
                count / seconds, __atomic_exchange_n(&skipped, 0, __ATOMIC_RELAXED), (double)bytes * 8 / seconds / 1e6,
                (double)qp_sum / count, (double)saving_sum / count, ranks(&total, t[0], 40), ranks(&motion, t[6], 40),
                ranks(&luma, t[7], 40), ranks(&chroma, t[8], 40), ranks(&entropy, t[1], 40), ranks(&encode, t[2], 40),
                ranks(&wire, t[3], 40), ranks(&latency, t[4], 40), ranks(&gap, t[5], 40),
                (double)__atomic_exchange_n(&wait_us, 0, __ATOMIC_RELAXED) / seconds / 1e4, retries, failures,
                cap.budget_ms > 0 ? latency_bytes(&cap) / 1024 : 0, __atomic_exchange_n(&capped, 0, __ATOMIC_RELAXED));
        window = now;
        bytes = qp_sum = saving_sum = 0;
        count = 0;
    }
}

static void *finish_all(void *unused)
{
    (void)unused;
    for (int n = 0;; ++n) {
        while (sem_wait(&room)) {}
        struct unit *u = &units[n % QUEUE];
        // The submitting thread posts ready once more after the last picture.
        struct slot *s = &enc.slots[n % SLOTS];
        while (sem_wait(&s->ready)) {}
        if (__atomic_load_n(&submitted, __ATOMIC_ACQUIRE) == n) {
            u->end = true;
            sem_post(&filled);
            return NULL;
        }
        const uint64_t capture_us = in_flight[n % SLOTS].capture_us;
        const uint64_t started_us = in_flight[n % SLOTS].started_us;
        struct frame_slot *direct = in_flight[n % SLOTS].direct;
        const double done = encoder_wait_gpu(n);
        if (direct)
            ring_store(&direct->state, RING_FREE);
        u->capture_us = capture_us;
        u->started_us = started_us;
        if (early_slices) {
            enc.batch = &u->batch;
            sem_post(&filled);
        }
        const struct encoded e = encoder_finish(n, done);
        if (!early_slices) {
            // Trade buffers with the queue instead of copying the picture.
            uint8_t *spare = u->batch.data;
            u->batch.data = enc.access_unit;
            enc.access_unit = spare;
        }
        u->size = e.size;
        u->qp = e.qp;
        u->saving = e.saving;
        memcpy(u->gpu, e.gpu_ms, sizeof(u->gpu));
        u->entropy = e.coded_ms - e.gpu_done_ms;
        u->encode = e.coded_ms - (double)capture_us / 1000;
        u->coded_us = (uint64_t)(e.coded_ms * 1000);
        rate_update(&rate, e.size);
        latency_update(&cap, e.size, e.qp, u->entropy);
        const int rate_limit = rate_qp(&rate), latency_limit = latency_qp(&cap);
        if (latency_limit > rate_limit)
            __atomic_fetch_add(&capped, 1, __ATOMIC_RELAXED);
        int qp_next = latency_limit > rate_limit ? latency_limit : rate_limit;
        // Lower QP one step per picture at most when the cap is on, so that
        // a short easy stretch cannot send a busy picture at the floor.
        const int previous = __atomic_load_n(&next_qp, __ATOMIC_ACQUIRE);
        if (cap.budget_ms > 0 && qp_next < previous - 1)
            qp_next = previous - 1;
        __atomic_store_n(&next_qp, qp_next, __ATOMIC_RELEASE);
        sem_post(early_slices ? &u->coded : &filled);
    }
}

// Returns the newest picture the receiver reported a loss at, or -1. Sequence
// numbers 1 and 2 are the two copies of the headers.
static int reported_loss(void)
{
    uint32_t sequence;
    int newest = -1;
    for (int i = 0; i < 16; ++i)
        if (recv(udp, &sequence, sizeof(sequence), MSG_DONTWAIT) == sizeof(sequence)) {
            const int n = (int)(ntohl(sequence) - 3);
            newest = n > newest ? n : newest;
        }
    return newest;
}

static struct frame_slot *latest_frame(struct frame_ring *ring, uint32_t last)
{
    struct frame_slot *best = NULL;
    uint32_t newest = last;
    for (int i = 0; i < RING_SLOTS; ++i) {
        struct frame_slot *slot = &ring->slots[i];
        if (!ring_claim(slot, RING_READY, RING_READING))
            continue;
        const uint32_t number = ring_load(&slot->sequence);
        if (number > newest) {
            if (best)
                ring_store(&best->state, RING_FREE);
            best = slot;
            newest = number;
        } else {
            ring_store(&slot->state, RING_FREE);
        }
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

static bool open_socket(const char *url)
{
    char host[64];
    int port = 0;
    struct sockaddr_in address = {.sin_family = AF_INET};
    if (sscanf(url, "frames://%63[0-9.]:%d", host, &port) != 2 || port < 1 || port > 65535 ||
        inet_pton(AF_INET, host, &address.sin_addr) != 1) {
        fprintf(stderr, "The GPU sender needs a frames://IPV4:PORT destination (X264_TRANSPORT=frames).\n");
        return false;
    }
    address.sin_port = htons((uint16_t)port);
    udp = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (udp < 0 || connect(udp, (const struct sockaddr *)&address, sizeof(address)) < 0)
        return false;
    const int buffer = 4 * 1024 * 1024, on = 1;
    if (setsockopt(udp, SOL_SOCKET, SO_SNDBUFFORCE, &buffer, sizeof(buffer)))
        setsockopt(udp, SOL_SOCKET, SO_SNDBUF, &buffer, sizeof(buffer));
    // Without this, Linux reports success for datagrams its own queue dropped.
    setsockopt(udp, IPPROTO_IP, IP_RECVERR, &on, sizeof(on));
    pacer_init(&pacer, 92);
    return true;
}

int main(int argc, char **argv)
{
    if (argc != 9 && argc != 10)
        return 2;
    const int fps = atoi(argv[3]), threads = atoi(argv[5]), seconds = atoi(argv[8]);
    const double mbps = atof(argv[4]);
    int qp = 24, refresh = 2, half = 1, stamps = 0, latency = 0;
    bool direct = false;
    char options[256] = "";
    if (argc == 10)
        snprintf(options, sizeof(options), "%s", argv[9]);
    for (char *rest = options, *o; (o = strtok_r(rest, ":", &rest));) {
        if (!strcmp(o, "direct=1")) {
            direct = true;
            continue;
        }
        if (sscanf(o, "qp=%d", &qp) != 1 && sscanf(o, "refresh=%d", &refresh) != 1 &&
            sscanf(o, "half=%d", &half) != 1 && sscanf(o, "stamps=%d", &stamps) != 1 &&
            sscanf(o, "latency=%d", &latency) != 1) {
            fprintf(stderr, "Unknown GPU encoder option: %s\n", o);
            return 2;
        }
    }
    if ((fps != 30 && fps != 60) || mbps < 1 || threads < 1 || threads > SLICES || seconds < 1 || qp < MIN_QP || qp > MAX_QP ||
        latency < 0 || latency > 100)
        return 2;
    if (!open_socket(argv[2]))
        return 1;
    // The runner starts capture a second after launch, so create the ring before the
    // slow GPU setup. Captures until then are replaced by newer ones.
    struct frame_ring *ring = open_ring(argv[1]);
    if (!ring)
        return 1;
    ring_store(&ring->magic, RING_MAGIC);
    const double opening = now_ms();
    set_half(half != 0);
    capture_timing = capture_timing_enabled();
    const char *slices = getenv("H264_GPU_SLICES");
    early_slices = slices && !strcmp(slices, "true");
    const bool staging = getenv("H264_GPU_COPY") != NULL;
    if (direct && staging) {
        fprintf(stderr, "Direct GPU input requires DMA-BUF, without H264_GPU_COPY.\n");
        return 2;
    }
    encoder_open(NULL, threads, staging, false, fps);
    enc.stage_times = stamps != 0;  // timestamps can serialize work: off unless stamps=1
    if (direct) {
        int planes[GPU_INPUT_FDS];
        for (int slot = 0; slot < GPU_INPUT_SLOTS; ++slot)
            for (int plane = 0; plane < GPU_INPUT_PLANES; ++plane)
                planes[slot * GPU_INPUT_PLANES + plane] = enc.slots[slot].fd[plane];
        if (gpu_input_send(GPU_INPUT_FD, planes) != 0) {
            fprintf(stderr, "Cannot share GPU input buffers: %s\n", strerror(errno));
            return 1;
        }
        close(GPU_INPUT_FD);
    }
    rate = rate_open(mbps, fps, qp);
    next_qp = rate_qp(&rate);
    // Each datagram carries a 12-byte header and the pacer's packet overhead.
    cap = latency_open(latency, pacer.ns_per_byte / 1e6 * (CHUNK + 12 + PACER_PACKET_OVERHEAD) / CHUNK);
    for (int i = 0; i < QUEUE; ++i) {
        units[i].batch.data = malloc(ACCESS_UNIT);
        sem_init(&units[i].batch.available, 0, 0);
        sem_init(&units[i].coded, 0, 0);
    }
    sem_init(&filled, 0, 0);
    sem_init(&room, 0, QUEUE);

    fprintf(stderr, "GPU H.264 ready on %s in %.0f ms: fps=%d mbps=%g threads=%d qp=%d refresh=%d half=%d latency=%d slices=%d\n",
            properties.deviceName, now_ms() - opening, fps, mbps, threads, qp, refresh, half, latency, early_slices);
    signal(SIGINT, stop);
    signal(SIGTERM, stop);

    pthread_t finisher, sender;
    uint32_t last = 0;
    uint64_t first = 0;
    const uint64_t startup = ring_now_us();
    int n = 0, sweep = -1, sweep_start = -1;
    bool waiting = true;
    while (!interrupted && !ring_load(&ring->stopped)) {
        if (waiting)
            encoder_begin(n);
        waiting = false;
        const uint64_t now = ring_now_us();
        if (first ? now - first >= (uint64_t)seconds * 1000000 : now - startup > 8000000)
            break;
        const uint32_t wake = ring_load(&ring->wake);
        struct frame_slot *slot;
        if (direct) {
            // The producer fills the input images in the same order that the
            // encoder uses them. The finisher frees them after GPU completion.
            slot = &ring->slots[n % GPU_INPUT_SLOTS];
            if (!ring_claim(slot, RING_READY, RING_READING))
                slot = NULL;
        } else {
            slot = latest_frame(ring, last);
        }
        if (!slot) {
            const struct timespec delay = {0, 20000000};
            syscall(SYS_futex, &ring->wake, FUTEX_WAIT, wake, &delay, NULL, 0);
            __atomic_fetch_add(&wait_us, ring_now_us() - now, __ATOMIC_RELAXED);
            continue;
        }
        const uint32_t sequence = ring_load(&slot->sequence);
        if (!first) {
            first = now;
            // Everything depends on the grey reference, so send it twice.
            static uint8_t header[16384];
            for (int i = 0; i < 2; ++i) {
                const size_t size = write_headers(header);
                ++sent_sequence;
                send_part(header, size + write_grey_idr(header + size, i), 0, NULL);
            }
            pthread_create(&finisher, NULL, finish_all, NULL);
            pthread_create(&sender, NULL, send_all, NULL);
        } else if (sequence > last + 1) {
            __atomic_fetch_add(&skipped, sequence - last - 1, __ATOMIC_RELAXED);
        }
        last = sequence;
        in_flight[n % SLOTS].capture_us = slot->capture_us;
        in_flight[n % SLOTS].started_us = ring_now_us();
        if (direct) {
            in_flight[n % SLOTS].direct = slot;
        } else {
            encoder_load(n, slot->data);
            ring_store(&slot->state, RING_FREE);
        }
        // One sweep down the picture removes every error from before it started.
        const int lost = reported_loss();
        if (n && (refresh == 1 ? sweep < 0 : refresh == 2 && lost < n && lost >= sweep_start && lost >= 0)) {
            if (refresh == 2)
                fprintf(stderr, "Loss reported at picture %d; refreshing from %d\n", lost, n);
            sweep = 0;
            sweep_start = n;
        }
        encoder_submit(n, __atomic_load_n(&next_qp, __ATOMIC_ACQUIRE), sweep);
        if (sweep >= 0 && ++sweep == MB_H)
            sweep = -1;
        ++n;
        waiting = true;
    }
    const double wall = first ? (ring_now_us() - first) / 1e6 : 0;
    if (!n) {
        fprintf(stderr, "GPU H.264: no capture frames arrived\n");
        return 1;
    }
    if (waiting)
        encoder_begin(n);
    __atomic_store_n(&submitted, n, __ATOMIC_RELEASE);
    sem_post(&enc.slots[n % SLOTS].ready);
    pthread_join(finisher, NULL);
    pthread_join(sender, NULL);
    vkDeviceWaitIdle(device);
    fprintf(stderr, "GPU H.264 finished: captured=%u encoded=%d sent=%llu ring_replaced=%u ring_busy=%u wall=%.2fs fps=%.2f "
            "mbps=%.2f retries=%u failures=%u\n", ring_load(&ring->sequence), n, (unsigned long long)sent_total,
            ring_load(&ring->replaced), ring_load(&ring->dropped), wall, n / wall, (double)bytes_total * 8 / wall / 1e6,
            retries, failures);
    return 0;
}
