#pragma once

#include "rtc/VideoCodec.h"

#include <QByteArray>
#include <QHostAddress>
#include <QJsonObject>
#include <QJsonArray>
#include <QString>

namespace remote {

inline constexpr int ProtocolVersion = 3;
inline constexpr int CodecVersion = 1;

struct VideoProfile {
    VideoCodec codec = VideoCodec::None;
    bool audio = false;
    bool input = false;
    bool keyboard = false;
    int softwareLevel = 0; // v5 AVC with at least one software endpoint

    QByteArray name() const;
    static VideoProfile parse(const QString &name, VideoCodec codec, int softwareLevel = 0);
};

QJsonArray nativeOfferFields(const VideoOffer &offer);
VideoOffer readNativeOffer(const QJsonValue &value);
QByteArray nativeRequestPurpose(const VideoOffer &decoders, bool recovery = false);
QByteArray nativeApprovalPurpose(const VideoProfile &profile, const VideoOffer &decoders, const VideoOffer &encoders, bool recovery = false);

VideoCodecs readVideoCodecs(const QJsonValue &value, bool fallback = false);
QByteArray requestPurpose(VideoCodecs decoders, bool fallback = false);
QByteArray approvalPurpose(const VideoProfile &profile, VideoCodecs decoders, VideoCodecs encoders, bool fallback = false);

inline constexpr int MaxMessageBytes = 4096;
inline constexpr int MaxSdpBytes = 16 * 1024;
inline constexpr int MaxVideoMessageBytes = 24 * 1024;
inline constexpr int MaxDiscoveryBytes = 512;
inline constexpr quint16 DiscoveryPort = 47822;
inline constexpr int IdBytes = 16;
inline constexpr int NonceBytes = 32;
inline constexpr int PinBytes = 32;
inline constexpr int PasswordBytes = 12;
inline constexpr int MaxKeyBytes = 128;
inline constexpr int MaxSignatureBytes = 80;

QJsonObject readMessage(const QString &text, int limit = MaxMessageBytes);
QString writeMessage(QJsonObject message);
QString encode(const QByteArray &bytes);
QByteArray field(const QJsonObject &object, const QString &name, int minBytes, int maxBytes);
bool isDeviceId(const QString &id);
bool isCustomCode(const QString &code);
QByteArray verificationKey(const QString &deviceId, const QString &code);
QByteArray discoveryProof(const QByteArray &password, const QString &id, const QByteArray &nonce,
                          const QString &endpoint = {}, const QByteArray &pin = {}, const QByteArray &hostId = {});

struct Transcript {
    QByteArray session;
    QByteArray attempt;
    QByteArray tlsPin;
    QByteArray hostNonce;
    QByteArray hostKey;
    QByteArray viewerNonce;
    QByteArray viewerKey;

    QByteArray bytes(const QByteArray &purpose) const;
    QByteArray videoBytes(const QString &type, int sequence, const QByteArray &sdp, const VideoProfile &profile) const;
    QByteArray passwordProof(const QByteArray &password) const;
    QJsonObject message(const QString &type) const;
    bool matches(const QJsonObject &message) const;
};

QHostAddress parseIpv4Address(const QString &text);
quint16 parsePort(const QString &text);
bool isIpv4Endpoint(const QString &endpoint);

} // namespace remote
