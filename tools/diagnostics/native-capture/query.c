#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

static void query(const char *path, int flags)
{
    int fd = open(path, flags | O_CLOEXEC);
    if (fd < 0) {
        printf("%s flags=%#x open: %s (%d)\n", path, flags, strerror(errno), errno);
        return;
    }

    struct v4l2_capability cap = {0};
    if (!ioctl(fd, VIDIOC_QUERYCAP, &cap))
        printf("%s flags=%#x driver=%s card=%s caps=%#x device_caps=%#x\n", path, flags,
               cap.driver, cap.card, cap.capabilities, cap.device_caps);
    else
        printf("%s flags=%#x QUERYCAP: %s\n", path, flags, strerror(errno));

    struct v4l2_format format = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE};
    if (!ioctl(fd, VIDIOC_G_FMT, &format)) {
        struct v4l2_pix_format_mplane *pix = &format.fmt.pix_mp;
        printf("  %ux%u fourcc=%c%c%c%c planes=%u\n", pix->width, pix->height,
               pix->pixelformat & 255, (pix->pixelformat >> 8) & 255,
               (pix->pixelformat >> 16) & 255, (pix->pixelformat >> 24) & 255,
               pix->num_planes);
        for (unsigned int i = 0; i < pix->num_planes && i < VIDEO_MAX_PLANES; ++i)
            printf("  plane %u stride=%u size=%u\n", i, pix->plane_fmt[i].bytesperline,
                   pix->plane_fmt[i].sizeimage);
    } else {
        printf("  G_FMT: %s\n", strerror(errno));
    }

    struct v4l2_selection selection = {
        .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
        .target = V4L2_SEL_TGT_CROP,
    };
    if (!ioctl(fd, VIDIOC_G_SELECTION, &selection))
        printf("  crop %dx%d at %d,%d\n", selection.r.width, selection.r.height,
               selection.r.left, selection.r.top);
    else
        printf("  G_SELECTION: %s\n", strerror(errno));
    close(fd);
}

int main(void)
{
    printf("Native capture query, %zu-bit userspace\n", sizeof(void *) * 8);
    query("/dev/video60", O_RDWR);
    query("/dev/video60", O_RDWR | O_NONBLOCK);
    query("/dev/video70", O_RDWR | O_NONBLOCK);
    return 0;
}
