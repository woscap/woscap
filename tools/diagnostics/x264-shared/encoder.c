#define _GNU_SOURCE
#include "frame-ring.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/futex.h>
#include <pthread.h>
#include <stdbool.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>

#include "capture-timing.h"
#include "pacer.h"
#include "realtime.h"
#include "timing-log.h"

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/mem.h>
#include <libavutil/opt.h>

#ifdef BENCH_KVAZAAR
#include <arm_neon.h>
#define BENCH_ENCODER "libkvazaar"
#define BENCH_NAME "Kvazaar"
#else
#include <libavutil/dict.h>
#include <libavutil/video_hint.h>
#include <x264.h>
#define BENCH_ENCODER "libx264"
#define BENCH_NAME "x264"
#endif

static volatile sig_atomic_t interrupted;
static void stop(int signal_number) { (void)signal_number; interrupted = 1; }

static bool enabled(const char *name)
{
    const char *value = getenv(name);
    return value && !strcmp(value, "1");
}

#ifndef BENCH_KVAZAAR
static bool unchanged_mb(const uint8_t *current, const uint8_t *previous, int x, int y)
{
    size_t offset = (size_t)y * RING_WIDTH + x;
    for (int row = 0; row < 16; ++row, offset += RING_WIDTH)
        if (memcmp(current + offset, previous + offset, 16))
            return false;
    offset = (size_t)RING_WIDTH * RING_HEIGHT + (size_t)(y / 2) * RING_WIDTH + x;
    for (int row = 0; row < 8; ++row, offset += RING_WIDTH)
        if (memcmp(current + offset, previous + offset, 16))
            return false;
    return true;
}

static int add_static_hints(AVFrame *frame, const uint8_t *previous, uint64_t *blocks)
{
    // Alternate unchanged/changed blocks are the worst case for the run count.
    AVVideoRect runs[((RING_WIDTH / 16 + 1) / 2) * (RING_HEIGHT / 16)];
    size_t count = 0;
    unsigned constant = 0;
    const uint8_t *current = frame->data[0];
    for (int y = 0; y + 16 <= RING_HEIGHT; y += 16) {
        int start = -1;
        for (int x = 0; x <= RING_WIDTH; x += 16) {
            if (x < RING_WIDTH && unchanged_mb(current, previous, x, y)) {
                if (start < 0)
                    start = x;
                ++constant;
            } else if (start >= 0) {
                runs[count++] = (AVVideoRect){start, y, x - start, 16};
                start = -1;
            }
        }
    }
    if (!count)
        return 0;
    AVVideoHint *hint = av_video_hint_create_side_data(frame, count);
    if (!hint)
        return AVERROR(ENOMEM);
    hint->type = AV_VIDEO_HINT_TYPE_CONSTANT;
    memcpy(av_video_hint_rects(hint), runs, count * sizeof(*runs));
    *blocks += constant;
    return 0;
}
#endif

static void release_slot(void *opaque, uint8_t *data)
{
    (void)data;
    struct frame_slot *slot = opaque;
    ring_store(&slot->state, RING_FREE);
}

static struct frame_slot *latest_frame(struct frame_ring *ring, uint32_t last, unsigned *stale)
{
    struct frame_slot *best = NULL;
    uint32_t newest = last;
    for (int i = 0; i < RING_SLOTS; ++i) {
        struct frame_slot *slot = &ring->slots[i];
        if (!ring_claim(slot, RING_READY, RING_READING))
            continue;
        uint32_t number = ring_load(&slot->sequence);
        if (number > newest) {
            if (best) {
                ring_store(&best->state, RING_FREE);
                ++*stale;
            }
            best = slot;
            newest = number;
        } else {
            ring_store(&slot->state, RING_FREE);
            ++*stale;
        }
    }
    return best;
}

struct stats {
    uint64_t first, end, submitted, muxed, bytes, handoff_sum, encode_sum, age_samples, age_sum;
    unsigned stale;
};

