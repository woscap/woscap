// Offscreen SDL check. See docs/research/gpu.md for the build and input formats.
#include "gpu-deblock.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

constexpr int w = 1920, h = 1080, pixels = w * h;
using Frame = std::vector<Uint8>;

static void check(bool ok)
{
    if (!ok) {
        std::fprintf(stderr, "SDL failure: %s\n", SDL_GetError());
        std::exit(1);
    }
}

struct Score {
    double squared = 0, edges = 0;
    void add(const Frame& source, const Frame& image)
    {
        double previous = 0;
        for (int i = 0; i < pixels; ++i) {
            const auto* a = source.data() + i * 4;
            const auto* b = image.data() + i * 4;
            double error = (a[0]-b[0])*0.2126 + (a[1]-b[1])*0.7152 + (a[2]-b[2])*0.0722;
            squared += error * error;
            if (i % 16 == 0 && i % w)
                edges += std::abs(error - previous);
            previous = error;
        }
    }
    double psnr(int n) const { return 10 * std::log10(65025.0 * n * pixels / squared); }
};

int main(int argc, char** argv)
{
    if (argc != 3)
        return 2;
    auto* source = std::fopen(argv[1], "rb");
    auto* stream = std::fopen(argv[2], "rb");
    if (!source || !stream)
        return 2;
    check(SDL_Init(SDL_INIT_VIDEO));
    auto* device = SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_SPIRV, false, nullptr);
    check(device);
    auto* renderer = SDL_CreateGPURenderer(device, nullptr);
    check(renderer);
    {
        GpuDeblock filter(renderer);
        check(filter.available());
        auto* input = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_IYUV, SDL_TEXTUREACCESS_STREAMING, w, h);
        auto* output = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_TARGET, w, h);
        check(input && output);
        Frame raw(pixels * 3 / 2), ref(pixels * 4), rgb(pixels * 4);
        auto upload = [&] {
            check(SDL_UpdateYUVTexture(input, nullptr, raw.data(), w, raw.data()+pixels, w/2,
                                       raw.data()+pixels*5/4, w/2));
        };
        auto render = [&](Frame& dest, bool enabled) {
            check(filter.draw(input, output, enabled));
            auto* image = SDL_RenderReadPixels(renderer, nullptr);
            check(image);
            check(SDL_ConvertPixels(w, h, image->format, image->pixels, image->pitch,
                                    SDL_PIXELFORMAT_RGBA32, dest.data(), w*4));
            SDL_DestroySurface(image);
            check(SDL_RenderPresent(renderer));
        };
        Score plain, filtered;
        int count = 0;
        while (std::fread(raw.data(), raw.size(), 1, source)) {
            upload();
            render(ref, false);
            if (!std::fread(raw.data(), raw.size(), 1, stream))
                return 2;
            upload();
            render(rgb, false);
            plain.add(ref, rgb);
            render(rgb, true);
            filtered.add(ref, rgb);
            ++count;
        }
        if (!count || !plain.edges || filtered.edges >= plain.edges)
            return 1;
        std::printf("%d frames, RGB-derived Y PSNR %.3f -> %.3f dB, edge error %+.1f%%\n",
                    count, plain.psnr(count), filtered.psnr(count), 100*(filtered.edges/plain.edges-1));
        // Amortize submission over the batch. Exclude readback, include color conversion.
        for (int i = 0; i < 240; ++i) {
            check(filter.draw(input, output, true));
            check(SDL_RenderPresent(renderer));
        }
        check(SDL_WaitForGPUIdle(device));
        for (bool enabled : {false, true, true, false}) {
            const auto start = SDL_GetTicksNS();
            for (int i = 0; i < 120; ++i) {
                check(filter.draw(input, output, enabled));
                check(SDL_RenderPresent(renderer));
            }
            check(SDL_WaitForGPUIdle(device));
            std::printf("filter=%d %.3f ms/frame\n", enabled, (SDL_GetTicksNS()-start)/120e6);
        }
        // Flat fields, strong edges, and a non-grid edge must survive.
        for (int split : {w / 2, w / 2 + 3}) {
            std::fill(raw.begin(), raw.end(), 128);
            for (int y = 0; y < h; ++y)
                std::fill_n(raw.data() + y*w, split, split == w / 2 ? 32 : 120);
            upload();
            render(ref, false);
            render(rgb, true);
            if (ref != rgb) {
                std::fprintf(stderr, "unexpected change at split %d\n", split);
                return 1;
            }
        }
        SDL_SetRenderTarget(renderer, nullptr);
        SDL_DestroyTexture(input);
        SDL_DestroyTexture(output);
    }
    SDL_DestroyRenderer(renderer);
    SDL_DestroyGPUDevice(device);
    SDL_Quit();
}
