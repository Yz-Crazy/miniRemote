#include "M0TextureSequence.h"
#include "M0H264Replay.h"
#include "M0LiveFrames.h"

#include <QtTest>

using namespace remote::m0;

class M0TextureSequenceTest : public QObject {
    Q_OBJECT

private slots:
    void liveRenderCadence_data()
    {
        QTest::addColumn<int>("refresh");
        QTest::addColumn<bool>("latest");
        QTest::addColumn<bool>("overflow");
        QTest::newRow("old-75Hz") << 75 << false << true;
        QTest::newRow("60Hz") << 60 << true << false;
        QTest::newRow("75Hz") << 75 << true << false;
        QTest::newRow("240Hz") << 240 << false << false;
    }

    void liveRenderCadence()
    {
        QFETCH(int, refresh);
        QFETCH(bool, latest);
        QFETCH(bool, overflow);
        LiveFrames live;
        TextureSequence sequence(1200, 1);
        int incoming = 0;
        int decoded = 0;
        for (int tick = 1; tick <= refresh; ++tick) {
            const int due = tick * fixtureFps / refresh;
            while (incoming < due) {
                if (!live.append("1 " + QByteArray::number(incoming) + '\n' + char(incoming))) {
                    QVERIFY(overflow);
                    QCOMPARE(live.error, "live_queue_full");
                    return;
                }
                ++incoming;
            }
            if (live.ready.isEmpty())
                continue;
            QVERIFY(live.consumeForRender(latest, [&](QByteArrayView bytes) {
                return bytes.size() == 1 && bytes[0] == decoded++;
            }));
            if (!overflow)
                QCOMPARE(decoded, due);
            sequence.select(tick % textureCount, decoded - 1);
            sequence.recordSwap(tick * 1200 / refresh, 0);
        }
        QVERIFY(!overflow);
        QCOMPARE(decoded, fixtureFps);
        QCOMPARE(sequence.swaps.size(), size_t(qMin(refresh, fixtureFps)));
        QCOMPARE(sequence.swaps.back().frameId, fixtureFps - 1);
        QVERIFY(live.peak <= 2);
        QVERIFY(live.ready.isEmpty());
    }

    void failedTransferDoesNotConsumeLaterReferences()
    {
        LiveFrames live;
        QVERIFY(live.append("1 1\na1 2\nb1 3\nc"));
        QVERIFY(!live.consumeForRender(true, [](QByteArrayView bytes) { return bytes != "b"; }));
        QCOMPARE(live.ready.size(), 2);
        QCOMPARE(live.ready.head(), "b");
    }

    void unpacedDecodeIncludesFirstFrameAndRejectsPartialRuns()
    {
        const QList<QByteArrayView> frames(fixtureFps, QByteArrayView("frame"));
        qint64 now = 5000;
        int calls = 0;
        auto decode = [&](QByteArrayView) {
            now += calls++ == 0 ? 101 : 1;
            return true;
        };
        auto clock = [&] { return now; };
        const auto report = measureDecode(frames, 1000, decode, clock);
        QCOMPARE(report.value("status").toString(), "PASS");
        QCOMPARE(report.value("decode_fps").toDouble(), 120000.0 / 220);
        QCOMPARE(report.value("decode_qpc").toArray().size(), 121);
        QCOMPARE(calls, 120);
        calls = 0;
        const auto failed = measureDecode(frames, 1000, [&](QByteArrayView frame) {
            return calls < 47 && decode(frame);
        }, clock);
        QCOMPARE(failed.value("status").toString(), "FAIL");
        QCOMPARE(failed.value("decoded_frames").toInt(), 47);
        QVERIFY(!failed.contains("decode_fps"));
        const auto stalled = measureDecode(frames, 1000, [](QByteArrayView) { return true; }, clock);
        QCOMPARE(stalled.value("status").toString(), "FAIL");
        QVERIFY(!stalled.contains("decode_fps"));
    }

    void liveFramesSurviveSplitReadsAndTimestampWrap()
    {
        LiveFrames live;
        const QByteArray payload("a\n\0b", 4);
        for (int index = 0; index < fixtureFps; ++index) {
            const quint32 timestamp = 0xffffff00u + index * 750u;
            const auto wire = "4 " + QByteArray::number(timestamp) + '\n' + payload;
            for (const auto byte : wire)
                QVERIFY(live.append(QByteArray(1, byte)));
            QCOMPARE(live.ready.dequeue(), payload);
        }
        const QJsonObject stats{{"received_bytes", 480}, {"received_rtp_timestamps", live.timestamps}};
        QVERIFY(live.append(QJsonDocument(stats).toJson()));
        QVERIFY(live.finish());
        QCOMPARE(live.peak, 1);
        QVERIFY(!live.append("extra"));
    }

