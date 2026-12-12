#pragma once

#include <SDL3/SDL.h>

// One instance per SDL renderer. The normal and NIS paths use separate
// renderers even though they share the same device.
class GpuDeblock {
public:
    explicit GpuDeblock(SDL_Renderer* renderer);
    ~GpuDeblock();
    GpuDeblock(const GpuDeblock&) = delete;
    GpuDeblock& operator=(const GpuDeblock&) = delete;
    bool available() const { return state_ != nullptr; }
    // Leaves output selected so the caller can submit or continue scaling.
    bool draw(SDL_Texture* input, SDL_Texture* output, bool enabled);

private:
    SDL_Renderer* renderer_;
    SDL_GPUDevice* device_ = nullptr;
    SDL_GPUShader* shader_ = nullptr;
    SDL_GPURenderState* state_ = nullptr;
    SDL_Texture* source_ = nullptr;
};
