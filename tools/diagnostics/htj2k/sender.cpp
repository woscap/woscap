#include "sender.h"
#include "nv12-encode.hpp"
#include "pacer.h"

#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>

namespace {
constexpr uint32_t width = 1920, height = 1080;
constexpr size_t fragment = 1200;
constexpr unsigned fps = 60;

struct Picture {
    uint32_t sequence;
    std::vector<uint8_t> bytes;
};

unsigned worker_count()
{
    const char* value = std::getenv("WOSCAP_HTJ2K_WORKERS");
    return value && value[0] >= '1' && value[0] <= '4' && !value[1] ? value[0] - '0' : 4;
}

class Encoder {
public:
    Encoder(int quality, unsigned workers)
    {
        siz_.Xsiz = siz_.XTsiz = width;
        siz_.Ysiz = siz_.YTsiz = height;
        siz_.Csiz = 3;
        siz_.Ssiz = {7, 7, 7};
        siz_.XRsiz = siz_.YRsiz = {1, 2, 2};
        cod_.blkwidth = cod_.blkheight = 4;
        cod_.is_max_precincts = true;
        cod_.number_of_layers = 1;
        cod_.dwt_levels = 5;
        cod_.codeblock_style = 0x40;
        qcd_.number_of_guardbits = 1;
        qcd_.base_step = 1.0 / 256;
        encoder_ = std::make_unique<open_htj2k::openhtj2k_encoder>(
            "", input_, siz_, cod_, qcd_, quality, false, 0, workers);
        encoder_->set_qfactor_weights(1);
        encoder_->set_output_buffer(bytes_);
    }

    std::vector<uint8_t> encode(const uint8_t* y, const uint8_t* uv)
    {
        bytes_.clear();
        encode_nv12(*encoder_, y, uv, width, width, width);
        return std::move(bytes_);
    }

private:
    // OpenHTJ2K retains references to its construction parameters and output.
    open_htj2k::siz_params siz_{};
    open_htj2k::cod_params cod_{};
    open_htj2k::qcd_params qcd_{};
    std::vector<int32_t*> input_;
    std::vector<uint8_t> bytes_;
    std::unique_ptr<open_htj2k::openhtj2k_encoder> encoder_;
};
} // namespace

struct htj2k_sender {
    htj2k_sender(int socket, int budget_mbps, int max_quality)
        : udp(socket), ceiling(max_quality), quality(std::min(45, max_quality)), workers(worker_count()),
          wire_budget(static_cast<size_t>(budget_mbps) * 1000000 / (8 * fps)),
          encoder(std::make_unique<Encoder>(quality, workers)), send_thread(&htj2k_sender::send_loop, this)
    {}

