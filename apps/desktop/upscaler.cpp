#include "upscaler.hpp"

#ifdef TVSTREAM_GPU_UPSCALING
#include "upscale_spirv.hpp"
#endif

SDL_Renderer* create_video_renderer(SDL_Window* window)
{
    const char* preferred = SDL_GetHint(SDL_HINT_RENDER_DRIVER);
    if (preferred && *preferred)
        return SDL_CreateRenderer(window, nullptr);
#ifdef TVSTREAM_GPU_UPSCALING
    const auto props = SDL_CreateProperties();
    SDL_SetPointerProperty(props, SDL_PROP_RENDERER_CREATE_WINDOW_POINTER, window);
    SDL_SetStringProperty(props, SDL_PROP_RENDERER_CREATE_NAME_STRING, "gpu");
    SDL_SetBooleanProperty(props, SDL_PROP_RENDERER_CREATE_GPU_SHADERS_SPIRV_BOOLEAN, true);
    SDL_Renderer* renderer = SDL_CreateRendererWithProperties(props);
    SDL_DestroyProperties(props);
    if (renderer)
        return renderer;
#endif
    return SDL_CreateRenderer(window, nullptr);
}

VideoUpscaler::VideoUpscaler(SDL_Renderer* renderer) : renderer_(renderer)
#ifdef TVSTREAM_GPU_UPSCALING
    , nis_(renderer), filter_(renderer), nis_filter_(nis_.input_renderer())
#endif
{
#ifdef TVSTREAM_GPU_UPSCALING
    device_ = SDL_GetGPURendererDevice(renderer);
    if (!device_ || !(SDL_GetGPUShaderFormats(device_) & SDL_GPU_SHADERFORMAT_SPIRV))
        return;
    SDL_GPUShaderCreateInfo info{};
    info.code_size = sizeof(upscale_spirv);
    info.code = upscale_spirv;
    info.entrypoint = "main";
    info.format = SDL_GPU_SHADERFORMAT_SPIRV;
    info.stage = SDL_GPU_SHADERSTAGE_FRAGMENT;
    info.num_samplers = 1;
    info.num_uniform_buffers = 1;
    shader_ = SDL_CreateGPUShader(device_, &info);
    if (shader_) {
        SDL_GPURenderStateCreateInfo state_info{};
        state_info.fragment_shader = shader_;
        state_ = SDL_CreateGPURenderState(renderer_, &state_info);
    }
#endif
}

VideoUpscaler::~VideoUpscaler()
{
#ifdef TVSTREAM_GPU_UPSCALING
    SDL_DestroyTexture(scaled_);
    if (rgb_) SDL_DestroyTexture(rgb_);
    if (state_)
        SDL_DestroyGPURenderState(state_);
    if (shader_)
        SDL_ReleaseGPUShader(device_, shader_);
#endif
}

bool VideoUpscaler::available() const
{
#ifdef TVSTREAM_GPU_UPSCALING
    return state_ != nullptr;
#else
    return false;
#endif
}

bool VideoUpscaler::deblock_available() const
{
#ifdef TVSTREAM_GPU_UPSCALING
    return filter_.available() && (!nis_available() || nis_filter_.available());
#else
    return false;
#endif
}

bool VideoUpscaler::nis_available() const
{
#ifdef TVSTREAM_GPU_UPSCALING
    return available() && nis_.available();
#else
    return false;
#endif
}

SDL_Renderer* VideoUpscaler::nis_input_renderer() const
{
#ifdef TVSTREAM_GPU_UPSCALING
    return nis_available() ? nis_.input_renderer() : nullptr;
#else
    return nullptr;
#endif
}

SDL_Texture* VideoUpscaler::apply(SDL_Texture* input, int width, int height, int output_width,
                                  int output_height, UpscaleMode mode, bool new_frame, SDL_Texture* nis_input,
                                  bool deblock)
{
#ifdef TVSTREAM_GPU_UPSCALING
    deblock = deblock && deblock_available();
    new_frame = new_frame || deblock != deblocked_;
    deblocked_ = deblock;
    if (!available() || output_width <= width || output_height <= height)
        mode = UpscaleMode::Linear;
    if (!deblock && mode == UpscaleMode::Linear) {
        mode_ = UpscaleMode::Linear;
        return input;
    }

    if (mode == UpscaleMode::Nis) {
        if (!new_frame && mode_ == mode && nis_width_ == output_width && nis_height_ == output_height)
            return nis_.output();
        auto* output = nis_.apply(nis_input, width, height, output_width, output_height, nis_filter_, deblock);
        nis_width_ = output_width;
        nis_height_ = output_height;
        mode_ = output ? mode : UpscaleMode::Linear;
        return output ? output : input;
    }

    const bool scaling = mode != UpscaleMode::Linear;
    const bool source_changed = !rgb_ || width_ != width || height_ != height;
    const bool target_changed = scaling && (!scaled_ || output_width_ != output_width ||
                                             output_height_ != output_height);
    if (source_changed) {
        if (rgb_) SDL_DestroyTexture(rgb_);
        rgb_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_TARGET, width, height);
        width_ = width;
        height_ = height;
    }
    if (target_changed) {
        if (scaled_) SDL_DestroyTexture(scaled_);
        scaled_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_TARGET,
                                    output_width, output_height);
        output_width_ = output_width;
        output_height_ = output_height;
    }
    if (!rgb_ || (scaling && !scaled_))
        return input;
    if (!source_changed && !target_changed && !new_frame && mode_ == mode)
        return scaling ? scaled_ : rgb_;

    auto* previous = SDL_GetRenderTarget(renderer_);
    const bool converted = filter_.draw(input, rgb_, deblock);
    if (!scaling || !converted) {
        SDL_SetRenderTarget(renderer_, previous);
        mode_ = UpscaleMode::Linear;
        if (!converted)
            deblocked_ = false;
        return converted ? rgb_ : input;
    }
    const struct {
        float width, height;
        int mode, anti_ringing;
    } uniforms{static_cast<float>(output_width), static_cast<float>(output_height),
               static_cast<int>(mode), mode == UpscaleMode::BicubicAntiRinging};
    const bool rendered = SDL_SetRenderTarget(renderer_, scaled_) &&
                          SDL_SetGPURenderStateFragmentUniforms(state_, 0, &uniforms, sizeof(uniforms)) &&
                          SDL_SetGPURenderState(renderer_, state_) &&
                          SDL_RenderTexture(renderer_, rgb_, nullptr, nullptr);
    SDL_SetGPURenderState(renderer_, nullptr);
    SDL_SetRenderTarget(renderer_, previous);
    mode_ = rendered ? mode : UpscaleMode::Linear;
    return rendered ? scaled_ : input;
#else
    (void)width;
    (void)height;
    (void)output_width;
    (void)output_height;
    (void)mode;
    (void)new_frame;
    (void)nis_input;
    (void)deblock;
    return input;
#endif
}
