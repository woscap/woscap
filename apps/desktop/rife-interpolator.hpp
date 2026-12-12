#pragma once

#include <gst/gst.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

class RifeInterpolator {
public:
    enum class Status { Idle, Loading, Ready, Unavailable };
    ~RifeInterpolator();

    void start(std::string model_directory);
    void reset();
    Status status() const { return status_.load(); }

    // Takes ownership of the input, if any, and returns the next picture due for display.
    GstSample* take(GstSample* input, uint64_t now, bool& generated);
    unsigned skipped() const { return skipped_; }

private:
    struct SampleDeleter {
        void operator()(GstSample* sample) const { gst_sample_unref(sample); }
    };
    using Sample = std::unique_ptr<GstSample, SampleDeleter>;

    struct Scheduled {
        uint64_t due;
        uint64_t id;
        Sample original;
    };
    struct Job {
        uint64_t generation, id, due;
        Sample left, right;
    };

    void run(const std::string& directory);

    Sample previous_;
    uint64_t previous_arrival_ = 0;
    std::deque<Scheduled> scheduled_;
    uint64_t next_id_ = 0;
    unsigned skipped_ = 0;

    std::atomic<Status> status_{Status::Idle};
    std::mutex mutex_;
    std::condition_variable wake_;
    bool stopping_ = false;
    uint64_t generation_ = 0;
    std::optional<Job> pending_;
    uint64_t result_id_ = 0;
    Sample result_;
    std::thread worker_;
};
