#include "rife-interpolator.hpp"

#include "rife.h"
#include <SDL3/SDL.h>
#include <gpu.h>
#include <gst/video/video.h>

#include <cstdlib>
#include <fstream>
#include <utility>

namespace {
constexpr uint64_t source_interval = SDL_NS_PER_SECOND / 30;
constexpr uint64_t minimum_pair_interval = source_interval / 2;
constexpr uint64_t maximum_pair_interval = source_interval * 3 / 2;

struct BufferDeleter {
    void operator()(GstBuffer* buffer) const { gst_buffer_unref(buffer); }
};
using Buffer = std::unique_ptr<GstBuffer, BufferDeleter>;

struct MappedVideoFrame {
    GstVideoFrame frame{};
    bool mapped = false;
    ~MappedVideoFrame()
    {
        if (mapped)
            gst_video_frame_unmap(&frame);
    }
    bool map(const GstVideoInfo& info, GstBuffer* buffer, GstMapFlags flags)
    {
        mapped = gst_video_frame_map(&frame, &info, buffer, flags);
        return mapped;
    }
    uint8_t* plane() const { return static_cast<uint8_t*>(GST_VIDEO_FRAME_PLANE_DATA(&frame, 0)); }
};

bool likely_scene_cut(const MappedVideoFrame& left, const MappedVideoFrame& right, int width, int height)
{
    // Sample luma across the image to bypass obvious cuts before inference.
    int samples = 0, difference = 0;
    for (int y = 8; y < height; y += 16) {
        const auto* a = left.plane() + y * GST_VIDEO_FRAME_PLANE_STRIDE(&left.frame, 0);
        const auto* b = right.plane() + y * GST_VIDEO_FRAME_PLANE_STRIDE(&right.frame, 0);
        for (int x = 8; x < width; x += 16) {
            difference += std::abs(int(a[x]) - int(b[x]));
            ++samples;
        }
    }
    return difference > samples * 38;
}

GstSample* interpolate(RIFE& model, GstSample* left, GstSample* right)
{
    auto* caps = gst_sample_get_caps(right);
    GstVideoInfo yuv;
    if (!gst_caps_is_equal(gst_sample_get_caps(left), caps) || !gst_video_info_from_caps(&yuv, caps) ||
        GST_VIDEO_INFO_FORMAT(&yuv) != GST_VIDEO_FORMAT_I420)
        return nullptr;
    const int width = GST_VIDEO_INFO_WIDTH(&yuv), height = GST_VIDEO_INFO_HEIGHT(&yuv);
    // ncnn's RIFE interface takes tightly packed RGB. The I420 stream is 1920 pixels wide.
    if (width % 4)
        return nullptr;

    MappedVideoFrame first, second;
    if (!first.map(yuv, gst_sample_get_buffer(left), GST_MAP_READ) ||
        !second.map(yuv, gst_sample_get_buffer(right), GST_MAP_READ) ||
        likely_scene_cut(first, second, width, height))
        return nullptr;

    GstVideoInfo rgb;
    gst_video_info_set_format(&rgb, GST_VIDEO_FORMAT_RGB, width, height);
    rgb.fps_n = yuv.fps_n;
    rgb.fps_d = yuv.fps_d;
    using Converter = std::unique_ptr<GstVideoConverter, decltype(&gst_video_converter_free)>;
    Converter to_rgb(gst_video_converter_new(&yuv, &rgb, nullptr), gst_video_converter_free);
    Converter to_yuv(gst_video_converter_new(&rgb, &yuv, nullptr), gst_video_converter_free);
    if (!to_rgb || !to_yuv)
        return nullptr;

    Buffer rgb_left(gst_buffer_new_allocate(nullptr, rgb.size, nullptr));
    Buffer rgb_right(gst_buffer_new_allocate(nullptr, rgb.size, nullptr));
    Buffer rgb_mid(gst_buffer_new_allocate(nullptr, rgb.size, nullptr));
    Buffer yuv_mid(gst_buffer_new_allocate(nullptr, yuv.size, nullptr));
    if (!rgb_left || !rgb_right || !rgb_mid || !yuv_mid)
        return nullptr;

    MappedVideoFrame a, b, mid, output;
    if (!a.map(rgb, rgb_left.get(), GST_MAP_WRITE) || !b.map(rgb, rgb_right.get(), GST_MAP_WRITE) ||
        !mid.map(rgb, rgb_mid.get(), GST_MAP_WRITE) || !output.map(yuv, yuv_mid.get(), GST_MAP_WRITE))
        return nullptr;

    gst_video_converter_frame(to_rgb.get(), &first.frame, &a.frame);
    gst_video_converter_frame(to_rgb.get(), &second.frame, &b.frame);
    const ncnn::Mat input_a(width, height, a.plane(), size_t{3}, 1);
    const ncnn::Mat input_b(width, height, b.plane(), size_t{3}, 1);
    ncnn::Mat result(width, height, mid.plane(), size_t{3}, 1);
    if (model.process(input_a, input_b, 0.5f, result) != 0)
        return nullptr;
    gst_video_converter_frame(to_yuv.get(), &mid.frame, &output.frame);
    return gst_sample_new(yuv_mid.get(), caps, nullptr, nullptr);
}
} // namespace

