// Live TVT1 tile sender for the shared-memory capture ring.
//
// Each submitted frame is planned on the calling thread: chroma is split,
// tiles are compared with the last sent pixels and the chosen tiles are
// copied into atlases. The atlases are then encoded in parallel by the
// worker threads and the calling thread. A finished update goes to a
// dedicated sender thread. Sends block instead of failing, so a large update
// delays the next one rather than losing packets; while the sender is busy
// the capture ring replaces stale frames.
//
// Updates depend on earlier ones, so frames are processed strictly in order
// and every planned update is sent.

#define _GNU_SOURCE
#include "tile-sender.h"
#include "jpeg-encoder.h"
#include "tile-codec.h"
#include "tile-decoder.h"
#include "tile-experiment.h"
#include "pacer.h"
#include "../x264-shared/capture-timing.h"

#include <arpa/inet.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#if defined(__aarch64__) || defined(__ARM_NEON)
#include <arm_neon.h>
#endif

#ifndef WOSCAP_JPEG_WORKERS
#define WOSCAP_JPEG_WORKERS 3
#endif
enum { worker_count = WOSCAP_JPEG_WORKERS, payload_bytes = 1200, queue_slots = 2 };

#define LOG(...) do { fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } while (0)

struct tile_sender {
    int width, height, udp;
    struct tile_encoder tiler;
    struct jenc enc[TILE_MAX_PARTS][2];
    const unsigned char *jpeg[TILE_MAX_PARTS];
    unsigned long jpeg_size[TILE_MAX_PARTS];
    uint64_t part_us[TILE_MAX_PARTS];
    uint8_t *chroma;
    bool motion_enabled, motion_decoder_ready;
    struct tile_motion motion;
    struct tile_decoder reconstructed;
    uint64_t last_key_us, moved_tiles, reconstruct_us;

    pthread_mutex_t lock;
    pthread_cond_t work, done;
    int part_count, next_part, parts_left;
    bool stopping;
    pthread_t workers[worker_count];
    int started;

    pthread_mutex_t queue_lock;
    pthread_cond_t queue_ready, queue_free;
    uint8_t *queue[queue_slots];
    size_t queue_size[queue_slots], queue_capacity;
    uint64_t queue_captured[queue_slots], queue_capture_us[queue_slots], queue_started_us[queue_slots], queue_coded_us[queue_slots];
    bool capture_timing;
    int queue_head, queue_count;
    bool send_stopping, sender_started;
    pthread_t sender;
    atomic_bool need_key;
    struct pacer pacer; // used by the sender thread only
    // Freshest-frame scheduling: bytes of the current update still to send,
    // and a moving average of plan plus encode time.
    atomic_size_t send_remaining;
    double lead_us;
    uint32_t busy_skips;

    // Statistics, cumulative.
    uint32_t received, updates, empty, keys, udp_errors, sent;
    uint64_t bytes, plan_us, encode_us, wait_us, send_us, age_us, changed, refined, refreshed;
    // Adaptive base quality (mode 4). rate_bps is a time-weighted moving
    // average of the update payload rate. burst_bytes is the largest update
    // that leaves within burst_ms at the pacing rate.
    int target_mbps, ceiling, floor, quality;
    size_t burst_bytes;
    double rate_bps;
    uint64_t last_submit_us, last_adjust_us, headroom_us;
    bool burst;
    uint32_t quality_changes, burst_events;
    uint32_t changed_histogram[5]; // 0, 1-10, 11-100, 101-400, 401+ tiles
    uint32_t last_changed[8];
};

static uint64_t now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static void encode_part(tile_sender *s, int k)
{
    const uint64_t start = now_us();
    const struct tile_part *part = &s->tiler.parts[k];
    const uint8_t *planes[3] = {part->planes[0], part->planes[1], part->planes[2]};
    const int t = s->tiler.p.tile;
    s->jpeg[k] = jenc_encode(&s->enc[k][part->class_id], planes, part->strides, part->columns * t,
                             part->rows * t, part->quality, part->chroma_quality, &s->jpeg_size[k]);
    s->part_us[k] = now_us() - start;
}

