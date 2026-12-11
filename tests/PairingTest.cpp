#include "session/Session.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QNetworkProxy>
#include <QSignalSpy>
#include <QSslConfiguration>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtTest>
#include <QWebSocket>

using namespace remote;

class PairingTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void invalidEndpointsAndWildcardListenerAreRejected();
    void lanPairingRequiresPinAndApprovalAndSurvivesAddressChange();
    void approvalPersistsAndReconnectStillRequiresApproval();
    void approvedPairingRecoversWhenViewerTrustWriteFails();
    void replacedInviteAndReplayedTokenCannotPairAnotherViewer();
    void mismatchedCertificateAndDeviceAreRejected();
    void staleSignatureCannotAuthenticateAFreshAttempt();
    void silenceClosesAnApprovedSession();
    void profileLockPreventsConcurrentTrustChanges();
};

void PairingTest::initTestCase()
{
    QVERIFY(QSslSocket::supportsSsl());
    qInfo() << "TLS" << QSslSocket::activeBackend() << QSslSocket::sslLibraryVersionString();
}

void PairingTest::invalidEndpointsAndWildcardListenerAreRejected()
{
    QTemporaryDir data;
    QVERIFY(data.isValid());
    Session host(Session::Host, data.filePath("host"));
    Session viewer(Session::Viewer, data.filePath("viewer"));
    QVERIFY(host.ready());
    QVERIFY(viewer.ready());
    QCOMPARE(host.listenAddresses().constFirst(), QStringLiteral("127.0.0.1"));
    QVERIFY(!host.startListening("0.0.0.0", 0));
    QVERIFY(!host.startListening("127.0.0.2", 0));
    QVERIFY(!host.listening());

    const QStringList endpoints{
        "localhost:47821", "[::1]:47821", "2130706433:47821", "127.1:47821",
        "0.0.0.0:47821", "224.0.0.1:47821", "255.255.255.255:47821",
        "192.168.1.2:04821", "192.168.1.2:0", "192.168.1.2:65536",
        "192.168.1.2:47821/", "192.168.1.2:47821@127.0.0.1"
    };
    for (const auto &endpoint : endpoints) {
        QVERIFY2(!isIpv4Endpoint(endpoint), qPrintable(endpoint));
        viewer.connectTo(endpoint, {});
        QCOMPARE(viewer.state(), Session::Idle);
        QVERIFY(viewer.endpoint().isEmpty());
    }
    QVERIFY(isIpv4Endpoint("127.0.0.1:1"));
    QVERIFY(isIpv4Endpoint("192.168.1.2:65535"));
}

void PairingTest::lanPairingRequiresPinAndApprovalAndSurvivesAddressChange()
{
    QTemporaryDir data;
    QVERIFY(data.isValid());
    Session host(Session::Host, data.filePath("host"));
    Session viewer(Session::Viewer, data.filePath("viewer"));
    QVERIFY2(host.ready(), qPrintable(host.status()));
    QVERIFY2(viewer.ready(), qPrintable(viewer.status()));
    const auto addresses = host.listenAddresses();
    if (addresses.size() < 2)
        QSKIP("A non-loopback IPv4 interface is required.");
    const auto address = addresses[1];
    QVERIFY2(host.startListening(address, 0), qPrintable(host.status()));
    const auto endpoint = host.endpoint();
    QVERIFY(endpoint.startsWith(address + ':'));

    QTcpSocket loopbackProbe;
    loopbackProbe.setProxy(QNetworkProxy::NoProxy);
    const auto port = endpoint.section(u':', 1).toUShort();
    loopbackProbe.connectToHost(QHostAddress::LocalHost, port);
    QVERIFY(!loopbackProbe.waitForConnected(1000));
    QCOMPARE(loopbackProbe.error(), QAbstractSocket::ConnectionRefusedError);

    host.createInvitation();
    const auto invite = Invitation::parse(host.invitation());
    QCOMPARE(invite.endpoint, endpoint);
    auto badInvite = invite;
    badInvite.endpoint = QString("127.0.0.1:%1").arg(port);
    viewer.connectTo(endpoint, badInvite.text());
    QCOMPARE(viewer.state(), Session::Idle);
    QVERIFY(viewer.endpoint().isEmpty());
    badInvite = invite;
    badInvite.tlsPin[0] = char(quint8(invite.tlsPin.at(0)) ^ 1);
    viewer.connectTo(endpoint, badInvite.text());
    QTRY_COMPARE(viewer.state(), Session::Idle);
    QVERIFY(viewer.status().contains("TLS"));
    QCOMPARE(host.state(), Session::Idle);
    QVERIFY(!host.paired());

    viewer.connectTo(endpoint, invite.text());
    QTRY_VERIFY2(host.state() == Session::Waiting, qPrintable(host.status() + ' ' + viewer.status()));
    QCOMPARE(viewer.state(), Session::Waiting);
    QVERIFY(!host.paired());
    QVERIFY(!viewer.paired());
    host.deny();
    QTRY_COMPARE(viewer.state(), Session::Idle);
    QVERIFY(!host.paired());
    QVERIFY(!viewer.paired());

    viewer.connectTo(endpoint, invite.text());
    QTRY_COMPARE(host.state(), Session::Waiting);
    host.approve();
    QTRY_COMPARE(viewer.state(), Session::Connected);
    QVERIFY(host.paired());
    QVERIFY(viewer.paired());
    QVERIFY(host.invitation().isEmpty());

    host.stopListening();
    QTRY_COMPARE(viewer.state(), Session::Idle);
    QVERIFY2(host.startListening(0), qPrintable(host.status()));
    viewer.connectTo(host.endpoint(), {});
    QTRY_COMPARE(host.state(), Session::Waiting);
    QCOMPARE(viewer.state(), Session::Waiting);
    host.approve();
    QTRY_COMPARE(viewer.state(), Session::Connected);
}

