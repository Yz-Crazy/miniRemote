#pragma once

#include "H264LevelBridge.h"

#include <cstddef>
#include <cstdint>

struct MiniRemoteM0RtpStats {
    uint32_t frames;
    uint32_t packets;
    uint32_t fragmentedPackets;
    uint32_t aggregatedPackets;
    uint32_t maxPayloadBytes;
};

inline constexpr size_t miniRemoteM0MaxH264InputBytes = 32 * 1024 * 1024;

using MiniRemoteM0WriteFrame = bool (*)(void *context, const uint8_t *data, size_t size);

extern "C" MINIREMOTE_M0_RTC_API const char *miniremoteM0H264RtpRoundTrip(
    const uint8_t *annexB, size_t size, MiniRemoteM0WriteFrame writeFrame, void *context,
    MiniRemoteM0RtpStats *stats);
