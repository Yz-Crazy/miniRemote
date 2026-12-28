#pragma once

#include "api/VideoQuality.h"
#include <QFlags>

namespace remote {

enum class VideoCodec {
    None = 0, Vp8Libvpx = 1, H264Hardware = 2, H264High51 = 4, H264Software = 8,
    // Mixed directions are selection results, never capability bits.
    H264SoftwareEncode = 16, H264SoftwareDecode = 32, H265Main41 = 64, H265Main51 = 128,
    H265Main52 = 256, H265Main61 = 512, H264High52 = 1024
};
Q_DECLARE_FLAGS(VideoCodecs, VideoCodec)
Q_DECLARE_OPERATORS_FOR_FLAGS(VideoCodecs)

// The pinned WebRTC AVC profile parser supports at most High 5.2.
inline constexpr int AvcUhdTiers = (1 << Qhd30Tier) | (1 << Qhd60Tier) | (1 << Qhd90Tier) |
                                  (1 << Qhd120Tier) | (1 << Qhd144Tier) | (1 << Uhd30Tier) | (1 << Uhd60Tier);
inline constexpr int Avc52Tiers = (1 << Hd144Tier) | (1 << Qhd90Tier) | (1 << Qhd120Tier) |
                                 (1 << Qhd144Tier) | (1 << Uhd60Tier);
inline constexpr int AvcExtraTiers = AvcUhdTiers | (1 << Saver60Tier) | (1 << Saver90Tier) |
                                     (1 << Saver120Tier) | (1 << Saver144Tier) | (1 << Hd90Tier) | (1 << Hd144Tier);

inline constexpr int BaseTiers = (1 << GameTier) - 1;
inline constexpr int OpenH264Tiers = BaseTiers | (1 << Saver60Tier) | (1 << Qhd30Tier) |
                                     (1 << Qhd60Tier) | (1 << Uhd30Tier) | (1 << Uhd60Tier);
// FFmpeg advertises one bit per size, using its 30 fps wire ID as the key.
inline constexpr int FFmpegSizes = 1 | (1 << 1) | (1 << Qhd30Tier) | (1 << Uhd30Tier);

// Native offers advertise only the first working adapter per fixed profile.
// No other adapter can improve the rank of that profile for either peer.
struct VideoOffer {
    int avc = -1;
    int hevc = -1;
    bool game = false;
    bool software = false;
    int hevcTiers = 0;
    int avcTiers = 0; // V4 only. The original 1080p120 bit is still carried by game.
    bool qualityV4 = false;
    int softwareTiers = 0;
    bool qualityV5 = false;

    constexpr void setQualityVersion(bool v4, bool extendedHevc, bool v5 = false)
    {
        qualityV4 = v4;
        qualityV5 = v4 && v5;
        if (!qualityV5)
            softwareTiers = 0;
        if (!v4) {
            avcTiers = 0;
            hevcTiers &= extendedHevc ? ExtendedHevcTiers : 0;
        }
    }

    constexpr bool valid() const
    {
        return (!qualityV5 || qualityV4) &&
               (qualityV5 && software ? ((softwareTiers & 1) && !(softwareTiers & ~OpenH264Tiers))
                                      : softwareTiers == 0) &&
               avc >= -1 && avc < 16 && hevc >= -1 && hevc < 16 &&
               (!hevcTiers || (hevc >= 0 && !(hevcTiers & ~(qualityV4 ? V4ExtraTiers : ExtendedHevcTiers)))) &&
               (!avcTiers || (qualityV4 && avc >= 0 && !(avcTiers & ~AvcExtraTiers))) &&
               (!game || avc >= 0) && (avc >= 0 || hevc >= 0 || software);
    }

    constexpr VideoCodecs codecs() const
    {
        VideoCodecs result;
        if (avc >= 0)
            result |= VideoCodec::H264Hardware;
        if (game)
            result |= VideoCodec::H264High51;
        if (hevc >= 0)
            result |= VideoCodec::H265Main41;
        if (hevcTiers)
            result |= VideoCodec::H265Main51;
        if (hevcTiers & ((1 << Uhd90Tier) | (1 << Uhd120Tier)))
            result |= VideoCodec::H265Main52;
        if (hevcTiers & (1 << Uhd144Tier))
            result |= VideoCodec::H265Main61;
        if (game && (avcTiers & Avc52Tiers))
            result |= VideoCodec::H264High52;
        if (software)
            result |= VideoCodec::H264Software;
        return result;
    }
};

constexpr auto HardwareCodecs = VideoCodec::H264Hardware | VideoCodec::H264High51;

constexpr bool isHevc(VideoCodec codec)
{
    return codec == VideoCodec::H265Main41 || codec == VideoCodec::H265Main51 ||
           codec == VideoCodec::H265Main52 || codec == VideoCodec::H265Main61;
}

constexpr bool highRateAvc(VideoCodec codec)
{
    return codec == VideoCodec::H264High51 || codec == VideoCodec::H264High52;
}

constexpr bool isHardwareH264(VideoCodec codec)
{
    return codec == VideoCodec::H264Hardware || highRateAvc(codec);
}

constexpr bool softwareEncoder(VideoCodec codec)
{
    return codec == VideoCodec::H264Software || codec == VideoCodec::H264SoftwareEncode;
}

constexpr bool softwareDecoder(VideoCodec codec)
{
    return codec == VideoCodec::H264Software || codec == VideoCodec::H264SoftwareDecode;
}

constexpr bool softwareH264(VideoCodec codec)
{
    return softwareEncoder(codec) || softwareDecoder(codec);
}

constexpr VideoCodec selectVideoCodec(VideoCodecs encoders, VideoCodecs decoders)
{
    const auto common = encoders & decoders;
    if (common.testFlags(HardwareCodecs))
        return VideoCodec::H264High51;
    if (common.testFlag(VideoCodec::H264Hardware))
        return VideoCodec::H264Hardware;
    if (encoders.testFlag(VideoCodec::H264Hardware) && decoders.testFlag(VideoCodec::H264Software))
        return VideoCodec::H264SoftwareDecode;
    if (encoders.testFlag(VideoCodec::H264Software) && decoders.testFlag(VideoCodec::H264Hardware))
        return VideoCodec::H264SoftwareEncode;
    if (common.testFlag(VideoCodec::H264Software))
        return VideoCodec::H264Software;
    if (common.testFlag(VideoCodec::Vp8Libvpx))
        return VideoCodec::Vp8Libvpx;
    return VideoCodec::None;
}

}
