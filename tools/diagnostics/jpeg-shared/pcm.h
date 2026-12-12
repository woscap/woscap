#pragma once

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>

extern char **environ;

struct pcm_sender {
    pid_t recorder;
    pthread_t thread;
    int pipe, udp;
};

// Audio is tiny but latency-critical, while the JPEG workers keep every core
// busy and fill the NIC queue during motion. Run the audio path at a
// real-time priority so capture and sending are never starved.
static void pcm_realtime(pid_t pid, const char *what)
{
    const struct sched_param param = {.sched_priority = 20};
    if (sched_setscheduler(pid, SCHED_FIFO, &param) != 0)
        fprintf(stderr, "MJPEG PCM %s real-time priority failed: %s\n", what, strerror(errno));
}

static void *send_pcm(void *context)
{
    struct pcm_sender *pcm = context;
    const struct sched_param param = {.sched_priority = 20};
    if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &param) != 0)
        fprintf(stderr, "MJPEG PCM sender real-time priority failed\n");
    unsigned char packet[960];
    size_t filled = 0;
    unsigned int sent = 0, dropped = 0;
    for (;;) {
        ssize_t count = read(pcm->pipe, packet + filled, sizeof(packet) - filled);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            break;
        filled += count;
        if (filled != sizeof(packet))
            continue;
        filled = 0;
        if (send(pcm->udp, packet, sizeof(packet), MSG_DONTWAIT) == sizeof(packet))
            ++sent;
        else
            ++dropped;
    }
    fprintf(stderr, "MJPEG PCM sent=%u dropped=%u\n", sent, dropped);
    return NULL;
}

static bool start_pcm(struct pcm_sender *pcm, const char *address, int port)
{
    struct sockaddr_in dest = {.sin_family = AF_INET, .sin_port = htons(port)};
    if (inet_pton(AF_INET, address, &dest.sin_addr) != 1)
        return false;
    pcm->udp = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (pcm->udp < 0)
        return false;
    int pipes[2];
    // Put audio in pfifo_fast's first band, ahead of queued video, and mark
    // it Expedited Forwarding for switches that honour DSCP.
    const int priority = 6, tos = 0xb8;
    setsockopt(pcm->udp, SOL_SOCKET, SO_PRIORITY, &priority, sizeof(priority));
    setsockopt(pcm->udp, IPPROTO_IP, IP_TOS, &tos, sizeof(tos));
    if (connect(pcm->udp, (struct sockaddr *)&dest, sizeof(dest)) || pipe2(pipes, O_CLOEXEC)) {
        close(pcm->udp);
        return false;
    }
    char *const args[] = {"arecord", "-q", "-D", "hw:0,10", "-t", "raw", "-f", "S16_LE",
                          "-r", "48000", "-c", "2", "--period-size=240", "--buffer-size=4800", NULL};
    posix_spawn_file_actions_t actions;
    int status = posix_spawn_file_actions_init(&actions);
    if (!status) {
        status = posix_spawn_file_actions_adddup2(&actions, pipes[1], STDOUT_FILENO);
        if (!status)
            status = posix_spawnp(&pcm->recorder, args[0], &actions, NULL, args, environ);
        posix_spawn_file_actions_destroy(&actions);
    }
    close(pipes[1]);
    pcm->pipe = pipes[0];
    if (!status)
        pcm_realtime(pcm->recorder, "capture");
    if (!status) {
        status = pthread_create(&pcm->thread, NULL, send_pcm, pcm);
        if (!status)
            return true;
        kill(pcm->recorder, SIGTERM);
        while (waitpid(pcm->recorder, NULL, 0) < 0 && errno == EINTR) {}
    }
    close(pcm->pipe);
    close(pcm->udp);
    return false;
}

static void stop_pcm(struct pcm_sender *pcm)
{
    kill(pcm->recorder, SIGTERM);
    while (waitpid(pcm->recorder, NULL, 0) < 0 && errno == EINTR) {}
    pthread_join(pcm->thread, NULL);
    close(pcm->pipe);
    close(pcm->udp);
}
