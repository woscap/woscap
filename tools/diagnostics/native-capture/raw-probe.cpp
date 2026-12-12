#include "vtCaptureApi_c.h"
#include "nv12-1440p.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>
#include <dlfcn.h>
#include <time.h>
#include <unistd.h>

template<class T> T symbol(void* library, const char* name)
{
    auto address = dlsym(library, name);
    if (!address)
        throw std::runtime_error(name);
    return reinterpret_cast<T>(address);
}

void check(int status, const char* name)
{
    if (status)
        throw std::runtime_error(std::string(name) + " returned " + std::to_string(status));
}

struct Capture {
    explicit Capture(void* library)
        : stop(symbol<decltype(&vtCapture_stop)>(library, "vtCapture_stop")),
          postprocess(symbol<decltype(&vtCapture_postprocess)>(library, "vtCapture_postprocess")),
          finalize(symbol<decltype(&vtCapture_finalize)>(library, "vtCapture_finalize")),
          release(symbol<decltype(&vtCapture_release)>(library, "vtCapture_release")),
          driver(symbol<decltype(&vtCapture_create)>(library, "vtCapture_create")())
    {
        if (!driver)
            throw std::runtime_error("could not create driver");
    }

    ~Capture()
    {
        if (running)
            stop(driver, client);
        if (prepared)
            postprocess(driver, client);
        if (initialized)
            finalize(driver, client);
        release(driver);
    }

    decltype(&vtCapture_stop) stop;
    decltype(&vtCapture_postprocess) postprocess;
    decltype(&vtCapture_finalize) finalize;
    decltype(&vtCapture_release) release;
    VT_DRIVER* driver;
    char client[128] = "00";
    bool initialized = false;
    bool prepared = false;
    bool running = false;
};

double now()
{
    timespec value{};
    clock_gettime(CLOCK_MONOTONIC, &value);
    return value.tv_sec + value.tv_nsec * 1e-9;
}