// Framed output: with a frames://IPV4:PORT destination each encoded access
// unit is sent whole, split into 1,200-byte fragments behind the 12-byte
// header used by the JPEG senders (sequence, total size, offset, all
// big-endian). The receiver knows each frame's size and decodes it as soon
// as the last fragment arrives. MPEG-TS cannot do that here: FFmpeg leaves
// the video PES length unset, so a demuxer only finds the end of a frame
// when the next one starts, one frame interval later.
struct framed {
    int udp;
    uint32_t sequence;
    struct pacer pacer;
    pthread_t thread;
    pthread_mutex_t mutex;
    pthread_cond_t ready;
    bool threaded, stopping;
    AVPacket *pending, *outgoing;
    struct capture_stages pending_stages;
    uint64_t age_sum, age_samples, wait_us;
    unsigned sent, send_failures;
    bool capture_timing; // append the stage times for the browser's latency chart
    uint64_t noted[8][2]; // recent pictures: capture time, encoder start
    unsigned noted_next;
};

static void *framed_worker(void *opaque);

static int framed_open(struct framed *f, const char *url)
{
    char host[64];
    int port = 0;
    if (sscanf(url, "frames://%63[0-9.]:%d", host, &port) != 2 || port < 1 || port > 65535)
        return AVERROR(EINVAL);
    struct sockaddr_in address = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port)};
    if (inet_pton(AF_INET, host, &address.sin_addr) != 1)
        return AVERROR(EINVAL);
    f->udp = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (f->udp < 0 || connect(f->udp, (const struct sockaddr *)&address, sizeof(address)) < 0)
        return AVERROR(errno);
    int buffer = 4 * 1024 * 1024;
    if (setsockopt(f->udp, SOL_SOCKET, SO_SNDBUFFORCE, &buffer, sizeof(buffer)) != 0)
        setsockopt(f->udp, SOL_SOCKET, SO_SNDBUF, &buffer, sizeof(buffer));
    pacer_init(&f->pacer, 92);
    if (enabled("X264_SYNC_SEND"))
        return 0;

    f->pending = av_packet_alloc();
    f->outgoing = av_packet_alloc();
    if (!f->pending || !f->outgoing)
        return AVERROR(ENOMEM);
    int rc = pthread_mutex_init(&f->mutex, NULL);
    if (rc)
        return AVERROR(rc);
    rc = pthread_cond_init(&f->ready, NULL);
    if (rc) {
        pthread_mutex_destroy(&f->mutex);
        return AVERROR(rc);
    }
    rc = pthread_create(&f->thread, NULL, framed_worker, f);
    if (rc) {
        pthread_cond_destroy(&f->ready);
        pthread_mutex_destroy(&f->mutex);
        return AVERROR(rc);
    }
    f->threaded = true;
    return 0;
}

static int framed_send(struct framed *f, const uint8_t *data, size_t size, const struct capture_stages *stages)
{
    enum { chunk = 1200 };
    uint64_t first_sent = 0;
    ++f->sequence;
    for (size_t offset = 0; offset < size; offset += chunk) {
        const size_t length = size - offset < chunk ? size - offset : chunk;
        uint32_t header[] = {htonl(f->sequence), htonl((uint32_t)size), htonl((uint32_t)offset)};
        uint32_t stamp[CAPTURE_STAMP_WORDS];
        const size_t extra = f->capture_timing ? capture_timing_size(stages, size - offset) : 0;
        struct iovec vectors[] = {{header, sizeof(header)}, {(void *)(data + offset), length}, {stamp, extra}};
        const struct msghdr message = {.msg_iov = vectors, .msg_iovlen = extra ? 3 : 2};
        pacer_wait(&f->pacer, sizeof(header) + length + extra);
        if (!offset)
            first_sent = ring_now_us();
        if (extra)
            capture_timing_fill(stamp, stages, first_sent);
        for (int attempt = 0;; ++attempt) {
            if (sendmsg(f->udp, &message, 0) >= 0)
                break;
            if ((errno == EAGAIN || errno == ENOBUFS || errno == EINTR) && attempt < 200) {
                struct pollfd wait = {.fd = f->udp, .events = POLLOUT};
                poll(&wait, 1, 1);
                continue;
            }
            return AVERROR(errno);
        }
    }
    return 0;
}