// Take parts until none remain. Called with s->lock held; returns with it held.
static void drain_parts(tile_sender *s)
{
    while (s->next_part < s->part_count) {
        const int k = s->next_part++;
        pthread_mutex_unlock(&s->lock);
        encode_part(s, k);
        pthread_mutex_lock(&s->lock);
        if (--s->parts_left == 0)
            pthread_cond_broadcast(&s->done);
    }
}

static void *worker_main(void *argument)
{
    tile_sender *s = argument;
    pthread_mutex_lock(&s->lock);
    while (!s->stopping) {
        if (s->next_part >= s->part_count) {
            pthread_cond_wait(&s->work, &s->lock);
            continue;
        }
        drain_parts(s);
    }
    pthread_mutex_unlock(&s->lock);
    return NULL;
}

static bool send_all(tile_sender *s, uint32_t sequence, const uint8_t *data, size_t size, const struct capture_stages *stages)
{
    uint64_t first_sent = 0;
    for (size_t offset = 0; offset < size; offset += payload_bytes) {
        uint32_t header[] = { htonl(sequence), htonl((uint32_t)size), htonl((uint32_t)offset) };
        size_t length = size - offset < payload_bytes ? size - offset : payload_bytes;
        uint32_t stamp[CAPTURE_STAMP_WORDS];
        const size_t extra = capture_timing_size(stages, size - offset);
        struct iovec vectors[] = { { header, sizeof(header) }, { (void *)(data + offset), length }, { stamp, extra } };
        const struct msghdr packet = { .msg_iov = vectors, .msg_iovlen = extra ? 3 : 2 };
        pacer_wait(&s->pacer, sizeof(header) + length + extra);
        if (!offset)
            first_sent = now_us();
        if (extra)
            capture_timing_fill(stamp, stages, first_sent);
        atomic_store_explicit(&s->send_remaining, size - offset - length, memory_order_relaxed);
        for (int attempt = 0;; ++attempt) {
            if (sendmsg(s->udp, &packet, 0) >= 0)
                break;
            if ((errno == EAGAIN || errno == ENOBUFS || errno == EINTR) && attempt < 200) {
                // The device queue is full: wait for it to drain.
                struct pollfd wait = { .fd = s->udp, .events = POLLOUT };
                poll(&wait, 1, 1);
                continue;
            }
            return false;
        }
    }
    return true;
}

static void *sender_main(void *argument)
{
    tile_sender *s = argument;
    uint32_t sequence = 0;
    pthread_mutex_lock(&s->queue_lock);
    for (;;) {
        while (!s->queue_count && !s->send_stopping)
            pthread_cond_wait(&s->queue_ready, &s->queue_lock);
        if (!s->queue_count)
            break;
        const int slot = s->queue_head;
        pthread_mutex_unlock(&s->queue_lock);
        const uint64_t start = now_us();
        atomic_store_explicit(&s->send_remaining, s->queue_size[slot], memory_order_relaxed);
        const struct capture_stages stages = { s->queue_capture_us[slot], s->queue_started_us[slot], s->queue_coded_us[slot] };
        const bool ok = send_all(s, ++sequence, s->queue[slot], s->queue_size[slot], &stages);
        atomic_store_explicit(&s->send_remaining, 0, memory_order_relaxed);
        const uint64_t finished = now_us();
        pthread_mutex_lock(&s->queue_lock);
        if (ok) {
            ++s->sent;
            s->send_us += finished - start;
            s->age_us += finished - s->queue_captured[slot];
        } else {
            ++s->udp_errors;
            atomic_store(&s->need_key, true);
            if (s->udp_errors == 1 || s->udp_errors % 60 == 0)
                LOG("Tile UDP send failed: %s (%d)", strerror(errno), errno);
        }
        s->queue_head = (slot + 1) % queue_slots;
        --s->queue_count;
        pthread_cond_signal(&s->queue_free);
    }
    pthread_mutex_unlock(&s->queue_lock);
    return NULL;
}

static int env_int(const char *name, int fallback)
{
    const char *value = getenv(name);
    return value && *value ? atoi(value) : fallback;
}

