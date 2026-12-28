#include "media/PreviewCodec.h"
#include "media/PreviewSource.h"
#include "session/Session.h"
#include "TestPeer.h"

#include <QBuffer>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkDatagram>
#include <QNetworkProxy>
#include <QSignalSpy>
#include <QSslConfiguration>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QtTest>
#include <QWebSocket>
#include <QWebSocketServer>

using namespace remote;

class PairingTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void invalidEndpointsAndWildcardListenerAreRejected();
    void invalidPortSettingsAndWriteFailureKeepAssistanceOff();
    void lanCredentialsResolveOnSelectedInterface();
    void siteDirectoryRequiresRegisteredPeers();
    void invalidSiteDirectoryDisablesConnection();
    void validPasswordConnectsAutomaticallyAndCannotBeReused();
    void unrelatedCodeRejectionsDoNotChangeDiscoveryTimeout();
    void rotatingCodeRejectsAnInFlightProof();
    void verificationModeSelectsWhichCodesAreAccepted();
    void deviceIdAndVerificationSettingsSurviveRestart();
    void overdueRefreshUsesConfiguredHours_data();
    void overdueRefreshUsesConfiguredHours();
    void mismatchedDiscoveryAndIdentityAreRejected_data();
    void mismatchedDiscoveryAndIdentityAreRejected();
    void staleSignatureCannotAuthenticateAFreshAttempt();
    void videoRequestRequiresSignedDecoderCapabilities();
    void silenceClosesAnAuthenticatedSession();
    void profileLockPreventsConcurrentTrustChanges();
    void previewCodecBoundsAndFormat();
    void previewOnlyRunsAfterAuthenticationAndClearsOnDisconnect();
    void previewWaitsForAcknowledgement();
};

void PairingTest::initTestCase()
{
#ifdef Q_OS_WIN
    QVERIFY(QSslSocket::setActiveBackend("openssl"));
#endif
    QVERIFY(QSslSocket::supportsSsl());
    qInfo() << "TLS" << QSslSocket::activeBackend() << QSslSocket::sslLibraryVersionString();
}

void PairingTest::previewCodecBoundsAndFormat()
{
    QImage source(1920, 1080, QImage::Format_RGB32);
    source.fill(Qt::red);
    const auto encoded = encodePreview(source);
    QVERIFY(!encoded.isEmpty());
    QCOMPARE(decodePreview(encoded).size(), PreviewMaxSize);
    auto tooLarge = encoded;
    tooLarge.resize(PreviewMaxBytes + 1, '\0');
    QVERIFY(decodePreview(tooLarge).isNull());
    QVERIFY(decodePreview("not a jpeg").isNull());
    QVERIFY(decodePreview(encoded.first(12)).isNull());

    QByteArray oversized;
    QBuffer buffer(&oversized);
    QVERIFY(buffer.open(QIODevice::WriteOnly));
    QVERIFY(source.save(&buffer, "JPEG"));
    QVERIFY(oversized.size() < PreviewMaxBytes);
    QVERIFY(decodePreview(oversized).isNull());
}

