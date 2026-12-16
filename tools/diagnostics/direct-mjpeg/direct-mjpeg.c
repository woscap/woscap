#include "direct-mjpeg.h"
#include "log.h"
#include "../x264-shared/capture-timing.h"
#ifdef WOSCAP_JPEG_SHARED
#include <arm_neon.h>
#else
#include <libyuv/planar_functions.h>
#endif

#include <arpa/inet.h>
#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <turbojpeg.h>
#include <unistd.h>

#ifdef WOSCAP_JPEG_SHARED
#include "optimized.h"
#include "adaptive-quality.h"
#include "jpeg-encoder.h"
#include "pacer.h"
#include <stdatomic.h>
#endif

#ifndef WOSCAP_JPEG_WORKERS
#define WOSCAP_JPEG_WORKERS 2
#endif
enum { worker_count = WOSCAP_JPEG_WORKERS, payload_bytes = 1200 };

struct worker {
    direct_mjpeg *owner;
    pthread_t thread;
    tjhandle encoder;
#ifdef WOSCAP_JPEG_SHARED
    struct jpeg_compress_struct optimized;
    struct jpeg_error_mgr jpeg_error;
    bool use_optimized;
    unsigned int optimized_frames;
    // Cached-Huffman encoder: per-stream optimal tables at default speed.
    struct jenc cached;
    bool use_cached;
#endif
    uint8_t *pixels;
    unsigned char *jpeg;
    unsigned long capacity;
    bool busy;
    uint32_t sequence;
    uint64_t captured, capture_us;
};

struct direct_mjpeg {
    pthread_mutex_t queue;
    pthread_mutex_t output;
    pthread_cond_t ready;
    struct worker workers[worker_count];
    unsigned int started;
    bool stopping, capture_timing;
    int udp, width, height, quality;
    uint32_t received, completed, sent, newest, busy_drops, stale, encode_errors, udp_errors;
    uint64_t handoff_sum, encode_sum, send_sum, age_sum, jpeg_bytes;
#ifdef WOSCAP_JPEG_SHARED
    struct huffman_profile profile;
    unsigned int profiled_frames;
    struct adaptive_quality adaptive;
    atomic_uint frame_quality;
    struct pacer pacer; // used under the output lock
#endif
};

static uint64_t now_us(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}

static bool send_jpeg(const struct worker *worker, const unsigned char *data, unsigned long size,
                      const struct capture_stages *stages)
{
    uint64_t first_sent = 0;
    for (unsigned long offset = 0; offset < size; offset += payload_bytes) {
        uint32_t header[] = { htonl(worker->sequence), htonl(size), htonl(offset) };
        size_t length = size - offset;
        if (length > payload_bytes)
            length = payload_bytes;
        uint32_t stamp[CAPTURE_STAMP_WORDS];
        const size_t extra = capture_timing_size(stages, size - offset);
        struct iovec vectors[] = {
            { header, sizeof(header) },
            { (void *)(data + offset), length },
            { stamp, extra },
        };
        const struct msghdr packet = { .msg_iov = vectors, .msg_iovlen = extra ? 3 : 2 };
#ifdef WOSCAP_JPEG_SHARED
        pacer_wait(&worker->owner->pacer, sizeof(header) + length + extra);
#endif
        if (!offset)
            first_sent = now_us();
        if (extra)
            capture_timing_fill(stamp, stages, first_sent);
        if (sendmsg(worker->owner->udp, &packet, MSG_DONTWAIT) < 0)
            return false;
    }
    return true;
}

