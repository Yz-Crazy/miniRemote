#pragma once

#include "M0TextureSequence.h"

#include <QByteArrayView>
#include <QList>

namespace remote::m0 {

constexpr int maxReplayBytes = 16 * 1024 * 1024;

enum class ReplayInput { Source, Received };

inline QList<QByteArrayView> replayFrames(QByteArrayView bytes, ReplayInput input = ReplayInput::Source)
{
    QList<QByteArrayView> frames;
    if (bytes.isEmpty() || bytes.size() > maxReplayBytes)
        return {};
    qsizetype start = -1;
    bool slice = false;
    bool sps = false;
    bool pps = false;
    auto finish = [&](qsizetype end) {
        if (!slice || end - start > 2 * 1024 * 1024 || frames.size() >= fixtureFps)
            return false;
        frames.append(bytes.sliced(start, end - start));
        return true;
    };
    constexpr QByteArrayView prefix("\0\0\1", 3);
    for (auto pos = bytes.indexOf(prefix); pos >= 0;) {
        const auto next = bytes.indexOf(prefix, pos + 3);
        auto end = next < 0 ? bytes.size() : next;
        while (end > pos + 3 && bytes[end - 1] == 0)
            --end;
        if (pos + 4 >= end || (bytes[pos + 3] & 0x80))
            return {};
        const auto offset = pos > 0 && bytes[pos - 1] == 0 ? pos - 1 : pos;
        const int type = bytes[pos + 3] & 31;
        // WebRTC's keyframe SPS rewriter drops the AUD. Keep the received bytes intact.
        if (input == ReplayInput::Received && offset == 0 && type == 7)
            start = 0;
        if (type == 9) {
            if (start < 0 ? offset != 0 : !finish(offset))
                return {};
            start = offset;
            slice = false;
        } else if (start < 0) {
            return {};
        } else if (type == 7) {
            if (pos + 7 >= end || bytes[pos + 4] != 100 || bytes[pos + 6] != 51)
                return {};
            sps = true;
        } else if (type == 8) {
            pps = true;
        } else if (type == 1 || type == 5) {
            if (!sps || !pps || (type == 5) != frames.isEmpty())
                return {};
            slice = true;
        }
        pos = next;
    }
    if (!finish(bytes.size()) || frames.size() != fixtureFps)
        return {};
    return frames;
}

inline int replayFrameAt(const TextureSequence &sequence, std::int64_t elapsed)
{
    const int next = sequence.currentFrame + 1;
    if (next == fixtureFps)
        return elapsed >= sequence.durationTicks ? -1 : sequence.currentFrame;
    return elapsed * fixtureFps >= next * sequence.ticksPerSecond ? next : sequence.currentFrame;
}

}