void PairingTest::previewOnlyRunsAfterAuthenticationAndClearsOnDisconnect()
{
    QTemporaryDir data;
    QVERIFY(data.isValid());
    Session host(Session::Host, data.filePath("host"));
    Session viewer(Session::Viewer, data.filePath("viewer"));
    int captures = 0;
    bool sourceReady = true;
    PreviewSource source(host, [&] {
        ++captures;
        if (!sourceReady)
            return QImage{};
        QImage frame(640, 360, QImage::Format_RGB32);
        frame.fill(captures % 2 == 0 ? Qt::red : Qt::blue);
        return frame;
    });
    QVERIFY2(host.startListening(0), qPrintable(host.status()));
    const auto password = host.temporaryPassword();
    QVERIFY(!password.isEmpty());
    auto wrongPassword = password;
    wrongPassword[0] = password[0] == u'A' ? u'B' : u'A';
    SessionApi &viewerApi = viewer;
    viewerApi.connectTo({host.deviceId().toStdString(), wrongPassword.toStdString()});
    QCOMPARE(viewerApi.snapshot().phase, SessionPhase::Verifying);
    QTRY_COMPARE_WITH_TIMEOUT(viewerApi.snapshot().phase, SessionPhase::Idle, 3000);
    QVERIFY2(viewer.status().contains("验证码错误"), qPrintable(viewer.status()));
    QVERIFY(!viewerApi.videoFrame().isValid());
    QVERIFY(!viewerApi.snapshot().inputAllowed);
    QVERIFY(!viewerApi.sendInput({InputEvent::KeyDown, 65}));
    QCOMPARE(host.state(), Session::Idle);
    QCOMPARE(captures, 0);
    QVERIFY(!viewer.hasPreviewFrame());

    QElapsedTimer timer;
    timer.start();
    viewer.connectTo(host.deviceId(), password);
    QTRY_VERIFY_WITH_TIMEOUT(viewer.hasPreviewFrame(), 2000);
    qInfo().nospace() << "connect_to_first_decoded_test_frame_ms=" << timer.elapsed();
    const auto first = viewer.previewFrame().pixelColor(0, 0);
    QTRY_VERIFY_WITH_TIMEOUT(viewer.previewFrame().pixelColor(0, 0) != first, 1000);
    QVERIFY(viewer.previewAvailable());

    sourceReady = false;
    QTRY_VERIFY_WITH_TIMEOUT(!viewer.hasPreviewFrame(), 3000);
    QCOMPARE(viewer.state(), Session::Connected);
    sourceReady = true;
    QTRY_VERIFY_WITH_TIMEOUT(viewer.hasPreviewFrame(), 2000);
    host.disconnectPeer();
    QTRY_COMPARE(viewer.state(), Session::Idle);
    QVERIFY(!viewer.hasPreviewFrame());
    QVERIFY(!viewer.previewAvailable());
    const auto stoppedAt = captures;
    QTest::qWait(PreviewIntervalMs * 2);
    QCOMPARE(captures, stoppedAt);

    viewer.connectTo(host.deviceId(), host.temporaryPassword());
    QTRY_VERIFY_WITH_TIMEOUT(viewer.hasPreviewFrame(), 2000);
    viewer.disconnectPeer();
    QVERIFY(!viewer.hasPreviewFrame());
    QTRY_COMPARE(host.state(), Session::Idle);
    QVERIFY(!host.previewRequested());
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

void PairingTest::invalidPortSettingsAndWriteFailureKeepAssistanceOff()
{
    QTemporaryDir data;
    QVERIFY(data.isValid());
    const auto path = data.filePath("listen-port");
    QVERIFY(savePrivateFile(path, "478210"));
    Session host(Session::Host, data.path());
    QVERIFY(host.ready());
    QVERIFY(host.listenPort().isEmpty());
    QVERIFY(host.status().contains("监听端口"));
    const QString address = "127.0.0.1";
    for (const QString &port : QStringList{"", "0", "-1", "+1", "00001", "65536", "123  ", "12.5", "abc"}) {
        QVERIFY(!host.startListening(address, port));
        QVERIFY(!host.listening());
    }
    QCOMPARE(parsePort("1"), 1);
    QCOMPARE(parsePort("65535"), 65535);
    QVERIFY(QFile::remove(path));
    QVERIFY(QDir().mkdir(path));
    QTcpServer probe;
    QVERIFY(probe.listen(QHostAddress::LocalHost));
    const auto port = QString::number(probe.serverPort());
    probe.close();
    QVERIFY(!host.startListening(address, port));
    QVERIFY(host.status().contains("无法保存监听端口"));
    QVERIFY(!host.listening());
    QVERIFY(host.endpoint().isEmpty());
    QVERIFY(host.listenPort().isEmpty());
    QVERIFY(QDir().rmdir(path));
    QVERIFY2(host.startListening(address, port), qPrintable(host.status()));
    QCOMPARE(host.listenPort(), port);
    QVERIFY(!host.startListening(address, QString("12345")));
    QCOMPARE(host.endpoint(), address + ":" + port);
}

void PairingTest::lanCredentialsResolveOnSelectedInterface()
{
    QTemporaryDir data;
    QVERIFY(data.isValid());
    Session host(Session::Host, data.filePath("host"));
    Session viewer(Session::Viewer, data.filePath("viewer"));
    const auto addresses = host.listenAddresses();
    if (addresses.size() < 2)
        QSKIP("A non-loopback IPv4 interface is required.");
    QVERIFY2(host.startListening(addresses[1], 0), qPrintable(host.status()));
    const auto endpoint = host.endpoint();
    QVERIFY(endpoint.startsWith(addresses[1] + ':'));

    // Another service can listen on the same port on loopback. Check the host's own listener.
    const auto verifyListener = [&host](const QString &address) {
        auto servers = host.findChildren<QWebSocketServer *>(Qt::FindDirectChildrenOnly);
        servers.removeIf([](const auto *server) { return !server->isListening(); });
        QCOMPARE(servers.size(), 1);
        const auto *server = servers.constFirst();
        QCOMPARE(server->serverAddress(), QHostAddress(address));
        QCOMPARE(server->serverPort(), host.endpoint().section(u':', 1).toUShort());
    };
    verifyListener(addresses[1]);

    const auto id = host.deviceId();
    viewer.connectTo(id, host.temporaryPassword());
    QTRY_COMPARE(viewer.state(), Session::Connected);
    QCOMPARE(host.state(), Session::Connected);
    QCOMPARE(viewer.endpoint(), endpoint);
    host.stopListening();
    QTRY_COMPARE(viewer.state(), Session::Idle);
    QVERIFY2(host.startListening(0), qPrintable(host.status()));
    verifyListener("127.0.0.1");
    QCOMPARE(host.deviceId(), id);
    viewer.connectTo(id, host.temporaryPassword());
    QTRY_COMPARE(viewer.state(), Session::Connected);
    QVERIFY(viewer.endpoint().startsWith("127.0.0.1:"));
    host.disconnectPeer();
    QTRY_COMPARE(viewer.state(), Session::Idle);
}

void PairingTest::siteDirectoryRequiresRegisteredPeers()
{
    QTemporaryDir data;
    QVERIFY(data.isValid());
    const auto hostPath = data.filePath("host");
    const auto viewerPath = data.filePath("viewer");
    const auto viewerFile = data.filePath("viewer/site-directory.json");
    QString id;
    QString hostFingerprint;
    QString viewerFingerprint;
    {
        Session host(Session::Host, hostPath);
        Session viewer(Session::Viewer, viewerPath);
        QVERIFY(host.ready() && viewer.ready());
        QVERIFY(!host.siteMode() && !viewer.siteMode());
        id = host.deviceId();
        hostFingerprint = host.localId();
        viewerFingerprint = viewer.localId();
    }
    const auto hostConfig = QJsonDocument(QJsonObject{{"version", 1}, {"viewers", QJsonArray{
        QJsonObject{{"address", "127.0.0.1"}, {"fingerprint", viewerFingerprint}}}}}).toJson();
    QVERIFY(savePrivateFile(data.filePath("host/site-directory.json"), hostConfig));
    const auto configureViewer = [&](const QString &digest) {
        const QJsonObject entry{{"device_id", id}, {"address", "127.0.0.1"}, {"fingerprint", digest}};
        return savePrivateFile(viewerFile, QJsonDocument(QJsonObject{{"version", 1}, {"hosts", QJsonArray{entry}}}).toJson());
    };
    Session host(Session::Host, hostPath);
    QVERIFY(host.ready() && host.siteMode());
    QVERIFY(host.startListening(0));
    const auto password = host.temporaryPassword();
    {
        auto conflicting = hostFingerprint;
        conflicting.back() = conflicting.back() == u'a' ? u'b' : u'a';
        QVERIFY(configureViewer(conflicting));
        Session viewer(Session::Viewer, viewerPath);
        QVERIFY(viewer.ready() && viewer.siteMode());
        viewer.connectTo(id, password);
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QVERIFY(viewer.status().contains("指纹"));
        QCOMPARE(host.state(), Session::Idle);
    }
    {
        Session other(Session::Viewer, data.filePath("other"));
        other.connectTo(id, password);
        QTRY_COMPARE(other.state(), Session::Idle);
        QVERIFY(other.status().contains("拒绝") || other.status().contains("验证"));
        QCOMPARE(host.state(), Session::Idle);
        QVERIFY(!host.previewRequested());
    }
    QVERIFY(configureViewer(hostFingerprint));
    {
        QFile config(viewerFile);
        QVERIFY(config.open(QIODevice::ReadOnly));
        auto root = QJsonDocument::fromJson(config.readAll()).object();
        config.close();
        auto entries = root.value("hosts").toArray();
        entries.append(entries.first().toObject());
        root.insert("hosts", entries);
        QVERIFY(savePrivateFile(viewerFile, QJsonDocument(root).toJson()));
        Session conflict(Session::Viewer, viewerPath);
        QVERIFY(!conflict.ready());
    }
    QVERIFY(configureViewer(hostFingerprint));
    Session viewer(Session::Viewer, viewerPath);
    QVERIFY(viewer.ready() && viewer.siteMode());
    viewer.connectTo(id == "123456789" ? "987654321" : "123456789", password);
    QCOMPARE(viewer.state(), Session::Idle);
    QVERIFY(viewer.status().contains("未登记"));
    auto wrong = password;
    wrong[0] = wrong[0] == u'A' ? u'B' : u'A';
    viewer.connectTo(id, wrong);
    QTRY_COMPARE(viewer.state(), Session::Idle);
    QVERIFY(viewer.status().contains("验证码错误"));
    QVERIFY(viewer.endpoint().isEmpty());
    viewer.connectTo(id, password);
    QTRY_COMPARE(viewer.state(), Session::Connected);
    QCOMPARE(viewer.endpoint(), host.endpoint());
    QCOMPARE(viewer.peerId(), hostFingerprint);
    QCOMPARE(host.peerId(), viewerFingerprint);
    viewer.disconnectPeer();
    QTRY_COMPARE(host.state(), Session::Idle);
    viewer.connectTo(id, host.temporaryPassword());
    QTRY_COMPARE(viewer.state(), Session::Connected);
    host.stopListening();
    QTRY_COMPARE(viewer.state(), Session::Idle);
}

void PairingTest::invalidSiteDirectoryDisablesConnection()
{
    QTemporaryDir data;
    QVERIFY(data.isValid());
    const auto path = data.filePath("site-directory.json");
    const auto entry = QJsonObject{{"address", "192.168.20.15"}, {"fingerprint", QString(64, u'a')}};
    const auto config = [](const QJsonArray &entries) {
        return QJsonDocument(QJsonObject{{"version", 1}, {"viewers", entries}}).toJson(QJsonDocument::Compact);
    };
    const auto valid = config({entry});
    const QList<QByteArray> badFiles{
        "not json", config({}), config({entry, entry}), QByteArray(65537, ' ') + valid,
        QByteArray(valid).replace("192.168.20.15", "203.0.113.1"),
        QByteArray(valid).replace("192.168.20.15", "localhost"),
        QByteArray(valid).replace("192.168.20.15", "0.0.0.0"),
        QByteArray(valid).replace(QByteArray(64, 'a'), "abcd"),
        QByteArray(valid).replace("\"version\":1", "\"version\":2")
    };
    for (const auto &bytes : badFiles) {
        QVERIFY(savePrivateFile(path, bytes));
        Session host(Session::Host, data.path());
        QVERIFY(!host.ready());
        QVERIFY(!host.startListening(0));
        QVERIFY(host.status().contains("站点目录"));
    }
    QVERIFY(savePrivateFile(path, valid));
    {
        Session viewer(Session::Viewer, data.path());
        QVERIFY(!viewer.ready());
    }
    Session host(Session::Host, data.path());
    QVERIFY(host.ready() && host.siteMode());
    const auto addresses = host.listenAddresses();
    if (addresses.size() > 1) {
        QVERIFY(host.startListening(addresses[1], 0));
        QUdpSocket loopback;
        loopback.setProxy(QNetworkProxy::NoProxy);
        QVERIFY(loopback.bind(QHostAddress::LocalHost, DiscoveryPort, QUdpSocket::DontShareAddress));
        QUdpSocket selected;
        selected.setProxy(QNetworkProxy::NoProxy);
        QVERIFY(!selected.bind(QHostAddress(addresses[1]), DiscoveryPort, QUdpSocket::DontShareAddress));
        host.stopListening();
        QVERIFY(selected.bind(QHostAddress(addresses[1]), DiscoveryPort, QUdpSocket::DontShareAddress));
    }
    QVERIFY(host.startListening(0));
    Session viewer(Session::Viewer, data.filePath("unlisted"));
    viewer.connectTo(host.deviceId(), host.temporaryPassword());
    QTRY_COMPARE(viewer.state(), Session::Idle);
    QVERIFY(viewer.status().contains("未找到"));
    QCOMPARE(host.state(), Session::Idle);
}

void PairingTest::validPasswordConnectsAutomaticallyAndCannotBeReused()
{
    QTemporaryDir data;
    QVERIFY(data.isValid());
    const auto legacyPeer = data.filePath("host/peer.json");
    const QByteArray legacyRecord = "{\"v\":1,\"type\":\"peer\"}";
    QVERIFY(QDir(data.path()).mkdir("host"));
    QVERIFY(savePrivateFile(legacyPeer, legacyRecord));
    Session host(Session::Host, data.filePath("host"));
    Session viewer(Session::Viewer, data.filePath("viewer"));
    QVERIFY2(host.startListening(0), qPrintable(host.status()));
    QVERIFY(isDeviceId(host.deviceId()));
    QVERIFY(!isDeviceId("012345678"));
    QVERIFY(!isDeviceId("12345678a"));
    const auto original = host.temporaryPassword();
    const auto id = host.deviceId();
    const auto wrongId = id == "123456789" ? QString("987654321") : QString("123456789");
    viewer.connectTo(wrongId, original);
    QTRY_COMPARE_WITH_TIMEOUT(viewer.state(), Session::Idle, 3000);
    QVERIFY(viewer.status().contains("未找到"));
    QVERIFY(viewer.endpoint().isEmpty());
    QCOMPARE(host.state(), Session::Idle);

    host.refreshPassword();
    const auto current = host.temporaryPassword();
    QVERIFY(!current.isEmpty() && current != original);
    viewer.connectTo(id, original);
    QTRY_COMPARE_WITH_TIMEOUT(viewer.state(), Session::Idle, 3000);
    QVERIFY(viewer.status().contains("验证码错误"));
    QVERIFY(viewer.endpoint().isEmpty());
    QCOMPARE(host.state(), Session::Idle);

    viewer.connectTo(id, current);
    QTRY_COMPARE(viewer.state(), Session::Connected);
    QCOMPARE(host.state(), Session::Connected);
    QCOMPARE(host.peerId(), viewer.localId());
    QVERIFY(!host.previewRequested());
    QCOMPARE(viewer.peerId(), host.localId());
    QVERIFY(host.temporaryPassword() == current);
    viewer.disconnectPeer();
    QTRY_COMPARE(host.state(), Session::Idle);
    QVERIFY(!host.temporaryPassword().isEmpty() && host.temporaryPassword() != current);
    viewer.connectTo(id, current);
    QTRY_COMPARE_WITH_TIMEOUT(viewer.state(), Session::Idle, 3000);
    QCOMPARE(host.state(), Session::Idle);

    viewer.connectTo(id, host.temporaryPassword());
    QTRY_COMPARE(viewer.state(), Session::Connected);
    host.disconnectPeer();
    QTRY_COMPARE(viewer.state(), Session::Idle);
    QFile record(legacyPeer);
    QVERIFY(record.open(QIODevice::ReadOnly));
    QCOMPARE(record.readAll(), legacyRecord);
    QVERIFY(!QFile::exists(data.filePath("viewer/peer.json")));
}

void PairingTest::unrelatedCodeRejectionsDoNotChangeDiscoveryTimeout()
{
    QTemporaryDir data;
    QVERIFY(data.isValid());
    Session host(Session::Host, data.filePath("host"));
    Session viewer(Session::Viewer, data.filePath("viewer"));
    const auto identity = Identity::load(data.filePath("host/device-key.pem"));
    QVERIFY(!identity.publicKey.isEmpty());
    QUdpSocket discovery;
    discovery.setProxy(QNetworkProxy::NoProxy);
    QVERIFY(discovery.bind(QHostAddress::LocalHost, DiscoveryPort, QUdpSocket::DontShareAddress));
    viewer.connectTo(host.deviceId(), host.temporaryPassword());
    QTRY_VERIFY(discovery.hasPendingDatagrams());
    const auto datagram = discovery.receiveDatagram();
    const auto query = readMessage(QString::fromUtf8(datagram.data()));
    QVERIFY(query.value("report_code_error").toBool());
    QJsonObject rejection{{"type", "code_rejected"}, {"device_id", host.deviceId()}, {"nonce", query.value("nonce")}};
    const auto sendRejection = [&](QJsonObject signedFields) {
        const auto signature = identity.sign(writeMessage(signedFields).toUtf8());
        QVERIFY(!signature.isEmpty());
        auto reply = rejection;
        reply.insert("host_key", encode(identity.publicKey));
        reply.insert("signature", encode(signature));
        const auto bytes = writeMessage(reply).toUtf8();
        QCOMPARE(discovery.writeDatagram(bytes, datagram.senderAddress(), quint16(datagram.senderPort())), bytes.size());
    };
    auto stale = rejection;
    stale.insert("nonce", encode(randomBytes(NonceBytes)));
    stale.insert("proof", query.value("proof"));
    sendRejection(stale);
    auto unrelated = rejection;
    unrelated.insert("proof", encode(randomBytes(PinBytes)));
    sendRejection(unrelated);
    QTRY_COMPARE_WITH_TIMEOUT(viewer.state(), Session::Idle, 3000);
    QVERIFY(viewer.status().contains("未找到"));
    QVERIFY(viewer.endpoint().isEmpty());
    QVERIFY(!viewer.controlAllowed() && !viewer.hasPreviewFrame());
}

void PairingTest::mismatchedDiscoveryAndIdentityAreRejected_data()
{
    QTest::addColumn<QString>("mismatch");
    QTest::newRow("unverified_offer") << QString("proof");
    QTest::newRow("stale_offer") << QString("nonce");
    QTest::newRow("wrong_certificate") << QString("pin");
    QTest::newRow("wrong_device") << QString("identity");
}

void PairingTest::mismatchedDiscoveryAndIdentityAreRejected()
{
    QFETCH(QString, mismatch);
    QTemporaryDir data;
    QVERIFY(data.isValid());
    Session viewer(Session::Viewer, data.filePath("viewer"));
    const auto tls = TlsIdentity::load(data.path());
    const auto identity = Identity::load(data.filePath("host.pem"));
    QVERIFY(isCurrent(tls.certificate));
    QVERIFY(!identity.publicKey.isEmpty());

    QUdpSocket discovery;
    discovery.setProxy(QNetworkProxy::NoProxy);
    QVERIFY(discovery.bind(QHostAddress::LocalHost, DiscoveryPort, QUdpSocket::DontShareAddress));
    QWebSocketServer server("test", QWebSocketServer::SecureMode);
    server.setProxy(QNetworkProxy::NoProxy);
    auto config = QSslConfiguration::defaultConfiguration();
    config.setLocalCertificate(tls.certificate);
    config.setPrivateKey(tls.key);
    config.setPeerVerifyMode(QSslSocket::VerifyNone);
    server.setSslConfiguration(config);
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));
    QSignalSpy connections(&server, &QWebSocketServer::newConnection);
    const auto id = QString("123456789");
    const auto code = encode(randomBytes(PasswordBytes));
    const auto password = verificationKey(id, code);
    QVERIFY(!password.isEmpty());
    viewer.connectTo(id, code);
    QTRY_VERIFY(discovery.hasPendingDatagrams());
    const auto query = discovery.receiveDatagram();
    const auto nonce = mismatch == "nonce" ? randomBytes(NonceBytes)
                       : field(readMessage(QString::fromUtf8(query.data())), "nonce", NonceBytes, NonceBytes);
    const auto endpoint = QString("127.0.0.1:%1").arg(server.serverPort());
    const auto realPin = fingerprint(tls.certificate.toDer());
    const auto pin = mismatch == "pin" ? randomBytes(PinBytes) : realPin;
    const auto hostId = mismatch == "identity" ? randomBytes(PinBytes) : fingerprint(identity.publicKey);
    const auto proof = mismatch == "proof" ? randomBytes(PinBytes)
                       : discoveryProof(password, id, nonce, endpoint, pin, hostId);
    const auto reply = writeMessage({{"type", "offer"}, {"device_id", id}, {"nonce", encode(nonce)},
                                    {"endpoint", endpoint}, {"tls_pin", encode(pin)}, {"host_id", encode(hostId)},
                                    {"proof", encode(proof)}}).toUtf8();
    QCOMPARE(discovery.writeDatagram(reply, query.senderAddress(), quint16(query.senderPort())), reply.size());
    if (mismatch == "identity") {
        QTRY_COMPARE(connections.count(), 1);
        auto *peer = server.nextPendingConnection();
        QVERIFY(peer);
        peer->setParent(&server);
        Transcript transcript;
        transcript.session = randomBytes(IdBytes);
        transcript.attempt = randomBytes(IdBytes);
        transcript.tlsPin = realPin;
        transcript.hostNonce = randomBytes(NonceBytes);
        transcript.hostKey = identity.publicKey;
        auto hello = transcript.message("hello");
        hello.insert("host_nonce", encode(transcript.hostNonce));
        hello.insert("host_key", encode(transcript.hostKey));
        hello.insert("signature", encode(identity.sign(transcript.bytes("hello"))));
        peer->sendTextMessage(writeMessage(hello));
    }
    QTRY_COMPARE_WITH_TIMEOUT(viewer.state(), Session::Idle, 4000);
    if (mismatch == "pin")
        QVERIFY(viewer.status().contains("TLS"));
    else if (mismatch == "identity")
        QVERIFY(viewer.status().contains(QStringLiteral("身份验证失败")));
    else
        QVERIFY(viewer.status().contains(QStringLiteral("未找到")));
    QCOMPARE(connections.count(), mismatch == "identity" ? 1 : 0);
    QVERIFY(!viewer.hasPreviewFrame());
}

