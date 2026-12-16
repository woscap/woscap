// Standalone HDMI PCM sender for modes without the shared JPEG sender,
// such as 720p hardware H.264. It sends the same raw 48 kHz stereo S16LE
// datagrams as jpeg-shared, so the desktop's PcmPlayer handles both.
//
//   pcm-sender RECEIVER_IPV4 PORT
//
// It stops on SIGTERM, SIGINT or SIGHUP; run it under `ssh -tt` so it ends
// when the controlling SSH session does.

#define _GNU_SOURCE
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "pcm.h"

static volatile sig_atomic_t stopped;
static void stop(int signo) { (void)signo; stopped = 1; }

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: pcm-sender RECEIVER_IPV4 PORT\n");
        return 2;
    }
    const int port = atoi(argv[2]);
    if (port < 1024 || port > 65535)
        return 2;
    struct sigaction action = {.sa_handler = stop};
    sigaction(SIGTERM, &action, NULL);
    sigaction(SIGINT, &action, NULL);
    sigaction(SIGHUP, &action, NULL);
    struct pcm_sender pcm;
    if (!start_pcm(&pcm, argv[1], port)) {
        fprintf(stderr, "Could not start HDMI PCM capture.\n");
        return 1;
    }
    fprintf(stderr, "HDMI PCM sending to %s:%d\n", argv[1], port);
    while (!stopped)
        pause();
    stop_pcm(&pcm);
    return 0;
}
