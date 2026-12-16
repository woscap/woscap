#define _GNU_SOURCE
#include "tile-sender.h"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
// tile-replay FILE.nv12 SECONDS QUALITY TARGET_MBPS PORT
// Replays a 1920x1080 NV12 clip (forwards then backwards) through the
// threaded tile sender at 60 fps to 127.0.0.1:PORT. TARGET_MBPS 0 is
// fixed quality, otherwise adaptive. Used to test the sender off the TV.
int main(int argc, char **argv) {
    if (argc != 6) {
        fprintf(stderr, "usage: tile-replay FILE.nv12 SECONDS QUALITY TARGET_MBPS PORT\n");
        return 2;
    }
    FILE *f = fopen(argv[1], "rb"); const int secs = atoi(argv[2]);
    const int W = 1920, H = 1080; const size_t F = (size_t)W * H * 3 / 2;
    fseek(f, 0, SEEK_END); const int n = (int)(ftell(f) / F); rewind(f);
    unsigned char *frames = malloc(F * n); if (fread(frames, 1, F * n, f) != F * n) return 1;
    tile_sender *s = tile_sender_start("127.0.0.1", atoi(argv[5]), W, H, atoi(argv[3]), atoi(argv[4]));
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    for (int i = 0; i < secs * 60; ++i) {
        const int k = (i / n) % 2 ? n - 1 - i % n : i % n;  // ping-pong
        const unsigned char *fr = frames + (size_t)k * F;
        tile_sender_submit(s, fr, fr + (size_t)W * H, W, W, 0);
        t.tv_nsec += 16666667; if (t.tv_nsec >= 1000000000) { t.tv_nsec -= 1000000000; ++t.tv_sec; }
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, NULL);
    }
    tile_sender_stop(s);
    return 0;
}