static void openTestPeer(QWebSocket &socket, const QString &endpoint, const QByteArray &pin)
{
    QObject::connect(&socket, &QWebSocket::sslErrors, &socket, [&socket, pin](const auto &errors) {
        const auto certificate = socket.sslConfiguration().peerCertificate();
        if (isCurrent(certificate) && fingerprint(certificate.toDer()) == pin)
            socket.ignoreSslErrors(errors);
    });
    socket.open(QUrl("wss://" + endpoint));
}

static Transcript requestFor(const QJsonObject &hello, const QByteArray &pin, const Identity &viewer)
{
    return {field(hello, "session", IdBytes, IdBytes), field(hello, "attempt", IdBytes, IdBytes),
            pin, field(hello, "host_nonce", NonceBytes, NonceBytes),
            field(hello, "host_key", 1, MaxKeyBytes), randomBytes(NonceBytes), viewer.publicKey};
}

static QString requestMessage(const Transcript &request, const QByteArray &password, const QByteArray &signature)
{
    auto message = request.message("request");
    message.insert("viewer_nonce", encode(request.viewerNonce));
    message.insert("viewer_key", encode(request.viewerKey));
    message.insert("proof", encode(request.passwordProof(password)));
    message.insert("signature", encode(signature));
    return writeMessage(message);
}

