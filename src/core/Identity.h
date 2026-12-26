#pragma once

#include <QByteArray>
#include <QSslCertificate>
#include <QSslKey>
#include <QString>

namespace remote {

struct Identity {
    QByteArray privateKey;
    QByteArray publicKey;

    static Identity load(const QString &path);
    QByteArray sign(const QByteArray &message) const;
    static bool verify(const QByteArray &publicKey, const QByteArray &message,
                       const QByteArray &signature);
    static bool validPublicKey(const QByteArray &publicKey);
};

struct TlsIdentity {
    QSslCertificate certificate{};
    QSslKey key;

    static TlsIdentity load(const QString &directory);
};

QByteArray randomBytes(int size);
QByteArray fingerprint(const QByteArray &bytes);
bool sameSecret(const QByteArray &left, const QByteArray &right);
bool savePrivateFile(const QString &path, const QByteArray &data);
bool isCurrent(const QSslCertificate &certificate);

} // namespace remote