void tile_sender_stop(tile_sender *s)
{
    if (!s)
        return;
    pthread_mutex_lock(&s->lock);
    s->stopping = true;
    pthread_cond_broadcast(&s->work);
    pthread_mutex_unlock(&s->lock);
    for (int i = 0; i < s->started; ++i)
        pthread_join(s->workers[i], NULL);
    if (s->sender_started) {
        pthread_mutex_lock(&s->queue_lock);
        s->send_stopping = true;
        pthread_cond_broadcast(&s->queue_ready);
        pthread_mutex_unlock(&s->queue_lock);
        pthread_join(s->sender, NULL);
    }
    if (s->updates) {
        LOG("Tile summary received=%u busy_skips=%u updates=%u empty=%u keys=%u sent=%u udp_errors=%u avg_update=%.0f bytes "
            "changed=%.1f refined=%.1f refreshed=%.1f plan=%.2fms encode=%.2fms queue_wait=%.2fms send=%.2fms "
            "submit_to_sent=%.2fms",
            s->received, s->busy_skips, s->updates, s->empty, s->keys, s->sent, s->udp_errors,
            (double)s->bytes / s->updates,
            (double)s->changed / s->received, (double)s->refined / s->received, (double)s->refreshed / s->received,
            s->plan_us / 1000.0 / s->received, s->encode_us / 1000.0 / s->updates, s->wait_us / 1000.0 / s->updates,
            s->sent ? s->send_us / 1000.0 / s->sent : 0.0, s->sent ? s->age_us / 1000.0 / s->sent : 0.0);
        if (s->motion_enabled)
            LOG("Tile motion summary copied=%llu mean_reconstruct=%.2fms", (unsigned long long)s->moved_tiles,
                s->reconstruct_us / 1000.0 / s->updates);
    }
    for (int k = 0; k < TILE_MAX_PARTS; ++k)
        for (int c = 0; c < 2; ++c)
            jenc_destroy(&s->enc[k][c]);
    for (int i = 0; i < queue_slots; ++i)
        free(s->queue[i]);
    tile_encoder_destroy(&s->tiler);
    free(s->chroma);
    if (s->motion_decoder_ready)
        tile_decoder_destroy(&s->reconstructed);
    free(s->motion.previous_raw);
    free(s->motion.selected);
    if (s->udp >= 0)
        close(s->udp);
    pthread_cond_destroy(&s->queue_free);
    pthread_cond_destroy(&s->queue_ready);
    pthread_mutex_destroy(&s->queue_lock);
    pthread_cond_destroy(&s->done);
    pthread_cond_destroy(&s->work);
    pthread_mutex_destroy(&s->lock);
    free(s);
}

