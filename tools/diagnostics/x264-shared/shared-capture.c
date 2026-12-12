#define _GNU_SOURCE
#include "shared-capture.h"

#include <fcntl.h>
#include <limits.h>
#include <linux/futex.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

static void notify(struct frame_ring *ring)
{
    __atomic_add_fetch(&ring->wake, 1, __ATOMIC_RELEASE);
    syscall(SYS_futex, &ring->wake, FUTEX_WAKE, 1, NULL, NULL, 0);
}

struct frame_ring *shared_capture_open(const char *path, int width, int height)
{
    static const char prefix[] = "/tmp/tvstream-x264.";
    if (width != RING_WIDTH || height != RING_HEIGHT || !path ||
        strncmp(path, prefix, sizeof(prefix) - 1) ||
        strlen(path + sizeof(prefix) - 1) != 6 ||
        strspn(path + sizeof(prefix) - 1, "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz") != 6)
        return NULL;
    int fd = open(path, O_RDWR | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return NULL;
    struct frame_ring *ring = shared_capture_open_fd(fd);
    close(fd);
    return ring;
}

struct frame_ring *shared_capture_open_fd(int fd)
{
    struct stat info;
    struct frame_ring *ring = MAP_FAILED;
    if (!fstat(fd, &info) && S_ISREG(info.st_mode) && info.st_size == sizeof(*ring))
        ring = mmap(NULL, sizeof(*ring), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (ring == MAP_FAILED)
        return NULL;
    if (ring_load(&ring->magic) != RING_MAGIC) {
        munmap(ring, sizeof(*ring));
        return NULL;
    }
    return ring;
}

void shared_capture_close(struct frame_ring *ring)
{
    if (ring) {
        ring_store(&ring->stopped, 1);
        notify(ring);
        munmap(ring, sizeof(*ring));
    }
}

void shared_capture_copy_plane(uint8_t *dst, int width, int height, const uint8_t *src, int stride)
{
    if (width == stride) {
        memcpy(dst, src, (size_t)width * height);
        return;
    }
    for (int row = 0; row < height; ++row)
        memcpy(dst + (size_t)row * width, src + (size_t)row * stride, width);
}

void shared_capture_publish(struct frame_ring *ring, struct frame_slot *slot,
                            uint32_t sequence, uint64_t capture_us)
{
    slot->capture_us = capture_us;
    ring_store(&slot->sequence, sequence);
    ring_store(&slot->state, RING_READY);
    notify(ring);
}

struct frame_slot *shared_capture_claim(struct frame_ring *ring, uint32_t *sequence)
{
    *sequence = __atomic_add_fetch(&ring->sequence, 1, __ATOMIC_RELAXED);
    struct frame_slot *slot = NULL;
    for (int i = 0; i < RING_SLOTS; ++i) {
        if (ring_claim(&ring->slots[i], RING_FREE, RING_WRITING)) {
            slot = &ring->slots[i];
            break;
        }
    }
    if (!slot) {
        struct frame_slot *oldest = NULL;
        uint32_t oldest_number = UINT32_MAX;
        for (int i = 0; i < RING_SLOTS; ++i) {
            struct frame_slot *candidate = &ring->slots[i];
            if (ring_load(&candidate->state) == RING_READY) {
                uint32_t seq = ring_load(&candidate->sequence);
                if (!oldest || seq < oldest_number) {
                    oldest = candidate;
                    oldest_number = seq;
                }
            }
        }
        if (oldest && ring_claim(oldest, RING_READY, RING_WRITING)) {
            slot = oldest;
            __atomic_add_fetch(&ring->replaced, 1, __ATOMIC_RELAXED);
        }
    }
    if (!slot)
        __atomic_add_fetch(&ring->dropped, 1, __ATOMIC_RELAXED);
    return slot;
}

void shared_capture_submit(struct frame_ring *ring, int width, int height,
                           const uint8_t *y, const uint8_t *uv, int y_stride, int uv_stride)
{
    if (width != RING_WIDTH || height != RING_HEIGHT || !y || !uv || y_stride < width || uv_stride < width)
        return;
    uint64_t captured = ring_now_us();
    uint32_t number;
    struct frame_slot *slot = shared_capture_claim(ring, &number);
    if (!slot)
        return;
    shared_capture_copy_plane(slot->data, width, height, y, y_stride);
    shared_capture_copy_plane(slot->data + width * height, width, height / 2, uv, uv_stride);
    shared_capture_publish(ring, slot, number, captured);
}
