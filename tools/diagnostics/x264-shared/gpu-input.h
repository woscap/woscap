#pragma once

#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

enum { GPU_INPUT_FD = 3, GPU_INPUT_SLOTS = 3, GPU_INPUT_PLANES = 2, GPU_INPUT_FDS = 6, GPU_INPUT_VERSION = 2 };

// One UNIX seqpacket carries the luma and chroma fd for each encoder slot.
static inline int gpu_input_send(int socket, const int *planes)
{
    union {
        struct cmsghdr align;
        unsigned char bytes[CMSG_SPACE(sizeof(int) * GPU_INPUT_FDS)];
    } control;
    memset(&control, 0, sizeof(control));
    char version = GPU_INPUT_VERSION;
    struct iovec data = { &version, sizeof(version) };
    struct msghdr message;
    memset(&message, 0, sizeof(message));
    message.msg_iov = &data;
    message.msg_iovlen = 1;
    message.msg_control = control.bytes;
    message.msg_controllen = sizeof(control.bytes);
    struct cmsghdr *header = CMSG_FIRSTHDR(&message);
    header->cmsg_level = SOL_SOCKET;
    header->cmsg_type = SCM_RIGHTS;
    header->cmsg_len = CMSG_LEN(sizeof(int) * GPU_INPUT_FDS);
    memcpy(CMSG_DATA(header), planes, sizeof(int) * GPU_INPUT_FDS);
    ssize_t sent;
    do {
        sent = sendmsg(socket, &message, MSG_NOSIGNAL);
    } while (sent < 0 && errno == EINTR);
    return sent == sizeof(version) ? 0 : -1;
}

static inline int gpu_input_receive(int socket, int *planes)
{
    union {
        struct cmsghdr align;
        unsigned char bytes[CMSG_SPACE(sizeof(int) * GPU_INPUT_FDS)];
    } control;
    char version = 0;
    struct iovec data = { &version, sizeof(version) };
    struct msghdr message;
    memset(&message, 0, sizeof(message));
    message.msg_iov = &data;
    message.msg_iovlen = 1;
    message.msg_control = control.bytes;
    message.msg_controllen = sizeof(control.bytes);
    const ssize_t received = recvmsg(socket, &message, MSG_CMSG_CLOEXEC);
    if (received < 0)
        return -1;
    struct cmsghdr *header = CMSG_FIRSTHDR(&message);
    unsigned count = 0;
    if (header && header->cmsg_level == SOL_SOCKET && header->cmsg_type == SCM_RIGHTS &&
        header->cmsg_len >= CMSG_LEN(0) && header->cmsg_len <= sizeof(control.bytes)) {
        count = (header->cmsg_len - CMSG_LEN(0)) / sizeof(int);
        memcpy(planes, CMSG_DATA(header), count * sizeof(int));
    }
    if (received == sizeof(version) && version == GPU_INPUT_VERSION && count == GPU_INPUT_FDS &&
        !(message.msg_flags & (MSG_TRUNC | MSG_CTRUNC)))
        return 0;
    for (unsigned i = 0; i < count; ++i)
        close(planes[i]);
    errno = EPROTO;
    return -1;
}

static inline int gpu_input_sync(int fd, int end)
{
    // DMA_BUF_IOCTL_SYNC with DMA_BUF_SYNC_WRITE, optionally DMA_BUF_SYNC_END.
    uint64_t flags = 2 | (end ? 4 : 0);
    int result;
    do {
        result = ioctl(fd, _IOW('b', 0, uint64_t), &flags);
    } while (result < 0 && (errno == EINTR || errno == EAGAIN));
    return result;
}
