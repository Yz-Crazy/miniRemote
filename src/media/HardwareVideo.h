#pragma once

#include "api/VideoQuality.h"
#include "webrtc-m0/HardwareH264.h"

namespace remote {

const RemoteH264 &hardwareVideo();

inline bool supportsHardwareVideo(bool sending, const VideoQuality &quality = VideoQualities[2])
{
    const auto &api = hardwareVideo();
    if (sending) {
        if (!api.openEncoder)
            return false;
        auto *encoder = api.openEncoder(quality.limit.width, quality.limit.height, quality.fps, quality.maxBitrate);
        if (!encoder)
            return false;
        api.closeEncoder(encoder);
    } else {
        auto *decoder = api.openDecoder();
        if (!decoder)
            return false;
        api.closeDecoder(decoder);
    }
    return true;
}

}
