#include "Protocol.h"

#include <QDataStream>
#include <QIODevice>
#include <QJsonDocument>

namespace remote {

QJsonObject readMessage(const QString &text)
{
    if (text.size() > MaxMessageBytes)
        return {};
    const auto data = text.toUtf8();
    if (data.size() > MaxMessageBytes)
        return {};
    const auto object = QJsonDocument::fromJson(data).object();
    return object.value("v").toDouble() == ProtocolVersion ? object : QJsonObject{};
}

QString writeMessage(QJsonObject message)
{
    message.insert("v", ProtocolVersion);
    return QString::fromUtf8(QJsonDocument(message).toJson(QJsonDocument::Compact));
}

QString encode(const QByteArray &bytes)
{
    return QString::fromLatin1(bytes.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
}

QByteArray field(const QJsonObject &object, const QString &name, int minBytes, int maxBytes)
{
    const auto value = object.value(name).toString();
    if (value.size() > (maxBytes * 4 + 2) / 3)
        return {};
    const auto bytes = QByteArray::fromBase64(value.toLatin1(), QByteArray::Base64UrlEncoding |
                                                                QByteArray::AbortOnBase64DecodingErrors);
    if (bytes.size() < minBytes || bytes.size() > maxBytes || encode(bytes) != value)
        return {};
    return bytes;
}

QByteArray Transcript::bytes(const QByteArray &purpose) const
{
    QByteArray result;
    QDataStream stream(&result, QIODevice::WriteOnly);
    stream.setVersion(QDataStream::Qt_6_0);
    stream << QByteArray("miniRemote/loopback-pairing") << qint32(ProtocolVersion) << purpose
           << session << attempt << tlsPin << hostNonce << hostKey;
    if (purpose != "hello")
        stream << viewerNonce << viewerKey << (token.isEmpty() ? QByteArray("") : token);
    return result;
}

QJsonObject Transcript::message(const QString &type) const
{
    return {{"type", type}, {"session", encode(session)}, {"attempt", encode(attempt)}};
}

bool Transcript::matches(const QJsonObject &message) const
{
    return !session.isEmpty() && !attempt.isEmpty() &&
           field(message, "session", IdBytes, IdBytes) == session &&
           field(message, "attempt", IdBytes, IdBytes) == attempt;
}

QString Invitation::text() const
{
    return writeMessage({{"type", "invite"}, {"endpoint", endpoint}, {"tls_pin", encode(tlsPin)},
                         {"host_id", encode(hostId)}, {"token", encode(token)}});
}

Invitation Invitation::parse(const QString &text)
{
    const auto message = readMessage(text);
    if (message.value("type") != "invite")
        return {};
    Invitation invitation{message.value("endpoint").toString(),
                          field(message, "tls_pin", PinBytes, PinBytes),
                          field(message, "host_id", PinBytes, PinBytes),
                          field(message, "token", TokenBytes, TokenBytes)};
    if (!isIpv4Endpoint(invitation.endpoint) || invitation.tlsPin.isEmpty() ||
        invitation.hostId.isEmpty() || invitation.token.isEmpty())
        return {};
    return invitation;
}

QHostAddress parseIpv4Address(const QString &text)
{
    const QHostAddress address(text);
    if (address.protocol() != QAbstractSocket::IPv4Protocol || address.toString() != text)
        return {};
    const auto firstOctet = address.toIPv4Address() >> 24;
    return firstOctet > 0 && firstOctet < 224 ? address : QHostAddress{};
}

bool isIpv4Endpoint(const QString &endpoint)
{
    if (endpoint.size() > 21)
        return false;
    const auto parts = endpoint.split(u':');
    if (parts.size() != 2 || parseIpv4Address(parts[0]).isNull())
        return false;
    bool ok = false;
    const int port = parts[1].toInt(&ok);
    return ok && port > 0 && port <= 65535 && QString::number(port) == parts[1];
}

} // namespace remote
