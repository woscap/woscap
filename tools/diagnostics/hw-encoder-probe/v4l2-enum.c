/* Read-only V4L2 enumeration: capabilities, formats on every queue,
 * frame sizes and intervals, current format, and all controls.
 * Issues no S_FMT, REQBUFS or STREAMON. */
#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

static const char *fourcc(unsigned v, char *b)
{
    for (int i = 0; i < 4; ++i) {
        char c = (v >> (8 * i)) & 0xff;
        b[i] = c >= 32 && c < 127 ? c : '.';
    }
    b[4] = 0;
    return b;
}

static const char *type_name(unsigned t)
{
    switch (t) {
    case V4L2_BUF_TYPE_VIDEO_CAPTURE: return "CAPTURE";
    case V4L2_BUF_TYPE_VIDEO_OUTPUT: return "OUTPUT";
    case V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE: return "CAPTURE_MPLANE";
    case V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE: return "OUTPUT_MPLANE";
    default: return "?";
    }
}

static void intervals(int fd, unsigned pf, unsigned w, unsigned h)
{
    struct v4l2_frmivalenum fi = {.pixel_format = pf, .width = w, .height = h};
    for (fi.index = 0; fi.index < 16 && !ioctl(fd, VIDIOC_ENUM_FRAMEINTERVALS, &fi); ++fi.index) {
        if (fi.type == V4L2_FRMIVAL_TYPE_DISCRETE)
            printf("        interval %u/%u\n", fi.discrete.numerator, fi.discrete.denominator);
        else {
            printf("        interval min %u/%u max %u/%u\n", fi.stepwise.min.numerator,
                   fi.stepwise.min.denominator, fi.stepwise.max.numerator, fi.stepwise.max.denominator);
            break;
        }
    }
}

static void sizes(int fd, unsigned pf)
{
    struct v4l2_frmsizeenum fs = {.pixel_format = pf};
    for (fs.index = 0; fs.index < 64; ++fs.index) {
        if (ioctl(fd, VIDIOC_ENUM_FRAMESIZES, &fs)) {
            if (fs.index == 0)
                printf("      ENUM_FRAMESIZES: %s\n", strerror(errno));
            return;
        }
        if (fs.type == V4L2_FRMSIZE_TYPE_DISCRETE) {
            printf("      size %ux%u\n", fs.discrete.width, fs.discrete.height);
            intervals(fd, pf, fs.discrete.width, fs.discrete.height);
        } else {
            printf("      size %s %ux%u..%ux%u step %u/%u\n",
                   fs.type == V4L2_FRMSIZE_TYPE_CONTINUOUS ? "continuous" : "stepwise",
                   fs.stepwise.min_width, fs.stepwise.min_height, fs.stepwise.max_width,
                   fs.stepwise.max_height, fs.stepwise.step_width, fs.stepwise.step_height);
            intervals(fd, pf, fs.stepwise.max_width, fs.stepwise.max_height);
            return;
        }
    }
}

static void formats(int fd, unsigned type)
{
    char b[5];
    struct v4l2_fmtdesc fd_ = {.type = type};
    for (fd_.index = 0; fd_.index < 64; ++fd_.index) {
        if (ioctl(fd, VIDIOC_ENUM_FMT, &fd_)) {
            if (fd_.index == 0)
                printf("  %s ENUM_FMT: %s\n", type_name(type), strerror(errno));
            break;
        }
        printf("  %s fmt[%u] %s flags=0x%x '%s'\n", type_name(type), fd_.index,
               fourcc(fd_.pixelformat, b), fd_.flags, fd_.description);
        sizes(fd, fd_.pixelformat);
    }
    struct v4l2_format f = {.type = type};
    if (!ioctl(fd, VIDIOC_G_FMT, &f)) {
        if (type == V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE || type == V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE)
            printf("  %s G_FMT %ux%u %s planes=%u size0=%u bpl0=%u\n", type_name(type),
                   f.fmt.pix_mp.width, f.fmt.pix_mp.height, fourcc(f.fmt.pix_mp.pixelformat, b),
                   f.fmt.pix_mp.num_planes, f.fmt.pix_mp.plane_fmt[0].sizeimage,
                   f.fmt.pix_mp.plane_fmt[0].bytesperline);
        else
            printf("  %s G_FMT %ux%u %s size=%u bpl=%u\n", type_name(type), f.fmt.pix.width,
                   f.fmt.pix.height, fourcc(f.fmt.pix.pixelformat, b), f.fmt.pix.sizeimage,
                   f.fmt.pix.bytesperline);
    }
}

static void controls(int fd)
{
    struct v4l2_queryctrl q = {.id = V4L2_CTRL_FLAG_NEXT_CTRL};
    int n = 0;
    while (!ioctl(fd, VIDIOC_QUERYCTRL, &q) && n++ < 512) {
        printf("  ctrl 0x%08x '%s' type=%u min=%d max=%d step=%d def=%d flags=0x%x\n", q.id, q.name,
               q.type, q.minimum, q.maximum, q.step, q.default_value, q.flags);
        if (q.type == V4L2_CTRL_TYPE_MENU || q.type == V4L2_CTRL_TYPE_INTEGER_MENU) {
            struct v4l2_querymenu m = {.id = q.id};
            for (m.index = q.minimum; (int)m.index <= q.maximum; ++m.index)
                if (!ioctl(fd, VIDIOC_QUERYMENU, &m)) {
                    if (q.type == V4L2_CTRL_TYPE_MENU)
                        printf("    menu %u '%s'\n", m.index, m.name);
                    else
                        printf("    menu %u %lld\n", m.index, (long long)m.value);
                }
        }
        q.id |= V4L2_CTRL_FLAG_NEXT_CTRL;
    }
    if (!n)
        printf("  QUERYCTRL: %s\n", strerror(errno));
}

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; ++i) {
        printf("=== %s\n", argv[i]);
        int fd = open(argv[i], O_RDWR | O_NONBLOCK);
        if (fd < 0) {
            printf("  open: %s\n", strerror(errno));
            continue;
        }
        struct v4l2_capability c = {0};
        if (ioctl(fd, VIDIOC_QUERYCAP, &c)) {
            printf("  QUERYCAP: %s\n", strerror(errno));
            close(fd);
            continue;
        }
        printf("  driver '%s' card '%s' bus '%s' version 0x%x caps 0x%08x device_caps 0x%08x\n",
               c.driver, c.card, c.bus_info, c.version, c.capabilities, c.device_caps);
        unsigned types[] = {V4L2_BUF_TYPE_VIDEO_OUTPUT, V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE,
                            V4L2_BUF_TYPE_VIDEO_CAPTURE, V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE};
        for (unsigned t = 0; t < 4; ++t)
            formats(fd, types[t]);
        controls(fd);
        struct v4l2_encoder_cmd ec = {.cmd = V4L2_ENC_CMD_STOP};
        printf("  TRY_ENCODER_CMD(STOP): %s\n", ioctl(fd, VIDIOC_TRY_ENCODER_CMD, &ec) ? strerror(errno) : "ok");
        close(fd);
    }
    return 0;
}
