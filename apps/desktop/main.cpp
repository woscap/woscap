#include "sender.hpp"

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlrenderer3.h>

#include <algorithm>
#include <optional>
#include <set>
#include <arpa/inet.h>
#include <array>
#include <atomic>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <sstream>
#include <string>
#include <unistd.h>
#include <vector>

namespace {
constexpr int port = 5600;
constexpr int receive_buffer = 1048576;
constexpr char log_name[] = "tv-stream-desktop.log";
constexpr char panel_log_name[] = "tv-stream-panel.log";
constexpr char input_log_name[] = "tv-stream-inputs.log";
volatile std::sig_atomic_t interrupted = 0;

void interrupt(int)
{
    interrupted = 1;
}

class Receiver {
public:
    struct Counters {
        uint64_t video_bytes;
        uint64_t audio_bytes;
        uint64_t complete;
        uint64_t incomplete;
        uint64_t missing;
        uint64_t peak_jpeg;
    };

    ~Receiver() { stop(); }

    bool start(bool audio, int audio_offset, bool mjpeg)
    {
        stop();
        error.clear();
        std::string description = mjpeg ?
            "udpsrc name=video_udp port=" + std::to_string(port) +
            " buffer-size=" + std::to_string(receive_buffer) + " reuse=false "
            "! appsink name=jpeg_packets sync=false async=false enable-last-sample=false "
            "appsrc name=jpeg_input is-live=true format=time caps=image/jpeg max-buffers=1 "
            "max-bytes=0 leaky-type=downstream ! jpegdec ! videoconvert "
            :
            "udpsrc name=video_udp port=" + std::to_string(port) +
            " buffer-size=" + std::to_string(receive_buffer) +
            " reuse=false caps=video/mpegts,systemstream=true,packetsize=188 "
            "! tsdemux name=demux latency=0 "
            "demux. ! video/x-h264 ! queue max-size-buffers=4 max-size-bytes=0 max-size-time=0 "
            "! h264parse ! avdec_h264 max-threads=1 ";
        description +=
            "! video/x-raw,format=I420 "
            "! appsink name=frames max-buffers=1 drop=true sync=false "
            "async=false enable-last-sample=false wait-on-eos=false";
        if (audio) {
            if (mjpeg) {
                description += " udpsrc name=audio_udp port=" + std::to_string(port + 1) +
                    " reuse=false do-timestamp=true "
                    "caps=audio/x-raw,format=S16LE,rate=48000,channels=2,layout=interleaved "
                    "! queue leaky=downstream max-size-buffers=8 max-size-time=0 max-size-bytes=0 "
                    "! audioconvert ! audioresample ";
            } else {
                description +=
                " demux. ! audio/mpeg,mpegversion=4 "
                "! queue leaky=downstream max-size-time=50000000 max-size-bytes=0 max-size-buffers=0 "
                "! aacparse ! avdec_aac ! audioconvert ! audioresample "
                "! queue leaky=downstream max-size-time=50000000 max-size-bytes=0 max-size-buffers=0 ";
            }
            description +=
                "! clocksync ts-offset=" + std::to_string(audio_offset * 1000000) +
                " ! pulsesink async=false provide-clock=false sync=false "
                "buffer-time=40000 latency-time=10000";
        }

        GError* result = nullptr;
        pipeline = gst_parse_launch(description.c_str(), &result);
        if (result || !pipeline) {
            error = result ? result->message : "Could not create the playback pipeline.";
            g_clear_error(&result);
            stop();
            return false;
        }
        frames = GST_APP_SINK(gst_bin_get_by_name(GST_BIN(pipeline), "frames"));
        measure_udp("video_udp", video_bytes);
        if (audio && mjpeg)
            measure_udp("audio_udp", audio_bytes);
        if (mjpeg) {
            jpeg_input = GST_APP_SRC(gst_bin_get_by_name(GST_BIN(pipeline), "jpeg_input"));
            auto* packets = GST_APP_SINK(gst_bin_get_by_name(GST_BIN(pipeline), "jpeg_packets"));
            GstAppSinkCallbacks callbacks{};
            callbacks.new_sample = [](GstAppSink* sink, gpointer data) {
                return static_cast<Receiver*>(data)->receive_jpeg(sink);
            };
            gst_app_sink_set_callbacks(packets, &callbacks, this, nullptr);
            gst_object_unref(packets);
        }
        bus = gst_element_get_bus(pipeline);
        GstClock* clock = gst_system_clock_obtain();
        gst_pipeline_use_clock(GST_PIPELINE(pipeline), clock);
        gst_object_unref(clock);
        if (gst_element_set_state(pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
            poll();
            if (error.empty())
                error = "Could not start the playback pipeline.";
            stop();
            return false;
        }
        return true;
    }

    void stop()
    {
        if (pipeline)
            gst_element_set_state(pipeline, GST_STATE_NULL);
        if (bus)
            gst_object_unref(bus);
        if (frames)
            gst_object_unref(frames);
        if (jpeg_input)
            gst_object_unref(jpeg_input);
        if (pipeline)
            gst_object_unref(pipeline);
        bus = nullptr;
        frames = nullptr;
        jpeg_input = nullptr;
        pipeline = nullptr;
        have_sequence = false;
        jpeg.clear();
        fragments.clear();
        remaining = 0;
        video_bytes.store(0, std::memory_order_relaxed);
        audio_bytes.store(0, std::memory_order_relaxed);
        complete.store(0, std::memory_order_relaxed);
        incomplete.store(0, std::memory_order_relaxed);
        missing.store(0, std::memory_order_relaxed);
        peak_jpeg.store(0, std::memory_order_relaxed);
    }

    void poll()
    {
        if (!bus)
            return;
        GstMessage* message = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
        if (!message)
            return;
        GError* result = nullptr;
        gst_message_parse_error(message, &result, nullptr);
        error = result ? result->message : "Playback failed.";
        g_clear_error(&result);
        gst_message_unref(message);
    }

    GstSample* take_frame()
    {
        return frames ? gst_app_sink_try_pull_sample(frames, 0) : nullptr;
    }

    Counters counters() const
    {
        return {video_bytes.load(std::memory_order_relaxed), audio_bytes.load(std::memory_order_relaxed),
                complete.load(std::memory_order_relaxed), incomplete.load(std::memory_order_relaxed),
                missing.load(std::memory_order_relaxed), peak_jpeg.load(std::memory_order_relaxed)};
    }

    std::string error;

private:
    void measure_udp(const char* name, std::atomic<uint64_t>& bytes)
    {
        GstElement* source = gst_bin_get_by_name(GST_BIN(pipeline), name);
        GstPad* pad = gst_element_get_static_pad(source, "src");
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER,
            [](GstPad*, GstPadProbeInfo* info, gpointer context) {
                GstBuffer* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
                auto& total = *static_cast<std::atomic<uint64_t>*>(context);
                total.fetch_add(gst_buffer_get_size(buffer), std::memory_order_relaxed);
                return GST_PAD_PROBE_OK;
            }, &bytes, nullptr);
        gst_object_unref(pad);
        gst_object_unref(source);
    }

