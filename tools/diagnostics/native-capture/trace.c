#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <linux/audit.h>
#include <linux/ptrace.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

enum { max_threads = 128, arm_ioctl = 54 };
struct trace_thread {
    pid_t tid;
    unsigned long request, address;
    bool capture;
};
static struct trace_thread threads[max_threads];
static volatile sig_atomic_t stopped;

static void stop(int sig) { (void)sig; stopped = 1; }

static long trace(unsigned int request, pid_t tid, unsigned long addr, unsigned long data)
{
    return syscall(SYS_ptrace, request, tid, addr, data);
}

static struct trace_thread *lookup(pid_t tid)
{
    for (unsigned i = 0; i < max_threads; ++i)
        if (threads[i].tid == tid)
            return threads + i;
    for (unsigned i = 0; i < max_threads; ++i)
        if (!threads[i].tid) {
            threads[i] = (struct trace_thread){.tid = tid};
            return threads + i;
        }
    return NULL;
}

static bool read_target(pid_t tid, unsigned long address, void *output, size_t size)
{
    const struct iovec local = {output, size};
    const struct iovec remote = {(void *)address, size};
    return process_vm_readv(tid, &local, 1, &remote, 1, 0) == (ssize_t)size;
}

static void dump_target(pid_t tid, unsigned long address, unsigned int size)
{
    unsigned char buffer[256];
    if (!address || !size || size > sizeof(buffer) || !read_target(tid, address, buffer, size))
        return;
    printf(" data=");
    for (unsigned i = 0; i < size; ++i)
        printf("%02x", buffer[i]);
}

static void payload(const struct trace_thread *t)
{
    dump_target(t->tid, t->address, _IOC_SIZE(t->request));
    // ARM32 v4l2_ext_controls holds a 32-bit pointer at byte 20.
    if (t->request != 0xc0185647 && t->request != 0xc0185648)
        return;
    uint32_t fields[6];
    if (!read_target(t->tid, t->address, fields, sizeof(fields)) || !fields[5] || fields[1] > 8)
        return;
    for (unsigned i = 0; i < fields[1]; ++i) {
        // v4l2_ext_control is packed. The final eight bytes are a union.
        uint32_t control[5];
        if (!read_target(t->tid, fields[5] + sizeof(control) * i, control, sizeof(control)))
            break;
        printf(" ctrl=%#x size=%u", control[0], control[1]);
        if (control[1])
            dump_target(t->tid, control[3], control[1]);
        else
            printf(" value=%u", control[3]);
    }
}

static void syscall_stop(struct trace_thread *t)
{
    struct ptrace_syscall_info info = {0};
    if (trace(PTRACE_GET_SYSCALL_INFO, t->tid, sizeof(info), (unsigned long)&info) < 0) {
        perror("PTRACE_GET_SYSCALL_INFO");
        stopped = 1;
        return;
    }
    if (info.op == PTRACE_SYSCALL_INFO_ENTRY) {
        t->capture = false;
        if (info.arch != AUDIT_ARCH_ARM || info.entry.nr != arm_ioctl ||
            _IOC_TYPE(info.entry.args[1]) != 'V')
            return;
        char path[64], node[64];
        snprintf(path, sizeof(path), "/proc/%d/fd/%u", t->tid, (unsigned)info.entry.args[0]);
        ssize_t n = readlink(path, node, sizeof(node) - 1);
        if (n < 0)
            return;
        node[n] = 0;
        if (strcmp(node, "/dev/video60") && strcmp(node, "/dev/video70"))
            return;
        t->capture = true;
        t->request = info.entry.args[1];
        t->address = info.entry.args[2];
        printf("%d %s ioctl %#lx enter", t->tid, node, t->request);
        if (_IOC_DIR(t->request) & _IOC_WRITE)
            payload(t);
        putchar('\n');
    } else if (info.op == PTRACE_SYSCALL_INFO_EXIT && t->capture) {
        printf("%d ioctl %#lx result=%lld", t->tid, t->request, (long long)info.exit.rval);
        if (!info.exit.is_error && (_IOC_DIR(t->request) & _IOC_READ))
            payload(t);
        putchar('\n');
        t->capture = false;
    }
}

int main(int argc, char **argv)
{
    if (argc != 3 || atoi(argv[1]) < 1 || atoi(argv[2]) < 1 || atoi(argv[2]) > 30)
        return 2;
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/task", atoi(argv[1]));
    DIR *task = opendir(path);
    if (!task) {
        perror("opendir task");
        return 1;
    }
    unsigned int attached = 0;
    struct dirent *ent;
    while ((ent = readdir(task))) {
        pid_t tid = atoi(ent->d_name);
        if (tid <= 0)
            continue;
        if (trace(PTRACE_SEIZE, tid, 0, PTRACE_O_TRACESYSGOOD | PTRACE_O_TRACECLONE) < 0) {
            perror("PTRACE_SEIZE");
            continue;
        }
        if (lookup(tid)) {
            trace(PTRACE_INTERRUPT, tid, 0, 0);
            ++attached;
        }
    }
    closedir(task);
    if (!attached)
        return 1;
    setvbuf(stdout, NULL, _IOLBF, 0);
    struct sigaction action = {.sa_handler = stop};
    sigaction(SIGALRM, &action, NULL);
    sigaction(SIGTERM, &action, NULL);
    alarm(atoi(argv[2]));
    printf("Tracing %u threads\n", attached);
    while (!stopped) {
        int status;
        pid_t tid = waitpid(-1, &status, __WALL);
        if (tid < 0)
            break;
        struct trace_thread *t = lookup(tid);
        if (!t)
            break;
        if (!WIFSTOPPED(status)) {
            t->tid = 0;
            continue;
        }
        int sig = WSTOPSIG(status);
        if (sig == (SIGTRAP | 0x80)) {
            syscall_stop(t);
            sig = 0;
        } else if ((status >> 16) || sig == SIGSTOP) {
            sig = 0;
        }
        trace(PTRACE_SYSCALL, tid, 0, sig);
    }
    // Exiting a tracer without EXITKILL releases the tracees.
    return 0;
}
