/* Bounded synthetic H.264 encode on rtk-vea (/dev/video24).
 * Usage: vea-synth WIDTH HEIGHT FPS FRAMES BITRATE OUT.h264
 * Uses driver-allocated MMAP buffers and a moving synthetic NV12 pattern.
 * Never touches capture devices. Exits after FRAMES packets, a 3 s
 * no-progress gap, or a 10 s total deadline, whichever comes first. */
#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define MAXB 16
struct q {
    unsigned type, planes, count;
    uint8_t *data[MAXB][2];
    size_t len[MAXB][2];
};

static long long ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static int xi(int fd, unsigned long r, void *a)
{
    int v;
    do
        v = ioctl(fd, r, a);
    while (v < 0 && errno == EINTR);
    return v;
}

static void die(const char *s)
{
    fprintf(stderr, "FAIL %s: %s\n", s, strerror(errno));
    exit(1);
}

static struct v4l2_pix_format_mplane fmt(int fd, struct q *q, unsigned w, unsigned h, unsigned pf)
{
    struct v4l2_format f = {.type = q->type};
    f.fmt.pix_mp.width = w;
    f.fmt.pix_mp.height = h;
    f.fmt.pix_mp.pixelformat = pf;
    f.fmt.pix_mp.num_planes = q->planes;
    f.fmt.pix_mp.field = V4L2_FIELD_NONE;
    if (pf == V4L2_PIX_FMT_H264)
        f.fmt.pix_mp.plane_fmt[0].sizeimage = ((w + 31) & ~31u) * ((h + 31) & ~31u) * 3 / 4;
    if (xi(fd, VIDIOC_S_FMT, &f))
        die("S_FMT");
    fprintf(stderr, "S_FMT type=%u -> %ux%u planes=%u bpl0=%u size0=%u size1=%u\n", q->type,
            f.fmt.pix_mp.width, f.fmt.pix_mp.height, f.fmt.pix_mp.num_planes,
            f.fmt.pix_mp.plane_fmt[0].bytesperline, f.fmt.pix_mp.plane_fmt[0].sizeimage,
            f.fmt.pix_mp.plane_fmt[1].sizeimage);
    if (f.fmt.pix_mp.width != w || f.fmt.pix_mp.height != h) {
        fprintf(stderr, "FAIL driver changed size\n");
        exit(1);
    }
    return f.fmt.pix_mp;
}

static void alloc(int fd, struct q *q, unsigned n)
{
    struct v4l2_requestbuffers r = {.type = q->type, .memory = V4L2_MEMORY_MMAP, .count = n};
    if (xi(fd, VIDIOC_REQBUFS, &r) || !r.count || r.count > MAXB)
        die("REQBUFS");
    q->count = r.count;
    for (unsigned i = 0; i < q->count; ++i) {
        struct v4l2_plane p[2] = {0};
        struct v4l2_buffer b = {.type = q->type, .memory = V4L2_MEMORY_MMAP, .index = i,
                                .length = q->planes, .m.planes = p};
        if (xi(fd, VIDIOC_QUERYBUF, &b))
            die("QUERYBUF");
        for (unsigned j = 0; j < q->planes; ++j) {
            q->len[i][j] = p[j].length;
            q->data[i][j] = mmap(NULL, p[j].length, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
                                 p[j].m.mem_offset);
            if (q->data[i][j] == MAP_FAILED)
                die("mmap");
        }
    }
}

static void qbuf(int fd, struct q *q, unsigned i, unsigned frame, unsigned fps)
{
    struct v4l2_plane p[2] = {0};
    struct v4l2_buffer b = {.type = q->type, .memory = V4L2_MEMORY_MMAP, .index = i,
                            .length = q->planes, .m.planes = p, .field = V4L2_FIELD_NONE};
    for (unsigned j = 0; j < q->planes; ++j) {
        p[j].length = q->len[i][j];
        if (V4L2_TYPE_IS_OUTPUT(q->type))
            p[j].bytesused = q->len[i][j];
    }
    b.timestamp.tv_sec = frame / fps;
    b.timestamp.tv_usec = (frame % fps) * 1000000 / fps;
    if (xi(fd, VIDIOC_QBUF, &b))
        die("QBUF");
}