void PairingTest::videoRequestRequiresSignedDecoderCapabilities()
{
    QTemporaryDir data;
    QVERIFY(data.isValid());
    Session host(Session::Host, data.filePath("host"));
    host.setVideoFactory(test::TestPeer::factory);
    host.enablePreview();
    const auto viewer = Identity::load(data.filePath("viewer.pem"));
    const auto pin = fingerprint(TlsIdentity::load(data.filePath("host")).certificate.toDer());
    QVERIFY(host.startListening(0));
    enum Scenario { Missing, Unsigned, Reserved, Signed };
    for (const auto scenario : {Missing, Unsigned, Reserved, Signed}) {
        QWebSocket socket;
        QSignalSpy messages(&socket, &QWebSocket::textMessageReceived);
        openTestPeer(socket, host.endpoint(), pin);
        QTRY_COMPARE(messages.count(), 1);
        const auto hello = readMessage(messages.first().first().toString());
        QCOMPARE(hello.value("codec_version").toInt(), CodecVersion);
        const auto request = requestFor(hello, pin, viewer);
        const auto password = verificationKey(host.deviceId(), host.temporaryPassword());
        const VideoCodecs decoders = scenario == Reserved ? VideoCodecs::fromInt(1) : VideoCodec::H264Hardware;
        const auto purpose = scenario == Signed || scenario == Reserved ? requestPurpose(decoders) : QByteArray("request");
        auto message = readMessage(requestMessage(request, password, viewer.sign(request.bytes(purpose))));
        if (scenario != Missing)
            message.insert("video_decoders", decoders.toInt());
        socket.sendTextMessage(writeMessage(message));
        QTRY_VERIFY(messages.count() >= 2);
        const auto reply = readMessage(messages[1].first().toString());
        if (scenario == Signed) {
            QCOMPARE(reply.value("type").toString(), QStringLiteral("approve"));
            QCOMPARE(reply.value("video").toString(), QStringLiteral("rtc-h264-v1"));
            QCOMPARE(readVideoCodecs(reply.value("video_encoders")), decoders);
            const VideoProfile profile{VideoCodec::H264Hardware};
            QVERIFY(Identity::verify(request.hostKey, request.bytes(approvalPurpose(profile, decoders, decoders)),
                                     field(reply, "signature", 1, MaxSignatureBytes)));
        } else {
            QCOMPARE(reply.value("type").toString(), scenario == Missing ? QStringLiteral("codec_mismatch")
                                                                        : QStringLiteral("denied"));
            QVERIFY(!reply.contains("video"));
        }
        QVERIFY(!host.previewRequested());
        socket.close();
        QTRY_COMPARE(host.state(), Session::Idle);
    }
}

