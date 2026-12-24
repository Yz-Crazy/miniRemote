#pragma once

#include <QByteArray>
#include <QHostAddress>
#include <QJsonObject>
#include <QString>

namespace remote {

inline constexpr int ProtocolVersion = 3;
inline constexpr auto VideoProfile = "rtc-vp8-v1";
inline constexpr auto AudioVideoProfile = "rtc-vp8-opus-v1";
inline constexpr auto InputVideoProfile = "rtc-vp8-input-v1";
inline constexpr auto InputAudioVideoProfile = "rtc-vp8-opus-input-v1";
inline constexpr auto KeyboardVideoProfile = "rtc-vp8-keyboard-mouse-v1";
inline constexpr auto KeyboardAudioVideoProfile = "rtc-vp8-opus-keyboard-mouse-v1";

inline const char *videoProfile(bool audio, bool input, bool keyboard = false)
{
    if (input && keyboard)
        return audio ? KeyboardAudioVideoProfile : KeyboardVideoProfile;
    if (input)
        return audio ? InputAudioVideoProfile : InputVideoProfile;
    return audio ? AudioVideoProfile : VideoProfile;
}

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
    QByteArray videoBytes(const QString &type, int sequence, const QByteArray &sdp, bool audio = false,
                          bool input = false, bool keyboard = false) const;
    QByteArray passwordProof(const QByteArray &password) const;
    QJsonObject message(const QString &type) const;
    bool matches(const QJsonObject &message) const;
};

QHostAddress parseIpv4Address(const QString &text);
quint16 parsePort(const QString &text);
bool isIpv4Endpoint(const QString &endpoint);

} // namespace remote