    GstFlowReturn receive_jpeg(GstAppSink* sink)
    {
        GstSample* sample = gst_app_sink_pull_sample(sink);
        if (!sample)
            return GST_FLOW_FLUSHING;
        GstBuffer* packet = gst_sample_get_buffer(sample);
        GstMapInfo map;
        if (gst_buffer_map(packet, &map, GST_MAP_READ)) {
            assemble_jpeg(map.data, map.size);
            gst_buffer_unmap(packet, &map);
        }
        gst_sample_unref(sample);
        return GST_FLOW_OK;
    }

    void assemble_jpeg(const guint8* packet, gsize length)
    {
        constexpr gsize header = 12;
        constexpr unsigned int chunk = 1200;
        if (length <= header)
            return;
        const auto number = GST_READ_UINT32_BE(packet);
        const auto size = GST_READ_UINT32_BE(packet + 4);
        const auto offset = GST_READ_UINT32_BE(packet + 8);
        if (!size || size > 1920 * 1080 * 3 / 2 || offset >= size || offset % chunk ||
            length - header != std::min(chunk, size - offset))
            return;
        if (!have_sequence || (number != sequence && number - sequence < 0x80000000u)) {
            if (have_sequence) {
                if (remaining != 0)
                    incomplete.fetch_add(1, std::memory_order_relaxed);
                missing.fetch_add(number - sequence - 1, std::memory_order_relaxed);
            }
            have_sequence = true;
            sequence = number;
            jpeg.resize(size);
            remaining = (size + chunk - 1) / chunk;
            fragments.assign(remaining, false);
        }
        if (number != sequence || size != jpeg.size() || fragments[offset / chunk])
            return;
        std::memcpy(jpeg.data() + offset, packet + header, length - header);
        fragments[offset / chunk] = true;
        if (--remaining == 0) {
            complete.fetch_add(1, std::memory_order_relaxed);
            if (size > peak_jpeg.load(std::memory_order_relaxed))
                peak_jpeg.store(size, std::memory_order_relaxed);
            GstBuffer* frame = gst_buffer_new_allocate(nullptr, size, nullptr);
            if (frame) {
                gst_buffer_fill(frame, 0, jpeg.data(), size);
                gst_app_src_push_buffer(jpeg_input, frame);
            }
        }
    }

    GstElement* pipeline = nullptr;
    GstAppSink* frames = nullptr;
    GstAppSrc* jpeg_input = nullptr;
    GstBus* bus = nullptr;
    std::vector<guint8> jpeg;
    std::vector<bool> fragments;
    guint32 sequence = 0;
    unsigned int remaining = 0;
    bool have_sequence = false;
    std::atomic<uint64_t> video_bytes{0}, audio_bytes{0}, complete{0}, incomplete{0}, missing{0}, peak_jpeg{0};
};

class VideoTexture {
public:
    ~VideoTexture() { clear(); }