void PairingTest::rotatingCodeRejectsAnInFlightProof()
{
    QTemporaryDir data;
    QVERIFY(data.isValid());
    Session host(Session::Host, data.filePath("host"), nullptr, 2000);
    const auto viewer = Identity::load(data.filePath("viewer.pem"));
    QVERIFY(host.setRefreshPolicy(Session::Hourly));
    host.refreshPassword();
    const auto code = host.temporaryPassword();
    const auto password = verificationKey(host.deviceId(), code);
    QVERIFY(!password.isEmpty());
    const auto pin = fingerprint(TlsIdentity::load(data.filePath("host")).certificate.toDer());
    QVERIFY2(host.startListening(0), qPrintable(host.status()));
    QWebSocket socket;
    QSignalSpy messages(&socket, &QWebSocket::textMessageReceived);
    openTestPeer(socket, host.endpoint(), pin);
    QTRY_COMPARE(messages.count(), 1);
    QCOMPARE(host.state(), Session::Verifying);
    const auto request = requestFor(readMessage(messages[0][0].toString()), pin, viewer);
    QVERIFY(!host.setRefreshPolicy(Session::RefreshOff));
    QTRY_VERIFY_WITH_TIMEOUT(!host.temporaryPassword().isEmpty() && host.temporaryPassword() != code, 3000);
    QCOMPARE(host.state(), Session::Verifying);
    socket.sendTextMessage(requestMessage(request, password, viewer.sign(request.bytes("request"))));
    QTRY_COMPARE_WITH_TIMEOUT(host.state(), Session::Idle, 2500);
    QTRY_COMPARE(socket.state(), QAbstractSocket::UnconnectedState);
    QCOMPARE(readMessage(messages.last()[0].toString()).value("type").toString(), QStringLiteral("denied"));
}