static void *encode(void *argument)
{
    struct worker *worker = argument;
    direct_mjpeg *s = worker->owner;
    const size_t luma = (size_t)s->width * s->height;
    const unsigned char *planes[] = {
        worker->pixels, worker->pixels + luma, worker->pixels + luma + luma / 4,
    };

    pthread_mutex_lock(&s->queue);
    for (;;) {
        while (!worker->busy && !s->stopping)
            pthread_cond_wait(&s->ready, &s->queue);
        if (!worker->busy)
            break;
        pthread_mutex_unlock(&s->queue);

        const uint64_t start = now_us();
        unsigned long size = worker->capacity;
        int result = 0;
        int quality = s->quality;
        const unsigned char *data = worker->jpeg;
#ifdef WOSCAP_JPEG_SHARED
        quality = atomic_load_explicit(&s->frame_quality, memory_order_relaxed);
        struct huffman_profile sample = {0};
        bool profile_frame = false;
        if (worker->use_optimized) {
            profile_frame = ++worker->optimized_frames % 30 == 0;
            compress_optimized(&worker->optimized, planes, &worker->jpeg, &size,
                               profile_frame ? &sample : NULL);
        } else if (worker->use_cached) {
            const int strides[] = { s->width, s->width / 2, s->width / 2 };
            data = jenc_encode(&worker->cached, planes, strides, s->width, s->height, quality, quality, &size);
            result = data ? 0 : -1;
        } else
#endif
        result = tjCompressFromYUVPlanes(worker->encoder, planes, s->width, NULL, s->height,
            TJSAMP_420, &worker->jpeg, &size, quality, TJFLAG_FASTDCT | TJFLAG_NOREALLOC);
        const uint64_t encoded = now_us();
        const struct capture_stages stages = { worker->capture_us, start, encoded };

        pthread_mutex_lock(&s->output);
#ifdef WOSCAP_JPEG_SHARED
        if (profile_frame) {
            ++s->profiled_frames;
            s->profile.setup_us += sample.setup_us;
            s->profile.input_us += sample.input_us;
            s->profile.gather_us += sample.gather_us;
            s->profile.tables_us += sample.tables_us;
            s->profile.finish_us += sample.finish_us;
            s->profile.mcus += sample.mcus;
            s->profile.gather_samples += sample.gather_samples;
        }
#endif
        if (result == 0 && size) {
            ++s->completed;
            s->handoff_sum += start - worker->captured;
            s->encode_sum += encoded - start;
            s->jpeg_bytes += size;
        }
        bool send_failed = false;
        if (result != 0 || size == 0) {
            ++s->encode_errors;
        } else if (s->sent && (int32_t)(worker->sequence - s->newest) <= 0) {
            ++s->stale;
        } else if (send_jpeg(worker, data, size, &stages)) {
            const uint64_t finished = now_us();
            s->newest = worker->sequence;
            ++s->sent;
            s->send_sum += finished - encoded;
            s->age_sum += finished - worker->captured;
        } else {
            const int error = errno;
            send_failed = error == EAGAIN || error == ENOBUFS;
            ++s->udp_errors;
            if (s->udp_errors == 1 || s->udp_errors % 120 == 0)
                WARN("Direct MJPEG UDP failed: %s (%d), JPEG %lu bytes", strerror(error), error, size);
        }
#ifdef WOSCAP_JPEG_SHARED
        if (s->adaptive.budget && !result && size) {
            adaptive_update(&s->adaptive, size, sizeof(uint32_t) * 3, send_failed);
            atomic_store_explicit(&s->frame_quality, s->adaptive.quality, memory_order_relaxed);
        }
#else
        (void)send_failed;
#endif
        pthread_mutex_unlock(&s->output);

        pthread_mutex_lock(&s->queue);
        worker->busy = false;
    }
    pthread_mutex_unlock(&s->queue);
    return NULL;
}

// Called with the output lock held or after all the workers have joined.
static void report(const direct_mjpeg *s, unsigned int received, unsigned int dropped)
{
#ifdef WOSCAP_JPEG_SHARED
    if (s->adaptive.budget)
        INFO("Adaptive JPEG quality=%u ceiling=%u average_payload=%u target_payload=%u bytes/frame",
             s->adaptive.quality, s->adaptive.ceiling, s->adaptive.average, s->adaptive.budget);
#endif
    const double divisor = s->sent ? 1000.0 * s->sent : 1;
    const double encoded_divisor = s->completed ? 1000.0 * s->completed : 1;
    INFO("Direct MJPEG received=%u encoded=%u sent=%u busy_drops=%u stale=%u encode_errors=%u udp_errors=%u "
         "handoff=%.2fms JPEG=%.2fms send=%.2fms capture_to_udp=%.2fms avg_jpeg=%.0f bytes",
         received, s->completed, s->sent, dropped, s->stale, s->encode_errors, s->udp_errors,
         s->handoff_sum / encoded_divisor, s->encode_sum / encoded_divisor,
         s->send_sum / divisor, s->age_sum / divisor, 1000.0 * s->jpeg_bytes / encoded_divisor);
}