    ~htj2k_sender()
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            stopping = true;
        }
        ready.notify_one();
        send_thread.join();
        close(udp);
        std::fprintf(stderr,
                     "HTJ2K workers=%u encoded=%u sent=%u oversized=%u replaced=%u failures=%u "
                     "encode_median=%.1fms encode_p95=%.1fms\n",
                     workers, encoded, sent.load(), oversized, replaced, failures.load(),
                     percentile(50), percentile(95));
    }

    void submit(const uint8_t* y, const uint8_t* uv, uint32_t sequence)
    {
        const uint64_t start = pacer_now_ns();
        if (quality != active_quality) {
            encoder = std::make_unique<Encoder>(quality, workers);
            active_quality = quality;
        }
        Picture picture{sequence, encoder->encode(y, uv)};
        const uint64_t bin = (pacer_now_ns() - start + 499999) / 500000;
        ++encode_histogram[std::min<uint64_t>(bin, encode_histogram.size() - 1)];
        ++encoded;

        const size_t bytes = picture.bytes.size();
        if (!bytes) {
            ++failures;
            return;
        }
        const size_t packets = (bytes + fragment - 1) / fragment;
        const size_t wire = bytes + packets * (3 * sizeof(uint32_t) + PACER_PACKET_OVERHEAD);
        if (wire > wire_budget) {
            ++oversized;
            const size_t excess = (wire - wire_budget) * 16 / wire_budget;
            quality = std::max(0, quality - static_cast<int>(std::clamp<size_t>(excess, 2, 20)));
            small_frames = 0;
            return;
        }
        if (quality < ceiling && wire < wire_budget * 3 / 4) {
            if (++small_frames >= fps) {
                ++quality;
                small_frames = 0;
            }
        } else {
            small_frames = 0;
        }

        {
            std::lock_guard<std::mutex> lock(mutex);
            if (pending)
                ++replaced;
            pending = std::move(picture);
        }
        ready.notify_one();
    }

    double percentile(unsigned percent) const
    {
        if (!encoded)
            return 0;
        const uint64_t rank = (uint64_t{encoded} * percent + 99) / 100;
        uint64_t total = 0;
        for (size_t i = 0; i < encode_histogram.size(); ++i) {
            total += encode_histogram[i];
            if (total >= rank)
                return i * 0.5;
        }
        return 0;
    }

    void send_loop()
    {
        struct pacer pacing{};
        pacer_init(&pacing, 92.0);
        for (;;) {
            std::unique_lock<std::mutex> lock(mutex);
            ready.wait(lock, [&] { return stopping || pending.has_value(); });
            if (!pending)
                return;
            Picture picture = std::move(*pending);
            pending.reset();
            lock.unlock();

            bool complete = true;
            for (size_t offset = 0; offset < picture.bytes.size(); offset += fragment) {
                std::array<uint32_t, 3> header{htonl(picture.sequence),
                    htonl(static_cast<uint32_t>(picture.bytes.size())), htonl(static_cast<uint32_t>(offset))};
                const size_t count = std::min(fragment, picture.bytes.size() - offset);
                iovec parts[] = {{header.data(), sizeof(header)}, {picture.bytes.data() + offset, count}};
                msghdr packet{};
                packet.msg_iov = parts;
                packet.msg_iovlen = 2;
                pacer_wait(&pacing, sizeof(header) + count);
                if (sendmsg(udp, &packet, MSG_DONTWAIT) != static_cast<ssize_t>(sizeof(header) + count)) {
                    ++failures;
                    complete = false;
                    break;
                }
            }
            if (complete)
                ++sent;
        }
    }

    const int udp, ceiling;
    int quality, active_quality = quality;
    const unsigned workers;
    const size_t wire_budget;
    unsigned encoded = 0, oversized = 0, replaced = 0, small_frames = 0;
    std::array<unsigned, 401> encode_histogram{};
    std::atomic<unsigned> sent{0}, failures{0};
    std::unique_ptr<Encoder> encoder;
    std::mutex mutex;
    std::condition_variable ready;
    std::optional<Picture> pending;
    bool stopping = false;
    std::thread send_thread;
};

htj2k_sender* htj2k_sender_start(const char* address, int port, int budget_mbps, int quality_ceiling)
{
    sockaddr_in peer{};
    peer.sin_family = AF_INET;
    peer.sin_port = htons(port);
    if (port < 1 || port > 65535 || budget_mbps < 1 || budget_mbps > 60 ||
        quality_ceiling < 1 || quality_ceiling > 100 || inet_pton(AF_INET, address, &peer.sin_addr) != 1)
        return nullptr;
    int udp = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (udp < 0)
        return nullptr;
    if (connect(udp, reinterpret_cast<const sockaddr*>(&peer), sizeof(peer)) == 0) {
        try {
            return new htj2k_sender(udp, budget_mbps, quality_ceiling);
        } catch (const std::exception& error) {
            std::fprintf(stderr, "HTJ2K encoder start failed: %s\n", error.what());
        }
    }
    close(udp);
    return nullptr;
}

void htj2k_sender_submit(htj2k_sender* sender, const uint8_t* y, const uint8_t* uv, uint32_t sequence)
{
    try {
        sender->submit(y, uv, sequence);
    } catch (const std::exception& error) {
        if (++sender->failures == 1)
            std::fprintf(stderr, "HTJ2K encode failed: %s\n", error.what());
    }
}

void htj2k_sender_stop(htj2k_sender* sender) { delete sender; }
