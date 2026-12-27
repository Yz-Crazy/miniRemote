#pragma once

#include <array>
#include <chrono>

namespace remote {

struct VideoSize {
    int width = 0;
    int height = 0;

    constexpr bool operator==(const VideoSize &) const = default;
};

struct VideoQuality {
    VideoSize limit{};
    int fps = 0;
    int maxBitrate = 0;

    constexpr auto interval() const
    {
        return std::chrono::nanoseconds(fps > 0 ? 1'000'000'000 / fps : 0);
    }
};

inline constexpr std::array VideoQualities{
    VideoQuality{{1280, 720}, 30, 3'000'000},
    VideoQuality{{1920, 1080}, 30, 5'000'000},
    VideoQuality{{1920, 1080}, 60, 8'000'000},
    VideoQuality{{1920, 1080}, 120, 16'000'000},
};

inline constexpr int GameTier = 3;

} // namespace remote
