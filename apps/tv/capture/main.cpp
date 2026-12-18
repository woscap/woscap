// woscap's capture-only process. The LG libvtcapture call sequence is
// adapted from webOS Brew's MIT-licensed hyperion-webos libvtcapture backend.
#include "shared-capture.h"
#include "gpu-input.h"
#include "legacy-capture.hpp"
#include "vtCaptureApi_c.h"

#if WOSCAP_RING_WIDTH == 2560 && WOSCAP_RING_HEIGHT == 1440
#include "nv12-1440p.hpp"
#endif

#include <algorithm>
#include <array>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <memory>
#include <string>

#include <dlfcn.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

namespace {
constexpr bool scale_1440p = RING_WIDTH == 2560 && RING_HEIGHT == 1440;
constexpr int source_width = scale_1440p ? 3840 : RING_WIDTH;
constexpr int source_height = scale_1440p ? 2160 : RING_HEIGHT;

class CaptureConfigurationError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class GpuInput {
public:
    ~GpuInput()
    {
        for (const auto& plane : planes) {
            if (plane.data)
                munmap(plane.data, plane.size);
            if (plane.fd >= 0)
                close(plane.fd);
        }
    }

    GpuInput() = default;
    GpuInput(const GpuInput&) = delete;
    GpuInput& operator=(const GpuInput&) = delete;

    void open()
    {
        constexpr timeval timeout{4, 0};
        int fds[GPU_INPUT_FDS];
        const int result = setsockopt(GPU_INPUT_FD, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0
            ? gpu_input_receive(GPU_INPUT_FD, fds) : -1;
        const int error = errno;
        close(GPU_INPUT_FD);
        if (result != 0)
            throw std::runtime_error(std::string("Could not receive GPU input buffers: ") + std::strerror(error));
        for (int i = 0; i < GPU_INPUT_FDS; ++i) {
            planes[i].fd = fds[i];
            planes[i].size = RING_WIDTH * (i % GPU_INPUT_PLANES ? RING_HEIGHT / 2 : RING_HEIGHT);
        }
        for (auto& plane : planes) {
            void* mapped = mmap(nullptr, plane.size, PROT_READ | PROT_WRITE, MAP_SHARED, plane.fd, 0);
            if (mapped == MAP_FAILED)
                throw std::runtime_error(std::string("Could not map GPU input buffer: ") + std::strerror(errno));
            plane.data = static_cast<uint8_t*>(mapped);
        }
    }

    void copy(const _LibVtCaptureBufferInfo& frame, int stride)
    {
        copy_plane(planes[next * GPU_INPUT_PLANES], frame.start_addr0, RING_HEIGHT, stride);
        copy_plane(planes[next * GPU_INPUT_PLANES + 1], frame.start_addr1, RING_HEIGHT / 2, stride);
    }

    int next = 0;

private:
    struct Plane {
        int fd = -1;
        size_t size = 0;
        uint8_t* data = nullptr;
    };
    std::array<Plane, GPU_INPUT_FDS> planes{};

    static void copy_plane(const Plane& plane, const char* src, int height, int stride)
    {
        if (gpu_input_sync(plane.fd, 0) != 0)
            throw std::runtime_error(std::string("Could not begin GPU input write: ") + std::strerror(errno));
        shared_capture_copy_plane(plane.data, RING_WIDTH, height, reinterpret_cast<const uint8_t*>(src), stride);
        if (gpu_input_sync(plane.fd, 1) != 0)
            throw std::runtime_error(std::string("Could not finish GPU input write: ") + std::strerror(errno));
    }
};

volatile std::sig_atomic_t stopping = 0;

void stop(int)
{
    stopping = 1;
}

template<class Function>
Function load_symbol(void* library, const char* name)
{
    const auto symbol = dlsym(library, name);
    if (!symbol)
        throw std::runtime_error(std::string("LG capture API unavailable: ") + name);
    return reinterpret_cast<Function>(symbol);
}

class CaptureApi {
public:
    explicit CaptureApi(void* library)
        : create(load_symbol<decltype(create)>(library, "vtCapture_create")),
          init(load_symbol<decltype(init)>(library, "vtCapture_init")),
          preprocess(load_symbol<decltype(preprocess)>(library, "vtCapture_preprocess")),
          plane_info(load_symbol<decltype(plane_info)>(library, "vtCapture_planeInfo")),
          process(load_symbol<decltype(process)>(library, "vtCapture_process")),
          current(load_symbol<decltype(current)>(library, "vtCapture_currentCaptureBuffInfo")),
          stop(load_symbol<decltype(stop)>(library, "vtCapture_stop")),
          postprocess(load_symbol<decltype(postprocess)>(library, "vtCapture_postprocess")),
          finalize(load_symbol<decltype(finalize)>(library, "vtCapture_finalize")),
          release(load_symbol<decltype(release)>(library, "vtCapture_release")) {}

