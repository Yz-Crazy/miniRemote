#include "Session.h"

#include "media/PreviewCodec.h"

#include <QDir>
#include <QFile>
#include <QNetworkDatagram>
#include <QNetworkInterface>
#include <QNetworkProxy>
#include <QRandomGenerator>
#include <QSslConfiguration>
#include <QSslError>
#include <QUrl>
#include <QWebSocket>
#include <QWebSocketServer>

namespace remote {
namespace {

constexpr int DiscoveryMs = 2'000;
constexpr int DiscoveryRetryMs = 300;
constexpr int HandshakeMs = 8'000;
constexpr int HeartbeatMs = 500;
constexpr int HeartbeatTimeoutMs = 2'000;

} // namespace

Session::Session(Role role, const QString &directory, QObject *parent, int passwordLifetimeMs)
    : QObject(parent), role_(role),
      lock_(QDir(directory).filePath("instance.lock")), passwordLifetimeMs_(passwordLifetimeMs)
{
    const auto permissions = QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner;
    if (!QDir().mkpath(directory) || !QFile::setPermissions(directory, permissions) || !lock_.tryLock(0)) {
        status_ = tr("无法打开本地数据。请检查目录权限或关闭同一端的另一个实例。");
        return;
    }
    identity_ = Identity::load(QDir(directory).filePath("device-key.pem"));
    if (role_ == Host)
        tls_ = TlsIdentity::load(directory);
    if (identity_.publicKey.isEmpty() || !QSslSocket::supportsSsl() ||
        (role_ == Host && (!isCurrent(tls_.certificate) || tls_.key.isNull()))) {
        status_ = tr("无法加载本地设备身份或 TLS 配置。");
        return;
    }
    ready_ = true;
    status_ = role_ == Host ? tr("监听已关闭。") : tr("等待连接。");

    discovery_.setProxy(QNetworkProxy::NoProxy);
    if (role_ == Host)
        connect(&discovery_, &QUdpSocket::readyRead, this, &Session::answerDiscovery);
    else
        connect(&discovery_, &QUdpSocket::readyRead, this, &Session::receiveDiscovery);
    discoveryTimer_.setInterval(DiscoveryRetryMs);
    connect(&discoveryTimer_, &QTimer::timeout, this, &Session::sendDiscovery);
    passwordTimer_.setSingleShot(true);
    passwordTimer_.setTimerType(Qt::PreciseTimer);
    connect(&passwordTimer_, &QTimer::timeout, this, [this] {
        clearPassword();
        if (state_ == Verifying)
            finish(tr("临时密码已过期，已尝试更新。"), "denied");
        else if (listening())
            refreshPassword();
    });
    phaseTimer_.setSingleShot(true);
    phaseTimer_.setTimerType(Qt::PreciseTimer);
    connect(&phaseTimer_, &QTimer::timeout, this, [this] {
        if (!discoveryNonce_.isEmpty())
            finish(tr("未找到可连接的设备，请检查 ID、临时密码和局域网。"));
        else
            finish(tr("设备连接验证超时。"), "close");
    });
    heartbeat_.setInterval(HeartbeatMs);
    heartbeat_.setTimerType(Qt::PreciseTimer);
    connect(&heartbeat_, &QTimer::timeout, this, [this] {
        if (heartbeatDeadline_.hasExpired())
            finish(tr("连接心跳超时。"), "close");
        else if (!send(transcript_.message("heartbeat")))
            finish(tr("无法发送连接心跳。"));
    });
    watchdog_.setSingleShot(true);
    watchdog_.setTimerType(Qt::PreciseTimer);
    connect(&watchdog_, &QTimer::timeout, this, [this] {
        finish(tr("连接心跳超时。"), "close");
    });
    previewFrameTimer_.setSingleShot(true);
    previewFrameTimer_.setInterval(HeartbeatTimeoutMs);
    connect(&previewFrameTimer_, &QTimer::timeout, this, &Session::clearPreviewFrame);
}

Session::~Session()
{
    if (socket_) {
        QObject::disconnect(socket_, nullptr, this, nullptr);
        socket_->abort();
    }
}

QString Session::temporaryPassword() const
{
    return password_.isEmpty() || passwordDeadline_.hasExpired() ? QString{} : encode(password_);
}

QString Session::localId() const
{
    return identity_.publicKey.isEmpty() ? QString{} : QString::fromLatin1(fingerprint(identity_.publicKey).toHex());
}

QString Session::peerId() const
{
    if (state_ != Waiting && state_ != Connected)
        return {};
    const auto &key = role_ == Host ? transcript_.viewerKey : transcript_.hostKey;
    return key.isEmpty() ? QString{} : QString::fromLatin1(fingerprint(key).toHex());
}

QStringList Session::listenAddresses() const
{
    QStringList addresses;
    for (const auto &interface : QNetworkInterface::allInterfaces()) {
        if (!interface.flags().testFlag(QNetworkInterface::IsUp) ||
            interface.flags().testFlag(QNetworkInterface::IsLoopBack))
            continue;
        for (const auto &entry : interface.addressEntries()) {
            const auto ip = entry.ip();
            if (ip.protocol() != QAbstractSocket::IPv4Protocol || ip.isLoopback())
                continue;
            const auto address = ip.toString();
            if (!parseIpv4Address(address).isNull())
                addresses.append(address);
        }
    }
    addresses.removeDuplicates();
    addresses.sort();
    addresses.prepend("127.0.0.1");
    return addresses;
}

bool Session::startListening(int port)
{
    return startListening("127.0.0.1", port);
}

bool Session::startListening(const QString &address, int port)
{
    if (!ready_ || role_ != Host || listening() || port < 0 || port > 65535)
        return false;
    if (!listenAddresses().contains(address)) {
        transition(Idle, tr("此 IPv4 地址当前不可用，请重新选择监听地址。"));
        return false;
    }
    auto *server = new QWebSocketServer("miniRemote", QWebSocketServer::SecureMode, this);
    server->setProxy(QNetworkProxy::NoProxy);
    auto config = QSslConfiguration::defaultConfiguration();
    config.setProtocol(QSsl::TlsV1_2OrLater);
    config.setLocalCertificate(tls_.certificate);
    config.setPrivateKey(tls_.key);
    config.setPeerVerifyMode(QSslSocket::VerifyNone); // The viewer proves its identity at the session layer.
    server->setSslConfiguration(config);
    server->setHandshakeTimeout(HandshakeMs);
    server->setMaxPendingConnections(1);
    if (!server->listen(QHostAddress(address), quint16(port))) {
        const auto error = server->errorString();
        server->deleteLater();
        transition(Idle, tr("无法在 %1:%2 开始监听。%3").arg(address).arg(port).arg(error));
        return false;
    }
    listenAddress_ = QHostAddress(address);
    listenInterface_ = 0;
    listenPrefix_ = -1;
    listenBroadcast_.clear();
    if (!listenAddress_.isLoopback()) {
        for (const auto &interface : QNetworkInterface::allInterfaces()) {
            if (!interface.flags().testFlag(QNetworkInterface::IsUp))
                continue;
            for (const auto &entry : interface.addressEntries()) {
                if (entry.ip() != listenAddress_)
                    continue;
                listenInterface_ = interface.index();
                listenPrefix_ = entry.prefixLength();
                listenBroadcast_ = entry.broadcast();
                break;
            }
            if (listenInterface_ != 0)
                break;
        }
    }
    const QHostAddress discoveryAddress = listenAddress_.isLoopback() ? listenAddress_ : QHostAddress::AnyIPv4;
    if (!discovery_.bind(discoveryAddress, DiscoveryPort, QUdpSocket::DontShareAddress)) {
        server->close();
        server->deleteLater();
        transition(Idle, tr("无法开启设备发现（UDP %1）。%2").arg(DiscoveryPort).arg(discovery_.errorString()));
        return false;
    }
    if (deviceId_.isEmpty())
        deviceId_ = QString::number(QRandomGenerator::system()->bounded(100'000'000u, 1'000'000'000u));
    server_ = server;
    endpoint_ = QString("%1:%2").arg(address).arg(server_->serverPort());
    connect(server_, &QWebSocketServer::newConnection, this, &Session::acceptConnections);
    refreshPassword();
    return true;
}

void Session::stopListening()
{
    if (!server_)
        return;
    auto *server = server_;
    server_ = nullptr;
    server->close();
    server->deleteLater();
    endpoint_.clear();
    discovery_.close();
    clearPassword();
    finish(tr("监听已关闭。"), "close");
}

void Session::refreshPassword()
{
    if (!listening() || state_ != Idle)
        return;
    transition(Idle, renewPassword() ? tr("监听已开启，临时密码有效期 5 分钟。") : tr("无法生成临时密码。"));
}

bool Session::renewPassword()
{
    clearPassword();
    password_ = randomBytes(PasswordBytes);
    if (password_.isEmpty())
        return false;
    passwordDeadline_.setRemainingTime(passwordLifetimeMs_, Qt::PreciseTimer);
    passwordTimer_.start(passwordLifetimeMs_);
    return true;
}

void Session::clearPassword()
{
    passwordTimer_.stop();
    password_.clear();
}

void Session::answerDiscovery()
{
    while (discovery_.hasPendingDatagrams()) {
        const auto datagram = discovery_.receiveDatagram(MaxDiscoveryBytes + 1);
        const auto source = datagram.senderAddress();
        const auto destination = datagram.destinationAddress();
        if (state_ != Idle || password_.isEmpty() || passwordDeadline_.hasExpired() ||
            datagram.data().size() > MaxDiscoveryBytes || datagram.senderPort() <= 0 ||
            parseIpv4Address(source.toString()).isNull() || source.isLoopback() != listenAddress_.isLoopback())
            continue;
        if (!listenAddress_.isLoopback() && source != listenAddress_ &&
            (listenPrefix_ < 0 || !source.isInSubnet(listenAddress_, listenPrefix_)))
            continue;
        if ((!destination.isNull() && destination != listenAddress_ && destination != listenBroadcast_) ||
            (source != listenAddress_ && datagram.interfaceIndex() && listenInterface_ &&
             datagram.interfaceIndex() != uint(listenInterface_)))
            continue;
        const auto query = readMessage(QString::fromUtf8(datagram.data()));
        const auto nonce = field(query, "nonce", NonceBytes, NonceBytes);
        if (query.value("type") != "discover" || query.value("device_id") != deviceId_ || nonce.isEmpty() ||
            !sameSecret(field(query, "proof", PinBytes, PinBytes), discoveryProof(password_, deviceId_, nonce)))
            continue;
        const auto pin = fingerprint(tls_.certificate.toDer());
        const auto hostId = fingerprint(identity_.publicKey);
        const auto reply = writeMessage({{"type", "offer"}, {"device_id", deviceId_}, {"nonce", encode(nonce)},
                                        {"endpoint", endpoint_}, {"tls_pin", encode(pin)}, {"host_id", encode(hostId)},
                                        {"proof", encode(discoveryProof(password_, deviceId_, nonce, endpoint_, pin, hostId))}});
        discovery_.writeDatagram(reply.toUtf8(), source, quint16(datagram.senderPort()));
    }
}

void Session::acceptConnections()
{
    while (server_ && server_->hasPendingConnections()) {
        auto *socket = server_->nextPendingConnection();
        if (socket_ || password_.isEmpty() || passwordDeadline_.hasExpired()) {
            socket->abort();
            socket->deleteLater();
            continue;
        }
        transcript_.session = randomBytes(IdBytes);
        transcript_.attempt = randomBytes(IdBytes);
        transcript_.tlsPin = fingerprint(tls_.certificate.toDer());
        transcript_.hostNonce = randomBytes(NonceBytes);
        transcript_.hostKey = identity_.publicKey;
        attach(socket);
        auto message = transcript_.message("hello");
        message.insert("host_nonce", encode(transcript_.hostNonce));
        message.insert("host_key", encode(transcript_.hostKey));
        if (transcript_.session.isEmpty() || transcript_.attempt.isEmpty() || transcript_.hostNonce.isEmpty() ||
            !sendSigned(message, "hello")) {
            finish(tr("无法生成设备验证挑战。"));
            continue;
        }
        phaseTimer_.start(HandshakeMs);
        transition(Verifying, tr("正在验证主控设备。"));
    }
}

void Session::connectTo(const QString &deviceId, const QString &password)
{
    if (!ready_ || role_ != Viewer || state_ != Idle)
        return;
    const auto id = deviceId.trimmed();
    const auto secret = field({{"password", password.trimmed()}}, "password", PasswordBytes, PasswordBytes);
    if (!isDeviceId(id) || secret.isEmpty()) {
        transition(Idle, tr("请输入被控端显示的 9 位设备 ID 和完整临时密码。"));
        return;
    }
    const auto nonce = randomBytes(NonceBytes);
    if (nonce.isEmpty() || !discovery_.bind(QHostAddress::AnyIPv4, 0, QUdpSocket::DontShareAddress)) {
        transition(Idle, tr("无法启动局域网设备发现。"));
        return;
    }
    discoveryTargets_ = {QHostAddress::LocalHost};
    for (const auto &interface : QNetworkInterface::allInterfaces()) {
        if (!interface.flags().testFlag(QNetworkInterface::IsUp) ||
            interface.flags().testFlag(QNetworkInterface::IsLoopBack))
            continue;
        for (const auto &entry : interface.addressEntries()) {
            if (parseIpv4Address(entry.ip().toString()).isNull() || entry.ip().isLoopback())
                continue;
            if (!discoveryTargets_.contains(entry.ip()))
                discoveryTargets_.append(entry.ip());
            if (!entry.broadcast().isNull() && !discoveryTargets_.contains(entry.broadcast()))
                discoveryTargets_.append(entry.broadcast());
        }
    }
    targetId_ = id;
    password_ = secret;
    discoveryNonce_ = nonce;
    phaseTimer_.start(DiscoveryMs);
    discoveryTimer_.start();
    transition(Verifying, tr("正在查找被控设备。"));
    sendDiscovery();
}

void Session::sendDiscovery()
{
    if (discoveryNonce_.isEmpty())
        return;
    const auto query = writeMessage({{"type", "discover"}, {"device_id", targetId_}, {"nonce", encode(discoveryNonce_)},
                                     {"proof", encode(discoveryProof(password_, targetId_, discoveryNonce_))}}).toUtf8();
    for (const auto &target : discoveryTargets_)
        discovery_.writeDatagram(query, target, DiscoveryPort);
}

void Session::receiveDiscovery()
{
    while (!discoveryNonce_.isEmpty() && phaseTimer_.remainingTime() > 0 && discovery_.hasPendingDatagrams()) {
        const auto datagram = discovery_.receiveDatagram(MaxDiscoveryBytes + 1);
        if (datagram.data().size() > MaxDiscoveryBytes || datagram.senderPort() != DiscoveryPort)
            continue;
        const auto offer = readMessage(QString::fromUtf8(datagram.data()));
        const auto address = offer.value("endpoint").toString();
        const auto pin = field(offer, "tls_pin", PinBytes, PinBytes);
        const auto hostId = field(offer, "host_id", PinBytes, PinBytes);
        if (offer.value("type") != "offer" || offer.value("device_id") != targetId_ ||
            field(offer, "nonce", NonceBytes, NonceBytes) != discoveryNonce_ ||
            !isIpv4Endpoint(address) || address.section(u':', 0, 0) != datagram.senderAddress().toString() ||
            pin.isEmpty() || hostId.isEmpty() ||
            !sameSecret(field(offer, "proof", PinBytes, PinBytes),
                        discoveryProof(password_, targetId_, discoveryNonce_, address, pin, hostId)))
            continue;
        discoveryTimer_.stop();
        discovery_.close();
        discoveryNonce_.clear();
        transcript_.tlsPin = pin;
        expectedHostId_ = hostId;
        openEndpoint(address);
        return;
    }
}

void Session::openEndpoint(const QString &address)
{
    auto *socket = new QWebSocket;
    socket->setProxy(QNetworkProxy::NoProxy);
    attach(socket);
    auto config = QSslConfiguration::defaultConfiguration();
    config.setProtocol(QSsl::TlsV1_2OrLater);
    config.setPeerVerifyMode(QSslSocket::VerifyPeer);
    socket->setSslConfiguration(config);
    connect(socket, &QWebSocket::sslErrors, this, [this, socket](const QList<QSslError> &errors) {
        if (socket_ != socket || !checkCertificate())
            return;
        const auto cert = socket->sslConfiguration().peerCertificate();
        for (const auto &error : errors) {
            // The pinned certificate stays valid when the host moves to another IPv4 address.
            if (error.error() == QSslError::HostNameMismatch)
                continue;
            if (error.certificate() != cert ||
                (error.error() != QSslError::SelfSignedCertificate &&
                 error.error() != QSslError::CertificateUntrusted))
                return;
        }
        socket->ignoreSslErrors(errors);
    });
    connect(socket, &QWebSocket::connected, this, [this, socket] {
        if (socket_ == socket && !checkCertificate())
            finish(tr("被控端 TLS 证书与设备发现结果不匹配。"));
    });
    endpoint_ = address;
    phaseTimer_.start(HandshakeMs);
    transition(Verifying, tr("正在验证被控设备。"));
    socket->open(QUrl("wss://" + address));
}

bool Session::checkCertificate() const
{
    if (!socket_)
        return false;
    const auto certificate = socket_->sslConfiguration().peerCertificate();
    return isCurrent(certificate) && fingerprint(certificate.toDer()) == transcript_.tlsPin;
}

void Session::attach(QWebSocket *socket)
{
    socket_ = socket;
    socket->setParent(this);
    socket->setMaxAllowedIncomingFrameSize(MaxMessageBytes);
    socket->setMaxAllowedIncomingMessageSize(MaxMessageBytes);
    connect(socket, &QWebSocket::textMessageReceived, this, [this, socket](const QString &text) {
        if (socket_ == socket)
            receive(text);
    });
    connect(socket, &QWebSocket::binaryMessageReceived, this, [this, socket](const QByteArray &jpeg) {
        if (socket_ == socket)
            receivePreview(jpeg);
    });
    connect(socket, &QWebSocket::disconnected, this, [this, socket] {
        if (socket_ == socket)
            finish(tr("对端已断开。"));
    });
    connect(socket, &QWebSocket::errorOccurred, this, [this, socket](QAbstractSocket::SocketError error) {
        if (socket_ != socket)
            return;
        finish(error == QAbstractSocket::SslHandshakeFailedError
               ? tr("TLS 握手失败，请重新核对被控端设备 ID 和临时密码。")
               : tr("连接失败，请确认被控端正在监听。"));
    });
}

void Session::receive(const QString &text)
{
    if ((state_ == Verifying || state_ == Waiting) && phaseTimer_.remainingTime() <= 0) {
        finish(tr("设备连接验证超时。"), "close");
        return;
    }
    const auto message = readMessage(text);
    const auto type = message.value("type").toString();
    if (role_ == Viewer && state_ == Verifying && type == "hello") {
        receiveHello(message);
        return;
    }
    if (!transcript_.matches(message)) {
        finish(tr("收到无效的会话消息。"));
        return;
    }
    if (type == "close") {
        finish(tr("对端已结束会话。"));
    } else if (role_ == Host && state_ == Verifying && type == "request") {
        receiveRequest(message);
    } else if (role_ == Viewer && state_ == Waiting && type == "approve") {
        receiveAuthorization(message);
    } else if (role_ == Viewer && state_ == Waiting && type == "denied") {
        finish(tr("被控端拒绝连接，请检查临时密码后重试。"));
    } else if (state_ == Connected && type == "heartbeat" && !heartbeatDeadline_.hasExpired()) {
        refreshHeartbeat();
    } else if (role_ == Host && state_ == Connected && previewEnabled_ && !heartbeatDeadline_.hasExpired() &&
               type == "preview_start" && !previewRequested_) {
        previewRequested_ = true;
        emit changed();
    } else if (role_ == Host && previewRequested() && !heartbeatDeadline_.hasExpired() &&
               type == "preview_ack" && previewInFlight_) {
        previewInFlight_ = false;
    } else {
        finish(tr("收到与当前会话状态不符的消息。"));
    }
}

void Session::enablePreview()
{
    if (role_ == Host && !listening())
        previewEnabled_ = true;
}

bool Session::canSendPreview() const
{
    return socket_ && previewRequested() && !previewInFlight_ && !heartbeatDeadline_.hasExpired() &&
           socket_->bytesToWrite() == 0;
}

void Session::sendPreview(const QByteArray &jpeg)
{
    if (!canSendPreview() || jpeg.isEmpty() || jpeg.size() > PreviewMaxBytes)
        return;
    previewInFlight_ = true;
    if (socket_->sendBinaryMessage(jpeg) != jpeg.size())
        finish(tr("无法发送桌面预览。"));
}

void Session::receivePreview(const QByteArray &jpeg)
{
    if (role_ != Viewer || state_ != Connected || !previewAvailable_ || heartbeatDeadline_.hasExpired()) {
        finish(tr("收到与当前会话状态不符的画面。"));
        return;
    }
    const auto image = decodePreview(jpeg);
    if (image.isNull() || !send(transcript_.message("preview_ack"))) {
        finish(tr("无法接收桌面预览。"));
        return;
    }
    previewFrame_ = image;
    previewFrameTimer_.start();
    emit previewFrameChanged();
}

void Session::clearPreviewFrame()
{
    previewFrameTimer_.stop();
    if (!previewFrame_.isNull()) {
        previewFrame_ = {};
        emit previewFrameChanged();
    }
}

void Session::receiveHello(const QJsonObject &message)
{
    transcript_.session = field(message, "session", IdBytes, IdBytes);
    transcript_.attempt = field(message, "attempt", IdBytes, IdBytes);
    transcript_.hostNonce = field(message, "host_nonce", NonceBytes, NonceBytes);
    transcript_.hostKey = field(message, "host_key", 1, MaxKeyBytes);
    const auto signature = field(message, "signature", 1, MaxSignatureBytes);
    if (!checkCertificate() || !transcript_.matches(message) || transcript_.hostNonce.isEmpty() ||
        fingerprint(transcript_.hostKey) != expectedHostId_ ||
        !Identity::verify(transcript_.hostKey, transcript_.bytes("hello"), signature)) {
        finish(tr("被控端设备身份验证失败。"));
        return;
    }
    transcript_.viewerNonce = randomBytes(NonceBytes);
    transcript_.viewerKey = identity_.publicKey;
    auto request = transcript_.message("request");
    request.insert("viewer_nonce", encode(transcript_.viewerNonce));
    request.insert("viewer_key", encode(transcript_.viewerKey));
    request.insert("proof", encode(transcript_.passwordProof(password_)));
    clearPassword();
    if (transcript_.viewerNonce.isEmpty() || !sendSigned(request, "request")) {
        finish(tr("无法签署连接请求。"));
        return;
    }
    phaseTimer_.start(HandshakeMs);
    transition(Waiting, tr("正在等待被控端完成连接验证。"));
}

void Session::receiveRequest(const QJsonObject &message)
{
    transcript_.viewerNonce = field(message, "viewer_nonce", NonceBytes, NonceBytes);
    transcript_.viewerKey = field(message, "viewer_key", 1, MaxKeyBytes);
    const auto signature = field(message, "signature", 1, MaxSignatureBytes);
    const auto proof = field(message, "proof", PinBytes, PinBytes);
    if (password_.isEmpty() || passwordDeadline_.hasExpired() || transcript_.viewerNonce.isEmpty() ||
        !sameSecret(proof, transcript_.passwordProof(password_)) ||
        !Identity::verify(transcript_.viewerKey, transcript_.bytes("request"), signature)) {
        finish(tr("主控身份或临时密码验证失败。"), "denied");
        return;
    }
    clearPassword();
    auto authorization = transcript_.message("approve");
    if (previewEnabled_)
        authorization.insert("preview", PreviewVersion);
    if (!sendSigned(authorization, "approve")) {
        finish(tr("无法签署会话授权消息。"));
        return;
    }
    connected();
}

void Session::receiveAuthorization(const QJsonObject &message)
{
    const auto signature = field(message, "signature", 1, MaxSignatureBytes);
    if (!Identity::verify(transcript_.hostKey, transcript_.bytes("approve"), signature)) {
        finish(tr("被控端授权签名无效。"), "close");
        return;
    }
    if (message.value("preview").toInt() == PreviewVersion) {
        socket_->setMaxAllowedIncomingFrameSize(PreviewMaxBytes);
        socket_->setMaxAllowedIncomingMessageSize(PreviewMaxBytes);
        if (!send(transcript_.message("preview_start"))) {
            finish(tr("无法请求桌面预览。"));
            return;
        }
        previewAvailable_ = true;
    }
    connected();
}

void Session::disconnectPeer()
{
    if (state_ != Idle)
        finish(tr("已结束会话。"), "close");
}

bool Session::sendSigned(QJsonObject message, const QByteArray &purpose)
{
    const auto signature = identity_.sign(transcript_.bytes(purpose));
    if (signature.isEmpty())
        return false;
    message.insert("signature", encode(signature));
    return send(message);
}

bool Session::send(const QJsonObject &message)
{
    // A single queued JPEG must not make the control heartbeat fail.
    const auto queueLimit = role_ == Host && previewInFlight_ ? PreviewMaxBytes + MaxMessageBytes : MaxMessageBytes;
    return socket_ && socket_->bytesToWrite() <= queueLimit &&
           socket_->sendTextMessage(writeMessage(message)) > 0;
}

void Session::transition(State state, const QString &status)
{
    state_ = state;
    status_ = status;
    emit changed();
}

void Session::connected()
{
    phaseTimer_.stop();
    refreshHeartbeat();
    heartbeat_.start();
    transition(Connected, tr("临时密码已验证，会话已连接。"));
}

void Session::refreshHeartbeat()
{
    heartbeatDeadline_.setRemainingTime(HeartbeatTimeoutMs, Qt::PreciseTimer);
    watchdog_.start(HeartbeatTimeoutMs);
}

void Session::finish(const QString &status, const QString &peerMessage)
{
    phaseTimer_.stop();
    if (role_ == Viewer) {
        discoveryTimer_.stop();
        discovery_.close();
        discoveryNonce_.clear();
        discoveryTargets_.clear();
        targetId_.clear();
        endpoint_.clear();
        clearPassword();
    }
    heartbeat_.stop();
    watchdog_.stop();
    const bool hadPreviewInFlight = previewInFlight_;
    previewInFlight_ = false;
    previewRequested_ = false;
    previewAvailable_ = false;
    if (auto *socket = socket_) {
        socket_ = nullptr;
        QObject::disconnect(socket, nullptr, this, nullptr);
        if (!hadPreviewInFlight && !peerMessage.isEmpty() && !transcript_.session.isEmpty() &&
            socket->state() == QAbstractSocket::ConnectedState && socket->bytesToWrite() <= MaxMessageBytes) {
            socket->sendTextMessage(writeMessage(transcript_.message(peerMessage)));
            connect(socket, &QWebSocket::disconnected, socket, &QObject::deleteLater);
            QTimer::singleShot(1000, socket, [socket] {
                socket->abort();
                socket->deleteLater();
            });
            socket->close();
        } else {
            socket->abort();
            socket->deleteLater();
        }
    }
    transcript_ = {};
    expectedHostId_.clear();
    clearPreviewFrame();
    if (listening() && (password_.isEmpty() || passwordDeadline_.hasExpired()) && !renewPassword()) {
        transition(Idle, status + u' ' + tr("无法生成新的临时密码。"));
        return;
    }
    transition(Idle, status);
}

} // namespace remote
