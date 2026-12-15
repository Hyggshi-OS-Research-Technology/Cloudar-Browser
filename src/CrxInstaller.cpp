#include "CrxInstaller.h"

#include "WebExtensionManifest.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUuid>
#include <QRegularExpression>

#include <zlib.h>
#include <openssl/evp.h>
#include <openssl/sha.h>
#include <openssl/x509.h>

#include <memory>

namespace {
constexpr quint32 LocalHeader = 0x04034b50;
constexpr quint32 CentralHeader = 0x02014b50;
constexpr quint32 EndOfCentralDirectory = 0x06054b50;
constexpr qsizetype CrxIdLength = 16;

struct EvpPkeyDeleter {
    void operator()(EVP_PKEY *p) const { EVP_PKEY_free(p); }
};
struct EvpMdCtxDeleter {
    void operator()(EVP_MD_CTX *c) const { EVP_MD_CTX_free(c); }
};
using EvpPkeyPtr = std::unique_ptr<EVP_PKEY, EvpPkeyDeleter>;
using EvpMdCtxPtr = std::unique_ptr<EVP_MD_CTX, EvpMdCtxDeleter>;

struct AsymmetricKeyProof {
    QByteArray publicKey;
    QByteArray signature;
};

struct CrxFileHeaderData {
    QVector<AsymmetricKeyProof> rsaProofs;
    QVector<AsymmetricKeyProof> ecdsaProofs;
    QByteArray signedHeaderData;
    bool hasSignedHeaderData = false;
};

bool readVarint(const QByteArray &buf, qsizetype &pos, quint64 *out)
{
    quint64 result = 0;
    int shift = 0;
    while (pos < buf.size() && shift < 64) {
        const quint8 byte = static_cast<quint8>(buf.at(pos++));
        result |= quint64(byte & 0x7F) << shift;
        if ((byte & 0x80) == 0) {
            *out = result;
            return true;
        }
        shift += 7;
    }
    return false;
}

bool readFieldHeader(const QByteArray &buf, qsizetype &pos, quint32 *fieldNumber, quint8 *wireType)
{
    quint64 tag = 0;
    if (!readVarint(buf, pos, &tag) || (tag >> 3) == 0)
        return false;
    *fieldNumber = quint32(tag >> 3);
    *wireType = quint8(tag & 0x07);
    return true;
}

bool readLengthDelimited(const QByteArray &buf, qsizetype &pos, QByteArray *out)
{
    quint64 len = 0;
    if (!readVarint(buf, pos, &len) || len > quint64(buf.size() - pos))
        return false;
    *out = buf.mid(pos, qsizetype(len));
    pos += qsizetype(len);
    return true;
}

bool skipProtobufField(const QByteArray &buf, qsizetype &pos, quint8 wireType)
{
    quint64 v = 0;
    switch (wireType) {
    case 0:
        return readVarint(buf, pos, &v);
    case 1:
        if (buf.size() - pos < 8) return false;
        pos += 8;
        return true;
    case 2:
        if (!readVarint(buf, pos, &v) || v > quint64(buf.size() - pos)) return false;
        pos += qsizetype(v);
        return true;
    case 5:
        if (buf.size() - pos < 4) return false;
        pos += 4;
        return true;
    default:
        return false;
    }
}

bool parseAsymmetricKeyProof(const QByteArray &buf, AsymmetricKeyProof *proof)
{
    qsizetype pos = 0;
    while (pos < buf.size()) {
        quint32 field = 0;
        quint8 wire = 0;
        if (!readFieldHeader(buf, pos, &field, &wire))
            return false;
        if (field == 1 && wire == 2) {
            if (!readLengthDelimited(buf, pos, &proof->publicKey)) return false;
        } else if (field == 2 && wire == 2) {
            if (!readLengthDelimited(buf, pos, &proof->signature)) return false;
        } else if (!skipProtobufField(buf, pos, wire)) {
            return false;
        }
    }
    return !proof->publicKey.isEmpty() && !proof->signature.isEmpty();
}

bool parseSignedDataCrxId(const QByteArray &buf, QByteArray *crxId)
{
    qsizetype pos = 0;
    while (pos < buf.size()) {
        quint32 field = 0;
        quint8 wire = 0;
        if (!readFieldHeader(buf, pos, &field, &wire))
            return false;
        if (field == 1 && wire == 2) {
            if (!readLengthDelimited(buf, pos, crxId)) return false;
        } else if (!skipProtobufField(buf, pos, wire)) {
            return false;
        }
    }
    return crxId->size() == CrxIdLength;
}

bool parseCrxFileHeader(const QByteArray &buf, CrxFileHeaderData *header)
{
    qsizetype pos = 0;
    while (pos < buf.size()) {
        quint32 field = 0;
        quint8 wire = 0;
        if (!readFieldHeader(buf, pos, &field, &wire))
            return false;
        if ((field == 2 || field == 3) && wire == 2) {
            QByteArray proofBytes;
            AsymmetricKeyProof proof;
            if (!readLengthDelimited(buf, pos, &proofBytes) || !parseAsymmetricKeyProof(proofBytes, &proof))
                return false;
            if (field == 2)
                header->rsaProofs.append(proof);
            else
                header->ecdsaProofs.append(proof);
        } else if (field == 10000 && wire == 2) {
            if (!readLengthDelimited(buf, pos, &header->signedHeaderData))
                return false;
            header->hasSignedHeaderData = true;
        } else if (!skipProtobufField(buf, pos, wire)) {
            return false;
        }
    }
    return header->hasSignedHeaderData && (!header->rsaProofs.isEmpty() || !header->ecdsaProofs.isEmpty());
}

QByteArray sha256Prefix16(const QByteArray &data)
{
    unsigned char digest[SHA256_DIGEST_LENGTH];
    SHA256(reinterpret_cast<const unsigned char *>(data.constData()), size_t(data.size()), digest);
    return QByteArray(reinterpret_cast<const char *>(digest), CrxIdLength);
}

QString formatExtensionId(const QByteArray &crxId)
{
    QString id;
    id.reserve(CrxIdLength * 2);
    for (int i = 0; i < crxId.size(); ++i) {
        const quint8 b = static_cast<quint8>(crxId.at(i));
        id.append(QChar('a' + ((b >> 4) & 0x0f)));
        id.append(QChar('a' + (b & 0x0f)));
    }
    return id;
}

bool verifyCrx3Proof(const AsymmetricKeyProof &proof, int expectedKeyType,
                     const QByteArray &signedHeaderData, const QByteArray &zipPayload,
                     QString *error)
{
    const unsigned char *keyPtr = reinterpret_cast<const unsigned char *>(proof.publicKey.constData());
    const unsigned char *keyEnd = keyPtr + proof.publicKey.size();
    EvpPkeyPtr pkey(d2i_PUBKEY(nullptr, &keyPtr, proof.publicKey.size()));
    if (!pkey || keyPtr != keyEnd) {
        *error = "CRX3 contains a malformed public key.";
        return false;
    }
    if (EVP_PKEY_base_id(pkey.get()) != expectedKeyType) {
        *error = "CRX3 public key type does not match signature proof type.";
        return false;
    }
    if (expectedKeyType == EVP_PKEY_RSA && EVP_PKEY_bits(pkey.get()) < 2048) {
        *error = "CRX3 RSA key is weaker than 2048 bits.";
        return false;
    }

    EvpMdCtxPtr ctx(EVP_MD_CTX_new());
    if (!ctx || EVP_DigestVerifyInit(ctx.get(), nullptr, EVP_sha256(), nullptr, pkey.get()) != 1) {
        *error = "Failed to initialize CRX3 signature verifier.";
        return false;
    }

    static constexpr char kCrx3SignedDataPrefix[] = "CRX3 SignedData\0";
    const quint32 signedHeaderLen = quint32(signedHeaderData.size());
    const uchar lenLe[4] = {
        uchar(signedHeaderLen & 0xff),
        uchar((signedHeaderLen >> 8) & 0xff),
        uchar((signedHeaderLen >> 16) & 0xff),
        uchar((signedHeaderLen >> 24) & 0xff),
    };

    if (EVP_DigestVerifyUpdate(ctx.get(), kCrx3SignedDataPrefix, sizeof(kCrx3SignedDataPrefix) - 1) != 1
        || EVP_DigestVerifyUpdate(ctx.get(), lenLe, 4) != 1
        || EVP_DigestVerifyUpdate(ctx.get(), signedHeaderData.constData(), size_t(signedHeaderData.size())) != 1
        || EVP_DigestVerifyUpdate(ctx.get(), zipPayload.constData(), size_t(zipPayload.size())) != 1) {
        *error = "Failed to hash CRX3 signed payload.";
        return false;
    }

    const int ok = EVP_DigestVerifyFinal(
        ctx.get(),
        reinterpret_cast<const unsigned char *>(proof.signature.constData()),
        size_t(proof.signature.size()));
    if (ok != 1) {
        *error = "CRX3 cryptographic signature verification failed.";
        return false;
    }
    return true;
}

bool readU16(const QByteArray &data, qsizetype offset, quint16 *value)
{
    if (offset < 0 || offset + 2 > data.size()) return false;
    const auto *p = reinterpret_cast<const uchar *>(data.constData() + offset);
    *value = quint16(p[0]) | (quint16(p[1]) << 8);
    return true;
}

bool readU32(const QByteArray &data, qsizetype offset, quint32 *value)
{
    if (offset < 0 || offset + 4 > data.size()) return false;
    const auto *p = reinterpret_cast<const uchar *>(data.constData() + offset);
    *value = quint32(p[0]) | (quint32(p[1]) << 8) | (quint32(p[2]) << 16) | (quint32(p[3]) << 24);
    return true;
}

bool safeZipPath(const QString &path)
{
    if (path.isEmpty() || path.startsWith('/') || path.startsWith('\\') || path.contains('\0')) return false;
    if (QDir::isAbsolutePath(path) || QRegularExpression(QStringLiteral("^[A-Za-z]:")).match(path).hasMatch()) return false;
    for (const QString &part : path.split('/', Qt::SkipEmptyParts))
        if (part == "." || part == "..") return false;
    return true;
}

bool inflateRaw(const QByteArray &input, QByteArray *output, quint32 expectedSize)
{
    if (expectedSize > CrxInstaller::MaxUnpackedBytes) return false;
    output->resize(int(expectedSize));
    z_stream stream{};
    stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(input.constData()));
    stream.avail_in = uInt(input.size());
    stream.next_out = reinterpret_cast<Bytef *>(output->data());
    stream.avail_out = uInt(output->size());
    if (inflateInit2(&stream, -MAX_WBITS) != Z_OK) return false;
    const int result = inflate(&stream, Z_FINISH);
    inflateEnd(&stream);
    return result == Z_STREAM_END && stream.total_out == expectedSize;
}
}

