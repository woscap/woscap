// Saves 60 raw captures (RECORD_FRAMES) from the ring to /tmp/ring-record.nv12 as test input.
// Takes the same arguments as x264-shared; only RING is used.
#define _GNU_SOURCE
#include "../x264-shared/frame-ring.h"
#include <fcntl.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef RECORD_FRAMES
#define RECORD_FRAMES 60
#endif
enum { FRAMES = RECORD_FRAMES, WARM_UP = 60 };

int main(int argc, char **argv)
{
    const int fd = argc > 1 ? open(argv[1], O_RDWR | O_NOFOLLOW) : -1;
    const int out = open("/tmp/ring-record.nv12", O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd < 0 || out < 0 || ftruncate(fd, sizeof(struct frame_ring)) || fchmod(fd, 0666) ||
        ftruncate(out, (off_t)FRAMES * RING_BYTES))
        return 1;
    struct frame_ring *ring = mmap(NULL, sizeof(*ring), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (ring == MAP_FAILED)
        return 1;
    ring_store(&ring->magic, RING_MAGIC);
    uint32_t last = 0;
    int seen = 0, gaps = 0;
    const uint64_t deadline = ring_now_us() + 15000000;
    while (seen < WARM_UP + FRAMES && ring_now_us() < deadline) {
        struct frame_slot *next = NULL;
        for (int i = 0; i < RING_SLOTS; ++i)
            if (ring_load(&ring->slots[i].state) == RING_READY && (!next || ring->slots[i].sequence < next->sequence))
                next = &ring->slots[i];
        if (!next || !ring_claim(next, RING_READY, RING_READING)) {
            usleep(500);
            continue;
        }
        if (seen >= WARM_UP) {
            if (pwrite(out, next->data, RING_BYTES, (off_t)(seen - WARM_UP) * RING_BYTES) != RING_BYTES)
                return 1;
            gaps += next->sequence != last + 1;
        }
        last = next->sequence;
        ring_store(&next->state, RING_FREE);
        ++seen;
    }
    fprintf(stderr, "Recorded %d frames with %d gaps\n", seen - WARM_UP, gaps);
    return 0;
}
