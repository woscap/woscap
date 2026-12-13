#include "htj2k-decoder.hpp"
#include "sender.hpp"
#include "h264-slices.hpp"
#include "upscaler.hpp"
#include "pcm-player.hpp"
#include "tile-decoder.h"
#include "deblock.h"
#ifdef TVSTREAM_RIFE
#include "rife-interpolator.hpp"
#endif

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>
#include <gst/net/gstnetaddressmeta.h>
#include <gst/video/video.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlrenderer3.h>

#include <algorithm>
#include <deque>
#include <optional>
#include <set>
#include <arpa/inet.h>
#include <array>
#include <atomic>
#include <csignal>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <mutex>
#include <sstream>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {
constexpr int port = 5600;
constexpr int receive_buffer = 1048576;
constexpr Uint64 startup_video_window_ms = 1000;
constexpr Uint64 startup_video_gap_ms = 250;
constexpr Uint64 startup_timeout_ms = 60000;
constexpr char log_name[] = "tv-stream-desktop.log";
constexpr char panel_log_name[] = "tv-stream-panel.log";
constexpr char input_log_name[] = "tv-stream-inputs.log";
constexpr char hdmi_status_log_name[] = "tv-stream-hdmi-status.log";
constexpr char hdmi_switch_log_name[] = "tv-stream-hdmi-switch.log";
constexpr char button_log_name[] = "tv-stream-button.log";
constexpr char pair_log_name[] = "tv-stream-pair.log";
constexpr char discovery_log_name[] = "tv-stream-discovery.log";
constexpr char known_log_name[] = "tv-stream-known.log";
constexpr char connection_log_name[] = "tv-stream-connection.log";
constexpr char report_log_name[] = "tv-stream-report.log";
volatile std::sig_atomic_t interrupted = 0;

void interrupt(int)
{
    interrupted = 1;
}

constexpr int x264_30_codec = 6;
constexpr int htj2k_codec = 7;
constexpr int x264_60_codec = 8;
constexpr int gpu_h264_codec = 9;
constexpr int x264_1440p_codec = 10;
constexpr int mjpeg_1440p_codec = 11;

bool is_1440p_codec(int codec)
{
    return codec == x264_1440p_codec || codec == mjpeg_1440p_codec;
}

int max_bitrate(int codec)
{
    return codec == htj2k_codec || codec == gpu_h264_codec ? 60 : 40;
}

bool is_software_h264_codec(int codec)
{
    return codec == x264_30_codec || codec == x264_60_codec ||
           codec == gpu_h264_codec || codec == x264_1440p_codec;
}

enum class H264Transport { HardwareMpegTs, SoftwareMpegTs, Framed };

class Receiver {
public:
    struct Counters {
        uint64_t video_bytes;
        uint64_t audio_bytes;
        uint64_t complete;
        uint64_t incomplete;
        uint64_t missing;
        uint64_t peak_jpeg;
        uint64_t tile_decode_failures;
    };

    Receiver() { tile_decoder_init(&tiles); }
    ~Receiver()
    {
        stop();
        tile_decoder_destroy(&tiles);
    }

