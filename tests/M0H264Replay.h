#pragma once

#include "M0TextureSequence.h"

#include <QByteArrayView>
#include <QJsonArray>
#include <QJsonObject>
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
        if (!slice || end - start > 2 * 1024 * 1024 || frames.size() >= replayFrameCount)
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
    if (!finish(bytes.size()) || frames.size() != replayFrameCount)
        return {};
    return frames;
}

template <typename Decode, typename Clock>
QJsonObject measureDecode(const QList<QByteArrayView> &frames, qint64 frequency, Decode decode, Clock clock)
{
    QJsonObject report{{"status", "FAIL"}, {"qpc_frequency", frequency}};
    if (frames.size() != replayFrameCount || frequency <= 0)
        return report;
    std::array<qint64, replayFrameCount + 1> ticks{};
    int count = 0;
    ticks.front() = clock();
    for (const auto frame : frames) {
        if (!decode(frame))
            break;
        const auto now = clock();
        if (now <= ticks[count])
            break;
        ticks[++count] = now;
    }
    QJsonArray samples;
    for (int index = 0; index <= count; ++index)
        samples.append(ticks[index]);
    report.insert("decode_qpc", samples);
    report.insert("decoded_frames", count);
    if (count == replayFrameCount) {
        const auto elapsed = ticks.back() - ticks.front();
        report.insert("decode_fps", double(count) * frequency / elapsed);
        report.insert("status", "PASS");
    }
    return report;
}

inline int replayFrameAt(const TextureSequence &sequence, std::int64_t elapsed)
{
    const int next = sequence.currentFrame + 1;
    if (next == replayFrameCount)
        return elapsed >= sequence.durationTicks ? -1 : sequence.currentFrame;
    return elapsed * sequence.targetFps >= next * sequence.ticksPerSecond ? next : sequence.currentFrame;
}

}
