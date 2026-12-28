#include "Session.h"

#include "media/MediaWakeup.h"
#include "media/PreviewCodec.h"
#include "rtc/VideoMetrics.h"
#include "rtc/VideoRoute.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QThreadPool>
#include <QFutureWatcher>
#include <QPromise>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkDatagram>
#include <QNetworkInterface>
#include <QNetworkProxy>
#include <QSslConfiguration>
#include <QSslError>
#include <QSysInfo>
#include <QThread>
#include <QUuid>
#include <QUrl>
#include <QWebSocket>
#include <QWebSocketServer>
#include <QtEndian>
#include <algorithm>
#include <limits>
#include <optional>
#include <utility>

namespace remote {
namespace {

constexpr int DiscoveryMs = 2'000;
constexpr int DiscoveryRetryMs = 300;
constexpr int HandshakeMs = 8'000;
constexpr int HeartbeatMs = 500;
constexpr int HeartbeatTimeoutMs = 2'000;
constexpr int RecoveryMs = 10'000;

QString deviceIdFromFingerprint(const QByteArray &digest)
{
    return QString::number(100'000'000 + qFromBigEndian<quint64>(digest.constData()) % 900'000'000);
}

// Bind the diagnostic to this exact discovery query, separately from any session signature.
QByteArray codeRejectionBytes(const QString &id, const QByteArray &nonce, const QByteArray &proof)
{
    return writeMessage({{"type", "code_rejected"}, {"device_id", id}, {"nonce", encode(nonce)},
                         {"proof", encode(proof)}}).toUtf8();
}

bool isSiteAddress(const QHostAddress &address)
{
    return address == QHostAddress::LocalHost ||
           (address.protocol() == QAbstractSocket::IPv4Protocol && address.isPrivateUse() &&
            (address.toIPv4Address() & 255) != 255);
}

QByteArray hostInfoBytes(const Transcript &transcript, const QJsonObject &info)
{
    return transcript.bytes("host-info/v1/" + QJsonDocument(info).toJson(QJsonDocument::Compact));
}

QByteArray qualityPurpose(const QString &type, int sequence, int index)
{
    return type.toLatin1() + '/' + QByteArray::number(sequence) + '/' + QByteArray::number(index);
}

} // namespace

Session::Session(Role role, const QString &directory, QObject *parent, int refreshHourMs)
    : QObject(parent), role_(role), performance_(role == Host, directory),
      lock_(QDir(directory).filePath("instance.lock")),
      listenPortPath_(QDir(directory).filePath("listen-port")),
      verificationPath_(QDir(directory).filePath("verification.json")), refreshHourMs_(refreshHourMs)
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
    if (!loadSiteDirectory(QDir(directory).filePath("site-directory.json"))) {
        status_ = tr("站点目录无效或设备登记冲突，请检查 site-directory.json 后重启。");
        return;
    }
    if (role_ == Host) {
        deviceId_ = deviceIdFromFingerprint(fingerprint(identity_.publicKey));
        if (!loadVerification() ||
            ((verification_.temporaryKey.isEmpty() || verification_.refreshAfterSession || refreshRemainingMs() == 0) &&
             !renewPassword())) {
            status_ = tr("无法读取或保存本机验证码设置。");
            return;
        }
    }
    ready_ = true;
    status_ = role_ == Host ? tr("远程协助已关闭。") : tr("等待连接。");
    if (role_ == Host && QFile::exists(listenPortPath_)) {
        QFile file(listenPortPath_);
        listenPort_ = file.open(QIODevice::ReadOnly) ? QString::fromLatin1(file.read(6)) : QString{};
        if (!parsePort(listenPort_)) {
            listenPort_.clear();
            status_ = tr("无法读取有效的监听端口，请重新输入。");
        }
    }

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
        if (refreshRemainingMs() == 0) {
            if (!renewPassword()) {
                transition(state(), tr("无法自动刷新临时验证码，请检查设置目录权限。"));
                return;
            }
            emit changed();
        }
        scheduleRefresh();
    });
    if (role_ == Host)
        scheduleRefresh();
    phaseTimer_.setSingleShot(true);
    phaseTimer_.setTimerType(Qt::PreciseTimer);
    connect(&phaseTimer_, &QTimer::timeout, this, [this] {
        if (!discoveryNonce_.isEmpty() && codeRejected_)
            finish(tr("验证码错误，请核对被控端当前启用的验证码后重试。"));
        else if (!discoveryNonce_.isEmpty())
            finish(tr("未找到可连接的设备，请检查 ID、验证码和局域网。"));
        else
            finish(tr("设备连接验证超时。"), "close");
    });
    heartbeat_.setInterval(HeartbeatMs);
    heartbeat_.setTimerType(Qt::PreciseTimer);
    connect(&heartbeat_, &QTimer::timeout, this, [this] {
        if (heartbeatDeadline_.hasExpired()) {
            finish(tr("连接心跳超时。"), "close");
            return;
        }
        auto message = transcript_.message("heartbeat");
        if (performance_.active())
            message.insert("performance_v1", performance_.heartbeat());
        if (role_ == Host && videoReady_ && videoKbps_ >= 0)
            message.insert("video_kbps", videoKbps_);
        if (role_ == Host && videoReady_ && !hostTiming_.isEmpty())
            message.insert("video_timing_v1", hostTiming_);
        if (!send(message))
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
    recoveryTimer_.setSingleShot(true);
    recoveryTimer_.setTimerType(Qt::PreciseTimer);
    connect(&recoveryTimer_, &QTimer::timeout, this, [this] {
        if (recoveringVideo())
            finish(tr("视频恢复超时，请重新连接。"), "close");
    });
    videoTimer_.setInterval(16);
    connect(&videoTimer_, &QTimer::timeout, this, &Session::pollVideo);
    statsTimer_.setInterval(1000);
    connect(&statsTimer_, &QTimer::timeout, this, &Session::sampleStats);
}

Session::~Session()
{
    stopInput("shutdown");
    stopAudio();
    emit stopCapture();
    previewFrame_ = {};
    if (socket_) {
        QObject::disconnect(socket_, nullptr, this, nullptr);
        socket_->abort();
    }
    performance_.finish("disconnected");
}

bool Session::loadSiteDirectory(const QString &path)
{
    const QFileInfo info(path);
    if (info.isSymLink())
        return false;
    if (!info.exists())
        return true;
    QFile file(path);
    if (!info.isFile() || !file.open(QIODevice::ReadOnly))
        return false;
    constexpr int maxBytes = 64 * 1024;
    const auto bytes = file.read(maxBytes + 1);
    if (bytes.size() > maxBytes || file.error() != QFileDevice::NoError)
        return false;
    const auto root = QJsonDocument::fromJson(bytes).object();
    const auto entries = root.value(role_ == Viewer ? "hosts" : "viewers").toArray();
    if (root.size() != 2 || root.value("version").toInt() != 1 || entries.isEmpty())
        return false;
    QHash<QString, SitePeer> peers;
    for (const auto &entry : entries) {
        const auto object = entry.toObject();
        const auto address = parseIpv4Address(object.value("address").toString());
        const auto hex = object.value("fingerprint").toString().toLatin1();
        const auto digest = QByteArray::fromHex(hex);
        if (!isSiteAddress(address) || digest.size() != PinBytes || digest.toHex() != hex.toLower())
            return false;
        const auto key = role_ == Viewer ? object.value("device_id").toString() : address.toString();
        if (object.size() != (role_ == Viewer ? 3 : 2) || peers.contains(key) ||
            (role_ == Viewer && key != deviceIdFromFingerprint(digest)))
            return false;
        peers.insert(key, SitePeer{address, digest});
    }
    sitePeers_.swap(peers);
    return true;
}

QString Session::temporaryPassword() const
{
    return verification_.temporaryKey.isEmpty() || refreshRemainingMs() == 0 ? QString{} : verification_.temporaryCode;
}

QString Session::localId() const
{
    return identity_.publicKey.isEmpty() ? QString{} : QString::fromLatin1(fingerprint(identity_.publicKey).toHex());
}

QString Session::peerId() const
{
    if (state() != Waiting && state() != Connected)
        return {};
    const auto &key = role_ == Host ? transcript_.viewerKey : transcript_.hostKey;
    return key.isEmpty() ? QString{} : QString::fromLatin1(fingerprint(key).toHex());
}

SessionSnapshot Session::snapshot() const
{
    SessionPhase phase = SessionPhase::Idle;
    switch (state()) {
    case Verifying: phase = SessionPhase::Verifying; break;
    case Waiting: phase = SessionPhase::Waiting; break;
    case Connected: phase = SessionPhase::Connected; break;
    case Idle: break;
    }
    return {role_ == Host ? SessionRole::Host : SessionRole::Viewer, phase, ready_, listening(),
            previewAvailable_, controlAllowed(), keyboardAllowed()};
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
            if (!parseIpv4Address(address).isNull() && (!siteMode() || isSiteAddress(ip)))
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

bool Session::startListening(const QString &address, const QString &portText)
{
    const auto port = parsePort(portText);
    if (!port) {
        if (ready_ && role_ == Host && !listening())
            transition(Idle, tr("监听端口须为 1–65535 的整数，不能带前导零。"));
        return false;
    }
    return startListening(address, port);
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
    const QHostAddress discoveryAddress = (siteMode() || listenAddress_.isLoopback())
                                              ? listenAddress_ : QHostAddress::AnyIPv4;
    if (!discovery_.bind(discoveryAddress, DiscoveryPort, QUdpSocket::DontShareAddress)) {
        server->close();
        server->deleteLater();
        transition(Idle, tr("无法开启设备发现（UDP %1）。%2").arg(DiscoveryPort).arg(discovery_.errorString()));
        return false;
    }
    const auto portText = QString::number(port);
    const bool portChanged = port != 0 && portText != listenPort_;
    if (portChanged && !savePrivateFile(listenPortPath_, portText.toLatin1())) {
        discovery_.close();
        server->close();
        server->deleteLater();
        transition(Idle, tr("无法保存监听端口，远程协助未开启。请检查设置目录权限。"));
        return false;
    }
    server_ = server;
    endpoint_ = QString("%1:%2").arg(address).arg(server_->serverPort());
    connect(server_, &QWebSocketServer::newConnection, this, &Session::acceptConnections);
    if (portChanged) {
        listenPort_ = portText;
        emit listenPortChanged();
    }
    transition(Idle, tr("已允许远程协助。"));
    return true;
}

void Session::stopListening()
{
    if (!server_)
        return;
    const auto started = QDeadlineTimer::current(Qt::PreciseTimer);
    auto *server = server_;
    server_ = nullptr;
    server->close();
    server->deleteLater();
    endpoint_.clear();
    discovery_.close();
    finish(tr("远程协助已关闭。"), "close", "assistance_off", started);
}

void Session::refreshPassword()
{
    if (!ready_ || role_ != Host || state() != Idle)
        return;
    if (!renewPassword()) {
        transition(Idle, tr("无法刷新临时验证码。"));
        return;
    }
    scheduleRefresh();
    transition(Idle, tr("已刷新临时验证码。"));
}

bool Session::setVerificationMode(VerificationMode mode)
{
    if (!ready_ || role_ != Host || state() != Idle || mode < RandomOnly || mode > EitherCode)
        return false;
    if (verification_.mode == mode)
        return true;
    if (mode != RandomOnly && !customPasswordSet()) {
        transition(Idle, tr("请先设置自定义验证码。"));
        return false;
    }
    auto settings = verification_;
    settings.mode = mode;
    if (!saveVerification(settings)) {
        transition(Idle, tr("无法保存验证方式。"));
        return false;
    }
    emit changed();
    return true;
}

bool Session::setRefreshPolicy(RefreshPolicy policy)
{
    if (!ready_ || role_ != Host || state() != Idle ||
        (policy != EachSessionEnd && policy != RefreshOff && policy != Hourly &&
         policy != Every12Hours && policy != Every24Hours))
        return false;
    if (verification_.policy == policy)
        return true;
    auto settings = verification_;
    settings.policy = policy;
    if (!saveVerification(settings)) {
        transition(Idle, tr("无法保存自动刷新设置。"));
        return false;
    }
    scheduleRefresh();
    emit changed();
    return true;
}

bool Session::setCustomPassword(const QString &code)
{
    if (!ready_ || role_ != Host || state() != Idle || !isCustomCode(code))
        return false;
    auto settings = verification_;
    settings.customKey = verificationKey(deviceId_, code);
    if (settings.customKey.isEmpty() || !saveVerification(settings)) {
        transition(Idle, tr("无法保存自定义验证码。"));
        return false;
    }
    transition(Idle, tr("已保存自定义验证码。"));
    return true;
}

bool Session::loadVerification()
{
    QFile file(verificationPath_);
    if (!file.exists())
        return true;
    if (!file.open(QIODevice::ReadOnly) || !file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner))
        return false;
    const auto object = QJsonDocument::fromJson(file.read(4096)).object();
    const auto mode = object.value("mode").toInt(-1);
    const auto policy = object.value("refresh_policy").toInt(-2);
    const auto code = object.value("temporary_code").toString();
    const auto generatedAt = object.value("generated_at_ms").toInteger();
    const auto customKey = field(object, "custom_key", PinBytes, PinBytes);
    if (!file.atEnd() || object.value("version").toInt() != 1 || mode < RandomOnly || mode > EitherCode ||
        (policy != EachSessionEnd && policy != RefreshOff && policy != Hourly &&
         policy != Every12Hours && policy != Every24Hours) || generatedAt <= 0 ||
        (customKey.isEmpty() && (mode != RandomOnly || !object.value("custom_key").toString().isEmpty())) ||
        field({{"code", code}}, "code", PasswordBytes, PasswordBytes).isEmpty())
        return false;
    auto temporaryKey = verificationKey(deviceId_, code);
    if (temporaryKey.isEmpty())
        return false;
    verification_ = {VerificationMode(mode), RefreshPolicy(policy), code, temporaryKey, customKey, generatedAt,
                     object.value("refresh_after_session").toBool()};
    return true;
}

bool Session::saveVerification(VerificationSettings settings)
{
    const QJsonObject object{{"version", 1}, {"mode", settings.mode}, {"refresh_policy", settings.policy},
                             {"temporary_code", settings.temporaryCode}, {"custom_key", encode(settings.customKey)},
                             {"generated_at_ms", settings.generatedAt}, {"refresh_after_session", settings.refreshAfterSession}};
    if (!savePrivateFile(verificationPath_, QJsonDocument(object).toJson(QJsonDocument::Compact)))
        return false;
    verification_ = std::move(settings);
    return true;
}

bool Session::renewPassword()
{
    auto settings = verification_;
    settings.temporaryCode = encode(randomBytes(PasswordBytes));
    settings.temporaryKey = verificationKey(deviceId_, settings.temporaryCode);
    settings.generatedAt = QDateTime::currentMSecsSinceEpoch();
    settings.refreshAfterSession = false;
    return !settings.temporaryKey.isEmpty() && saveVerification(settings);
}

qint64 Session::refreshRemainingMs() const
{
    if (verification_.policy <= RefreshOff)
        return -1;
    const auto interval = qint64(verification_.policy) * refreshHourMs_;
    const auto elapsed = QDateTime::currentMSecsSinceEpoch() - verification_.generatedAt;
    return interval - qBound(qint64(0), elapsed, interval);
}

void Session::scheduleRefresh()
{
    passwordTimer_.stop();
    const auto remaining = refreshRemainingMs();
    if (remaining >= 0)
        passwordTimer_.start(int(qBound(qint64(1), remaining, qint64(std::numeric_limits<int>::max()))));
}

QList<QByteArray> Session::activeVerificationKeys() const
{
    QList<QByteArray> keys;
    if (verification_.mode != CustomOnly && !verification_.temporaryKey.isEmpty() && refreshRemainingMs() != 0)
        keys.append(verification_.temporaryKey);
    if (verification_.mode != RandomOnly && !verification_.customKey.isEmpty())
        keys.append(verification_.customKey);
    return keys;
}

void Session::answerDiscovery()
{
    while (discovery_.hasPendingDatagrams()) {
        const auto datagram = discovery_.receiveDatagram(MaxDiscoveryBytes + 1);
        const auto source = datagram.senderAddress();
        const auto destination = datagram.destinationAddress();
        if (state() != Idle ||
            datagram.data().size() > MaxDiscoveryBytes || datagram.senderPort() <= 0 ||
            parseIpv4Address(source.toString()).isNull() || source.isLoopback() != listenAddress_.isLoopback())
            continue;
        if (siteMode()) {
            if (!sitePeers_.contains(source.toString()) || (!destination.isNull() && destination != listenAddress_))
                continue;
        } else if (!listenAddress_.isLoopback() && source != listenAddress_ &&
                   (listenPrefix_ < 0 || !source.isInSubnet(listenAddress_, listenPrefix_))) {
            continue;
        }
        if ((!destination.isNull() && destination != listenAddress_ && destination != listenBroadcast_) ||
            (source != listenAddress_ && datagram.interfaceIndex() && listenInterface_ &&
             datagram.interfaceIndex() != uint(listenInterface_)))
            continue;
        const auto query = readMessage(QString::fromUtf8(datagram.data()));
        const auto nonce = field(query, "nonce", NonceBytes, NonceBytes);
        const auto proof = field(query, "proof", PinBytes, PinBytes);
        if (query.value("type") != "discover" || query.value("device_id") != deviceId_ || nonce.isEmpty() || proof.isEmpty())
            continue;
        bool offered = false;
        for (const auto &key : activeVerificationKeys()) {
            if (!sameSecret(proof, discoveryProof(key, deviceId_, nonce)))
                continue;
            const auto pin = fingerprint(tls_.certificate.toDer());
            const auto hostId = fingerprint(identity_.publicKey);
            const auto reply = writeMessage({{"type", "offer"}, {"device_id", deviceId_}, {"nonce", encode(nonce)},
                                            {"endpoint", endpoint_}, {"tls_pin", encode(pin)}, {"host_id", encode(hostId)},
                                            {"proof", encode(discoveryProof(key, deviceId_, nonce, endpoint_, pin, hostId))}});
            discovery_.writeDatagram(reply.toUtf8(), source, quint16(datagram.senderPort()));
            offered = true;
            break;
        }
        // Bound signing work on unauthenticated UDP. Valid offers are never throttled.
        if (offered || !query.value("report_code_error").toBool() ||
            (lastCodeRejection_.isValid() && lastCodeRejection_.elapsed() < DiscoveryRetryMs))
            continue;
        lastCodeRejection_.start();
        const auto signature = identity_.sign(codeRejectionBytes(deviceId_, nonce, proof));
        if (signature.isEmpty())
            continue;
        const auto rejection = writeMessage({{"type", "code_rejected"}, {"device_id", deviceId_},
                                             {"nonce", encode(nonce)}, {"host_key", encode(identity_.publicKey)},
                                             {"signature", encode(signature)}});
        discovery_.writeDatagram(rejection.toUtf8(), source, quint16(datagram.senderPort()));
    }
}

void Session::acceptConnections()
{
    while (server_ && server_->hasPendingConnections()) {
        auto *socket = server_->nextPendingConnection();
        if (socket_ || activeVerificationKeys().isEmpty() ||
            (siteMode() && !sitePeers_.contains(socket->peerAddress().toString()))) {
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
        if (previewEnabled_ && usesVideo()) {
            message.insert("codec_version", CodecVersion);
            // Protocol support only. Actual capabilities are bound to the signed request and approval.
            message.insert("h264_high51", true);
            if (videoFactory_.nativeOffer)
                message.insert("native_video_version", 3);
            if (videoFactory_.canRecover()) {
                message.insert("video_recovery", 1);
                message.insert("hevc_tiers_version", 1);
                message.insert("quality_tiers_version", 4);
                if (videoFactory_.softwareQuality)
                    message.insert("software_tiers_version", 5);
            }
            if (videoFactory_.h264Fallback)
                message.insert("h264_fallback_version", 2);
        }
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
    connectTo(ConnectionRequest{deviceId.toStdString(), password.toStdString()});
}

void Session::connectTo(const ConnectionRequest &request)
{
    if (!ready_ || role_ != Viewer || state() != Idle)
        return;
    const auto id = QString::fromStdString(request.deviceId).trimmed();
    if (siteMode() && !sitePeers_.contains(id)) {
        transition(Idle, tr("站点目录未登记此设备 ID。"));
        return;
    }
    const auto secret = verificationKey(id, QString::fromStdString(request.verificationCode).trimmed());
    if (secret.isEmpty()) {
        transition(Idle, tr("请输入被控端的 9 位设备 ID 和有效验证码。"));
        return;
    }
    const auto nonce = randomBytes(NonceBytes);
    if (nonce.isEmpty() || !discovery_.bind(QHostAddress::AnyIPv4, 0, QUdpSocket::DontShareAddress)) {
        transition(Idle, tr("无法启动局域网设备发现。"));
        return;
    }
    if (siteMode()) {
        discoveryTargets_ = {sitePeers_.value(id).address};
    } else {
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
    }
    targetId_ = id;
    viewerVerificationKey_ = secret;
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
                                     {"report_code_error", true},
                                     {"proof", encode(discoveryProof(viewerVerificationKey_, targetId_, discoveryNonce_))}}).toUtf8();
    for (const auto &target : discoveryTargets_)
        discovery_.writeDatagram(query, target, DiscoveryPort);
}

void Session::receiveDiscovery()
{
    while (!discoveryNonce_.isEmpty() && phaseTimer_.remainingTime() > 0 && discovery_.hasPendingDatagrams()) {
        const auto datagram = discovery_.receiveDatagram(MaxDiscoveryBytes + 1);
        if (datagram.data().size() > MaxDiscoveryBytes || datagram.senderPort() != DiscoveryPort ||
            (siteMode() && datagram.senderAddress() != sitePeers_.value(targetId_).address))
            continue;
        const auto offer = readMessage(QString::fromUtf8(datagram.data()));
        if (offer.value("device_id") != targetId_ || field(offer, "nonce", NonceBytes, NonceBytes) != discoveryNonce_)
            continue;
        if (offer.value("type") == "code_rejected") {
            if (codeRejected_)
                continue;
            const auto key = field(offer, "host_key", 1, MaxKeyBytes);
            const auto signature = field(offer, "signature", 1, MaxSignatureBytes);
            const auto digest = fingerprint(key);
            if (key.isEmpty() || signature.isEmpty() || digest.size() != PinBytes ||
                deviceIdFromFingerprint(digest) != targetId_ ||
                (siteMode() && digest != sitePeers_.value(targetId_).fingerprint))
                continue;
            const auto proof = discoveryProof(viewerVerificationKey_, targetId_, discoveryNonce_);
            // A valid offer must still take precedence over a diagnostic from another peer.
            codeRejected_ = Identity::verify(key, codeRejectionBytes(targetId_, discoveryNonce_, proof), signature);
            continue;
        }
        const auto address = offer.value("endpoint").toString();
        const auto pin = field(offer, "tls_pin", PinBytes, PinBytes);
        const auto hostId = field(offer, "host_id", PinBytes, PinBytes);
        if (offer.value("type") != "offer" ||
            !isIpv4Endpoint(address) || address.section(u':', 0, 0) != datagram.senderAddress().toString() ||
            pin.isEmpty() || hostId.isEmpty() ||
            !sameSecret(field(offer, "proof", PinBytes, PinBytes),
                        discoveryProof(viewerVerificationKey_, targetId_, discoveryNonce_, address, pin, hostId)))
            continue;
        if (siteMode() && hostId != sitePeers_.value(targetId_).fingerprint) {
            finish(tr("被控设备指纹与站点目录冲突。"));
            return;
        }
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
               ? tr("TLS 握手失败，请重新核对被控端设备 ID 和验证码。")
               : tr("连接失败，请确认被控端正在监听。"));
    });
}

