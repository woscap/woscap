#define _GNU_SOURCE
#include "frame-ring.h"
#include "direct-mjpeg.h"
#include "tile-sender.h"
#ifdef WOSCAP_HTJ2K_SHARED
#include "sender.h"
#endif

#include <stdbool.h>
#include <string.h>
#include <fcntl.h>
#include <linux/futex.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "pcm.h"

static volatile sig_atomic_t stopped;
static void stop(int signo) { (void)signo; stopped = 1; }

int main(int argc, char **argv)
{
    if (argc != 10 && argc != 11)
        return 2;
    int port = atoi(argv[3]), quality = atoi(argv[4]), mode = atoi(argv[5]);
    int priority = atoi(argv[6]), fps = atoi(argv[7]), seconds = atoi(argv[9]);
    int target = atoi(argv[8]);
#ifdef WOSCAP_HTJ2K_SHARED
    const int max_mode = 5;
    htj2k_sender *htj2k = NULL;
#else
    const int max_mode = 4;
#endif
    if ((priority != 0 && priority != -5) || (mode < 0 || mode > max_mode)
        || target < 1 || target > 100
        || (fps != 30 && fps != 60) || seconds < 1)
        return 2;
    const bool audio = argc == 11 && atoi(argv[10]) == 1;
    if (audio && port >= 65535)
        return 2;
    if (setpriority(PRIO_PROCESS, 0, priority)) {
        perror("setpriority");
        return 1;
    }
    if (mode == 1 && setenv("WOSCAP_OPTIMIZE_HUFFMAN", "1", 1))
        return 1;
    if (mode == 2 && setenv("WOSCAP_JPEG_TARGET_MBPS", argv[8], 1))
        return 1;
    // Modes 0–2 send whole JPEG frames, 3–4 send TVT1 updates, and 5 sends HTJ2K.
    direct_mjpeg *sender = NULL;
    tile_sender *tiles = NULL;
#ifdef WOSCAP_HTJ2K_SHARED
    if (mode == 5) {
        htj2k = htj2k_sender_start(argv[2], port, target, quality);
        if (!htj2k)
            return 1;
    } else
#endif
    if (mode >= 3)
        tiles = tile_sender_start(argv[2], port, RING_WIDTH, RING_HEIGHT, quality, mode == 4 ? target : 0);
    else
        sender = direct_mjpeg_start(argv[2], port, RING_WIDTH, RING_HEIGHT, quality, fps);
    if (!sender && !tiles
#ifdef WOSCAP_HTJ2K_SHARED
        && !htj2k
#endif
    )
        return 1;
    int fd = open(argv[1], O_RDWR | O_NOFOLLOW | O_CLOEXEC);
    struct stat info;
    if (fd < 0 || fstat(fd, &info) || !S_ISREG(info.st_mode) || info.st_size
        || ftruncate(fd, sizeof(struct frame_ring)) || fchmod(fd, 0666)) {
        perror("open shared frame ring");
        return 1;
    }
    struct frame_ring *ring = mmap(NULL, sizeof(*ring), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (ring == MAP_FAILED)
        return 1;
    signal(SIGTERM, stop);
    signal(SIGINT, stop);
    struct pcm_sender pcm;
    if (audio && !start_pcm(&pcm, argv[2], port + 1)) {
        fprintf(stderr, "Could not start HDMI PCM capture.\n");
        return 1;
    }
    ring_store(&ring->magic, RING_MAGIC);
    fprintf(stderr, "Shared %s ready Q%d mode=%d nice=%d target=%d Mbps\n",
            mode == 5 ? "HTJ2K" : "JPEG", quality, mode, priority, target);
    uint64_t first = 0, waiting = ring_now_us(), sum = 0;
    uint32_t last = 0, stale = 0, accepted = 0;
    while (!stopped && !ring_load(&ring->stopped)) {
        const uint64_t now = ring_now_us();
        if ((first && now - first >= (uint64_t)seconds * 1000000) ||
            (!first && now - waiting >= 8000000))
            break;
        const uint32_t wake = ring_load(&ring->wake);
        struct frame_slot *best = NULL;
        uint32_t newest = last;
        for (int i = 0; i < RING_SLOTS; ++i) {
            struct frame_slot *slot = &ring->slots[i];
            if (!ring_claim(slot, RING_READY, RING_READING))
                continue;
            const uint32_t number = ring_load(&slot->sequence);
            if (number > newest) {
                if (best) {
                    ring_store(&best->state, RING_FREE);
                    ++stale;
                }
                best = slot;
                newest = number;
            } else {
                ring_store(&slot->state, RING_FREE);
                ++stale;
            }
        }
        if (!best) {
            const struct timespec delay = {0, 20000000};
            syscall(SYS_futex, &ring->wake, FUTEX_WAIT, wake, &delay, NULL, 0);
            continue;
        }
        last = newest;
        if (!first)
            first = best->capture_us;
        sum += ring_now_us() - best->capture_us;
        ++accepted;
#ifdef WOSCAP_HTJ2K_SHARED
        if (htj2k)
            htj2k_sender_submit(htj2k, best->data, best->data + RING_WIDTH * RING_HEIGHT, newest);
        else
#endif
        if (tiles)
            tile_sender_submit(tiles, best->data, best->data + RING_WIDTH * RING_HEIGHT,
                               RING_WIDTH, RING_WIDTH, best->capture_us);
        else
            direct_mjpeg_submit_captured(sender, RING_WIDTH, RING_HEIGHT, best->data,
                                         best->data + RING_WIDTH * RING_HEIGHT, RING_WIDTH, RING_WIDTH, best->capture_us);
        ring_store(&best->state, RING_FREE);
    }
    if (audio)
        stop_pcm(&pcm);
    direct_mjpeg_stop(sender);
    tile_sender_stop(tiles);
#ifdef WOSCAP_HTJ2K_SHARED
    htj2k_sender_stop(htj2k);
#endif
    fprintf(stderr, "Ring captured=%u consumed=%u replaced=%u stale=%u busy=%u capture_to_submit=%.2fms\n",
        ring_load(&ring->sequence), accepted, ring_load(&ring->replaced), stale, ring_load(&ring->dropped),
        accepted ? sum / (1000.0 * accepted) : 0.0);
    munmap(ring, sizeof(*ring));
    return !accepted;
}
