#pragma once

#include <QSize>
#include <array>
#include <chrono>

namespace remote {

struct VideoQuality {
    QSize limit;
    int fps;
    int maxBitrate;

    constexpr auto interval() const { return std::chrono::nanoseconds(1'000'000'000 / fps); }
};

inline constexpr std::array VideoQualities{
    VideoQuality{{1280, 720}, 30, 3'000'000},
    VideoQuality{{1920, 1080}, 30, 5'000'000},
    VideoQuality{{1920, 1080}, 60, 8'000'000},
};

}
