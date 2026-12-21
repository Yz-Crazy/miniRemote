#include "media/PreviewSource.h"
#include "session/Session.h"

#include <QTemporaryDir>
#include <QtTest>
#include <utility>

using namespace remote;

namespace {

class TestPeer final : public VideoPeer {
public:
    explicit TestPeer(bool sender) : sending(sender) {}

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

    static std::unique_ptr<VideoPeer> create(bool sending, const QHostAddress &local, const QHostAddress &peer)
    {
        if (!local.isLoopback() || !peer.isLoopback())
            return {};
        return std::make_unique<TestPeer>(sending);
    }

    inline static QImage latest;

private:
    const bool sending;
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
        QVERIFY(!valid("answer", 1, sdp));
        QVERIFY(!valid("offer", 2, sdp));
        QVERIFY(!valid("offer", 1, sdp + " "));
        transcript.attempt = randomBytes(IdBytes);
        QVERIFY(!valid("offer", 1, sdp));
    }
};

QTEST_GUILESS_MAIN(VideoTest)
#include "M1VideoTest.moc"