void direct_mjpeg_stop(direct_mjpeg *s)
{
    if (!s)
        return;
    pthread_mutex_lock(&s->queue);
    s->stopping = true;
    pthread_cond_broadcast(&s->ready);
    pthread_mutex_unlock(&s->queue);
    for (unsigned int i = 0; i < s->started; ++i)
        pthread_join(s->workers[i].thread, NULL);
    if (s->received)
        report(s, s->received, s->busy_drops);
#ifdef WOSCAP_JPEG_SHARED
    if (s->profiled_frames) {
        const struct huffman_profile *p = &s->profile;
        const double divisor = s->profiled_frames * 1000.0;
        INFO("Huffman profile frames=%u mcus_per_frame=%.0f setup=%.3fms input_total=%.3fms "
             "symbol_count=%.3fms tables=%.3fms emit_and_finish=%.3fms",
             s->profiled_frames, (double)p->mcus / s->profiled_frames, p->setup_us / divisor,
             p->input_us / divisor,
             p->gather_samples ? p->gather_us * ((double)p->mcus / p->gather_samples) / divisor : 0.0,
             p->tables_us / divisor,
             (p->finish_us - p->tables_us) / divisor);
    }
#endif
    for (unsigned int i = 0; i < worker_count; ++i) {
        struct worker *worker = &s->workers[i];
#ifdef WOSCAP_JPEG_SHARED
        if (worker->use_optimized)
            jpeg_destroy_compress(&worker->optimized);
        if (worker->use_cached)
            jenc_destroy(&worker->cached);
#endif
        if (worker->encoder)
            tjDestroy(worker->encoder);
        tjFree(worker->jpeg);
        free(worker->pixels);
    }
    if (s->udp >= 0)
        close(s->udp);
    pthread_cond_destroy(&s->ready);
    pthread_mutex_destroy(&s->output);
    pthread_mutex_destroy(&s->queue);
    free(s);
}

direct_mjpeg *direct_mjpeg_start(const char *address, int port, int width, int height, int quality, int fps)
{
    if (!address || port < 1024 || port > 65535 || quality < 1 || quality > 100 || (fps != 30 && fps != 60) ||
        !((width == 1280 && height == 720) || (width == 1920 && height == 1080) ||
          (width == 2560 && height == 1440)))
        return NULL;
    struct sockaddr_in receiver = { .sin_family = AF_INET, .sin_port = htons(port) };
    if (inet_pton(AF_INET, address, &receiver.sin_addr) != 1)
        return NULL;
    direct_mjpeg *s = calloc(1, sizeof(*s));
    if (!s)
        return NULL;
    s->capture_timing = capture_timing_enabled();
    s->width = width;
    s->height = height;
    s->quality = quality;
#ifdef WOSCAP_JPEG_SHARED
    atomic_init(&s->frame_quality, quality);
    pacer_init(&s->pacer, 92);
    const char *target = getenv("WOSCAP_JPEG_TARGET_MBPS");
    if (target) {
        s->adaptive = (struct adaptive_quality){
            .quality = quality, .ceiling = quality, .floor = quality < 25 ? quality : 25,
            .budget = (unsigned int)atoi(target) * 1000000 / (8 * fps),
        };
    }
#endif
    pthread_mutex_init(&s->queue, NULL);
    pthread_mutex_init(&s->output, NULL);
    pthread_cond_init(&s->ready, NULL);
    s->udp = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s->udp < 0 || connect(s->udp, (const struct sockaddr *)&receiver, sizeof(receiver)) < 0)
        goto failed;
    // The B5 caps SO_SNDBUF at net.core.wmem_max (212992), about one
    // detailed frame. SO_SNDBUFFORCE lets root exceed it.
    int send_buffer = 4 * 1024 * 1024;
    if (setsockopt(s->udp, SOL_SOCKET, SO_SNDBUFFORCE, &send_buffer, sizeof(send_buffer)) != 0) {
        send_buffer = 512 * 1024;
        setsockopt(s->udp, SOL_SOCKET, SO_SNDBUF, &send_buffer, sizeof(send_buffer));
    }
    socklen_t buffer_size = sizeof(send_buffer);
    if (getsockopt(s->udp, SOL_SOCKET, SO_SNDBUF, &send_buffer, &buffer_size) == 0)
        INFO("Direct MJPEG UDP send buffer %d bytes", send_buffer);
    for (unsigned int i = 0; i < worker_count; ++i) {
        struct worker *worker = &s->workers[i];
        worker->owner = s;
        worker->pixels = malloc((size_t)width * height * 3 / 2);
        worker->capacity = tjBufSize(width, height, TJSAMP_420);
        if (worker->capacity == (unsigned long)-1)
            goto failed;
        worker->jpeg = tjAlloc(worker->capacity);
        worker->encoder = tjInitCompress();
#ifdef WOSCAP_JPEG_SHARED
        if (getenv("WOSCAP_OPTIMIZE_HUFFMAN")) {
            init_optimized(&worker->optimized, &worker->jpeg_error, width, height, quality);
            worker->use_optimized = true;
        } else if (!getenv("WOSCAP_STANDARD_HUFFMAN")) {
            const char *refresh = getenv("WOSCAP_HUFFMAN_REFRESH");
            jenc_init(&worker->cached, JENC_TABLES_ANNEX_K, JENC_HUFFMAN_CACHED,
                      refresh ? (unsigned int)atoi(refresh) : 120);
            worker->use_cached = true;
        }
#endif
        if (!worker->pixels || !worker->jpeg || !worker->encoder ||
            pthread_create(&worker->thread, NULL, encode, worker) != 0)
            goto failed;
        ++s->started;
    }
    return s;

