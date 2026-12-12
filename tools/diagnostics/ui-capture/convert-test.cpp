// Checks that the capture's direct BGRA conversion matches its scalar one
// byte for byte. Build with the webOS SDK and run under qemu-arm:
//   tools/diagnostics/ui-capture/convert-test.sh
#define TVSTREAM_CAPTURE_MODULE
#include "../../../apps/tv/capture/main.cpp"

#include <cstdlib>
#include <vector>

static std::vector<uint8_t> slot_memory;
extern "C" struct frame_slot* __wrap_shared_capture_claim(struct frame_ring*, uint32_t* sequence)
{
    *sequence = 0;
    return reinterpret_cast<struct frame_slot*>(slot_memory.data());
}
extern "C" void __wrap_shared_capture_publish(struct frame_ring*, struct frame_slot*, uint32_t, uint64_t) {}

int main()
{
    const size_t frame = RING_WIDTH * RING_HEIGHT * 3 / 2;
    slot_memory.assign(offsetof(frame_slot, data) + frame, 0);
    auto* slot = reinterpret_cast<frame_slot*>(slot_memory.data());
    std::vector<uint8_t> bgra(RING_WIDTH * RING_HEIGHT * 4);
    std::srand(1);
    for (auto& byte : bgra)
        byte = static_cast<uint8_t>(std::rand());
    for (int i = 0; i < 256; ++i)  // extremes: black, white, pure colours
        for (int c = 0; c < 4; ++c)
            bgra[i * 4 + c] = (i >> c & 1) ? 255 : 0;
    publish_rgb<4>(nullptr, bgra.data(), RING_WIDTH, RING_HEIGHT, RING_WIDTH * 4, 0);
    std::vector<uint8_t> scalar(slot->data, slot->data + frame);
    std::memset(slot->data, 0, frame);
    publish_bgra(nullptr, bgra.data(), RING_WIDTH * 4, 0);
    for (size_t i = 0; i < frame; ++i)
        if (slot->data[i] != scalar[i]) {
            std::printf("mismatch at byte %zu: direct %u, scalar %u\n", i, slot->data[i], scalar[i]);
            return 1;
        }
    std::puts("Direct BGRA conversion matches the scalar conversion.");
    return 0;
}