    decltype(&vtCapture_create) create;
    decltype(&vtCapture_init) init;
    decltype(&vtCapture_preprocess) preprocess;
    decltype(&vtCapture_planeInfo) plane_info;
    decltype(&vtCapture_process) process;
    decltype(&vtCapture_currentCaptureBuffInfo) current;
    decltype(&vtCapture_stop) stop;
    decltype(&vtCapture_postprocess) postprocess;
    decltype(&vtCapture_finalize) finalize;
    decltype(&vtCapture_release) release;
};

class CaptureDevice {
public:
    explicit CaptureDevice(const CaptureApi& capture_api) : api(capture_api), driver(api.create())
    {
        if (!driver)
            throw std::runtime_error("Could not create LG capture driver.");
    }

    ~CaptureDevice()
    {
        if (running)
            api.stop(driver, client);
        if (prepared)
            api.postprocess(driver, client);
        if (initialized)
            api.finalize(driver, client);
        api.release(driver);
    }

    CaptureDevice(const CaptureDevice&) = delete;
    CaptureDevice& operator=(const CaptureDevice&) = delete;

    void start(int fps)
    {
        check(api.init(driver, "woscap_service", client), "acquire the capture device");
        initialized = true;
        constexpr VT_DUMP_T display_output = 2;
        _LibVtCaptureProperties settings{display_output, {0, 0}, {source_width, source_height}, 3, fps};
        const int status = api.preprocess(driver, client, &settings);
        if (status != 0 && status != 17)
            throw CaptureConfigurationError("Could not configure HDMI capture (LG status " + std::to_string(status) + ").");
        check(status, "configure HDMI capture");
        prepared = true;

        _LibVtCapturePlaneInfo plane{};
        check(api.plane_info(driver, client, &plane), "read the capture format");
        if (plane.planeregion.c != source_width || plane.planeregion.d != source_height ||
            plane.stride < source_width || (scale_1440p && plane.stride % 2))
            throw std::runtime_error("LG did not supply the requested NV12 capture format.");
        stride = plane.stride;
        // The firmware can start some work before reporting a process error.
        running = true;
        check(api.process(driver, client), "start HDMI capture");
    }

    // The buffer LG reports as current, or an empty one if there is none.
    _LibVtCaptureBufferInfo current()
    {
        _LibVtCaptureBufferInfo frame{};
        if (api.current(driver, &frame) != 0 || !frame.start_addr0 || !frame.start_addr1)
            return {};
        return frame;
    }