static int dqbuf(int fd, struct q *q, struct v4l2_buffer *b, struct v4l2_plane *p)
{
    memset(p, 0, 2 * sizeof(*p));
    *b = (struct v4l2_buffer){.type = q->type, .memory = V4L2_MEMORY_MMAP, .length = q->planes,
                              .m.planes = p};
    if (xi(fd, VIDIOC_DQBUF, b)) {
        if (errno == EAGAIN)
            return 0;
        die("DQBUF");
    }
    return 1;
}

static void fill(struct q *q, unsigned i, unsigned w, unsigned h, unsigned stride, unsigned frame)
{
    uint8_t *y = q->data[i][0], *c = q->data[i][1];
    unsigned rows = q->len[i][0] / stride;
    for (unsigned r = 0; r < rows && r < h; ++r)
        for (unsigned x = 0; x < w; ++x)
            y[r * stride + x] = (uint8_t)(((x + frame * 4) ^ r) + ((x / 64 + r / 64 + frame / 8) & 1) * 60);
    unsigned crows = q->len[i][1] / stride;
    for (unsigned r = 0; r < crows && r < h / 2; ++r)
        for (unsigned x = 0; x < w; x += 2) {
            c[r * stride + x] = (uint8_t)(128 + ((x + frame * 2) & 63) - 32);
            c[r * stride + x + 1] = (uint8_t)(128 + ((r + frame) & 63) - 32);
        }
}

static void ctrl(int fd, unsigned id, int v, const char *n)
{
    struct v4l2_ext_control c = {.id = id, .value = v};
    struct v4l2_ext_controls cs = {.ctrl_class = V4L2_CTRL_ID2CLASS(id), .count = 1, .controls = &c};
    int r = xi(fd, VIDIOC_S_EXT_CTRLS, &cs);
    fprintf(stderr, "ctrl %s=%d %s\n", n, v, r ? strerror(errno) : "ok");
}

