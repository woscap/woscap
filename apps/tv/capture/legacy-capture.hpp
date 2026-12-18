// LG firmware interfaces and call sequences adapted from hyperion-webos
// (MIT, see LICENSE.hyperion-webos), commit 00c932f09208.
#pragma once

#include <array>
#include <cstdint>
#include <initializer_list>
#include <stdexcept>
#include <string>

#include <dlfcn.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace tv_capture {

class FirmwareLibrary {
public:
    explicit FirmwareLibrary(std::initializer_list<const char*> names)
    {
        if (open(names))
            return;
        const std::string reason = dlerror();
        // LG's older libraries use the system log without declaring that they
        // need it, so they only load once it is loaded for the whole process.
        if (dlopen("libPmLogLib.so.3", RTLD_NOW | RTLD_GLOBAL) && open(names))
            return;
        throw std::runtime_error("Could not load the TV's library: " + reason);
    }

    ~FirmwareLibrary() { dlclose(handle); }
    FirmwareLibrary(const FirmwareLibrary&) = delete;
    FirmwareLibrary& operator=(const FirmwareLibrary&) = delete;

    void* get() const { return handle; }

    template<class Function>
    Function symbol(const char* name) const
    {
        const auto function = dlsym(handle, name);
        if (!function)
            throw std::runtime_error(std::string("LG capture API unavailable: ") + name);
        return reinterpret_cast<Function>(function);
    }

private:
    bool open(std::initializer_list<const char*> names)
    {
        for (const auto* name : names) {
            handle = dlopen(name, RTLD_NOW | RTLD_LOCAL);
            if (handle)
                return true;
        }
        return false;
    }

    void* handle = nullptr;
};

class GmCapture {
public:
    GmCapture(uint32_t width, uint32_t height)
    {
        const auto create = library.symbol<int (*)(uint32_t, uint32_t, uint32_t, Surface*)>("GM_CreateSurface");
        if (create(width, height, 0, &surface) != 0)
            throw std::runtime_error("GM_CreateSurface failed.");
    }

    ~GmCapture() { destroy(surface.id); }

    const uint8_t* frame(uint32_t& width, uint32_t& height)
    {
        return capture(surface.id, &width, &height) == 0 ? surface.pixels : nullptr;
    }

private:
    struct Surface {
        uint32_t reserved0;
        uint8_t* pixels;
        uint32_t reserved1[4 + 0x101];
        uint32_t id;
        uint32_t reserved2[2];
    };

    FirmwareLibrary library{"libgm.so.1", "libgm.so"};
    int (*const destroy)(uint32_t) = library.symbol<decltype(destroy)>("GM_DestroySurface");
    int (*const capture)(uint32_t, uint32_t*, uint32_t*) = library.symbol<decltype(capture)>("GM_CaptureGraphicScreen");
    Surface surface{};
};

class DileCapture {
public:
    enum Format : uint32_t { nv12 = 1, nv16 = 4, rgb = 9 };

    DileCapture()
    {
        const auto create = library.symbol<void* (*)(unsigned)>("DILE_VT_Create");
        device = create(0);
        // Some webOS 4 firmware only answers the extended call.
        if (const auto create_ex = reinterpret_cast<void* (*)(unsigned, unsigned)>(dlsym(library.get(), "DILE_VT_CreateEx"));
            !device && create_ex)
            device = create_ex(0, 1);
        if (!device)
            throw std::runtime_error("DILE_VT_Create failed.");
    }

    ~DileCapture()
    {
        if (started)
            stop(device);
        destroy(device);
        if (fd >= 0)
            close(fd);
    }

