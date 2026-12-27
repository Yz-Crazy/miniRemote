#pragma once

#include <QFlags>

namespace remote {

enum class VideoCodec { None = 0, Vp8Libvpx = 1, H264Hardware = 2, H264High51 = 4 };
Q_DECLARE_FLAGS(VideoCodecs, VideoCodec)
Q_DECLARE_OPERATORS_FOR_FLAGS(VideoCodecs)

constexpr auto HardwareCodecs = VideoCodec::H264Hardware | VideoCodec::H264High51;

constexpr bool isHardwareH264(VideoCodec codec)
{
    return codec == VideoCodec::H264Hardware || codec == VideoCodec::H264High51;
}

constexpr VideoCodec selectVideoCodec(VideoCodecs encoders, VideoCodecs decoders)
{
    const auto common = encoders & decoders;
    if (common.testFlags(HardwareCodecs))
        return VideoCodec::H264High51;
    if (common.testFlag(VideoCodec::H264Hardware))
        return VideoCodec::H264Hardware;
    if (common.testFlag(VideoCodec::Vp8Libvpx))
        return VideoCodec::Vp8Libvpx;
    return VideoCodec::None;
}

}