static void framed_send_packet(struct framed *f, AVPacket *packet, const struct capture_stages *stages)
{
    const uint64_t captured = stages->captured;
    if (framed_send(f, packet->data, (size_t)packet->size, stages) < 0)
        ++f->send_failures;
    else
        ++f->sent;
    const uint64_t now = ring_now_us();
    if (captured && now >= captured) {
        f->age_sum += now - captured;
        ++f->age_samples;
    }
    av_packet_unref(packet);
}

static void *framed_worker(void *opaque)
{
    struct framed *f = opaque;
    if (enabled("X264_RT"))
        rt_set_fifo(0, RT_IO_PRIORITY, 0, "UDP sender");
    pthread_mutex_lock(&f->mutex);
    for (;;) {
        while (!f->pending->buf && !f->stopping)
            pthread_cond_wait(&f->ready, &f->mutex);
        if (!f->pending->buf)
            break;
        const struct capture_stages stages = f->pending_stages;
        av_packet_move_ref(f->outgoing, f->pending);
        pthread_cond_signal(&f->ready);
        pthread_mutex_unlock(&f->mutex);
        framed_send_packet(f, f->outgoing, &stages);
        pthread_mutex_lock(&f->mutex);
    }
    pthread_mutex_unlock(&f->mutex);
    return NULL;
}

// A slow link can delay picking a raw frame, but never evicts an encoded
// reference picture. One access unit may be sending and one may be pending.
static void framed_wait_room(struct framed *f)
{
    if (!f || !f->threaded)
        return;
    pthread_mutex_lock(&f->mutex);
    if (f->pending->buf) {
        const uint64_t start = ring_now_us();
        while (f->pending->buf)
            pthread_cond_wait(&f->ready, &f->mutex);
        f->wait_us += ring_now_us() - start;
    }
    pthread_mutex_unlock(&f->mutex);
}

// The encoder reports pictures later than it takes them, so remember when it
// took each one. Matching is by capture time, which the PTS round trip keeps
// to within a few microseconds.
static void framed_note_start(struct framed *f, uint64_t captured, uint64_t started)
{
    if (!f)
        return;
    f->noted[f->noted_next][0] = captured;
    f->noted[f->noted_next][1] = started;
    f->noted_next = (f->noted_next + 1) % 8;
}

static uint64_t framed_started(const struct framed *f, uint64_t captured)
{
    for (int i = 0; i < 8; ++i) {
        const uint64_t at = f->noted[i][0];
        if (at && (at > captured ? at - captured : captured - at) < 2000)
            return f->noted[i][1];
    }
    return 0; // unknown: the browser counts it all as encoding
}

static void framed_queue(struct framed *f, AVPacket *packet, uint64_t captured)
{
    const struct capture_stages stages = {captured, framed_started(f, captured), ring_now_us()};
    if (!f->threaded) {
        framed_send_packet(f, packet, &stages);
        return;
    }
    framed_wait_room(f);
    pthread_mutex_lock(&f->mutex);
    f->pending_stages = stages;
    av_packet_move_ref(f->pending, packet);
    pthread_cond_signal(&f->ready);
    pthread_mutex_unlock(&f->mutex);
}

static void framed_finish(struct framed *f)
{
    if (f->threaded) {
        pthread_mutex_lock(&f->mutex);
        f->stopping = true;
        pthread_cond_signal(&f->ready);
        pthread_mutex_unlock(&f->mutex);
        pthread_join(f->thread, NULL);
        pthread_cond_destroy(&f->ready);
        pthread_mutex_destroy(&f->mutex);
        f->threaded = false;
    }
    av_packet_free(&f->pending);
    av_packet_free(&f->outgoing);
}

