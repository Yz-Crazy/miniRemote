#include "Identity.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QSaveFile>

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/x509v3.h>

#include <memory>

namespace remote {
namespace {

using Key = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;
using Bio = std::unique_ptr<BIO, decltype(&BIO_free)>;
using Certificate = std::unique_ptr<X509, decltype(&X509_free)>;
using Digest = std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>;

bool isP256(EVP_PKEY *key)
{
    char group[32]{};
    return key && EVP_PKEY_is_a(key, "EC") &&
           EVP_PKEY_get_group_name(key, group, sizeof(group), nullptr) == 1 &&
           QByteArrayView(group) == QByteArrayView("prime256v1");
}

Key readPrivateKey(const QByteArray &pem)
{
    Bio input(BIO_new_mem_buf(pem.constData(), int(pem.size())), BIO_free);
    Key key(input ? PEM_read_bio_PrivateKey(input.get(), nullptr, nullptr, nullptr) : nullptr,
            EVP_PKEY_free);
    if (!isP256(key.get()))
        key.reset();
    return key;
}

Key readPublicKey(const QByteArray &der)
{
    if (der.isEmpty())
        return Key(nullptr, EVP_PKEY_free);
    const auto *data = reinterpret_cast<const unsigned char *>(der.constData());
    const auto *cursor = data;
    Key key(d2i_PUBKEY(nullptr, &cursor, der.size()), EVP_PKEY_free);
    if (cursor != data + der.size() || !isP256(key.get()))
        key.reset();
    return key;
}

QByteArray bioBytes(BIO *bio)
{
    char *data = nullptr;
    const auto length = BIO_get_mem_data(bio, &data);
    return length > 0 ? QByteArray(data, length) : QByteArray{};
}

bool addExtension(X509 *certificate, int type, const char *value)
{
    X509V3_CTX context{};
    X509V3_set_ctx(&context, certificate, certificate, nullptr, nullptr, 0);
    const std::unique_ptr<X509_EXTENSION, decltype(&X509_EXTENSION_free)> extension(
        X509V3_EXT_conf_nid(nullptr, &context, type, value), X509_EXTENSION_free);
    return extension && X509_add_ext(certificate, extension.get(), -1) == 1;
}

QByteArray makeCertificate(EVP_PKEY *key)
{
    Certificate certificate(X509_new(), X509_free);
    const QByteArray serial = randomBytes(16);
    if (!certificate || serial.isEmpty())
        return {};
    const std::unique_ptr<BIGNUM, decltype(&BN_free)> number(
        BN_bin2bn(reinterpret_cast<const unsigned char *>(serial.constData()), int(serial.size()),
                 nullptr), BN_free);
    auto *name = X509_get_subject_name(certificate.get());
    if (!number || !name || X509_set_version(certificate.get(), 2) != 1 ||
        !BN_to_ASN1_INTEGER(number.get(), X509_get_serialNumber(certificate.get())) ||
        !X509_gmtime_adj(X509_getm_notBefore(certificate.get()), -60) ||
        !X509_gmtime_adj(X509_getm_notAfter(certificate.get()), 3650L * 86400L) ||
        X509_set_pubkey(certificate.get(), key) != 1 ||
        X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
            reinterpret_cast<const unsigned char *>("miniRemote loopback"), -1, -1, 0) != 1 ||
        X509_set_issuer_name(certificate.get(), name) != 1 ||
        !addExtension(certificate.get(), NID_basic_constraints, "critical,CA:FALSE") ||
        !addExtension(certificate.get(), NID_key_usage, "critical,digitalSignature") ||
        !addExtension(certificate.get(), NID_ext_key_usage, "serverAuth") ||
        !addExtension(certificate.get(), NID_subject_alt_name, "IP:127.0.0.1") ||
        X509_sign(certificate.get(), key, EVP_sha256()) <= 0)
        return {};
    Bio output(BIO_new(BIO_s_mem()), BIO_free);
    return output && PEM_write_bio_X509(output.get(), certificate.get()) == 1
           ? bioBytes(output.get()) : QByteArray{};
}

} // namespace

QByteArray randomBytes(int size)
{
    QByteArray data(size, Qt::Uninitialized);
    return RAND_bytes(reinterpret_cast<unsigned char *>(data.data()), size) == 1
           ? data : QByteArray{};
}

QByteArray fingerprint(const QByteArray &bytes)
{
    return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
}

bool sameSecret(const QByteArray &left, const QByteArray &right)
{
    return !left.isEmpty() && left.size() == right.size() &&
           CRYPTO_memcmp(left.constData(), right.constData(), size_t(left.size())) == 0;
}

