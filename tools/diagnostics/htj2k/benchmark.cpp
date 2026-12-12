// Offline 1920x1080 NV12 benchmark for the OpenHTJ2K line-based API.
#include "nv12-encode.hpp"
#include "decoder.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
constexpr uint32_t width = 1920, height = 1080;
constexpr size_t luma_size = size_t{width} * height;
constexpr size_t frame_size = luma_size * 3 / 2;

int number(const char *text, int min, int max)
{
    size_t used;
    int result = std::stoi(text, &used);
    if (text[used] || result < min || result > max)
        throw std::runtime_error("Numeric argument out of range");
    return result;
}

double percentile(std::vector<double> times, double fraction)
{
    std::sort(times.begin(), times.end());
    return times[static_cast<size_t>(std::ceil(fraction * times.size())) - 1];
}

enum class Weights { visual, flat, mannos, daly };

struct Options {
    const char *recon_path = nullptr;
    Weights weights = Weights::visual;
    double step53 = 0;
};

Options options(int argc, char **argv)
{
    Options result;
    for (int arg = 5; arg < argc; ++arg) {
        std::string_view key = argv[arg];
        if (key == "--weights" && arg + 1 < argc) {
            std::string_view value = argv[++arg];
            if (value == "flat") result.weights = Weights::flat;
            else if (value == "mannos") result.weights = Weights::mannos;
            else if (value == "daly") result.weights = Weights::daly;
            else if (value != "visual") throw std::runtime_error("Unknown weighting model");
            else result.weights = Weights::visual;
        } else if (key == "--step53" && arg + 1 < argc) {
            size_t used;
            const char *value = argv[++arg];
            result.step53 = std::stod(value, &used);
            if (value[used] || !(result.step53 > 0 && result.step53 <= 2))
                throw std::runtime_error("Invalid 5/3 quantizer step");
        } else if (!key.empty() && key.front() != '-' && !result.recon_path) {
            result.recon_path = argv[arg];
        } else {
            throw std::runtime_error("Unknown or incomplete option");
        }
    }
    if (result.step53 && result.weights != Weights::visual)
        throw std::runtime_error("The lossy 5/3 path uses a quantizer step instead of Qfactor weights");
    return result;
}

