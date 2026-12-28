#include "api/SessionApi.h"
#include "api/VideoQuality.h"

#include <cstdint>
#include <type_traits>

static_assert(std::is_abstract_v<remote::SessionApi>);
static_assert(std::has_virtual_destructor_v<remote::SessionApi>);
static_assert(std::is_standard_layout_v<remote::InputEvent>);
static_assert(std::is_trivially_copyable_v<remote::InputEvent>);
static_assert(std::is_same_v<std::underlying_type_t<remote::InputEvent::Type>, std::uint8_t>);
static_assert(std::is_standard_layout_v<remote::VideoSize>);
static_assert(std::is_trivially_copyable_v<remote::VideoQuality>);

constexpr bool videoBaseline()
{
    using namespace remote;
    using Impl = VideoImplementation;
    constexpr std::array expectedIds{VideoPresetId::DataSaver, VideoPresetId::HD,
                                     VideoPresetId::QHD, VideoPresetId::Original};
    constexpr std::array expectedSizes{VideoSize{1280, 720}, VideoSize{1920, 1080},
                                       VideoSize{2560, 1440}, VideoSize{3840, 2160}};
    constexpr std::array<std::optional<int>, 4> expectedRates{std::nullopt, 8'000'000, 14'000'000, 30'000'000};
    if (VideoPresets.size() != expectedIds.size() || VideoFrameRates != std::array{144, 120, 90, 60, 30} ||
        VideoImplementations != std::array{Impl::H265Hardware, Impl::H264Hardware, Impl::OpenH264, Impl::FFmpeg})
        return false;

    for (std::size_t i = 0; i < VideoPresets.size(); ++i) {
        const auto &preset = VideoPresets[i];
        if (preset.id != expectedIds[i] || preset.limit != expectedSizes[i] || preset.nominalBitrate != expectedRates[i])
            return false;
        for (const int fps : VideoFrameRates)
            if (!isVideoTarget(preset.id, fps))
                return false;
        for (const int fps : {-1, 0, 24, 59, 75, 121, 145, 240})
            if (isVideoTarget(preset.id, fps))
                return false;
    }
    int targets = 0;
    for (auto encoder : VideoImplementations) {
        for (auto decoder : VideoImplementations) {
            const bool compatible = (encoder == Impl::H265Hardware && decoder == Impl::H265Hardware) ||
                                    (encoder == Impl::H264Hardware && decoder == Impl::H264Hardware) ||
                                    (encoder == Impl::H264Hardware && decoder == Impl::FFmpeg) ||
                                    (encoder == Impl::OpenH264 && decoder == Impl::H264Hardware) ||
                                    (encoder == Impl::OpenH264 && decoder == Impl::FFmpeg);
            if (compatibleVideoImplementations(encoder, decoder) != compatible)
                return false;
            for (const auto &preset : VideoPresets) {
                for (int fps : VideoFrameRates) {
                    const bool allowed = isVideoTarget(preset.id, fps, encoder, decoder);
                    if (allowed != (compatible && (encoder != Impl::OpenH264 || fps == 30 || fps == 60)))
                        return false;
                    targets += allowed;
                }
                if (isVideoTarget(preset.id, 59, encoder, decoder))
                    return false;
            }
        }
    }
    return targets == 76 && !isVideoTarget(static_cast<VideoPresetId>(99), 60) &&
           !isVideoTarget(static_cast<VideoPresetId>(99), 60, Impl::OpenH264, Impl::FFmpeg) &&
           !isVideoTarget(VideoPresetId::HD, 60, static_cast<Impl>(99), Impl::FFmpeg) &&
           !compatibleVideoImplementations(Impl::OpenH264, static_cast<Impl>(99));
}

static_assert(videoBaseline());

int main()
{
    const remote::ConnectionRequest request{"123456789", "example"};
    const remote::ControlGrant grant;
    const remote::SessionSnapshot snapshot;
    remote::SessionStats stats;
    if (request.deviceId != "123456789" || request.verificationCode != "example" ||
        grant.mouse || grant.keyboard || snapshot.phase != remote::SessionPhase::Idle ||
        snapshot.inputAllowed || snapshot.keyboardAllowed || remote::SessionDetails{}.available ||
        remote::VideoFrame{}.isValid() || stats.hasValues())
        return 1;
    stats.captureReplaced = 0;
    if (!stats.hasValues())
        return 1;
    stats = {};
    stats.route = remote::SessionRoute::DirectUdp;
    if (!stats.hasValues())
        return 1;

    const remote::InputEvent key{remote::InputEvent::KeyDown, 65};
    const remote::InputEvent move{remote::InputEvent::Move};
    return key.isKey() && key == remote::InputEvent{remote::InputEvent::KeyDown, 65} &&
                   !move.isKey() && remote::VideoQualities[2].limit == remote::VideoSize{1920, 1080} &&
                   remote::VideoQualities[2].fps == 60
               ? 0
               : 1;
}