failed:
    direct_mjpeg_stop(s);
    return NULL;
}

void direct_mjpeg_submit_captured(direct_mjpeg *s, int width, int height, const uint8_t *y, const uint8_t *uv,
                         int y_stride, int uv_stride, uint64_t capture_us)
{
    if (width != s->width || height != s->height || !y || !uv || y_stride < width || uv_stride < width)
        return;
    const uint64_t captured = now_us();
    pthread_mutex_lock(&s->queue);
    ++s->received;
    struct worker *worker = NULL;
    for (unsigned int i = 0; i < worker_count; ++i) {
        if (!s->workers[i].busy) {
            worker = &s->workers[i];
            break;
        }
    }
    if (worker) {
        const size_t luma = (size_t)width * height;
        uint8_t *cb = worker->pixels + luma;
        uint8_t *cr = cb + luma / 4;
        for (int row = 0; row < height; ++row)
            memcpy(worker->pixels + (size_t)row * width, y + (size_t)row * y_stride, width);
#ifdef WOSCAP_JPEG_SHARED
        for (int row = 0; row < height / 2; ++row) {
            for (int x = 0; x < width / 2; x += 16) {
                uint8x16x2_t pair = vld2q_u8(uv + row * uv_stride + 2 * x);
                vst1q_u8(cb + row * (width / 2) + x, pair.val[0]);
                vst1q_u8(cr + row * (width / 2) + x, pair.val[1]);
            }
        }
#else
        SplitUVPlane(uv, uv_stride, cb, width / 2, cr, width / 2, width / 2, height / 2);
#endif
        worker->sequence = s->received;
        worker->captured = captured;
        worker->capture_us = s->capture_timing ? capture_us : 0;
        worker->busy = true;
        pthread_cond_broadcast(&s->ready);
    } else {
        ++s->busy_drops;
    }
    const unsigned int received = s->received, dropped = s->busy_drops;
    pthread_mutex_unlock(&s->queue);

    if (received % 120 == 0 && pthread_mutex_trylock(&s->output) == 0) {
        report(s, received, dropped);
        pthread_mutex_unlock(&s->output);
    }
}


void direct_mjpeg_submit(direct_mjpeg *s, int width, int height, const uint8_t *y, const uint8_t *uv,
                         int y_stride, int uv_stride)
{
    direct_mjpeg_submit_captured(s, width, height, y, uv, y_stride, uv_stride, 0);
}