int benchmark(const char *path, int quality, int workers, int frames, const Options &settings)
{
    using namespace open_htj2k;
    const char *recon_path = settings.recon_path;
    std::ifstream input(path, std::ios::binary);
    std::ofstream recon;
    if (recon_path)
        recon.open(recon_path, std::ios::binary);
    if (!input || (recon_path && !recon))
        throw std::runtime_error("Cannot open input or reconstruction");

    siz_params siz{};
    siz.Xsiz = siz.XTsiz = width;
    siz.Ysiz = siz.YTsiz = height;
    siz.Csiz = 3;
    siz.Ssiz = {7, 7, 7};
    siz.XRsiz = siz.YRsiz = {1, 2, 2};
    cod_params cod{};
    cod.blkwidth = cod.blkheight = 4;
    cod.is_max_precincts = true;
    cod.number_of_layers = 1;
    cod.dwt_levels = 5;
    cod.codeblock_style = 0x40;
    // Input is already YCbCr. OpenHTJ2K mode 2 selects the irreversible 5/3 kernel.
    cod.transformation = settings.step53 ? 2 : 0;
    qcd_params qcd{};
    qcd.number_of_guardbits = 1;
    qcd.base_step = settings.step53 ? settings.step53 : 1.0 / 256;

    std::vector<uint8_t> raw(frame_size), payload, output(recon_path ? frame_size : 0);
    constexpr uint8_t no_qfactor = 0xff;
    const uint8_t qfactor = settings.step53 ? no_qfactor : static_cast<uint8_t>(quality);
    openhtj2k_encoder encoder("", {}, siz, cod, qcd, qfactor, false, 0, workers);
    if (settings.weights == Weights::flat)
        encoder.set_qfactor_weights(1);
    if (settings.weights == Weights::mannos || settings.weights == Weights::daly) {
        encoder.set_component_types(1, 2, 3); // Y, Cb, Cr
        encoder.set_visual_weighting(settings.weights == Weights::mannos ? 1 : 2, 72, 1);
    }
    encoder.set_output_buffer(payload);
    std::vector<double> times;
    size_t bytes = 0, peak = 0;
    std::array<uint64_t, 3> squared_error{};
    for (int frame = 0; frame < frames; ++frame) {
        if (!input.read(reinterpret_cast<char *>(raw.data()), raw.size()))
            throw std::runtime_error("Input ended before the requested frame count");
        payload.clear();
        const auto start = std::chrono::steady_clock::now();
        encode_nv12(encoder, raw.data(), raw.data() + luma_size, width, width, width);
        const auto stop = std::chrono::steady_clock::now();
        times.push_back(std::chrono::duration<double, std::milli>(stop - start).count());
        bytes += payload.size();
        peak = std::max(peak, payload.size());

        // Decode outside the encode timer and score the exact emitted payload.
        openhtj2k_decoder decoder(payload.data(), payload.size(), 0, 1);
        decoder.parse();
        std::vector<uint32_t> widths, heights;
        std::vector<uint8_t> depths;
        std::vector<bool> signed_samples;
        decoder.invoke_line_based_stream(
            [&](uint32_t y, int32_t *const *rows, uint16_t components) {
                if (components != 3 || widths[0] != width || heights[0] != height ||
                    widths[1] != width / 2 || heights[1] != height / 2 ||
                    widths[2] != width / 2 || heights[2] != height / 2 || y >= height)
                    throw std::runtime_error("Decoded dimensions do not match NV12 input");
                size_t luma = size_t{y} * width;
                for (uint32_t x = 0; x < width; ++x) {
                    int diff = rows[0][x] - raw[luma + x];
                    squared_error[0] += diff * diff;
                    if (recon_path)
                        output[luma + x] = static_cast<uint8_t>(rows[0][x]);
                }
                if (y % 2 == 0) {
                    size_t chroma = luma_size + size_t{y / 2} * width;
                    for (uint32_t x = 0; x < width / 2; ++x)
                        for (uint32_t c = 0; c < 2; ++c) {
                            size_t i = chroma + 2 * x + c;
                            int diff = rows[c + 1][x] - raw[i];
                            squared_error[c + 1] += diff * diff;
                            if (recon_path)
                                output[i] = static_cast<uint8_t>(rows[c + 1][x]);
                        }
                }
            }, widths, heights, depths, signed_samples);
        if (decoder.is_truncated())
            throw std::runtime_error("Encoder output did not decode completely");
        if (recon_path && !recon.write(reinterpret_cast<const char *>(output.data()), output.size()))
            throw std::runtime_error("Cannot write reconstruction");
    }

    auto psnr = [frames](size_t samples, uint64_t error) {
        return 10 * std::log10(255.0 * 255 * samples * frames / error);
    };
    std::cout << "frames=" << frames;
    if (settings.step53)
        std::cout << " step53=" << settings.step53;
    else
        std::cout << " quality=" << quality;
    std::cout << std::fixed << std::setprecision(2) << " workers=" << workers
              << " mean_bytes=" << bytes / frames << " max_bytes=" << peak
              << " mbps60=" << bytes * 480.0 / frames / 1e6
              << " median_ms=" << percentile(times, .5) << " p95_ms=" << percentile(times, .95)
              << " psnr_y=" << psnr(luma_size, squared_error[0])
              << " psnr=" << psnr(frame_size, squared_error[0] + squared_error[1] + squared_error[2])
              << '\n';
    return 0;
}
} // namespace

int main(int argc, char **argv)
{
    try {
        if (argc < 5)
            throw std::runtime_error("Usage: htj2k-bench INPUT.nv12 QUALITY WORKERS FRAMES "
                                     "[RECON.nv12] [--weights visual|flat|mannos|daly] [--step53 STEP]");
        return benchmark(argv[1], number(argv[2], 0, 100), number(argv[3], 1, 4),
                         number(argv[4], 1, 10000), options(argc, argv));
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
