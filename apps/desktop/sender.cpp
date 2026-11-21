#include "sender.hpp"

#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

extern char** environ;

bool Sender::start(const std::string& launcher, const std::string& address,
                   int input, int bitrate, bool audio, bool mjpeg, bool full_hd,
                   int quality, const std::string& log)
{
    std::vector<std::string> arguments{launcher, address, "--send-only",
                                       "--bitrate", std::to_string(bitrate),
                                       "--codec", mjpeg ? "mjpeg" : "h264",
                                       "--resolution", full_hd ? "1080p" : "720p",
                                       "--quality", std::to_string(quality)};
    if (input > 0)
        arguments.insert(arguments.end(), {"--input", std::to_string(input)});
    if (!audio)
        arguments.emplace_back("--video-only");
    return launch(std::move(arguments), log, "The TV sender exited. See tv-stream-desktop.log for details.");
}

bool Sender::set_panel(const std::string& launcher, const std::string& address,
                       bool on, const std::string& log)
{
    return launch({launcher, address, "--panel", on ? "on" : "off"}, log,
                  "Panel command failed. See tv-stream-panel.log for details.");
}

bool Sender::list_inputs(const std::string& launcher, const std::string& address,
                         const std::string& log)
{
    return launch({launcher, address, "--list-inputs"}, log,
                  "Could not read the HDMI labels. See tv-stream-inputs.log.");
}

bool Sender::launch(std::vector<std::string> arguments, const std::string& log, const char* failure)
{
    if (active())
        return false;

    error_.clear();
    std::vector<char*> argv;
    for (auto& argument : arguments)
        argv.push_back(argument.data());
    argv.push_back(nullptr);

    posix_spawn_file_actions_t actions;
    int result = posix_spawn_file_actions_init(&actions);
    if (result != 0) {
        error_ = std::strerror(result);
        return false;
    }
    result = posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, log.c_str(),
                                             O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (result == 0)
        result = posix_spawn_file_actions_adddup2(&actions, STDOUT_FILENO, STDERR_FILENO);

    posix_spawnattr_t attributes;
    const int attr_result = posix_spawnattr_init(&attributes);
    if (result == 0)
        result = attr_result;
    if (result == 0)
        result = posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP);
    if (result == 0)
        result = posix_spawnattr_setpgroup(&attributes, 0);
    pid_t child = -1;
    if (result == 0)
        result = posix_spawn(&child, argv[0], &actions, &attributes, argv.data(), environ);
    if (attr_result == 0)
        posix_spawnattr_destroy(&attributes);
    posix_spawn_file_actions_destroy(&actions);
    if (result != 0) {
        error_ = std::strerror(result);
        return false;
    }

    process_ = child;
    failure_ = failure;
    stopping_ = false;
    return true;
}

void Sender::stop()
{
    if (!active() || stopping_)
        return;
    stopping_ = true;
    stop_time_ = std::chrono::steady_clock::now();
    kill(-process_, SIGTERM);
}

void Sender::poll()
{
    if (!active())
        return;
    int status = 0;
    const auto result = waitpid(process_, &status, WNOHANG);
    if (result < 0 && errno == EINTR)
        return;
    if (result == 0) {
        if (stopping_ && std::chrono::steady_clock::now() - stop_time_ > std::chrono::seconds(6))
            kill(-process_, SIGKILL);
        return;
    }
    if (!stopping_ && (result < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0))
        error_ = failure_;
    process_ = -1;
    stopping_ = false;
}

Sender::~Sender()
{
    stop();
    while (active()) {
        poll();
        if (active())
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}
