// libFuzzer harness for apps/desktop/main.cpp Receiver::assemble_jpeg
// (lines ~398-466 at review time). GStreamer buffers are replaced with a
// heap buffer of exactly `size` bytes so ASan catches any overflow; the
// arithmetic and checks are copied verbatim. Input: [u16be len][packet]...
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {
struct Assembler {
    uint8_t* frame = nullptr;
    size_t frame_size = 0;
    std::vector<bool> fragments;
    uint32_t sequence = 0;
    unsigned remaining = 0;
    bool have_sequence = false;
    uint64_t complete = 0;

    static uint32_t be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
    void finish() { free(frame); frame = nullptr; frame_size = 0; }
    void assemble(const uint8_t* packet, size_t length)
    {
        constexpr size_t header = 12;
        constexpr unsigned int chunk = 1200;
        if (length <= header)
            return;
        const auto number = be32(packet);
        const auto size = be32(packet + 4);
        const auto offset = be32(packet + 8);
        if (!size || size > 1920 * 1080 * 3 / 2 || offset >= size || offset % chunk ||
            length - header != std::min(chunk, size - offset))
            return;
        const auto delta = static_cast<int32_t>(number - sequence);
        if (!have_sequence || delta > 0 || delta < -64) {
            have_sequence = true;
            sequence = number;
            finish();
            remaining = (size + chunk - 1) / chunk;
            frame = static_cast<uint8_t*>(malloc(size));
            if (!frame)
                return;
            frame_size = size;
            fragments.assign(remaining, false);
        }
        if (!frame || number != sequence || size != frame_size || fragments[offset / chunk])
            return;
        std::memcpy(frame + offset, packet + header, length - header);
        fragments[offset / chunk] = true;
        if (--remaining == 0) {
            ++complete;
            finish();
        }
    }
};
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    Assembler a;
    while (size >= 2) {
        size_t n = size_t(data[0]) << 8 | data[1];
        data += 2;
        size -= 2;
        n = std::min(n, size);
        a.assemble(data, n);
        data += n;
        size -= n;
    }
    a.finish();
    return 0;
}
