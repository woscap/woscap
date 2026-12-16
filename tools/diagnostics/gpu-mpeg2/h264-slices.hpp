#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

// One access unit. Slices can finish in any order, but H.264 requires
// macroblock order at the decoder. Keep allocations across pictures.
class H264Slices {
    struct Slice {
        std::vector<uint8_t> bytes;
        std::vector<bool> seen;
    };
    std::array<Slice, 6> parts;
    uint32_t pending = 0, total = 0;

public:
    static constexpr uint32_t chunk = 1200;
    static bool valid(uint32_t index, uint32_t size, uint32_t offset, size_t length)
    {
        return index < 6 && size && size <= (1u << 20) && offset < size &&
               offset % chunk == 0 && length == (size - offset < chunk ? size - offset : chunk);
    }

    void reset()
    {
        pending = parts.size(); // one placeholder per slice until its size arrives
        total = 0;
        for (auto& part : parts)
            part.bytes.clear();
    }

    // Returns the complete picture size exactly once, otherwise zero.
    uint32_t accept(uint32_t index, uint32_t size, uint32_t offset, const uint8_t* data,
                    size_t length, uint32_t limit)
    {
        if (!pending || !valid(index, size, offset, length))
            return 0;
        auto& part = parts[index];
        if (part.bytes.empty()) {
            if (total + size > limit)
                return 0;
            total += size;
            part.bytes.resize(size);
            const auto count = (size + chunk - 1) / chunk;
            part.seen.assign(count, false);
            pending += count - 1;
        }
        if (part.bytes.size() != size || part.seen[offset / chunk])
            return 0;
        part.seen[offset / chunk] = true;
        std::memcpy(part.bytes.data() + offset, data, length);
        return --pending ? 0 : total;
    }

    void copy_to(uint8_t* out) const
    {
        for (const auto& part : parts) {
            std::memcpy(out, part.bytes.data(), part.bytes.size());
            out += part.bytes.size();
        }
    }
};
