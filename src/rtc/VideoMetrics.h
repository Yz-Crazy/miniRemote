#pragma once

#include "api/SessionStats.h"
#include "webrtc-m0/VideoStats.h"

#include <algorithm>
#include <cmath>

namespace remote {

inline SessionStats videoMetrics(const RemoteVideoStats &previous, const RemoteVideoStats &current)
{
    SessionStats metrics;
    if (current.rttMs >= 0)
        metrics.rttMs = current.rttMs;
    if (current.route == RemoteVideoStats::DirectUdp)
        metrics.route = SessionRoute::DirectUdp;
    else if (current.route == RemoteVideoStats::Relay)
        metrics.route = SessionRoute::Relay;
    if (previous.timestampUs <= 0 || current.timestampUs <= previous.timestampUs ||
        previous.pairChanges != current.pairChanges || previous.route != current.route)
        return metrics;

    const double intervalUs = double(current.timestampUs - previous.timestampUs);
    if (previous.bytesReceived >= 0 && current.bytesReceived >= previous.bytesReceived)
        metrics.downMbps = 8.0 * (current.bytesReceived - previous.bytesReceived) / intervalUs;
    if (previous.bytesSent >= 0 && current.bytesSent >= previous.bytesSent)
        metrics.upMbps = 8.0 * (current.bytesSent - previous.bytesSent) / intervalUs;
    if (previous.videoSsrc < 0 || previous.videoSsrc != current.videoSsrc)
        return metrics;
    if (previous.videoPayloadBytes >= 0 && current.videoPayloadBytes >= previous.videoPayloadBytes)
        metrics.videoMbps = 8.0 * (current.videoPayloadBytes - previous.videoPayloadBytes) / intervalUs;
    const auto average = [&](std::optional<double> &result, int64_t before, int64_t after,
                             double startMs, double endMs) {
        if (before >= 0 && after > before && startMs >= 0 && endMs >= startMs && std::isfinite(endMs))
            result = (endMs - startMs) / (after - before);
    };
    average(metrics.encodeMs, previous.framesEncoded, current.framesEncoded, previous.encodeMs, current.encodeMs);
    average(metrics.encoderWaitMs, previous.encoderInputs, current.encoderInputs,
            previous.encoderWaitMs, current.encoderWaitMs);
    average(metrics.sinkWaitMs, previous.framesTaken, current.framesTaken, previous.sinkWaitMs, current.sinkWaitMs);
    if (previous.sinkReplaced >= 0 && current.sinkReplaced >= previous.sinkReplaced &&
        (current.framesTaken > previous.framesTaken || current.sinkReplaced > previous.sinkReplaced))
        metrics.sinkReplaced = std::uint64_t(current.sinkReplaced - previous.sinkReplaced);
    average(metrics.sendDelayMs, previous.packetsSent, current.packetsSent,
            previous.sendDelayMs, current.sendDelayMs);
    average(metrics.jitterBufferMs, previous.jitterFrames, current.jitterFrames,
            previous.jitterBufferMs, current.jitterBufferMs);
    average(metrics.decodeMs, previous.framesDecoded, current.framesDecoded, previous.decodeMs, current.decodeMs);
    average(metrics.frameMs, previous.framesDecoded, current.framesDecoded, previous.processingMs, current.processingMs);
    if (previous.packetsReceived >= 0 && current.packetsReceived >= previous.packetsReceived) {
        const auto received = current.packetsReceived - previous.packetsReceived;
        const auto lost = std::max<int64_t>(0, current.packetsLost - previous.packetsLost);
        if (received + lost > 0)
            metrics.lossPercent = 100.0 * lost / (received + lost);
    }
    return metrics;
}

}
