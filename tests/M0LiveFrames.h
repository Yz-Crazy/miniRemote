#pragma once

#include "M0TextureSequence.h"

#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQueue>

namespace remote::m0 {

struct LiveFrames {
    static constexpr int capacity = 8;
    static constexpr int maxFrameBytes = 2 * 1024 * 1024;
    static constexpr int maxStreamBytes = 8 * 1024 * 1024;
    static constexpr int maxStatsBytes = 16384;
    QQueue<QByteArray> ready;
    QJsonArray timestamps;
    QJsonArray arrivals;
    QJsonObject stats;
    QByteArray buffer;
    qsizetype total = 0;
    qsizetype peak = 0;
    const char *error = nullptr;

    bool consumeForRender(bool latest, auto transfer)
    {
        const qsizetype count = latest ? ready.size() : qMin(qsizetype(1), ready.size());
        for (qsizetype index = 0; index < count; ++index) {
            if (!transfer(QByteArrayView(ready.head())))
                return false;
            ready.dequeue();
        }
        return count > 0;
    }

    bool fail(const char *reason)
    {
        if (!error)
            error = reason;
        return false;
    }

    bool append(const QByteArray &chunk)
    {
        if (error || !stats.isEmpty() || chunk.size() > maxStreamBytes + maxStatsBytes + 32 * replayFrameCount)
            return fail("unexpected_live_data");
        buffer.append(chunk);
        while (timestamps.size() < replayFrameCount) {
            const auto newline = buffer.indexOf('\n');
            if (newline < 0)
                return buffer.size() <= 32 || fail("live_header_too_long");
            if (newline > 32)
                return fail("live_header_too_long");
            const auto header = buffer.first(newline);
            const auto space = header.indexOf(' ');
            bool valid = false;
            const int size = space > 0 ? header.first(space).toInt(&valid) : 0;
            if (!valid || size <= 0 || size > maxFrameBytes || total + size > maxStreamBytes)
                return fail("invalid_live_frame_size");
            const auto timestamp = header.sliced(space + 1).toUInt(&valid);
            if (!valid || header != QByteArray::number(size) + ' ' + QByteArray::number(timestamp))
                return fail("invalid_live_timestamp");
            if (!timestamps.isEmpty()) {
                const auto delta = timestamp - quint32(timestamps.last().toInteger());
                if (!delta || delta >= 0x80000000u)
                    return fail("live_timestamp_order");
            }
            if (buffer.size() < newline + 1 + size)
                return true;
            if (ready.size() >= capacity)
                return fail("live_queue_full");
            ready.enqueue(buffer.sliced(newline + 1, size));
            peak = qMax(peak, ready.size());
            total += size;
            timestamps.append(qint64(timestamp));
            buffer.remove(0, newline + 1 + size);
        }
        return buffer.size() <= maxStatsBytes || fail("live_stats_too_large");
    }

    bool appendTimed(const QByteArray &chunk, auto clock)
    {
        if (!append(chunk))
            return false;
        if (arrivals.size() < timestamps.size()) {
            const qint64 now = clock();
            while (arrivals.size() < timestamps.size())
                arrivals.append(now);
        }
        return true;
    }

    bool finish()
    {
        if (error || timestamps.size() != replayFrameCount)
            return fail("incomplete_live_stream");
        stats = QJsonDocument::fromJson(buffer).object();
        if (stats.value("received_bytes").toInteger() != total
            || stats.value("received_rtp_timestamps").toArray() != timestamps)
            return fail("live_stats_mismatch");
        if (!arrivals.isEmpty()) {
            stats.insert("pipe_qpc", arrivals);
            stats.insert("first_pipe_frame_qpc", arrivals.first());
        }
        return true;
    }
};

}