int probe(const char* settings)
{
    int width, height, fps, location;
    char prefix[128];
    char method[16];
    if (std::sscanf(settings, "%dx%d:%d:%d:%15[^:]:%127s", &width, &height, &fps, &location, method, prefix) != 6 ||
        (width != 2560 && width != 3840) || (height != 1440 && height != 2160) ||
        (fps != 30 && fps != 60) || location < 0 || location > 3) {
        std::fprintf(stderr, "Expected WIDTHxHEIGHT:FPS:LOCATION:copy|scale:FILE_PREFIX\n");
        return 2;
    }
    const bool scale = std::strcmp(method, "scale") == 0;
    if ((scale && (width != 3840 || height != 2160)) ||
        (!scale && std::strcmp(method, "copy") != 0))
        return 2;
    const int output_width = scale ? 2560 : width;
    const int output_height = scale ? 1440 : height;
    const size_t bytes = output_width * output_height * 3 / 2;
    std::vector<uint8_t> frame(bytes), first(bytes);
    try {
        void* lib = dlopen("libvtcapture.so.1", RTLD_NOW);
        if (!lib)
            throw std::runtime_error(dlerror());

        {
            Capture cap(lib);
            check(symbol<decltype(&vtCapture_init)>(lib, "vtCapture_init")(
                cap.driver, "hyperion-webos_service", cap.client), "init");
            cap.initialized = true;
            _LibVtCaptureProperties request{location, {0, 0}, {static_cast<int16_t>(width),
                static_cast<int16_t>(height)}, 3, fps};
            check(symbol<decltype(&vtCapture_preprocess)>(lib, "vtCapture_preprocess")(
                cap.driver, cap.client, &request), "preprocess");
            cap.prepared = true;
            _LibVtCapturePlaneInfo plane{};
            check(symbol<decltype(&vtCapture_planeInfo)>(lib, "vtCapture_planeInfo")(
                cap.driver, cap.client, &plane), "planeInfo");
            std::fprintf(stderr, "Requested %dx%d at %d fps point %d; stride=%d region=%d,%d,%d,%d active=%d,%d,%d,%d\n",
                width, height, fps, location, plane.stride, plane.planeregion.a, plane.planeregion.b,
                plane.planeregion.c, plane.planeregion.d, plane.activeregion.a, plane.activeregion.b,
                plane.activeregion.c, plane.activeregion.d);
            if (plane.planeregion.c != width || plane.planeregion.d != height || plane.stride < width)
                throw std::runtime_error("returned format differs from request");

            cap.running = true;
            check(symbol<decltype(&vtCapture_process)>(lib, "vtCapture_process")(
                cap.driver, cap.client), "process");
            auto current = symbol<decltype(&vtCapture_currentCaptureBuffInfo)>(lib, "vtCapture_currentCaptureBuffInfo");
            const double start = now();
            const double warmup_end = start + 0.7;
            const double duration = scale ? 8.0 : 2.0;
            const double end = warmup_end + duration;
            const char* last = nullptr;
            unsigned count = 0;
            double copy_total = 0, copy_max = 0;
            while (now() < end) {
                _LibVtCaptureBufferInfo raw{};
                if (current(cap.driver, &raw) || !raw.start_addr0 || !raw.start_addr1 || raw.start_addr0 == last) {
                    usleep(750);
                    continue;
                }
                last = raw.start_addr0;
                const double begin = now();
                if (begin < warmup_end)
                    continue;
                if (!count)
                    std::fprintf(stderr, "Buffer sizes Y=%d UV=%d\n", raw.size0, raw.size1);
                if (raw.size0 < plane.stride * (height - 1) + width ||
                    raw.size1 < plane.stride * (height / 2 - 1) + width)
                    throw std::runtime_error("buffer is too short for the reported layout");
                if (scale) {
                    tv_capture::scale_nv12_4k_to_1440p(
                        reinterpret_cast<const uint8_t*>(raw.start_addr0),
                        reinterpret_cast<const uint8_t*>(raw.start_addr1), plane.stride,
                        frame.data(), frame.data() + output_width * output_height, output_width);
                } else {
                    for (int y = 0; y < height; ++y)
                        std::memcpy(frame.data() + y * width, raw.start_addr0 + y * plane.stride, width);
                    for (int y = 0; y < height / 2; ++y)
                        std::memcpy(frame.data() + (height + y) * width, raw.start_addr1 + y * plane.stride, width);
                }
                const double copy = now() - begin;
                copy_total += copy;
                if (copy > copy_max)
                    copy_max = copy;
                if (!count++)
                    first = frame;
            }
            if (!count)
                throw std::runtime_error("no completed frames");
            std::fprintf(stderr, "%s to %dx%d: %u buffer switches in %.0f s (%.1f fps), mean %.2f ms max %.2f ms\n",
                scale ? "Scaled" : "Copied", output_width, output_height, count, duration, count / duration, 1e3 * copy_total / count, 1e3 * copy_max);
        }

        const std::vector<uint8_t>* samples[] = {&first, &frame};
        const char* suffixes[] = {"-first.nv12", "-last.nv12"};
        for (int i = 0; i < 2; ++i) {
            std::string filename = std::string(prefix) + suffixes[i];
            auto* output = std::fopen(filename.c_str(), "wb");
            if (!output)
                throw std::runtime_error("could not open " + filename);
            const auto written = std::fwrite(samples[i]->data(), 1, bytes, output);
            const int close_status = std::fclose(output);
            if (written != bytes || close_status)
                throw std::runtime_error("short write to " + filename);
        }
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}

#ifdef CAPTURE_PRELOAD
__attribute__((constructor)) static void capture_probe()
{
    if (const char* settings = std::getenv("TVSTREAM_RAW_PROBE"))
        _exit(probe(settings));
}
#else
int main(int argc, char** argv)
{
    return argc == 2 ? probe(argv[1]) : 2;
}
#endif