tile_sender *tile_sender_start(const char *address, int port, int width, int height, int quality,
                               int target_mbps)
{
    struct sockaddr_in receiver = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port) };
    if (!address || port < 1024 || port > 65535 || quality < 1 || quality > 100 || width % 2 || height % 2 ||
        inet_pton(AF_INET, address, &receiver.sin_addr) != 1)
        return NULL;
    tile_sender *s = calloc(1, sizeof(*s));
    if (!s)
        return NULL;
    s->udp = -1;
    s->capture_timing = capture_timing_enabled();
    s->width = width;
    s->height = height;
    pthread_mutex_init(&s->lock, NULL);
    pthread_cond_init(&s->work, NULL);
    pthread_cond_init(&s->done, NULL);
    pthread_mutex_init(&s->queue_lock, NULL);
    pthread_cond_init(&s->queue_ready, NULL);
    pthread_cond_init(&s->queue_free, NULL);
    atomic_init(&s->need_key, false);
    pacer_init(&s->pacer, 92);
    atomic_init(&s->send_remaining, 0);
    s->lead_us = 8000;
    {
        // Updates larger than this take more than WOSCAP_TILE_BURST_MS on
        // the wire (12 ms by default, under one 60 Hz frame).
        const double pace_mbps = s->pacer.ns_per_byte > 0 ? 8000.0 / s->pacer.ns_per_byte : 92.0;
        s->burst_bytes = (size_t)(pace_mbps * 1e6 / 8 * env_int("WOSCAP_TILE_BURST_MS", 12) / 1000.0);
    }

    struct tile_params p = tile_default_params();
    p.base_quality = quality;
    p.base_chroma_quality = env_int("WOSCAP_TILE_CHROMA_Q", quality);
    p.refine_quality = env_int("WOSCAP_TILE_REFINE_Q", quality + 35 < 90 ? quality + 35 : 90);
    s->target_mbps = target_mbps > 0 ? target_mbps : 0;
    s->ceiling = s->quality = quality;
    s->floor = quality < 30 ? quality : 30;
    p.refine_chroma_quality = env_int("WOSCAP_TILE_REFINE_CHROMA_Q", p.refine_quality);
    p.tile = env_int("WOSCAP_TILE_SIZE", p.tile);
    p.refine_after = env_int("WOSCAP_TILE_REFINE_AFTER", p.refine_after);
    p.refine_per_frame = env_int("WOSCAP_TILE_REFINE_PER_FRAME", p.refine_per_frame);
    p.refresh_per_frame = env_int("WOSCAP_TILE_REFRESH_PER_FRAME", p.refresh_per_frame);
    p.sad_threshold = env_int("WOSCAP_TILE_SAD", p.sad_threshold);
    p.max_threshold = env_int("WOSCAP_TILE_MAX", p.max_threshold);
    p.base_parts = env_int("WOSCAP_TILE_PARTS", worker_count + 1 < TILE_MAX_PARTS ? worker_count + 1 : TILE_MAX_PARTS - 1);
    if (!tile_encoder_init(&s->tiler, width, height, p))
        goto failed;
    s->motion_enabled = env_int("JPEG_TILE_MOTION", 0) == 1;
    if (s->motion_enabled) {
        const size_t frame_bytes = (size_t)width * height * 3 / 2;
        s->motion.previous_raw = malloc(frame_bytes);
        s->motion.selected = malloc((size_t)s->tiler.count);
        s->motion_decoder_ready = tile_decoder_init(&s->reconstructed);
        if (!s->motion.previous_raw || !s->motion.selected ||
            !s->motion_decoder_ready)
            goto failed;
        LOG("Tile shifted copies enabled, full refresh every second");
    }
    for (int k = 0; k < TILE_MAX_PARTS; ++k)
        for (int c = 0; c < 2; ++c)
            jenc_init(&s->enc[k][c], JENC_TABLES_ANNEX_K, JENC_HUFFMAN_CACHED,
                      (unsigned int)env_int("WOSCAP_HUFFMAN_REFRESH", 120));
    s->chroma = malloc((size_t)width * height / 2);
    s->queue_capacity = (size_t)width * height * 4;
    for (int i = 0; i < queue_slots; ++i)
        s->queue[i] = malloc(s->queue_capacity);
    if (!s->chroma || !s->queue[0] || !s->queue[1])
        goto failed;

    s->udp = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s->udp < 0 || connect(s->udp, (const struct sockaddr *)&receiver, sizeof(receiver)) < 0)
        goto failed;
    int send_buffer = 4 * 1024 * 1024;
    if (setsockopt(s->udp, SOL_SOCKET, SO_SNDBUFFORCE, &send_buffer, sizeof(send_buffer)) != 0) {
        send_buffer = 512 * 1024;
        setsockopt(s->udp, SOL_SOCKET, SO_SNDBUF, &send_buffer, sizeof(send_buffer));
    }
    socklen_t length = sizeof(send_buffer);
    getsockopt(s->udp, SOL_SOCKET, SO_SNDBUF, &send_buffer, &length);
    if (s->target_mbps)
        LOG("Tile adaptive quality ceiling=Q%d floor=Q%d target=%d Mbps burst=%zu bytes",
            s->ceiling, s->floor, s->target_mbps, s->burst_bytes);
    LOG("Tile sender tile=%d base=Q%d/%d refine=Q%d/%d after=%d refine_per_frame=%d refresh=%d sad=%d max=%d "
        "parts=%d workers=%d send_buffer=%d",
        p.tile, p.base_quality, p.base_chroma_quality, p.refine_quality, p.refine_chroma_quality, p.refine_after,
        p.refine_per_frame, p.refresh_per_frame, p.sad_threshold, p.max_threshold, p.base_parts, worker_count,
        send_buffer);

    for (int i = 0; i < worker_count; ++i) {
        if (pthread_create(&s->workers[i], NULL, worker_main, s) != 0)
            goto failed;
        ++s->started;
    }
    if (pthread_create(&s->sender, NULL, sender_main, s) != 0)
        goto failed;
    s->sender_started = true;
    return s;

