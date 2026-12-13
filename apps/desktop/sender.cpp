#include "sender.hpp"

#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

extern char** environ;

namespace {
constexpr char media_fds_variable[] = "TVSTREAM_MEDIA_FDS";

// Reserve the helper's source port before launch so the player can filter
// loopback traffic. Keep the parent descriptor above the child's fixed slots.
// Return -1 on failure, otherwise set source and return the descriptor.
int media_socket(int port, unsigned short& source)
{
    const int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -1;
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sockaddr_in remote = local;
    remote.sin_port = htons(static_cast<uint16_t>(port));
    socklen_t length = sizeof(local);
    if (bind(fd, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0 ||
        connect(fd, reinterpret_cast<sockaddr*>(&remote), sizeof(remote)) != 0 ||
        getsockname(fd, reinterpret_cast<sockaddr*>(&local), &length) != 0) {
        close(fd);
        return -1;
    }
    const int moved = fcntl(fd, F_DUPFD_CLOEXEC, 10);
    close(fd);
    if (moved >= 0)
        source = ntohs(local.sin_port);
    return moved;
}
} // namespace

bool Sender::start(const std::string& launcher, const std::string& address,
                   int input, int bitrate, bool audio, int codec, bool full_hd,
                   int quality, bool shared_pcm, const char* capture_source, const std::string& log)
{
    constexpr const char* codecs[] = {"h264", "mjpeg", "mjpeg-adaptive", "mjpeg-optimized", "mjpeg-tiles",
                                       "mjpeg-tiles-adaptive", "h264-software", "htj2k", "h264-software-60",
                                       "h264-gpu-60", "h264-software-1440p", "mjpeg-1440p"};
    std::vector<std::string> arguments{launcher, address, "--send-only",
                                       "--bitrate", std::to_string(bitrate),
                                       "--codec", codecs[codec],
                                       "--resolution", full_hd ? "1080p" : "720p",
                                       "--quality", std::to_string(quality)};
    if (capture_source)
        arguments.insert(arguments.end(), {"--source", capture_source});
    if (input > 0)
        arguments.insert(arguments.end(), {"--input", std::to_string(input)});
    if (!audio)
        arguments.emplace_back("--video-only");
    if (shared_pcm)
        arguments.emplace_back("--shared-pcm");
    if (active())
        return false;
    const char* port_text = std::getenv("STREAM_PORT");
    const int port = port_text ? std::atoi(port_text) : 0;
    if (port < 1 || port > 65534) {
        error_ = "STREAM_PORT is not set to a valid UDP port.";
        return false;
    }
    std::vector<int> media;
    unsigned short sources[2] = {0, 0};
    for (int track = 0; track < 2; ++track) {
        const int fd = media_socket(port + track, sources[track]);
        if (fd < 0) {
            error_ = std::string("Could not open a local media socket: ") + std::strerror(errno);
            for (const int open : media)
                close(open);
            return false;
        }
        media.push_back(fd);
    }
    const bool started = launch(std::move(arguments), log,
                                "The TV sender exited. See tv-stream-desktop.log for details.", true, {}, media);
    for (const int fd : media)
        close(fd);
    if (started) {
        media_ports_[0] = sources[0];
        media_ports_[1] = sources[1];
    }
    return started;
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

bool Sender::hdmi_status(const std::string& launcher, const std::string& address, const std::string& log)
{
    return launch({launcher, address, "--hdmi-status"}, log, "Could not read the current HDMI input.");
}

bool Sender::set_hdmi(const std::string& launcher, const std::string& address, int port, const std::string& log)
{
    return launch({launcher, address, "--set-hdmi", std::to_string(port)}, log, "Could not switch the TV input.");
}

bool Sender::press_button(const std::string& launcher, const std::string& address, const std::string& name,
                          const std::string& log)
{
    return launch({launcher, address, "--button", name}, log, "Could not send the remote button.");
}

bool Sender::tv_report(const std::string& launcher, const std::string& address, bool hw_encoder,
                       const std::string& directory, const std::string& log)
{
    std::vector<std::string> arguments = {launcher, address, "--report", directory};
    if (hw_encoder)
        arguments.emplace_back("--report-hw-encoder");
    return launch(std::move(arguments), log, "Could not make the TV report. See tv-stream-report.log.");
}

bool Sender::pair(const std::string& launcher, const std::string& address,
                  const std::string& words, const std::string& log)
{
    return launch({launcher, "pair", address}, log, "Could not pair with the TV.", false, words + '\n');
}

bool Sender::discover(const std::string& launcher, const std::string& log)
{
    return launch({launcher, "discover", "--named"}, log, "Could not discover TVs.");
}

bool Sender::known_tvs(const std::string& launcher, const std::string& log)
{
    return launch({launcher, "known"}, log, "Could not read saved TV pairings.");
}

bool Sender::check_connection(const std::string& launcher, const std::string& address, const std::string& log)
{
    return launch({launcher, address, "status"}, log, "Could not connect to the TV.");
}

bool Sender::start_pointer(const std::string& launcher, const std::string& address, const std::string& log)
{
    return launch({launcher, "pointer-stream", address}, log,
                  "Could not connect to the TV pointer. See tv-stream-pointer.log.", true, {}, {}, true);
}

int Sender::pointer_hdmi()
{
    if (status_ >= 0) {
        char buffer[256];
        ssize_t got;
        while ((got = read(status_, buffer, sizeof buffer)) > 0)
            status_text_.append(buffer, static_cast<size_t>(got));
        size_t end;
        while ((end = status_text_.find('\n')) != std::string::npos) {
            const auto line = status_text_.substr(0, end);
            status_text_.erase(0, end + 1);
            if (line == "hdmi" || line == "ui")
                pointer_hdmi_ = line == "hdmi";
        }
    }
    return pointer_hdmi_;
}

bool Sender::pointer_event(int x, int y, bool click)
{
    return pointer_message(click ? "{\"click\":true}\n" :
        "{\"absolute\":true,\"x\":" + std::to_string(x) + ",\"y\":" + std::to_string(y) + "}\n");
}

bool Sender::pointer_button(const std::string& name)
{
    return pointer_message("{\"button\":\"" + name + "\"}\n");
}

bool Sender::pointer_message(const std::string& message)
{
    if (!active() || stopping_ || client_lifetime_ < 0)
        return false;
    ssize_t written;
    do {
        written = write(client_lifetime_, message.data(), message.size());
    } while (written < 0 && errno == EINTR);
    return written == static_cast<ssize_t>(message.size());
}

bool Sender::launch(std::vector<std::string> arguments, const std::string& log, const char* failure,
                    bool watch_client, std::string input, const std::vector<int>& media, bool want_status)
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
    std::vector<std::string> environment;
    for (char** entry = environ; *entry; ++entry)
        if (std::strncmp(*entry, media_fds_variable, sizeof(media_fds_variable) - 1) != 0 ||
            (*entry)[sizeof(media_fds_variable) - 1] != '=')
            environment.emplace_back(*entry);
    if (!media.empty()) {
        std::string descriptors;
        for (size_t i = 0; i < media.size(); ++i)
            descriptors += (i ? "," : "") + std::to_string(3 + i);
        environment.push_back(std::string(media_fds_variable) + '=' + descriptors);
    }
    // The status pipe becomes the child's first descriptor after its media.
    int status[2] = {-1, -1};
    const int status_descriptor = static_cast<int>(3 + media.size());
    if (want_status) {
        if (result == 0 && pipe2(status, O_CLOEXEC | O_NONBLOCK) < 0)
            result = errno;
        // Keep the write end above the descriptors the child is given.
        if (result == 0) {
            const int moved = fcntl(status[1], F_DUPFD_CLOEXEC, 10);
            if (moved < 0)
                result = errno;
            else {
                close(status[1]);
                status[1] = moved;
            }
        }
        environment.push_back("TVSTREAM_STATUS_FD=" + std::to_string(status_descriptor));
    }
    std::vector<char*> envp;
    for (auto& entry : environment)
        envp.push_back(entry.data());
    envp.push_back(nullptr);
    int lifetime[2] = {-1, -1};
    if (result == 0 && (watch_client || !input.empty())) {
        if (pipe2(lifetime, O_CLOEXEC) < 0)
            result = errno;
        else
            result = posix_spawn_file_actions_adddup2(&actions, lifetime[0], STDIN_FILENO);
        if (result == 0 && !input.empty()) {
            ssize_t written;
            do {
                written = write(lifetime[1], input.data(), input.size());
            } while (written < 0 && errno == EINTR);
            if (written < 0 || static_cast<size_t>(written) != input.size())
                result = written < 0 ? errno : EIO;
            close(std::exchange(lifetime[1], -1));
        }
    }

    // Media sockets become descriptors 3 and up in the child, in order. This
    // runs after the stdin pipe is copied, in case that pipe was numbered 3
    // or 4. adddup2 clears close-on-exec on the copy, and the originals sit at
    // 10 or above, so no earlier action overwrites them.
    for (size_t i = 0; result == 0 && i < media.size(); ++i)
        result = posix_spawn_file_actions_adddup2(&actions, media[i], static_cast<int>(3 + i));
    if (result == 0 && status[1] >= 0)
        result = posix_spawn_file_actions_adddup2(&actions, status[1], status_descriptor);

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
        result = posix_spawn(&child, argv[0], &actions, &attributes, argv.data(), envp.data());
    if (attr_result == 0)
        posix_spawnattr_destroy(&attributes);
    posix_spawn_file_actions_destroy(&actions);
    if (lifetime[0] >= 0)
        close(lifetime[0]);
    if (status[1] >= 0)
        close(status[1]);
    if (result != 0) {
        if (lifetime[1] >= 0)
            close(lifetime[1]);
        if (status[0] >= 0)
            close(status[0]);
        error_ = std::strerror(result);
        return false;
    }

    process_ = child;
    client_lifetime_ = lifetime[1];
    status_ = status[0];
    status_text_.clear();
    pointer_hdmi_ = -1;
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
    if (client_lifetime_ >= 0)
        close(std::exchange(client_lifetime_, -1));
    if (status_ >= 0)
        close(std::exchange(status_, -1));
    pointer_hdmi_ = -1;
    process_ = -1;
    media_ports_[0] = media_ports_[1] = 0;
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