CrxInstaller::CrxInstaller(const QString &extensionsRoot, QObject *parent)
    : QObject(parent), m_extensionsRoot(extensionsRoot)
{
    QDir().mkpath(m_extensionsRoot);
}

void CrxInstaller::downloadAndInstall(const QUrl &url)
{
    if (!url.isValid() || (url.scheme() != "https" && url.scheme() != "http")) {
        emit failed("Extension URL must use HTTP or HTTPS.");
        return;
    }
    if (m_reply) {
        emit failed("An extension download is already in progress.");
        return;
    }

    QNetworkRequest request(url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    m_reply = m_network.get(request);
    emit statusChanged("Downloading " + url.toDisplayString());
    connect(m_reply, &QNetworkReply::downloadProgress, this, [this](qint64 received, qint64 total) {
        emit progress(received, total);
        if (m_reply && received > MaxPackageBytes)
            m_reply->abort();
    });
    connect(m_reply, &QNetworkReply::finished, this, [this]() {
        QNetworkReply *reply = m_reply;
        m_reply = nullptr;
        const QByteArray bytes = reply->readAll();
        const QString error = reply->errorString();
        const bool ok = reply->error() == QNetworkReply::NoError;
        reply->deleteLater();
        if (!ok) { emit failed("Download failed: " + error); return; }
        if (bytes.size() > MaxPackageBytes) { emit failed("Package exceeds the 100 MiB limit."); return; }
        installPackage(bytes, "download");
    });
}

void CrxInstaller::installFile(const QString &filePath)
{
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) { emit failed("Cannot read package: " + file.errorString()); return; }
    if (file.size() > MaxPackageBytes) { emit failed("Package exceeds the 100 MiB limit."); return; }
    installPackage(file.readAll(), QFileInfo(file).fileName());
}