void PairingTest::approvalPersistsAndReconnectStillRequiresApproval()
{
    QTemporaryDir data;
    QVERIFY(data.isValid());
    {
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
        QVERIFY2(host.ready(), qPrintable(host.status()));
        QVERIFY2(viewer.ready(), qPrintable(viewer.status()));
        QVERIFY2(host.startListening(0), qPrintable(host.status()));
        host.createInvitation();
        QVERIFY(!host.invitation().isEmpty());
        viewer.connectTo(host.endpoint(), host.invitation());
        QTRY_VERIFY2(host.state() == Session::Waiting, qPrintable(host.status() + ' ' + viewer.status()));
        QCOMPARE(viewer.state(), Session::Waiting);
        QVERIFY(!host.paired());
        QVERIFY(!viewer.paired());
        host.deny();
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QVERIFY(!host.paired());
        QVERIFY(!viewer.paired());
        QVERIFY(!host.invitation().isEmpty());

        viewer.connectTo(host.endpoint(), host.invitation());
        QTRY_COMPARE(host.state(), Session::Waiting);
        host.approve();
        QTRY_COMPARE(viewer.state(), Session::Connected);
        QCOMPARE(host.state(), Session::Connected);
        QVERIFY(host.paired());
        QVERIFY(viewer.paired());
        QVERIFY(host.invitation().isEmpty());
        QTest::qWait(2300);
        QCOMPARE(host.state(), Session::Connected);
        QCOMPARE(viewer.state(), Session::Connected);
        host.stopListening();
        QVERIFY(!host.listening());
        QTRY_COMPARE(viewer.state(), Session::Idle);
    }
    Session host(Session::Host, data.filePath("host"));
    Session viewer(Session::Viewer, data.filePath("viewer"));
    QVERIFY(host.paired());
    QVERIFY(viewer.paired());
    QVERIFY2(host.startListening(0), qPrintable(host.status()));
    viewer.connectTo(host.endpoint(), {});
    QTRY_COMPARE(host.state(), Session::Waiting);
    QCOMPARE(viewer.state(), Session::Waiting);
    host.approve();
    QTRY_COMPARE(viewer.state(), Session::Connected);
    host.forgetPeer();
    QVERIFY(!host.paired());
    QCOMPARE(host.state(), Session::Idle);
    QTRY_COMPARE(viewer.state(), Session::Idle);
    host.createInvitation();
    viewer.connectTo(host.endpoint(), {});
    QTRY_COMPARE(viewer.state(), Session::Idle);
    QCOMPARE(host.state(), Session::Idle);
    QVERIFY(!host.paired());
    viewer.forgetPeer();
    viewer.connectTo(host.endpoint(), host.invitation());
    QTRY_COMPARE(host.state(), Session::Waiting);
    host.approve();
    QTRY_COMPARE(viewer.state(), Session::Connected);
}