    void clear()
    {
        if (value)
            SDL_DestroyTexture(value);
        value = nullptr;
    }

    bool update(SDL_Renderer* renderer, GstSample* sample, bool full_range)
    {
        GstVideoInfo info;
        if (!gst_video_info_from_caps(&info, gst_sample_get_caps(sample)) ||
            GST_VIDEO_INFO_FORMAT(&info) != GST_VIDEO_FORMAT_I420)
            return false;

        const int new_width = GST_VIDEO_INFO_WIDTH(&info);
        const int new_height = GST_VIDEO_INFO_HEIGHT(&info);
        if (!value || width != new_width || height != new_height || full != full_range) {
            clear();
            width = new_width;
            height = new_height;
            full = full_range;
            const auto props = SDL_CreateProperties();
            SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER, SDL_PIXELFORMAT_IYUV);
            SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_ACCESS_NUMBER, SDL_TEXTUREACCESS_STREAMING);
            SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, width);
            SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, height);
            SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_COLORSPACE_NUMBER,
                                  full ? SDL_COLORSPACE_BT709_FULL : SDL_COLORSPACE_BT709_LIMITED);
            value = SDL_CreateTextureWithProperties(renderer, props);
            SDL_DestroyProperties(props);
            if (!value)
                return false;
        }

        GstVideoFrame frame{};
        if (!gst_video_frame_map(&frame, &info, gst_sample_get_buffer(sample), GST_MAP_READ))
            return false;
        const bool uploaded = SDL_UpdateYUVTexture(
            value, nullptr,
            static_cast<const Uint8*>(GST_VIDEO_FRAME_PLANE_DATA(&frame, 0)), GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 0),
            static_cast<const Uint8*>(GST_VIDEO_FRAME_PLANE_DATA(&frame, 1)), GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 1),
            static_cast<const Uint8*>(GST_VIDEO_FRAME_PLANE_DATA(&frame, 2)), GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 2));
        gst_video_frame_unmap(&frame);
        return uploaded;
    }

    SDL_Texture* value = nullptr;
    int width = 0;
    int height = 0;
    bool full = false;
};

std::filesystem::path config_directory()
{
    const char* config = std::getenv("XDG_CONFIG_HOME");
    const char* home = std::getenv("HOME");
    if ((!config || !*config) && (!home || !*home))
        return {};
    const auto directory = config && *config ? std::filesystem::path(config)
                                             : std::filesystem::path(home) / ".config";
    return directory / "tv-stream";
}

std::string saved_address()
{
    const auto directory = config_directory();
    if (directory.empty())
        return {};
    std::ifstream file(directory / "tv-address");
    std::string address;
    std::getline(file, address);
    return address;
}

struct StreamSettings {
    int input = 0;
    int bitrate = 12;
    int quality = 50;
    int resolution = 0;
    int codec = 0;
    int audio_offset = 0;
    int mjpeg_audio_offset = 25;
    bool audio = true;
    bool full_range = false;
};

struct SavedTv {
    std::string address;
    std::string label;
    std::optional<StreamSettings> settings;
};

bool valid_address(const char* address)
{
    in_addr parsed{};
    return inet_pton(AF_INET, address, &parsed) == 1;
}

std::vector<SavedTv> load_tvs()
{
    std::vector<SavedTv> entries;
    const auto directory = config_directory();
    if (directory.empty())
        return entries;
    std::ifstream file(directory / "saved-tvs");
    const bool has_history = file.is_open();
    for (std::string line; std::getline(file, line);) {
        std::istringstream row(line);
        SavedTv tv;
        if (row >> std::quoted(tv.address) >> std::quoted(tv.label) && valid_address(tv.address.c_str())) {
            StreamSettings settings;
            if (row >> settings.input >> settings.bitrate >> settings.quality
                    >> settings.resolution >> settings.codec >> settings.audio_offset
                    >> settings.mjpeg_audio_offset >> settings.audio >> settings.full_range &&
                settings.input >= 0 && settings.input <= 4 &&
                settings.bitrate >= 1 && settings.bitrate <= 40 &&
                settings.quality >= 1 && settings.quality <= 100 &&
                settings.codec >= 0 && settings.codec <= 1 &&
                settings.resolution >= 0 && settings.resolution <= settings.codec &&
                settings.audio_offset >= -500 && settings.audio_offset <= 500 &&
                settings.mjpeg_audio_offset >= -500 && settings.mjpeg_audio_offset <= 500)
                tv.settings = settings;
            entries.push_back(std::move(tv));
        }
    }
    if (!has_history) {
        auto previous = saved_address();
        if (valid_address(previous.c_str()))
            entries.push_back({std::move(previous), {}, std::nullopt});
    }
    return entries;
}

