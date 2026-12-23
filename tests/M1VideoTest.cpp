#include "media/PreviewSource.h"
#include "session/Session.h"
#include "M1AudioTone.h"

#include <QTemporaryDir>
#include <QThread>
#include <QtTest>
#include <atomic>
#include <mutex>
#include <utility>

using namespace remote;

namespace {

class TestPeer final : public VideoPeer {
public:
    explicit TestPeer(bool sender) : sending(sender) {}
    ~TestPeer() override { latest = {}; }

    State poll(QByteArray &description) override
    {
        if (!sent && (sending || received)) {
            description = QByteArray(6000, sending ? 'o' : 'a');
            sent = true;
        }
        return received && sent ? State::Ready : State::Negotiating;
    }

    bool setRemoteDescription(const QByteArray &description) override
    {
        received = description == QByteArray(6000, sending ? 'a' : 'o');
        return received;
    }

    bool submit(const QImage &frame) override
    {
        if (!sending || !received)
            return false;
        latest = frame;
        return true;
    }

    QImage takeFrame() override { return std::exchange(latest, QImage{}); }

    bool sendAudio(const AudioFrames::Block &block) override
    {
        const std::lock_guard lock(audioMutex);
        if (!sending || !audioEnabled)
            return false;
        latestAudio = block;
        return true;
    }

    bool readAudio(AudioFrames::Block &block) override
    {
        const std::lock_guard lock(audioMutex);
        if (sending || !audioEnabled)
            return false;
        block = latestAudio;
        return true;
    }

    static std::unique_ptr<VideoPeer> create(bool sending, const QHostAddress &local, const QHostAddress &peer, bool audio)
    {
        if (!local.isLoopback() || !peer.isLoopback())
            return {};
        auto result = std::make_unique<TestPeer>(sending);
        result->audioEnabled = audio;
        if (sending) {
            const std::lock_guard lock(audioMutex);
            latestAudio = {};
        }
        return result;
    }

    inline static QImage latest;

private:
    const bool sending;
    bool audioEnabled = false;
    inline static std::mutex audioMutex;
    inline static AudioFrames::Block latestAudio{};
    bool received = false;
    bool sent = false;
};

}

class VideoTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase()
    {
#ifdef Q_OS_WIN
        QVERIFY(QSslSocket::setActiveBackend("openssl"));
#endif
    }

    void authenticatedVideoAndStop()
    {
        QTemporaryDir data;
        QVERIFY(data.isValid());
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
#ifdef MINIREMOTE_WEBRTC_VIDEO
        host.setVideoFactory(createVideoPeer);
        viewer.setVideoFactory(createVideoPeer);
#else
        host.setVideoFactory(TestPeer::create);
        viewer.setVideoFactory(TestPeer::create);
#endif
        int captures = 0;
        bool blue = false;
        PreviewSource source(host, [&] {
            ++captures;
            QImage image(640, 360, QImage::Format_RGB32);
            image.fill(blue ? Qt::blue : Qt::red);
            return image;
        });
        QVERIFY(host.startListening(0));
        QCOMPARE(captures, 0);
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        QTRY_VERIFY_WITH_TIMEOUT(viewer.hasPreviewFrame() || viewer.state() == Session::Idle, 15000);
        QVERIFY2(viewer.hasPreviewFrame(), qPrintable(host.status() + " / " + viewer.status()));
        QVERIFY(host.previewRequested());
        QVERIFY(viewer.previewAvailable());
        QCOMPARE(viewer.previewFrame().size(), QSize(640, 360));
        QVERIFY(viewer.previewFrame().pixelColor(50, 50).red() > 200);
        blue = true;
        QTRY_VERIFY_WITH_TIMEOUT(viewer.hasPreviewFrame() && viewer.previewFrame().pixelColor(50, 50).blue() > 200, 3000);
        host.stopListening();
        const int stopped = captures;
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QVERIFY(!viewer.hasPreviewFrame());
        QVERIFY(!viewer.previewAvailable());
        QTest::qWait(150);
        QCOMPARE(captures, stopped);
        QVERIFY(host.startListening(0));
        blue = false;
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        QTRY_VERIFY_WITH_TIMEOUT(viewer.hasPreviewFrame() || viewer.state() == Session::Idle, 15000);
        QVERIFY2(viewer.hasPreviewFrame(), qPrintable(host.status() + " / " + viewer.status()));
        QVERIFY(viewer.previewFrame().pixelColor(50, 50).red() > 200);
        viewer.disconnectPeer();
        QCOMPARE(viewer.state(), Session::Idle);
        QVERIFY(!viewer.hasPreviewFrame());
        QVERIFY(!viewer.previewAvailable());
        QTRY_COMPARE(host.state(), Session::Idle);
        QVERIFY(!host.previewRequested());
    }

    void authenticatedSystemAudioAndStop()
    {
        QTemporaryDir data;
        QVERIFY(data.isValid());
        std::atomic_int sent{0};
        std::atomic_int received{0};
        std::atomic_int pairs{0};
        std::atomic_bool fail{false};
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
#ifdef MINIREMOTE_WEBRTC_VIDEO
        host.setVideoFactory(createVideoPeer);
        viewer.setVideoFactory(createVideoPeer);
#else
        host.setVideoFactory(TestPeer::create);
        viewer.setVideoFactory(TestPeer::create);
#endif
        PreviewSource source(host, [] {
            QImage frame(320, 180, QImage::Format_RGB32);
            frame.fill(Qt::blue);
            return frame;
        });
        host.setAudioDriver([&](VideoPeer &peer, const QHostAddress &, const auto &active) -> QString {
            while (active()) {
                if (fail || !peer.sendAudio(test::AudioTone::generate(sent++)))
                    return "capture_failed";
                QThread::msleep(10);
            }
            return {};
        });
        viewer.setAudioDriver([&](VideoPeer &peer, const QHostAddress &, const auto &active) -> QString {
            test::AudioTone tone;
            while (active()) {
                AudioFrames::Block block{};
                if (!peer.readAudio(block))
                    return "playback_failed";
                ++received;
                tone.observe(block);
                pairs = tone.pairs;
                QThread::msleep(10);
            }
            return {};
        });
        QVERIFY(!host.shareSystemAudio());
        host.setShareSystemAudio(true);
        QVERIFY(host.startListening(0));
        host.setShareSystemAudio(false);
        QVERIFY(host.shareSystemAudio());
        QCOMPARE(sent.load(), 0);
        QCOMPARE(received.load(), 0);
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        QTRY_VERIFY_WITH_TIMEOUT((viewer.hasPreviewFrame() && pairs.load() > 0) || viewer.state() == Session::Idle, 15000);
        QVERIFY2(viewer.hasPreviewFrame() && pairs.load() > 0, qPrintable(host.status() + " / " + viewer.status()));
        QVERIFY(sent.load() > 0 && received.load() > 0);
        fail = true;
        QTRY_COMPARE(host.state(), Session::Idle);
        QCOMPARE(host.status(), QStringLiteral("capture_failed"));
        QTRY_COMPARE(viewer.state(), Session::Idle);
        const int stoppedSend = sent.load();
        const int stoppedReceive = received.load();
        host.stopListening();
        host.setShareSystemAudio(false);
        QVERIFY(host.startListening(0));
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        QTRY_VERIFY_WITH_TIMEOUT(viewer.hasPreviewFrame(), 15000);
        QCOMPARE(sent.load(), stoppedSend);
        QCOMPARE(received.load(), stoppedReceive);
        viewer.disconnectPeer();
        QTRY_COMPARE(host.state(), Session::Idle);
    }

    void unsupportedAudioDoesNotCapture()
    {
        QTemporaryDir data;
        QVERIFY(data.isValid());
        std::atomic_bool opened{false};
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
        host.setVideoFactory(TestPeer::create);
        viewer.setVideoFactory(TestPeer::create);
        host.enablePreview();
        host.setAudioDriver([&](VideoPeer &, const QHostAddress &, const auto &) {
            opened = true;
            return QString{};
        });
        host.setShareSystemAudio(true);
        QVERIFY(host.startListening(0));
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QVERIFY(viewer.status().contains(QStringLiteral("不支持系统声音")));
        QTRY_COMPARE(host.state(), Session::Idle);
        QVERIFY(!opened.load());
    }

    void captureFailureReleasesSourceBeforeReconnect()
    {
        QTemporaryDir data;
        QVERIFY(data.isValid());
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
        host.setVideoFactory(TestPeer::create);
        viewer.setVideoFactory(TestPeer::create);
        int opened = 0;
        int reads = 0;
        bool fail = false;
        std::weak_ptr<int> active;
        PreviewSource source(host, [&]() -> PreviewSource::Stream {
            auto generation = std::make_shared<int>(++opened);
            active = generation;
            return [&, generation](QString &error) {
                ++reads;
                if (fail) {
                    error = "capture_error";
                    return QImage{};
                }
                QImage frame(32, 24, QImage::Format_RGB32);
                frame.fill(*generation == 1 ? Qt::red : Qt::blue);
                return frame;
            };
        });
        QVERIFY(host.startListening(0));
        QCOMPARE(opened, 0);
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        QTRY_VERIFY(viewer.hasPreviewFrame());
        QCOMPARE(viewer.previewFrame().pixelColor(0, 0), QColor(Qt::red));
        QCOMPARE(opened, 1);
        QVERIFY(!active.expired());
        fail = true;
        QTRY_COMPARE(host.state(), Session::Idle);
        QCOMPARE(host.status(), QStringLiteral("capture_error"));
        QVERIFY(active.expired());
        const int stopped = reads;
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QVERIFY(!viewer.hasPreviewFrame());
        QTest::qWait(100);
        QCOMPARE(reads, stopped);
        fail = false;
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        QTRY_VERIFY(viewer.hasPreviewFrame());
        QCOMPARE(opened, 2);
        QCOMPARE(viewer.previewFrame().pixelColor(0, 0), QColor(Qt::blue));
        host.stopListening();
        QVERIFY(active.expired());
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QVERIFY(!viewer.hasPreviewFrame());
    }

    void mismatchedTransportDoesNotCapture_data()
    {
        QTest::addColumn<bool>("rtcHost");
        QTest::newRow("legacy-viewer") << true;
        QTest::newRow("legacy-host") << false;
    }

    void mismatchedTransportDoesNotCapture()
    {
        QFETCH(bool, rtcHost);
        QTemporaryDir data;
        QVERIFY(data.isValid());
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
        (rtcHost ? host : viewer).setVideoFactory(TestPeer::create);
        int captures = 0;
        PreviewSource source(host, [&] {
            ++captures;
            return QImage{};
        });
        QVERIFY(host.startListening(0));
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QVERIFY(viewer.status().contains(QStringLiteral("版本不匹配")));
        QTRY_COMPARE(host.state(), Session::Idle);
        QCOMPARE(captures, 0);
        QVERIFY(!viewer.hasPreviewFrame());
    }

    void signatureBindsVideoDescription()
    {
        QTemporaryDir data;
        QVERIFY(data.isValid());
        const auto identity = Identity::load(data.filePath("video.pem"));
        Transcript transcript;
        transcript.session = randomBytes(IdBytes);
        transcript.attempt = randomBytes(IdBytes);
        const QByteArray sdp = "a=fingerprint:sha-256 test\r\na=candidate:1 1 udp 1 127.0.0.1 55000 typ host\r\n";
        const auto signature = identity.sign(transcript.videoBytes("offer", 1, sdp));
        auto valid = [&](const QString &type, int sequence, const QByteArray &description) {
            return Identity::verify(identity.publicKey, transcript.videoBytes(type, sequence, description), signature);
        };
        QVERIFY(valid("offer", 1, sdp));
        QVERIFY(!Identity::verify(identity.publicKey, transcript.videoBytes("offer", 1, sdp, true), signature));
        QVERIFY(!valid("answer", 1, sdp));
        QVERIFY(!valid("offer", 2, sdp));
        QVERIFY(!valid("offer", 1, sdp + " "));
        transcript.attempt = randomBytes(IdBytes);
        QVERIFY(!valid("offer", 1, sdp));
    }
};

QTEST_GUILESS_MAIN(VideoTest)
#include "M1VideoTest.moc"