failed:
    tile_sender_stop(s);
    return NULL;
}

static void split_chroma(tile_sender *s, const uint8_t *uv, int uv_stride)
{
    const int cw = s->width / 2, ch = s->height / 2;
    uint8_t *u = s->chroma, *v = s->chroma + (size_t)cw * ch;
    for (int y = 0; y < ch; ++y) {
        const uint8_t *row = uv + (size_t)y * uv_stride;
        int x = 0;
#if defined(__aarch64__) || defined(__ARM_NEON)
        for (; x + 16 <= cw; x += 16) {
            const uint8x16x2_t pair = vld2q_u8(row + 2 * x);
            vst1q_u8(u + (size_t)y * cw + x, pair.val[0]);
            vst1q_u8(v + (size_t)y * cw + x, pair.val[1]);
        }
#endif
        for (; x < cw; ++x) {
            u[(size_t)y * cw + x] = row[2 * x];
            v[(size_t)y * cw + x] = row[2 * x + 1];
        }
    }
}

// Steer the base quality of changed tiles. Updates are irregular (30 fps
// games send every other frame, motion comes in bursts), so bandwidth is a
// time-weighted average rather than a per-frame budget. Latency depends on
// the size of single updates instead: an update that outlasts a frame on
// the wire delays the next one, so large updates or a sender backlog lower
// the quality at once. Quality recovers by one step per second of headroom.
static void adapt_quality(tile_sender *s, uint64_t now, size_t bytes, uint64_t queue_wait_us)
{
    if (!s->target_mbps)
        return;
    if (!s->last_submit_us) {
        s->last_submit_us = s->last_adjust_us = now;
        return;
    }
    const double dt = (now - s->last_submit_us) / 1e6;
    s->last_submit_us = now;
    if (dt > 0) {
        const double alpha = dt / 0.5 < 1 ? dt / 0.5 : 1;
        s->rate_bps += alpha * (bytes * 8.0 / dt - s->rate_bps);
    }
    if (bytes > s->burst_bytes || queue_wait_us > 2000) {
        s->burst = true;
        ++s->burst_events;
    }
    if (now - s->last_adjust_us < 250000)
        return;
    const uint64_t elapsed = now - s->last_adjust_us;
    s->last_adjust_us = now;
    const double target = s->target_mbps * 1e6;
    int quality = s->quality;
    if (s->rate_bps > target * 1.3) {
        quality -= 6;
        s->headroom_us = 0;
    } else if (s->rate_bps > target || s->burst) {
        quality -= 3;
        s->headroom_us = 0;
    } else if (s->rate_bps < target * 0.75) {
        s->headroom_us += elapsed;
        if (s->headroom_us >= 1000000) {
            ++quality;
            s->headroom_us = 0;
        }
    } else {
        s->headroom_us = 0;
    }
    s->burst = false;
    if (quality < s->floor)
        quality = s->floor;
    if (quality > s->ceiling)
        quality = s->ceiling;
    if (quality != s->quality) {
        s->quality = quality;
        s->tiler.p.base_quality = quality;
        s->tiler.p.base_chroma_quality = quality;
        ++s->quality_changes;
    }
}

