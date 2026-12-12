// Score luma near source edges and optionally apply a mild luma-only deringer.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
constexpr int width = 1920, height = 1080, reach = 4;
constexpr size_t frame_size = size_t{width} * height * 3 / 2;

int edge_direction(const uint8_t *pixel)
{
    int horizontal = std::abs(pixel[reach] - pixel[-reach]);
    int vertical = std::abs(pixel[reach * width] - pixel[-reach * width]);
    if (std::max(horizontal, vertical) < 32)
        return 0;
    return horizontal >= vertical ? 1 : width;
}

uint8_t dering(const uint8_t *pixel)
{
    int step = edge_direction(pixel);
    if (!step)
        return *pixel;
    int low = std::min(pixel[-step], pixel[step]);
    int high = std::max(pixel[-step], pixel[step]);
    if (high - low > 8)
        return *pixel;
    int extremum = *pixel - std::clamp<int>(*pixel, low, high);
    if (std::abs(extremum) > 12)
        return *pixel;
    return static_cast<uint8_t>(*pixel - std::clamp(extremum / 2, -3, 3));
}

int run(const char *source_path, const char *decoded_path, const char *output_path)
{
    std::ifstream source(source_path, std::ios::binary), decoded(decoded_path, std::ios::binary);
    std::ofstream output;
    if (output_path)
        output.open(output_path, std::ios::binary);
    if (!source || !decoded || (output_path && !output))
        throw std::runtime_error("Cannot open input or filtered output");
    std::vector<uint8_t> ref(frame_size), raw(frame_size), filtered;
    uint64_t samples = 0, abs_error = 0, filtered_error = 0;
    size_t frames = 0;
    while (source.read(reinterpret_cast<char *>(ref.data()), ref.size())) {
        if (!decoded.read(reinterpret_cast<char *>(raw.data()), raw.size()))
            throw std::runtime_error("Decoded input ended before source");
        if (output_path)
            filtered = raw;
        for (int y = reach; y < height - reach; ++y)
            for (int x = reach; x < width - reach; ++x) {
                size_t i = size_t{width} * y + x;
                uint8_t value = raw[i];
                if (output_path) {
                    value = dering(raw.data() + i);
                    filtered[i] = value;
                }

                // Measure pixels on the locally smooth side of a strong source edge.
                int step = edge_direction(ref.data() + i);
                if (!step)
                    continue;
                auto extrema = std::minmax({ref[i - step], ref[i], ref[i + step]});
                if (extrema.second - extrema.first > 4)
                    continue;
                ++samples;
                abs_error += std::abs(raw[i] - ref[i]);
                filtered_error += std::abs(value - ref[i]);
            }
        if (output_path && !output.write(reinterpret_cast<const char *>(filtered.data()), filtered.size()))
            throw std::runtime_error("Cannot write filtered frame");
        ++frames;
    }
    if (source.gcount() || !source.eof() || decoded.peek() != std::char_traits<char>::eof() || !samples)
        throw std::runtime_error("Input lengths differ, are partial, or contain no measurable edges");
    std::cout << std::fixed << std::setprecision(3) << "frames=" << frames
              << " edge_side_samples=" << samples << " edge_side_mae=" << double(abs_error) / samples;
    if (output_path)
        std::cout << " filtered_edge_side_mae=" << double(filtered_error) / samples;
    std::cout << '\n';
    return 0;
}
} // namespace

int main(int argc, char **argv)
{
    try {
        if (argc != 3 && argc != 4)
            throw std::runtime_error("Usage: edge-check SOURCE.nv12 DECODED.nv12 [FILTERED.nv12]");
        return run(argv[1], argv[2], argc == 4 ? argv[3] : nullptr);
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