CrxInstaller::Crx3VerificationResult CrxInstaller::verifyAndExtractCrx3(const QByteArray &package, QByteArray *zip)
{
    Crx3VerificationResult result;
    if (package.size() >= 4 && package.left(4) == "PK\x03\x04") {
        *zip = package;
        result.valid = true;
        result.isCrx3 = false;
        return result;
    }
    if (package.size() < 12 || package.left(4) != "Cr24") {
        result.error = "Not a ZIP package or CRX file.";
        return result;
    }

    quint32 version = 0, headerSize = 0;
    if (!readU32(package, 4, &version) || !readU32(package, 8, &headerSize)) {
        result.error = "Malformed CRX header.";
        return result;
    }
    if (version != 3) {
        result.error = QString("Unsupported CRX version %1 (only CRX3 is accepted).").arg(version);
        return result;
    }

    const qint64 offset = 12LL + headerSize;
    if (headerSize == 0 || offset > package.size() || package.mid(offset, 4) != "PK\x03\x04") {
        result.error = "Malformed CRX3 header or missing ZIP payload.";
        return result;
    }

    const QByteArray rawHeader = package.mid(12, qsizetype(headerSize));
    const QByteArray payload = package.mid(qsizetype(offset));

    CrxFileHeaderData header;
    if (!parseCrxFileHeader(rawHeader, &header)) {
        result.error = "Invalid CRX3 protobuf header or missing signature proofs.";
        return result;
    }

    QByteArray crxId;
    if (!parseSignedDataCrxId(header.signedHeaderData, &crxId)) {
        result.error = "CRX3 signed_header_data is missing a valid 16-byte crx_id.";
        return result;
    }

    bool matchedCrxId = false;
    QStringList algorithms;
    for (const AsymmetricKeyProof &proof : header.rsaProofs) {
        if (!verifyCrx3Proof(proof, EVP_PKEY_RSA, header.signedHeaderData, payload, &result.error))
            return result;
        if (sha256Prefix16(proof.publicKey) == crxId)
            matchedCrxId = true;
        if (!algorithms.contains("RSA-SHA256"))
            algorithms.append("RSA-SHA256");
    }
    for (const AsymmetricKeyProof &proof : header.ecdsaProofs) {
        if (!verifyCrx3Proof(proof, EVP_PKEY_EC, header.signedHeaderData, payload, &result.error))
            return result;
        if (sha256Prefix16(proof.publicKey) == crxId)
            matchedCrxId = true;
        if (!algorithms.contains("ECDSA-SHA256"))
            algorithms.append("ECDSA-SHA256");
    }

    if (!matchedCrxId) {
        result.error = "CRX3 public key does not match the declared crx_id.";
        return result;
    }

    *zip = payload;
    result.valid = true;
    result.isCrx3 = true;
    result.extensionId = formatExtensionId(crxId);
    result.algorithm = algorithms.join(" + ");
    return result;
}