void PairingTest::approvedPairingRecoversWhenViewerTrustWriteFails()
{
    QTemporaryDir data;
    QVERIFY(data.isValid());
    Session host(Session::Host, data.filePath("host"));
    Session viewer(Session::Viewer, data.filePath("viewer"));
    QVERIFY2(host.startListening(0), qPrintable(host.status()));
    host.createInvitation();
    const auto invite = host.invitation();
    const auto blockedFile = data.filePath("viewer/peer.json");
    QVERIFY(QDir().mkdir(blockedFile));

    viewer.connectTo(host.endpoint(), invite);
    QTRY_COMPARE(host.state(), Session::Waiting);
    host.approve();
    QTRY_COMPARE(viewer.state(), Session::Idle);
    QTRY_COMPARE(host.state(), Session::Idle);
    QVERIFY(host.paired());
    QVERIFY(!viewer.paired());
    QVERIFY(host.invitation().isEmpty());

    QVERIFY(QDir().rmdir(blockedFile));
    viewer.connectTo(host.endpoint(), invite);
    QTRY_COMPARE(host.state(), Session::Waiting);
    host.approve();
    QTRY_COMPARE(viewer.state(), Session::Connected);
    QVERIFY(viewer.paired());
}

void PairingTest::replacedInviteAndReplayedTokenCannotPairAnotherViewer()
{
    QTemporaryDir data;
    QVERIFY(data.isValid());
    Session host(Session::Host, data.filePath("host"));
    Session viewer(Session::Viewer, data.filePath("viewer"));
    Session stranger(Session::Viewer, data.filePath("stranger"));
    QVERIFY2(host.startListening(0), qPrintable(host.status()));
    host.createInvitation();
    const auto oldInvite = host.invitation();
    host.createInvitation();
    const auto currentInvite = host.invitation();
    QVERIFY(!currentInvite.isEmpty());
    QVERIFY(currentInvite != oldInvite);
    stranger.connectTo(host.endpoint(), oldInvite);
    QTRY_COMPARE(stranger.state(), Session::Idle);
    QCOMPARE(host.state(), Session::Idle);
    QVERIFY(!host.paired());

    viewer.connectTo(host.endpoint(), currentInvite);
    QTRY_COMPARE(host.state(), Session::Waiting);
    stranger.connectTo(host.endpoint(), currentInvite);
    QTRY_COMPARE(stranger.state(), Session::Idle);
    QCOMPARE(host.state(), Session::Waiting);
    host.approve();
    QTRY_COMPARE(viewer.state(), Session::Connected);
    viewer.disconnectPeer();
    QTRY_COMPARE(host.state(), Session::Idle);
    stranger.connectTo(host.endpoint(), currentInvite);
    QTRY_COMPARE(stranger.state(), Session::Idle);
    QCOMPARE(host.state(), Session::Idle);
    QVERIFY(!stranger.paired());
}

void PairingTest::mismatchedCertificateAndDeviceAreRejected()
{
    QTemporaryDir data;
    QVERIFY(data.isValid());
    Session host(Session::Host, data.filePath("host"));
    Session viewer(Session::Viewer, data.filePath("viewer"));
    QVERIFY2(host.startListening(0), qPrintable(host.status()));
    host.createInvitation();
    auto invite = Invitation::parse(host.invitation());
    const auto hostId = invite.hostId;
    const auto tlsPin = invite.tlsPin;
    invite.tlsPin = randomBytes(PinBytes);
    viewer.connectTo(host.endpoint(), invite.text());
    QTRY_COMPARE(viewer.state(), Session::Idle);
    QVERIFY(viewer.status().contains("TLS"));
    QCOMPARE(host.state(), Session::Idle);

    invite.tlsPin = tlsPin;
    invite.hostId = randomBytes(PinBytes);
    viewer.connectTo(host.endpoint(), invite.text());
    QTRY_COMPARE(viewer.state(), Session::Idle);
    QTRY_COMPARE(host.state(), Session::Idle);
    QVERIFY(!host.paired());
    QVERIFY(!viewer.paired());

    invite.hostId = hostId;
    viewer.connectTo(host.endpoint(), invite.text());
    QTRY_COMPARE(host.state(), Session::Waiting);
}

// The raw test peer validates the expected test certificate and sends only the
// messages needed to exercise the product host's protocol and timeout paths.
static void openTestPeer(QWebSocket &socket, const Invitation &invite)
{
    QObject::connect(&socket, &QWebSocket::sslErrors, &socket, [&socket, invite](const auto &errors) {
        const auto certificate = socket.sslConfiguration().peerCertificate();
        if (isCurrent(certificate) && fingerprint(certificate.toDer()) == invite.tlsPin)
            socket.ignoreSslErrors(errors);
    });
    socket.open(QUrl("wss://" + invite.endpoint));
}

