#pragma once

#include "webrtc-m0/VideoStats.h"

#include <QVariantMap>
#include <algorithm>

namespace remote {

inline QVariantMap videoMetrics(const RemoteVideoStats &previous, const RemoteVideoStats &current)
{
    QVariantMap metrics;
    if (current.rttMs >= 0)
        metrics.insert("rttMs", current.rttMs);
    if (current.route == RemoteVideoStats::DirectUdp)
        metrics.insert("route", "direct_udp");
    else if (current.route == RemoteVideoStats::Relay)
        metrics.insert("route", "relay");
    if (previous.timestampUs <= 0 || current.timestampUs <= previous.timestampUs ||
        previous.pairChanges != current.pairChanges || previous.route != current.route)
        return metrics;

    const double intervalUs = double(current.timestampUs - previous.timestampUs);
    if (previous.bytesReceived >= 0 && current.bytesReceived >= previous.bytesReceived)
        metrics.insert("downMbps", 8.0 * (current.bytesReceived - previous.bytesReceived) / intervalUs);
    if (previous.bytesSent >= 0 && current.bytesSent >= previous.bytesSent)
        metrics.insert("upMbps", 8.0 * (current.bytesSent - previous.bytesSent) / intervalUs);
    if (previous.videoSsrc < 0 || previous.videoSsrc != current.videoSsrc)
        return metrics;
    if (previous.videoPayloadBytes >= 0 && current.videoPayloadBytes >= previous.videoPayloadBytes)
        metrics.insert("videoMbps", 8.0 * (current.videoPayloadBytes - previous.videoPayloadBytes) / intervalUs);
    if (previous.framesDecoded >= 0 && current.framesDecoded > previous.framesDecoded &&
        previous.processingMs >= 0 && current.processingMs >= previous.processingMs)
        metrics.insert("frameMs", (current.processingMs - previous.processingMs) /
                                  (current.framesDecoded - previous.framesDecoded));
    if (previous.packetsReceived >= 0 && current.packetsReceived >= previous.packetsReceived) {
        const auto received = current.packetsReceived - previous.packetsReceived;
        const auto lost = std::max<int64_t>(0, current.packetsLost - previous.packetsLost);
        if (received + lost > 0)
            metrics.insert("lossPercent", 100.0 * lost / (received + lost));
    }
    return metrics;
}

}
