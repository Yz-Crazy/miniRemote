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
    int64_t framesEncoded = -1;
    double encodeMs = -1;
    int64_t packetsSent = -1;
    double sendDelayMs = -1;
    double decodeMs = -1;
    int64_t jitterFrames = -1;
    double jitterBufferMs = -1;
    int64_t encoderInputs = -1;
    double encoderWaitMs = -1;
    int64_t framesTaken = -1;
    double sinkWaitMs = -1;
    int64_t sinkReplaced = -1;
};
