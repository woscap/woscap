#include "gpu-deblock.hpp"
#include "deblock_spirv.hpp"

GpuDeblock::GpuDeblock(SDL_Renderer* renderer) : renderer_(renderer)
{
    if (!renderer_)
        return;
    device_ = SDL_GetGPURendererDevice(renderer_);
    if (!device_ || !(SDL_GetGPUShaderFormats(device_) & SDL_GPU_SHADERFORMAT_SPIRV))
        return;
    SDL_GPUShaderCreateInfo info{};
    info.code = deblock_spirv;
    info.code_size = sizeof(deblock_spirv);
    info.entrypoint = "main";
    info.format = SDL_GPU_SHADERFORMAT_SPIRV;
    info.stage = SDL_GPU_SHADERSTAGE_FRAGMENT;
    info.num_samplers = 1;
    shader_ = SDL_CreateGPUShader(device_, &info);
    if (shader_) {
        SDL_GPURenderStateCreateInfo state{};
        state.fragment_shader = shader_;
        state_ = SDL_CreateGPURenderState(renderer_, &state);
    }
}

GpuDeblock::~GpuDeblock()
{
    if (source_) SDL_DestroyTexture(source_);
    if (state_) SDL_DestroyGPURenderState(state_);
    if (shader_) SDL_ReleaseGPUShader(device_, shader_);
}

bool GpuDeblock::draw(SDL_Texture* input, SDL_Texture* output, bool enabled)
{
    if (enabled && state_) {
        if (source_ && (source_->w != output->w || source_->h != output->h)) {
            SDL_DestroyTexture(source_);
            source_ = nullptr;
        }
        if (!source_)
            source_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET,
                                        output->w, output->h);
        const bool ok = source_ && SDL_SetRenderTarget(renderer_, source_) &&
                        SDL_RenderTexture(renderer_, input, nullptr, nullptr) &&
                        SDL_SetRenderTarget(renderer_, output) && SDL_SetGPURenderState(renderer_, state_) &&
                        SDL_RenderTexture(renderer_, source_, nullptr, nullptr);
        SDL_SetGPURenderState(renderer_, nullptr);
        if (ok)
            return true;
    }
    return SDL_SetRenderTarget(renderer_, output) && SDL_RenderTexture(renderer_, input, nullptr, nullptr);
}
