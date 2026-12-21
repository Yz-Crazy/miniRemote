#include "M0H264Replay.h"
#include "M0LiveFrames.h"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QFile>
#include <QFileInfo>
#include <QProcess>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

#include <cstdio>

using namespace remote::m0;

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    auto args = app.arguments();
    QStringList tier;
    if (args.value(1) == "--tier") {
        tier = args.mid(1, 2);
        if (tier.size() != 2)
            return 2;
        args.remove(1, 2);
    }
    const bool incremental = args.value(1) == "--encode-live";
    if (args.size() != (incremental ? 5 : 4) || QFileInfo::exists(args.last())) {
        std::fputs("Expected [--tier name] [--encode-live] peer probe, source and new output file\n", stderr);
        return 2;
    }

    LiveFrames incoming;
    QProcess peer;
    peer.setProcessChannelMode(QProcess::ForwardedErrorChannel);
    tier << (incremental ? "--encode-live" : "--live") << args.at(args.size() - 2) << args.last();
    peer.start(args.at(incremental ? 2 : 1), tier, QIODevice::ReadOnly);
    const auto fail = [&](const char *reason) {
        std::fprintf(stderr, "%s: received=%lld bytes=%lld\n", reason,
                     static_cast<long long>(incoming.timestamps.size()), static_cast<long long>(incoming.total));
        if (peer.state() != QProcess::NotRunning) {
            peer.kill();
            peer.waitForFinished(2000);
        }
        return 1;
    };
    if (!peer.waitForStarted(5000)) {
        std::fprintf(stderr, "%s\n", qPrintable(peer.errorString()));
        return fail("start_live_peer");
    }

    QList<QByteArray> frames;
    QDeadlineTimer deadline(30000);
    do {
        if (deadline.hasExpired())
            return fail("live_pipe_timeout");
        peer.waitForReadyRead(int(deadline.remainingTime()));
        const auto chunk = peer.readAllStandardOutput();
#ifdef Q_OS_WIN
        if (!chunk.isEmpty() && !incoming.appendTimed(chunk, [] {
                LARGE_INTEGER ticks{};
                QueryPerformanceCounter(&ticks);
                return ticks.QuadPart;
            }))
            return fail(incoming.error);
#else
        if (!chunk.isEmpty() && !incoming.append(chunk))
            return fail(incoming.error);
#endif
        while (!incoming.ready.isEmpty())
            frames.append(incoming.ready.dequeue());
    } while (peer.state() != QProcess::NotRunning);
    if (peer.exitStatus() != QProcess::NormalExit || peer.exitCode() != 0) {
        std::fprintf(stderr, "peer_exit_code=%d crashed=%d\n", peer.exitCode(),
                     int(peer.exitStatus() == QProcess::CrashExit));
        return fail("live_peer_exit");
    }
    if (!incoming.finish())
        return fail(incoming.error);

    QFile file(args.last());
    if (!file.open(QIODevice::ReadOnly) || file.size() != incoming.total)
        return fail("live_file_size");
    const auto bytes = file.read(LiveFrames::maxStreamBytes + 1);
    const auto units = replayFrames(bytes, ReplayInput::Received);
    if (file.error() != QFile::NoError || units.size() != frames.size()) {
        std::fprintf(stderr, "file_error=%d access_units=%lld\n", int(file.error()),
                     static_cast<long long>(units.size()));
        return fail("live_access_unit_count");
    }
    for (qsizetype index = 0; index < units.size(); ++index) {
        if (units.at(index) != QByteArrayView(frames.at(index))) {
            std::fprintf(stderr, "frame_index=%lld file_bytes=%lld pipe_bytes=%lld\n",
                         static_cast<long long>(index), static_cast<long long>(units.at(index).size()),
                         static_cast<long long>(frames.at(index).size()));
            return fail("live_access_unit_mismatch");
        }
    }
#ifdef Q_OS_WIN
    const auto firstRead = incoming.arrivals.first().toInteger();
    const auto lastReceive = incoming.stats.value("last_receive_qpc").toInteger();
    if (firstRead <= 0 || firstRead >= lastReceive) {
        std::fprintf(stderr, "first_pipe_frame_qpc=%lld last_receive_qpc=%lld\n", firstRead, lastReceive);
        return fail("live_pipe_did_not_overlap");
    }
#endif
    incoming.stats.insert("matching_pipe_frames", int(frames.size()));
    incoming.stats.insert("queue_peak", int(incoming.peak));
    std::puts(QJsonDocument(incoming.stats).toJson(QJsonDocument::Compact).constData());
    return 0;
}