bool savePrivateFile(const QString &path, const QByteArray &data)
{
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) &&
           file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner) &&
           file.write(data) == data.size() && file.commit();
}

Identity Identity::load(const QString &path)
{
    Identity identity;
    QFile file(path);
    if (file.exists()) {
        if (!file.open(QIODevice::ReadOnly))
            return {};
        identity.privateKey = file.read(4097);
        if (identity.privateKey.size() > 4096)
            return {};
    } else {
        Key key(EVP_PKEY_Q_keygen(nullptr, nullptr, "EC", "prime256v1"), EVP_PKEY_free);
        Bio output(BIO_new(BIO_s_mem()), BIO_free);
        if (!key || !output ||
            PEM_write_bio_PrivateKey(output.get(), key.get(), nullptr, nullptr, 0, nullptr, nullptr) != 1)
            return {};
        identity.privateKey = bioBytes(output.get());
        if (identity.privateKey.isEmpty() || !savePrivateFile(path, identity.privateKey))
            return {};
    }
    auto key = readPrivateKey(identity.privateKey);
    const int size = key ? i2d_PUBKEY(key.get(), nullptr) : 0;
    if (size <= 0)
        return {};
    identity.publicKey.resize(size);
    auto *cursor = reinterpret_cast<unsigned char *>(identity.publicKey.data());
    return i2d_PUBKEY(key.get(), &cursor) == size ? identity : Identity{};
}

QByteArray Identity::sign(const QByteArray &message) const
{
    auto key = readPrivateKey(privateKey);
    Digest digest(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    size_t size = 0;
    const auto *data = reinterpret_cast<const unsigned char *>(message.constData());
    if (!key || !digest ||
        EVP_DigestSignInit(digest.get(), nullptr, EVP_sha256(), nullptr, key.get()) != 1 ||
        EVP_DigestSign(digest.get(), nullptr, &size, data, size_t(message.size())) != 1)
        return {};
    QByteArray signature(qsizetype(size), Qt::Uninitialized);
    if (EVP_DigestSign(digest.get(), reinterpret_cast<unsigned char *>(signature.data()), &size,
                       data, size_t(message.size())) != 1)
        return {};
    signature.resize(qsizetype(size));
    return signature;
}

bool Identity::verify(const QByteArray &publicKey, const QByteArray &message,
                      const QByteArray &signature)
{
    auto key = readPublicKey(publicKey);
    Digest digest(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    return key && digest &&
           EVP_DigestVerifyInit(digest.get(), nullptr, EVP_sha256(), nullptr, key.get()) == 1 &&
           EVP_DigestVerify(digest.get(), reinterpret_cast<const unsigned char *>(signature.constData()),
                            size_t(signature.size()),
                            reinterpret_cast<const unsigned char *>(message.constData()),
                            size_t(message.size())) == 1;
}

bool Identity::validPublicKey(const QByteArray &publicKey)
{
    return bool(readPublicKey(publicKey));
}

bool isCurrent(const QSslCertificate &certificate)
{
    const auto now = QDateTime::currentDateTimeUtc();
    return !certificate.isNull() && certificate.effectiveDate().isValid() &&
           certificate.expiryDate().isValid() && certificate.effectiveDate() <= now &&
           now < certificate.expiryDate();
}

TlsIdentity TlsIdentity::load(const QString &directory)
{
    const QDir dir(directory);
    const auto key = Identity::load(dir.filePath("tls-key.pem"));
    if (key.publicKey.isEmpty())
        return {};
    const auto path = dir.filePath("tls-cert.pem");
    QFile file(path);
    QByteArray pem;
    if (file.exists()) {
        if (!file.open(QIODevice::ReadOnly))
            return {};
        pem = file.read(4097);
        if (pem.size() > 4096)
            return {};
    } else {
        auto privateKey = readPrivateKey(key.privateKey);
        if (!privateKey)
            return {};
        pem = makeCertificate(privateKey.get());
        if (pem.isEmpty() || !savePrivateFile(path, pem))
            return {};
    }
    auto privateKey = readPrivateKey(key.privateKey);
    Bio input(BIO_new_mem_buf(pem.constData(), int(pem.size())), BIO_free);
    Certificate certificate(input ? PEM_read_bio_X509(input.get(), nullptr, nullptr, nullptr) : nullptr,
                            X509_free);
    if (!privateKey || !certificate || X509_check_private_key(certificate.get(), privateKey.get()) != 1)
        return {};
    return {QSslCertificate(pem), QSslKey(key.privateKey, QSsl::Ec)};
}

} // namespace remote
