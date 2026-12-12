#include "gpu-deblock.hpp"
#include "nis-upscaler.hpp"
#include "nis_spirv.hpp"

#include <cstring>
#include <NIS_Config.h>

namespace {
constexpr Uint32 block_width = 32;
constexpr Uint32 block_height = 24;
constexpr Uint32 threads = 256;
}

NisUpscaler::NisUpscaler(SDL_Renderer* renderer)
    : renderer_(renderer), device_(SDL_GetGPURendererDevice(renderer))
{
    if (!device_ || !(SDL_GetGPUShaderFormats(device_) & SDL_GPU_SHADERFORMAT_SPIRV))
        return;
    conversion_ = SDL_CreateGPURenderer(device_, nullptr);
    if (!conversion_)
        return;
    SDL_GPUComputePipelineCreateInfo info{};
    info.code = nis_spirv;
    info.code_size = sizeof(nis_spirv);
    info.entrypoint = "main";
    info.format = SDL_GPU_SHADERFORMAT_SPIRV;
    info.num_samplers = 3;
    info.num_readwrite_storage_textures = 1;
    info.num_uniform_buffers = 1;
    info.threadcount_x = threads;
    info.threadcount_y = info.threadcount_z = 1;
    pipeline_ = SDL_CreateGPUComputePipeline(device_, &info);
    if (!pipeline_)
        return;

    SDL_GPUSamplerCreateInfo sampler{};
    sampler.min_filter = sampler.mag_filter = SDL_GPU_FILTER_LINEAR;
    sampler.address_mode_u = sampler.address_mode_v = sampler.address_mode_w =
        SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    sampler_ = SDL_CreateGPUSampler(device_, &sampler);
    scale_ = make_coefficients(coef_scale, sizeof(coef_scale));
    sharpen_ = make_coefficients(coef_usm, sizeof(coef_usm));
}

NisUpscaler::~NisUpscaler()
{
    if (display_) SDL_DestroyTexture(display_);
    if (rgb_) SDL_DestroyTexture(rgb_);
    if (conversion_) SDL_DestroyRenderer(conversion_);
    if (rgb_gpu_) SDL_ReleaseGPUTexture(device_, rgb_gpu_);
    if (output_) SDL_ReleaseGPUTexture(device_, output_);
    if (sharpen_) SDL_ReleaseGPUTexture(device_, sharpen_);
    if (scale_) SDL_ReleaseGPUTexture(device_, scale_);
    if (sampler_) SDL_ReleaseGPUSampler(device_, sampler_);
    if (pipeline_) SDL_ReleaseGPUComputePipeline(device_, pipeline_);
}

bool NisUpscaler::available() const
{
    return pipeline_ && sampler_ && scale_ && sharpen_;
}

SDL_GPUTexture* NisUpscaler::make_coefficients(const void* data, Uint32 size)
{
    SDL_GPUTextureCreateInfo info{};
    info.type = SDL_GPU_TEXTURETYPE_2D;
    info.format = SDL_GPU_TEXTUREFORMAT_R32G32B32A32_FLOAT;
    info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
    info.width = kFilterSize / 4;
    info.height = kPhaseCount;
    info.layer_count_or_depth = info.num_levels = 1;
    auto* texture = SDL_CreateGPUTexture(device_, &info);
    if (!texture)
        return nullptr;

    const SDL_GPUTransferBufferCreateInfo upload_info{SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, size, 0};
    auto* upload = SDL_CreateGPUTransferBuffer(device_, &upload_info);
    if (upload) {
        if (auto* mapped = SDL_MapGPUTransferBuffer(device_, upload, false)) {
            std::memcpy(mapped, data, size);
            SDL_UnmapGPUTransferBuffer(device_, upload);
            if (auto* command = SDL_AcquireGPUCommandBuffer(device_)) {
                auto* pass = SDL_BeginGPUCopyPass(command);
                const SDL_GPUTextureTransferInfo source{upload, 0, info.width, info.height};
                SDL_GPUTextureRegion region{};
                region.texture = texture;
                region.w = info.width;
                region.h = info.height;
                region.d = 1;
                SDL_UploadToGPUTexture(pass, &source, &region, false);
                SDL_EndGPUCopyPass(pass);
                const bool submitted = SDL_SubmitGPUCommandBuffer(command);
                SDL_ReleaseGPUTransferBuffer(device_, upload);
                if (submitted)
                    return texture;
                upload = nullptr;
            }
        }
    }
    if (upload) SDL_ReleaseGPUTransferBuffer(device_, upload);
    SDL_ReleaseGPUTexture(device_, texture);
    return nullptr;
}

