#pragma once

#include <chrono>
#include <string>
#include <sys/types.h>
#include <vector>

class Sender {
public:
    ~Sender();
    bool start(const std::string& launcher, const std::string& address, int input,
               int bitrate, bool audio, bool mjpeg, bool full_hd, int quality, const std::string& log);
    bool set_panel(const std::string& launcher, const std::string& address, bool on,
                   const std::string& log);
    bool list_inputs(const std::string& launcher, const std::string& address,
                     const std::string& log);
    void stop();
    void poll();
    bool active() const { return process_ > 0; }
    bool stopping() const { return stopping_; }
    const std::string& error() const { return error_; }

private:
    bool launch(std::vector<std::string> arguments, const std::string& log, const char* failure);
    pid_t process_ = -1;
    bool stopping_ = false;
    std::chrono::steady_clock::time_point stop_time_;
    std::string error_;
    const char* failure_ = "";
};