bool save_tvs(const std::vector<SavedTv>& entries)
{
    const auto directory = config_directory();
    if (directory.empty())
        return false;
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    if (error)
        return false;
    auto temporary = (directory / ".saved-tvs.XXXXXX").string();
    const int fd = mkstemp(temporary.data());
    if (fd < 0)
        return false;
    close(fd);
    std::ofstream file(temporary);
    for (const auto& tv : entries) {
        file << std::quoted(tv.address) << ' ' << std::quoted(tv.label);
        if (tv.settings) {
            const auto& settings = *tv.settings;
            file << ' ' << settings.input << ' ' << settings.bitrate << ' ' << settings.quality
                 << ' ' << settings.resolution << ' ' << settings.codec << ' ' << settings.audio_offset
                 << ' ' << settings.mjpeg_audio_offset << ' ' << settings.audio << ' ' << settings.full_range;
        }
        file << '\n';
    }
    file.close();
    if (file)
        std::filesystem::rename(temporary, directory / "saved-tvs", error);
    if (!file || error) {
        std::filesystem::remove(temporary, error);
        return false;
    }
    return true;
}

std::array<std::string, 5> hdmi_inputs()
{
    std::array<std::string, 5> result = {"Current input", "HDMI 1", "HDMI 2", "HDMI 3", "HDMI 4"};
    std::ifstream file(input_log_name);
    for (std::string line; std::getline(file, line);) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        std::istringstream row(line);
        std::string tag, port, label, devices, state;
        std::getline(row, tag, '\t');
        std::getline(row, port, '\t');
        if (tag != "TV_INPUT" || port.size() != 1 || port[0] < '1' || port[0] > '4')
            continue;
        std::getline(row, label, '\t');
        std::getline(row, devices, '\t');
        std::getline(row, state, '\t');
        auto& name = result[port[0] - '0'];
        if (!label.empty() && label != name)
            name += " - " + label;
        if (!devices.empty())
            name += " (" + devices + ")";
        if (state == "unplugged")
            name += " [unplugged]";
    }
    return result;
}

std::string log_tail()
{
    std::ifstream file(log_name, std::ios::binary | std::ios::ate);
    if (!file)
        return "No sender log yet.";
    const auto length = static_cast<std::streamoff>(file.tellg());
    file.seekg(std::max<std::streamoff>(0, length - 8000));
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

std::string last_log_line(const std::string& log, const char* prefix)
{
    const auto start = log.rfind(prefix);
    if (start == std::string::npos)
        return {};
    const auto end = log.find_first_of("\r\n", start);
    return end == std::string::npos ? std::string{} : log.substr(start, end - start);
}
} // namespace

