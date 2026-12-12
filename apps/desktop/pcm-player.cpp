#include "pcm-player.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace {
constexpr int sample_rate = 48000;
constexpr int frame_bytes = 4; // stereo S16LE
constexpr double bytes_per_ms = sample_rate * frame_bytes / 1000.0;
// Start playing once this much audio is queued, and steer the lowest level
// seen in each window towards the floor.
constexpr double prebuffer_ms = 30;
constexpr double floor_ms = 6;
// Above this the stream has fallen far behind, for example after the PC
// stalled; drop the backlog instead of adding seconds of latency.
constexpr double reset_ms = 150;
constexpr double gain_per_ms = 0.00025; // rate change per ms of excess
constexpr double max_adjust = 0.002; // 0.2%, about 3.5 cents: inaudible
constexpr Uint64 window_ms = 1000;
} // namespace

bool PcmPlayer::start(int port, bool muted)
{
    stop();
    source_port_ = 0;
    error_.clear();
    if (!SDL_WasInit(SDL_INIT_AUDIO) && !SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        error_ = std::string("Could not start audio: ") + SDL_GetError();
        return false;
    }
    const SDL_AudioSpec spec{SDL_AUDIO_S16LE, 2, sample_rate};
    stream_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    if (!stream_) {
        error_ = std::string("Could not open the audio device: ") + SDL_GetError();
        return false;
    }
    if (muted)
        SDL_SetAudioStreamGain(stream_, 0.0f);
    socket_ = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<uint16_t>(port));
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const int buffer = 512 * 1024;
    if (socket_ >= 0)
        setsockopt(socket_, SOL_SOCKET, SO_RCVBUF, &buffer, sizeof(buffer));
    if (socket_ < 0 || bind(socket_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
        error_ = std::string("Could not listen for audio on UDP ") + std::to_string(port) + ": " + std::strerror(errno);
        stop();
        return false;
    }
    stopping_ = false;
    bytes_ = 0;
    underruns_ = resets_ = 0;
    buffered_ms_ = 0;
    ratio_ = 1.0;
    thread_ = std::thread(&PcmPlayer::run, this);
    return true;
}

void PcmPlayer::unmute()
{
    if (stream_)
        SDL_SetAudioStreamGain(stream_, 1.0f);
}

void PcmPlayer::stop()
{
    stopping_ = true;
    if (thread_.joinable())
        thread_.join();
    if (stream_)
        SDL_DestroyAudioStream(stream_);
    stream_ = nullptr;
    if (socket_ >= 0)
        close(socket_);
    socket_ = -1;
}

PcmPlayer::Stats PcmPlayer::stats() const
{
    return {bytes_.load(std::memory_order_relaxed), underruns_.load(std::memory_order_relaxed),
            resets_.load(std::memory_order_relaxed), buffered_ms_.load(std::memory_order_relaxed),
            ratio_.load(std::memory_order_relaxed)};
}

void PcmPlayer::run()
{
    unsigned char packet[4096];
    bool playing = false;
    double window_min = 1e9;
    Uint64 window_start = SDL_GetTicks();
    double ratio = 1.0;
    while (!stopping_) {
        pollfd wait{socket_, POLLIN, 0};
        if (poll(&wait, 1, 100) <= 0)
            continue;
        sockaddr_in from{};
        socklen_t from_length = sizeof(from);
        const ssize_t size = recvfrom(socket_, packet, sizeof(packet), 0,
                                      reinterpret_cast<sockaddr*>(&from), &from_length);
        const unsigned short source = source_port_;
        if (size <= 0 || size % frame_bytes || from.sin_family != AF_INET ||
            from.sin_addr.s_addr != htonl(INADDR_LOOPBACK) || source == 0 || ntohs(from.sin_port) != source)
            continue;
        bytes_.fetch_add(static_cast<uint64_t>(size), std::memory_order_relaxed);

        // Measure before adding: the level just before a late packet lands
        // is the true low point of the buffer.
        const double before = SDL_GetAudioStreamQueued(stream_) / bytes_per_ms;
        if (playing && before <= 0)
            underruns_.fetch_add(1, std::memory_order_relaxed);
        if (before > reset_ms) {
            SDL_ClearAudioStream(stream_);
            resets_.fetch_add(1, std::memory_order_relaxed);
            SDL_PauseAudioStreamDevice(stream_);
            playing = false;
        }
        SDL_PutAudioStreamData(stream_, packet, static_cast<int>(size));
        const double after = SDL_GetAudioStreamQueued(stream_) / bytes_per_ms;
        buffered_ms_.store(after, std::memory_order_relaxed);

        if (!playing) {
            // Prebuffer so the first jitter spike does not starve playback.
            if (after >= prebuffer_ms) {
                SDL_ResumeAudioStreamDevice(stream_);
                playing = true;
                window_min = 1e9;
                window_start = SDL_GetTicks();
            }
            continue;
        }
        window_min = std::min(window_min, before);
        const Uint64 now = SDL_GetTicks();
        if (now - window_start >= window_ms) {
            // Positive excess means the buffer never got close to empty:
            // play slightly faster to trim latency, and vice versa.
            const double excess = window_min - floor_ms;
            ratio = 1.0 + std::clamp(excess * gain_per_ms, -max_adjust, max_adjust);
            SDL_SetAudioStreamFrequencyRatio(stream_, static_cast<float>(ratio));
            ratio_.store(ratio, std::memory_order_relaxed);
            window_min = 1e9;
            window_start = now;
        }
    }
}