void Session::receive(const QString &text)
{
    if ((state() == Verifying || state() == Waiting) && phaseTimer_.remainingTime() <= 0) {
        finish(tr("设备连接验证超时。"), "close");
        return;
    }
    const auto message = readMessage(text, video_ || recoveringVideo() ? MaxVideoMessageBytes : MaxMessageBytes);
    const auto type = message.value("type").toString();
    if (state() == Verifying && videoProbe_ && type != "close") {
        finish(tr("收到重复或提前的连接验证消息。"), "close");
        return;
    }
    if (role_ == Viewer && state() == Verifying && type == "hello") {
        receiveHello(message);
        return;
    }
    if (!transcript_.matches(message)) {
        finish(tr("收到无效的会话消息。"));
        return;
    }
    if (type == "close") {
        finish(tr("对端已结束会话。"));
    } else if (role_ == Host && state() == Verifying && type == "request") {
        receiveRequest(message);
    } else if (role_ == Viewer && state() == Waiting && type == "approve") {
        receiveAuthorization(message);
    } else if (role_ == Viewer && state() == Waiting && type == "denied") {
        finish(tr("被控端拒绝连接，请检查验证码后重试。"));
    } else if (role_ == Viewer && state() == Waiting && requestedDecoders_ && type == "codec_mismatch") {
        finish(tr("两端没有共同可用的视频编解码器。"));
    } else if (state() == Connected && type == "heartbeat" && !heartbeatDeadline_.hasExpired()) {
        refreshHeartbeat();
        if (usesVideo())
            performance_.receive(message.value("performance_v1").toObject(), videoReady_ && !recoveringVideo());
        if (role_ == Viewer && videoReady_) {
            videoKbps_ = message.value("video_kbps").toInt(-1);
            hostTiming_ = message.value("video_timing_v1").toObject();
        }
    } else if (state() == Connected && type.startsWith("video_recover_") && !heartbeatDeadline_.hasExpired()) {
        if (!receiveRecovery(message))
            failRecovery();
    } else if (videoReady_ && state() == Connected && !heartbeatDeadline_.hasExpired() &&
               type == (role_ == Host ? "video_quality" : "video_quality_ack")) {
        if (!receiveQuality(message))
            finish(tr("画质协商失败。"), "close");
    } else if (role_ == Viewer && state() == Connected && videoProfile_.input && controlAllowed() &&
               type == "input_revoked" && !heartbeatDeadline_.hasExpired()) {
        const auto signature = field(message, "signature", 1, MaxSignatureBytes);
        if (!Identity::verify(transcript_.hostKey, transcript_.bytes("input_revoked"), signature)) {
            finish(tr("撤销控制权限的签名无效。"), "close");
            return;
        }
        stopInput("control_revoked");
        emit changed();
    } else if ((video_ || recovery_.phase == Recovery::Pausing) && state() == Connected &&
               !heartbeatDeadline_.hasExpired() &&
               type == (role_ == Viewer ? "offer" : "answer")) {
        if (!receiveVideoDescription(message))
            finish(tr("视频协商消息无效。"), "close");
    } else if (!usesVideo() && role_ == Host && state() == Connected && previewEnabled_ && !heartbeatDeadline_.hasExpired() &&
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
    if (!socket_ || !previewRequested() || heartbeatDeadline_.hasExpired() ||
        recovery_.phase == Recovery::Pausing)
        return false;
    return usesVideo() ? videoReady_ : (!previewInFlight_ && socket_->bytesToWrite() == 0);
}

bool Session::canTakeCapture()
{
    if (!canSendPreview())
        return false;
    waitingForEncoder_ = video_ && !video_->canSubmit();
    return !waitingForEncoder_;
}

void Session::sendPreview(const QByteArray &jpeg)
{
    if (usesVideo() || !canSendPreview() || jpeg.isEmpty() || jpeg.size() > PreviewMaxBytes)
        return;
    previewInFlight_ = true;
    if (socket_->sendBinaryMessage(jpeg) != jpeg.size())
        finish(tr("无法发送桌面预览。"));
}

void Session::receivePreview(const QByteArray &jpeg)
{
    if (usesVideo() || role_ != Viewer || state() != Connected || !previewAvailable_ || heartbeatDeadline_.hasExpired()) {
        finish(tr("收到与当前会话状态不符的画面。"));
        return;
    }
    QElapsedTimer decode;
    decode.start();
    const auto image = decodePreview(jpeg);
    jpegDecodeNs_ += decode.nsecsElapsed();
    if (image.isNull() || !send(transcript_.message("preview_ack"))) {
        finish(tr("无法接收桌面预览。"));
        return;
    }
    ++receivedFrames_;
    jpegBytes_ += jpeg.size();
    previewFrame_ = {image, {}};
    previewFrameTimer_.start();
    emit previewFrameChanged();
}

void Session::setCaptureMethod(const QString &method)
{
    if (role_ == Host && state() == Idle && !listening())
        captureMethod_ = method;
}

SessionDetails Session::details() const
{
    if (role_ != Viewer || state() != Connected || !socket_)
        return {};
    auto current = hostDetails_;
    current.available = true;
    current.viewerAddress = socket_->localAddress().toString().toStdString();
    current.hostAddress = socket_->peerAddress().toString().toStdString();
    current.loopback = socket_->peerAddress().isLoopback();
    current.viewerVersion = QCoreApplication::applicationVersion().toStdString();
    current.viewerSystem = QSysInfo::prettyProductName().toStdString();
    current.rtc = previewAvailable_ && usesVideo();
    current.videoReady = videoReady_ && !recoveringVideo();
    current.qualitySupported &= !recoveringVideo() && qualityEnabled();
    current.qualityIndex = qualityState_.currentTier();
    current.qualityPending = qualityState_.pendingTier() >= 0;
    current.qualityRejected = qualityState_.rejected();
    current.audio = videoProfile_.audio;
    if (videoReady_) {
        current.videoCodec = videoProfile_.codec == VideoCodec::Vp8Libvpx ? "VP8"
                           : isHevc(videoProfile_.codec) ? "H.265" : "H.264";
        current.hardwareVideo = isHardwareH264(videoProfile_.codec) || isHevc(videoProfile_.codec);
        current.openH264Encoder = softwareEncoder(videoProfile_.codec);
        current.ffmpegDecoder = softwareDecoder(videoProfile_.codec);
        current.baseQualityTiers = baseQualityTiers();
        current.extraQualityTiers = current.qualitySupported ? extraQualityTiers() : 0;
        current.gameSupported = current.extraQualityTiers & (1 << GameTier);
    }
    return current;
}

void Session::traceVideo(const char *event, QJsonObject fields) const
{
    static const auto runId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    fields.insert("event", event);
    fields.insert("run_id", runId);
    fields.insert("session_id", encode(transcript_.session));
    fields.insert("attempt_id", encode(transcript_.attempt));
    fields.insert("role", role_ == Host ? "host" : "viewer");
    fields.insert("monotonic_us", QDeadlineTimer::current(Qt::PreciseTimer).deadlineNSecs() / 1000);
    fields.insert("quality_index", qualityState_.currentTier());
    fields.insert("media_round", recovery_.round);
    qInfo("video_trace=%s", QJsonDocument(fields).toJson(QJsonDocument::Compact).constData());
}

bool Session::startPerformance(int seconds, bool game)
{
    if (role_ != Viewer || !performanceSupported_ || state() != Connected || !videoReady_ ||
        recoveringVideo() || !socket_ || heartbeatDeadline_.hasExpired())
        return false;
    const auto peer = socket_->peerAddress();
    return performance_.start(seconds, game, encode(transcript_.session), encode(transcript_.attempt),
                              peer.isLoopback() || QNetworkInterface::allAddresses().contains(peer));
}

void Session::tracePresentation(double fps, double swapMs, bool gpuTexture, bool dxgi)
{
    if (role_ != Viewer || !videoReady_ || !liveStats_.hasValues())
        return;
    performance_.presentation(fps, swapMs, gpuTexture, dxgi);
    if (!videoTrace_)
        return;
    auto fields = viewerFields();
    if (fps >= 0)
        fields.insert(dxgi ? "dxgi_present_fps" : "qt_fps", fps);
    if (swapMs >= 0)
        fields.insert(dxgi ? "dxgi_present_ms" : "swap_ms", swapMs);
    fields.insert("gpu_texture", gpuTexture);
    traceVideo("video_sample", fields);
}

QJsonObject Session::viewerFields() const
{
    // Keep addresses, device identifiers and other session metadata out of diagnostics.
    const auto size = previewFrame_.size();
    QJsonObject fields{{"width", size.width()}, {"height", size.height()}};
    const auto add = [&](const char *name, const std::optional<double> &value) {
        if (value)
            fields.insert(name, *value);
    };
    add("receive_fps", liveStats_.fps);
    add("frame_ms", liveStats_.frameMs);
    add("rtt_ms", liveStats_.rttMs);
    add("loss_percent", liveStats_.lossPercent);
    add("video_mbps", liveStats_.videoMbps);
    add("jitter_buffer_ms", liveStats_.jitterBufferMs);
    add("decode_ms", liveStats_.decodeMs);
    add("sink_wait_ms", liveStats_.sinkWaitMs);
    if (liveStats_.sinkReplaced)
        fields.insert("sink_replaced", double(*liveStats_.sinkReplaced));
    if (liveStats_.route == SessionRoute::DirectUdp)
        fields.insert("route", "direct_udp");
    else if (liveStats_.route == SessionRoute::Relay)
        fields.insert("route", "relay");
    return fields;
}

void Session::traceFirstSwap(qint64 clickToFirstSwapMs, bool gpuTexture, bool dxgi) const
{
    if (!videoTrace_ || role_ != Viewer || !videoReady_ || authorizationMonotonicUs_ < 0 ||
        clickToFirstSwapMs < 0)
        return;
    const auto now = QDeadlineTimer::current(Qt::PreciseTimer).deadlineNSecs() / 1000;
    if (now < authorizationMonotonicUs_)
        return;
    if (dxgi) {
        traceVideo("video_first_present", {
            {"authorization_to_first_present_ms", (now - authorizationMonotonicUs_) / 1000.0},
            {"click_to_first_present_ms", clickToFirstSwapMs},
            {"gpu_texture", gpuTexture}
        });
        return;
    }
    traceVideo("video_first_swap", {
        {"authorization_to_first_swap_ms", (now - authorizationMonotonicUs_) / 1000.0},
        {"click_to_first_swap_ms", clickToFirstSwapMs},
        {"gpu_texture", gpuTexture}
    });
}

void Session::sampleStats()
{
    if (state() != Connected || !socket_ || heartbeatDeadline_.hasExpired())
        return;
    const auto elapsed = statsClock_.restart();
    if (elapsed <= 0)
        return;
    SessionStats metrics;
    if (videoReady_) {
        const auto sample = video_->sampleStats();
        if (sample)
            metrics = videoMetrics(previousStats_, *sample);
        previousStats_ = sample.value_or(RemoteVideoStats{});
        if (role_ == Host) {
            const auto rate = metrics.videoMbps.value_or(-1);
            videoKbps_ = rate >= 0 && rate <= 1000 ? qRound(rate * 1000) : -1;
            hostTiming_ = {};
            const auto add = [this](const char *key, const StageTime &stage) {
                if (stage.samples)
                    hostTiming_.insert(key, qRound(double(stage.totalUs) / stage.samples));
            };
            add("acquire_us", captureStats_.acquire);
            add("readback_us", captureStats_.readback);
            add("queue_us", captureStats_.queue);
            add("submit_us", captureStats_.submit);
            if (captureStats_.queue.samples)
                hostTiming_.insert("replaced", captureStats_.replaced);
            const auto captureFps = 1000.0 * captureStats_.submit.samples / elapsed;
            captureStats_ = {};
            if (metrics.encoderWaitMs)
                hostTiming_.insert("encoder_wait_us", qRound64(*metrics.encoderWaitMs * 1000));
            if (metrics.encodeMs)
                hostTiming_.insert("encode_us", qRound(*metrics.encodeMs * 1000));
            if (metrics.sendDelayMs)
                hostTiming_.insert("send_delay_us", qRound(*metrics.sendDelayMs * 1000));
            if (performance_.active()) {
                auto fields = hostTiming_;
                fields.insert("capture_fps", captureFps);
                performance_.sample(fields, videoProfile_, recovery_.plan.path(videoProfile_.codec, true),
                                    qualityState_.currentTier(), recovery_.round);
            }
            if (videoTrace_)
                traceVideo("video_sample", hostTiming_);
            return;
        }
        const auto read = [&](const char *key, std::optional<double> &target) {
            const auto us = hostTiming_.value(key).toInt(-1);
            if (us >= 0 && us <= HeartbeatTimeoutMs * 1000)
                target = us / 1000.0;
        };
        read("acquire_us", metrics.acquireMs);
        read("readback_us", metrics.readbackMs);
        read("queue_us", metrics.captureQueueMs);
        read("submit_us", metrics.submitMs);
        read("encoder_wait_us", metrics.encoderWaitMs);
        read("encode_us", metrics.encodeMs);
        read("send_delay_us", metrics.sendDelayMs);
        const auto replaced = hostTiming_.value("replaced").toInt(-1);
        if (replaced >= 0 && replaced <= 10000)
            metrics.captureReplaced = std::uint64_t(replaced);
        if (videoKbps_ >= 0 && videoKbps_ <= 1'000'000)
            metrics.videoMbps = videoKbps_ / 1000.0;
    } else {
        if (pongMs_ >= 0)
            metrics.rttMs = std::exchange(pongMs_, -1);
        if (previewAvailable_) {
            metrics.downMbps = 0.008 * jpegBytes_ / elapsed;
            if (receivedFrames_)
                metrics.frameMs = jpegDecodeNs_ / 1e6 / receivedFrames_;
            jpegBytes_ = jpegDecodeNs_ = 0;
        }
        socket_->ping("stats");
    }
    if (previewAvailable_)
        metrics.fps = 1000.0 * std::exchange(receivedFrames_, 0) / elapsed;
    liveStats_ = metrics;
    if (performance_.active() && videoReady_)
        performance_.sample(viewerFields(), videoProfile_, recovery_.plan.path(videoProfile_.codec, false),
                            qualityState_.currentTier(), recovery_.round);
    emit statsChanged();
}

void Session::setVideoFactory(VideoPeer::Factory factory, ViewerVideo policy)
{
    if (state() == Idle && !listening()) {
        videoFactory_ = factory;
        viewerVideo_ = policy;
    }
}

bool Session::setInputReceiver(InputReceiver receiver)
{
    if (role_ != Host || !ready_ || !usesVideo() || state() != Idle || listening() || desktopMouse_)
        return false;
    inputReceiver_ = std::move(receiver);
    return true;
}

bool Session::setDesktopInput(DesktopMouse::Send mouse, DesktopKeyboard::Send keyboard)
{
    if (!mouse || !keyboard || role_ != Host || !ready_ || !usesVideo() || state() != Idle || listening() ||
        controlAllowed() || desktopMouse_ || inputReceiver_)
        return false;
    desktopMouse_.emplace(std::move(mouse));
    desktopKeyboard_.emplace(std::move(keyboard));
    return true;
}

void Session::grantControl(bool keyboard)
{
    grantControl(ControlGrant{true, keyboard});
}

void Session::grantControl(const ControlGrant &grant)
{
    if (!grant.mouse || !ready_ || !controlSupported() || controlAllowed() || state() != Idle || listening())
        return;
    if (desktopInput() && (desktopMouse_->hasHeldButtons() || desktopKeyboard_->hasHeldKeys())) {
        transition(Idle, tr("上次未能释放键鼠，请检查本机按键状态并重启被控端。"));
        return;
    }
    inputAuthorization_.grantLocal(grant.keyboard);
    videoProfile_.keyboard = grant.keyboard;
    inputReleaseReport_.clear();
    emit changed();
}

void Session::setControlAllowed(bool allowed)
{
    if (role_ != Host || allowed == controlAllowed())
        return;
    if (allowed) {
        grantControl(false);
        return;
    }
    inputAuthorization_.revokeLocal();
    const bool notifyPeer = videoProfile_.input && state() == Connected;
    if (!stopInput("control_revoked")) {
        finish(tr("键鼠释放失败，请在本机检查按键状态。"), "close");
        return;
    }
    if (notifyPeer && !sendSigned(transcript_.message("input_revoked"), "input_revoked")) {
        finish(tr("无法通知对端撤销控制权限，已结束会话。"), "close");
        return;
    }
    emit changed();
}

bool Session::sendInput(const InputEvent &event)
{
    if (role_ != Viewer || recoveringVideo() || state() != Connected || !controlAllowed() || !videoProfile_.input || !videoReady_ ||
        !video_ || heartbeatDeadline_.hasExpired())
        return false;
    if (event.isKey() && (!keyboardAllowed() || !DesktopKeyboard::supported(event.value)))
        return false;
    if (event.relative && !hostDetails_.relativeMouse)
        return false;
    const auto packet = inputStream_.encode(mediaTranscript(), event);
    if (packet.bytes.isEmpty())
        return false;
    if (video_->sendInput(packet))
        return true;
    if (!packet.motion)
        finish(tr("控制通道发送失败。"), "close");
    return false;
}

bool Session::stopInput(const char *trigger, QDeadlineTimer started)
{
    return releaseInput(trigger, started, true);
}

bool Session::releaseInput(const char *trigger, QDeadlineTimer started, bool revoke)
{
    const bool release = controlAllowed() && videoProfile_.input && videoReady_ && (!revoke || !recoveringVideo());
    if (revoke)
        inputAuthorization_.revokeSession();
    inputStream_ = {};
    if (!release || role_ != Host || (!desktopInput() && !inputReceiver_))
        return true;
    if (heartbeatDeadline_ <= started) {
        trigger = "heartbeat_expired";
        started = heartbeatDeadline_;
    }
    bool released = true;
    const bool held = desktopInput() && (desktopMouse_->hasHeldButtons() || desktopKeyboard_->hasHeldKeys());
    if (desktopInput()) {
        const bool buttonsReleased = desktopMouse_->release();
        released = desktopKeyboard_->release() && buttonsReleased;
    } else {
        const auto receiver = inputReceiver_;
        receiver({InputEvent::ReleaseAll});
    }
    const auto finished = QDeadlineTimer::current(Qt::PreciseTimer).deadlineNSecs();
    static const auto runId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    QJsonObject report{{"event", "input_release"}, {"role", "host"}, {"run_id", runId},
                       {"session_id", encode(transcript_.session)}, {"attempt_id", encode(transcript_.attempt)},
                       {"trigger", trigger}, {"monotonic_us", finished / 1000},
                       {"release_us", (finished - started.deadlineNSecs() + 999) / 1000},
                       {"target", desktopInput() ? "desktop" : "test_picture"}};
    if (desktopInput()) {
        report.insert("had_held_input", held);
        report.insert("release_succeeded", released);
    }
    inputReleaseReport_ = QString::fromUtf8(QJsonDocument(report).toJson(QJsonDocument::Indented));
    return released;
}

void Session::setAudioDriver(AudioDriver driver)
{
    if (state() != Idle || listening())
        return;
    audioDriver_ = std::move(driver);
    shareSystemAudio_ = false;
    emit changed();
}

void Session::setShareSystemAudio(bool enabled)
{
    if (role_ != Host || !ready_ || !audioSupported() || state() != Idle || listening())
        return;
    shareSystemAudio_ = enabled;
    emit changed();
}

void Session::startAudio()
{
    audioThread_.reset(QThread::create([this, address = socket_->peerAddress()] {
        audioError_ = audioDriver_(*video_, address, [this] {
            return QDeadlineTimer::current(Qt::PreciseTimer).deadline() < audioDeadline_.load();
        });
    }));
    audioThread_->start();
}

void Session::stopAudio()
{
    audioDeadline_ = 0;
    if (audioThread_) {
        audioThread_->wait();
        audioThread_.reset();
    }
}

bool Session::recoveringVideo() const
{
    return recovery_.phase >= Recovery::Pausing && recovery_.phase < Recovery::Complete;
}

const Transcript &Session::mediaTranscript() const
{
    return recovery_.round ? recovery_.media : transcript_;
}

void Session::failRecovery()
{
    if (state() == Connected)
        finish(tr("视频恢复失败或没有可用的编解码器，请重新连接。"), "close");
}

void Session::codecFailure()
{
    if (recovery_.phase == Recovery::Disabled || recovery_.phase == Recovery::Complete) {
        finish(tr("视频编解码失败，请重新连接。"), "close");
        return;
    }
    if (!pauseVideo(true))
        failRecovery();
}

bool Session::sendRecovery(const QString &type, QJsonObject fields)
{
    if (heartbeatDeadline_.hasExpired() || recovery_.deadline.hasExpired())
        return false;
    auto message = transcript_.message("video_recover_" + type);
    message.insert("round", recovery_.round);
    message.insert("profile", QString::fromLatin1(videoProfile_.name()));
    message.insert("fields", fields);
    return sendSigned(message, "video-recovery/v1/" + writeMessage(message).toUtf8());
}

bool Session::pauseVideo(bool localFailure)
{
    auto &r = recovery_;
    if (r.phase != Recovery::Armed && r.phase != Recovery::Restarting && r.phase != Recovery::AwaitResume)
        return false;
    if (r.phase == Recovery::Armed) {
        r.deadline.setRemainingTime(RecoveryMs, Qt::PreciseTimer);
        recoveryTimer_.start(RecoveryMs);
    }
    if (r.deadline.hasExpired() || heartbeatDeadline_.hasExpired())
        return false;
    const bool firstPause = r.phase == Recovery::Armed;
    const auto path = r.plan.path(videoProfile_.codec, role_ == Host, videoProfile_.softwareLevel);
    if (localFailure) {
        if (std::find(r.excluded.begin(), r.excluded.end(), path) != r.excluded.end())
            return false;
        r.excluded.push_back(path);
    }
    if (videoTrace_)
        traceVideo("video_pause", {{"local_failure", localFailure}, {"profile", QString::fromLatin1(videoProfile_.name())},
                                   {"path_kind", int(path.kind)}});
    r.phase = Recovery::Pausing;
    // Keep the signed session grant intact. Revocation during this pause is permanent.
    if (firstPause && !releaseInput("video_recovery", QDeadlineTimer::current(Qt::PreciseTimer), false)) {
        inputAuthorization_.revokeLocal();
        finish(tr("键鼠释放失败，请在本机检查按键状态。"), "close");
        return false;
    }
    if (state() != Connected)
        return false;
    if (!sendRecovery("pause", {{"failed", localFailure}}))
        return false;
    videoTimer_.stop();
    statsTimer_.stop();
    previewRequested_ = false;
    emit stopCapture();
    clearPreviewFrame();
    stopAudio();
    transition(Connected, tr("正在恢复视频，已暂停键鼠控制。"));
    return state() == Connected;
}

void Session::probeVideo(std::function<void(NativePlan)> complete)
{
    const bool initial = !recoveringVideo();
    const bool routed = recovery_.phase != Recovery::Disabled;
    auto *watcher = new QFutureWatcher<NativePlan>(this);
    videoProbe_ = watcher;
    QElapsedTimer elapsed;
    elapsed.start();
    connect(watcher, &QFutureWatcher<NativePlan>::finished, this,
            [this, watcher, elapsed, initial, complete = std::move(complete)] {
        watcher->deleteLater();
        // A canceled driver call may finish after another socket has connected.
        if (videoProbe_ != watcher)
            return;
        videoProbe_ = nullptr;
        if (initial && (state() != Verifying || phaseTimer_.remainingTime() <= 0)) {
            finish(tr("设备连接验证超时。"), "close");
            return;
        }
        auto plan = watcher->result();
        // Apply the same wire version to cached probes and every recovery round.
        plan.offer.setQualityVersion(recovery_.qualityV4, recovery_.extendedHevc, recovery_.qualityV5);
        if (videoTrace_)
            traceVideo("video_probe", {{"elapsed_ms", elapsed.elapsed()}, {"cache_hits", plan.cacheHits},
                                       {"initial", initial}, {"available", plan.offer.valid()}});
        complete(plan);
    });
    QPromise<NativePlan> promise;
    watcher->setFuture(promise.future());
    // Only value copies go to the worker. Keys, sockets and session state stay on the Qt thread.
    QThreadPool::globalInstance()->start([probe = videoFactory_.probe, offer = videoFactory_.nativeOffer,
                                          initial, routed, sending = role_ == Host, excluded = recovery_.excluded,
                                          promise = std::move(promise)]() mutable {
        promise.start();
        if (!promise.isCanceled()) {
            NativePlan plan;
            if (routed)
                plan = probe(sending, excluded, initial);
            else
                plan.offer = offer(sending);
            promise.addResult(plan);
        }
        promise.finish();
    });
}

void Session::probeRecovery()
{
    auto &r = recovery_;
    // Both peers have stopped polling before either closes its RTC channels.
    r.phase = Recovery::Probing;
    resetMedia();
    if (state() != Connected)
        return;
    r.remote = {};
    r.plan = {};
    ++r.round;
    r.media = transcript_;
    r.media.attempt = fingerprint(transcript_.bytes("video-round/v1/" + QByteArray::number(r.round))).left(IdBytes);

    probeVideo([this](NativePlan plan) {
        recovery_.plan = plan;
        if (!recovery_.plan.offer.valid() || recovery_.deadline.hasExpired() || heartbeatDeadline_.hasExpired()) {
            failRecovery();
            return;
        }
        if (role_ == Viewer) {
            recovery_.phase = Recovery::AwaitSelection;
            if (!sendRecovery("decoders", {{"offer", nativeOfferFields(recovery_.plan.offer)}}))
                failRecovery();
        } else {
            selectRecovery();
        }
    });
}

void Session::selectRecovery()
{
    auto &r = recovery_;
    if (!r.remote.valid() || !r.plan.offer.valid())
        return;
    const auto codec = selectNativeCodec(r.plan.offer, r.remote);
    if (codec == VideoCodec::None ||
        !sendRecovery("select", {{"encoders", nativeOfferFields(r.plan.offer)},
                                 {"decoders", nativeOfferFields(r.remote)}, {"codec", int(codec)}})) {
        failRecovery();
        return;
    }
    videoProfile_.codec = codec;
    videoProfile_.softwareLevel = softwareRouteLevel(codec, r.plan.offer, r.remote);
    r.phase = Recovery::Restarting;
    startVideo();
}

bool Session::receiveRecovery(QJsonObject message)
{
    auto &r = recovery_;
    const auto signature = field(message, "signature", 1, MaxSignatureBytes);
    message.remove("signature");
    const auto type = message.value("type").toString();
    const auto fields = message.value("fields").toObject();
    const auto &key = role_ == Host ? transcript_.viewerKey : transcript_.hostKey;
    if (r.phase == Recovery::Disabled || r.phase == Recovery::Complete ||
        (recoveringVideo() && r.deadline.hasExpired()) || message.size() != 7 || !message.value("fields").isObject() ||
        message.value("round").toInt(-1) != r.round || message.value("profile").toString() != videoProfile_.name() ||
        !Identity::verify(key, transcript_.bytes("video-recovery/v1/" + writeMessage(message).toUtf8()), signature))
        return false;
    if (type == "video_recover_pause") {
        if (fields.size() != 1 || !fields.value("failed").isBool())
            return false;
        if (r.phase != Recovery::Pausing && (!fields.value("failed").toBool() || !pauseVideo(false)))
            return false;
        probeRecovery();
        return true;
    }
    if (type == "video_recover_decoders" && role_ == Host && r.phase == Recovery::Probing &&
        !r.remote.valid() && fields.size() == 1) {
        r.remote = readNativeOffer(fields.value("offer"));
        if (!r.remote.valid() || r.remote.qualityV4 != r.qualityV4 || r.remote.qualityV5 != r.qualityV5 ||
            (r.remote.softwareTiers & ~FFmpegSizes) || (r.remote.hevcTiers && !r.extendedHevc))
            return false;
        selectRecovery();
        return true;
    }
    if (type == "video_recover_select" && role_ == Viewer && r.phase == Recovery::AwaitSelection &&
        fields.size() == 3 && fields.value("decoders") == nativeOfferFields(r.plan.offer)) {
        const auto encoders = readNativeOffer(fields.value("encoders"));
        const auto codec = selectNativeCodec(encoders, r.plan.offer);
        if ((encoders.hevcTiers && !r.extendedHevc) || codec == VideoCodec::None ||
            fields.value("codec").toInt() != int(codec))
            return false;
        r.remote = encoders;
        videoProfile_.codec = codec;
        videoProfile_.softwareLevel = softwareRouteLevel(codec, encoders, r.plan.offer);
        r.phase = Recovery::Restarting;
        startVideo();
        return true;
    }
    if (!fields.isEmpty() || !videoReady_)
        return false;
    if (type == "video_recover_presented" && role_ == Host && desktopFrameSent_) {
        if (r.phase == Recovery::Pausing)
            return true; // Crossed a new local failure before presentation was confirmed.
        if (r.phase != Recovery::Restarting || !sendRecovery("resume"))
            return false;
        completeRecovery();
        return true;
    }
    if (type == "video_recover_resume" && role_ == Viewer && r.phase == Recovery::AwaitResume && hasPreviewFrame()) {
        completeRecovery();
        return true;
    }
    return false;
}

void Session::framePresented()
{
    performance_.presented();
    if (role_ != Viewer || recovery_.phase != Recovery::Restarting || !videoReady_ || !hasPreviewFrame())
        return;
    recovery_.phase = Recovery::AwaitResume;
    if (!sendRecovery("presented"))
        failRecovery();
}

void Session::completeRecovery()
{
    if (recovery_.deadline.hasExpired() || heartbeatDeadline_.hasExpired()) {
        failRecovery();
        return;
    }
    recoveryTimer_.stop();
    recovery_.phase = Recovery::Complete;
    if (videoTrace_)
        traceVideo("video_recovered", {{"elapsed_ms", RecoveryMs - recovery_.deadline.remainingTime()},
                                       {"profile", QString::fromLatin1(videoProfile_.name())}});
    transition(Connected, tr("视频已恢复，当前画质为省流 30 FPS。"));
}

void Session::resetMedia()
{
    stopAudio();
    waitingForEncoder_ = desktopFrameSent_ = false;
    previewRequested_ = false;
    emit stopCapture();
    videoTimer_.stop();
    statsTimer_.stop();
    liveStats_ = {};
    previousStats_ = {};
    captureStats_ = {};
    hostTiming_ = {};
    receivedFrames_ = 0;
    jpegBytes_ = jpegDecodeNs_ = 0;
    pongMs_ = -1;
    emit statsChanged();
    videoReady_ = false;
    qualityState_.reset();
    videoKbps_ = -1;
    localDescriptionSent_ = false;
    remoteDescriptionSet_ = false;
    clearPreviewFrame();
    video_.reset();
}

void Session::startVideo()
{
    if (!socket_ || state() != Connected)
        return;
    if (recoveringVideo())
        videoDeadline_ = recovery_.deadline;
    else
        videoDeadline_.setRemainingTime(10'000, Qt::PreciseTimer);
    const bool sending = role_ == Host;
    bool deviceMissing = false;
    if (recovery_.phase != Recovery::Disabled) {
        const auto path = recovery_.plan.path(videoProfile_.codec, sending, videoProfile_.softwareLevel);
        video_ = videoFactory_.createRouted(sending, socket_->localAddress(), socket_->peerAddress(),
                                             videoProfile_, path, deviceMissing);
    } else {
        video_ = videoFactory_.create(sending, socket_->localAddress(), socket_->peerAddress(),
                                      videoProfile_.audio, videoProfile_.input, videoProfile_.codec);
    }
    if (!video_) {
        if (deviceMissing)
            codecFailure();
        else
            finish(tr("无法初始化 WebRTC 视频。"), "close");
        return;
    }
    socket_->setMaxAllowedIncomingFrameSize(MaxVideoMessageBytes);
    socket_->setMaxAllowedIncomingMessageSize(MaxVideoMessageBytes);
    videoTimer_.start();
    transition(Connected, tr("正在建立 WebRTC 视频连接。"));
}

bool Session::receiveVideoDescription(const QJsonObject &message)
{
    const int sequence = role_ == Viewer ? 1 : 2;
    if (remoteDescriptionSet_ || localDescriptionSent_ != (role_ == Host) ||
        message.value("seq").toInt() != sequence || videoDeadline_.hasExpired())
        return false;
    const auto sdp = field(message, "sdp", 1, MaxSdpBytes);
    const auto signature = field(message, "signature", 1, MaxSignatureBytes);
    const auto &key = role_ == Viewer ? transcript_.hostKey : transcript_.viewerKey;
    const auto payload = mediaTranscript().videoBytes(message.value("type").toString(), sequence, sdp, videoProfile_);
    if (sdp.isEmpty() || !Identity::verify(key, payload, signature))
        return false;
    // Authenticate in-flight SDP even if the selected device vanished before peer creation.
    if (recovery_.phase != Recovery::Pausing && (!video_ || !video_->setRemoteDescription(sdp)))
        return false;
    remoteDescriptionSet_ = true;
    return true;
}

int Session::softwareTiers() const
{
    const auto &local = recovery_.plan.offer;
    const auto &other = recovery_.remote;
    return role_ == Host ? softwareRouteTiers(videoProfile_.codec, local, other)
                         : softwareRouteTiers(videoProfile_.codec, other, local);
}

bool Session::qualityEnabled() const
{
    return !softwareH264(videoProfile_.codec) || (videoProfile_.softwareLevel && softwareTiers() != 1);
}

int Session::baseQualityTiers() const
{
    return softwareH264(videoProfile_.codec) ? softwareTiers() & BaseTiers : BaseTiers;
}

int Session::extraQualityTiers() const
{
    if (softwareH264(videoProfile_.codec))
        return softwareTiers() & ~BaseTiers;
    return commonExtraTiers(videoProfile_.codec, recovery_.plan.offer, recovery_.remote);
}

bool Session::requestQuality(int index)
{
    if (role_ != Viewer || recoveringVideo() || !qualityEnabled() ||
        state() != Connected || !videoReady_ || !hasPreviewFrame() ||
        !hostDetails_.qualitySupported || heartbeatDeadline_.hasExpired() ||
        !qualityState_.canRequest(index) || !VideoQualityState::available(index, extraQualityTiers(), baseQualityTiers()))
        return false;
    qualityState_.beginRequest(index);
    if (!sendQuality("video_quality", index)) {
        finish(tr("无法发送画质请求。"), "close");
        return false;
    }
    qualityDeadline_.setRemainingTime(5'000, Qt::PreciseTimer);
    emit changed();
    return true;
}

bool Session::sendQuality(const QString &type, int index)
{
    auto message = transcript_.message(type);
    message.insert("seq", qualityState_.sequence());
    message.insert("tier", index);
    return sendSigned(message, qualityPurpose(type, qualityState_.sequence(), index)
                      + (recovery_.round ? "/" + mediaTranscript().attempt.toHex() : QByteArray{}));
}

bool Session::receiveQuality(const QJsonObject &message)
{
    const int index = message.value("tier").toInt(-1);
    const int sequence = message.value("seq").toInt();
    if (!qualityEnabled() || sequence <= 0 ||
        !VideoQualityState::available(index, extraQualityTiers(), baseQualityTiers()))
        return false;
    const auto purpose = qualityPurpose(message.value("type").toString(), sequence, index)
        + (recovery_.round ? "/" + mediaTranscript().attempt.toHex() : QByteArray{});
    const auto &key = role_ == Host ? transcript_.viewerKey : transcript_.hostKey;
    if (!Identity::verify(key, transcript_.bytes(purpose), field(message, "signature", 1, MaxSignatureBytes)))
        return false;
    if (recovery_.phase == Recovery::Pausing)
        return role_ == Host ? qualityState_.acceptRemoteRequest(sequence, index)
                             : qualityState_.acceptAcknowledgement(sequence, index, !qualityDeadline_.hasExpired());
    if (recoveringVideo())
        return false;
    if (role_ == Host) {
        if (!qualityState_.acceptRemoteRequest(sequence, index))
            return false;
        if (video_->configure(VideoQualities[index]))
            qualityState_.setCurrentTier(index);
        else if (!video_->configure(videoQuality()))
            return false;
        if (!sendQuality("video_quality_ack", qualityState_.currentTier()))
            return false;
    } else {
        if (!qualityState_.acceptAcknowledgement(sequence, index, !qualityDeadline_.hasExpired()))
            return false;
    }
    emit changed();
    return true;
}

void Session::pollVideo()
{
    if (!video_ || state() != Connected || heartbeatDeadline_.hasExpired())
        return;
    if (qualityState_.pendingTier() >= 0 && qualityDeadline_.hasExpired()) {
        finish(tr("画质协商超时。"), "close");
        return;
    }
    if (audioThread_ && audioThread_->isFinished()) {
        audioThread_->wait();
        finish(audioError_.isEmpty() ? tr("系统声音已中断。") : audioError_, "close");
        return;
    }
    if (!videoReady_ && videoDeadline_.hasExpired()) {
        finish(tr("WebRTC 视频连接超时。"), "close");
        return;
    }
    QByteArray sdp;
    const auto state = video_->poll(sdp);
    if (state == VideoPeer::State::CodecFailed) {
        codecFailure();
        return;
    }
    if (state == VideoPeer::State::Failed || (videoReady_ && state != VideoPeer::State::Ready)) {
        finish(tr("WebRTC 视频连接失败。"), "close");
        return;
    }
    if (!sdp.isEmpty()) {
        const QString type = role_ == Host ? "offer" : "answer";
        const int sequence = role_ == Host ? 1 : 2;
        auto message = transcript_.message(type);
        const auto signature = identity_.sign(mediaTranscript().videoBytes(type, sequence, sdp, videoProfile_));
        message.insert("seq", sequence);
        message.insert("sdp", encode(sdp));
        message.insert("signature", encode(signature));
        if (localDescriptionSent_ || remoteDescriptionSet_ != (role_ == Viewer) ||
            sdp.size() > MaxSdpBytes || signature.isEmpty() || !send(message)) {
            finish(tr("无法发送视频协商消息。"), "close");
            return;
        }
        localDescriptionSent_ = true;
    }
    if (state != VideoPeer::State::Ready || !remoteDescriptionSet_ || !localDescriptionSent_)
        return;
    if (!videoReady_) {
        if (role_ == Host && !video_->configure(videoQuality())) {
            finish(tr("无法设置 WebRTC 视频参数。"), "close");
            return;
        }
        videoReady_ = true;
        video_->setWakeup(mediaWakeup(*this, [this] { receiveMedia(); }), mediaWakeup(*this, [this] {
            if (std::exchange(waitingForEncoder_, false))
                emit resumeCapture();
        }));
        previewRequested_ = role_ == Host;
        video_->sampleStats();
        statsClock_.start();
        statsTimer_.start();
        if (videoProfile_.audio) {
            audioDeadline_ = heartbeatDeadline_.deadline();
            startAudio();
        }
        if (videoTrace_)
            traceVideo("video_start", {{"hardware_h264", isHardwareH264(videoProfile_.codec)},
                                       {"hardware_h265", isHevc(videoProfile_.codec)},
                                       {"hevc_tiers", isHevc(videoProfile_.codec) ? extraQualityTiers() : 0},
                                       {"h264_high51", videoProfile_.codec == VideoCodec::H264High51},
                                       {"openh264_encoder", softwareEncoder(videoProfile_.codec)},
                                       {"ffmpeg_decoder", softwareDecoder(videoProfile_.codec)},
                                       {"audio", videoProfile_.audio}, {"loopback", socket_->peerAddress().isLoopback()}});
        const auto codec = videoProfile_.codec == VideoCodec::Vp8Libvpx ? tr("VP8 软件编解码")
            : isHevc(videoProfile_.codec) ? tr("H.265 硬件编解码")
            : videoProfile_.softwareLevel ? tr("H.264 High %1").arg(videoProfile_.softwareLevel / 10.0, 0, 'f', 1)
            : softwareH264(videoProfile_.codec) ? tr("H.264 · 720p30") : tr("H.264 硬件编解码");
        transition(Connected, recoveringVideo() ? tr("正在等待恢复后的新画面。") : videoProfile_.audio ? tr("WebRTC 视频已连接（%1 + Opus 系统声音）。").arg(codec)
                                                  : tr("WebRTC 视频已连接（%1）。").arg(codec));
        // Data can arrive between SDP negotiation and callback registration.
        receiveMedia();
    }
}

void Session::receiveMedia()
{
    if (!video_ || !videoReady_ || recovery_.phase == Recovery::Pausing || state() != Connected || heartbeatDeadline_.hasExpired())
        return;
    if (role_ == Host && videoProfile_.input) {
        InputPacket packet;
        int remaining = 64;
        for (; remaining > 0 && video_ && !heartbeatDeadline_.hasExpired(); --remaining) {
            if (!video_->readInput(packet))
                break;
            if (recoveringVideo() || !controlAllowed() || (!inputReceiver_ && !desktopMouse_))
                continue;
            const auto event = inputStream_.decode(mediaTranscript(), packet);
            if (!event || heartbeatDeadline_.hasExpired())
                continue;
            if (event->isKey() && (!keyboardAllowed() || !DesktopKeyboard::supported(event->value)))
                continue;
            if (desktopInput()) {
                if (!desktopFrameSent_)
                    continue;
                const bool mouseOk = event->isKey() || desktopMouse_->receive(*event);
                const bool keysOk = (!event->isKey() && event->type != InputEvent::ReleaseAll) ||
                                    desktopKeyboard_->receive(*event);
                if (!mouseOk || !keysOk) {
                    setControlAllowed(false);
                    if (state() == Connected)
                        transition(Connected, tr("本机已停止键鼠控制，请检查本地操作或系统权限。画面仍在共享。"));
                    return;
                }
            } else {
                const auto receiver = inputReceiver_;
                receiver(*event);
            }
        }
        if (!remaining && video_)
            QMetaObject::invokeMethod(this, &Session::receiveMedia, Qt::QueuedConnection);
    } else if (role_ == Viewer) {
        auto frame = video_->takeFrame();
        if (!frame.isNull()) {
            ++receivedFrames_;
            previewFrame_ = std::move(frame);
            previewFrameTimer_.start();
            emit previewFrameChanged();
        }
    }
}

void Session::submitVideo(const CaptureFrame &image, const CaptureTiming &timing)
{
    if (!video_ || !canSendPreview() || image.isNull())
        return;
    QElapsedTimer submit;
    submit.start();
    const auto qualityLimit = videoQuality().limit;
    const QSize limit(qualityLimit.width, qualityLimit.height);
    bool submitted = false;
    if (image.texture) {
        // A quality change or an asynchronous encoder failure may have overtaken this frame.
        if (!hardwareEncoding() || !image.route || !image.route->enabled() ||
            image.target.width() > limit.width() || image.target.height() > limit.height())
            return;
        submitted = video_->submitTexture(image);
        if (!submitted) {
            // Recover from the cached BGRA texture without renegotiating the codec.
            image.route->fallback("rtc_texture");
            return;
        }
    } else {
        const auto &pixels = image.pixels;
        const auto frame = pixels.width() > limit.width() || pixels.height() > limit.height()
            ? pixels.scaled(limit, Qt::KeepAspectRatio, Qt::FastTransformation) : pixels;
        submitted = !frame.isNull() && video_->submit(frame);
    }
    if (!submitted)
        finish(tr("无法提交视频画面。"), "close");
    else {
        captureStats_.submit.add(submit.nsecsElapsed() / 1000);
        captureStats_.acquire.add(timing.acquireUs);
        captureStats_.readback.add(timing.readbackUs);
        captureStats_.queue.add(timing.queueUs);
        captureStats_.replaced += timing.replaced;
        desktopFrameSent_ = true;
    }
}

void Session::captureFailed(const QString &reason)
{
    if (role_ == Host && previewRequested())
        finish(reason, "close");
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
    if (usesVideo() && message.contains("codec_version")) {
        if (message.value("codec_version").toInt() != CodecVersion) {
            finish(tr("两端视频协商版本不匹配。"), "close");
            return;
        }
        if (viewerVideo_ == ViewerVideo::NativeOnly && videoFactory_.nativeOffer &&
            message.value("native_video_version").toInt() == 3) {
            if (videoFactory_.canRecover() && message.value("video_recovery").toInt() == 1) {
                recovery_.phase = Recovery::Armed;
                recovery_.qualityV4 = message.value("quality_tiers_version").toInt() == 4;
                recovery_.qualityV5 = recovery_.qualityV4 && videoFactory_.softwareQuality &&
                                      message.value("software_tiers_version").toInt() == 5;
                recovery_.extendedHevc = recovery_.qualityV4 || message.value("hevc_tiers_version").toInt() == 1;
                request.insert("video_recovery", 1);
            }
            probeVideo([this, request](NativePlan plan) mutable {
                if (!plan.offer.valid()) {
                    finish(tr("主控端没有可用的 H.265 或 H.264 解码器或显示设备。"), "close");
                    return;
                }
                recovery_.plan = plan;
                nativeDecoders_ = plan.offer;
                requestedDecoders_ = nativeDecoders_.codecs();
                request.insert(nativeDecoders_.qualityV5 ? "native_decoders_v5" : nativeDecoders_.qualityV4 ? "native_decoders_v4" : "native_decoders_v3",
                               nativeOfferFields(nativeDecoders_));
                sendRequest(request);
            });
            transition(Verifying, tr("正在检测视频解码能力。"));
            return;
        }
        requestedDecoders_ = videoFactory_.capabilities(false);
        if (!message.value("h264_high51").toBool())
            requestedDecoders_.setFlag(VideoCodec::H264High51, false);
        // Keep the v1 masks and signature domains unchanged for legacy peers.
        h264Fallback_ = viewerVideo_ == ViewerVideo::NativeOnly && videoFactory_.h264Fallback &&
                        message.value("h264_fallback_version").toInt() == 2;
        if (h264Fallback_) {
            requestedDecoders_ &= HardwareCodecs;
            if (!requestedDecoders_ && videoFactory_.h264Fallback(false))
                requestedDecoders_ |= VideoCodec::H264Software;
        } else {
            requestedDecoders_.setFlag(VideoCodec::H264Software, false);
            if (viewerVideo_ != ViewerVideo::Negotiated)
                requestedDecoders_ &= HardwareCodecs;
        }
        if (!requestedDecoders_) {
            const auto reason = viewerVideo_ == ViewerVideo::HardwareH264Only
                ? tr("主控端没有可用的 H.264 硬件解码器。")
                : viewerVideo_ != ViewerVideo::NativeOnly ? tr("主控端没有可用的视频解码器。")
                : h264Fallback_ ? tr("主控端没有可用的 H.264 解码器或显示设备。")
                                : tr("当前连接需要 H.264 硬解，请使用支持软件回退的新版客户端。");
            finish(reason, "close");
            return;
        }
        request.insert(h264Fallback_ ? "h264_decoders_v2" : "video_decoders", requestedDecoders_.toInt());
    }
    sendRequest(request);
}

void Session::sendRequest(QJsonObject request)
{
    request.insert("viewer_nonce", encode(transcript_.viewerNonce));
    request.insert("viewer_key", encode(transcript_.viewerKey));
    request.insert("proof", encode(transcript_.passwordProof(viewerVerificationKey_)));
    viewerVerificationKey_.clear();
    const auto purpose = nativeDecoders_.valid() ? nativeRequestPurpose(nativeDecoders_, recovery_.phase == Recovery::Armed)
                                                 : requestPurpose(requestedDecoders_, h264Fallback_);
    if (transcript_.viewerNonce.isEmpty() || !sendSigned(request, purpose)) {
        finish(tr("无法签署连接请求。"));
        return;
    }
    phaseTimer_.start(HandshakeMs);
    transition(Waiting, tr("正在等待被控端完成连接验证。"));
}

bool Session::validPasswordProof(const QByteArray &proof) const
{
    bool valid = false;
    for (const auto &key : activeVerificationKeys())
        valid |= sameSecret(proof, transcript_.passwordProof(key));
    return valid;
}

void Session::receiveRequest(const QJsonObject &message)
{
    transcript_.viewerNonce = field(message, "viewer_nonce", NonceBytes, NonceBytes);
    transcript_.viewerKey = field(message, "viewer_key", 1, MaxKeyBytes);
    const auto signature = field(message, "signature", 1, MaxSignatureBytes);
    const auto proof = field(message, "proof", PinBytes, PinBytes);
    const bool fallback = message.contains("h264_decoders_v2");
    const bool v5 = message.contains("native_decoders_v5");
    const bool v4 = v5 || message.contains("native_decoders_v4");
    const bool native = v4 || message.contains("native_decoders_v3");
    const auto nativeDecoders = readNativeOffer(message.value(v5 ? "native_decoders_v5" : v4 ? "native_decoders_v4" : "native_decoders_v3"));
    const auto decoders = native ? nativeDecoders.codecs()
        : readVideoCodecs(message.value(fallback ? "h264_decoders_v2" : "video_decoders"), fallback);
    const bool recovery = message.contains("video_recovery");
    const auto requestDomain = native ? nativeRequestPurpose(nativeDecoders, recovery) : requestPurpose(decoders, fallback);
    if (!validPasswordProof(proof) || transcript_.viewerNonce.isEmpty() ||
        (siteMode() && fingerprint(transcript_.viewerKey) != sitePeers_.value(socket_->peerAddress().toString()).fingerprint) ||
        (v5 && (!videoFactory_.softwareQuality || message.contains("native_decoders_v4"))) ||
        v5 != nativeDecoders.qualityV5 || (nativeDecoders.softwareTiers & ~FFmpegSizes) ||
        (v4 && message.contains("native_decoders_v3")) || v4 != nativeDecoders.qualityV4 ||
        ((v4 || nativeDecoders.hevcTiers) && !recovery) ||
        (recovery && (!native || !videoFactory_.canRecover() || message.value("video_recovery").toInt() != 1)) ||
        (native && (!videoFactory_.nativeOffer || !nativeDecoders.valid() || fallback || message.contains("video_decoders"))) ||
        message.contains("native_encoders_v3") || message.contains("native_encoders_v4") || message.contains("native_encoders_v5") ||
        (fallback && (!videoFactory_.h264Fallback || message.contains("video_decoders"))) ||
        ((native || fallback || message.contains("video_decoders")) && (!decoders || !previewEnabled_ || !usesVideo())) ||
        !Identity::verify(transcript_.viewerKey, transcript_.bytes(requestDomain), signature)) {
        finish(tr("主控身份或验证码验证失败。"), "denied");
        return;
    }
    if (native) {
        if (recovery)
            recovery_.phase = Recovery::Armed;
        recovery_.qualityV4 = v4;
        recovery_.qualityV5 = v5;
        recovery_.extendedHevc = v4 || nativeDecoders.hevcTiers != 0;
        recovery_.remote = nativeDecoders;
        probeVideo([this, proof, nativeDecoders](NativePlan plan) {
            // A scheduled password refresh can run while the driver is busy.
            if (!validPasswordProof(proof)) {
                finish(tr("主控身份或验证码验证失败。"), "denied");
                return;
            }
            recovery_.plan = plan;
            approveRequest(nativeDecoders.codecs(), false, nativeDecoders);
        });
        transition(Verifying, tr("正在检测视频编码能力。"));
        return;
    }
    approveRequest(decoders, fallback);
}

void Session::approveRequest(VideoCodecs decoders, bool fallback, VideoOffer nativeDecoders)
{
    const bool native = nativeDecoders.valid();
    if (verification_.policy == EachSessionEnd) {
        auto settings = verification_;
        settings.refreshAfterSession = true;
        if (!saveVerification(settings)) {
            finish(tr("无法保存验证码刷新状态。"), "denied");
            return;
        }
    }
    auto authorization = transcript_.message("approve");
    QByteArray purpose = "approve";
    if (previewEnabled_ && usesVideo()) {
        const bool recovery = recovery_.phase == Recovery::Armed;
        if (recovery)
            authorization.insert("video_recovery", 1);
        const auto nativeEncoders = recovery_.plan.offer;
        auto encoders = native ? nativeEncoders.codecs() : videoFactory_.capabilities(true);
        if (fallback) {
            encoders &= HardwareCodecs;
            if (!encoders && videoFactory_.h264Fallback(true))
                encoders |= VideoCodec::H264Software;
        } else if (!native) {
            encoders.setFlag(VideoCodec::H264Software, false);
        }
        if (!native && !decoders.testFlag(VideoCodec::H264High51))
            encoders.setFlag(VideoCodec::H264High51, false);
        videoProfile_.codec = native ? selectNativeCodec(nativeEncoders, nativeDecoders)
            : selectVideoCodec(encoders, decoders ? decoders : VideoCodecs(VideoCodec::Vp8Libvpx));
        videoProfile_.softwareLevel = softwareRouteLevel(videoProfile_.codec, nativeEncoders, nativeDecoders);
        if (videoProfile_.codec == VideoCodec::None) {
            finish(tr("两端没有共同可用的视频编解码器。"), decoders ? "codec_mismatch" : "denied");
            return;
        }
        if (native)
            authorization.insert(nativeEncoders.qualityV5 ? "native_encoders_v5" : nativeEncoders.qualityV4 ? "native_encoders_v4" : "native_encoders_v3",
                                 nativeOfferFields(nativeEncoders));
        else if (decoders)
            authorization.insert(fallback ? "h264_encoders_v2" : "video_encoders", encoders.toInt());
        videoProfile_.audio = shareSystemAudio_ && audioSupported();
        if (desktopMouse_ && controlAllowed() &&
            (socket_->peerAddress().isLoopback() || QNetworkInterface::allAddresses().contains(socket_->peerAddress())))
            inputAuthorization_.revokeSession();
        videoProfile_.input = controlAllowed();
        videoProfile_.keyboard = keyboardAllowed();
        authorization.insert("video", QString::fromLatin1(videoProfile_.name()));
        purpose = native ? nativeApprovalPurpose(videoProfile_, nativeDecoders, nativeEncoders, recovery)
                         : approvalPurpose(videoProfile_, decoders, encoders, fallback);
    } else if (previewEnabled_) {
        authorization.insert("preview", PreviewVersion);
    }
    QJsonObject info{{"system", QSysInfo::prettyProductName().left(96)},
                     {"performance_version", previewEnabled_ && usesVideo() ? 1 : 0},
                     {"quality_version", previewEnabled_ && usesVideo() && (recovery_.qualityV5 || !softwareH264(videoProfile_.codec)) ? 1 : 0},
                     {"version", QCoreApplication::applicationVersion().left(32)},
                     {"capture", previewEnabled_ ? captureMethod_ : QString{}}};
    if (videoProfile_.input)
        info.insert("relative_mouse_version", 1);
    const auto infoSignature = identity_.sign(hostInfoBytes(transcript_, info));
    if (!infoSignature.isEmpty()) {
        authorization.insert("host_info", info);
        authorization.insert("host_info_signature", encode(infoSignature));
    }
    if (!sendSigned(authorization, purpose)) {
        finish(tr("无法签署会话授权消息。"));
        return;
    }
    connected();
    if (previewEnabled_ && usesVideo())
        startVideo();
}

void Session::receiveAuthorization(const QJsonObject &message)
{
    const bool rtc = message.contains("video");
    // Legacy RTC approvals without negotiated capabilities imply VP8.
    if (viewerVideo_ != ViewerVideo::Negotiated && (!rtc || !requestedDecoders_)) {
        finish(tr("Windows full 主控仅支持原生 H.264 或 H.265 视频，请升级被控端后重连。"), "close");
        return;
    }
    const bool native = nativeDecoders_.valid();
    const bool recovery = recovery_.phase == Recovery::Armed;
    if (message.contains("video_recovery") != recovery || (recovery && message.value("video_recovery").toInt() != 1) ||
        message.contains("native_encoders_v3") != (native && !nativeDecoders_.qualityV4) ||
        message.contains("native_encoders_v4") != (nativeDecoders_.qualityV4 && !nativeDecoders_.qualityV5) ||
        message.contains("native_encoders_v5") != nativeDecoders_.qualityV5 ||
        message.contains("native_decoders_v3") || message.contains("native_decoders_v4") || message.contains("native_decoders_v5") ||
        (native && message.contains("video_encoders")) ||
        message.contains("h264_encoders_v2") != h264Fallback_ ||
        (h264Fallback_ && message.contains("video_encoders")) ||
        (rtc && !usesVideo()) || (usesVideo() && message.contains("preview")) ||
        (requestedDecoders_ && !rtc) || (!requestedDecoders_ && message.contains("video_encoders"))) {
        finish(tr("两端视频版本不匹配，请使用同一版本的客户端。"), "close");
        return;
    }
    QByteArray purpose = "approve";
    VideoProfile profile;
    if (rtc) {
        const auto offered = message.value(h264Fallback_ ? "h264_encoders_v2" : "video_encoders");
        const auto nativeEncoders = readNativeOffer(message.value(nativeDecoders_.qualityV5
            ? "native_encoders_v5" : nativeDecoders_.qualityV4 ? "native_encoders_v4" : "native_encoders_v3"));
        if (!nativeDecoders_.qualityV4 && nativeEncoders.hevcTiers && (!recovery || !nativeDecoders_.hevcTiers)) {
            finish(tr("视频编解码能力或协商结果不匹配。"), "close");
            return;
        }
        recovery_.remote = nativeEncoders;
        recovery_.extendedHevc = nativeDecoders_.qualityV4 || nativeDecoders_.hevcTiers != 0;
        const auto encoders = native ? nativeEncoders.codecs()
                            : requestedDecoders_ ? readVideoCodecs(offered, h264Fallback_)
                                                : VideoCodecs(VideoCodec::Vp8Libvpx);
        const auto decoders = requestedDecoders_ ? requestedDecoders_ : videoFactory_.capabilities(false);
        const auto selected = native ? selectNativeCodec(nativeEncoders, nativeDecoders_)
                                     : selectVideoCodec(encoders, decoders);
        profile = VideoProfile::parse(message.value("video").toString(), selected,
                                      softwareRouteLevel(selected, nativeEncoders, nativeDecoders_));
        if (profile.codec == VideoCodec::None) {
            finish(tr("视频编解码能力或协商结果不匹配。"), "close");
            return;
        }
        purpose = native ? nativeApprovalPurpose(profile, nativeDecoders_, nativeEncoders, recovery)
                         : approvalPurpose(profile, requestedDecoders_, encoders, h264Fallback_);
    }
    const auto signature = field(message, "signature", 1, MaxSignatureBytes);
    if (!Identity::verify(transcript_.hostKey, transcript_.bytes(purpose), signature)) {
        finish(tr("被控端授权签名无效。"), "close");
        return;
    }
    if (profile.audio && !audioSupported()) {
        finish(tr("此主控端不支持系统声音，请在被控端关闭声音共享后重试。"), "close");
        return;
    }
    const auto info = message.value("host_info").toObject();
    const auto infoSignature = field(message, "host_info_signature", 1, MaxSignatureBytes);
    if (!info.isEmpty() && !infoSignature.isEmpty() &&
        Identity::verify(transcript_.hostKey, hostInfoBytes(transcript_, info), infoSignature)) {
        performanceSupported_ = rtc && info.value("performance_version").toInt() == 1;
        hostDetails_.hostSystem = info.value("system").toString().left(96).toStdString();
        hostDetails_.hostVersion = info.value("version").toString().left(32).toStdString();
        hostDetails_.captureMethod = info.value("capture").toString().left(16).toStdString();
        hostDetails_.relativeMouse = rtc && profile.input && info.value("relative_mouse_version").toInt() == 1;
        hostDetails_.qualitySupported = rtc && (recovery_.qualityV5 || !softwareH264(profile.codec)) && info.value("quality_version").toInt() == 1;
    }
    videoProfile_ = profile;
    authorizationMonotonicUs_ = rtc && role_ == Viewer
        ? QDeadlineTimer::current(Qt::PreciseTimer).deadlineNSecs() / 1000 : -1;
    inputAuthorization_.setSession(ControlGrant{profile.input, profile.keyboard});
    if (rtc) {
        previewAvailable_ = true;
    } else if (message.value("preview").toInt() == PreviewVersion) {
        socket_->setMaxAllowedIncomingFrameSize(PreviewMaxBytes);
        socket_->setMaxAllowedIncomingMessageSize(PreviewMaxBytes);
        if (!send(transcript_.message("preview_start"))) {
            finish(tr("无法请求桌面预览。"));
            return;
        }
        previewAvailable_ = true;
    }
    connected();
    if (rtc)
        startVideo();
}

void Session::disconnectPeer()
{
    if (state() != Idle)
        finish(tr("已结束会话。"), "close", "local_end");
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
    const auto queueLimit = video_ || recoveringVideo() ? MaxVideoMessageBytes :
        (role_ == Host && previewInFlight_ ? PreviewMaxBytes + MaxMessageBytes : MaxMessageBytes);
    return socket_ && socket_->bytesToWrite() <= queueLimit &&
           socket_->sendTextMessage(writeMessage(message)) > 0;
}

void Session::transition(State state, const QString &status)
{
    if (!lifecycle_.transition(static_cast<SessionLifecycle::Phase>(state)))
        return;
    status_ = status;
    emit changed();
}

void Session::connected()
{
    phaseTimer_.stop();
    refreshHeartbeat();
    heartbeat_.start();
    if (role_ == Viewer && !(previewAvailable_ && usesVideo())) {
        connect(socket_, &QWebSocket::pong, this, [this](quint64 elapsed, const QByteArray &payload) {
            if (payload == "stats" && elapsed <= HeartbeatTimeoutMs)
                pongMs_ = qint64(elapsed);
        });
        statsClock_.start();
        statsTimer_.start();
        socket_->ping("stats");
    }
    transition(Connected, tr("验证码已验证，会话已连接。"));
}

void Session::refreshHeartbeat()
{
    heartbeatDeadline_.setRemainingTime(HeartbeatTimeoutMs, Qt::PreciseTimer);
    audioDeadline_ = heartbeatDeadline_.deadline();
    watchdog_.start(HeartbeatTimeoutMs);
}

void Session::finish(const QString &status, const QString &peerMessage, const char *trigger, QDeadlineTimer started)
{
    const bool released = stopInput(trigger, started);
    if (videoReady_ && videoTrace_)
        traceVideo("video_end", {{"trigger", QString::fromLatin1(trigger)}});
    if (!listening() || !released) {
        inputAuthorization_.revokeLocal();
        inputReceiver_ = {};
    }
    videoProfile_ = {};
    requestedDecoders_ = {};
    h264Fallback_ = false;
    nativeDecoders_ = {};
    if (auto *watcher = std::exchange(videoProbe_, nullptr)) {
        watcher->cancel();
        watcher->deleteLater();
    }
    recoveryTimer_.stop();
    recovery_ = {};
    phaseTimer_.stop();
    if (role_ == Viewer) {
        discoveryTimer_.stop();
        discovery_.close();
        discoveryNonce_.clear();
        discoveryTargets_.clear();
        codeRejected_ = false;
        targetId_.clear();
        endpoint_.clear();
        viewerVerificationKey_.clear();
    }
    heartbeat_.stop();
    watchdog_.stop();
    const bool hadPreviewInFlight = previewInFlight_;
    previewInFlight_ = false;
    previewAvailable_ = false;
    performanceSupported_ = false;
    hostDetails_ = {};
    authorizationMonotonicUs_ = -1;
    resetMedia();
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
    performance_.finish("disconnected");
    transcript_ = {};
    expectedHostId_.clear();
    // Only the local choice survives. Each connection authenticates and
    // negotiates its own channels, including the desktop loopback restriction.
    inputAuthorization_.restoreLocal();
    videoProfile_.keyboard = inputAuthorization_.localKeyboardAllowed();
    const QString result = released ? status : status + tr(" 键鼠释放失败，请在本机检查按键状态。");
    if (role_ == Host && verification_.refreshAfterSession && !renewPassword()) {
        verification_.temporaryKey.clear();
        transition(Idle, result + u' ' + tr("无法生成新的临时验证码。"));
        return;
    }
    transition(Idle, result);
}

} // namespace remote
