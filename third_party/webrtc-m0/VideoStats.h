#pragma once

#include <cstdint>

struct RemoteVideoStats {
    enum Route : int32_t { Unknown, DirectUdp, Relay };
    Route route = Unknown;
    uint32_t pairChanges = 0;
    int64_t timestampUs = 0;
    double rttMs = -1;
    int64_t bytesReceived = -1;
    int64_t bytesSent = -1;
    int64_t videoSsrc = -1;
    int64_t packetsReceived = -1;
    int64_t packetsLost = 0;
    int64_t framesDecoded = -1;
    double processingMs = -1;
    int64_t videoPayloadBytes = -1;
};