RifeInterpolator::~RifeInterpolator()
{
    {
        std::lock_guard<std::mutex> guard(mutex_);
        stopping_ = true;
    }
    wake_.notify_one();
    if (worker_.joinable())
        worker_.join();
}

void RifeInterpolator::start(std::string model_directory)
{
    if (status_ != Status::Idle)
        return;
    status_ = Status::Loading;
    worker_ = std::thread(&RifeInterpolator::run, this, std::move(model_directory));
}

void RifeInterpolator::reset()
{
    previous_.reset();
    previous_arrival_ = 0;
    scheduled_.clear();
    skipped_ = 0;
    std::lock_guard<std::mutex> guard(mutex_);
    ++generation_;
    pending_.reset();
    result_.reset();
}

GstSample* RifeInterpolator::take(GstSample* input, uint64_t now, bool& generated)
{
    generated = false;
    if (status_ != Status::Ready)
        return input;

    if (input) {
        const uint64_t interval = now - previous_arrival_;
        const bool discontinuity = GST_BUFFER_FLAG_IS_SET(gst_sample_get_buffer(input), GST_BUFFER_FLAG_DISCONT);
        if (previous_ && !discontinuity && interval >= minimum_pair_interval && interval <= maximum_pair_interval) {
            const uint64_t due = previous_arrival_ + source_interval + interval / 2;
            const uint64_t id = ++next_id_;
            scheduled_.push_back({due, id, {}});
            {
                std::lock_guard<std::mutex> guard(mutex_);
                pending_ = Job{generation_, id, due, std::move(previous_), Sample(gst_sample_ref(input))};
            }
            wake_.notify_one();
        }
        previous_.reset(gst_sample_ref(input));
        previous_arrival_ = now;
        scheduled_.push_back({now + source_interval, 0, Sample(input)});
    }

    Sample picture;
    while (!scheduled_.empty() && scheduled_.front().due <= now) {
        auto frame = std::move(scheduled_.front());
        scheduled_.pop_front();
        if (frame.original) {
            picture = std::move(frame.original);
            generated = false;
        } else {
            if (scheduled_.empty() || scheduled_.front().due > now) {
                std::lock_guard<std::mutex> guard(mutex_);
                if (result_id_ == frame.id && result_) {
                    picture = std::move(result_);
                    generated = true;
                }
            }
            if (!generated)
                ++skipped_;
        }
    }
    return picture.release();
}

void RifeInterpolator::run(const std::string& directory)
{
    // Upstream uses 256-byte buffers for model paths.
    if (directory.size() > 230 || !std::ifstream(directory + "/flownet.param") ||
        !std::ifstream(directory + "/flownet.bin")) {
        status_ = Status::Unavailable;
        return;
    }

    const int gpu = ncnn::get_gpu_count() > 0 ? ncnn::get_default_gpu_index() : -1;
    if (gpu < 0 || ncnn::get_gpu_info(gpu).type() == 3) {
        status_ = Status::Unavailable;
        return;
    }

    RIFE model(gpu, false, false, false, 1, false, true);
    if (model.load(directory) != 0) {
        status_ = Status::Unavailable;
        return;
    }
    status_ = Status::Ready;

    for (;;) {
        std::unique_lock<std::mutex> lock(mutex_);
        wake_.wait(lock, [&] { return stopping_ || pending_.has_value(); });
        if (stopping_)
            return;
        auto job = std::move(*pending_);
        pending_.reset();
        lock.unlock();

        if (SDL_GetTicksNS() >= job.due)
            continue;
        Sample picture(interpolate(model, job.left.get(), job.right.get()));
        if (!picture || SDL_GetTicksNS() >= job.due)
            continue;
        lock.lock();
        if (generation_ == job.generation) {
            result_id_ = job.id;
            result_ = std::move(picture);
        }
    }
}