int main(int argc, char** argv)
{
    if (argc < 2 || argc > 3) {
        std::fprintf(stderr, "Usage: tv-stream-desktop /path/to/tv-stream.sh [TV_IP]\n");
        return 2;
    }
    const std::string launcher = std::filesystem::absolute(argv[1]).string();
    // The desktop receiver and sender must use the same UDP port.
    const std::string listen_port = std::to_string(port);
    setenv("STREAM_PORT", listen_port.c_str(), 1);
    auto saved_tvs = load_tvs();
    std::array<char, 64> address{};
    const std::string initial_address = argc == 3 ? argv[2] :
        (saved_tvs.empty() ? "" : saved_tvs.front().address);
    std::snprintf(address.data(), address.size(), "%s", initial_address.c_str());

    std::signal(SIGINT, interrupt);
    std::signal(SIGTERM, interrupt);
    gst_init(nullptr, nullptr);
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::fprintf(stderr, "SDL: %s\n", SDL_GetError());
        return 1;
    }
    SDL_Window* window = nullptr;
    SDL_Renderer* renderer = nullptr;
    if (!SDL_CreateWindowAndRenderer("TV Stream", 1110, 690,
                                     SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY,
                                     &window, &renderer)) {
        std::fprintf(stderr, "SDL: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }
    SDL_SetWindowMinimumSize(window, 640, 340);
    SDL_SetRenderVSync(renderer, 0);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    ImGui::StyleColorsDark();
    ImGui::GetStyle().WindowPadding = ImVec2(14, 12);
    const bool platform_ready = ImGui_ImplSDL3_InitForSDLRenderer(window, renderer);
    if (!platform_ready || !ImGui_ImplSDLRenderer3_Init(renderer)) {
        std::fprintf(stderr, "Could not initialize ImGui.\n");
        if (platform_ready)
            ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
        SDL_DestroyRenderer(renderer);
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 1;
    }

    {
        Sender sender;
        Sender panel;
        Sender input_query;
        Receiver receiver;
        VideoTexture texture;
        bool running = true;
        bool fullscreen = false;
        StreamSettings defaults;
        defaults.resolution = defaults.codec = 1;
        auto settings = defaults;
        auto& [input, bitrate, quality, resolution, codec, audio_offset,
               mjpeg_audio_offset, audio, full_range] = settings;
        const std::array<std::string, 5> default_inputs =
            {"Current input", "HDMI 1", "HDMI 2", "HDMI 3", "HDMI 4"};
        auto inputs = default_inputs;
        std::array<char, 128> label{};
        std::string input_query_address;
        std::string input_status;
        std::string profile_status;
        bool saved_this_stream = false;
        const char* formats[] = {"720p60 - H.264 (TV hardware)",
                                 "720p60 - Motion JPEG (libjpeg-turbo)",
                                 "1080p60 - Motion JPEG (libjpeg-turbo)"};
        StreamSettings running_settings;
        bool restart_stream = false;
        std::string error;
        std::string panel_status;
        bool panel_requested_on = true;
        std::string panel_request_address;
        std::set<std::string> panels_off;
        Uint64 last_draw = 0;
        Uint64 last_log_refresh = 0;
        Uint64 last_diagnostics = 0;
        Receiver::Counters previous{};
        uint64_t presented = 0;
        double video_mbps = 0, audio_mbps = 0, preview_fps = 0, complete_fps = 0;
        std::string logs;
        std::string network_route;
        std::string sender_stats;
        bool show_log = false;

        auto find_tv = [&](const std::string& name) {
            return std::find_if(saved_tvs.begin(), saved_tvs.end(), [&](const SavedTv& tv) {
                return tv.address == address.data() && tv.label == name;
            });
        };
        auto load_profile = [&](const SavedTv& tv) {
            std::snprintf(label.data(), label.size(), "%s", tv.label.c_str());
            settings = tv.settings.value_or(defaults);
        };
        auto store_profiles = [&](std::vector<SavedTv> next) {
            if (!save_tvs(next)) {
                profile_status = "Could not save profiles.";
                return false;
            }
            saved_tvs = std::move(next);
            return true;
        };
        auto save_profile = [&]() {
            auto next = saved_tvs;
            const std::string name = label.data();
            next.erase(std::remove_if(next.begin(), next.end(), [&](const SavedTv& tv) {
                return tv.address == address.data() && tv.label == name;
            }), next.end());
            next.insert(next.begin(), {address.data(), name, settings});
            if (store_profiles(std::move(next)))
                profile_status = "Profile saved.";
        };
        auto remember_tv = [&]() {
            const auto tv = std::find_if(saved_tvs.begin(), saved_tvs.end(), [&](const SavedTv& tv) {
                return tv.address == address.data();
            });
            if (tv == saved_tvs.end()) {
                auto next = saved_tvs;
                next.insert(next.begin(), {address.data(), {}, std::nullopt});
                store_profiles(std::move(next));
            }
        };
        std::optional<Uint64> input_refresh_at;
        auto refresh_inputs = [&]() {
            input_query_address = address.data();
            if (input_query.list_inputs(launcher, input_query_address, input_log_name))
                input_status = "Reading HDMI labels...";
            else
                input_status = input_query.error();
        };
        auto address_changed = [&](Uint64 delay) {
            inputs = default_inputs;
            input_status.clear();
            profile_status.clear();
            input_refresh_at.reset();
            if (valid_address(address.data()))
                input_refresh_at = SDL_GetTicks() + delay;
        };
        const auto initial_profile = std::find_if(saved_tvs.begin(), saved_tvs.end(),
            [&](const SavedTv& tv) { return tv.address == address.data(); });
        address_changed(0);
        if (initial_profile != saved_tvs.end())
            load_profile(*initial_profile);

        auto toggle_fullscreen = [&]() {
            if (SDL_SetWindowFullscreen(window, !fullscreen))
                fullscreen = !fullscreen;
        };
        auto request_panel = [&](bool on) {
            panel_requested_on = on;
            panel_request_address = address.data();
            if (panel.set_panel(launcher, address.data(), on, panel_log_name))
                panel_status = "Sending panel command...";
            else
                panel_status = panel.error();
        };
        auto start_stream = [&]() {
            running_settings = settings;
            error.clear();
            saved_this_stream = false;
            previous = {};
            presented = 0;
            video_mbps = audio_mbps = preview_fps = complete_fps = 0;
            network_route.clear();
            sender_stats.clear();
            last_diagnostics = SDL_GetTicks();
            last_log_refresh = last_diagnostics;
            if (!receiver.start(audio, codec == 1 ? mjpeg_audio_offset : audio_offset,
                                codec == 1)) {
                error = receiver.error;
                receiver.error.clear();
            } else if (!sender.start(launcher, address.data(), input, bitrate, audio,
                                     codec == 1, resolution == 1, quality, log_name)) {
                error = sender.error();
                receiver.stop();
            }
        };
        auto stop_stream = [&]() {
            sender.stop();
            receiver.stop();
            texture.clear();
        };
        auto apply_stream_changes = [&]() {
            restart_stream = true;
            stop_stream();
        };
        while (running && !interrupted) {
            SDL_Event event;
            bool event_seen = SDL_WaitEventTimeout(&event, sender.active() ? 2 : 40);
            if (event_seen) {
                do {
                    ImGui_ImplSDL3_ProcessEvent(&event);
                    if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
                        running = false;
                    if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat &&
                        (event.key.key == SDLK_F11 || (fullscreen && event.key.key == SDLK_ESCAPE)))
                        toggle_fullscreen();
                } while (SDL_PollEvent(&event));
            }

            const bool was_active = sender.active();
            sender.poll();
            const bool query_was_active = input_query.active();
            input_query.poll();
            if (query_was_active && !input_query.active() && !input_refresh_at && input_query_address == address.data()) {
                input_status = input_query.error();
                if (input_status.empty()) {
                    inputs = hdmi_inputs();
                    remember_tv();
                }
            }
            if (input_refresh_at && !input_query.active() && SDL_GetTicks() >= *input_refresh_at) {
                input_refresh_at.reset();
                refresh_inputs();
            }
            const bool panel_was_active = panel.active();
            panel.poll();
            if (panel_was_active && !panel.active()) {
                panel_status = panel.error();
                if (panel_status.empty()) {
                    if (panel_requested_on)
                        panels_off.erase(panel_request_address);
                    else
                        panels_off.insert(panel_request_address);
                }
            }
            receiver.poll();
            if (!receiver.error.empty()) {
                error = receiver.error;
                receiver.error.clear();
                sender.stop();
                receiver.stop();
                texture.clear();
            }
            if (was_active && !sender.active()) {
                if (!sender.error().empty())
                    error = sender.error();
                receiver.stop();
                texture.clear();
                if (restart_stream && running && !interrupted) {
                    restart_stream = false;
                    start_stream();
                } else if (fullscreen) {
                    toggle_fullscreen();
                }
            }

            bool updated = false;
            if (GstSample* frame = receiver.take_frame()) {
                updated = texture.update(renderer, frame, full_range);
                gst_sample_unref(frame);
                if (updated && !saved_this_stream) {
                    remember_tv();
                    saved_this_stream = true;
                }
                if (!updated) {
                    error = std::string("Could not display the decoded frame. ") + SDL_GetError();
                    sender.stop();
                    receiver.stop();
                    texture.clear();
                }
            }
            const Uint64 now = SDL_GetTicks();
            if (updated)
                ++presented;
            if (sender.active() && !sender.stopping() && now - last_diagnostics >= 1000) {
                const auto current = receiver.counters();
                const double seconds = (now - last_diagnostics) / 1000.0;
                video_mbps = (current.video_bytes - previous.video_bytes) * 8.0 / seconds / 1000000;
                audio_mbps = (current.audio_bytes - previous.audio_bytes) * 8.0 / seconds / 1000000;
                complete_fps = (current.complete - previous.complete) / seconds;
                preview_fps = presented / seconds;
                previous = current;
                presented = 0;
                last_diagnostics = now;
            }
            if (!event_seen && !updated && now - last_draw < 70)
                continue;
            last_draw = now;
            if ((show_log || sender.active()) && now - last_log_refresh > 500) {
                logs = log_tail();
                const auto route = last_log_line(logs, "TV network: ");
                if (!route.empty())
                    network_route = route;
                const auto stats = last_log_line(logs, "MJPEG received=");
                if (!stats.empty())
                    sender_stats = stats;
                last_log_refresh = now;
            }

            ImGui_ImplSDLRenderer3_NewFrame();
            ImGui_ImplSDL3_NewFrame();
            ImGui::NewFrame();
            const auto* viewport = ImGui::GetMainViewport();
            ImGui::SetNextWindowPos(viewport->WorkPos);
            ImGui::SetNextWindowSize(viewport->WorkSize);
            const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus;
            if (fullscreen)
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
            ImGui::Begin("TV Stream", nullptr, flags);
            if (fullscreen)
                ImGui::PopStyleVar();

            const bool panel_off = panels_off.count(address.data()) != 0;
            if (ImGui::BeginPopupContextWindow("stream-actions")) {
                ImGui::BeginDisabled(!valid_address(address.data()) || panel.active());
                if (ImGui::MenuItem("TV Panel Off", nullptr, panel_off))
                    request_panel(panel_off);
                ImGui::EndDisabled();
                if (ImGui::MenuItem(fullscreen ? "Exit fullscreen" : "Enter fullscreen"))
                    toggle_fullscreen();
                ImGui::EndPopup();
            }

            if (!fullscreen) {
                const bool active = sender.active();
                const auto field_label = [](const char* text) {
                    ImGui::AlignTextToFramePadding();
                    ImGui::TextUnformatted(text);
                    ImGui::SameLine(155);
                };
                field_label("TV Profile");
                ImGui::SetNextItemWidth(230);
                ImGui::InputTextWithHint("##profile-name", "Profile name", label.data(), label.size());
                const ImVec2 popup_position(ImGui::GetItemRectMin().x, ImGui::GetItemRectMax().y);
                ImGui::SameLine(0, 0);
                ImGui::BeginDisabled(active);
                if (ImGui::ArrowButton("##profiles", ImGuiDir_Down))
                    ImGui::OpenPopup("profiles");
                ImGui::SetNextWindowPos(popup_position, ImGuiCond_Appearing);
                ImGui::SetNextWindowSizeConstraints(ImVec2(250, 0), ImVec2(500, 300));
                if (ImGui::BeginPopup("profiles")) {
                    const auto saved = find_tv(label.data());
                    if (saved_tvs.empty())
                        ImGui::TextDisabled("No saved TVs");
                    for (const auto& tv : saved_tvs) {
                        const auto title = tv.label.empty() ? tv.address : tv.label + " (" + tv.address + ")";
                        ImGui::PushID(&tv);
                        if (ImGui::Selectable(title.c_str(), &tv == (saved != saved_tvs.end() ? &*saved : nullptr))) {
                            if (tv.address != address.data()) {
                                std::snprintf(address.data(), address.size(), "%s", tv.address.c_str());
                                address_changed(0);
                            }
                            load_profile(tv);
                            profile_status.clear();
                        }
                        ImGui::PopID();
                    }
                    ImGui::EndPopup();
                }
                ImGui::EndDisabled();
                ImGui::SameLine();
                ImGui::BeginDisabled(!valid_address(address.data()) ||
                    std::string(label.data()).find_first_not_of(" \t") == std::string::npos);
                if (ImGui::Button("Save Profile"))
                    save_profile();
                ImGui::EndDisabled();
                ImGui::SameLine();
                const auto selected = find_tv(label.data());
                ImGui::BeginDisabled(active || selected == saved_tvs.end());
                if (ImGui::Button("Forget")) {
                    auto next = saved_tvs;
                    next.erase(next.begin() + std::distance(saved_tvs.begin(), selected));
                    if (store_profiles(std::move(next))) {
                        address[0] = '\0';
                        label[0] = '\0';
                        settings = defaults;
                        address_changed(0);
                    }
                }
                ImGui::EndDisabled();
                ImGui::BeginDisabled(active);
                field_label("TV address");
                ImGui::SetNextItemWidth(152);
                if (ImGui::InputTextWithHint("##tv", "IPv4 address", address.data(), address.size())) {
                    label[0] = '\0';
                    settings = defaults;
                    address_changed(350);
                }
                ImGui::EndDisabled();
                ImGui::BeginDisabled(sender.stopping());
                field_label("HDMI input");
                ImGui::SetNextItemWidth(300);
                if (ImGui::BeginCombo("##input", inputs[input].c_str())) {
                    for (int option = 0; option < static_cast<int>(inputs.size()); ++option) {
                        ImGui::PushID(option);
                        if (ImGui::Selectable(inputs[option].c_str(), option == input))
                            input = option;
                        ImGui::PopID();
                    }
                    ImGui::EndCombo();
                }
                ImGui::SameLine();
                ImGui::BeginDisabled(!valid_address(address.data()) || input_query.active());
                if (ImGui::Button("Refresh HDMI"))
                    input_refresh_at = SDL_GetTicks();
                ImGui::EndDisabled();
                ImGui::EndDisabled();
                ImGui::BeginDisabled(sender.stopping());
                field_label("Video format");
                ImGui::SetNextItemWidth(345);
                int format = codec + resolution;
                if (ImGui::Combo("##format", &format, formats, IM_ARRAYSIZE(formats))) {
                    codec = format != 0;
                    resolution = format == 2;
                }
                ImGui::EndDisabled();
                ImGui::BeginDisabled(sender.stopping());
                if (ImGui::Checkbox("Audio", &audio) && active)
                    apply_stream_changes();
                ImGui::EndDisabled();

                ImGui::BeginDisabled(!valid_address(address.data()) || panel.active());
                bool turn_panel_off = panel_off;
                if (ImGui::Checkbox("TV Panel Off", &turn_panel_off))
                    request_panel(!turn_panel_off);
                ImGui::EndDisabled();
                if (!panel_status.empty()) {
                    ImGui::SameLine();
                    ImGui::TextWrapped("%s", panel_status.c_str());
                }

                if (ImGui::Button("Fullscreen"))
                    toggle_fullscreen();

                const ImVec4 button_color = active ? ImVec4(0.62f, 0.13f, 0.17f, 1.0f)
                                                   : ImVec4(0.12f, 0.47f, 0.25f, 1.0f);
                const ImVec4 hover_color = active ? ImVec4(0.72f, 0.19f, 0.22f, 1.0f)
                                                  : ImVec4(0.15f, 0.55f, 0.30f, 1.0f);
                ImGui::PushStyleColor(ImGuiCol_Button, button_color);
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, hover_color);
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, button_color);
                ImGui::BeginDisabled(active ? sender.stopping() : !valid_address(address.data()));
                if (ImGui::Button(active ? "Stop" : "Start", ImVec2(128, 36))) {
                    if (active)
                        stop_stream();
                    else
                        start_stream();
                }
                ImGui::EndDisabled();
                ImGui::PopStyleColor(3);

                if (!input_status.empty())
                    ImGui::TextWrapped("%s", input_status.c_str());
                if (!profile_status.empty())
                    ImGui::TextWrapped("%s", profile_status.c_str());

                ImGui::Separator();

                if (!error.empty())
                    ImGui::TextWrapped("%s", error.c_str());
                else if (sender.stopping())
                    ImGui::TextUnformatted(restart_stream ? "Restarting stream..." : "Stopping");
                else if (sender.active() && !texture.value)
                    ImGui::TextUnformatted("Waiting for TV video");
                if (ImGui::CollapsingHeader("Settings")) {
                    ImGui::BeginDisabled(sender.stopping());
                    field_label(codec == 1 ? "JPEG quality" : "Bitrate (Mbps)");
                    ImGui::SetNextItemWidth(155);
                    if (codec == 1)
                        ImGui::SliderInt("##quality", &quality, 1, 100);
                    else
                        ImGui::SliderInt("##bitrate", &bitrate, 1, 40);
                    field_label("Audio offset (ms)");
                    ImGui::SetNextItemWidth(155);
                    ImGui::SliderInt("##audio-offset",
                                     codec == 1 ? &mjpeg_audio_offset : &audio_offset, -500, 500);
                    ImGui::EndDisabled();
                    ImGui::Checkbox("Full-range SDR", &full_range);
                }
                if (active && !sender.stopping() &&
                    (input != running_settings.input || codec != running_settings.codec ||
                     resolution != running_settings.resolution || audio != running_settings.audio ||
                     (codec == 1 ? quality != running_settings.quality ||
                                   mjpeg_audio_offset != running_settings.mjpeg_audio_offset
                                 : bitrate != running_settings.bitrate ||
                                   audio_offset != running_settings.audio_offset))) {
                    if (ImGui::Button("Apply stream changes"))
                        apply_stream_changes();
                    ImGui::SameLine();
                    ImGui::TextUnformatted("Restarts playback");
                }
                if (sender.active() && ImGui::CollapsingHeader("Stream diagnostics",
                                                               ImGuiTreeNodeFlags_DefaultOpen)) {
                    ImGui::Text("UDP receive %.1f Mb/s   |   Preview %.1f fps",
                                video_mbps + audio_mbps, preview_fps);
                    if (running_settings.codec == 1) {
                        const auto current = receiver.counters();
                        ImGui::Text("Video %.1f Mb/s   Audio %.1f Mb/s   Complete JPEGs %.1f fps",
                                    video_mbps, audio_mbps, complete_fps);
                        ImGui::Text("Peak complete JPEG %.1f kB   Incomplete %llu   Sequence gaps %llu",
                                    current.peak_jpeg / 1000.0,
                                    static_cast<unsigned long long>(current.incomplete),
                                    static_cast<unsigned long long>(current.missing));
                        ImGui::TextWrapped("Sequence gaps can also come from frames dropped on the TV.");
                        if (!sender_stats.empty())
                            ImGui::TextWrapped("%s", sender_stats.c_str());
                    }
                    if (!network_route.empty())
                        ImGui::TextWrapped("%s", network_route.c_str());
                }
                show_log = ImGui::CollapsingHeader("Sender log");
                if (show_log) {
                    ImGui::BeginChild("##log", ImVec2(0, 128), ImGuiChildFlags_Borders);
                    ImGui::TextUnformatted(logs.c_str());
                    ImGui::EndChild();
                }
            }

            const ImVec2 available = ImGui::GetContentRegionAvail();
            if (texture.value && available.x > 1 && available.y > 1) {
                const float scale = std::min(available.x / texture.width, available.y / texture.height);
                const ImVec2 size(texture.width * scale, texture.height * scale);
                const ImVec2 cursor = ImGui::GetCursorPos();
                ImGui::SetCursorPos(ImVec2(cursor.x + (available.x - size.x) / 2,
                                           cursor.y + (available.y - size.y) / 2));
                ImGui::Image(static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(texture.value)), size);
            }
            ImGui::End();
            ImGui::Render();
            const auto& display_scale = ImGui::GetIO().DisplayFramebufferScale;
            SDL_SetRenderScale(renderer, display_scale.x, display_scale.y);
            SDL_SetRenderDrawColor(renderer, 10, 12, 15, 255);
            SDL_RenderClear(renderer);
            ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);
            SDL_RenderPresent(renderer);
        }
        receiver.stop();
        sender.stop();
    }

    ImGui_ImplSDLRenderer3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
