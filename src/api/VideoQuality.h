#pragma once

#include <array>
#include <chrono>
#include <optional>

namespace remote {

struct VideoSize {
    int width = 0;
    int height = 0;

    constexpr bool operator==(const VideoSize &) const = default;
};

// Product targets. A preset defines resolution and nominal bitrate independently
// of frame rate. A missing nominal rate leaves the network budget unspecified.
enum class VideoPresetId { DataSaver, HD, QHD, Original };
enum class VideoImplementation { H265Hardware, H264Hardware, OpenH264 };

inline constexpr std::array VideoImplementations{
    VideoImplementation::H265Hardware, VideoImplementation::H264Hardware, VideoImplementation::OpenH264,
};

struct VideoPreset {
    VideoPresetId id;
    VideoSize limit;
    std::optional<int> nominalBitrate; // bits per second
};

inline constexpr std::array VideoPresets{
    VideoPreset{VideoPresetId::DataSaver, {1280, 720}, std::nullopt},
    VideoPreset{VideoPresetId::HD, {1920, 1080}, 8'000'000},
    VideoPreset{VideoPresetId::QHD, {2560, 1440}, 14'000'000},
    VideoPreset{VideoPresetId::Original, {3840, 2160}, 30'000'000},
};

inline constexpr std::array VideoFrameRates{144, 120, 90, 60, 30};

// Codec compatibility alone never grants a tier. Each endpoint still needs
// to validate the selected profile, level, dimensions and frame rate.
constexpr bool compatibleVideoImplementations(VideoImplementation encoder, VideoImplementation decoder)
{
    const auto avc = [](VideoImplementation value) {
        return value == VideoImplementation::H264Hardware || value == VideoImplementation::OpenH264;
    };
    return (encoder == VideoImplementation::H265Hardware && decoder == VideoImplementation::H265Hardware) ||
           (avc(encoder) && avc(decoder));
}

// The global catalog includes hardware-only rates. Use the overload below for a route.
constexpr bool isVideoTarget(VideoPresetId preset, int fps)
{
    for (const auto &item : VideoPresets) {
        if (item.id == preset) {
            for (const auto rate : VideoFrameRates) {
                if (rate == fps)
                    return true;
            }
        }
    }
    return false;
}

constexpr bool isVideoTarget(VideoPresetId preset, int fps, VideoImplementation encoder, VideoImplementation decoder)
{
    if (!compatibleVideoImplementations(encoder, decoder) || !isVideoTarget(preset, fps))
        return false;

    // The product limit applies to OpenH264 in either direction, including mixed routes.
    if (encoder == VideoImplementation::OpenH264 || decoder == VideoImplementation::OpenH264)
        return fps == 30 || fps == 60;
    return true;
}

// Concrete transport settings. The v3 tier indices and ceilings below are
// part of the signed protocol and historical performance reports.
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
    VideoQuality{{2560, 1440}, 30, 9'000'000},
    VideoQuality{{2560, 1440}, 60, 15'000'000},
    VideoQuality{{2560, 1440}, 120, 30'000'000},
    VideoQuality{{3840, 2160}, 30, 20'000'000},
    VideoQuality{{3840, 2160}, 60, 40'000'000},
};

inline constexpr int GameTier = 3;
inline constexpr int LastTier = int(VideoQualities.size()) - 1;
inline constexpr int ExtendedHevcTiers = ((1 << (LastTier + 1)) - 1) & ~((1 << GameTier) - 1);

} // namespace remote
