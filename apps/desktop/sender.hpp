#pragma once

#include <chrono>
#include <string>
#include <sys/types.h>
#include <vector>

class Sender {
public:
    ~Sender();
    bool start(const std::string& launcher, const std::string& address, int input,
               int bitrate, bool audio, int codec, bool full_hd, int quality, bool shared_pcm,
               const char* capture_source, const std::string& log);
    bool set_panel(const std::string& launcher, const std::string& address, bool on,
                   const std::string& log);
    bool list_inputs(const std::string& launcher, const std::string& address,
                     const std::string& log);
    bool hdmi_status(const std::string& launcher, const std::string& address, const std::string& log);
    bool set_hdmi(const std::string& launcher, const std::string& address, int port, const std::string& log);
    // Presses one TV remote button: HOME, BACK, ENTER, EXIT, UP, DOWN, LEFT,
    // RIGHT, VOLUMEUP, VOLUMEDOWN or MUTE.
    // Asks the TV for a TV report (docs/tv-capabilities.md) and saves it in
    // directory. The log ends with REPORT_SAVED and the file name.
    bool tv_report(const std::string& launcher, const std::string& address, bool hw_encoder,
                   const std::string& directory, const std::string& log);
    bool press_button(const std::string& launcher, const std::string& address, const std::string& name,
                      const std::string& log);
    bool pair(const std::string& launcher, const std::string& address,
              const std::string& words, const std::string& log);
    bool discover(const std::string& launcher, const std::string& log);
    bool known_tvs(const std::string& launcher, const std::string& log);
    bool check_connection(const std::string& launcher, const std::string& address, const std::string& log);
    bool start_pointer(const std::string& launcher, const std::string& address, const std::string& log);
    // Moves the TV cursor to x, y in the TV's 1920x1080 UI coordinates, or
    // clicks at its current position.
    bool pointer_event(int x, int y, bool click);
    // Presses a remote button over a running pointer stream.
    bool pointer_button(const std::string& name);
    // What the pointer stream last reported: 1 while an HDMI input is in front
    // (the pointer does nothing), 0 for the TV UI, -1 before the first report.
    int pointer_hdmi();
    void stop();
    void poll();
    bool active() const { return process_ > 0; }
    bool stopping() const { return stopping_; }
    const std::string& error() const { return error_; }
    // Loopback port the paired client sends this track's media from
    // (0 video, 1 audio), or 0 when no stream is running. The desktop player
    // accepts packets from no other source.
    unsigned short media_port(int track) const { return media_ports_[track]; }

private:
    bool pointer_message(const std::string& message);
    bool launch(std::vector<std::string> arguments, const std::string& log, const char* failure,
                bool watch_client = false, std::string input = {}, const std::vector<int>& media = {},
                bool status = false);
    pid_t process_ = -1;
    unsigned short media_ports_[2] = {0, 0};
    int client_lifetime_ = -1;
    int status_ = -1;
    std::string status_text_;
    int pointer_hdmi_ = -1;
    bool stopping_ = false;
    std::chrono::steady_clock::time_point stop_time_;
    std::string error_;
    const char* failure_ = "";
};
