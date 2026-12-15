#include "CrxInstaller.h"

#include <QByteArray>
#include <QtTest>

#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/rsa.h>
#include <openssl/sha.h>
#include <openssl/x509.h>

#include <memory>

namespace {
struct EvpPkeyDeleter { void operator()(EVP_PKEY *p) const { EVP_PKEY_free(p); } };
struct EvpPkeyCtxDeleter { void operator()(EVP_PKEY_CTX *c) const { EVP_PKEY_CTX_free(c); } };
struct EvpMdCtxDeleter { void operator()(EVP_MD_CTX *c) const { EVP_MD_CTX_free(c); } };
using EvpPkeyPtr = std::unique_ptr<EVP_PKEY, EvpPkeyDeleter>;
using EvpPkeyCtxPtr = std::unique_ptr<EVP_PKEY_CTX, EvpPkeyCtxDeleter>;
using EvpMdCtxPtr = std::unique_ptr<EVP_MD_CTX, EvpMdCtxDeleter>;

void appendVarint(QByteArray &out, quint64 v)
{
    do {
        quint8 b = quint8(v & 0x7f);
        v >>= 7;
        if (v != 0) b |= 0x80;
        out.append(char(b));
    } while (v != 0);
}

void appendLengthDelimited(QByteArray &out, quint32 fieldNumber, const QByteArray &data)
{
    appendVarint(out, (quint64(fieldNumber) << 3) | 2);
    appendVarint(out, quint64(data.size()));
    out.append(data);
}

void appendU32Le(QByteArray &out, quint32 v)
{
    out.append(char(v & 0xff));
    out.append(char((v >> 8) & 0xff));
    out.append(char((v >> 16) & 0xff));
    out.append(char((v >> 24) & 0xff));
}

EvpPkeyPtr generateRsaKey(int bits)
{
    EvpPkeyCtxPtr ctx(EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, nullptr));
    if (!ctx || EVP_PKEY_keygen_init(ctx.get()) <= 0) return nullptr;
    if (EVP_PKEY_CTX_set_rsa_keygen_bits(ctx.get(), bits) <= 0) return nullptr;
    EVP_PKEY *raw = nullptr;
    if (EVP_PKEY_keygen(ctx.get(), &raw) <= 0) return nullptr;
    return EvpPkeyPtr(raw);
}

EvpPkeyPtr generateEcKey()
{
    EvpPkeyCtxPtr ctx(EVP_PKEY_CTX_new_id(EVP_PKEY_EC, nullptr));
    if (!ctx || EVP_PKEY_keygen_init(ctx.get()) <= 0) return nullptr;
    if (EVP_PKEY_CTX_set_ec_paramgen_curve_nid(ctx.get(), NID_X9_62_prime256v1) <= 0) return nullptr;
    EVP_PKEY *raw = nullptr;
    if (EVP_PKEY_keygen(ctx.get(), &raw) <= 0) return nullptr;
    return EvpPkeyPtr(raw);
}

QByteArray exportSpkiDer(EVP_PKEY *pkey)
{
    const int len = i2d_PUBKEY(pkey, nullptr);
    if (len <= 0) return {};
    QByteArray out(len, '\0');
    unsigned char *p = reinterpret_cast<unsigned char *>(out.data());
    i2d_PUBKEY(pkey, &p);
    return out;
}

QByteArray signCrx3Payload(EVP_PKEY *pkey, const QByteArray &signedHeaderData, const QByteArray &zip)
{
    EvpMdCtxPtr ctx(EVP_MD_CTX_new());
    if (!ctx || EVP_DigestSignInit(ctx.get(), nullptr, EVP_sha256(), nullptr, pkey) != 1)
        return {};
    static constexpr char kPrefix[] = "CRX3 SignedData\0";
    QByteArray lenLe;
    appendU32Le(lenLe, quint32(signedHeaderData.size()));
    EVP_DigestSignUpdate(ctx.get(), kPrefix, sizeof(kPrefix) - 1);
    EVP_DigestSignUpdate(ctx.get(), lenLe.constData(), size_t(lenLe.size()));
    EVP_DigestSignUpdate(ctx.get(), signedHeaderData.constData(), size_t(signedHeaderData.size()));
    EVP_DigestSignUpdate(ctx.get(), zip.constData(), size_t(zip.size()));

    size_t sigLen = 0;
    if (EVP_DigestSignFinal(ctx.get(), nullptr, &sigLen) != 1) return {};
    QByteArray sig(int(sigLen), '\0');
    if (EVP_DigestSignFinal(ctx.get(), reinterpret_cast<unsigned char *>(sig.data()), &sigLen) != 1)
        return {};
    sig.resize(int(sigLen));
    return sig;
}

