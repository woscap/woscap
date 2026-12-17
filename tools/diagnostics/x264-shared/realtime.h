#pragma once

// Opt-in SCHED_FIFO priorities for the software H.264 sender (X264_RT=1).
//
// The encoder runs above ordinary processes but below the capture threads
// and UDP sender, which feed and drain it, and below audio (20). TV threads
// at 99, including the hardware watchdog, still preempt everything here.

#include <dirent.h>
#include <errno.h>
#include <sched.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

#ifndef SCHED_RESET_ON_FORK
#define SCHED_RESET_ON_FORK 0x40000000
#endif

enum { RT_ENCODER_PRIORITY = 10, RT_IO_PRIORITY = 15, RT_MAX_CAPTURE_THREADS = 32 };

struct rt_capture {
    pid_t threads[RT_MAX_CAPTURE_THREADS];
    int count;
};

// Linux applies sched_setscheduler to one thread; 0 is the calling thread.
static inline bool rt_set_fifo(pid_t tid, int priority, int flags, const char *what)
{
    const struct sched_param settings = {.sched_priority = priority};
    if (sched_setscheduler(tid, SCHED_FIFO | flags, &settings) == 0)
        return true;
    fprintf(stderr, "Real-time priority for %s failed: %s\n", what, strerror(errno));
    return false;
}

static inline bool rt_read(const char *path, char *buffer, size_t size)
{
    FILE *file = fopen(path, "r");
    if (!file)
        return false;
    const size_t length = fread(buffer, 1, size - 1, file);
    fclose(file);
    buffer[length] = 0;
    return length > 0;
}

// Raise the capture service's own threads. Its main thread outlives the
// session and does no capture work, so it keeps its normal priority.
static inline void rt_raise_capture(struct rt_capture *capture)
{
    DIR *processes = opendir("/proc");
    if (!processes)
        return;
    struct dirent *process;
    while ((process = readdir(processes))) {
        const pid_t pid = (pid_t)atoi(process->d_name);
        char path[96], text[256];
        if (pid <= 0)
            continue;
        snprintf(path, sizeof(path), "/proc/%d/cmdline", (int)pid);
        if (!rt_read(path, text, sizeof(text)) ||
            !strstr(text, "org.webosbrew.woscap.service/hyperion-webos"))
            continue;
        snprintf(path, sizeof(path), "/proc/%d/task", (int)pid);
        DIR *tasks = opendir(path);
        if (!tasks)
            continue;
        struct dirent *task;
        while ((task = readdir(tasks)) && capture->count < RT_MAX_CAPTURE_THREADS) {
            const pid_t tid = (pid_t)atoi(task->d_name);
            if (tid <= 0 || tid == pid)
                continue;
            snprintf(path, sizeof(path), "/proc/%d/task/%d/comm", (int)pid, (int)tid);
            if (!rt_read(path, text, sizeof(text)) || strcmp(text, "hyperion-webos\n") ||
                sched_getscheduler(tid) != SCHED_OTHER)
                continue;
            if (rt_set_fifo(tid, RT_IO_PRIORITY, SCHED_RESET_ON_FORK, "capture"))
                capture->threads[capture->count++] = tid;
        }
        closedir(tasks);
    }
    closedir(processes);
    fprintf(stderr, "Real-time scheduling: encoder=%d udp=%d capture=%d (%d threads)\n",
            RT_ENCODER_PRIORITY, RT_IO_PRIORITY, RT_IO_PRIORITY, capture->count);
}

static inline void rt_restore_capture(struct rt_capture *capture)
{
    const struct sched_param settings = {.sched_priority = 0};
    for (int i = 0; i < capture->count; ++i)
        if (sched_getscheduler(capture->threads[i]) == (SCHED_FIFO | SCHED_RESET_ON_FORK))
            sched_setscheduler(capture->threads[i], SCHED_OTHER, &settings);
    capture->count = 0;
}
