#include "Protocol.h"

#include <QDataStream>
#include <QIODevice>
#include <QJsonDocument>
#include <QMessageAuthenticationCode>
#include <QRegularExpression>
#include <openssl/evp.h>

namespace remote {

QByteArray VideoProfile::name() const
{
    if (codec == VideoCodec::None || (keyboard && !input))
        return {};
    QByteArray result = codec == VideoCodec::Vp8Libvpx ? "rtc-vp8"
                      : codec == VideoCodec::H265Main61 ? "rtc-h265-main61"
                      : codec == VideoCodec::H265Main52 ? "rtc-h265-main52"
                      : codec == VideoCodec::H265Main51 ? "rtc-h265-main51"
                      : codec == VideoCodec::H265Main41 ? "rtc-h265-main41" : "rtc-h264";
    if (softwareLevel) {
        if (!softwareH264(codec) || (softwareLevel != 42 && softwareLevel != 51 && softwareLevel != 52))
            return {};
        result += "-high" + QByteArray::number(softwareLevel);
    }
    if (codec == VideoCodec::H264High52)
        result += "-high52";
    if (codec == VideoCodec::H264High51)
        result += "-high51";
    if (softwareEncoder(codec))
        result += "-openh264";
    if (softwareDecoder(codec))
        result += "-ffmpeg";
    if (audio)
        result += "-opus";
    if (input)
        result += keyboard ? "-keyboard-mouse" : "-input";
    if (isHevc(codec))
        return result + "-v3";
    if (softwareLevel)
        return result + "-v5";
    return result + (softwareH264(codec) ? "-v2" : "-v1");
}

VideoProfile VideoProfile::parse(const QString &name, VideoCodec codec, int softwareLevel)
{
    if (name.isEmpty() || codec == VideoCodec::None)
        return {};
    for (const bool audio : {false, true}) {
        for (int control = 0; control <= 2; ++control) {
            const VideoProfile candidate{codec, audio, control > 0, control == 2, softwareLevel};
            if (name == QString::fromLatin1(candidate.name()))
                return candidate;
        }
    }
    return {};
}

QJsonArray nativeOfferFields(const VideoOffer &offer)
{
    QJsonArray fields{offer.avc, offer.hevc, offer.game, offer.software};
    if (offer.qualityV4 || offer.hevcTiers)
        fields.append(offer.hevcTiers);
    if (offer.qualityV4)
        fields.append(offer.avcTiers);
    if (offer.qualityV5)
        fields.append(offer.softwareTiers);
    return fields;
}

VideoOffer readNativeOffer(const QJsonValue &value)
{
    const auto fields = value.toArray();
    if ((fields.size() < 4 || fields.size() > 7) || !fields[2].isBool() || !fields[3].isBool())
        return {};
    const bool v4 = fields.size() >= 6;
    const bool v5 = fields.size() == 7;
    const int tiers = fields.size() >= 5 ? fields[4].toInt(-1) : 0;
    if (fields.size() == 5 && tiers <= 0)
        return {};
    const VideoOffer offer{fields[0].toInt(-2), fields[1].toInt(-2), fields[2].toBool(), fields[3].toBool(),
                           tiers, v4 ? fields[5].toInt(-1) : 0, v4, v5 ? fields[6].toInt(-1) : 0, v5};
    return offer.valid() ? offer : VideoOffer{};
}

static QByteArray nativeBytes(const VideoOffer &offer)
{
    return QJsonDocument(nativeOfferFields(offer)).toJson(QJsonDocument::Compact);
}

QByteArray nativeRequestPurpose(const VideoOffer &decoders, bool recovery)
{
    return (decoders.qualityV5 ? "request/native-v5/" : decoders.qualityV4 ? "request/native-v4/" : "request/native-v3/") + nativeBytes(decoders)
           + (recovery ? "/recovery-v1" : "");
}

QByteArray nativeApprovalPurpose(const VideoProfile &profile, const VideoOffer &decoders, const VideoOffer &encoders, bool recovery)
{
    return "approve/" + profile.name() + (decoders.qualityV5 ? "/native-v5/" : decoders.qualityV4 ? "/native-v4/" : "/native-v3/")
           + nativeBytes(decoders) + '/' + nativeBytes(encoders)
           + (recovery ? "/recovery-v1" : "");
}

VideoCodecs readVideoCodecs(const QJsonValue &value, bool fallback)
{
    const auto known = fallback ? HardwareCodecs | VideoCodec::H264Software : HardwareCodecs | VideoCodec::Vp8Libvpx;
    const int mask = value.toInt();
    if (mask <= 0 || (mask & ~known.toInt()) ||
        ((mask & int(VideoCodec::H264High51)) && !(mask & int(VideoCodec::H264Hardware))))
        return {};
    return VideoCodecs::fromInt(mask);
}

QByteArray requestPurpose(VideoCodecs decoders, bool fallback)
{
    if (fallback)
        return "request/h264-v2/" + QByteArray::number(decoders.toInt());
    if (!decoders)
        return "request";
    return "request/codecs-v1/" + QByteArray::number(decoders.toInt());
}

QByteArray approvalPurpose(const VideoProfile &profile, VideoCodecs decoders, VideoCodecs encoders, bool fallback)
{
    QByteArray purpose = "approve/" + profile.name();
    if (decoders)
        purpose += (fallback ? "/h264-v2/" : "/codecs-v1/") + QByteArray::number(decoders.toInt()) + '/' + QByteArray::number(encoders.toInt());
    return purpose;
}

QJsonObject readMessage(const QString &text, int limit)
{
    if (text.size() > limit)
        return {};
    const auto data = text.toUtf8();
    if (data.size() > limit)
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
    stream << QByteArray("miniRemote/session") << qint32(ProtocolVersion) << purpose
           << session << attempt << tlsPin << hostNonce << hostKey;
    if (purpose != "hello")
        stream << viewerNonce << viewerKey;
    return result;
}

QByteArray Transcript::videoBytes(const QString &type, int sequence, const QByteArray &sdp, const VideoProfile &profile) const
{
    QByteArray data = bytes(profile.name());
    QDataStream stream(&data, QIODevice::Append);
    stream.setVersion(QDataStream::Qt_6_0);
    stream << type.toLatin1() << qint32(sequence) << sdp;
    return data;
}

QByteArray Transcript::passwordProof(const QByteArray &password) const
{
    return QMessageAuthenticationCode::hash(bytes("password-proof"), password, QCryptographicHash::Sha256);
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

bool isDeviceId(const QString &id)
{
    if (id.size() != 9 || id.startsWith(u'0'))
        return false;
    for (const auto digit : id) {
        if (digit < u'0' || digit > u'9')
            return false;
    }
    return true;
}

bool isCustomCode(const QString &code)
{
    static const QRegularExpression pattern(QStringLiteral("\\A(?=[A-Za-z0-9]*[A-Za-z])(?=[A-Za-z0-9]*[0-9])[A-Za-z0-9]{8,16}\\z"));
    return pattern.match(code).hasMatch();
}

QByteArray verificationKey(const QString &deviceId, const QString &code)
{
    if (!isDeviceId(deviceId))
        return {};
    if (!isCustomCode(code) && field({{"code", code}}, "code", PasswordBytes, PasswordBytes).isEmpty())
        return {};
    const auto input = code.toLatin1();
    const auto salt = QByteArray("miniRemote/verification/v3/") + deviceId.toLatin1();
    QByteArray key(PinBytes, Qt::Uninitialized);
    return EVP_PBE_scrypt(input.constData(), input.size(),
                          reinterpret_cast<const unsigned char *>(salt.constData()), salt.size(),
                          65'536, 8, 1, 80 * 1024 * 1024,
                          reinterpret_cast<unsigned char *>(key.data()), key.size()) == 1 ? key : QByteArray{};
}

QByteArray discoveryProof(const QByteArray &password, const QString &id, const QByteArray &nonce,
                          const QString &endpoint, const QByteArray &pin, const QByteArray &hostId)
{
    QByteArray data;
    QDataStream stream(&data, QIODevice::WriteOnly);
    stream.setVersion(QDataStream::Qt_6_0);
    stream << QByteArray("miniRemote/discovery") << qint32(ProtocolVersion)
           << QByteArray(endpoint.isEmpty() ? "query" : "reply") << id << nonce;
    if (!endpoint.isEmpty())
        stream << endpoint << pin << hostId;
    return QMessageAuthenticationCode::hash(data, password, QCryptographicHash::Sha256);
}

QHostAddress parseIpv4Address(const QString &text)
{
    const QHostAddress address(text);
    if (address.protocol() != QAbstractSocket::IPv4Protocol || address.toString() != text)
        return {};
    const auto firstOctet = address.toIPv4Address() >> 24;
    return firstOctet > 0 && firstOctet < 224 ? address : QHostAddress{};
}

quint16 parsePort(const QString &text)
{
    if (text.isEmpty() || text.size() > 5)
        return 0;
    const auto port = text.toUShort();
    return QString::number(port) == text ? port : 0;
}

bool isIpv4Endpoint(const QString &endpoint)
{
    if (endpoint.size() > 21)
        return false;
    const auto parts = endpoint.split(u':');
    return parts.size() == 2 && !parseIpv4Address(parts[0]).isNull() && parsePort(parts[1]) != 0;
}

} // namespace remote