    void liveTimingsUseOneClockReadingPerCompletedBatch()
    {
        LiveFrames live;
        qint64 now = 1000;
        auto clock = [&] { return ++now; };
        for (int index = 0; index < fixtureFps; index += 2) {
            QVERIFY(live.appendTimed("2 " + QByteArray::number(index) + "\na", clock));
            QCOMPARE(live.arrivals.size(), index);
            QVERIFY(live.appendTimed("b1 " + QByteArray::number(index + 1) + "\nc", clock));
            QCOMPARE(live.arrivals.at(index).toInteger(), 1001 + index / 2);
            QCOMPARE(live.arrivals.at(index + 1).toInteger(), now);
            QCOMPARE(live.ready.dequeue(), "ab");
            QCOMPARE(live.ready.dequeue(), "c");
        }
        const QJsonObject stats{{"received_bytes", 180}, {"received_rtp_timestamps", live.timestamps}};
        QVERIFY(live.appendTimed(QJsonDocument(stats).toJson(), clock));
        QVERIFY(live.finish());
        QCOMPARE(now, 1060);
        QCOMPARE(live.stats.value("first_pipe_frame_qpc").toInteger(), 1001);
        QCOMPARE(live.stats.value("pipe_qpc").toArray(), live.arrivals);
    }

    void liveFramesRejectInvalidOrBackloggedStreams()
    {
        for (const auto *wire : {"0 1\n", "2097153 1\n", "1 bad\n", "1 4\na1 4\nb", "1 3\na1 2\nb"}) {
            LiveFrames invalid;
            QVERIFY(!invalid.append(wire));
            QVERIFY(!invalid.finish());
        }
        LiveFrames incomplete;
        QVERIFY(incomplete.append("4 75\nabc"));
        QVERIFY(!incomplete.finish());
        LiveFrames full;
        for (int index = 0; index < LiveFrames::capacity; ++index)
            QVERIFY(full.append("1 " + QByteArray::number(index) + "\na"));
        QVERIFY(!full.append("1 9000\nb"));
        QCOMPARE(full.ready.size(), LiveFrames::capacity);
        QCOMPARE(full.error, "live_queue_full");
    }

    void replayPreservesAccessUnitsAndRejectsIncompleteStreams()
    {
        const auto first = QByteArray::fromHex("00000001091000000167640033aa00000168ee00000165ff");
        const auto delta = QByteArray::fromHex("00000109300000000141ab00000141ff");
        const auto stream = first + delta.repeated(119);
        const auto frames = replayFrames(stream);
        QCOMPARE(frames.size(), 120);
        QCOMPARE(frames.front(), QByteArrayView(first));
        QCOMPARE(frames.back(), QByteArrayView(delta));
        QVERIFY(replayFrames(stream.sliced(first.size())).isEmpty());
        QVERIFY(replayFrames(stream + delta).isEmpty());
        QVERIFY(replayFrames(stream.chopped(delta.size())).isEmpty());
        QVERIFY(replayFrames(stream + first).isEmpty());
        QVERIFY(replayFrames(stream.chopped(delta.size()) + first).isEmpty());
        QVERIFY(replayFrames(stream.sliced(6)).isEmpty());
        QVERIFY(replayFrames(stream.chopped(delta.size()) + QByteArray::fromHex("0000010930")).isEmpty());
    }

    void receivedKeyframeMayStartWithSpsWithoutLosingBytes()
    {
        const auto aud = QByteArray::fromHex("000000010910");
        const auto first = QByteArray::fromHex("0000000167640033aa0000000168ee0000000106ff0000000165ff0000000165ab");
        const auto delta = QByteArray::fromHex("0000000109300000000141ab0000000141ff");
        const auto stream = first + delta.repeated(119);
        const auto received = ReplayInput::Received;
        const auto frames = replayFrames(stream, received);
        QCOMPARE(frames.size(), 120);
        QCOMPARE(frames.front(), QByteArrayView(first));
        QCOMPARE(frames.at(1), QByteArrayView(delta));
        QCOMPARE(frames.back(), QByteArrayView(delta));
        QVERIFY(replayFrames(stream).isEmpty());
        QCOMPARE(replayFrames(aud + stream, received).size(), 120);
        QVERIFY(replayFrames("x" + stream, received).isEmpty());
        QVERIFY(replayFrames(stream.sliced(9), received).isEmpty());
        QVERIFY(replayFrames(first + delta.sliced(6) + delta.repeated(118), received).isEmpty());
        QVERIFY(replayFrames(first + first + delta.repeated(118), received).isEmpty());
    }

    void replayRejectsTruncatedNalsAndMissingParameters()
    {
        const auto aud = QByteArray::fromHex("0000010910");
        const auto sps = QByteArray::fromHex("00000167640033aa");
        const auto pps = QByteArray::fromHex("00000168ee");
        const auto idr = QByteArray::fromHex("00000165ff");
        const auto tail = QByteArray::fromHex("000001093000000141ab").repeated(119);
        QCOMPARE(replayFrames(aud + sps + pps + idr + tail).size(), 120);
        for (const auto &first : {aud.chopped(1) + sps + pps + idr, aud + sps + pps.chopped(1) + idr,
                                  aud + sps + pps + idr.chopped(1), aud + pps + idr, aud + sps + idr,
                                  aud + sps + pps + QByteArray::fromHex("000001e5ff"),
                                  aud + QByteArray::fromHex("00000167640032aa") + pps + idr}) {
            QVERIFY(replayFrames(first + tail).isEmpty());
        }
        const auto stream = aud + sps + pps + idr + tail;
        QVERIFY(replayFrames(stream + QByteArray::fromHex("000001")).isEmpty());
        QVERIFY(replayFrames(stream + QByteArray(2 * 1024 * 1024, 'x')).isEmpty());
        QVERIFY(replayFrames(stream + QByteArray(maxReplayBytes, 'x')).isEmpty());
    }

