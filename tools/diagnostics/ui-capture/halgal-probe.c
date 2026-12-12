// Time LG's HAL_GAL framebuffer capture of the TV UI, the persistent backend
// hyperion-webos uses (unicapture/backends/libhalgal.c). Run as root on the TV:
//   halgal-probe WIDTH HEIGHT FRAMES [OUTPUT.argb]
// Prints per-capture times and how many consecutive frames differed, and can
// save the last frame (raw ARGB, pitch-packed to WIDTH*4) for a visual check.
#include <dlfcn.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    uint32_t offset;
    uint32_t *physicalAddress;
    uint16_t pitch, bpp, width, height, pixelFormat;
    uint32_t paletteInfo[257];
    uint32_t property;
    uint32_t vendorData;
} surface_t;

static double now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static int compare(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

int main(int argc, char **argv)
{
    if (argc < 4) {
        fprintf(stderr, "usage: %s WIDTH HEIGHT FRAMES [OUTPUT.argb]\n", argv[0]);
        return 2;
    }
    int width = atoi(argv[1]), height = atoi(argv[2]), frames = atoi(argv[3]);
    void *lib = dlopen("libhalgal.so.1", RTLD_NOW);
    if (!lib) {
        fprintf(stderr, "dlopen: %s\n", dlerror());
        return 1;
    }
    int (*init)(void) = (int (*)(void))dlsym(lib, "HAL_GAL_Init");
    int (*create)(uint32_t, uint32_t, uint32_t, surface_t *) =
        (int (*)(uint32_t, uint32_t, uint32_t, surface_t *))dlsym(lib, "HAL_GAL_CreateSurface");
    int (*destroy)(surface_t *) = (int (*)(surface_t *))dlsym(lib, "HAL_GAL_DestroySurface");
    int (*capture)(surface_t *) = (int (*)(surface_t *))dlsym(lib, "HAL_GAL_CaptureFrameBuffer");
    if (!init || !create || !destroy || !capture) {
        fprintf(stderr, "missing HAL_GAL symbols\n");
        return 1;
    }
    double t0 = now_ms();
    int ret = init();
    printf("HAL_GAL_Init=%d (%.1f ms)\n", ret, now_ms() - t0);
    if (ret)
        return 1;
    surface_t surface;
    memset(&surface, 0, sizeof surface);
    ret = create(width, height, 0, &surface);
    printf("CreateSurface=%d pitch=%u bpp=%u %ux%u format=%u property=%u offset=0x%x\n", ret, surface.pitch,
           surface.bpp, surface.width, surface.height, surface.pixelFormat, surface.property, surface.offset);
    if (ret)
        return 1;
    int fd = open("/dev/gfx", O_RDWR);
    size_t bytes = surface.property ? surface.property : (size_t)surface.pitch * surface.height;
    uint8_t *pixels = fd < 0 ? MAP_FAILED : mmap(0, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, surface.offset);
    if (pixels == MAP_FAILED) {
        perror("open/mmap /dev/gfx");
        destroy(&surface);
        return 1;
    }
    size_t row = (size_t)width * 4;
    uint8_t *previous = malloc((size_t)row * height);
    double *times = calloc(frames, sizeof *times);
    int changed = 0, failures = 0;
    double start = now_ms();
    for (int i = 0; i < frames; ++i) {
        double t = now_ms();
        if ((ret = capture(&surface)) != 0)
            ++failures;
        times[i] = now_ms() - t;
        // Compare a sparse set of rows with the previous capture.
        int differs = 0;
        for (int y = 0; y < height && !differs; y += 16)
            differs = memcmp(previous + y * row, pixels + (size_t)y * surface.pitch, row) != 0;
        for (int y = 0; y < height; y += 16)
            memcpy(previous + y * row, pixels + (size_t)y * surface.pitch, row);
        changed += i > 0 && differs;
    }
    double total = now_ms() - start;
    // Reading the surface: /dev/gfx memory is not CPU-cached, so measure a
    // bulk copy of the whole picture into ordinary memory.
    uint8_t *copy = malloc((size_t)row * height);
    double copy_ms = 1e9;
    for (int i = 0; i < 5; ++i) {
        double t = now_ms();
        for (int y = 0; y < height; ++y)
            memcpy(copy + y * row, pixels + (size_t)y * surface.pitch, row);
        double elapsed = now_ms() - t;
        copy_ms = elapsed < copy_ms ? elapsed : copy_ms;
    }
    printf("bulk copy of %zu bytes: %.1f ms (%.0f MB/s)\n", row * height, copy_ms, row * height / copy_ms / 1e3);
    free(copy);
    qsort(times, frames, sizeof *times, compare);
    printf("%dx%d frames=%d failures=%d fps=%.1f capture p50=%.2f p95=%.2f max=%.2f ms changed=%d\n", width, height,
           frames, failures, frames * 1000.0 / total, times[frames / 2], times[frames * 95 / 100], times[frames - 1],
           changed);
    if (argc > 4) {
        FILE *out = fopen(argv[4], "wb");
        for (int y = 0; out && y < height; ++y)
            fwrite(pixels + (size_t)y * surface.pitch, 1, row, out);
        if (out)
            fclose(out);
    }
    munmap(pixels, bytes);
    close(fd);
    destroy(&surface);
    return failures != 0;
}
