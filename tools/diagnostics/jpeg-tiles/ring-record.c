// Record consecutive NV12 frames from the shared capture ring to a file.
// It accepts the same arguments as the jpeg-shared sender so the existing
// runner can start it through JPEG_SHARED_BINARY. The JPEG quality argument
// is the frame count. Frames go to /tmp/ring-record.nv12 and the capture
// sequence numbers to /tmp/ring-record.txt, which reveal any gaps.

#define _GNU_SOURCE
#include "frame-ring.h"

#include <fcntl.h>
#include <linux/futex.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

static volatile sig_atomic_t stopped;
static void stop(int signo) { (void)signo; stopped = 1; }

int main(int argc, char **argv)
{
    if (argc != 10 && argc != 11)
        return 2;
    const int frames = atoi(argv[4]), skip = 60;
    int fd = open(argv[1], O_RDWR | O_NOFOLLOW | O_CLOEXEC);
    struct stat info;
    if (frames < 1 || fd < 0 || fstat(fd, &info) || !S_ISREG(info.st_mode) || info.st_size ||
        ftruncate(fd, sizeof(struct frame_ring)) || fchmod(fd, 0666)) {
        perror("open shared frame ring");
        return 1;
    }
    struct frame_ring *ring = mmap(NULL, sizeof(*ring), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (ring == MAP_FAILED)
        return 1;
    FILE *out = fopen("/tmp/ring-record.nv12", "wb"), *log = fopen("/tmp/ring-record.txt", "w");
    if (!out || !log)
        return 1;
    signal(SIGTERM, stop);
    signal(SIGINT, stop);
    ring_store(&ring->magic, RING_MAGIC);
    fprintf(stderr, "Shared JPEG ready Q%d mode=record\n", frames);
    int seen = 0, written = 0;
    const uint64_t started = ring_now_us();
    uint32_t last = 0;
    while (!stopped && !ring_load(&ring->stopped) && written < frames &&
           ring_now_us() - started < 30000000) {
        const uint32_t wake = ring_load(&ring->wake);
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
        if (!best) {
            const struct timespec delay = {0, 20000000};
            syscall(SYS_futex, &ring->wake, FUTEX_WAIT, wake, &delay, NULL, 0);
            continue;
        }
        last = newest;
        if (++seen > skip) {
            fwrite(best->data, 1, RING_BYTES, out);
            fprintf(log, "%u %llu\n", newest, (unsigned long long)best->capture_us);
            ++written;
        }
        ring_store(&best->state, RING_FREE);
    }
    fclose(out);
    fclose(log);
    fprintf(stderr, "Ring captured=%u consumed=%d recorded=%d\n", ring_load(&ring->sequence), seen, written);
    munmap(ring, sizeof(*ring));
    return !written;
}
