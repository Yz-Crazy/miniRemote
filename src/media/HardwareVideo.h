#pragma once

#include "webrtc-m0/HardwareH264.h"

namespace remote {

const RemoteH264 &hardwareVideo();

inline bool supportsHardwareVideo(bool sending)
{
    const auto &api = hardwareVideo();
    if (sending) {
        if (!api.openEncoder)
            return false;
        auto *encoder = api.openEncoder(1920, 1080, 60, 8'000'000);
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