    void start(uint16_t width, uint16_t height, int fps)
    {
        const auto set_location = library.symbol<int (*)(void*, int)>("DILE_VT_SetVideoFrameOutputDeviceDumpLocation");
        const auto set_region = library.symbol<int (*)(void*, int, Region*)>("DILE_VT_SetVideoFrameOutputDeviceOutputRegion");
        const auto get_limits = library.symbol<int (*)(void*, Limits*)>("DILE_VT_GetVideoFrameOutputDeviceLimitation");
        Limits limits{};
        if (get_limits(device, &limits) != 0 ||
            (limits.maximum.width && width > limits.maximum.width) ||
            (limits.maximum.height && height > limits.maximum.height) ||
            width < limits.min_width || height < limits.min_height)
            throw std::runtime_error("DILE_VT does not support the requested output size.");

        Region region{0, 0, width, height};
        bool configured = false;
        // Display output, scaler output, then the location webOS 3.4 uses.
        for (const int location : {1, 0, 2}) {
            if (set_location(device, location) == 0 && set_region(device, location, &region) == 0) {
                configured = true;
                break;
            }
        }
        if (!configured)
            throw std::runtime_error("DILE_VT could not configure the output region.");

        state.divider = 60 / fps;
        if (set_state(device, frame_divider, &state) != 0)
            throw std::runtime_error("DILE_VT could not configure frame timing.");
        // Firmware that cannot freeze a buffer may tear, but still captures.
        can_freeze = set_state(device, freeze, &state) == 0;

        const auto get_capability = library.symbol<int (*)(void*, Capability*)>("DILE_VT_GetVideoFrameBufferCapability");
        const auto get_properties =
            library.symbol<int (*)(void*, Capability*, Properties*)>("DILE_VT_GetAllVideoFrameBufferProperty");
        if (get_capability(device, &capability) != 0 || !capability.buffers || capability.buffers > mappings.size() ||
            !capability.planes || capability.planes > mappings[0].size())
            throw std::runtime_error("Invalid DILE_VT buffer count.");

        std::array<std::array<uint32_t, 3>, 32> addresses{};
        std::array<uint32_t*, addresses.size()> rows{};
        for (size_t i = 0; i < rows.size(); ++i)
            rows[i] = addresses[i].data();
        Properties properties{};
        properties.addresses = rows.data();
        if (get_properties(device, &capability, &properties) != 0 || !capability.buffers ||
            capability.buffers > mappings.size() || !capability.planes || capability.planes > mappings[0].size())
            throw std::runtime_error("DILE_VT could not read buffer properties.");

        format = properties.format;
        stride = properties.stride;
        const bool rgb_frame = format == rgb;
        const auto output_width = rgb_frame ? stride / 3 : properties.width;
        const auto bytes_per_row = static_cast<uint32_t>(width) * (rgb_frame ? 3 : 1);
        if ((format != nv12 && format != nv16 && !rgb_frame) ||
            capability.planes < (rgb_frame ? 1U : 2U) || properties.height != height ||
            output_width != width || stride < bytes_per_row || stride > 16384)
            throw std::runtime_error("Unsupported DILE_VT capture format or dimensions.");

        // Map only the framebuffer planes returned for this capture session.
        fd = open("/dev/mem", O_RDONLY | O_SYNC | O_CLOEXEC);
        const long page = sysconf(_SC_PAGESIZE);
        if (fd < 0 || page <= 0)
            throw std::runtime_error("DILE_VT could not open framebuffer memory.");
        for (uint32_t i = 0; i < capability.buffers; ++i) {
            mappings[i][0].map(fd, addresses[i][0], static_cast<size_t>(stride) * height, page);
            if (!rgb_frame) {
                const auto chroma_rows = format == nv12 ? height / 2 : height;
                mappings[i][1].map(fd, addresses[i][1], static_cast<size_t>(stride) * chroma_rows, page);
            }
        }

        const auto begin = library.symbol<int (*)(void*)>("DILE_VT_Start");
        started = true;
        if (begin(device) != 0)
            throw std::runtime_error("DILE_VT_Start failed.");
    }

    template<class Publish>
    bool frame(Publish publish)
    {
        if (can_freeze) {
            state.frozen = 1;
            if (set_state(device, freeze, &state) != 0)
                return false;
        }
        uint32_t index = capability.buffers;
        const bool valid = current(device, nullptr, &index) == 0 && index < capability.buffers;
        if (valid)
            publish(format, mappings[index][0].pixels(), mappings[index][1].pixels(), stride);
        if (can_freeze) {
            state.frozen = 0;
            if (set_state(device, freeze, &state) != 0)
                return false;
        }
        return valid;
    }

private:
    struct Region { uint16_t x, y, width, height; };
    struct Limits {
        Region maximum;
        uint8_t input_flags[4];
        uint32_t scale_up[2];
        uint8_t scale_down_flags[4];
        uint32_t min_width, min_height;
    };
    struct OutputState {
        uint8_t enabled, frozen, applied_pq, reserved;
        uint32_t divider;
    };
    struct Capability { uint32_t buffers, planes; };
    struct Properties {
        Format format;
        uint32_t stride, width, height;
        uint32_t** addresses;
    };

    class Mapping {
    public:
        ~Mapping()
        {
            if (base != MAP_FAILED)
                munmap(base, size);
        }

        void map(int fd, uint32_t address, size_t bytes, unsigned long page)
        {
            if (!address)
                throw std::runtime_error("DILE_VT supplied an empty framebuffer address.");
            offset = address % page;
            size = bytes + offset;
            const auto aligned = static_cast<off64_t>(address - offset);
            base = mmap64(nullptr, size, PROT_READ, MAP_SHARED, fd, aligned);
            if (base == MAP_FAILED)
                throw std::runtime_error("DILE_VT could not map a framebuffer plane.");
        }

        const uint8_t* pixels() const
        {
            return base == MAP_FAILED ? nullptr : static_cast<const uint8_t*>(base) + offset;
        }

    private:
        void* base = MAP_FAILED;
        size_t size = 0;
        size_t offset = 0;
    };

    static constexpr uint32_t freeze = 0x02;
    static constexpr uint32_t frame_divider = 0x10;

    FirmwareLibrary library{"libdile_vt.so.0", "libdile_vt.so"};
    void (*const destroy)(void*) = library.symbol<decltype(destroy)>("DILE_VT_Destroy");
    int (*const stop)(void*) = library.symbol<decltype(stop)>("DILE_VT_Stop");
    int (*const set_state)(void*, uint32_t, OutputState*) = library.symbol<decltype(set_state)>("DILE_VT_SetVideoFrameOutputDeviceState");
    int (*const current)(void*, Properties*, uint32_t*) = library.symbol<decltype(current)>("DILE_VT_GetCurrentVideoFrameBufferProperty");
    void* device = nullptr;
    bool started = false;
    bool can_freeze = false;
    int fd = -1;
    OutputState state{};
    Capability capability{};
    Format format{};
    uint32_t stride = 0;
    std::array<std::array<Mapping, 3>, 32> mappings;
};

} // namespace tv_capture