bool NisUpscaler::resize(int width, int height)
{
    if (display_ && width_ == width && height_ == height)
        return true;
    SDL_DestroyTexture(display_);
    display_ = nullptr;
    if (output_) SDL_ReleaseGPUTexture(device_, output_);

    SDL_GPUTextureCreateInfo info{};
    info.type = SDL_GPU_TEXTURETYPE_2D;
    info.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE;
    info.width = width;
    info.height = height;
    info.layer_count_or_depth = info.num_levels = 1;
    output_ = SDL_CreateGPUTexture(device_, &info);
    if (!output_)
        return false;

    const auto props = SDL_CreateProperties();
    SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER, SDL_PIXELFORMAT_RGBA32);
    SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, width);
    SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, height);
    SDL_SetPointerProperty(props, SDL_PROP_TEXTURE_CREATE_GPU_TEXTURE_POINTER, output_);
    display_ = SDL_CreateTextureWithProperties(renderer_, props);
    SDL_DestroyProperties(props);
    width_ = width;
    height_ = height;
    return display_ != nullptr;
}

bool NisUpscaler::convert(SDL_Texture* input, int width, int height, GpuDeblock& filter, bool deblock)
{
    if (!rgb_ || input_width_ != width || input_height_ != height) {
        if (rgb_) SDL_DestroyTexture(rgb_);
        if (rgb_gpu_) SDL_ReleaseGPUTexture(device_, rgb_gpu_);
        rgb_ = nullptr;
        SDL_GPUTextureCreateInfo info{};
        info.type = SDL_GPU_TEXTURETYPE_2D;
        info.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        info.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
        info.width = width;
        info.height = height;
        info.layer_count_or_depth = info.num_levels = 1;
        rgb_gpu_ = SDL_CreateGPUTexture(device_, &info);
        if (!rgb_gpu_)
            return false;
        const auto props = SDL_CreateProperties();
        SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER, SDL_PIXELFORMAT_RGBA32);
        SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_ACCESS_NUMBER, SDL_TEXTUREACCESS_TARGET);
        SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, width);
        SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, height);
        SDL_SetPointerProperty(props, SDL_PROP_TEXTURE_CREATE_GPU_TEXTURE_POINTER, rgb_gpu_);
        rgb_ = SDL_CreateTextureWithProperties(conversion_, props);
        SDL_DestroyProperties(props);
        input_width_ = width;
        input_height_ = height;
    }
    // Offscreen present submits this frame's color conversion without displaying it.
    // Flushing the window renderer alone leaves the conversion pending until present.
    return rgb_ && filter.draw(input, rgb_, deblock) && SDL_RenderPresent(conversion_);
}

SDL_Texture* NisUpscaler::apply(SDL_Texture* input, int width, int height, int output_width, int output_height,
                                GpuDeblock& filter, bool deblock)
{
    NISConfig config{};
    if (!input || !available() || !NVScalerUpdateConfig(config, 0.0f, 0, 0, width, height, width, height,
        0, 0, output_width, output_height, output_width, output_height) ||
        !resize(output_width, output_height) || !convert(input, width, height, filter, deblock))
        return nullptr;

    auto* command = SDL_AcquireGPUCommandBuffer(device_);
    if (!command)
        return nullptr;

    SDL_GPUStorageTextureReadWriteBinding output{};
    output.texture = output_;
    auto* pass = SDL_BeginGPUComputePass(command, &output, 1, nullptr, 0);
    const SDL_GPUTextureSamplerBinding inputs[] = {
        {rgb_gpu_, sampler_}, {scale_, sampler_}, {sharpen_, sampler_},
    };
    SDL_BindGPUComputePipeline(pass, pipeline_);
    SDL_BindGPUComputeSamplers(pass, 0, inputs, SDL_arraysize(inputs));
    SDL_PushGPUComputeUniformData(command, 0, &config, sizeof(config));
    SDL_DispatchGPUCompute(pass, (output_width + block_width - 1) / block_width,
                           (output_height + block_height - 1) / block_height, 1);
    SDL_EndGPUComputePass(pass);
    return SDL_SubmitGPUCommandBuffer(command) ? display_ : nullptr;
}
