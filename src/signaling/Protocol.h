#pragma once

#include <QByteArray>
#include <QHostAddress>
#include <QJsonObject>
#include <QString>

namespace remote {

inline constexpr int ProtocolVersion = 1;
inline constexpr int MaxMessageBytes = 4096;
inline constexpr int IdBytes = 16;
inline constexpr int NonceBytes = 32;
inline constexpr int PinBytes = 32;
inline constexpr int TokenBytes = 24;
inline constexpr int MaxKeyBytes = 128;
inline constexpr int MaxSignatureBytes = 80;

QJsonObject readMessage(const QString &text);
QString writeMessage(QJsonObject message);
QString encode(const QByteArray &bytes);
QByteArray field(const QJsonObject &object, const QString &name, int minBytes, int maxBytes);

struct Transcript {
    QByteArray session;
    QByteArray attempt;
    QByteArray tlsPin;
    QByteArray hostNonce;
    QByteArray hostKey;
    QByteArray viewerNonce;
    QByteArray viewerKey;
    QByteArray token;

    QByteArray bytes(const QByteArray &purpose) const;
    QJsonObject message(const QString &type) const;
    bool matches(const QJsonObject &message) const;
};

struct Invitation {
    QString endpoint;
    QByteArray tlsPin;
    QByteArray hostId;
    QByteArray token;

    QString text() const;
    static Invitation parse(const QString &text);
};

QHostAddress parseIpv4Address(const QString &text);
bool isIpv4Endpoint(const QString &endpoint);

} // namespace remote