QString CrxInstaller::extensionDirectoryName(const QString &name)
{
    QString slug = name.toLower().trimmed();
    slug.replace(QRegularExpression("[^a-z0-9._-]+"), "-");
    slug.remove(QRegularExpression("^-+|-+$"));
    return slug.isEmpty() ? "extension" : slug.left(64);
}

void CrxInstaller::installPackage(const QByteArray &package, const QString &sourceLabel)
{
    QByteArray zip;
    const Crx3VerificationResult verified = verifyAndExtractCrx3(package, &zip);
    if (!verified.valid) { emit failed(verified.error); return; }
    if (verified.isCrx3) {
        emit statusChanged(QString("Verified CRX3 signature (%1, ID: %2)…")
                               .arg(verified.algorithm, verified.extensionId));
    }

    QString error;
    const QString staging = QDir(m_extensionsRoot).filePath(".install-" + QUuid::createUuid().toString(QUuid::WithoutBraces));
    QDir().mkpath(staging);
    emit statusChanged("Extracting " + sourceLabel + "…");
    if (!extractZip(zip, staging, &error)) { QDir(staging).removeRecursively(); emit failed(error); return; }

    WebExtensionManifest manifest = WebExtensionManifest::parse(staging);
    if (!manifest.valid) { QDir(staging).removeRecursively(); emit failed("Package does not contain a valid root manifest: " + manifest.error); return; }
    QString leaf = extensionDirectoryName(manifest.name);
    QString target = QDir(m_extensionsRoot).filePath(leaf);
    for (int n = 2; QFileInfo::exists(target); ++n)
        target = QDir(m_extensionsRoot).filePath(leaf + "-" + QString::number(n));
    if (!QDir().rename(staging, target)) { QDir(staging).removeRecursively(); emit failed("Could not move extracted extension into its install folder."); return; }
    if (verified.isCrx3) {
        emit statusChanged(QString("Installed %1 (verified CRX3: %2).").arg(manifest.name, verified.extensionId));
    } else {
        emit statusChanged("Installed " + manifest.name + ".");
    }
    emit installed(target);
}