    void lowerTiersKeepAllFramesAcrossMultipleSeconds()
    {
        for (const int fps : {30, 60}) {
            TextureSequence sequence(1200, replayFrameCount / fps, fps);
            const int interval = 1200 / fps;
            for (int frame = 0; frame < replayFrameCount; ++frame) {
                const int due = frame * interval;
                QCOMPARE(replayFrameAt(sequence, due - 1), frame - 1);
                QCOMPARE(replayFrameAt(sequence, due), frame);
                sequence.select(frame % textureCount, frame);
                sequence.recordSwap(due + 1, 0);
            }
            QCOMPARE(sequence.inWindowSwaps, replayFrameCount);
            QCOMPARE(replayFrameAt(sequence, sequence.durationTicks - 1), 119);
            QCOMPARE(replayFrameAt(sequence, sequence.durationTicks), -1);
        }
    }

    void delayedReplayDoesNotSkipReferenceFrames()
    {
        TextureSequence sequence(1200, 1);
        QCOMPARE(replayFrameAt(sequence, 0), 0);
        sequence.select(0, 0);
        QCOMPARE(replayFrameAt(sequence, 9), 0);
        QCOMPARE(replayFrameAt(sequence, 65), 1);
        QCOMPARE(replayFrameAt(sequence, 1201), 1);
        sequence.select(1, 119);
        QCOMPARE(replayFrameAt(sequence, 1199), 119);
        QCOMPARE(replayFrameAt(sequence, 1200), -1);
    }

    void sourceTicksSkipLateFramesAndStopAtDeadline()
    {
        TextureSequence sequence(10'000'000, 120);
        QCOMPARE(sequence.frameAt(-1), -1);
        QCOMPARE(sequence.frameAt(0), 0);
        QCOMPARE(sequence.frameAt(83'333), 0);
        QCOMPARE(sequence.frameAt(83'334), 1);
        QCOMPARE(sequence.frameAt(500'000), 6);
        QCOMPARE(sequence.frameAt(1'199'999'999), 14'399);
        QCOMPARE(sequence.frameAt(1'200'000'000), -1);
    }

    void busyTexturesAreNotOverwritten()
    {
        TextureSequence sequence(1000, 1);
        auto busy = [](int) { return false; };
        for (int index = 0; index < textureCount; ++index) {
            QCOMPARE(sequence.availableTexture(busy), index);
            sequence.select(index, index);
        }
        QCOMPARE(sequence.availableTexture(busy), -1);
        QCOMPARE(sequence.availableTexture([](int index) { return index == 2; }), -1);
        QCOMPARE(sequence.availableTexture([](int index) { return index == 1; }), 1);
        sequence.select(1, 4);
        QCOMPARE(sequence.reuses, 1);
        QCOMPARE(sequence.availableTexture(busy), -1);
    }

    void swapsExcludeEmptyAndRepeatedRepaints()
    {
        TextureSequence sequence(1000, 1);
        sequence.recordSwap(0, 0);
        sequence.select(0, 0);
        sequence.recordSwap(8, 0);
        sequence.recordSwap(12, 0);
        sequence.select(1, 1);
        sequence.select(2, 3);
        sequence.recordSwap(31, 0);
        QCOMPARE(sequence.swaps.size(), 2u);
        QCOMPARE(sequence.inWindowSwaps, 2);
        QCOMPARE(sequence.swaps.front().ticks, 8);
        QCOMPARE(sequence.swaps.back().frameId, 3);
    }

    void lateSwapKeepsCameraIdWithoutIncreasingRate()
    {
        TextureSequence sequence(1000, 1);
        sequence.select(0, 118);
        sequence.recordSwap(1499, 500);
        sequence.select(1, 119);
        sequence.recordSwap(1500, 500);
        sequence.recordSwap(1510, 500);
        QCOMPARE(sequence.swaps.size(), 2u);
        QCOMPARE(sequence.swaps.back().frameId, 119);
        QCOMPARE(sequence.inWindowSwaps, 1);
    }

    void markerHasGuardsAndComplementaryBits()
    {
        for (const int frame : {0, 1, 0x1234, 14399}) {
            QVERIFY(!whiteCell(frame, 0));
            QVERIFY(whiteCell(frame, markerCells - 2));
            int decoded = 0;
            for (int cell = 0; cell < markerCells; cell += 2) {
                QVERIFY(whiteCell(frame, cell) != whiteCell(frame, cell + 1));
                if (cell > 0 && cell < markerCells - 2)
                    decoded = (decoded << 1) | whiteCell(frame, cell);
            }
            QCOMPARE(decoded, frame);
        }
    }
};

QTEST_APPLESS_MAIN(M0TextureSequenceTest)
#include "M0TextureSequenceTest.moc"
