#include "TestPeer.h"
#include "media/PreviewSource.h"
#include "session/Session.h"

#include <QJsonDocument>
#include <QSemaphore>
#include <QTemporaryDir>
#include <QWebSocket>
#include <QtTest>
#include <algorithm>
#include <atomic>

using namespace remote;
using remote::test::TestPeer;

namespace {

NativePlan probe(bool sending, std::span<const VideoPath> excluded, bool = false)
{
    NativePlan plan;
    for (int i = 0; i < 2; ++i) {
        for (bool hevc : {true, false}) {
            auto &index = hevc ? plan.offer.hevc : plan.offer.avc;
            for (auto kind : {VideoPath::Vendor, VideoPath::Dxva}) {
                if (index >= 0 || (sending && kind == VideoPath::Dxva))
                    continue;
                const VideoPath path{std::uint64_t(10 + i), kind, hevc};
                if (std::find(excluded.begin(), excluded.end(), path) == excluded.end()) {
                    index = i;
                    (hevc ? plan.hevc : plan.avc) = path;
                }
            }
        }
    }
    plan.offer.software = plan.offer.avc < 0 &&
        std::find(excluded.begin(), excluded.end(), VideoPath{0, VideoPath::Software}) == excluded.end();
    return plan;
}

NativePlan probeGame(bool sending, std::span<const VideoPath> excluded, bool)
{
    auto plan = probe(sending, excluded);
    plan.offer.hevc = -1;
    const auto game = plan.path(VideoCodec::H264High51, sending);
    plan.offer.game = plan.offer.avc >= 0 && std::find(excluded.begin(), excluded.end(), game) == excluded.end();
    return plan;
}

std::vector<VideoPath> encoderPaths, decoderPaths;
bool loseDecoder = false;
bool failRtc = false;

std::unique_ptr<VideoPeer> create(bool sending, const QHostAddress &local, const QHostAddress &peer,
                                  const VideoProfile &profile, VideoPath path, bool &missing)
{
    (sending ? encoderPaths : decoderPaths).push_back(path);
    missing = !sending && loseDecoder && decoderPaths.size() == 2;
    if (missing || (failRtc && sending && encoderPaths.size() == 2))
        return {};
    return TestPeer::create(sending, local, peer, profile.audio, profile.input, profile.codec);
}

const VideoPeer::Factory factory{TestPeer::capabilities, TestPeer::create, nullptr,
                                [](bool sending) { return probe(sending, {}).offer; }, probe, create};

} // namespace

class RecoveryTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase()
    {
#ifdef Q_OS_WIN
        QVERIFY(QSslSocket::setActiveBackend("openssl"));
#endif
    }

    void pendingProbe_data()
    {
        QTest::addColumn<QString>("scenario");
        for (const auto name : {"viewer-cancel", "host-cancel", "timeout", "revoke", "expired", "unavailable"})
            QTest::newRow(name) << QString::fromLatin1(name);
    }

    void pendingProbe()
    {
        QFETCH(QString, scenario);
        const bool sending = scenario != "viewer-cancel";
        struct Gate {
            QSemaphore resume;
            std::atomic<bool> entered = false, finished = false, mainThread = false;
        };
        auto gate = std::make_shared<Gate>();
        auto slow = factory;
        slow.probe = [gate, sending, scenario](bool tx, std::span<const VideoPath> excluded, bool initial) {
            if (tx == sending && initial && !gate->entered.exchange(true)) {
                gate->mainThread = QThread::isMainThread();
                gate->resume.tryAcquire(1, 12000);
                gate->finished = true;
                if (scenario != "revoke" && scenario != "expired")
                    return NativePlan{};
            }
            return probe(tx, excluded);
        };
        QTemporaryDir data;
        QVERIFY(data.isValid());
        const auto codecs = VideoCodec::H265Main41 | VideoCodec::H264Hardware;
        QScopedValueRollback<VideoCodecs> encoders(TestPeer::encoders, codecs);
        QScopedValueRollback<VideoCodecs> decoders(TestPeer::decoders, codecs);
        Session host(Session::Host, data.filePath("host"), nullptr, 3000);
        if (scenario == "expired")
            QVERIFY(host.setRefreshPolicy(Session::Hourly));
        Session viewer(Session::Viewer, data.filePath("viewer"));
        host.setVideoFactory(slow);
        viewer.setVideoFactory(slow, Session::ViewerVideo::NativeOnly);
        int captured = 0;
        PreviewSource source(host, [&] {
            ++captured;
            QImage frame(320, 180, QImage::Format_RGB32);
            frame.fill(Qt::red);
            return frame;
        });
        QVERIFY(host.setInputReceiver([](const InputEvent &) {}));
        host.grantControl(true);
        QVERIFY(host.startListening(0));
        const auto code = host.temporaryPassword();
        viewer.connectTo(host.deviceId(), code);
        QTRY_VERIFY(gate->entered.load());
        QVERIFY(!gate->mainThread && !gate->finished);
        QCOMPARE(captured, 0);
        QCOMPARE(host.state(), Session::Verifying);
        QVERIFY(!viewer.sendInput({InputEvent::KeyDown, 65}));
        if (scenario == "expired") {
            QTRY_VERIFY(!host.temporaryPassword().isEmpty() && host.temporaryPassword() != code);
            gate->resume.release();
            QTRY_COMPARE(host.state(), Session::Idle);
            QTRY_COMPARE(viewer.state(), Session::Idle);
            QVERIFY(host.status().contains("验证码验证失败"));
            QCOMPARE(captured, 0);
            return;
        }
        if (scenario == "timeout" || scenario == "unavailable") {
            if (scenario == "unavailable")
                gate->resume.release();
            QTRY_COMPARE_WITH_TIMEOUT(host.state(), Session::Idle, 9500);
            QTRY_COMPARE(viewer.state(), Session::Idle);
            if (scenario == "timeout") {
                QVERIFY(host.status().contains("超时") || viewer.status().contains("超时"));
                QVERIFY(!gate->finished);
                gate->resume.release();
            }
            QTRY_VERIFY(gate->finished.load());
            QCOMPARE(captured, 0);
            return;
        }
        if (scenario == "revoke") {
            host.setControlAllowed(false);
            gate->resume.release();
            QTRY_VERIFY(viewer.hasPreviewFrame());
            QVERIFY(!viewer.controlAllowed() && !host.controlAllowed());
        } else {
            (sending ? host : viewer).disconnectPeer();
            QTRY_COMPARE(host.state(), Session::Idle);
            QTRY_COMPARE(viewer.state(), Session::Idle);
            QCOMPARE(captured, 0);
            viewer.connectTo(host.deviceId(), host.temporaryPassword());
            gate->resume.release();
            QTRY_VERIFY(gate->finished.load());
            QTRY_VERIFY(viewer.hasPreviewFrame());
            QVERIFY(viewer.controlAllowed());
        }
        QCOMPARE(viewer.state(), Session::Connected);
        viewer.disconnectPeer();
        QTRY_COMPARE(host.state(), Session::Idle);
    }

    void negotiatedQuality_data()
    {
        QTest::addColumn<QString>("scenario");
        for (const auto name : {"avc", "hevc", "sparse", "legacy-host", "legacy-viewer", "mixed-recovery", "sparse-software"})
            QTest::newRow(name) << QString::fromLatin1(name);
    }

    void negotiatedQuality()
    {
        QFETCH(QString, scenario);
        const bool legacy = scenario.startsWith("legacy");
        const bool avc = scenario == "avc" || scenario == "mixed-recovery";
        const bool sparseSoftware = scenario == "sparse-software";
        const auto codecs = VideoCodec::H265Main41 | VideoCodec::H265Main51 | VideoCodec::H265Main61 |
                            VideoCodec::H264High51 | VideoCodec::H264High52 | VideoCodec::H264Software |
                            VideoCodec::H264SoftwareEncode | VideoCodec::H264SoftwareDecode;
        QScopedValueRollback<VideoCodecs> encoders(TestPeer::encoders, codecs);
        QScopedValueRollback<VideoCodecs> decoders(TestPeer::decoders, codecs);
        QScopedValueRollback<int> failures(TestPeer::encoderFailures, 0);
        encoderPaths.clear();
        decoderPaths.clear();
        auto tx = factory;
        tx.softwareQuality = sparseSoftware || scenario == "mixed-recovery";
        tx.probe = [avc, scenario, sparseSoftware](bool sending, std::span<const VideoPath> excluded, bool initial) {
            auto plan = probe(sending, excluded);
            if (sparseSoftware || (scenario == "mixed-recovery" && !initial && sending)) {
                plan.offer = {-1, -1, false, true};
                plan.offer.softwareTiers = sending ? OpenH264Tiers : 1 | (1 << Qhd30Tier);
            } else if (avc) {
                plan.offer.hevc = -1;
                plan.offer.game = true;
                plan.offer.avcTiers = AvcExtraTiers;
            } else {
                plan.offer.avc = -1;
                plan.offer.hevcTiers = !initial ? 1 << Saver60Tier : scenario == "sparse"
                    ? (1 << Saver120Tier) | (1 << (sending ? LastTier : GameTier)) : V4ExtraTiers;
            }
            return plan;
        };
        auto rx = tx;
        if (legacy)
            (scenario == "legacy-host" ? tx : rx).probe = nullptr;
        QTemporaryDir data;
        QVERIFY(data.isValid());
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
        host.setVideoFactory(tx);
        viewer.setVideoFactory(rx, Session::ViewerVideo::NativeOnly);
        PreviewSource source(host, [] {
            QImage frame(320, 180, QImage::Format_RGB32);
            frame.fill(Qt::red);
            return frame;
        });
        QVERIFY(host.startListening(0));
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        QTRY_VERIFY(viewer.hasPreviewFrame());
        const int extras = legacy ? 0 : scenario == "sparse" ? 1 << Saver120Tier
                         : sparseSoftware ? (1 << Saver60Tier) | (1 << Qhd30Tier) | (1 << Qhd60Tier)
                         : avc ? AvcExtraTiers | (1 << GameTier) : V4ExtraTiers;
        QCOMPARE(viewer.details().extraQualityTiers, extras);
        QCOMPARE(viewer.details().baseQualityTiers, sparseSoftware ? 1 : BaseTiers);
        for (int tier = 1; tier <= LastTier; ++tier) {
            const bool available = (!sparseSoftware && tier < GameTier) || (extras & (1 << tier));
            QCOMPARE(viewer.requestQuality(tier), available);
            if (!available)
                continue;
            QTRY_COMPARE(viewer.details().qualityIndex, tier);
            QCOMPARE(host.videoQuality().fps, VideoQualities[tier].fps);
            QVERIFY(host.videoQuality().limit == VideoQualities[tier].limit);
        }
        if (scenario == "mixed-recovery") {
            TestPeer::encoderFailures = 1;
            QTRY_VERIFY(viewer.recoveringVideo() && viewer.hasPreviewFrame() && decoderPaths.size() == 2);
            viewer.framePresented();
            QTRY_VERIFY(!viewer.recoveringVideo());
            QVERIFY(viewer.details().openH264Encoder && !viewer.details().ffmpegDecoder);
            QCOMPARE(viewer.details().qualityIndex, 0);
            QCOMPARE(viewer.details().extraQualityTiers, OpenH264Tiers & ~BaseTiers);
            QVERIFY(!viewer.requestQuality(Hd144Tier));
            QVERIFY(viewer.requestQuality(Uhd60Tier));
            QTRY_COMPARE(viewer.details().qualityIndex, Uhd60Tier);
        }
        if (scenario == "sparse") {
            TestPeer::encoderFailures = 1;
            QTRY_VERIFY(viewer.recoveringVideo() && viewer.hasPreviewFrame() && decoderPaths.size() == 2);
            QVERIFY(!viewer.requestQuality(Saver60Tier));
            viewer.framePresented();
            QTRY_COMPARE(viewer.details().extraQualityTiers, 1 << Saver60Tier);
            QCOMPARE(viewer.details().qualityIndex, 0);
            QVERIFY(!viewer.requestQuality(Saver120Tier));
            QVERIFY(viewer.requestQuality(Saver60Tier));
            QTRY_COMPARE(viewer.details().qualityIndex, Saver60Tier);
        }
        viewer.disconnectPeer();
        QTRY_COMPARE(host.state(), Session::Idle);
    }

    void recover_data()
    {
        QTest::addColumn<QString>("scenario");
        for (const auto name : {"encoder", "decoder", "multi", "software", "ffmpeg", "high51", "audio",
                                "revoke", "exhaust", "timeout", "cancel", "transport", "missing-device",
                                "rtc-init", "bad-signature", "legacy", "simultaneous"})
            QTest::newRow(name) << QString::fromLatin1(name);
    }

    void recover()
    {
        QFETCH(QString, scenario);
        QScopedValueRollback<bool> missing(loseDecoder, scenario == "missing-device");
        QScopedValueRollback<bool> failure(failRtc, scenario == "rtc-init");
        encoderPaths.clear();
        decoderPaths.clear();
        QTemporaryDir data;
        QVERIFY(data.isValid());
        const auto codecs = VideoCodec::H265Main41 | VideoCodec::H264Hardware | VideoCodec::H264High51 |
                            VideoCodec::H264SoftwareEncode | VideoCodec::H264SoftwareDecode | VideoCodec::H264Software;
        QScopedValueRollback<VideoCodecs> encoders(TestPeer::encoders, codecs);
        QScopedValueRollback<VideoCodecs> decoders(TestPeer::decoders, codecs);
        QScopedValueRollback<int> failEncode(TestPeer::encoderFailures, 0);
        QScopedValueRollback<int> failDecode(TestPeer::decoderFailures, 0);
        QScopedValueRollback<bool> transport(TestPeer::transportFailed, false);
        std::atomic<int> audioStarted = 0, audioStopped = 0;
        QList<InputEvent::Type> events;
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
        auto sender = factory;
        if (scenario == "high51")
            sender.probe = probeGame;
        auto other = sender;
        if (scenario == "legacy")
            other.probe = nullptr;
        host.setVideoFactory(sender);
        viewer.setVideoFactory(other, Session::ViewerVideo::NativeOnly);
        if (scenario == "audio") {
            const auto audio = [&](VideoPeer &, const QHostAddress &, const auto &active) {
                ++audioStarted;
                while (active())
                    QThread::msleep(5);
                ++audioStopped;
                return QString{};
            };
            host.setAudioDriver(audio);
            viewer.setAudioDriver(audio);
            host.setShareSystemAudio(true);
        }
        QColor color = Qt::red;
        PreviewSource source(host, [&] {
            QImage frame(320, 180, QImage::Format_RGB32);
            frame.fill(color);
            return frame;
        });
        QVERIFY(host.setInputReceiver([&](const InputEvent &event) { events.append(event.type); }));
        host.grantControl(true);
        QVERIFY(host.startListening(0));
        const auto code = host.temporaryPassword();
        viewer.connectTo(host.deviceId(), code);
        QTRY_VERIFY(viewer.hasPreviewFrame());
        QCOMPARE(viewer.details().videoCodec, std::string(scenario == "high51" ? "H.264" : "H.265"));
        if (scenario == "high51")
            QVERIFY(viewer.details().gameSupported && encoderPaths.front().high51);
        if (scenario == "audio")
            QTRY_COMPARE(audioStarted.load(), 2);
        const auto id = viewer.peerId();
        QVERIFY(viewer.sendInput({InputEvent::KeyDown, 65}));
        QVERIFY(viewer.sendInput({InputEvent::ButtonDown, 1}));
        QTRY_COMPARE(events.size(), 2);
        const auto oldButton = TestPeer::lastInput;
        QVERIFY(viewer.requestQuality(1));
        QTRY_COMPARE(viewer.details().qualityIndex, 1);
        bool cleared = false;
        connect(&viewer, &Session::previewFrameChanged, this, [&] {
            if (!viewer.hasPreviewFrame() && viewer.recoveringVideo())
                cleared = true;
        });
        color = Qt::blue;
        if (scenario == "transport")
            TestPeer::transportFailed = true;
        else if (scenario == "decoder" || scenario == "ffmpeg")
            TestPeer::decoderFailures = scenario == "ffmpeg" ? 8 : 1;
        else {
            if (scenario == "simultaneous")
                TestPeer::decoderFailures = 1;
            TestPeer::encoderFailures = scenario == "exhaust" ? 5 : scenario == "software" ? 4 :
                                        scenario == "multi" ? 2 : 1;
        }
        if (scenario == "rtc-init") {
            QTRY_COMPARE(host.state(), Session::Idle);
            QTRY_COMPARE(viewer.state(), Session::Idle);
            QCOMPARE(encoderPaths.size(), 2u);
            QVERIFY(host.status().contains("无法初始化 WebRTC"));
            return;
        }
        if (scenario == "exhaust" || scenario == "legacy" || scenario == "transport") {
            QTRY_COMPARE_WITH_TIMEOUT(viewer.state(), Session::Idle, 10000);
            QTRY_COMPARE(host.state(), Session::Idle);
            QVERIFY(!viewer.hasPreviewFrame());
            QCOMPARE(encoderPaths.size(), scenario == "exhaust" ? 5u : scenario == "legacy" ? 0u : 1u);
            QCOMPARE(events.last(), InputEvent::ReleaseAll);
            return;
        }
        QTRY_VERIFY(cleared);
        QVERIFY(!viewer.sendInput({InputEvent::KeyDown, 66}));
        QTRY_VERIFY(host.recoveringVideo());
        QCOMPARE(events.last(), InputEvent::ReleaseAll);
        QVERIFY(host.inputReleaseReport().contains("video_recovery"));
        if (scenario == "bad-signature") {
            const auto report = QJsonDocument::fromJson(host.inputReleaseReport().toUtf8()).object();
            const QJsonObject forged{{"type", "video_recover_presented"}, {"round", 1}, {"fields", QJsonObject{}},
                                     {"profile", "rtc-h264-keyboard-mouse-v1"}, {"signature", encode(QByteArray(64, 'x'))},
                                     {"session", report.value("session_id")}, {"attempt", report.value("attempt_id")}};
            QTRY_VERIFY(viewer.hasPreviewFrame());
            QVERIFY(viewer.findChild<QWebSocket *>()->sendTextMessage(writeMessage(forged)) > 0);
            QTRY_COMPARE(host.state(), Session::Idle);
            QVERIFY(host.status().contains("恢复失败"));
            return;
        }
        if (scenario == "cancel") {
            host.disconnectPeer();
            QTRY_COMPARE(viewer.state(), Session::Idle);
            QVERIFY(!viewer.hasPreviewFrame());
            return;
        }
        if (scenario == "revoke")
            host.setControlAllowed(false);
        if (scenario == "ffmpeg")
            QTRY_COMPARE(decoderPaths.size(), 9u);
        QTRY_VERIFY_WITH_TIMEOUT(viewer.hasPreviewFrame() && viewer.recoveringVideo(), 5000);
        QCOMPARE(viewer.previewFrame().pixelColor(1, 1), QColor(Qt::blue));
        QVERIFY(!viewer.sendInput({InputEvent::KeyDown, 66}) && !viewer.requestQuality(1));
        if (scenario == "timeout") {
            QTRY_COMPARE_WITH_TIMEOUT(viewer.state(), Session::Idle, 11000);
            QTRY_COMPARE(host.state(), Session::Idle);
            QVERIFY(host.status().contains("恢复超时") || viewer.status().contains("恢复超时"));
            return;
        }
        viewer.framePresented();
        QTRY_VERIFY(!viewer.recoveringVideo());
        QCOMPARE(viewer.state(), Session::Connected);
        QCOMPARE(host.state(), Session::Connected);
        QCOMPARE(host.temporaryPassword(), code);
        QCOMPARE(viewer.peerId(), id);
        QCOMPARE(viewer.details().qualityIndex, 0);
        if (scenario == "decoder") {
            QCOMPARE(decoderPaths.back().kind, VideoPath::Dxva);
            QCOMPARE(decoderPaths.back().device, decoderPaths.front().device);
            QCOMPARE(viewer.details().videoCodec, std::string("H.265"));
        } else if (scenario == "multi") {
            QCOMPARE(encoderPaths.size(), 3u);
            QCOMPARE(encoderPaths.back().device, std::uint64_t(11));
            QCOMPARE(viewer.details().videoCodec, std::string("H.265"));
        } else if (scenario == "software" || scenario == "ffmpeg") {
            QCOMPARE(viewer.details().openH264Encoder, scenario == "software");
            QCOMPARE(viewer.details().ffmpegDecoder, scenario == "ffmpeg");
            QVERIFY(!viewer.details().qualitySupported && !viewer.requestQuality(1));
        } else {
            QCOMPARE(viewer.details().videoCodec, std::string("H.264"));
            QVERIFY(viewer.requestQuality(1));
            QTRY_COMPARE(viewer.details().qualityIndex, 1);
        }
        if (scenario == "high51") {
            QVERIFY(!viewer.details().gameSupported && !encoderPaths.back().high51);
            QCOMPARE(encoderPaths.front().device, encoderPaths.back().device);
        }
        if (scenario == "audio") {
            QVERIFY(viewer.details().audio);
            QTRY_COMPARE(audioStarted.load(), 4);
            QCOMPARE(audioStopped.load(), 2);
        }
        QCOMPARE(events.size(), 3);
        if (scenario == "revoke") {
            QVERIFY(!viewer.controlAllowed() && !host.controlAllowed());
            QVERIFY(!viewer.sendInput({InputEvent::KeyDown, 66}));
        } else {
            if (scenario == "missing-device") {
                QCOMPARE(decoderPaths.size(), 3u);
                QCOMPARE(decoderPaths.back().kind, VideoPath::Dxva);
            }
            QVERIFY(viewer.keyboardAllowed());
            TestPeer::replayInput(oldButton);
            QVERIFY(viewer.sendInput({InputEvent::KeyDown, 66}));
            QTRY_COMPARE(events.size(), 4);
            QCOMPARE(events.last(), InputEvent::KeyDown);
        }
        // A second independent failure cannot start another recovery budget.
        TestPeer::decoderFailures = 1;
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QTRY_COMPARE(host.state(), Session::Idle);
        QVERIFY(!viewer.hasPreviewFrame());
        if (scenario == "audio")
            QCOMPARE(audioStopped.load(), 4);
    }
};

QTEST_GUILESS_MAIN(RecoveryTest)
#include "VideoRecoveryTest.moc"