// True when the link is busy for longer than it takes to prepare the next
// update. Encoding now would make the update wait behind older data, so it
// is better to skip this capture and encode a newer one. Skipping happens
// before planning, so tile references stay consistent.
static bool link_busy(tile_sender *s)
{
    pthread_mutex_lock(&s->queue_lock);
    const int queued = s->queue_count;
    pthread_mutex_unlock(&s->queue_lock);
    if (queued == 0)
        return false;
    if (queued > 1)
        return true;
    const double ns_per_byte = s->pacer.ns_per_byte > 0 ? s->pacer.ns_per_byte : 80.0;
    const double remaining_us =
        atomic_load_explicit(&s->send_remaining, memory_order_relaxed) * ns_per_byte / 1000.0;
    return remaining_us > s->lead_us;
}

void tile_sender_submit(tile_sender *s, const uint8_t *y, const uint8_t *uv, int y_stride, int uv_stride, uint64_t capture_us)
{
    if (!getenv("WOSCAP_TILE_QUEUE") && link_busy(s)) {
        ++s->busy_skips;
        return;
    }
    const uint64_t start = now_us();
    ++s->received;
    if (atomic_exchange(&s->need_key, false) ||
        (s->motion_enabled && start - s->last_key_us >= 1000000))
        tile_request_key(&s->tiler);
    split_chroma(s, uv, uv_stride);
    const int cw = s->width / 2, ch = s->height / 2;
    const uint8_t *planes[3] = { y, s->chroma, s->chroma + (size_t)cw * ch };
    const int strides[3] = { y_stride, cw, cw };
    size_t update_bytes = 0;
    uint64_t update_wait = 0;
    if (s->motion_enabled)
        motion_plan(&s->motion, &s->tiler, planes, strides, &s->reconstructed);
    const int parts = s->motion_enabled
        ? tile_plan_with_motion(&s->tiler, planes, strides, s->motion.selected)
        : tile_plan(&s->tiler, planes, strides);
    unsigned int copies = 0;
    if (s->motion_enabled)
        for (int i = 0; i < s->tiler.count; ++i)
            copies += s->motion.selected[i] == TILE_COMPARE_COPY && !s->tiler.tiles[i].mark;
    const uint64_t planned = now_us();
    s->plan_us += planned - start;
    s->changed += (uint64_t)s->tiler.changed;
    {
        const int c = s->tiler.changed;
        ++s->changed_histogram[c == 0 ? 0 : c <= 10 ? 1 : c <= 100 ? 2 : c <= 400 ? 3 : 4];
        s->last_changed[s->received % 8] = (uint32_t)c;
    }
    s->refined += (uint64_t)s->tiler.refined;
    s->refreshed += (uint64_t)s->tiler.refreshed;
    if (s->tiler.key)
        ++s->keys;
    if (!parts && !copies) {
        ++s->empty;
    } else {
        pthread_mutex_lock(&s->lock);
        s->part_count = parts;
        s->next_part = 0;
        s->parts_left = parts;
        pthread_cond_broadcast(&s->work);
        drain_parts(s);
        while (s->parts_left)
            pthread_cond_wait(&s->done, &s->lock);
        s->part_count = 0;
        pthread_mutex_unlock(&s->lock);
        const uint64_t encoded = now_us();
        s->encode_us += encoded - planned;
        uint64_t reconstruct_time = 0;

        const size_t header = s->motion_enabled ? TILE_MOTION_HEADER + 2 * copies : 0;
        const size_t bytes = header + tile_container_bytes(&s->tiler, s->jpeg_size);
        pthread_mutex_lock(&s->queue_lock);
        while (s->queue_count == queue_slots)
            pthread_cond_wait(&s->queue_free, &s->queue_lock);
        const int slot = (s->queue_head + s->queue_count) % queue_slots;
        pthread_mutex_unlock(&s->queue_lock);
        update_wait = now_us() - encoded;
        s->wait_us += update_wait;
        bool ok = bytes <= s->queue_capacity;
        for (int k = 0; k < parts; ++k)
            ok = ok && s->jpeg[k];
        if (ok) {
            uint8_t *packet = s->queue[slot];
            if (s->motion_enabled) {
                uint8_t *p = tile_put32(packet, TILE_MOTION_MAGIC);
                p = tile_put32(p, s->updates);
                p = tile_put16(p, 32 + (copies ? s->motion.dx : 0));
                p = tile_put16(p, 32 + (copies ? s->motion.dy : 0));
                p = tile_put16(p, copies);
                p = tile_put16(p, 0);
                for (int i = 0; i < s->tiler.count && copies; ++i)
                    if (s->motion.selected[i] == TILE_COMPARE_COPY && !s->tiler.tiles[i].mark)
                        p = tile_put16(p, (unsigned int)i);
            }
            tile_write_container(&s->tiler, s->jpeg, s->jpeg_size, packet + header);
            if (s->motion_enabled) {
                const uint64_t reconstruct = now_us();
                ok = tile_decoder_stream_update(&s->reconstructed, packet, bytes, s->updates + 1u);
                reconstruct_time = now_us() - reconstruct;
                s->reconstruct_us += reconstruct_time;
                if (!ok)
                    LOG("Tile local reconstruction failed at update %u", s->updates + 1u);
            }
        }
        s->lead_us += 0.1 * ((double)(encoded - start + reconstruct_time) - s->lead_us);
        if (ok) {
            s->queue_size[slot] = bytes;
            s->queue_captured[slot] = start;
            s->queue_capture_us[slot] = s->capture_timing ? capture_us : 0;
            s->queue_started_us[slot] = start;
            s->queue_coded_us[slot] = encoded;
            pthread_mutex_lock(&s->queue_lock);
            ++s->queue_count;
            pthread_cond_signal(&s->queue_ready);
            pthread_mutex_unlock(&s->queue_lock);
            ++s->updates;
            s->moved_tiles += copies;
            if (s->tiler.key)
                s->last_key_us = start;
            s->bytes += bytes;
            update_bytes = bytes;
        } else {
            tile_request_key(&s->tiler);
        }
    }
    adapt_quality(s, now_us(), update_bytes, update_wait);
    if (s->received % 120 == 0 && s->target_mbps)
        LOG("Adaptive JPEG quality=%d ceiling=%d floor=%d rate=%.1f Mbps target=%d Mbps bursts=%u changes=%u",
            s->quality, s->ceiling, s->floor, s->rate_bps / 1e6, s->target_mbps, s->burst_events,
            s->quality_changes);
    if (s->received % 120 == 0 && s->updates) {
        pthread_mutex_lock(&s->queue_lock);
        const uint32_t sent = s->sent, errors = s->udp_errors;
        const uint64_t send_us = s->send_us, age_us = s->age_us;
        pthread_mutex_unlock(&s->queue_lock);
        LOG("Tile MJPEG received=%u busy_skips=%u updates=%u empty=%u keys=%u sent=%u udp_errors=%u avg_update=%.0f bytes "
            "changed=%.1f refined=%.1f plan=%.2fms encode=%.2fms queue_wait=%.2fms send=%.2fms submit_to_sent=%.2fms",
            s->received, s->busy_skips, s->updates, s->empty, s->keys, sent, errors, (double)s->bytes / s->updates,
            (double)s->changed / s->received, (double)s->refined / s->received, s->plan_us / 1000.0 / s->received,
            s->encode_us / 1000.0 / s->updates, s->wait_us / 1000.0 / s->updates,
            sent ? send_us / 1000.0 / sent : 0.0, sent ? age_us / 1000.0 / sent : 0.0);
        const uint32_t *h = s->changed_histogram, *l = s->last_changed;
        LOG("Tile changed histogram 0:%u 1-10:%u 11-100:%u 101-400:%u 401+:%u last8=%u,%u,%u,%u,%u,%u,%u,%u",
            h[0], h[1], h[2], h[3], h[4], l[(s->received + 1) % 8], l[(s->received + 2) % 8], l[(s->received + 3) % 8],
            l[(s->received + 4) % 8], l[(s->received + 5) % 8], l[(s->received + 6) % 8], l[(s->received + 7) % 8],
            l[s->received % 8]);
        if (s->motion_enabled)
            LOG("Tile motion copied=%llu mean_reconstruct=%.2fms", (unsigned long long)s->moved_tiles,
                s->reconstruct_us / 1000.0 / s->updates);
    }
}