static int drain(AVCodecContext *codec, AVFormatContext *mux, AVStream *stream, struct framed *framed,
                 AVPacket *packet, struct stats *stats)
{
    int rc;
    while ((rc = avcodec_receive_packet(codec, packet)) >= 0) {
        const int bytes = packet->size;
        const uint64_t captured = packet->pts == AV_NOPTS_VALUE ? 0 :
            stats->first + av_rescale_q(packet->pts, codec->time_base, (AVRational){1, 1000000});
        if (framed) {
            framed_queue(framed, packet, captured);
        } else {
            if (!packet->duration)
                packet->duration = av_rescale_q(1, av_inv_q(codec->framerate), codec->time_base);
            av_packet_rescale_ts(packet, codec->time_base, stream->time_base);
            packet->stream_index = stream->index;
            rc = av_interleaved_write_frame(mux, packet);
            if (rc < 0)
                return rc;
            const uint64_t now = ring_now_us();
            if (captured && now >= captured) {
                stats->age_sum += now - captured;
                ++stats->age_samples;
            }
        }
        ++stats->muxed;
        stats->bytes += bytes;
    }
    return rc == AVERROR(EAGAIN) || rc == AVERROR_EOF ? 0 : rc;
}

#ifndef BENCH_KVAZAAR
static int open_direct(x264_t **encoder, const char *preset, const char *tune, const char *options,
                       int fps, int bitrate, int threads, AVRational clock)
{
    x264_param_t config;
    if (x264_param_default_preset(&config, preset, strcmp(tune, "default") ? tune : NULL) < 0)
        return AVERROR(EINVAL);
    config.i_csp = X264_CSP_NV12;
    config.i_width = RING_WIDTH;
    config.i_height = RING_HEIGHT;
    config.i_fps_num = fps;
    config.i_fps_den = 1;
    config.i_timebase_num = clock.num;
    config.i_timebase_den = clock.den;
    config.i_threads = threads;
    config.i_keyint_max = fps;
    config.b_annexb = 1;
    config.b_repeat_headers = 1;
    config.rc.i_rc_method = X264_RC_ABR;
    config.rc.i_bitrate = bitrate / 1000;
    config.rc.i_vbv_max_bitrate = bitrate / 1000;
    config.rc.i_vbv_buffer_size = bitrate / 8000;

    AVDictionary *parsed = NULL;
    int rc = options ? av_dict_parse_string(&parsed, options, "=", ":", 0) : 0;
    if (rc < 0)
        goto done;
    const AVDictionaryEntry *entry = NULL;
    while ((entry = av_dict_get(parsed, "", entry, AV_DICT_IGNORE_SUFFIX))) {
        if (x264_param_parse(&config, entry->key, entry->value) < 0) {
            fprintf(stderr, "Invalid x264 option: %s=%s\n", entry->key, entry->value);
            rc = AVERROR(EINVAL);
            goto done;
        }
    }
    *encoder = x264_encoder_open(&config);
    if (!*encoder)
        rc = AVERROR(EINVAL);
done:
    av_dict_free(&parsed);
    x264_param_cleanup(&config);
    return rc;
}

static int encode_direct(x264_t *encoder, struct frame_slot *slot, int64_t pts, AVPacket *packet)
{
    x264_picture_t input, output;
    if (slot) {
        x264_picture_init(&input);
        input.i_pts = pts;
        input.img.i_csp = X264_CSP_NV12;
        input.img.i_plane = 2;
        input.img.i_stride[0] = input.img.i_stride[1] = RING_WIDTH;
        input.img.plane[0] = slot->data;
        input.img.plane[1] = slot->data + RING_WIDTH * RING_HEIGHT;
    }
    x264_nal_t *nals;
    int nal_count;
    const int bytes = x264_encoder_encode(encoder, &nals, &nal_count, slot ? &input : NULL, &output);
    if (bytes <= 0)
        return bytes < 0 ? AVERROR(EIO) : 0;
    const int rc = av_new_packet(packet, bytes);
    if (rc < 0)
        return rc;
    // x264 owns the contiguous NAL buffer until the next encode call.
    memcpy(packet->data, nals[0].p_payload, bytes);
    packet->pts = output.i_pts;
    return 0;
}

