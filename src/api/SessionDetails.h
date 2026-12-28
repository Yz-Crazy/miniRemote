#pragma once

#include <string>

namespace remote {

/** Connection and media details presented by a connected viewer session. */
struct SessionDetails {
    std::string viewerAddress;
    std::string hostAddress;
    std::string hostVersion;
    std::string viewerVersion;
    std::string hostSystem;
    std::string viewerSystem;
    std::string captureMethod;
    std::string videoCodec;
    bool available = false;
    bool loopback = false;
    bool relativeMouse = false;
    bool qualitySupported = false;
    bool gameSupported = false;
    int extraQualityTiers = 0;
    int baseQualityTiers = 7; // 720p30, 1080p30/60 unless explicitly restricted
    bool rtc = false;
    bool videoReady = false;
    bool qualityPending = false;
    bool qualityRejected = false;
    bool audio = false;
    bool hardwareVideo = false;
    bool openH264Encoder = false;
    bool ffmpegDecoder = false;
    int qualityIndex = 0;
};

} // namespace remote
