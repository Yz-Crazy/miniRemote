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
enum class VideoImplementation { H265Hardware, H264Hardware, OpenH264, FFmpeg };

inline constexpr std::array VideoImplementations{
    VideoImplementation::H265Hardware, VideoImplementation::H264Hardware, VideoImplementation::OpenH264,
    VideoImplementation::FFmpeg,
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

// Codec compatibility alone never grants a tier. Check the stream profile,
// level, dimensions and the sender's frame rate when selecting a route.
constexpr bool compatibleVideoImplementations(VideoImplementation encoder, VideoImplementation decoder)
{
    using Impl = VideoImplementation;
    return (encoder == Impl::H265Hardware && decoder == Impl::H265Hardware) ||
           ((encoder == Impl::H264Hardware || encoder == Impl::OpenH264) &&
            (decoder == Impl::H264Hardware || decoder == Impl::FFmpeg));
}

// The global catalog includes rates that require hardware encoding.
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

    // FFmpeg consumes the sender's H.264 stream without a separate frame-rate cap.
    return encoder != VideoImplementation::OpenH264 || fps <= 60;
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
    // V4 appends missing pairs. An index is a wire ID, not a quality ranking.
    VideoQuality{{1280, 720}, 60, 3'000'000},
    VideoQuality{{1280, 720}, 90, 3'000'000},
    VideoQuality{{1280, 720}, 120, 3'000'000},
    VideoQuality{{1280, 720}, 144, 3'000'000},
    VideoQuality{{1920, 1080}, 90, 8'000'000},
    VideoQuality{{1920, 1080}, 144, 8'000'000},
    VideoQuality{{2560, 1440}, 90, 14'000'000},
    VideoQuality{{2560, 1440}, 144, 14'000'000},
    VideoQuality{{3840, 2160}, 90, 30'000'000},
    VideoQuality{{3840, 2160}, 120, 30'000'000},
    VideoQuality{{3840, 2160}, 144, 30'000'000},
};

inline constexpr int GameTier = 3;
inline constexpr int LastTier = int(VideoQualities.size()) - 1;
inline constexpr int V3LastTier = 8;
inline constexpr int Qhd30Tier = 4;
inline constexpr int Qhd60Tier = 5;
inline constexpr int Qhd120Tier = 6;
inline constexpr int Uhd30Tier = 7;
inline constexpr int Uhd60Tier = 8;
inline constexpr int Saver60Tier = 9;
inline constexpr int Saver120Tier = 11;
inline constexpr int Saver90Tier = 10;
inline constexpr int Saver144Tier = 12;
inline constexpr int Hd90Tier = 13;
inline constexpr int Hd144Tier = 14;
inline constexpr int Qhd90Tier = 15;
inline constexpr int Qhd144Tier = 16;
inline constexpr int Uhd90Tier = 17;
inline constexpr int Uhd120Tier = 18;
inline constexpr int Uhd144Tier = 19;
inline constexpr int ExtendedHevcTiers = ((1 << (V3LastTier + 1)) - 1) & ~((1 << GameTier) - 1);
inline constexpr int V4ExtraTiers = ((1 << (LastTier + 1)) - 1) & ~((1 << GameTier) - 1);
static_assert(VideoQualities.size() == VideoPresets.size() * VideoFrameRates.size());

} // namespace remote
