#pragma once

#include "VideoBridge.h"

#include <mutex>
#include <utility>

namespace miniremote {

// A busy encoder leaves the next desktop image with its producer. Never block
// the capture or session thread waiting for a hardware encode to finish.
class EncoderAvailability {
public:
    class Encoding {
    public:
        explicit Encoding(EncoderAvailability &owner) : owner_(owner)
        {
            const std::lock_guard lock(owner_.mutex_);
            ++owner_.active_;
        }
        Encoding(const Encoding &) = delete;
        Encoding &operator=(const Encoding &) = delete;
        ~Encoding()
        {
            const std::lock_guard lock(owner_.mutex_);
            if (--owner_.active_ == 0 && owner_.resume_) {
                // Only enqueue work. cancel() synchronizes with this callback at teardown.
                const auto resume = std::exchange(owner_.resume_, nullptr);
                resume(std::exchange(owner_.context_, nullptr));
            }
        }

    private:
        EncoderAvailability &owner_;
    };

    bool ready(RemoteVideoWakeup resume, void *context)
    {
        const std::lock_guard lock(mutex_);
        if (!active_)
            return true;
        resume_ = resume;
        context_ = context;
        return false;
    }

    void cancel()
    {
        const std::lock_guard lock(mutex_);
        resume_ = nullptr;
        context_ = nullptr;
    }

private:
    std::mutex mutex_;
    int active_ = 0;
    RemoteVideoWakeup resume_ = nullptr;
    void *context_ = nullptr;
};

}
