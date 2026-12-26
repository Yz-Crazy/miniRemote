#include "core/Identity.h"
#include "core/InputAuthorization.h"
#include "core/InputStream.h"
#include "core/Protocol.h"

#include <QTemporaryDir>
#include <QtTest>

using namespace remote;

class CoreProtocolTest : public QObject {
    Q_OBJECT

private slots:
    void messageRoundTripAndBounds()
    {
        const auto encoded = writeMessage({{"type", "hello"}, {"payload", "ok"}});
        const auto message = readMessage(encoded);
        QCOMPARE(message.value("type").toString(), QStringLiteral("hello"));
        QCOMPARE(message.value("payload").toString(), QStringLiteral("ok"));
        QVERIFY(readMessage(encoded, encoded.size() - 1).isEmpty());
        QVERIFY(readMessage(QStringLiteral("{}"), MaxMessageBytes).isEmpty());
    }

    void profileAndTranscriptBindCapabilities()
    {
        const VideoProfile profile{VideoCodec::H264Hardware, true, true, true};
        QCOMPARE(profile.name(), QByteArray("rtc-h264-opus-keyboard-mouse-v1"));
        QCOMPARE(VideoProfile::parse(QString::fromLatin1(profile.name()), profile.codec).name(), profile.name());
        QVERIFY(VideoProfile::parse(QStringLiteral("rtc-h264-keyboard-v1"), profile.codec).name().isEmpty());

        Transcript transcript;
        transcript.session = QByteArray(16, 's');
        transcript.attempt = QByteArray(16, 'a');
        const auto message = transcript.message(QStringLiteral("approve"));
        QVERIFY(transcript.matches(message));
        auto stale = message;
        stale.insert("attempt", encode(QByteArray(16, 'b')));
        QVERIFY(!transcript.matches(stale));
    }

    void identitySignsAndVerifies()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto identity = Identity::load(directory.filePath("identity.pem"));
        QVERIFY(!identity.privateKey.isEmpty());
        QVERIFY(Identity::validPublicKey(identity.publicKey));
        const QByteArray message("core-contract");
        const auto signature = identity.sign(message);
        QVERIFY(!signature.isEmpty());
        QVERIFY(Identity::verify(identity.publicKey, message, signature));
        QVERIFY(!Identity::verify(identity.publicKey, QByteArray("other"), signature));
    }

    void inputPacketsBindSessionAndRejectReplay()
    {
        Transcript transcript;
        transcript.session = QByteArray(16, 's');
        transcript.attempt = QByteArray(16, 'a');
        Transcript other = transcript;
        other.attempt = QByteArray(16, 'b');

        InputStream sender;
        InputStream receiver;
        const auto down = sender.encode(transcript, {InputEvent::KeyDown, 65});
        QVERIFY(!down.bytes.isEmpty());
        QCOMPARE(receiver.decode(transcript, down).value(), (InputEvent{InputEvent::KeyDown, 65}));
        QVERIFY(!receiver.decode(transcript, down));
        QVERIFY(!receiver.decode(other, down));
        QVERIFY(sender.encode(transcript, {InputEvent::KeyDown, 0}).bytes.isEmpty());

        const auto release = sender.encode(transcript, {InputEvent::ReleaseAll});
        QVERIFY(receiver.decode(transcript, release).has_value());
    }

    void inputAuthorizationKeepsLocalGrantAcrossSessions()
    {
        InputAuthorization authorization;
        QVERIFY(!authorization.sessionInputAllowed());

        authorization.grantLocal(true);
        QVERIFY(authorization.localInputAllowed());
        QVERIFY(authorization.sessionInputAllowed());
        QVERIFY(authorization.sessionKeyboardAllowed());

        authorization.setSession(false, false);
        QVERIFY(authorization.localInputAllowed());
        QVERIFY(!authorization.sessionInputAllowed());
        authorization.restoreLocal();
        QVERIFY(authorization.sessionInputAllowed());
        QVERIFY(authorization.sessionKeyboardAllowed());

        authorization.revokeLocal();
        QVERIFY(!authorization.localInputAllowed());
        QVERIFY(authorization.sessionInputAllowed());
        authorization.revokeSession();
        authorization.restoreLocal();
        QVERIFY(!authorization.sessionInputAllowed());
        QVERIFY(!authorization.sessionKeyboardAllowed());
    }
};

QTEST_MAIN(CoreProtocolTest)
#include "CoreProtocolTest.moc"