static void queue_direct(struct framed *framed, AVPacket *packet, struct stats *stats, AVRational clock)
{
    if (packet->size) {
        ++stats->muxed;
        stats->bytes += packet->size;
        const uint64_t captured = stats->first + av_rescale_q(packet->pts, clock, (AVRational){1, 1000000});
        framed_queue(framed, packet, captured);
    }
}
#endif

int main(int argc, char **argv)
{
    // An optional ninth option is passed to libx264 as x264-params, for
    // example "deblock=1:cabac=1:8x8dct=1".
    if (argc != 9 && argc != 10)
        return 2;
    const char *x264_params = argc == 10 && argv[9][0] ? argv[9] : NULL;
#ifdef BENCH_KVAZAAR
    (void)x264_params;
#endif
    const char *path = argv[1], *url = argv[2], *preset = argv[6], *tune = argv[7];
#ifdef BENCH_KVAZAAR
    (void)tune;
#endif
    int fps = atoi(argv[3]), bitrate = atoi(argv[4]) * 1000000, threads = atoi(argv[5]);
    int seconds = atoi(argv[8]);
    if ((fps != 30 && fps != 60) || bitrate <= 0 || threads < 1 || threads > 4 || seconds < 1)
        return 2;
    const AVRational frame_clock = {1, 90000};
#ifdef BENCH_KVAZAAR
    const bool use_direct = false;
#else
    const bool use_direct = enabled("X264_DIRECT");
    x264_t *direct = NULL;
    if (use_direct && (strncmp(url, "frames://", 9) || enabled("X264_STATIC_HINTS"))) {
        fprintf(stderr, "X264_DIRECT=1 requires framed UDP and X264_STATIC_HINTS=0\n");
        return 2;
    }
#endif
    const AVCodec *encoder = use_direct ? NULL : avcodec_find_encoder_by_name(BENCH_ENCODER);
    AVCodecContext *codec = encoder ? avcodec_alloc_context3(encoder) : NULL;
    AVFormatContext *mux = NULL;
    AVFrame *frame = use_direct ? NULL : av_frame_alloc();
    AVPacket *packet = av_packet_alloc();
    struct frame_ring *ring = MAP_FAILED;
    struct stats stats = {0};
#ifdef BENCH_KVAZAAR
    AVFrame *planar = av_frame_alloc();
    uint64_t conversion_sum = 0;
#else
    const bool static_hints = enabled("X264_STATIC_HINTS");
    uint8_t *previous = static_hints ? av_malloc(RING_BYTES) : NULL;
    uint64_t hinted_blocks = 0;
#endif
    int rc = AVERROR(ENOMEM);
    struct framed framed_output = {.udp = -1, .capture_timing = capture_timing_enabled()};
    struct timing_log timing = {0};
    struct rt_capture rt_capture = {.count = 0};
    // x264 creates its workers while opening and they inherit this priority.
    const bool realtime = enabled("X264_RT") && rt_set_fifo(0, RT_ENCODER_PRIORITY, 0, "encoder");

    if (!packet || (!use_direct && (!codec || !frame)))
        goto done;
    if (codec) {
        codec->width = RING_WIDTH;
        codec->height = RING_HEIGHT;
        codec->pix_fmt = AV_PIX_FMT_NV12;
        codec->framerate = (AVRational){fps, 1};
        codec->time_base = frame_clock;
        codec->bit_rate = codec->rc_max_rate = bitrate;
        codec->rc_buffer_size = bitrate / 8;
        codec->gop_size = fps;
        codec->thread_count = threads;
#ifdef BENCH_KVAZAAR
        if (!planar)
            goto done;
        codec->pix_fmt = AV_PIX_FMT_YUV420P;
        planar->format = codec->pix_fmt;
        planar->width = codec->width;
        planar->height = codec->height;
        char params[160];
        snprintf(params, sizeof(params), "preset=%s,gop=0,owf=0,threads=%d,period=%d,vps-period=1",
                 preset, threads, fps);
        if ((rc = av_frame_get_buffer(planar, 32)) < 0 ||
            (rc = av_opt_set(codec->priv_data, "kvazaar-params", params, 0)) < 0 ||
            (rc = avcodec_open2(codec, encoder, NULL)) < 0)
            goto done;
#else
        if (static_hints && !previous)
            goto done;
        if ((rc = av_opt_set(codec->priv_data, "preset", preset, 0)) < 0 ||
            (strcmp(tune, "default") && (rc = av_opt_set(codec->priv_data, "tune", tune, 0)) < 0) ||
            (x264_params && (rc = av_opt_set(codec->priv_data, "x264-params", x264_params, 0)) < 0) ||
            (static_hints && (rc = av_opt_set_int(codec->priv_data, "mb_info", 1, 0)) < 0) ||
            (rc = avcodec_open2(codec, encoder, NULL)) < 0)
            goto done;
#endif
    }
#ifndef BENCH_KVAZAAR
    if (use_direct && (rc = open_direct(&direct, preset, tune, x264_params, fps, bitrate, threads, frame_clock)) < 0)
        goto done;
#endif
    struct framed *framed = NULL;
    AVStream *stream = NULL;
    if (!strncmp(url, "frames://", 9)) {
        if ((rc = framed_open(&framed_output, url)) < 0)
            goto done;
        framed = &framed_output;
        goto ring_setup;
    }
    rc = avformat_alloc_output_context2(&mux, NULL, "mpegts", url);
    if (rc < 0)
        goto done;
    stream = avformat_new_stream(mux, NULL);
    if (!stream) { rc = AVERROR(ENOMEM); goto done; }
    stream->time_base = codec->time_base;
    stream->avg_frame_rate = codec->framerate;
    mux->max_delay = 0;
    mux->flags |= AVFMT_FLAG_FLUSH_PACKETS;
    if ((rc = avcodec_parameters_from_context(stream->codecpar, codec)) < 0 ||
        (rc = avio_open(&mux->pb, url, AVIO_FLAG_WRITE)) < 0 ||
        (rc = avformat_write_header(mux, NULL)) < 0)
        goto done;
ring_setup:;

    const AVRational input_clock = codec ? codec->time_base : frame_clock;
    int fd = open(path, O_RDWR | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) { rc = AVERROR(errno); goto done; }
    struct stat info;
    if (fstat(fd, &info) || !S_ISREG(info.st_mode) || info.st_size != 0 ||
        ftruncate(fd, sizeof(*ring)) || fchmod(fd, 0666)) {
        rc = AVERROR(errno ? errno : EINVAL);
        close(fd);
        goto done;
    }
    ring = mmap(NULL, sizeof(*ring), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (ring == MAP_FAILED) { rc = AVERROR(errno); goto done; }
    ring_store(&ring->magic, RING_MAGIC);
    fprintf(stderr, "Shared " BENCH_NAME " ready: %s preset=%s tune=%s params=%s\n", path, preset, tune,
            x264_params ? x264_params : "none");
#ifndef BENCH_KVAZAAR
    fprintf(stderr, "x264 backend: %s\n", use_direct ? "direct" : "ffmpeg");
#endif
    signal(SIGINT, stop);
    signal(SIGTERM, stop);
    uint32_t last = 0;
    const uint64_t startup = ring_now_us();
    while (!interrupted && !ring_load(&ring->stopped)) {
        framed_wait_room(framed);
        if (interrupted || ring_load(&ring->stopped))
            break;
        const uint64_t now = ring_now_us();
        if ((stats.first && now - stats.first >= (uint64_t)seconds * 1000000) ||
            (!stats.first && now - startup > 8000000))
            break;
        uint32_t wake = ring_load(&ring->wake);
        struct frame_slot *slot = latest_frame(ring, last, &stats.stale);
        if (!slot) {
            const struct timespec delay = {0, 20000000};
            syscall(SYS_futex, &ring->wake, FUTEX_WAIT, wake, &delay, NULL, 0);
            timing.idle_us += ring_now_us() - now;
            continue;
        }
        last = ring_load(&slot->sequence);
        const uint64_t captured = slot->capture_us;
        if (!stats.first) {
            stats.first = captured;
            // The capture threads exist once the first picture arrives.
            if (realtime)
                rt_raise_capture(&rt_capture);
        }
        const uint64_t start = ring_now_us();
        framed_note_start(framed, captured, start);
        stats.handoff_sum += start - captured;
        const int64_t pts = av_rescale_q(captured - stats.first, (AVRational){1, 1000000}, input_clock);
#ifdef BENCH_KVAZAAR
        rc = av_frame_make_writable(planar);
        if (rc < 0) {
            release_slot(slot, NULL);
            goto done;
        }
        for (int y = 0; y < RING_HEIGHT; ++y)
            memcpy(planar->data[0] + y * planar->linesize[0], slot->data + y * RING_WIDTH, RING_WIDTH);
        for (int y = 0; y < RING_HEIGHT / 2; ++y) {
            const uint8_t *uv = slot->data + (RING_HEIGHT + y) * RING_WIDTH;
            uint8_t *u = planar->data[1] + y * planar->linesize[1];
            uint8_t *v = planar->data[2] + y * planar->linesize[2];
            for (int x = 0; x < RING_WIDTH / 2; x += 16) {
                uint8x16x2_t pair = vld2q_u8(uv + 2 * x);
                vst1q_u8(u + x, pair.val[0]);
                vst1q_u8(v + x, pair.val[1]);
            }
        }
        release_slot(slot, NULL);
        planar->pts = pts;
        const uint64_t converted = ring_now_us();
        conversion_sum += converted - start;
        rc = avcodec_send_frame(codec, planar);
        stats.encode_sum += ring_now_us() - converted;
#else
        if (direct) {
            rc = encode_direct(direct, slot, pts, packet);
            release_slot(slot, NULL);
            const uint64_t encoded = ring_now_us();
            stats.encode_sum += encoded - start;
            if (rc < 0)
                goto done;
            timing_frame(&timing, last, start, encoded);
            ++stats.submitted;
            queue_direct(framed, packet, &stats, frame_clock);
            continue;
        }
        AVBufferRef *memory = av_buffer_create(slot->data, RING_BYTES, release_slot, slot, AV_BUFFER_FLAG_READONLY);
        if (!memory) {
            release_slot(slot, NULL);
            rc = AVERROR(ENOMEM);
            goto done;
        }
        frame->format = AV_PIX_FMT_NV12;
        frame->width = RING_WIDTH;
        frame->height = RING_HEIGHT;
        frame->data[0] = slot->data;
        frame->data[1] = slot->data + RING_WIDTH * RING_HEIGHT;
        frame->linesize[0] = frame->linesize[1] = RING_WIDTH;
        frame->buf[0] = memory;
        frame->pts = pts;
        if (previous && stats.submitted && (rc = add_static_hints(frame, previous, &hinted_blocks)) < 0)
            goto done;
        rc = avcodec_send_frame(codec, frame);
        if (previous && rc >= 0)
            memcpy(previous, slot->data, RING_BYTES);
        av_frame_unref(frame);
        const uint64_t encoded = ring_now_us();
        stats.encode_sum += encoded - start;
        if (rc >= 0)
            timing_frame(&timing, last, start, encoded);
#endif
        if (rc < 0)
            goto done;
        ++stats.submitted;
        if ((rc = drain(codec, mux, stream, framed, packet, &stats)) < 0)
            goto done;
    }
    stats.end = ring_now_us();
    const uint64_t live_muxed = stats.muxed;
    const double wall = stats.first ? (stats.end - stats.first) / 1e6 : 0;
    double to_udp = stats.age_samples ? stats.age_sum / (1000.0 * stats.age_samples) : 0;
    if (codec && ((rc = avcodec_send_frame(codec, NULL)) < 0 ||
                  (rc = drain(codec, mux, stream, framed, packet, &stats)) < 0 ||
                  (mux && (rc = av_write_trailer(mux)) < 0)))
        goto done;
#ifndef BENCH_KVAZAAR
    while (direct && x264_encoder_delayed_frames(direct)) {
        if ((rc = encode_direct(direct, NULL, 0, packet)) < 0)
            goto done;
        queue_direct(framed, packet, &stats, frame_clock);
    }
#endif
    const bool async_send = framed_output.threaded;
    framed_finish(&framed_output);
    if (framed && framed->age_samples)
        to_udp = framed->age_sum / (1000.0 * framed->age_samples);
    if (!live_muxed) { rc = AVERROR(EIO); goto done; }
    fprintf(stderr, "Shared " BENCH_NAME ": captured=%u submitted=%llu live_muxed=%llu total_muxed=%llu "
        "replaced=%u busy_drops=%u stale=%u wall=%.3fs live_fps=%.2f "
        "handoff=%.2fms submit=%.2fms callback_to_udp=%.2fms payload_total=%llu bytes transport=%s send_failures=%u\n",
        ring_load(&ring->sequence), (unsigned long long)stats.submitted, (unsigned long long)live_muxed,
        (unsigned long long)stats.muxed, ring_load(&ring->replaced), ring_load(&ring->dropped),
        stats.stale, wall, live_muxed / wall, stats.handoff_sum / (1000.0 * stats.submitted),
        stats.encode_sum / (1000.0 * stats.submitted), to_udp, (unsigned long long)stats.bytes,
        framed ? "frames" : "mpegts", framed_output.send_failures);
    if (framed)
        fprintf(stderr, "Framed UDP: send=%s sent=%u queue_wait=%.2fms\n",
                async_send ? "async" : "sync", framed->sent,
                stats.submitted ? framed->wait_us / (1000.0 * stats.submitted) : 0.0);
#ifdef BENCH_KVAZAAR
    fprintf(stderr, "NV12 to planar conversion: %.2fms/frame\n", conversion_sum / (1000.0 * stats.submitted));
#else
    if (static_hints)
        fprintf(stderr, "x264 static hints: blocks=%llu\n", (unsigned long long)hinted_blocks);
#endif
done:
    rt_restore_capture(&rt_capture);
    framed_finish(&framed_output);
#ifdef BENCH_KVAZAAR
    av_frame_free(&planar);
#else
    if (direct)
        x264_encoder_close(direct);
    av_free(previous);
#endif
    if (rc < 0) {
        char message[AV_ERROR_MAX_STRING_SIZE];
        av_strerror(rc, message, sizeof(message));
        fprintf(stderr, "Shared " BENCH_NAME " failed: %s\n", message);
    }
    av_packet_free(&packet);
    av_frame_free(&frame);
    avcodec_free_context(&codec);
    if (mux) {
        if (mux->pb) avio_closep(&mux->pb);
        avformat_free_context(mux);
    }
    if (ring != MAP_FAILED)
        munmap(ring, sizeof(*ring));
    if (framed_output.udp >= 0)
        close(framed_output.udp);
    return rc < 0;
}