void PairingTest::verificationModeSelectsWhichCodesAreAccepted()
{
    QTemporaryDir data;
    QVERIFY(data.isValid());
    Session host(Session::Host, data.filePath("host"));
    Session viewer(Session::Viewer, data.filePath("viewer"));
    const auto custom = QStringLiteral("AbCd2391");
    const auto replacement = QStringLiteral("AbCdEf1234567890");
    QVERIFY(!host.setVerificationMode(Session::CustomOnly));
    for (const auto &invalid : {"abc1234", "a1234567890123456", "abcdefgh", "12345678", "abcdefgh123456_1", " a1234567"})
        QVERIFY(!host.setCustomPassword(QString::fromLatin1(invalid)));
    QVERIFY(host.setCustomPassword(custom));
    QVERIFY(host.setRefreshPolicy(Session::RefreshOff));
    QVERIFY2(host.startListening(0), qPrintable(host.status()));
    const auto randomCode = host.temporaryPassword();
    const auto expectConnection = [&](const QString &code) {
        viewer.connectTo(host.deviceId(), code);
        QTRY_COMPARE(viewer.state(), Session::Connected);
        QCOMPARE(host.state(), Session::Connected);
        host.disconnectPeer();
        QTRY_COMPARE(viewer.state(), Session::Idle);
    };
    const auto expectRejection = [&](const QString &code) {
        viewer.connectTo(host.deviceId(), code);
        QCOMPARE(viewer.state(), Session::Verifying);
        QTRY_COMPARE_WITH_TIMEOUT(viewer.state(), Session::Idle, 3000);
        QVERIFY2(viewer.status().contains(host.listening() ? "验证码错误" : "未找到"), qPrintable(viewer.status()));
        QVERIFY(viewer.endpoint().isEmpty());
        QCOMPARE(host.state(), Session::Idle);
    };
    expectRejection(custom);
    expectConnection(randomCode);
    QVERIFY(host.setVerificationMode(Session::CustomOnly));
    expectRejection(randomCode);
    expectConnection(custom);
    QVERIFY(host.setVerificationMode(Session::EitherCode));
    expectConnection(randomCode);
    expectConnection(custom);
    QVERIFY(host.setCustomPassword(replacement));
    expectRejection(custom);
    expectConnection(replacement);
    QVERIFY(host.temporaryPassword() == randomCode);
    host.refreshPassword();
    QVERIFY(!host.temporaryPassword().isEmpty() && host.temporaryPassword() != randomCode);
    expectConnection(host.temporaryPassword());
    host.stopListening();
    expectRejection(replacement);
}