    bool start(bool audio, int audio_offset, bool mjpeg, bool immediate_pcm, H264Transport h264_transport,
               bool htj2k, bool mute_audio, bool high_resolution)
    {
        stop();
        // Media arrives only from the paired client on this computer. Listen
        // on loopback, and drop every packet until allow_sources names the
        // client's source ports.
        source_ports[0] = source_ports[1] = 0;
        error.clear();
        h264_framed = h264_transport == H264Transport::Framed;
        htj2k_framed = htj2k;
        max_access_unit = high_resolution ? 2560 * 1440 * 3 / 2 : 1920 * 1080 * 3 / 2;
        if (htj2k_framed)
            htj2k_decoder.emplace();
        const bool framed = mjpeg || h264_framed || htj2k_framed;
        // x264 zerolatency emits multiple slices per frame. Decode those in
        // parallel without the extra buffering of frame threading.
        const std::string h264_decoder = h264_transport == H264Transport::HardwareMpegTs
            ? "! h264parse ! avdec_h264 max-threads=1 "
            : "! h264parse ! avdec_h264 max-threads=4 thread-type=slice ";
        const std::string bind_address = " address=127.0.0.1 ";
        const std::string video_source = "udpsrc name=video_udp port=" + std::to_string(port) +
            " buffer-size=" + std::to_string(receive_buffer) + " reuse=false" + bind_address;
        const std::string packets = video_source +
            "! appsink name=jpeg_packets sync=false async=false enable-last-sample=false ";
        std::string description = htj2k_framed ?
            packets +
            "appsrc name=jpeg_input is-live=true format=time do-timestamp=true "
            "caps=video/x-raw,format=I420,width=1920,height=1080,framerate=60/1 max-buffers=1 "
            "max-bytes=0 leaky-type=downstream "
            : mjpeg ?
            packets +
            "appsrc name=jpeg_input is-live=true format=time caps=image/jpeg max-buffers=1 "
            "max-bytes=0 leaky-type=downstream ! jpegdec ! videoconvert "
            : h264_framed ?
            // Each buffer holds one access unit. Keep reference frames in
            // decode order and drop stale pictures only at the decoded sink.
            packets +
            "appsrc name=jpeg_input is-live=true format=time do-timestamp=true "
            "caps=video/x-h264,stream-format=byte-stream,alignment=au max-buffers=0 max-bytes=0 " +
            h264_decoder +
            "! videoconvert "
            :
            video_source +
            "caps=video/mpegts,systemstream=true,packetsize=188 "
            "! tsdemux name=demux latency=0 "
            "demux. ! video/x-h264 ! queue max-size-buffers=4 max-size-bytes=0 max-size-time=0 " +
            h264_decoder;
        description +=
            "! video/x-raw,format=I420 "
            // A small picture can finish a few milliseconds after a large one.
            // Keep both, or the first is dropped before it is shown.
            "! appsink name=frames max-buffers=" + std::string(h264_framed ? "2" : "1") + " drop=true sync=false "
            "async=false enable-last-sample=false wait-on-eos=false";
        // Shared-memory MJPEG audio goes to PcmPlayer, which has its own
        // jitter buffer and drift correction, instead of GStreamer.
        if (audio && !immediate_pcm) {
            if (mjpeg || htj2k_framed) {
                description += " udpsrc name=audio_udp port=" + std::to_string(port + 1) +
                    bind_address + "reuse=false do-timestamp=true "
                    "caps=audio/x-raw,format=S16LE,rate=48000,channels=2,layout=interleaved "
                    "! queue leaky=downstream max-size-buffers=" + std::string(immediate_pcm ? "2" : "8") +
                    " max-size-time=0 max-size-bytes=0 ! audioconvert ! audioresample ";
            } else {
                description +=
                " demux. ! audio/mpeg,mpegversion=4 "
                "! queue leaky=downstream max-size-time=50000000 max-size-bytes=0 max-size-buffers=0 "
                "! aacparse ! avdec_aac ! audioconvert ! audioresample "
                "! queue leaky=downstream max-size-time=50000000 max-size-bytes=0 max-size-buffers=0 ";
            }
            if (!immediate_pcm)
                description += "! clocksync ts-offset=" + std::to_string(audio_offset * 1000000) + " ";
            description += "! pulsesink name=audio_output async=false provide-clock=false sync=false ";
            if (mute_audio)
                description += "mute=true ";
            description += immediate_pcm ? "buffer-time=20000 latency-time=5000"
                                         : "buffer-time=40000 latency-time=10000";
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
        filter_udp("video_udp", 0);
        if (audio && (mjpeg || htj2k_framed) && !immediate_pcm)
            filter_udp("audio_udp", 1);
        if (framed) {
            jpeg_input = GST_APP_SRC(gst_bin_get_by_name(GST_BIN(pipeline), "jpeg_input"));
            auto* packets = GST_APP_SINK(gst_bin_get_by_name(GST_BIN(pipeline), "jpeg_packets"));
            GstAppSinkCallbacks callbacks{};
            callbacks.new_sample = [](GstAppSink* sink, gpointer data) {
                return static_cast<Receiver*>(data)->receive_jpeg(sink);
            };
            gst_app_sink_set_callbacks(packets, &callbacks, this, nullptr);
            gst_object_unref(packets);
        }
        if (audio && immediate_pcm && !pcm.start(port + 1, mute_audio)) {
            error = pcm.error();
            stop();
            return false;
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

    void unmute_audio()
    {
        pcm.unmute();
        if (auto* output = gst_bin_get_by_name(GST_BIN(pipeline), "audio_output")) {
            g_object_set(output, "mute", FALSE, nullptr);
            gst_object_unref(output);
        }
    }

    void stop()
    {
        pcm.stop();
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
        htj2k_decoder.reset();
        have_sequence = false;
        recording.reset();
        if (auto* frame = finish_jpeg())
            gst_buffer_unref(frame);
        {
            std::lock_guard<std::mutex> guard(tile_lock);
            if (tile_sample)
                gst_sample_unref(tile_sample);
            tile_sample = nullptr;
            tile_decoder_destroy(&tiles);
            tile_decoder_init(&tiles);
        }
        fragments.clear();
        remaining = 0;
        video_bytes.store(0, std::memory_order_relaxed);
        audio_bytes.store(0, std::memory_order_relaxed);
        complete.store(0, std::memory_order_relaxed);
        incomplete.store(0, std::memory_order_relaxed);
        missing.store(0, std::memory_order_relaxed);
        peak_jpeg.store(0, std::memory_order_relaxed);
        tile_decode_failures.store(0, std::memory_order_relaxed);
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
        {
            std::lock_guard<std::mutex> guard(tile_lock);
            if (tile_sample)
                return std::exchange(tile_sample, nullptr);
        }
        return frames ? gst_app_sink_try_pull_sample(frames, 0) : nullptr;
    }

    Counters counters() const
    {
        return {video_bytes.load(std::memory_order_relaxed),
                audio_bytes.load(std::memory_order_relaxed) + (pcm.active() ? pcm.stats().bytes : 0),
                complete.load(std::memory_order_relaxed), incomplete.load(std::memory_order_relaxed),
                missing.load(std::memory_order_relaxed), peak_jpeg.load(std::memory_order_relaxed),
                tile_decode_failures.load(std::memory_order_relaxed)};
    }

    std::string error;

    // Saves framed H.264 exactly as received until stop(). Call it after start() and
    // before the sender starts: later H.264 pictures need the first ones.
    // NAME.txt lists each picture's arrival time in microseconds, sequence and size.
    bool record_to(const std::filesystem::path& file)
    {
        recording.emplace();
        recording->video.open(file, std::ios::binary);
        recording->times.open(std::filesystem::path(file).replace_extension(".txt"));
        return recording->video.good() && recording->times.good();
    }

    // Deblock tile frames before display (whole-frame JPEGs are deblocked by
    // VideoTexture using jpeg_steps()).
    void set_deblock(bool enabled) { deblock_tiles.store(enabled, std::memory_order_relaxed); }
    // Quantizer steps of the most recent whole-frame JPEG, for deblock.h.
    std::pair<int, int> jpeg_steps() const
    {
        return {jpeg_luma_step.load(std::memory_order_relaxed), jpeg_chroma_step.load(std::memory_order_relaxed)};
    }

    bool pcm_active() const { return pcm.active(); }
    PcmPlayer::Stats pcm_stats() const { return pcm.stats(); }

    // The loopback ports the paired client sends video and audio from.
    void allow_sources(unsigned short video, unsigned short audio)
    {
        source_ports[0] = video;
        source_ports[1] = audio;
        pcm.allow_source(audio);
    }

private:
    struct UdpTap {
        Receiver* receiver;
        int track;
    };

    static bool from_port(GstBuffer* buffer, unsigned short port)
    {
        const auto* meta = gst_buffer_get_net_address_meta(buffer);
        if (port == 0 || !meta || !G_IS_INET_SOCKET_ADDRESS(meta->addr))
            return false;
        auto* address = G_INET_SOCKET_ADDRESS(meta->addr);
        return g_inet_socket_address_get_port(address) == port &&
            g_inet_address_get_is_loopback(g_inet_socket_address_get_address(address));
    }

    // Drops packets that did not come from the paired client's socket for
    // this track, before anything parses them, and counts the rest.
    void filter_udp(const char* name, int track)
    {
        taps[track] = {this, track};
        GstElement* source = gst_bin_get_by_name(GST_BIN(pipeline), name);
        GstPad* pad = gst_element_get_static_pad(source, "src");
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER,
            [](GstPad*, GstPadProbeInfo* info, gpointer context) {
                const auto& tap = *static_cast<UdpTap*>(context);
                GstBuffer* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
                if (!from_port(buffer, tap.receiver->source_ports[tap.track]))
                    return GST_PAD_PROBE_DROP;
                auto& total = tap.track == 0 ? tap.receiver->video_bytes : tap.receiver->audio_bytes;
                total.fetch_add(gst_buffer_get_size(buffer), std::memory_order_relaxed);
                return GST_PAD_PROBE_OK;
            }, &taps[track], nullptr);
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
            loss_detected = false;
            assemble_jpeg(map.data, map.size);
            gst_buffer_unmap(packet, &map);
            if (loss_detected && h264_framed)
                report_loss(packet);
        }
        gst_sample_unref(sample);
        return GST_FLOW_OK;
    }

    // Later H.264 pictures build on a lost one, so ask the TV's GPU encoder to
    // refresh the picture. Other senders ignore the message.
    void report_loss(GstBuffer* packet)
    {
        const auto* meta = gst_buffer_get_net_address_meta(packet);
        GstElement* source = gst_bin_get_by_name(GST_BIN(pipeline), "video_udp");
        GSocket* socket = nullptr;
        if (source)
            g_object_get(source, "used-socket", &socket, nullptr);
        if (meta && socket) {
            const guint32 message = g_htonl(sequence);
            for (int copy = 0; copy < 2; ++copy)
                g_socket_send_to(socket, meta->addr, reinterpret_cast<const gchar*>(&message), sizeof(message),
                                 nullptr, nullptr);
        }
        if (socket)
            g_object_unref(socket);
        if (source)
            gst_object_unref(source);
    }

    GstBuffer* finish_jpeg()
    {
        auto* frame = jpeg_frame;
        if (frame)
            gst_buffer_unmap(frame, &jpeg_map);
        jpeg_frame = nullptr;
        return frame;
    }

    bool allocate_frame(gsize size)
    {
        auto* frame = gst_buffer_new_allocate(nullptr, size, nullptr);
        if (!frame)
            return false;
        if (!gst_buffer_map(frame, &jpeg_map, GST_MAP_WRITE)) {
            gst_buffer_unref(frame);
            return false;
        }
        jpeg_frame = frame;
        return true;
    }

    void assemble_jpeg(const guint8* packet, gsize length)
    {
        constexpr gsize header = 12;
        constexpr unsigned int chunk = 1200;
        if (length <= header)
            return;
        const auto number = GST_READ_UINT32_BE(packet);
        const auto field = GST_READ_UINT32_BE(packet + 4);
        const bool sliced = h264_framed && (field & 0x80000000u);
        const auto index = (field >> 28) & 7u;
        auto size = sliced ? field & 0x0fffffffu : field;
        const auto offset = GST_READ_UINT32_BE(packet + 8);
        if (sliced ? !H264Slices::valid(index, size, offset, length)
                   : (!size || size > max_access_unit || offset >= size || offset % chunk ||
                      length - header != std::min(chunk, size - offset)))
            return;
        // A sender restart (for example after a quality or codec change)
        // begins again at a low sequence number, possibly while packets from
        // the previous session are still arriving. Treat a large backwards
        // jump as a new stream instead of stale packets, or every frame of
        // the new session would be ignored until its counter caught up.
        const auto delta = static_cast<int32_t>(number - sequence);
        if (!have_sequence || delta > 0 || delta < -64) {
            if (have_sequence) {
                if (remaining != 0)
                    incomplete.fetch_add(1, std::memory_order_relaxed);
                loss_detected = delta > 1 || (delta > 0 && remaining != 0);
                if (delta > 0)
                    missing.fetch_add(static_cast<uint64_t>(delta - 1), std::memory_order_relaxed);
            }
            have_sequence = true;
            sequence = number;
            if (auto* old = finish_jpeg())
                gst_buffer_unref(old);
            receiving_slices = sliced;
            if (sliced) {
                slices.reset();
                remaining = 1;
            } else {
                remaining = (size + chunk - 1) / chunk;
                if (!allocate_frame(size))
                    return;
                fragments.assign(remaining, false);
            }
        }
        if (number != sequence || sliced != receiving_slices || !remaining)
            return;
        if (sliced) {
            size = slices.accept(index, size, offset, packet + header, length - header, max_access_unit);
            if (!size || !allocate_frame(size))
                return;
            slices.copy_to(jpeg_map.data);
        } else {
            if (!jpeg_frame || size != jpeg_map.size || fragments[offset / chunk])
                return;
            std::memcpy(jpeg_map.data + offset, packet + header, length - header);
            fragments[offset / chunk] = true;
        }
        if (--remaining == 0) {
            complete.fetch_add(1, std::memory_order_relaxed);
            if (recording && h264_framed) {
                recording->video.write(reinterpret_cast<const char*>(jpeg_map.data), size);
                recording->times << g_get_monotonic_time() << ' ' << number << ' ' << size << '\n';
            }
            if (size > peak_jpeg.load(std::memory_order_relaxed))
                peak_jpeg.store(size, std::memory_order_relaxed);
            if (h264_framed) {
                gst_app_src_push_buffer(jpeg_input, finish_jpeg());
            } else if (htj2k_framed) {
                auto* decoded = htj2k_decoder->decode(jpeg_map.data, jpeg_map.size);
                gst_buffer_unref(finish_jpeg());
                if (decoded)
                    gst_app_src_push_buffer(jpeg_input, decoded);
                else
                    tile_decode_failures.fetch_add(1, std::memory_order_relaxed);
            } else if (tile_decoder_is_container(jpeg_map.data, jpeg_map.size) ||
                       tile_decoder_is_motion(jpeg_map.data, jpeg_map.size)) {
                apply_tiles(jpeg_map.data, jpeg_map.size, number);
                gst_buffer_unref(finish_jpeg());
            } else {
                int luma = 0, chroma = 0;
                if (deblock_steps_from_jpeg(jpeg_map.data, jpeg_map.size, &luma, &chroma)) {
                    jpeg_luma_step.store(luma, std::memory_order_relaxed);
                    jpeg_chroma_step.store(chroma, std::memory_order_relaxed);
                }
                gst_app_src_push_buffer(jpeg_input, finish_jpeg());
            }
        }
    }

    // TVT1 updates only carry changed tiles, so they are composed into a
    // persistent frame here and handed to the renderer as an I420 sample.
    void apply_tiles(const guint8* data, gsize size, uint32_t number)
    {
        if (!tile_decoder_stream_update(&tiles, data, size, number) || !tiles.frame) {
            tile_decode_failures.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        const gsize bytes = static_cast<gsize>(tiles.width) * tiles.height * 3 / 2;
        GstBuffer* buffer = gst_buffer_new_allocate(nullptr, bytes, nullptr);
        if (!buffer)
            return;
        gst_buffer_fill(buffer, 0, tiles.frame, bytes);
        // Filter the displayed copy only: the composed frame must stay
        // unfiltered or repeated updates would compound the smoothing.
        if (deblock_tiles.load(std::memory_order_relaxed)) {
            GstMapInfo map;
            if (gst_buffer_map(buffer, &map, GST_MAP_WRITE)) {
                deblock_i420(map.data, tiles.width, tiles.height, tiles.luma_steps, tiles.chroma_steps);
                gst_buffer_unmap(buffer, &map);
            }
        }
        GstCaps* caps = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "I420",
                                            "width", G_TYPE_INT, tiles.width, "height", G_TYPE_INT, tiles.height,
                                            "framerate", GST_TYPE_FRACTION, 60, 1, nullptr);
        GstSample* sample = gst_sample_new(buffer, caps, nullptr, nullptr);
        gst_caps_unref(caps);
        gst_buffer_unref(buffer);
        std::lock_guard<std::mutex> guard(tile_lock);
        if (tile_sample)
            gst_sample_unref(tile_sample);
        tile_sample = sample;
    }

    GstElement* pipeline = nullptr;
    GstAppSink* frames = nullptr;
    GstAppSrc* jpeg_input = nullptr;
    GstBus* bus = nullptr;
    GstBuffer* jpeg_frame = nullptr;
    GstMapInfo jpeg_map{};
    std::vector<bool> fragments;
    PcmPlayer pcm;
    std::atomic<unsigned short> source_ports[2]{};
    UdpTap taps[2]{};
    std::atomic<bool> deblock_tiles{false};
    std::atomic<int> jpeg_luma_step{0}, jpeg_chroma_step{0};
    std::mutex tile_lock;
    tile_decoder tiles{};
    GstSample* tile_sample = nullptr;
    guint32 sequence = 0;
    bool loss_detected = false;
    H264Slices slices;
    bool receiving_slices = false;
    unsigned int remaining = 0;
    bool have_sequence = false;
    bool h264_framed = false, htj2k_framed = false;
    guint32 max_access_unit = 0;
    struct Recording { std::ofstream video, times; };
    std::optional<Recording> recording;
    std::optional<Htj2kDecoder> htj2k_decoder;
    std::atomic<uint64_t> video_bytes{0}, audio_bytes{0}, complete{0}, incomplete{0}, missing{0}, peak_jpeg{0};
    std::atomic<uint64_t> tile_decode_failures{0};
};

// Saved codec IDs index both the format menu and Sender::start.
// ID 0 is reserved for the retired hardware path. Keep the indices stable.
bool is_jpeg_codec(int codec)
{
    return (codec >= 1 && codec <= 5) || codec == mjpeg_1440p_codec;
}

struct ColorProfile {
    const char* label;
    SDL_Colorspace colorspace;
};

// The first two IDs match the legacy full-range checkbox's saved values.
constexpr std::array color_profiles{
    ColorProfile{"BT.709 limited (SDR)", SDL_COLORSPACE_BT709_LIMITED},
    ColorProfile{"BT.709 full (SDR)", SDL_COLORSPACE_BT709_FULL},
    ColorProfile{"BT.601 limited (SDR)", SDL_COLORSPACE_BT601_LIMITED},
    ColorProfile{"BT.601 full (SDR)", SDL_COLORSPACE_BT601_FULL},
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

    // deblock_steps holds the luma and chroma quantizer steps for deblock.h;
    // {0, 0} leaves the frame unfiltered.
    bool update(SDL_Renderer* renderer, GstSample* sample, SDL_Colorspace color_space,
                std::pair<int, int> deblock_steps = {0, 0})
    {
        GstVideoInfo info;
        if (!gst_video_info_from_caps(&info, gst_sample_get_caps(sample)) ||
            GST_VIDEO_INFO_FORMAT(&info) != GST_VIDEO_FORMAT_I420)
            return false;

        const int new_width = GST_VIDEO_INFO_WIDTH(&info);
        const int new_height = GST_VIDEO_INFO_HEIGHT(&info);
        if (!value || width != new_width || height != new_height || colorspace != color_space) {
            clear();
            width = new_width;
            height = new_height;
            colorspace = color_space;
            const auto props = SDL_CreateProperties();
            SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER, SDL_PIXELFORMAT_IYUV);
            SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_ACCESS_NUMBER, SDL_TEXTUREACCESS_STREAMING);
            SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, width);
            SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, height);
            SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_COLORSPACE_NUMBER,
                                  colorspace);
            value = SDL_CreateTextureWithProperties(renderer, props);
            SDL_DestroyProperties(props);
            if (!value)
                return false;
        }

        GstVideoFrame frame{};
        if (!gst_video_frame_map(&frame, &info, gst_sample_get_buffer(sample), GST_MAP_READ))
            return false;
        const Uint8* planes[3];
        int strides[3];
        for (int i = 0; i < 3; ++i) {
            planes[i] = static_cast<const Uint8*>(GST_VIDEO_FRAME_PLANE_DATA(&frame, i));
            strides[i] = GST_VIDEO_FRAME_PLANE_STRIDE(&frame, i);
        }
        if (deblock_steps.first > 0 && width % 2 == 0 && height % 2 == 0) {
            // Copy into a packed I420 frame, then filter it with uniform steps.
            const size_t luma = static_cast<size_t>(width) * height;
            filtered.resize(luma * 3 / 2);
            Uint8* out = filtered.data();
            for (int i = 0; i < 3; ++i) {
                const int w = i ? width / 2 : width, h = i ? height / 2 : height;
                for (int y = 0; y < h; ++y)
                    std::memcpy(out + static_cast<size_t>(y) * w, planes[i] + static_cast<std::ptrdiff_t>(y) * strides[i], w);
                planes[i] = out;
                strides[i] = w;
                out += static_cast<size_t>(w) * h;
            }
            const size_t cells = static_cast<size_t>((width + 15) / 16) * ((height + 15) / 16);
            luma_steps.assign(cells, static_cast<Uint8>(std::min(deblock_steps.first, 255)));
            chroma_steps.assign(cells, static_cast<Uint8>(std::min(deblock_steps.second, 255)));
            deblock_i420(filtered.data(), width, height, luma_steps.data(), chroma_steps.data());
        }

        // Sample the luma to tell new pictures from repeats, which still differ
        // slightly after lossy coding.
        uint64_t difference = 0;
        size_t count = 0;
        samples.resize(static_cast<size_t>(width / 8 + 1) * (height / 8 + 1));
        for (int y = 4; y < height; y += 8)
            for (int x = 4; x < width; x += 8, ++count) {
                const Uint8 pixel = planes[0][static_cast<std::ptrdiff_t>(y) * strides[0] + x];
                difference += std::abs(pixel - samples[count]);
                samples[count] = pixel;
            }
        change = count ? static_cast<double>(difference) / count : 0;

        const bool uploaded = SDL_UpdateYUVTexture(value, nullptr, planes[0], strides[0], planes[1], strides[1],
                                                   planes[2], strides[2]);
        gst_video_frame_unmap(&frame);
        return uploaded;
    }

    SDL_Texture* value = nullptr;
    int width = 0;
    int height = 0;
    double change = 0;  // mean luma difference from the previous picture
    SDL_Colorspace colorspace = SDL_COLORSPACE_UNKNOWN;

