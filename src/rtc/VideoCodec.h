#pragma once

#include <QFlags>

namespace remote {

enum class VideoCodec { None = 0, Vp8Libvpx = 1, H264Hardware = 2 };
Q_DECLARE_FLAGS(VideoCodecs, VideoCodec)
Q_DECLARE_OPERATORS_FOR_FLAGS(VideoCodecs)

constexpr VideoCodec selectVideoCodec(VideoCodecs encoders, VideoCodecs decoders)
{
    const auto common = encoders & decoders;
    if (common.testFlag(VideoCodec::H264Hardware))
        return VideoCodec::H264Hardware;
    if (common.testFlag(VideoCodec::Vp8Libvpx))
        return VideoCodec::Vp8Libvpx;
    return VideoCodec::None;
}

}