    // Returns false if the TV changed the buffer during the copy, which can tear.
    bool submit(struct frame_ring* ring, const _LibVtCaptureBufferInfo& frame, [[maybe_unused]] GpuInput* gpu)
    {
#if WOSCAP_RING_WIDTH == 2560 && WOSCAP_RING_HEIGHT == 1440
        if (frame.size0 < (source_height - 1) * stride + source_width ||
            frame.size1 < (source_height / 2 - 1) * stride + source_width)
            throw std::runtime_error("LG supplied a short 4K capture buffer.");
        const uint64_t captured = ring_now_us();
        uint32_t number;
        auto* slot = shared_capture_claim(ring, &number);
        if (!slot)
            return true;
        const auto before = sample(frame);
        tv_capture::scale_nv12_4k_to_1440p(reinterpret_cast<const uint8_t*>(frame.start_addr0),
                                          reinterpret_cast<const uint8_t*>(frame.start_addr1), stride,
                                          slot->data, slot->data + RING_WIDTH * RING_HEIGHT, RING_WIDTH);
        if (sample(frame) != before) {
            ring_store(&slot->state, RING_FREE);
            return false;
        }
        shared_capture_publish(ring, slot, number, captured);
        return true;
#else
        if (gpu) {
            const uint64_t captured = ring_now_us();
            const uint32_t number = __atomic_add_fetch(&ring->sequence, 1, __ATOMIC_RELAXED);
            auto* slot = &ring->slots[gpu->next];
            if (!ring_claim(slot, RING_FREE, RING_WRITING)) {
                __atomic_add_fetch(&ring->dropped, 1, __ATOMIC_RELAXED);
                return true;
            }
            const auto before = sample(frame);
            gpu->copy(frame, stride);
            if (sample(frame) != before) {
                ring_store(&slot->state, RING_FREE);
                return false;
            }
            shared_capture_publish(ring, slot, number, captured);
            gpu->next = (gpu->next + 1) % GPU_INPUT_SLOTS;
            return true;
        }
        const auto before = sample(frame);
        shared_capture_submit(ring, RING_WIDTH, RING_HEIGHT,
                              reinterpret_cast<const uint8_t*>(frame.start_addr0),
                              reinterpret_cast<const uint8_t*>(frame.start_addr1), stride, stride);
        return sample(frame) == before;
#endif
    }

private:
    // A few pixels from 16 rows spread down the picture.
    std::array<uint8_t, 16 * 64> sample(const _LibVtCaptureBufferInfo& frame) const
    {
        std::array<uint8_t, 16 * 64> pixels;
        for (int i = 0; i < 16; ++i)
            std::memcpy(&pixels[i * 64], frame.start_addr0 +
                (i * source_height / 16 + 33) * stride + (source_width / 16) * i, 64);
        return pixels;
    }

    static void check(int status, const char* operation)
    {
        if (status == 0)
            return;
        if (status == 17)
            throw std::runtime_error(std::string("LG capture is busy or still starting while trying to ") + operation);
        throw std::runtime_error(std::string("Could not ") + operation + " (LG status " + std::to_string(status) + ").");
    }