private:
    std::vector<Uint8> samples, filtered, luma_steps, chroma_steps;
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
    int color_profile = 0;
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
                    >> settings.mjpeg_audio_offset >> settings.audio >> settings.color_profile &&
                settings.color_profile >= 0 && settings.color_profile < static_cast<int>(color_profiles.size()) &&
                settings.input >= 0 && settings.input <= 4 &&
                settings.bitrate >= 1 && settings.bitrate <= max_bitrate(settings.codec) &&
                settings.quality >= 1 && settings.quality <= 100 &&
                settings.codec >= 0 && settings.codec <= mjpeg_1440p_codec &&
                settings.resolution >= 0 && settings.resolution <= 1 &&
                (settings.codec < 2 ? settings.resolution <= settings.codec : settings.resolution == 1) &&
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
                 << ' ' << settings.mjpeg_audio_offset << ' ' << settings.audio << ' ' << settings.color_profile;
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

std::array<std::string, 5> hdmi_inputs(const char* log = input_log_name, int* current = nullptr)
{
    std::array<std::string, 5> result = {"Current input", "HDMI 1", "HDMI 2", "HDMI 3", "HDMI 4"};
    std::ifstream file(log);
    for (std::string line; std::getline(file, line);) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        std::istringstream row(line);
        std::string tag, port, label, devices, state;
        std::getline(row, tag, '\t');
        std::getline(row, port, '\t');
        if (current && tag == "TV_CURRENT" && port.size() == 1 && port[0] >= '0' && port[0] <= '4')
            *current = port[0] - '0';
        if (tag != "TV_INPUT" || port.size() != 1 || port[0] < '1' || port[0] > '4')
            continue;
        std::getline(row, label, '\t');
        std::getline(row, devices, '\t');
        std::getline(row, state, '\t');
        auto& name = result[port[0] - '0'];
        if (!label.empty() && label != name) {
            if (current)
                name = label + " (" + name + ")";
            else
                name += " - " + label;
        }
        if (!devices.empty())
            name += " (" + devices + ")";
        if (state == "unplugged" || state == "no signal")
            name += " [" + state + "]";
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
std::string helper_error(const char* log, const std::string& fallback)
{
    std::ifstream input(log);
    std::string result = fallback;
    const std::string prefix = "TV Stream: ";
    for (std::string line; std::getline(input, line);)
        if (line.compare(0, prefix.size(), prefix) == 0)
            result = line.substr(prefix.size());
    return result;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc < 2 || argc > 3) {
        std::fprintf(stderr, "Usage: tv-stream-desktop /path/to/tv-stream-connect [TV_IP]\n");
        return 2;
    }
    const std::string launcher = std::filesystem::absolute(argv[1]).string();
    const bool paired_mode = std::getenv("TVSTREAM_PAIRED") != nullptr;
    // Only the paired helper supplies authenticated media over loopback.
    if (!paired_mode) {
        std::fprintf(stderr, "tv-stream-desktop runs only with the paired client "
                             "(TVSTREAM_PAIRED=1); use tools/dev/desktop.sh run-paired.\n");
        return 2;
    }
    const bool direct_mjpeg = paired_mode || std::getenv("TVSTREAM_DIRECT_MJPEG") != nullptr;
    const char* x264_transport = std::getenv("X264_TRANSPORT");
    const bool x264_mpegts = x264_transport && std::strcmp(x264_transport, "mpegts") == 0;
    const auto use_mpegts = [x264_mpegts](int codec) {
        return x264_mpegts && (codec == x264_30_codec || codec == x264_60_codec);
    };
    // The desktop receiver and sender must use the same UDP port.
    const std::string listen_port = std::to_string(port);
    setenv("STREAM_PORT", listen_port.c_str(), 1);
    setenv("TVSTREAM_H264_SLICES", "1", 0);
    auto saved_tvs = load_tvs();
    std::array<char, 64> address{};
    const std::string initial_address = argc == 3 ? argv[2] :
        (saved_tvs.empty() ? "" : saved_tvs.front().address);
    std::snprintf(address.data(), address.size(), "%s", initial_address.c_str());

    std::signal(SIGINT, interrupt);
    std::signal(SIGTERM, interrupt);
    std::signal(SIGPIPE, SIG_IGN);
    gst_init(nullptr, nullptr);
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::fprintf(stderr, "SDL: %s\n", SDL_GetError());
        return 1;
    }
    SDL_Window* window = SDL_CreateWindow("TV Stream", 1110, 690,
        SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    SDL_Renderer* renderer = window ? create_video_renderer(window) : nullptr;
    if (!renderer) {
        std::fprintf(stderr, "SDL: %s\n", SDL_GetError());
        if (window)
            SDL_DestroyWindow(window);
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
    auto& style = ImGui::GetStyle();
    style.WindowPadding = ImVec2(14, 12);
    if (paired_mode) {
        style.FrameRounding = 5.0f;
        style.FramePadding = ImVec2(9, 6);
        style.ItemSpacing = ImVec2(10, 8);
        style.Colors[ImGuiCol_Button] = ImVec4(0.17f, 0.23f, 0.28f, 1.0f);
        style.Colors[ImGuiCol_ButtonHovered] = ImVec4(0.21f, 0.32f, 0.37f, 1.0f);
    }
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
        Sender pointer_sender;
        Uint64 pointer_retry_at = 0;
        Sender panel;
        Sender input_query;
        Sender hdmi_query;
        Sender hdmi_switch;
        Sender button_sender;
        Sender report_sender;
        std::string report_status;
        std::deque<std::string> button_queue;
        std::string button_error;
        std::string button_address;
        Sender pairing;
        Sender discovery;
        Sender known;
        Sender connection;
        Receiver receiver;
        VideoTexture texture;
        VideoUpscaler upscaler(renderer);
        VideoTexture nis_texture;
#ifdef TVSTREAM_RIFE
        RifeInterpolator rife;
        bool rife_enabled = false;
        uint64_t generated_frames = 0;
        double generated_fps = 0;
#endif
        int upscale_mode = 0;
        bool running = true;
        bool fullscreen = false;
        bool deblock = true; // quantizer-aware, so high-quality frames are barely touched
        bool gpu_deblock = upscaler.deblock_available();
        bool record = false;
        StreamSettings defaults;
        defaults.resolution = defaults.codec = 1;
        // New TVs start on adaptive tiles, the recommended 1080p60 format,
        // with the quality slider as its ceiling.
        if (direct_mjpeg) {
            defaults.codec = 5;
            defaults.quality = 80;
        }
        auto settings = defaults;
        auto& [input, bitrate, quality, resolution, codec, audio_offset,
               mjpeg_audio_offset, audio, color_profile] = settings;
        const std::array<std::string, 5> default_inputs =
            {"Current input", "HDMI 1", "HDMI 2", "HDMI 3", "HDMI 4"};
        auto inputs = default_inputs;
        auto remote_inputs = default_inputs;
        int current_hdmi = -1;
        int switching_hdmi = 0;
        bool hdmi_recovery = false;
        bool open_hdmi_recovery = false;
        Uint64 next_hdmi_refresh = 0;
        std::string hdmi_query_address;
        std::string hdmi_command_address;
        std::string hdmi_status_error;
        std::string hdmi_switch_error;
        std::array<char, 128> label{};
        std::string input_query_address;
        std::string input_status;
        std::array<char, 128> pairing_words{};
        std::string pairing_status;
        std::string pairing_address;
        std::string discovery_status;
        std::vector<std::pair<std::string, std::string>> discovered_tvs;
        std::vector<std::string> paired_tvs;
        bool checking_pairings = paired_mode;
        bool setup_open = paired_mode;
        bool manual_address = argc == 3;
        bool discovery_started = false;
        std::string connection_address;
        std::string connection_status;
        bool connection_failed = false;
        std::string profile_status;
        bool saved_this_stream = false;
        const char* legacy_formats[] = {"720p60 - H.264 (TV hardware)",
                                 "720p60 - Motion JPEG (libjpeg-turbo)",
                                 "1080p60 - Motion JPEG (libjpeg-turbo)"};
        const char* direct_formats[] = {"720p60 - H.264 (TV hardware)",
                                       "1080p60 - MJPEG (fixed quality)",
                                       "1080p60 - MJPEG (adaptive quality)",
                                       "1080p60 - MJPEG (optimized Huffman)",
                                       "1080p60 - MJPEG tiles (changed regions)",
                                       "1080p60 - MJPEG tiles, adaptive (recommended)",
                                       "1080p30 - H.264 (TV software x264)",
                                       "1080p60 target - HTJ2K (experimental)",
                                       "1080p60 target - H.264 (TV software x264)",
                                       "1080p60 - H.264 (TV GPU, experimental)",
                                       "1440p30 - H.264 (TV software x264, experimental)",
                                       "1440p30 - MJPEG (adaptive, experimental)"};
        StreamSettings running_settings;
        bool restart_stream = false;
        int pointer_x = 0;
        int pointer_y = 0;
        // The arrow over the video fades out after this long without movement.
        constexpr Uint64 pointer_hide_after_ms = 5000;
        constexpr Uint64 pointer_fade_ms = 300;
        Uint64 pointer_moved_at = 0;
        std::optional<Uint64> startup_at;
        Uint64 stable_video_since = 0;
        std::string error;
        std::string panel_status;
        bool panel_requested_on = true;
        std::string panel_request_address;
        std::set<std::string> panels_off;
        Uint64 last_draw = 0;
        Uint64 last_log_refresh = 0;
        Uint64 last_diagnostics = 0;
        Uint64 last_frame_at = 0;
        Uint64 freeze_report_at = 0;
        Uint64 previous_loop_at = 0;
        Receiver::Counters previous{};
        uint64_t presented = 0, changed = 0;
        std::vector<double> changes;
        double video_mbps = 0, audio_mbps = 0, preview_fps = 0, complete_fps = 0, changed_fps = 0;
        std::string logs;
        std::string network_route;
        std::string sender_stats;
        std::string adaptive_stats;
        bool show_log = false;

        auto find_tv = [&](const std::string& name) {
            return std::find_if(saved_tvs.begin(), saved_tvs.end(), [&](const SavedTv& tv) {
                return tv.address == address.data() && tv.label == name;
            });
        };
        auto load_profile = [&](const SavedTv& tv) {
            std::snprintf(label.data(), label.size(), "%s", tv.label.c_str());
            settings = tv.settings.value_or(defaults);
            if (paired_mode && codec == 0)
                settings = defaults;
            if (direct_mjpeg && codec != 0)
                resolution = 1;
            if (!direct_mjpeg && codec > 1) {
                codec = 1;
                bitrate = std::min(bitrate, 40);
            }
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
        const auto request_hdmi_status = [&]() {
            if (hdmi_query.active() || hdmi_switch.active() || !valid_address(address.data()))
                return;
            hdmi_query_address = address.data();
            next_hdmi_refresh = SDL_GetTicks() + 500;
            if (!hdmi_query.hdmi_status(launcher, hdmi_query_address, hdmi_status_log_name))
                hdmi_status_error = hdmi_query.error();
        };
        const auto reset_hdmi_controls = [&]() {
            remote_inputs = default_inputs;
            current_hdmi = -1;
            hdmi_status_error.clear();
            hdmi_switch_error.clear();
            request_hdmi_status();
        };
        const auto switch_input = [&](int port) {
            if (port == current_hdmi || hdmi_switch.active() || !valid_address(address.data()))
                return;
            hdmi_command_address = address.data();
            switching_hdmi = port;
            hdmi_switch_error.clear();
            if (!hdmi_switch.set_hdmi(launcher, hdmi_command_address, port, hdmi_switch_log_name))
                hdmi_switch_error = hdmi_switch.error();
        };
        // Remote buttons run one helper at a time; a short queue absorbs
        // quick repeated clicks.
        const auto press_button = [&](const char* name) {
            if (!valid_address(address.data()) || button_queue.size() >= 3)
                return;
            button_queue.emplace_back(name);
        };
        const auto render_hdmi_controls = [&]() {
            if (current_hdmi > 0)
                ImGui::TextWrapped("Current input: %s", remote_inputs[current_hdmi].c_str());
            else if (current_hdmi == 0)
                ImGui::TextUnformatted("Current input: No HDMI input");
            else
                ImGui::TextUnformatted("Current input: Unknown");

            ImGui::TextUnformatted("Change HDMI input");
            ImGui::SetNextItemWidth(315);
            const bool reading_labels = current_hdmi < 0 && hdmi_query.active() && hdmi_status_error.empty();
            ImGui::BeginDisabled(hdmi_switch.active() || reading_labels);
            const char* selected = switching_hdmi > 0 && hdmi_switch.active()
                ? remote_inputs[switching_hdmi].c_str()
                : reading_labels ? "Reading input labels…"
                : current_hdmi > 0 ? remote_inputs[current_hdmi].c_str() : "Choose HDMI input";
            if (ImGui::BeginCombo("##remote-input", selected)) {
                for (int port = 1; port < static_cast<int>(remote_inputs.size()); ++port) {
                    ImGui::PushID(port);
                    if (ImGui::Selectable(remote_inputs[port].c_str(), port == current_hdmi))
                        switch_input(port);
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
            ImGui::EndDisabled();
            if (hdmi_switch.active())
                ImGui::TextDisabled("Switching to HDMI %d…", switching_hdmi);
            if (!hdmi_status_error.empty())
                ImGui::TextWrapped("%s", hdmi_status_error.c_str());
            if (!hdmi_switch_error.empty() && hdmi_switch_error != hdmi_status_error)
                ImGui::TextWrapped("%s", hdmi_switch_error.c_str());
        };
        auto address_changed = [&](Uint64 delay) {
            inputs = default_inputs;
            input_status.clear();
            pairing_status.clear();
            profile_status.clear();
            input_refresh_at.reset();
            if (!paired_mode && valid_address(address.data()))
                input_refresh_at = SDL_GetTicks() + delay;
        };
        const auto initial_profile = std::find_if(saved_tvs.begin(), saved_tvs.end(),
            [&](const SavedTv& tv) { return tv.address == address.data(); });
        address_changed(0);
        if (initial_profile != saved_tvs.end())
            load_profile(*initial_profile);

        const auto is_paired = [&](const std::string& ip) {
            return std::find(paired_tvs.begin(), paired_tvs.end(), ip) != paired_tvs.end();
        };
        const auto select_tv = [&](const std::string& ip) {
            std::snprintf(address.data(), address.size(), "%s", ip.c_str());
            address_changed(0);
            error.clear();
            settings = defaults;
            label.fill('\0');
            const auto profile = std::find_if(saved_tvs.begin(), saved_tvs.end(),
                [&](const SavedTv& tv) { return tv.address == ip; });
            if (profile != saved_tvs.end())
                load_profile(*profile);
        };
        const auto start_discovery = [&]() {
            discovery_started = true;
            discovered_tvs.clear();
            discovery_status = discovery.discover(launcher, discovery_log_name)
                ? "Looking for TVs…" : discovery.error();
        };
        if (paired_mode && !known.known_tvs(launcher, known_log_name)) {
            checking_pairings = false;
            pairing_status = known.error();
        }

        auto toggle_fullscreen = [&]() {
            if (SDL_SetWindowFullscreen(window, !fullscreen))
                fullscreen = !fullscreen;
        };
        // TV report: read-only facts about the TV for diagnosing other models.
        auto start_report = [&](bool hw_encoder) {
            std::error_code failed;
            std::filesystem::create_directories("reports", failed);
            report_status = report_sender.tv_report(launcher, address.data(), hw_encoder, "reports", report_log_name)
                ? "Making the TV report…" : report_sender.error();
        };
        auto request_panel = [&](bool on) {
            panel_requested_on = on;
            panel_request_address = address.data();
            if (panel.set_panel(launcher, address.data(), on, panel_log_name))
                panel_status = "Sending panel command...";
            else
                panel_status = panel.error();
        };
        auto start_recording = [&]() {
            std::error_code failed;
            std::filesystem::create_directories("recordings", failed);
            char name[64];
            const std::time_t now = std::time(nullptr);
            std::strftime(name, sizeof(name), "%Y%m%d-%H%M%S", std::localtime(&now));
            const char* encoder = codec == gpu_h264_codec ? "gpu" : codec == x264_30_codec ? "x264-30" :
                                  codec == x264_1440p_codec ? "x264-1440p30" : "x264-60";
            return receiver.record_to(std::filesystem::path("recordings") /
                                      (std::string(name) + '-' + encoder + '-' + std::to_string(bitrate) + "M.h264"));
        };
        auto start_stream = [&]() {
#ifdef TVSTREAM_RIFE
            rife.reset();
            generated_frames = 0;
            generated_fps = 0;
#endif
            running_settings = settings;
            error.clear();
            saved_this_stream = false;
            previous = {};
            presented = changed = 0;
            changes.clear();
            video_mbps = audio_mbps = preview_fps = complete_fps = changed_fps = 0;
            network_route.clear();
            logs.clear();
            sender_stats.clear();
            adaptive_stats.clear();
            last_diagnostics = SDL_GetTicks();
            last_log_refresh = last_diagnostics;
            last_frame_at = freeze_report_at = 0;
            stable_video_since = 0;
            const bool stream_audio = audio;
            // Paired playback automatically follows HDMI/TV UI availability.
            const char* source = paired_mode ? "auto" : nullptr;
            // Paired audio travels separately from video for every codec.
            const bool immediate_pcm = stream_audio && direct_mjpeg;
            const auto h264_transport = is_software_h264_codec(codec)
                ? (use_mpegts(codec) ? H264Transport::SoftwareMpegTs : H264Transport::Framed)
                : H264Transport::HardwareMpegTs;
            if (!receiver.start(stream_audio, is_jpeg_codec(codec) ? mjpeg_audio_offset : audio_offset,
                                is_jpeg_codec(codec), immediate_pcm, h264_transport, codec == htj2k_codec,
                                true, is_1440p_codec(codec))) {
                error = receiver.error;
                receiver.error.clear();
            } else if (record && h264_transport == H264Transport::Framed && !start_recording()) {
                error = "Could not create a recording in the recordings folder.";
                receiver.stop();
            } else if (!sender.start(launcher, address.data(), paired_mode ? 0 : input, bitrate, stream_audio,
                                     codec, resolution == 1, quality, immediate_pcm,
                                     paired_mode ? source : nullptr, log_name)) {
                error = sender.error();
                receiver.stop();
            } else {
                receiver.allow_sources(sender.media_port(0), sender.media_port(1));
                if (paired_mode)
                    pointer_sender.start_pointer(launcher, address.data(), "tv-stream-pointer.log");
                pointer_x = pointer_y = 0;
                startup_at = SDL_GetTicks();
            }
        };
        auto stop_stream = [&]() {
            startup_at.reset();
#ifdef TVSTREAM_RIFE
            rife.reset();
#endif
            sender.stop();
            pointer_sender.stop();
            receiver.stop();
            texture.clear();
            nis_texture.clear();
        };
        auto apply_stream_changes = [&]() {
            if (!sender.active() || sender.stopping())
                return;
            restart_stream = true;
            stop_stream();
        };
        while (running && !interrupted) {
            const auto loop_at = SDL_GetTicks();
            if (sender.active() && previous_loop_at && loop_at - previous_loop_at >= 1000)
                std::ofstream("tv-stream-client.log", std::ios::app)
                    << "UI loop gap " << loop_at - previous_loop_at << " ms\n";
            previous_loop_at = loop_at;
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
            pointer_sender.poll();
            // The pointer helper exits if its connection drops; reconnect while
            // the stream runs.
            if (paired_mode && sender.active() && !sender.stopping() && !pointer_sender.active() &&
                SDL_GetTicks() >= pointer_retry_at) {
                pointer_retry_at = SDL_GetTicks() + 2000;
                pointer_sender.start_pointer(launcher, address.data(), "tv-stream-pointer.log");
                pointer_x = pointer_y = 0;
            }
            known.poll();
            if (checking_pairings && !known.active()) {
                checking_pairings = false;
                std::ifstream found(known_log_name);
                for (std::string ip; std::getline(found, ip);)
                    if (valid_address(ip.c_str()))
                        paired_tvs.push_back(std::move(ip));
                if (is_paired(address.data())) {
                    setup_open = false;
                } else if (argc != 3 && !paired_tvs.empty()) {
                    select_tv(paired_tvs.front());
                    setup_open = false;
                } else if (!manual_address) {
                    select_tv("");
                }
                if (!known.error().empty())
                    pairing_status = known.error();
            }
            if (setup_open && !checking_pairings && !discovery_started && !discovery.active())
                start_discovery();
            const bool pair_was_active = pairing.active();
            pairing.poll();
            if (pair_was_active && !pairing.active() && pairing_address == address.data()) {
                if (pairing.error().empty()) {
                    if (!is_paired(pairing_address))
                        paired_tvs.push_back(pairing_address);
                    remember_tv();
                    pairing_status.clear();
                    connection_address.clear();
                    setup_open = false;
                } else {
                    std::ifstream result(pair_log_name);
                    if (!std::getline(result, pairing_status) || pairing_status.empty())
                        pairing_status = pairing.error();
                }
            }
            const bool connection_was_active = connection.active();
            connection.poll();
            if (paired_mode && !setup_open && !connection.active()) {
                if (connection_address != address.data() && valid_address(address.data())) {
                    connection_address = address.data();
                    connection_failed = !connection.check_connection(launcher, connection_address, connection_log_name);
                    connection_status = connection_failed ? connection.error() : "Checking TV connection…";
                } else if (connection_was_active) {
                    connection_failed = !connection.error().empty();
                    if (connection_failed) {
                        connection_status = helper_error(connection_log_name, connection.error());
                    } else {
                        connection_status = "Connected to TV";
                    }
                }
            }
            const bool discovery_was_active = discovery.active();
            discovery.poll();
            if (discovery_was_active && !discovery.active()) {
                std::ifstream found(discovery_log_name);
                for (std::string row; std::getline(found, row);) {
                    const auto delimiter = row.find('\t');
                    const auto ip = row.substr(0, delimiter);
                    if (!valid_address(ip.c_str()))
                        continue;
                    const auto match = std::find_if(discovered_tvs.begin(), discovered_tvs.end(),
                        [&](const auto& tv) { return tv.first == ip; });
                    if (match == discovered_tvs.end())
                        discovered_tvs.emplace_back(ip, delimiter == std::string::npos ? ip : row.substr(delimiter + 1));
                }
                discovery_status = discovery.error();
                if (discovery_status.empty() && discovered_tvs.empty())
                    discovery_status = "No TV Stream devices found. Enter the address shown on the TV.";
            }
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
            const bool hdmi_query_was_active = hdmi_query.active();
            hdmi_query.poll();
            if (hdmi_query_was_active && !hdmi_query.active() && hdmi_query_address == address.data() &&
                !hdmi_switch.active()) {
                if (hdmi_query.error().empty()) {
                    current_hdmi = -1;
                    remote_inputs = hdmi_inputs(hdmi_status_log_name, &current_hdmi);
                    hdmi_status_error.clear();
                } else {
                    current_hdmi = -1;
                    hdmi_status_error = helper_error(hdmi_status_log_name, hdmi_query.error());
                }
            }
            const bool button_was_active = button_sender.active();
            button_sender.poll();
            if (button_was_active && !button_sender.active() && !button_sender.error().empty())
                button_error = helper_error(button_log_name, button_sender.error());
            // A running pointer stream sends buttons without a new connection.
            while (!button_queue.empty() && pointer_sender.active() && !pointer_sender.stopping() &&
                   pointer_sender.pointer_button(button_queue.front()))
                button_queue.pop_front();
            if (!button_sender.active() && !button_queue.empty()) {
                button_address = address.data();
                if (button_sender.press_button(launcher, button_address, button_queue.front(), button_log_name))
                    button_error.clear();
                else
                    button_error = button_sender.error();
                button_queue.pop_front();
            }
            const bool hdmi_switch_was_active = hdmi_switch.active();
            hdmi_switch.poll();
            if (hdmi_switch_was_active && !hdmi_switch.active() && hdmi_command_address == address.data()) {
                if (hdmi_switch.error().empty()) {
                    current_hdmi = switching_hdmi;
                    next_hdmi_refresh = 0;
                } else {
                    hdmi_switch_error = helper_error(hdmi_switch_log_name, hdmi_switch.error());
                }
                switching_hdmi = 0;
            }
            if (hdmi_recovery && SDL_GetTicks() >= next_hdmi_refresh)
                request_hdmi_status();
            const bool report_was_active = report_sender.active();
            report_sender.poll();
            if (report_was_active && !report_sender.active()) {
                std::ifstream file(report_log_name);
                const std::string log{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
                const std::string saved = last_log_line(log, "REPORT_SAVED\t");
                report_status = report_sender.error().empty() && !saved.empty()
                    ? "Saved " + saved.substr(sizeof("REPORT_SAVED\t") - 1) + ". Read it before sharing it."
                    : helper_error(report_log_name, report_sender.error().empty()
                          ? "The TV report was not saved. See tv-stream-report.log." : report_sender.error());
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
                restart_stream = false;
                stop_stream();
            }
            if (was_active && !sender.active()) {
                if (!sender.error().empty()) {
                    const std::string detail = paired_mode ? last_log_line(log_tail(), "TV Stream: ") : "";
                    error = detail.empty() ? sender.error() : detail.substr(sizeof("TV Stream: ") - 1);
                } else if (startup_at) {
                    error = "The TV sender stopped before video was ready. See Sender log for details.";
                }
                if (paired_mode && !sender.error().empty() &&
                    (error == "No current HDMI input to capture." || error == "Could not configure HDMI capture." ||
                     error.compare(0, sizeof("No signal on HDMI ") - 1, "No signal on HDMI ") == 0)) {
                    restart_stream = false;
                    open_hdmi_recovery = true;
                }
                stop_stream();
                if (restart_stream && running && !interrupted) {
                    restart_stream = false;
                    start_stream();
                } else if (fullscreen) {
                    toggle_fullscreen();
                }
            }

            bool updated = false;
            GstSample* frame = receiver.take_frame();
#ifdef TVSTREAM_RIFE
            bool generated = false;
            if (rife_enabled && running_settings.codec == x264_30_codec && sender.active() && !sender.stopping())
                frame = rife.take(frame, SDL_GetTicksNS(), generated);
#endif
            if (frame) {
                // Tile frames arrive already deblocked with per-tile strengths;
                // whole-frame JPEGs are filtered here from their own tables.
                const bool tile_codec = running_settings.codec == 4 || running_settings.codec == 5;
                receiver.set_deblock(deblock && tile_codec);
                std::pair<int, int> steps = deblock && is_jpeg_codec(running_settings.codec) && !tile_codec
                    ? receiver.jpeg_steps() : std::pair<int, int>{0, 0};
                if (gpu_deblock && !upscaler.deblock_available() && running_settings.codec == gpu_h264_codec)
                    steps = {28, 28};
                updated = texture.update(renderer, frame, color_profiles[color_profile].colorspace, steps);
                if (updated && upscale_mode == static_cast<int>(UpscaleMode::Nis)) {
                    auto* nis_renderer = upscaler.nis_input_renderer();
                    if (nis_renderer && !nis_texture.update(nis_renderer, frame, color_profiles[color_profile].colorspace,
                                                            steps))
                        nis_texture.clear();
                } else {
                    nis_texture.clear();
                }
                gst_sample_unref(frame);
#ifdef TVSTREAM_RIFE
                if (updated && generated)
                    ++generated_frames;
#endif
                if (updated && !saved_this_stream) {
                    remember_tv();
                    saved_this_stream = true;
                    if (paired_mode) {
                        connection.stop();
                        connection_failed = false;
                        connection_status = "Connected to TV";
                    }
                }
                if (!updated) {
                    error = std::string("Could not display the decoded frame. ") + SDL_GetError();
                    stop_stream();
                }
            }
            const Uint64 now = SDL_GetTicks();
            if (updated) {
                changed += texture.change >= 0.5;
                if (running_settings.codec == gpu_h264_codec)
                    changes.push_back(texture.change);
            }
            if (sender.active() && !sender.stopping()) {
                if (startup_at) {
                    // A sender can briefly deliver frames while capture is still settling.
                    if (now - last_frame_at >= startup_video_gap_ms)
                        stable_video_since = 0;
                    if (updated) {
                        if (!stable_video_since)
                            stable_video_since = now;
                        if (now - stable_video_since >= startup_video_window_ms) {
                            if (running_settings.audio)
                                receiver.unmute_audio();
                            startup_at.reset();
                        }
                    }
                    if (startup_at && now - *startup_at >= startup_timeout_ms) {
                        error = "Timed out waiting for steady TV video. See Sender log for details.";
                        stop_stream();
                        updated = false;
                    }
                }
                if (updated) {
                    if (freeze_report_at)
                        std::ofstream("tv-stream-client.log", std::ios::app)
                            << "Video recovered after " << now - last_frame_at << " ms\n";
                    last_frame_at = now;
                    freeze_report_at = 0;
                } else if (last_frame_at && now - last_frame_at >= 2000 &&
                           (!freeze_report_at || now - freeze_report_at >= 5000)) {
                    const auto current = receiver.counters();
                    std::ofstream("tv-stream-client.log", std::ios::app)
                        << "No new video for " << now - last_frame_at << " ms, UI loop running"
                        << ", video_bytes=" << current.video_bytes << ", complete=" << current.complete
                        << ", incomplete=" << current.incomplete << ", missing=" << current.missing
                        << ", tile_decode_failures=" << current.tile_decode_failures << '\n';
                    freeze_report_at = now;
                }
            }
            if (updated && !startup_at)
                ++presented;
            if (sender.active() && !sender.stopping() && now - last_diagnostics >= 1000) {
                const auto current = receiver.counters();
                const double seconds = (now - last_diagnostics) / 1000.0;
                video_mbps = (current.video_bytes - previous.video_bytes) * 8.0 / seconds / 1000000;
                audio_mbps = (current.audio_bytes - previous.audio_bytes) * 8.0 / seconds / 1000000;
                complete_fps = (current.complete - previous.complete) / seconds;
                preview_fps = presented / seconds;
                changed_fps = changed / seconds;
                if (!changes.empty()) {
                    std::sort(changes.begin(), changes.end());
                    std::ofstream log("tv-stream-client.log", std::ios::app);
                    log << "GPU H.264 client: complete=" << complete_fps << " preview=" << preview_fps
                        << " changed=" << changed_fps << " change p25/p50/p75=" << changes[changes.size() / 4] << '/'
                        << changes[changes.size() / 2] << '/' << changes[changes.size() * 3 / 4]
                        << " mbps=" << video_mbps << " incomplete=" << current.incomplete - previous.incomplete
                        << " missing=" << current.missing - previous.missing << '\n';
                    changes.clear();
                }
                if (is_1440p_codec(running_settings.codec)) {
                    std::ofstream log("tv-stream-client.log", std::ios::app);
                    log << (running_settings.codec == mjpeg_1440p_codec ? "1440p MJPEG client: " : "1440p H.264 client: ")
                        << texture.width << 'x' << texture.height
                        << " complete=" << complete_fps << " preview=" << preview_fps
                        << " incomplete=" << current.incomplete - previous.incomplete
                        << " missing=" << current.missing - previous.missing << '\n';
                }
#ifdef TVSTREAM_RIFE
                generated_fps = generated_frames / seconds;
                generated_frames = 0;
#endif
                previous = current;
                presented = changed = 0;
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
                const auto stats = last_log_line(logs, running_settings.codec == gpu_h264_codec ? "GPU H.264: "
                                                                                               : "MJPEG received=");
                if (!stats.empty())
                    sender_stats = stats;
                if (running_settings.codec == 2 || running_settings.codec == 5 || running_settings.codec == mjpeg_1440p_codec) {
                    const auto quality_line = last_log_line(logs, "Adaptive JPEG quality=");
                    if (!quality_line.empty())
                        adaptive_stats = quality_line;
                }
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
                if (ImGui::IsWindowAppearing() && paired_mode && valid_address(address.data()))
                    reset_hdmi_controls();
                ImGui::BeginDisabled(!paired_mode || !valid_address(address.data()));
                if (ImGui::MenuItem("Home"))
                    press_button("HOME");
                if (ImGui::MenuItem("Back"))
                    press_button("BACK");
                if (ImGui::BeginMenu("Input")) {
                    if (current_hdmi < 0 && hdmi_query.active())
                        ImGui::TextDisabled("Reading input labels…");
                    for (int port = 1; port < static_cast<int>(remote_inputs.size()); ++port) {
                        ImGui::PushID(port);
                        if (ImGui::MenuItem(remote_inputs[port].c_str(), nullptr, port == current_hdmi,
                                            !hdmi_switch.active()))
                            switch_input(port);
                        ImGui::PopID();
                    }
                    if (hdmi_switch.active())
                        ImGui::TextDisabled("Switching to HDMI %d…", switching_hdmi);
                    if (!hdmi_switch_error.empty())
                        ImGui::TextDisabled("%s", hdmi_switch_error.c_str());
                    ImGui::EndMenu();
                }
                if (ImGui::BeginMenu("TV report")) {
                    ImGui::BeginDisabled(report_sender.active() || sender.active());
                    if (ImGui::MenuItem("Save TV report"))
                        start_report(false);
                    if (ImGui::MenuItem("Save TV report with hardware encoder details"))
                        start_report(true);
                    ImGui::EndDisabled();
                    if (sender.active())
                        ImGui::TextDisabled("Stop the stream to make a TV report.");
                    if (!report_status.empty())
                        ImGui::TextDisabled("%s", report_status.c_str());
                    ImGui::EndMenu();
                }
                if (ImGui::BeginMenu("Volume")) {
                    if (ImGui::MenuItem("Volume up"))
                        press_button("VOLUMEUP");
                    if (ImGui::MenuItem("Volume down"))
                        press_button("VOLUMEDOWN");
                    if (ImGui::MenuItem("Mute"))
                        press_button("MUTE");
                    ImGui::EndMenu();
                }
                ImGui::EndDisabled();
                if (!button_error.empty())
                    ImGui::TextDisabled("%s", button_error.c_str());
                ImGui::Separator();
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
                if (paired_mode && setup_open) {
                    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 28);
                    ImGui::PushFont(nullptr, 26.0f);
                    ImGui::TextUnformatted("Connect to a TV");
                    ImGui::PopFont();
                    ImGui::Spacing();
                    if (checking_pairings) {
                        ImGui::TextUnformatted("Checking saved TVs…");
                    } else {
                        ImGui::TextWrapped("On the TV, open TV Stream and choose Pair a device.");
                        ImGui::Spacing();
                        ImGui::BeginDisabled(pairing.active());
                        for (const auto& [ip, name] : discovered_tvs) {
                            ImGui::PushID(ip.c_str());
                            const std::string title = name + "  ·  " + ip;
                            if (ImGui::Selectable(title.c_str(), ip == address.data(), 0, ImVec2(390, 0)))
                                select_tv(ip);
                            ImGui::PopID();
                        }
                        if (!discovery_status.empty())
                            ImGui::TextWrapped("%s", discovery_status.c_str());
                        ImGui::BeginDisabled(discovery.active());
                        if (ImGui::Button("Scan again"))
                            start_discovery();
                        ImGui::EndDisabled();
                        ImGui::SameLine();
                        if (ImGui::Button(manual_address ? "Hide manual address" : "Enter address manually"))
                            manual_address = !manual_address;
                        if (manual_address) {
                            ImGui::SetNextItemWidth(240);
                            if (ImGui::InputTextWithHint("##manual-tv", "TV IPv4 address", address.data(), address.size()))
                                pairing_status.clear();
                        }
                        if (valid_address(address.data())) {
                            ImGui::Spacing();
                            ImGui::Text("Pair with %s", address.data());
                            ImGui::SetNextItemWidth(240);
                            const bool submit = ImGui::InputTextWithHint("##words", "Three words shown on the TV",
                                pairing_words.data(), pairing_words.size(),
                                ImGuiInputTextFlags_EnterReturnsTrue);
                            ImGui::SameLine();
                            ImGui::BeginDisabled(!pairing_words[0]);
                            if ((ImGui::Button("Pair TV") || submit) && pairing_words[0]) {
                                pairing_address = address.data();
                                pairing_status = pairing.pair(launcher, pairing_address, pairing_words.data(), pair_log_name)
                                    ? "Pairing with TV Stream…" : pairing.error();
                                pairing_words.fill('\0');
                            }
                            ImGui::EndDisabled();
                        }
                        ImGui::EndDisabled();
                        if (!pairing_status.empty())
                            ImGui::TextWrapped("%s", pairing_status.c_str());
                        if (!paired_tvs.empty() && ImGui::Button("Back to playback")) {
                            if (!is_paired(address.data()))
                                select_tv(paired_tvs.front());
                            setup_open = false;
                        }
                    }
                } else {
                    if (paired_mode) {
                        ImGui::TextUnformatted(label[0] ? label.data() : "TV Stream");
                        ImGui::SameLine();
                        ImGui::BeginDisabled(active);
                        if (ImGui::Button("Change TV"))
                            ImGui::OpenPopup("change-tv");
                        if (ImGui::BeginPopup("change-tv")) {
                            for (const auto& ip : paired_tvs) {
                                const auto tv = std::find_if(saved_tvs.begin(), saved_tvs.end(),
                                    [&](const SavedTv& item) { return item.address == ip; });
                                const std::string title = tv != saved_tvs.end() && !tv->label.empty()
                                    ? tv->label + " (" + ip + ")" : ip;
                                if (ImGui::Selectable(title.c_str(), ip == address.data()))
                                    select_tv(ip);
                            }
                            if (ImGui::Selectable("Pair another TV or pair again")) {
                                setup_open = true;
                                manual_address = false;
                                discovery_started = false;
                                select_tv("");
                            }
                            ImGui::EndPopup();
                        }
                        ImGui::EndDisabled();
                        ImGui::SameLine();
                    } else {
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
                                if (ImGui::Selectable(inputs[option].c_str(), option == input) && input != option) {
                                    input = option;
                                    apply_stream_changes();
                                }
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
                    }
                    const auto video_format = [&]() {
                        field_label("Video format");
                        ImGui::SetNextItemWidth(345);
                        const int first_codec = paired_mode ? 1 : 0;
                        int format = direct_mjpeg ? codec - first_codec : codec + resolution;
                        const auto* formats = direct_mjpeg ? direct_formats + first_codec : legacy_formats;
                        const int format_count = direct_mjpeg ? IM_ARRAYSIZE(direct_formats) - first_codec : IM_ARRAYSIZE(legacy_formats);
                        if (ImGui::Combo("##format", &format, formats, format_count)) {
                            const int previous_codec = codec;
                            codec = direct_mjpeg ? format + first_codec : static_cast<int>(format != 0);
                            if (codec == htj2k_codec)
                                bitrate = 50;
                            else if (codec == gpu_h264_codec || codec == x264_1440p_codec)
                                bitrate = 40;
                            else if (max_bitrate(previous_codec) > 40)
                                bitrate = std::min(bitrate, 40);
                            resolution = direct_mjpeg ? static_cast<int>(codec != 0) : static_cast<int>(format == 2);
                            apply_stream_changes();
                        }
                    };
                    if (!paired_mode) {
                        ImGui::BeginDisabled(sender.stopping());
                        video_format();
                        ImGui::EndDisabled();
                    }
                    const auto audio_and_panel = [&]() {
                        ImGui::BeginDisabled(sender.stopping());
                        if (ImGui::Checkbox("Audio", &audio) && active) {
                            apply_stream_changes();
                        }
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
                    };
                    if (!paired_mode)
                        audio_and_panel();

                    if (ImGui::Button("Fullscreen"))
                        toggle_fullscreen();
                    if (paired_mode)
                        ImGui::SameLine();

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

                    if (paired_mode) {
                        ImGui::SameLine();
                        if (ImGui::Button("Remote Control")) {
                            reset_hdmi_controls();
                            ImGui::OpenPopup("Remote Control");
                        }
                    }
                    if (paired_mode && connection_address == address.data() && !connection_status.empty()) {
                        if (connection_failed) {
                            ImGui::TextWrapped("TV connection failed: %s", connection_status.c_str());
                            if (ImGui::Button("Retry connection"))
                                connection_address.clear();
                        } else {
                            ImGui::TextDisabled("%s", connection_status.c_str());
                        }
                    }
                    if (sender.active() && !pointer_sender.error().empty())
                        ImGui::TextWrapped("TV pointer unavailable: %s", pointer_sender.error().c_str());
                    if (!input_status.empty())
                        ImGui::TextWrapped("%s", input_status.c_str());
                    if (!profile_status.empty())
                        ImGui::TextWrapped("%s", profile_status.c_str());

                    ImGui::Separator();

                    if (!error.empty())
                        ImGui::TextWrapped("%s", error.c_str());
                    else if (sender.stopping() && !restart_stream)
                        ImGui::TextUnformatted("Stopping");
                    if (ImGui::CollapsingHeader("Settings")) {
                        ImGui::BeginDisabled(sender.stopping());
                        if (paired_mode) {
                            video_format();
                            audio_and_panel();
                            if (ImGui::Button("Save TV settings"))
                                save_profile();
                        }
                        field_label(codec == htj2k_codec ? "Video budget (Mbps on wire)" :
                                    codec == 2 || codec == 5 || codec == mjpeg_1440p_codec ? "Max JPEG quality" :
                                    is_jpeg_codec(codec) ? "JPEG quality" : "Bitrate (Mbps)");
                        ImGui::SetNextItemWidth(155);
                        if (is_jpeg_codec(codec))
                            ImGui::SliderInt("##quality", &quality, 1, 100);
                        else
                            ImGui::SliderInt("##bitrate", &bitrate, 1, max_bitrate(codec));
                        if (ImGui::IsItemDeactivatedAfterEdit() &&
                            (is_jpeg_codec(codec) ? quality != running_settings.quality : bitrate != running_settings.bitrate))
                            apply_stream_changes();
                        if (audio && !direct_mjpeg) {
                            field_label("Audio offset (ms)");
                            ImGui::SetNextItemWidth(155);
                            ImGui::SliderInt("##audio-offset",
                                             is_jpeg_codec(codec) ? &mjpeg_audio_offset : &audio_offset, -500, 500);
                            if (ImGui::IsItemDeactivatedAfterEdit() &&
                                (is_jpeg_codec(codec) ? mjpeg_audio_offset != running_settings.mjpeg_audio_offset
                                            : audio_offset != running_settings.audio_offset))
                                apply_stream_changes();
                        }
                        ImGui::EndDisabled();
                        field_label("Upscaling");
                        ImGui::SetNextItemWidth(215);
                        if (upscaler.available()) {
                            constexpr const char* filters[] = {"Linear", "Bicubic", "FSR 1 (no sharpening)",
                                                              "Bicubic (anti-ringing)", "NVIDIA Image Scaling"};
                            const int count = IM_ARRAYSIZE(filters) - (upscaler.nis_available() ? 0 : 1);
                            ImGui::Combo("##upscaling", &upscale_mode, filters, count);
                        } else {
                            ImGui::TextUnformatted("Linear");
                        }
    #ifdef TVSTREAM_RIFE
                        if ((active ? running_settings.codec : codec) == x264_30_codec) {
                            if (ImGui::Checkbox("RIFE frame generation (2×)", &rife_enabled)) {
                                if (rife_enabled) {
                                    const char* base = SDL_GetBasePath();
                                    rife.start(base ? std::string(base) + "rife-v4.6" : "rife-v4.6");
                                } else {
                                    rife.reset();
                                }
                            }
                            if (rife_enabled) {
                                const auto status = rife.status();
                                if (status == RifeInterpolator::Status::Loading)
                                    ImGui::TextUnformatted("Loading RIFE Vulkan model…");
                                else if (status == RifeInterpolator::Status::Unavailable)
                                    ImGui::TextWrapped("RIFE needs a Vulkan GPU and the rife-v4.6 model beside the client.");
                                else
                                    ImGui::TextUnformatted("Adds about 33 ms of video delay.");
                            }
                        }
    #endif
                        field_label("Color profile");
                        ImGui::SetNextItemWidth(215);
                        if (ImGui::BeginCombo("##color-profile", color_profiles[color_profile].label)) {
                            for (int i = 0; i < static_cast<int>(color_profiles.size()); ++i) {
                                const bool selected = i == color_profile;
                                if (ImGui::Selectable(color_profiles[i].label, selected))
                                    color_profile = i;
                                if (selected)
                                    ImGui::SetItemDefaultFocus();
                            }
                            ImGui::EndCombo();
                        }
                        if (is_jpeg_codec(active ? running_settings.codec : codec))
                            ImGui::Checkbox("JPEG deblocking", &deblock);
                        if ((active ? running_settings.codec : codec) == gpu_h264_codec)
                            ImGui::Checkbox(upscaler.deblock_available() ? "Adaptive GPU deblocking" : "Preview deblocking (CPU)",
                                            &gpu_deblock);
                        if (is_software_h264_codec(active ? running_settings.codec : codec)) {
                            if (ImGui::Checkbox("Record to recordings folder", &record))
                                apply_stream_changes();
                        }
                    }
                    if (sender.active() && ImGui::CollapsingHeader("Stream diagnostics",
                                                                   paired_mode ? 0 : ImGuiTreeNodeFlags_DefaultOpen)) {
                        ImGui::Text("UDP receive %.1f Mb/s   |   Preview %.1f fps",
                                    video_mbps + audio_mbps, preview_fps);
    #ifdef TVSTREAM_RIFE
                        if (running_settings.codec == x264_30_codec && rife_enabled &&
                            rife.status() == RifeInterpolator::Status::Ready)
                            ImGui::Text("RIFE %.1f generated fps   |   %u skipped", generated_fps, rife.skipped());
    #endif
                        if (is_software_h264_codec(running_settings.codec) && !use_mpegts(running_settings.codec))
                            ImGui::Text("Complete H.264 pictures %.1f fps", complete_fps);
                        if (running_settings.codec == gpu_h264_codec) {
                            ImGui::Text("Changed pictures %.1f fps", changed_fps);
                            const auto current = receiver.counters();
                            ImGui::Text("Incomplete %llu   Lost pictures %llu",
                                        static_cast<unsigned long long>(current.incomplete),
                                        static_cast<unsigned long long>(current.missing));
                            if (!sender_stats.empty())
                                ImGui::TextWrapped("%s", sender_stats.c_str());
                        }
                        if (is_jpeg_codec(running_settings.codec) || running_settings.codec == htj2k_codec) {
                            const auto current = receiver.counters();
                            ImGui::Text("Video %.1f Mb/s   Audio %.1f Mb/s   Complete pictures %.1f fps",
                                        video_mbps, audio_mbps, complete_fps);
                            ImGui::Text("Peak complete picture %.1f kB   Incomplete %llu   Sequence gaps %llu",
                                        current.peak_jpeg / 1000.0,
                                        static_cast<unsigned long long>(current.incomplete),
                                        static_cast<unsigned long long>(current.missing));
                            ImGui::TextWrapped("Sequence gaps can also come from frames dropped on the TV.");
                            if (running_settings.codec == 4 || running_settings.codec == htj2k_codec)
                                ImGui::Text("Decode failures %llu",
                                            static_cast<unsigned long long>(current.tile_decode_failures));
                            if (receiver.pcm_active()) {
                                const auto pcm = receiver.pcm_stats();
                                ImGui::Text("Audio buffer %.0f ms   Rate %+.2f%%   Underruns %u   Resets %u",
                                            pcm.buffered_ms, (pcm.ratio - 1.0) * 100.0, pcm.underruns, pcm.resets);
                            }
                            if (!adaptive_stats.empty())
                                ImGui::TextWrapped("%s", adaptive_stats.c_str());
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
            }

            if (open_hdmi_recovery) {
                open_hdmi_recovery = false;
                hdmi_recovery = true;
                reset_hdmi_controls();
                ImGui::OpenPopup("HDMI capture");
            }
            if (ImGui::BeginPopupModal("HDMI capture", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
                ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 400.0f);
                ImGui::TextUnformatted("No current HDMI input to capture.");
                ImGui::TextWrapped("Use the TV remote to select the right input, or change it here.");
                if (!error.empty() && error != "No current HDMI input to capture.")
                    ImGui::TextWrapped("%s", error.c_str());
                render_hdmi_controls();
                ImGui::PopTextWrapPos();
                ImGui::BeginDisabled(hdmi_switch.active());
                if (ImGui::Button("Continue")) {
                    hdmi_recovery = false;
                    ImGui::CloseCurrentPopup();
                    start_stream();
                }
                ImGui::SameLine();
                if (ImGui::Button("Cancel")) {
                    hdmi_recovery = false;
                    ImGui::CloseCurrentPopup();
                }
                ImGui::EndDisabled();
                ImGui::EndPopup();
            }
            if (ImGui::BeginPopupModal("Remote Control", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
                ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 400.0f);
                render_hdmi_controls();
                ImGui::PopTextWrapPos();
                ImGui::BeginDisabled(hdmi_query.active() || hdmi_switch.active());
                if (ImGui::Button("Refresh"))
                    request_hdmi_status();
                ImGui::EndDisabled();
                ImGui::SameLine();
                if (ImGui::Button("Close"))
                    ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }

            const ImVec2 available = ImGui::GetContentRegionAvail();
            if ((restart_stream || startup_at) && available.x > 1 && available.y > 1) {
                std::string stage = "Starting stream";
                float progress = -static_cast<float>(ImGui::GetTime());
                if (restart_stream) {
                    stage = "Stopping the previous stream";
                } else if (stable_video_since) {
                    stage = "Checking video stability";
                    progress = static_cast<float>(last_frame_at - stable_video_since) / startup_video_window_ms;
                } else if (receiver.counters().video_bytes > 0) {
                    stage = "Waiting for steady decoded video";
                } else if (paired_mode) {
                    const auto hdmi = last_log_line(logs, "Startup: ");
                    if (!hdmi.empty())
                        stage = hdmi.substr(sizeof("Startup: ") - 1);
                    else if (!last_log_line(logs, "Waking TV").empty())
                        stage = "Waking TV…";
                }
                const float width = std::min(available.x, 280.0f);
                const auto cursor = ImGui::GetCursorPos();
                const float offset = std::max(0.0f, (available.y - 3 * ImGui::GetFrameHeightWithSpacing()) / 2);
                ImGui::SetCursorPos(ImVec2(cursor.x + (available.x - ImGui::CalcTextSize(stage.c_str()).x) / 2,
                                           cursor.y + offset));
                ImGui::TextUnformatted(stage.c_str());
                ImGui::SetCursorPosX(cursor.x + (available.x - width) / 2);
                ImGui::ProgressBar(progress, ImVec2(width, 0), "");
            } else if (texture.value && available.x > 1 && available.y > 1) {
                const float scale = std::min(available.x / texture.width, available.y / texture.height);
                const ImVec2 size(texture.width * scale, texture.height * scale);
                const ImVec2 cursor = ImGui::GetCursorPos();
                ImGui::SetCursorPos(ImVec2(cursor.x + (available.x - size.x) / 2,
                                           cursor.y + (available.y - size.y) / 2));
                const auto framebuffer_scale = ImGui::GetIO().DisplayFramebufferScale;
                auto* image = upscaler.apply(texture.value, texture.width, texture.height,
                    static_cast<int>(std::lround(size.x * framebuffer_scale.x)),
                    static_cast<int>(std::lround(size.y * framebuffer_scale.y)),
                    static_cast<UpscaleMode>(upscale_mode), updated, nis_texture.value,
                    gpu_deblock && running_settings.codec == gpu_h264_codec);
                ImGui::Image(static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(image)), size);
                if (paired_mode && sender.active() && ImGui::IsItemHovered()) {
                    const ImVec2 image_min = ImGui::GetItemRectMin();
                    const ImVec2 image_max = ImGui::GetItemRectMax();
                    const ImVec2 mouse = ImGui::GetIO().MousePos;
                    const int target_x = std::clamp(static_cast<int>((mouse.x - image_min.x) /
                        (image_max.x - image_min.x) * 1920.0f), 0, 1919);
                    const int target_y = std::clamp(static_cast<int>((mouse.y - image_min.y) /
                        (image_max.y - image_min.y) * 1080.0f), 0, 1079);
                    // HDMI capture does not show the webOS UI, so while an HDMI
                    // input is in front the mouse stays a plain computer cursor
                    // and nothing is sent to the TV.
                    const bool tv_pointer = pointer_sender.pointer_hdmi() != 1;
                    const Uint64 now = SDL_GetTicks();
                    if (!tv_pointer) {
                        const auto delta = ImGui::GetIO().MouseDelta;
                        if (delta.x != 0 || delta.y != 0 || ImGui::IsAnyMouseDown())
                            pointer_moved_at = now;
                        // Resend the position when the TV UI comes back.
                        pointer_x = pointer_y = -1;
                        if (now - pointer_moved_at > pointer_hide_after_ms)
                            ImGui::SetMouseCursor(ImGuiMouseCursor_None);
                    } else if (target_x != pointer_x || target_y != pointer_y) {
                        pointer_sender.pointer_event(target_x, target_y, false);
                        pointer_x = target_x;
                        pointer_y = target_y;
                        pointer_moved_at = now;
                    }
                    if (tv_pointer && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                        pointer_sender.pointer_event(0, 0, true);
                        pointer_moved_at = now;
                    }
                    if (tv_pointer) {
                        // HDMI capture never contains the webOS cursor, so draw where
                        // it is: the TV maps these coordinates 1:1.
                        const ImVec2 tip(image_min.x + (pointer_x + 0.5f) / 1920.0f * (image_max.x - image_min.x),
                                         image_min.y + (pointer_y + 0.5f) / 1080.0f * (image_max.y - image_min.y));
                        const float unit = std::max(1.0f, (image_max.y - image_min.y) / 1080.0f * 1.5f);
                        const ImVec2 arrow[] = {
                            tip, ImVec2(tip.x, tip.y + 17 * unit), ImVec2(tip.x + 4.5f * unit, tip.y + 13 * unit),
                            ImVec2(tip.x + 8 * unit, tip.y + 20 * unit), ImVec2(tip.x + 10.5f * unit, tip.y + 19 * unit),
                            ImVec2(tip.x + 7 * unit, tip.y + 12 * unit), ImVec2(tip.x + 12.5f * unit, tip.y + 12 * unit),
                        };
                        const Uint64 idle = SDL_GetTicks() - pointer_moved_at;
                        const float fade = idle <= pointer_hide_after_ms ? 1.0f :
                            1.0f - std::min(1.0f, static_cast<float>(idle - pointer_hide_after_ms) / pointer_fade_ms);
                        const auto alpha = static_cast<int>(235 * fade);
                        auto* draw = ImGui::GetForegroundDrawList();
                        if (alpha > 0) {
                            draw->AddConcavePolyFilled(arrow, IM_ARRAYSIZE(arrow), IM_COL32(255, 255, 255, alpha));
                            draw->AddPolyline(arrow, IM_ARRAYSIZE(arrow), IM_COL32(0, 0, 0, alpha), ImDrawFlags_Closed,
                                              std::max(1.0f, unit));
                        }
                        ImGui::SetMouseCursor(ImGuiMouseCursor_None);
                    }
                }
            }
            ImGui::End();
            ImGui::Render();
            const auto& display_scale = ImGui::GetIO().DisplayFramebufferScale;
            SDL_SetRenderScale(renderer, display_scale.x, display_scale.y);
            SDL_SetRenderDrawColor(renderer, 10, 12, 15, 255);
            SDL_RenderClear(renderer);
            ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);
            const auto present_at = SDL_GetTicks();
            SDL_RenderPresent(renderer);
            const auto present_ms = SDL_GetTicks() - present_at;
            if (sender.active() && present_ms >= 1000)
                std::ofstream("tv-stream-client.log", std::ios::app)
                    << "SDL_RenderPresent blocked for " << present_ms << " ms\n";
        }
        receiver.stop();
        sender.stop();
        pointer_sender.stop();
    }

    ImGui_ImplSDLRenderer3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
