#define _GNU_SOURCE
// Feeds a clip to a sender through the capture ring in place of live capture.
// ring-replay RING INPUT.nv12 FRAMES FPS
#include "../x264-shared/frame-ring.h"
#include <fcntl.h>
#include <linux/futex.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    if (argc != 5)
        return 2;
    int fd = open(argv[1], O_RDWR);
    struct stat info;
    if (fd < 0)
        return 1;
    int tries;
    for (tries = 0; tries < 3000; ++tries) {
        if (!fstat(fd, &info) && info.st_size == sizeof(struct frame_ring))
            break;
        usleep(1000);
    }
    if (tries == 3000)
        return 1;
    struct frame_ring *ring = mmap(NULL, sizeof(*ring), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (ring == MAP_FAILED)
        return 1;
    FILE *file = fopen(argv[2], "rb");
    if (!file || fseek(file, 0, SEEK_END))
        return 1;
    size_t input_frames = ftell(file) / RING_BYTES;
    rewind(file);
    uint8_t *frames = malloc(input_frames * RING_BYTES);
    if (!frames || !input_frames || fread(frames, RING_BYTES, input_frames, file) != input_frames)
        return 1;
    fclose(file);
    for (tries = 0; tries < 3000 && ring_load(&ring->magic) != RING_MAGIC; ++tries)
        usleep(1000);
    if (tries == 3000)
        return 1;
    uint64_t start = ring_now_us() + 100000;
    unsigned num_frames = atoi(argv[3]);
    int cadence = atoi(argv[4]);
    if (cadence < 1 || cadence > 60)
        return 2;
    for (unsigned n = 0; n < num_frames; ++n) {
        uint64_t at = start + (uint64_t)n * 1000000 / cadence;
        struct timespec due = {at / 1000000, (at % 1000000) * 1000};
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &due, NULL);
        ring_store(&ring->sequence, n + 1);
        struct frame_slot *slot = NULL;
        for (unsigned i = 0; i < RING_SLOTS; ++i)
            if (ring_claim(&ring->slots[i], RING_FREE, RING_WRITING)) {
                slot = &ring->slots[i];
                break;
            }
        if (!slot) {
            ring_store(&ring->dropped, ring_load(&ring->dropped) + 1);
            continue;
        }
        memcpy(slot->data, frames + (n % input_frames) * RING_BYTES, RING_BYTES);
        slot->sequence = n + 1;
        slot->capture_us = at;
        ring_store(&slot->state, RING_READY);
        ring_store(&ring->wake, n + 1);
        syscall(SYS_futex, &ring->wake, FUTEX_WAKE, 1, NULL, 0);
    }
    usleep(100000);
    ring_store(&ring->stopped, 1);
    syscall(SYS_futex, &ring->wake, FUTEX_WAKE, 1, NULL, 0);
    return 0;
}