int main(int argc, char **argv)
{
    if (argc != 7) {
        fprintf(stderr, "usage: %s W H FPS FRAMES BITRATE OUT\n", argv[0]);
        return 2;
    }
    unsigned w = atoi(argv[1]), h = atoi(argv[2]), fps = atoi(argv[3]), frames = atoi(argv[4]);
    int bitrate = atoi(argv[5]);
    FILE *out = fopen(argv[6], "wb");
    if (!out)
        die("fopen");
    struct q raw = {.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE, .planes = 2};
    struct q enc = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, .planes = 1};
    long long t0 = ms();
    int fd = open("/dev/video24", O_RDWR | O_NONBLOCK);
    if (fd < 0)
        die("open");
    struct v4l2_pix_format_mplane f = fmt(fd, &raw, w, h, V4L2_PIX_FMT_NV12M);
    fmt(fd, &enc, w, h, V4L2_PIX_FMT_H264);
    alloc(fd, &raw, 6);
    alloc(fd, &enc, 4);
    unsigned stride = f.plane_fmt[0].bytesperline ? f.plane_fmt[0].bytesperline : w;
    struct v4l2_streamparm sp = {.type = raw.type, .parm.output.timeperframe = {1, fps}};
    if (xi(fd, VIDIOC_S_PARM, &sp))
        fprintf(stderr, "S_PARM: %s\n", strerror(errno));
    ctrl(fd, V4L2_CID_MPEG_VIDEO_B_FRAMES, 0, "bframes");
    ctrl(fd, V4L2_CID_MPEG_VIDEO_HEADER_MODE, V4L2_MPEG_VIDEO_HEADER_MODE_JOINED_WITH_1ST_FRAME, "header");
    ctrl(fd, V4L2_CID_MPEG_VIDEO_BITRATE, bitrate, "bitrate");
    ctrl(fd, V4L2_CID_MPEG_VIDEO_FRAME_RC_ENABLE, 1, "frame_rc");
    ctrl(fd, V4L2_CID_MPEG_VIDEO_GOP_SIZE, 30, "gop");
    /* Optional: VEA_PROFILE (menu index, 4=High), VEA_CABAC=1, VEA_8X8=1, VEA_LEVEL (menu index). */
    if (getenv("VEA_PROFILE"))
        ctrl(fd, V4L2_CID_MPEG_VIDEO_H264_PROFILE, atoi(getenv("VEA_PROFILE")), "profile");
    if (getenv("VEA_CABAC"))
        ctrl(fd, V4L2_CID_MPEG_VIDEO_H264_ENTROPY_MODE, atoi(getenv("VEA_CABAC")), "entropy");
    if (getenv("VEA_8X8"))
        ctrl(fd, V4L2_CID_MPEG_VIDEO_H264_8X8_TRANSFORM, atoi(getenv("VEA_8X8")), "8x8");
    if (getenv("VEA_LEVEL"))
        ctrl(fd, V4L2_CID_MPEG_VIDEO_H264_LEVEL, atoi(getenv("VEA_LEVEL")), "level");
    for (unsigned i = 0; i < enc.count; ++i)
        qbuf(fd, &enc, i, 0, fps);
    /* Pre-render one pattern per raw slot; refresh the moving part cheaply. */
    for (unsigned i = 0; i < raw.count; ++i)
        fill(&raw, i, w, h, stride, i);
    unsigned sub = 0, pk = 0, ret = 0;
    size_t bytes = 0;
    qbuf(fd, &raw, 0, sub, fps);
    ++sub;
    if (xi(fd, VIDIOC_STREAMON, &raw.type) || xi(fd, VIDIOC_STREAMON, &enc.type))
        die("STREAMON");
    for (; sub < raw.count && sub < frames; ++sub)
        qbuf(fd, &raw, sub, sub, fps);
    long long start = ms(), last = start, first = -1;
    while (pk < frames && ms() - last < 3000 && ms() - start < 10000) {
        struct pollfd pf = {.fd = fd, .events = POLLIN | POLLOUT};
        poll(&pf, 1, 20);
        struct v4l2_buffer b;
        struct v4l2_plane p[2];
        while (pk < frames && dqbuf(fd, &enc, &b, p)) {
            unsigned n = p[0].bytesused - p[0].data_offset;
            if (n && p[0].bytesused <= enc.len[b.index][0]) {
                fwrite(enc.data[b.index][0] + p[0].data_offset, 1, n, out);
                bytes += n;
                ++pk;
                last = ms();
                if (first < 0)
                    first = last - start;
            }
            qbuf(fd, &enc, b.index, 0, fps);
        }
        while (dqbuf(fd, &raw, &b, p)) {
            ++ret;
            if (sub < frames) {
                fill(&raw, b.index, w, h > 64 ? 64 : h, stride, sub); /* moving top band */
                qbuf(fd, &raw, b.index, sub, fps);
                ++sub;
            }
        }
    }
    long long el = last - start;
    fprintf(stderr,
            "RESULT %ux%u fps=%u submitted=%u returned=%u packets=%u bytes=%zu first_ms=%lld "
            "last_ms=%lld enc_fps=%.1f avg_kbit_per_frame=%.1f setup_ms=%lld\n",
            w, h, fps, sub, ret, pk, bytes, first, el, el > 0 ? pk * 1000.0 / el : 0.0,
            pk ? bytes * 8.0 / 1000 / pk : 0.0, start - t0);
    xi(fd, VIDIOC_STREAMOFF, &raw.type);
    xi(fd, VIDIOC_STREAMOFF, &enc.type);
    close(fd);
    fclose(out);
    return pk == frames ? 0 : 1;
}