void PairingTest::deviceIdAndVerificationSettingsSurviveRestart()
{
    QTemporaryDir data;
    QVERIFY(data.isValid());
    const auto path = data.filePath("host");
    const auto custom = QStringLiteral("Support123");
    QString id;
    QString savedCode;
    {
        Session host(Session::Host, path);
        QVERIFY(host.ready());
        id = host.deviceId();
        QVERIFY(isDeviceId(id));
        QVERIFY(!host.listening());
        QVERIFY(host.setCustomPassword(custom));
        QVERIFY(host.setVerificationMode(Session::EitherCode));
        QVERIFY(host.setRefreshPolicy(Session::RefreshOff));
        savedCode = host.temporaryPassword();
    }
    QFile settings(QDir(path).filePath("verification.json"));
    QVERIFY(settings.open(QIODevice::ReadOnly));
    QVERIFY(!settings.readAll().contains(custom.toLatin1()));
    Session host(Session::Host, path);
    QCOMPARE(host.deviceId(), id);
    QCOMPARE(host.verificationMode(), Session::EitherCode);
    QCOMPARE(host.refreshPolicy(), Session::RefreshOff);
    QVERIFY(host.customPasswordSet());
    QVERIFY(host.temporaryPassword() == savedCode);
    QVERIFY(!host.listening());
    QVERIFY2(host.startListening(0), qPrintable(host.status()));
    Session viewer(Session::Viewer, data.filePath("viewer"));
    viewer.connectTo(id, custom);
    QTRY_COMPARE(viewer.state(), Session::Connected);
    host.stopListening();
    QTRY_COMPARE(viewer.state(), Session::Idle);
    QCOMPARE(host.deviceId(), id);
    QVERIFY(host.temporaryPassword() == savedCode);
}

void PairingTest::overdueRefreshUsesConfiguredHours_data()
{
    QTest::addColumn<int>("hours");
    QTest::addColumn<bool>("overdue");
    for (const int hours : {1, 12, 24}) {
        QTest::newRow(qPrintable(QString("%1_hours_pending").arg(hours))) << hours << false;
        QTest::newRow(qPrintable(QString("%1_hours_elapsed").arg(hours))) << hours << true;
    }
}

void PairingTest::overdueRefreshUsesConfiguredHours()
{
    QFETCH(int, hours);
    QFETCH(bool, overdue);
    QTemporaryDir data;
    QVERIFY(data.isValid());
    QString code;
    {
        Session host(Session::Host, data.path());
        QVERIFY(host.ready());
        QVERIFY(host.setRefreshPolicy(Session::RefreshPolicy(hours)));
        code = host.temporaryPassword();
    }
    QFile settings(data.filePath("verification.json"));
    QVERIFY(settings.open(QIODevice::ReadOnly));
    auto object = QJsonDocument::fromJson(settings.readAll()).object();
    settings.close();
    const qint64 marginMs = 60'000;
    const qint64 ageMs = qint64(hours) * 3'600'000 + (overdue ? marginMs : -marginMs);
    object.insert("generated_at_ms", QDateTime::currentMSecsSinceEpoch() - ageMs);
    QVERIFY(savePrivateFile(settings.fileName(), QJsonDocument(object).toJson(QJsonDocument::Compact)));
    Session host(Session::Host, data.path());
    QVERIFY(host.ready());
    QVERIFY(!host.temporaryPassword().isEmpty());
    QCOMPARE(host.temporaryPassword() != code, overdue);
}

