#include "Session.h"

#include "media/PreviewCodec.h"

#include <QDir>
#include <QFile>
#include <QNetworkInterface>
#include <QNetworkProxy>
#include <QSslConfiguration>
#include <QSslError>
#include <QUrl>
#include <QWebSocket>
#include <QWebSocketServer>

namespace remote {
namespace {

constexpr int InvitationMs = 300'000;
constexpr int HandshakeMs = 8'000;
constexpr int ApprovalMs = 60'000;
constexpr int HeartbeatMs = 500;
constexpr int HeartbeatTimeoutMs = 2'000;

} // namespace

Session::Session(Role role, const QString &directory, QObject *parent)
    : QObject(parent), role_(role),
      trustPath_(QDir(directory).filePath("peer.json")),
      lock_(QDir(directory).filePath("instance.lock"))
{
    const auto permissions = QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner;
    if (!QDir().mkpath(directory) || !QFile::setPermissions(directory, permissions) || !lock_.tryLock(0)) {
        status_ = tr("无法打开本地数据。请检查目录权限或关闭同一端的另一个实例。");
        return;
    }
    identity_ = Identity::load(QDir(directory).filePath("device-key.pem"));
    if (role_ == Host)
        tls_ = TlsIdentity::load(directory);
    if (identity_.publicKey.isEmpty() || !QSslSocket::supportsSsl() || !readPeer() ||
        (role_ == Host && (!isCurrent(tls_.certificate) || tls_.key.isNull()))) {
        status_ = tr("无法加载本地设备身份、信任记录或 TLS 配置。");
        return;
    }
    ready_ = true;
    status_ = role_ == Host ? tr("监听已关闭。") : tr("等待连接。");

    invitationTimer_.setSingleShot(true);
    invitationTimer_.setTimerType(Qt::PreciseTimer);
    connect(&invitationTimer_, &QTimer::timeout, this, [this] {
        clearInvitation();
        if (state_ == Waiting && !paired())
            finish(tr("邀请已过期。"), "denied");
        else if (state_ == Idle)
            transition(Idle, tr("邀请已过期，请生成新邀请。"));
        else
            emit changed();
    });
    phaseTimer_.setSingleShot(true);
    phaseTimer_.setTimerType(Qt::PreciseTimer);
    connect(&phaseTimer_, &QTimer::timeout, this, [this] {
        finish(state_ == Waiting ? tr("本地批准超时。") : tr("连接验证超时。"), "close");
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

QString Session::invitation() const
{
    return invitation_.token.isEmpty() || invitationDeadline_.hasExpired()
           ? QString{} : invitation_.text();
}

QString Session::localId() const
{
    return identity_.publicKey.isEmpty() ? QString{} : QString::fromLatin1(fingerprint(identity_.publicKey).toHex());
}

QString Session::peerId() const
{
    const auto &key = role_ == Host && state_ == Waiting ? transcript_.viewerKey : peerKey_;
    return key.isEmpty() ? QString{} : QString::fromLatin1(fingerprint(key).toHex());
}

bool Session::readPeer()
{
    QFile file(trustPath_);
    if (!file.exists())
        return true;
    if (!file.open(QIODevice::ReadOnly))
        return false;
    const auto message = readMessage(QString::fromUtf8(file.read(MaxMessageBytes + 1)));
    const auto key = field(message, "key", 1, MaxKeyBytes);
    const auto pin = field(message, "tls_pin", PinBytes, PinBytes);
    if (message.value("type") != "peer" || !Identity::validPublicKey(key) ||
        (role_ == Viewer && pin.isEmpty()))
        return false;
    peerKey_ = key;
    peerPin_ = pin;
    return true;
}

bool Session::savePeer(const QByteArray &key, const QByteArray &pin)
{
    const auto record = writeMessage({{"type", "peer"}, {"key", encode(key)}, {"tls_pin", encode(pin)}});
    if (!savePrivateFile(trustPath_, record.toUtf8()))
        return false;
    peerKey_ = key;
    peerPin_ = pin;
    return true;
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
    server_ = server;
    endpoint_ = QString("%1:%2").arg(address).arg(server_->serverPort());
    connect(server_, &QWebSocketServer::newConnection, this, &Session::acceptConnections);
    transition(Idle, tr("监听已开启。"));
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
    clearInvitation();
    finish(tr("监听已关闭。"), "close");
}

void Session::createInvitation()
{
    if (!listening() || paired() || state_ != Idle)
        return;
    auto token = randomBytes(TokenBytes);
    if (token.isEmpty()) {
        transition(Idle, tr("无法生成邀请。"));
        return;
    }
    invitation_ = {endpoint_, fingerprint(tls_.certificate.toDer()), fingerprint(identity_.publicKey), token};
    invitationDeadline_.setRemainingTime(InvitationMs, Qt::PreciseTimer);
    invitationTimer_.start(InvitationMs);
    transition(Idle, tr("邀请已生成，有效期 5 分钟。"));
}

void Session::clearInvitation()
{
    invitationTimer_.stop();
    invitation_ = {};
}

void Session::acceptConnections()
{
    while (server_ && server_->hasPendingConnections()) {
        auto *socket = server_->nextPendingConnection();
        if (socket_ || (!paired() && invitation().isEmpty())) {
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

void Session::connectTo(const QString &endpoint, const QString &invitationText)
{
    if (!ready_ || role_ != Viewer || state_ != Idle)
        return;
    const auto address = endpoint.trimmed();
    if (!isIpv4Endpoint(address)) {
        transition(Idle, tr("请输入被控端显示的 IPv4 地址和端口。"));
        return;
    }
    if (paired()) {
        transcript_.tlsPin = peerPin_;
        expectedHostId_ = fingerprint(peerKey_);
    } else {
        const auto invite = Invitation::parse(invitationText.trimmed());
        if (invite.endpoint != address) {
            transition(Idle, tr("请输入与地址匹配的有效邀请。"));
            return;
        }
        transcript_.tlsPin = invite.tlsPin;
        transcript_.token = invite.token;
        expectedHostId_ = invite.hostId;
    }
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
            finish(tr("被控端 TLS 证书与本地信任不匹配。"));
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
               ? tr("TLS 握手失败，请核对邀请或已保存的设备。")
               : tr("连接失败，请确认被控端正在监听。"));
    });
}

void Session::receive(const QString &text)
{
    if ((state_ == Verifying || state_ == Waiting) && phaseTimer_.remainingTime() <= 0) {
        finish(state_ == Waiting ? tr("本地批准超时。") : tr("连接验证超时。"), "close");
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
        receiveApproval(message);
    } else if (role_ == Viewer && state_ == Waiting && type == "denied") {
        finish(tr("被控端未批准连接。"));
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
    request.insert("token", encode(transcript_.token));
    if (transcript_.viewerNonce.isEmpty() || !sendSigned(request, "request")) {
        finish(tr("无法签署连接请求。"));
        return;
    }
    phaseTimer_.start(ApprovalMs + HandshakeMs);
    transition(Waiting, tr("等待被控端本地批准。"));
}

void Session::receiveRequest(const QJsonObject &message)
{
    transcript_.viewerNonce = field(message, "viewer_nonce", NonceBytes, NonceBytes);
    transcript_.viewerKey = field(message, "viewer_key", 1, MaxKeyBytes);
    transcript_.token = field(message, "token", TokenBytes, TokenBytes);
    const auto signature = field(message, "signature", 1, MaxSignatureBytes);
    const bool canRequest = paired() ? peerKey_ == transcript_.viewerKey
                            : !invitationDeadline_.hasExpired() && sameSecret(invitation_.token, transcript_.token);
    if (!canRequest || !message.value("token").isString() ||
        message.value("token").toString() != encode(transcript_.token) || transcript_.viewerNonce.isEmpty() ||
        !Identity::verify(transcript_.viewerKey, transcript_.bytes("request"), signature)) {
        finish(tr("主控身份或邀请验证失败。"), "denied");
        return;
    }
    phaseTimer_.start(ApprovalMs);
    transition(Waiting, tr("收到连接请求，请核对设备指纹后批准。"));
}

void Session::approve()
{
    if (role_ != Host || state_ != Waiting)
        return;
    if (phaseTimer_.remainingTime() <= 0 ||
        (!paired() && (invitationDeadline_.hasExpired() || !sameSecret(invitation_.token, transcript_.token)))) {
        finish(tr("批准窗口或邀请已过期。"), "denied");
        return;
    }
    if (!paired() && !savePeer(transcript_.viewerKey, {})) {
        finish(tr("无法保存主控设备信任。"), "denied");
        return;
    }
    clearInvitation();
    auto approval = transcript_.message("approve");
    if (previewEnabled_)
        approval.insert("preview", PreviewVersion);
    if (!sendSigned(approval, "approve")) {
        finish(tr("无法签署批准消息。"));
        return;
    }
    connected();
}

void Session::receiveApproval(const QJsonObject &message)
{
    const auto signature = field(message, "signature", 1, MaxSignatureBytes);
    if (!Identity::verify(transcript_.hostKey, transcript_.bytes("approve"), signature)) {
        finish(tr("被控端批准签名无效。"), "close");
        return;
    }
    if (!paired() && !savePeer(transcript_.hostKey, transcript_.tlsPin)) {
        finish(tr("无法保存被控设备信任。"), "close");
        return;
    }
    // Older peers omit the opt-in field and keep their pairing-only behavior.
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

void Session::deny()
{
    if (role_ == Host && state_ == Waiting)
        finish(tr("已拒绝连接请求。"), "denied");
}

void Session::disconnectPeer()
{
    if (state_ != Idle)
        finish(tr("已结束会话。"), "close");
}

void Session::forgetPeer()
{
    if (!paired())
        return;
    QFile trust(trustPath_);
    if (trust.exists() && !trust.remove()) {
        finish(tr("无法删除信任记录。"), "close");
        return;
    }
    peerKey_.clear();
    peerPin_.clear();
    clearInvitation();
    finish(tr("已撤销本地设备信任。"), "close");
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
    transition(Connected, tr("身份已验证，会话已获本地批准。"));
}

void Session::refreshHeartbeat()
{
    heartbeatDeadline_.setRemainingTime(HeartbeatTimeoutMs, Qt::PreciseTimer);
    watchdog_.start(HeartbeatTimeoutMs);
}

void Session::finish(const QString &status, const QString &peerMessage)
{
    phaseTimer_.stop();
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
    transition(Idle, status);
}

} // namespace remote
