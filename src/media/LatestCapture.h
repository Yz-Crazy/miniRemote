#pragma once

#include "CaptureFrame.h"
#include "CaptureTiming.h"

#include <chrono>
#include <utility>

namespace remote {

// The source holds its own lock across publication, take and capture errors.
class LatestCapture {
public:
    using Clock = std::chrono::steady_clock;

    // Only the empty-to-full transition needs a wakeup. The encoder signals
    // availability independently if the consumer leaves the image pending.
    bool publish(const CaptureFrame &image, CaptureTiming timing, Clock::time_point ready)
    {
        const bool empty = image_.isNull();
        if (!empty)
            timing.replaced = timing_.replaced + 1;
        image_ = image;
        timing_ = timing;
        ready_ = ready;
        return empty;
    }

    CaptureFrame take(CaptureTiming &timing, Clock::time_point now = Clock::now())
    {
        if (image_.isNull())
            return {};
        timing = timing_;
        timing.queueUs = std::chrono::duration_cast<std::chrono::microseconds>(now - ready_).count();
        return std::exchange(image_, CaptureFrame{});
    }

private:
    CaptureFrame image_;
    CaptureTiming timing_;
    Clock::time_point ready_;
};

}
