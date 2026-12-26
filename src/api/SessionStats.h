#pragma once

#include <cstdint>
#include <optional>

namespace remote {

enum class SessionRoute { Unknown, DirectUdp, Relay };

/** Interval measurements exposed by a session. Time values are milliseconds. */
struct SessionStats {
    SessionRoute route = SessionRoute::Unknown;
    std::optional<double> rttMs;
    std::optional<double> frameMs;
    std::optional<double> fps;
    std::optional<double> videoMbps;
    std::optional<double> downMbps;
    std::optional<double> upMbps;
    std::optional<double> lossPercent;
    std::optional<double> acquireMs;
    std::optional<double> readbackMs;
    std::optional<double> captureQueueMs;
    std::optional<std::uint64_t> captureReplaced;
    std::optional<double> submitMs;
    std::optional<double> encoderWaitMs;
    std::optional<double> encodeMs;
    std::optional<double> sendDelayMs;
    std::optional<double> jitterBufferMs;
    std::optional<double> decodeMs;
    std::optional<double> sinkWaitMs;
    std::optional<std::uint64_t> sinkReplaced;

    bool hasValues() const
    {
        return route != SessionRoute::Unknown || rttMs || frameMs || fps || videoMbps || downMbps || upMbps ||
               lossPercent || acquireMs || readbackMs || captureQueueMs || captureReplaced || submitMs ||
               encoderWaitMs || encodeMs || sendDelayMs || jitterBufferMs || decodeMs || sinkWaitMs || sinkReplaced;
    }
};

} // namespace remote
