#pragma once

#include <SDL3/SDL.h>

class GpuDeblock;

class NisUpscaler {
public:
    explicit NisUpscaler(SDL_Renderer* renderer);
    ~NisUpscaler();
    NisUpscaler(const NisUpscaler&) = delete;
    NisUpscaler& operator=(const NisUpscaler&) = delete;

    bool available() const;
    SDL_Renderer* input_renderer() const { return conversion_; }
    SDL_Texture* output() const { return display_; }
    SDL_Texture* apply(SDL_Texture* input, int width, int height, int output_width, int output_height,
                       GpuDeblock& filter, bool deblock);

private:
    SDL_GPUTexture* make_coefficients(const void* data, Uint32 size);
    bool resize(int width, int height);
    bool convert(SDL_Texture* input, int width, int height, GpuDeblock& filter, bool deblock);

    SDL_Renderer* renderer_;
    SDL_GPUDevice* device_;
    SDL_Renderer* conversion_ = nullptr;
    SDL_Texture* rgb_ = nullptr;
    SDL_GPUTexture* rgb_gpu_ = nullptr;
    int input_width_ = 0, input_height_ = 0;
    SDL_GPUComputePipeline* pipeline_ = nullptr;
    SDL_GPUSampler* sampler_ = nullptr;
    SDL_GPUTexture* scale_ = nullptr;
    SDL_GPUTexture* sharpen_ = nullptr;
    SDL_GPUTexture* output_ = nullptr;
    SDL_Texture* display_ = nullptr;
    int width_ = 0, height_ = 0;
};
