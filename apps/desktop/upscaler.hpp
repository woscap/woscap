#pragma once

#include <SDL3/SDL.h>

#ifdef TVSTREAM_GPU_UPSCALING
#include "nis-upscaler.hpp"
#include "gpu-deblock.hpp"
#endif

enum class UpscaleMode { Linear, Bicubic, Fsr, BicubicAntiRinging, Nis };

SDL_Renderer* create_video_renderer(SDL_Window* window);

class VideoUpscaler {
public:
    explicit VideoUpscaler(SDL_Renderer* renderer);
    ~VideoUpscaler();
    VideoUpscaler(const VideoUpscaler&) = delete;
    VideoUpscaler& operator=(const VideoUpscaler&) = delete;
    bool available() const;
    bool deblock_available() const;
    bool nis_available() const;
    SDL_Renderer* nis_input_renderer() const;
    SDL_Texture* apply(SDL_Texture* input, int width, int height, int output_width,
                       int output_height, UpscaleMode mode, bool new_frame, SDL_Texture* nis_input, bool deblock);

private:
    SDL_Renderer* renderer_;
#ifdef TVSTREAM_GPU_UPSCALING
    NisUpscaler nis_;
    GpuDeblock filter_, nis_filter_;
    bool deblocked_ = false;
    SDL_GPUDevice* device_ = nullptr;
    SDL_GPUShader* shader_ = nullptr;
    SDL_GPURenderState* state_ = nullptr;
    SDL_Texture* rgb_ = nullptr;
    SDL_Texture* scaled_ = nullptr;
    int width_ = 0, height_ = 0, output_width_ = 0, output_height_ = 0;
    int nis_width_ = 0, nis_height_ = 0;
    UpscaleMode mode_ = UpscaleMode::Linear;
#endif
};