static Transcript requestFor(const QJsonObject &hello, const Invitation &invite, const Identity &viewer)
{
    return {field(hello, "session", IdBytes, IdBytes), field(hello, "attempt", IdBytes, IdBytes),
            invite.tlsPin, field(hello, "host_nonce", NonceBytes, NonceBytes),
            field(hello, "host_key", 1, MaxKeyBytes), randomBytes(NonceBytes), viewer.publicKey, invite.token};
}

static QString requestMessage(const Transcript &request, const QByteArray &signature)
{
    auto message = request.message("request");
    message.insert("viewer_nonce", encode(request.viewerNonce));
    message.insert("viewer_key", encode(request.viewerKey));
    message.insert("token", encode(request.token));
    message.insert("signature", encode(signature));
    return writeMessage(message);
}

void PairingTest::staleSignatureCannotAuthenticateAFreshAttempt()
{
    QTemporaryDir data;
    QVERIFY(data.isValid());
    Session host(Session::Host, data.filePath("host"));
    const auto viewer = Identity::load(data.filePath("viewer.pem"));
    QVERIFY2(host.startListening(0), qPrintable(host.status()));
    host.createInvitation();
    const auto invite = Invitation::parse(host.invitation());
    Transcript prior;
    {
        QWebSocket socket;
        QSignalSpy messages(&socket, &QWebSocket::textMessageReceived);
        openTestPeer(socket, invite);
        QTRY_COMPARE(messages.count(), 1);
        prior = requestFor(readMessage(messages[0][0].toString()), invite, viewer);
        socket.sendTextMessage(requestMessage(prior, viewer.sign(prior.bytes("request"))));
        QTRY_COMPARE(host.state(), Session::Waiting);
        host.deny();
        QTRY_COMPARE(socket.state(), QAbstractSocket::UnconnectedState);
    }
    QWebSocket socket;
    QSignalSpy messages(&socket, &QWebSocket::textMessageReceived);
    openTestPeer(socket, invite);
    QTRY_COMPARE(messages.count(), 1);
    const auto fresh = requestFor(readMessage(messages[0][0].toString()), invite, viewer);
    QVERIFY(prior.session != fresh.session);
    socket.sendTextMessage(requestMessage(fresh, viewer.sign(prior.bytes("request"))));
    QTRY_COMPARE(host.state(), Session::Idle);
    QVERIFY(!host.paired());
}

void PairingTest::silenceClosesAnApprovedSession()
{
    QTemporaryDir data;
    QVERIFY(data.isValid());
    Session host(Session::Host, data.filePath("host"));
    const auto viewer = Identity::load(data.filePath("viewer.pem"));
    QVERIFY2(host.startListening(0), qPrintable(host.status()));
    host.createInvitation();
    const auto invite = Invitation::parse(host.invitation());
    QWebSocket socket;
    QSignalSpy messages(&socket, &QWebSocket::textMessageReceived);
    openTestPeer(socket, invite);
    QTRY_COMPARE(messages.count(), 1);
    const auto request = requestFor(readMessage(messages[0][0].toString()), invite, viewer);
    socket.sendTextMessage(requestMessage(request, viewer.sign(request.bytes("request"))));
    QTRY_COMPARE(host.state(), Session::Waiting);
    QElapsedTimer timer;
    timer.start();
    host.approve();
    QCOMPARE(host.state(), Session::Connected);
    QTRY_COMPARE_WITH_TIMEOUT(host.state(), Session::Idle, 2500);
    const auto elapsed = timer.elapsed();
    QVERIFY(elapsed >= 2000);
    qInfo().nospace() << "heartbeat_close_ms=" << elapsed;
    QVERIFY(host.status().contains(QStringLiteral("心跳")));
    QTRY_COMPARE(socket.state(), QAbstractSocket::UnconnectedState);
}

void PairingTest::profileLockPreventsConcurrentTrustChanges()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    Session first(Session::Viewer, directory.path());
    Session second(Session::Viewer, directory.path());
    QVERIFY(first.ready());
    QVERIFY(!second.ready());
    QVERIFY(QFile::permissions(directory.filePath("device-key.pem")) & QFileDevice::ReadOwner);
    QVERIFY(!(QFile::permissions(directory.filePath("device-key.pem")) &
              (QFileDevice::ReadGroup | QFileDevice::ReadOther)));
}

QTEST_GUILESS_MAIN(PairingTest)
#include "PairingTest.moc"