void PairingTest::staleSignatureCannotAuthenticateAFreshAttempt()
{
    QTemporaryDir data;
    QVERIFY(data.isValid());
    Session host(Session::Host, data.filePath("host"));
    const auto viewer = Identity::load(data.filePath("viewer.pem"));
    QVERIFY2(host.startListening(0), qPrintable(host.status()));
    const auto pin = fingerprint(TlsIdentity::load(data.filePath("host")).certificate.toDer());
    const auto password = verificationKey(host.deviceId(), host.temporaryPassword());
    Transcript prior;
    {
        QWebSocket socket;
        QSignalSpy messages(&socket, &QWebSocket::textMessageReceived);
        openTestPeer(socket, host.endpoint(), pin);
        QTRY_COMPARE(messages.count(), 1);
        prior = requestFor(readMessage(messages[0][0].toString()), pin, viewer);
        socket.sendTextMessage(requestMessage(prior, password, viewer.sign(prior.bytes("request"))));
        QTRY_COMPARE(host.state(), Session::Connected);
        host.disconnectPeer();
        QTRY_COMPARE(socket.state(), QAbstractSocket::UnconnectedState);
    }
    QWebSocket socket;
    QSignalSpy messages(&socket, &QWebSocket::textMessageReceived);
    openTestPeer(socket, host.endpoint(), pin);
    QTRY_COMPARE(messages.count(), 1);
    const auto fresh = requestFor(readMessage(messages[0][0].toString()), pin, viewer);
    QVERIFY(prior.session != fresh.session);
    const auto current = verificationKey(host.deviceId(), host.temporaryPassword());
    QVERIFY(!current.isEmpty() && current != password);
    socket.sendTextMessage(requestMessage(fresh, current, viewer.sign(prior.bytes("request"))));
    QTRY_COMPARE(host.state(), Session::Idle);
    QTRY_COMPARE(socket.state(), QAbstractSocket::UnconnectedState);
    QCOMPARE(readMessage(messages.last()[0].toString()).value("type").toString(), QStringLiteral("denied"));
}

void PairingTest::silenceClosesAnAuthenticatedSession()
{
    QTemporaryDir data;
    QVERIFY(data.isValid());
    Session host(Session::Host, data.filePath("host"));
    const auto viewer = Identity::load(data.filePath("viewer.pem"));
    QVERIFY2(host.startListening(0), qPrintable(host.status()));
    const auto pin = fingerprint(TlsIdentity::load(data.filePath("host")).certificate.toDer());
    const auto password = verificationKey(host.deviceId(), host.temporaryPassword());
    QWebSocket socket;
    QSignalSpy messages(&socket, &QWebSocket::textMessageReceived);
    openTestPeer(socket, host.endpoint(), pin);
    QTRY_COMPARE(messages.count(), 1);
    const auto request = requestFor(readMessage(messages[0][0].toString()), pin, viewer);
    QElapsedTimer timer;
    timer.start();
    socket.sendTextMessage(requestMessage(request, password, viewer.sign(request.bytes("request"))));
    QTRY_COMPARE(host.state(), Session::Connected);
    QTRY_COMPARE_WITH_TIMEOUT(host.state(), Session::Idle, 2500);
    const auto elapsed = timer.elapsed();
    QVERIFY(elapsed >= 2000);
    qInfo().nospace() << "heartbeat_close_ms=" << elapsed;
    QVERIFY(host.status().contains(QStringLiteral("心跳")));
    QTRY_COMPARE(socket.state(), QAbstractSocket::UnconnectedState);
}

void PairingTest::previewWaitsForAcknowledgement()
{
    QTemporaryDir data;
    QVERIFY(data.isValid());
    Session host(Session::Host, data.filePath("host"));
    const auto viewer = Identity::load(data.filePath("viewer.pem"));
    int captures = 0;
    PreviewSource source(host, [&] {
        ++captures;
        QImage frame(640, 360, QImage::Format_RGB32);
        frame.fill(Qt::red);
        return frame;
    });
    QVERIFY2(host.startListening(0), qPrintable(host.status()));
    const auto pin = fingerprint(TlsIdentity::load(data.filePath("host")).certificate.toDer());
    const auto password = verificationKey(host.deviceId(), host.temporaryPassword());
    QWebSocket socket;
    QSignalSpy messages(&socket, &QWebSocket::textMessageReceived);
    QSignalSpy frames(&socket, &QWebSocket::binaryMessageReceived);
    openTestPeer(socket, host.endpoint(), pin);
    QTRY_COMPARE(messages.count(), 1);
    const auto request = requestFor(readMessage(messages[0][0].toString()), pin, viewer);
    socket.sendTextMessage(requestMessage(request, password, viewer.sign(request.bytes("request"))));
    QTRY_COMPARE(host.state(), Session::Connected);
    QTRY_VERIFY(messages.count() >= 2);
    QCOMPARE(readMessage(messages[1][0].toString()).value("preview").toInt(), PreviewVersion);
    QTest::qWait(PreviewIntervalMs * 2);
    QCOMPARE(captures, 0);
    socket.sendTextMessage(writeMessage(request.message("preview_start")));
    QTRY_COMPARE(frames.count(), 1);
    QTest::qWait(PreviewIntervalMs * 2);
    QCOMPARE(captures, 1);
    QCOMPARE(frames.count(), 1);
    socket.sendTextMessage(writeMessage(request.message("preview_ack")));
    QTRY_COMPARE(frames.count(), 2);
    QCOMPARE(captures, 2);
    host.disconnectPeer();
    QTRY_COMPARE(socket.state(), QAbstractSocket::UnconnectedState);
    QVERIFY(!host.previewRequested());
}

void PairingTest::profileLockPreventsConcurrentTrustChanges()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    Session first(Session::Viewer, directory.path());
    Session second(Session::Viewer, directory.path());
    QVERIFY(first.ready());
    QVERIFY(!second.ready());
#ifndef Q_OS_WIN
    // Qt file permission bits on Windows do not represent the profile ACL.
    QVERIFY(QFile::permissions(directory.filePath("device-key.pem")) & QFileDevice::ReadOwner);
    QVERIFY(!(QFile::permissions(directory.filePath("device-key.pem")) &
              (QFileDevice::ReadGroup | QFileDevice::ReadOther)));
#endif
}

QTEST_GUILESS_MAIN(PairingTest)
#include "PairingTest.moc"