bool CrxInstaller::extractZip(const QByteArray &zip, const QString &destination, QString *error) const
{
    // EOCD is within the final 65,557 bytes (maximum ZIP comment included).
    const qsizetype begin = qMax<qsizetype>(0, zip.size() - 65557);
    qsizetype eocd = -1;
    for (qsizetype i = zip.size() - 22; i >= begin; --i) {
        quint32 signature = 0;
        if (readU32(zip, i, &signature) && signature == EndOfCentralDirectory) { eocd = i; break; }
    }
    quint16 entries = 0; quint32 directorySize = 0, directoryOffset = 0;
    if (eocd < 0 || !readU16(zip, eocd + 10, &entries) || !readU32(zip, eocd + 12, &directorySize)
        || !readU32(zip, eocd + 16, &directoryOffset) || entries > 10000
        || qint64(directoryOffset) + directorySize > zip.size()) { *error = "Invalid or unsupported ZIP central directory."; return false; }

    qsizetype cursor = directoryOffset;
    qint64 totalUnpacked = 0;
    for (quint16 index = 0; index < entries; ++index) {
        quint32 signature = 0, compressedSize = 0, uncompressedSize = 0, localOffset = 0;
        quint16 flags = 0, method = 0, nameLength = 0, extraLength = 0, commentLength = 0;
        if (!readU32(zip, cursor, &signature) || signature != CentralHeader || !readU16(zip, cursor + 8, &flags)
            || !readU16(zip, cursor + 10, &method) || !readU32(zip, cursor + 20, &compressedSize)
            || !readU32(zip, cursor + 24, &uncompressedSize) || !readU16(zip, cursor + 28, &nameLength)
            || !readU16(zip, cursor + 30, &extraLength) || !readU16(zip, cursor + 32, &commentLength)
            || !readU32(zip, cursor + 42, &localOffset) || cursor + 46LL + nameLength + extraLength + commentLength > zip.size()) {
            *error = "Malformed ZIP entry."; return false;
        }
        const QString name = QString::fromUtf8(zip.mid(cursor + 46, nameLength));
        cursor += 46 + nameLength + extraLength + commentLength;
        if (!safeZipPath(name)) { *error = "ZIP contains an unsafe file path."; return false; }
        if (flags & 0x1 || (method != 0 && method != 8) || compressedSize > MaxPackageBytes || uncompressedSize > MaxUnpackedBytes
            || (totalUnpacked += uncompressedSize) > MaxUnpackedBytes) { *error = "ZIP uses unsupported encryption/compression or exceeds limits."; return false; }
        if (name.endsWith('/')) { QDir().mkpath(QDir(destination).filePath(name)); continue; }

        quint32 localSignature = 0; quint16 localNameLength = 0, localExtraLength = 0;
        if (!readU32(zip, localOffset, &localSignature) || localSignature != LocalHeader || !readU16(zip, localOffset + 26, &localNameLength)
            || !readU16(zip, localOffset + 28, &localExtraLength)) { *error = "ZIP local header is invalid."; return false; }
        const qint64 payloadOffset = qint64(localOffset) + 30 + localNameLength + localExtraLength;
        if (payloadOffset + compressedSize > zip.size()) { *error = "ZIP entry payload is truncated."; return false; }
        const QByteArray compressed = zip.mid(payloadOffset, compressedSize);
        QByteArray contents;
        if (method == 0) { if (compressedSize != uncompressedSize) { *error = "Invalid stored ZIP entry."; return false; } contents = compressed; }
        else if (!inflateRaw(compressed, &contents, uncompressedSize)) { *error = "Could not decompress ZIP entry."; return false; }

        const QString outputPath = QDir(destination).filePath(name);
        if (!QDir().mkpath(QFileInfo(outputPath).dir().absolutePath())) { *error = "Could not create extension directory."; return false; }
        QFile output(outputPath);
        if (!output.open(QIODevice::WriteOnly) || output.write(contents) != contents.size()) { *error = "Could not write extracted extension file."; return false; }
    }
    return true;
}