    const CaptureApi& api;
    VT_DRIVER* const driver;
    VT_CLIENTID_T client[128] = "00";
    int stride = 0;
    bool initialized = false;
    bool prepared = false;
    bool running = false;
};

struct frame_ring* open_ring(const char* path)
{
    // The encoder creates and marks the ring ready before capture can use it.
    for (int attempt = 0; attempt < 40 && !stopping; ++attempt) {
        const int fd = open(path, O_RDWR | O_NOFOLLOW | O_CLOEXEC);
        if (fd >= 0) {
            auto* ring = shared_capture_open_fd(fd);
            close(fd);
            if (ring)
                return ring;
        }
        usleep(25000);
    }
    return nullptr;
}

void sleep_until(uint64_t time_us)
{
    const timespec deadline{static_cast<time_t>(time_us / 1000000), static_cast<long>((time_us % 1000000) * 1000)};
    clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &deadline, nullptr);
}

// On the B5, LG switches every 16.1 ms and pauses for one interval about twice a
// second, so a 32 ms gap does not mean a lost picture.
// Takes each picture when LG switches to a new buffer, so capture follows the
// HDMI signal. With timer set, samples at a fixed rate regardless of the signal.
void capture_frames(const CaptureApi& api, struct frame_ring* ring, int fps, bool timer, GpuInput* gpu)
{
    constexpr uint64_t second = 1000000, report = 10 * second, poll = 500;
    const uint64_t period = second / fps;
    CaptureDevice device(api);
    device.start(fps);
    uint64_t last_frame = ring_now_us(), window = last_frame, longest_gap = 0, longest_copy = 0, copy_time = 0;
    unsigned frames = 0, changed = 0, late = 0, unswitched = 0;
    const char* last_buffer = nullptr;
    while (!stopping && !ring_load(&ring->stopped)) {
        const uint64_t now = ring_now_us();
        const auto frame = device.current();
        if (!frame.start_addr0) {
            if (now - last_frame > 3 * second)
                throw std::runtime_error("LG capture has not returned a frame for three seconds.");
            sleep_until(now + (timer ? period : poll));
            continue;
        }
        const bool switched = frame.start_addr0 != last_buffer;
        if (!timer && !switched) {
            if (now - last_frame < period * 5 / 2) {
                sleep_until(now + poll);
                continue;
            }
            // Keep the stream alive if the TV stops switching buffers.
            if (++unswitched == 10) {
                std::fputs("Capture: the TV is not switching buffers; using a timer.\n", stderr);
                timer = true;
            }
        } else {
            unswitched = 0;
        }
        changed += !device.submit(ring, frame, gpu);
        const uint64_t copied = ring_now_us() - now;
        if (last_buffer) {
            longest_gap = std::max(longest_gap, now - last_frame);
            late += now - last_frame > period * 9 / 4;
        }
        copy_time += copied;
        longest_copy = std::max(longest_copy, copied);
        ++frames;
        last_buffer = frame.start_addr0;
        last_frame = now;
        if (now - window >= report) {
            std::fprintf(stderr, "Capture: %s fps=%.2f late=%u longest_gap=%.1fms copy=%.1f/%.1fms changed_during_copy=%u\n",
                         timer ? "timer" : "synced", frames * 1e6 / (now - window), late, longest_gap / 1000.0,
                         copy_time / 1000.0 / frames, longest_copy / 1000.0, changed);
            window = now;
            longest_gap = longest_copy = copy_time = 0;
            frames = changed = late = 0;
        }
        // When synced, start looking shortly before the next picture is due.
        sleep_until(now + (timer ? period : period * 3 / 4));
    }
}

// Converts packed RGB or BGRA into the ring's NV12, scaling to the ring
// size by nearest sample. bpp is 3 for RGB and 4 for BGRA.
template <int bpp>
void publish_rgb(struct frame_ring* ring, const uint8_t* pixels, int width, int height, size_t stride,
                 uint64_t captured)
{
    constexpr int r_index = bpp == 3 ? 0 : 2;
    constexpr int b_index = bpp == 3 ? 2 : 0;
    uint32_t sequence;
    auto* slot = shared_capture_claim(ring, &sequence);
    if (!slot)
        return;
    static std::array<int, RING_WIDTH> columns{};
    for (int x = 0; x < RING_WIDTH; ++x)
        columns[x] = (x * width / RING_WIDTH) * bpp;
    auto* uv = slot->data + RING_WIDTH * RING_HEIGHT;
    for (int y = 0; y < RING_HEIGHT; ++y) {
        const auto* row = pixels + static_cast<size_t>(y * height / RING_HEIGHT) * stride;
        auto* luma = slot->data + y * RING_WIDTH;
        for (int x = 0; x < RING_WIDTH; ++x) {
            const auto* p = row + columns[x];
            luma[x] = 16 + ((47 * p[r_index] + 157 * p[1] + 16 * p[b_index] + 128) >> 8);
        }
        if (y % 2)
            continue;
        auto* chroma = uv + (y / 2) * RING_WIDTH;
        for (int x = 0; x < RING_WIDTH; x += 2) {
            const auto* p = row + columns[x];
            const int r = p[r_index], g = p[1], b = p[b_index];
            chroma[x] = 128 + ((-26 * r - 87 * g + 112 * b + 128) >> 8);
            chroma[x + 1] = 128 + ((112 * r - 102 * g - 10 * b + 128) >> 8);
        }
    }
    shared_capture_publish(ring, slot, sequence, captured);
}

// Converts a ring-sized BGRA picture to NV12 with the same arithmetic as
// publish_rgb. It reads each pixel once, in order, which suits the uncached
// /dev/gfx surface (scattered byte reads there are ten times slower). The
// loops are plain so GCC vectorizes them at -O3 (64-byte vld4 loads).
void publish_bgra(struct frame_ring* ring, const uint8_t* pixels, size_t stride, uint64_t captured)
{
    uint32_t sequence;
    auto* slot = shared_capture_claim(ring, &sequence);
    if (!slot)
        return;
    auto* uv = slot->data + RING_WIDTH * RING_HEIGHT;
    // Each row is read from the surface once, into cached memory.
    alignas(64) static uint8_t cached[RING_WIDTH * 4];
    for (int y = 0; y < RING_HEIGHT; ++y) {
        std::memcpy(cached, pixels + static_cast<size_t>(y) * stride, sizeof cached);
        const uint8_t* __restrict row = cached;
        uint8_t* __restrict luma = slot->data + y * RING_WIDTH;
        for (int x = 0; x < RING_WIDTH; ++x)
            luma[x] = 16 + ((47 * row[4 * x + 2] + 157 * row[4 * x + 1] + 16 * row[4 * x] + 128) >> 8);
        if (y % 2)
            continue;
        uint8_t* __restrict chroma = uv + (y / 2) * RING_WIDTH;
        for (int x = 0; x < RING_WIDTH; x += 2) {
            const int r = row[4 * x + 2], g = row[4 * x + 1], b = row[4 * x];
            chroma[x] = 128 + ((-26 * r - 87 * g + 112 * b + 128) >> 8);
            chroma[x + 1] = 128 + ((112 * r - 102 * g - 10 * b + 128) >> 8);
        }
    }
    shared_capture_publish(ring, slot, sequence, captured);
}

void capture_ui(struct frame_ring* ring)
{
    // The worker supplies packed RGB from the graphic plane at native 1080p.
    constexpr int width = 1920;
    constexpr int height = 1080;
    std::string rgb(width * height * 3, '\0');
    while (!stopping && !ring_load(&ring->stopped) &&
           std::fread(rgb.data(), 1, rgb.size(), stdin) == rgb.size())
        publish_rgb<3>(ring, reinterpret_cast<const uint8_t*>(rgb.data()), width, height, width * 3,
                       ring_now_us());
}

template<class Capture>
void capture_legacy_frames(struct frame_ring* ring, int fps, const char* backend, Capture capture)
{
    const uint64_t period = 1000000 / fps;
    uint64_t next = ring_now_us(), last_frame = next;
    bool first_frame = true;
    while (!stopping && !ring_load(&ring->stopped)) {
        if (capture()) {
            last_frame = ring_now_us();
            if (first_frame) {
                std::fprintf(stderr, "Capture backend: %s.\n", backend);
                first_frame = false;
            }
        } else if (ring_now_us() - last_frame >= 3000000) {
            throw std::runtime_error(std::string(backend) + " has not returned a usable frame for three seconds.");
        }
        next = std::max(next + period, ring_now_us());
        sleep_until(next);
    }
}

void capture_gm(struct frame_ring* ring, int fps)
{
    constexpr uint32_t width = 1920, height = 1080;
    tv_capture::GmCapture device(width, height);
    capture_legacy_frames(ring, fps, "libgm", [&] {
        auto frame_width = width;
        auto frame_height = height;
        const auto* pixels = device.frame(frame_width, frame_height);
        if (!pixels || !frame_width || frame_width > width || !frame_height || frame_height > height)
            return false;
        if (frame_width == RING_WIDTH && frame_height == RING_HEIGHT)
            publish_bgra(ring, pixels, frame_width * 4, ring_now_us());
        else
            publish_rgb<4>(ring, pixels, frame_width, frame_height, frame_width * 4, ring_now_us());
        return true;
    });
}

void capture_dile(struct frame_ring* ring, int fps)
{
    using Device = tv_capture::DileCapture;
    Device device;
    device.start(RING_WIDTH, RING_HEIGHT, fps);
    // Device memory is not CPU-cached: copy it in order before reading pixels.
    std::string cached;
    capture_legacy_frames(ring, fps, "libdile_vt", [&] {
        return device.frame([&](Device::Format format, const uint8_t* luma, const uint8_t* chroma, int stride) {
            const auto captured = ring_now_us();
            if (format == Device::rgb) {
                cached.assign(reinterpret_cast<const char*>(luma), static_cast<size_t>(stride) * RING_HEIGHT);
                publish_rgb<3>(ring, reinterpret_cast<const uint8_t*>(cached.data()), RING_WIDTH, RING_HEIGHT, stride,
                               captured);
                return;
            }
            uint32_t sequence;
            auto* slot = shared_capture_claim(ring, &sequence);
            if (!slot)
                return;
            shared_capture_copy_plane(slot->data, RING_WIDTH, RING_HEIGHT, luma, stride);
            auto* uv = slot->data + RING_WIDTH * RING_HEIGHT;
            if (format == Device::nv12) {
                shared_capture_copy_plane(uv, RING_WIDTH, RING_HEIGHT / 2, chroma, stride);
            } else {
                // NV16 has one chroma row per luma row. Average adjacent rows for NV12.
                static std::array<uint8_t, RING_WIDTH> top, bottom;
                for (int y = 0; y < RING_HEIGHT / 2; ++y) {
                    const auto* rows = chroma + static_cast<size_t>(2 * y) * stride;
                    std::memcpy(top.data(), rows, top.size());
                    std::memcpy(bottom.data(), rows + stride, bottom.size());
                    uint8_t* __restrict out = uv + static_cast<size_t>(y) * RING_WIDTH;
                    for (int x = 0; x < RING_WIDTH; ++x)
                        out[x] = (top[x] + bottom[x] + 1) / 2;
                }
            }
            shared_capture_publish(ring, slot, sequence, captured);
        });
    });
}

// LG's HAL_GAL copies the composited webOS UI into a surface in /dev/gfx
// memory. The call sequence follows hyperion-webos's libhalgal backend.
struct HalGalSurface {
    uint32_t offset;
    uint32_t* physical_address;
    uint16_t pitch, bpp, width, height, pixel_format;
    uint32_t palette[257];
    uint32_t property;
    uint32_t vendor_data;
};

// Returns 4 when the firmware has no usable HAL_GAL capture, so the
// controller can fall back to Luna screenshots.
int capture_ui_framebuffer(struct frame_ring* ring, int fps)
{
    // 960x540 would capture in 3 ms, but halves the UI's text resolution.
    constexpr int width = 1920;
    constexpr int height = 1080;
    void* library = nullptr;
    for (const auto* name : {"libhalgal.so.1", "libhalgal.so.0", "libhalgal.so.2", "libhalgal.so"}) {
        library = dlopen(name, RTLD_NOW | RTLD_LOCAL);
        if (library)
            break;
    }
    if (!library) {
        std::fprintf(stderr, "UI capture: no libhalgal: %s\n", dlerror());
        return 4;
    }
    using Init = int (*)();
    using Create = int (*)(uint32_t, uint32_t, uint32_t, HalGalSurface*);
    using Surface = int (*)(HalGalSurface*);
    const auto init = reinterpret_cast<Init>(dlsym(library, "HAL_GAL_Init"));
    const auto create = reinterpret_cast<Create>(dlsym(library, "HAL_GAL_CreateSurface"));
    const auto destroy = reinterpret_cast<Surface>(dlsym(library, "HAL_GAL_DestroySurface"));
    const auto capture = reinterpret_cast<Surface>(dlsym(library, "HAL_GAL_CaptureFrameBuffer"));
    HalGalSurface surface{};
    int result = 4;
    int fd = -1;
    void* mapped = MAP_FAILED;
    size_t bytes = 0;
    if (!init || !create || !destroy || !capture || init() != 0 || create(width, height, 0, &surface) != 0) {
        std::fputs("UI capture: HAL_GAL is unavailable.\n", stderr);
        dlclose(library);
        return 4;
    }
    bytes = surface.property ? surface.property : static_cast<size_t>(surface.pitch) * surface.height;
    fd = open("/dev/gfx", O_RDWR | O_CLOEXEC);
    if (fd >= 0)
        mapped = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, surface.offset);
    if (mapped == MAP_FAILED || surface.bpp != 32 || surface.pitch < width * 4) {
        std::fprintf(stderr, "UI capture: cannot map the HAL_GAL surface (bpp=%u pitch=%u).\n", surface.bpp,
                     surface.pitch);
    } else {
        std::fprintf(stderr, "UI capture: HAL_GAL framebuffer %dx%d at %d fps.\n", width, height, fps);
        result = 0;
        // /dev/gfx memory is not CPU-cached: scattered reads cost 250 ms per
        // 1080p frame, while sequential 64-byte reads take about 23 ms. A
        // ring of the surface's size converts straight from the surface; the
        // 1440p ring scales from a copy in ordinary memory.
        constexpr bool same_size = RING_WIDTH == width && RING_HEIGHT == height;
        const auto* surface_pixels = static_cast<const uint8_t*>(mapped);
        const size_t row = static_cast<size_t>(width) * 4;
        std::string staging(same_size ? 0 : row * height, '\0');
        const auto* pixels = reinterpret_cast<const uint8_t*>(staging.data());
        const uint64_t period = 1000000 / fps;
        uint64_t window = ring_now_us(), next = window;
        uint64_t capture_time = 0, convert_time = 0;
        unsigned frames = 0, failures = 0;
        while (!stopping && !ring_load(&ring->stopped)) {
            const uint64_t start = ring_now_us();
            if (capture(&surface) != 0) {
                if (++failures >= 30) {
                    std::fputs("UI capture: HAL_GAL capture keeps failing.\n", stderr);
                    result = 1;
                    break;
                }
            } else {
                const uint64_t captured = ring_now_us();
                if constexpr (same_size) {
                    publish_bgra(ring, surface_pixels, surface.pitch, captured);
                } else {
                    for (int y = 0; y < height; ++y)
                        std::memcpy(&staging[y * row], surface_pixels + static_cast<size_t>(y) * surface.pitch, row);
                    publish_rgb<4>(ring, pixels, width, height, row, captured);
                }
                capture_time += captured - start;
                convert_time += ring_now_us() - captured;
                ++frames;
            }
            const uint64_t now = ring_now_us();
            if (now - window >= 5000000 && frames) {
                std::fprintf(stderr, "UI capture: fps=%.1f capture=%.1fms convert=%.1fms failures=%u\n",
                             frames * 1e6 / (now - window), capture_time / 1000.0 / frames,
                             convert_time / 1000.0 / frames, failures);
                window = now;
                frames = failures = 0;
                capture_time = convert_time = 0;
            }
            // Keep a steady rate; when a frame runs late, start the next at once.
            next = std::max(next + period, now);
            sleep_until(next);
        }
    }
    if (mapped != MAP_FAILED)
        munmap(mapped, bytes);
    if (fd >= 0)
        close(fd);
    destroy(&surface);
    dlclose(library);
    return result;
}

