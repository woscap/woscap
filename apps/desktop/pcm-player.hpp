#pragma once

#include <SDL3/SDL.h>

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>

// Plays the TV's raw 48 kHz stereo S16LE PCM datagrams with an adaptive
// jitter buffer.
//
// Packets arrive in bunches because video shares the TV's 100 Mbps link,
// and the TV's capture clock runs slightly fast or slow against the
// PC's audio device. A fixed small buffer therefore either runs dry or
// overflows; both are audible clicks. This player watches the lowest
// buffer level over each second. It nudges the playback rate (within
// +/-0.2%, inaudible) so that low point stays just above empty, which
// absorbs the jitter and drift without dropping audio.
class PcmPlayer {
public:
    struct Stats {
        uint64_t bytes;
        uint32_t underruns;
        uint32_t resets;
        double buffered_ms;
        double ratio;
    };

    ~PcmPlayer() { stop(); }
    // Listens on 127.0.0.1 only. Packets are dropped until allow_source names
    // the loopback port the paired client sends from.
    bool start(int port, bool muted = false);
    void allow_source(unsigned short port) { source_port_ = port; }
    void stop();
    void unmute();
    bool active() const { return thread_.joinable(); }
    Stats stats() const;
    const std::string& error() const { return error_; }

private:
    void run();

    SDL_AudioStream* stream_ = nullptr;
    int socket_ = -1;
    std::atomic<unsigned short> source_port_{0};
    std::thread thread_;
    std::atomic<bool> stopping_{false};
    std::atomic<uint64_t> bytes_{0};
    std::atomic<uint32_t> underruns_{0}, resets_{0};
    std::atomic<double> buffered_ms_{0}, ratio_{1.0};
    std::string error_;
};