QByteArray buildCrx3(EVP_PKEY *pkey, bool isRsa, const QByteArray &zip, const QByteArray &overrideCrxId = {})
{
    const QByteArray pubDer = exportSpkiDer(pkey);
    unsigned char sha[SHA256_DIGEST_LENGTH];
    SHA256(reinterpret_cast<const unsigned char *>(pubDer.constData()), size_t(pubDer.size()), sha);
    const QByteArray crxId = overrideCrxId.isEmpty()
        ? QByteArray(reinterpret_cast<const char *>(sha), 16)
        : overrideCrxId;

    QByteArray signedData;
    appendLengthDelimited(signedData, 1, crxId);

    const QByteArray sig = signCrx3Payload(pkey, signedData, zip);
    QByteArray proof;
    appendLengthDelimited(proof, 1, pubDer);
    appendLengthDelimited(proof, 2, sig);

    QByteArray header;
    appendLengthDelimited(header, isRsa ? 2u : 3u, proof);
    appendLengthDelimited(header, 10000u, signedData);

    QByteArray crx("Cr24", 4);
    appendU32Le(crx, 3);
    appendU32Le(crx, quint32(header.size()));
    crx.append(header);
    crx.append(zip);
    return crx;
}

QByteArray dummyZip()
{
    return QByteArray("PK\x03\x04\x14\x00\x00\x00\x00\x00test-zip-payload", 26);
}
}

class TestCrxInstaller : public QObject
{
    Q_OBJECT

private slots:
    void acceptsValidRsa2048Crx3();
    void acceptsValidEcdsaP256Crx3();
    void rejectsTamperedZipPayload();
    void rejectsMismatchedCrxId();
    void rejectsWeakRsa1024Key();
    void rejectsUnsupportedCrxVersion();
    void acceptsRawZipWithoutCrx3();
};

void TestCrxInstaller::acceptsValidRsa2048Crx3()
{
    EvpPkeyPtr key = generateRsaKey(2048);
    QVERIFY(key != nullptr);
    const QByteArray zip = dummyZip();
    const QByteArray crx = buildCrx3(key.get(), true, zip);

    QByteArray extractedZip;
    const auto res = CrxInstaller::verifyAndExtractCrx3(crx, &extractedZip);
    QVERIFY2(res.valid, qPrintable(res.error));
    QVERIFY(res.isCrx3);
    QCOMPARE(res.algorithm, QStringLiteral("RSA-SHA256"));
    QCOMPARE(res.extensionId.size(), 32);
    QCOMPARE(extractedZip, zip);
}

void TestCrxInstaller::acceptsValidEcdsaP256Crx3()
{
    EvpPkeyPtr key = generateEcKey();
    QVERIFY(key != nullptr);
    const QByteArray zip = dummyZip();
    const QByteArray crx = buildCrx3(key.get(), false, zip);

    QByteArray extractedZip;
    const auto res = CrxInstaller::verifyAndExtractCrx3(crx, &extractedZip);
    QVERIFY2(res.valid, qPrintable(res.error));
    QVERIFY(res.isCrx3);
    QCOMPARE(res.algorithm, QStringLiteral("ECDSA-SHA256"));
    QCOMPARE(res.extensionId.size(), 32);
    QCOMPARE(extractedZip, zip);
}

void TestCrxInstaller::rejectsTamperedZipPayload()
{
    EvpPkeyPtr key = generateRsaKey(2048);
    QVERIFY(key != nullptr);
    QByteArray crx = buildCrx3(key.get(), true, dummyZip());
    crx[crx.size() - 1] = crx.at(crx.size() - 1) ^ 0x01;

    QByteArray extractedZip;
    const auto res = CrxInstaller::verifyAndExtractCrx3(crx, &extractedZip);
    QVERIFY(!res.valid);
    QVERIFY(extractedZip.isEmpty());
}

void TestCrxInstaller::rejectsMismatchedCrxId()
{
    EvpPkeyPtr key = generateRsaKey(2048);
    QVERIFY(key != nullptr);
    const QByteArray wrongId(16, '\x42');
    const QByteArray crx = buildCrx3(key.get(), true, dummyZip(), wrongId);

    QByteArray extractedZip;
    const auto res = CrxInstaller::verifyAndExtractCrx3(crx, &extractedZip);
    QVERIFY(!res.valid);
}

void TestCrxInstaller::rejectsWeakRsa1024Key()
{
    EvpPkeyPtr key = generateRsaKey(1024);
    QVERIFY(key != nullptr);
    const QByteArray crx = buildCrx3(key.get(), true, dummyZip());

    QByteArray extractedZip;
    const auto res = CrxInstaller::verifyAndExtractCrx3(crx, &extractedZip);
    QVERIFY(!res.valid);
}

void TestCrxInstaller::rejectsUnsupportedCrxVersion()
{
    QByteArray crx2("Cr24", 4);
    appendU32Le(crx2, 2);
    appendU32Le(crx2, 4);
    crx2.append(dummyZip());

    QByteArray extractedZip;
    const auto res = CrxInstaller::verifyAndExtractCrx3(crx2, &extractedZip);
    QVERIFY(!res.valid);
}

void TestCrxInstaller::acceptsRawZipWithoutCrx3()
{
    const QByteArray zip = dummyZip();
    QByteArray extractedZip;
    const auto res = CrxInstaller::verifyAndExtractCrx3(zip, &extractedZip);
    QVERIFY(res.valid);
    QVERIFY(!res.isCrx3);
    QCOMPARE(extractedZip, zip);
}

QTEST_GUILESS_MAIN(TestCrxInstaller)
#include "tst_crxinstaller.moc"