void capture_hdmi(struct frame_ring* ring, int fps, bool timer, GpuInput* gpu)
{
    std::unique_ptr<tv_capture::FirmwareLibrary> library;
    try {
        library = std::make_unique<tv_capture::FirmwareLibrary>(
            std::initializer_list<const char*>{"libvtcapture.so.1", "libvtcapture.so"});
    } catch (const std::exception& error) {
        // Only firmware without libvtcapture (webOS 4 and older) uses
        // libdile_vt, which reads the picture through /dev/mem. A TV that has
        // libvtcapture never gets there, whatever goes wrong with it.
        if (scale_1440p || gpu)
            throw;
        std::fprintf(stderr, "%s; using libdile_vt.\n", error.what());
        capture_dile(ring, fps);
        return;
    }
    capture_frames(CaptureApi(library->get()), ring, fps, timer, gpu);
}
} // namespace

#ifdef WOSCAP_CAPTURE_MODULE
extern "C" int woscap_capture_1440p(int argc, char** argv)
#else
int main(int argc, char** argv)
#endif
{
    // The installed executable keeps its Luna role while the module uses
    // the matching 1440p ring layout.
    if (!scale_1440p && (argc == 5 || argc == 6) && std::strcmp(argv[3], "1440p") == 0) {
        void* module = dlopen(argv[4], RTLD_NOW | RTLD_LOCAL);
        if (!module) {
            std::fprintf(stderr, "Could not load 1440p capture: %s\n", dlerror());
            return 1;
        }
        int result = 1;
        try {
            const auto run = load_symbol<int (*)(int, char**)>(module, "woscap_capture_1440p");
            char* args[] = {argv[0], argv[1], argv[2], argc == 6 ? argv[5] : nullptr, nullptr};
            result = run(argc - 2, args);
        } catch (const std::exception& error) {
            std::fprintf(stderr, "%s\n", error.what());
        }
        dlclose(module);
        return result;
    }
    const bool timer = argc == 4 && std::strcmp(argv[3], "timer") == 0;
    const bool direct = argc == 4 && std::strcmp(argv[3], "direct") == 0;
    const bool ui = argc == 4 && std::strcmp(argv[3], "ui") == 0;
    const bool ui_framebuffer = argc == 4 && std::strcmp(argv[3], "ui-framebuffer") == 0;
    const bool keep_ring = ui || ui_framebuffer || (argc == 4 && std::strcmp(argv[3], "keep-ring") == 0);
    if (scale_1440p && direct) {
        std::fputs("Direct GPU input is unavailable in the 1440p capture build.\n", stderr);
        return 2;
    }
    if (argc < 3 || argc > 4 || (std::strcmp(argv[2], "30") && std::strcmp(argv[2], "60")) ||
        (argc == 4 && !timer && !direct && !keep_ring)) {
        std::fputs("Usage: woscapd RING_PATH 30|60 [timer|direct|ui|ui-framebuffer|keep-ring]\n", stderr);
        return 2;
    }
    std::signal(SIGTERM, stop);
    std::signal(SIGINT, stop);

    int result = 0;
    auto* ring = open_ring(argv[1]);
    if (ring) {
        try {
            GpuInput gpu;
            if (direct) {
                gpu.open();
                std::fputs("Capture: writing directly to GPU input buffers.\n", stderr);
            }
            const int fps = argv[2][0] == '3' ? 30 : 60;
            if (ui) {
                capture_ui(ring);
            } else if (ui_framebuffer) {
                result = capture_ui_framebuffer(ring, fps);
                if (result && !stopping && !ring_load(&ring->stopped)) {
                    std::fputs("HAL_GAL unavailable; trying libgm.\n", stderr);
                    capture_gm(ring, fps);
                    result = 0;
                }
            } else {
                capture_hdmi(ring, fps, timer, direct ? &gpu : nullptr);
            }
        } catch (const CaptureConfigurationError& error) {
            std::fprintf(stderr, "%s\n", error.what());
            result = 3;
        } catch (const std::exception& error) {
            std::fprintf(stderr, "%s\n", error.what());
            result = 1;
        }
        if (keep_ring)
            munmap(ring, sizeof(*ring));
        else
            shared_capture_close(ring);
    } else if (!stopping) {
        std::fputs("Could not open the capture ring initialized by the encoder.\n", stderr);
        result = 1;
    }
    return result;
}
