// c++ -std=c++17 test-slices.cpp -o /tmp/test-slices && /tmp/test-slices
#include "../../../apps/desktop/h264-slices.hpp"
#include <cassert>

int main()
{
    H264Slices picture;
    constexpr unsigned stride = 1201, limit = 6 * stride;
    std::array<uint8_t, limit> input{}, output{};
    for (unsigned i = 0; i < limit; ++i)
        input[i] = static_cast<uint8_t>(i);

    picture.reset();
    assert(!picture.accept(6, stride, 0, input.data(), 1200, limit));
    assert(!picture.accept(0, stride, 1, input.data(), 1200, limit));
    assert(!picture.accept(0, stride, 0, input.data(), 1199, limit));
    assert(!picture.accept(0, stride, 0, input.data(), 1200, stride - 1));
    assert(!picture.accept(0, stride, 0, input.data(), 1200, limit));
    assert(!picture.accept(0, stride + 1, 1200, input.data(), 2, limit));

    // Drop the partial picture. Reverse slice and packet order, duplicate
    // each tail, and withhold the last missing fragment until the end.
    picture.reset();
    for (int i = 5; i >= 0; --i) {
        const auto* p = input.data() + i * stride;
        for (int repeat = 0; repeat < 2; ++repeat)
            assert(!picture.accept(i, stride, 1200, p + 1200, 1, limit));
        if (i)
            assert(!picture.accept(i, stride, 0, p, 1200, limit));
    }
    assert(picture.accept(0, stride, 0, input.data(), 1200, limit) == limit);
    assert(!picture.accept(0, stride, 0, input.data(), 1200, limit));
    picture.copy_to(output.data());
    assert(input == output);
}
