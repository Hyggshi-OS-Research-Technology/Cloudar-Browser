#pragma once

#include <QObject>
#include <QNetworkAccessManager>
#include <QUrl>

class QNetworkReply;

// Downloads a CRX/ZIP package, verifies CRX3 cryptographic signatures and
// crx_id integrity, and installs its ZIP payload as an unpacked extension.
class CrxInstaller : public QObject
{
    Q_OBJECT
public:
    struct Crx3VerificationResult {
        bool valid = false;
        bool isCrx3 = false;
        QString extensionId;
        QString algorithm;
        QString error;
    };

    static constexpr qint64 MaxPackageBytes = 100LL * 1024 * 1024;
    static constexpr qint64 MaxUnpackedBytes = 200LL * 1024 * 1024;

    explicit CrxInstaller(const QString &extensionsRoot, QObject *parent = nullptr);

    void downloadAndInstall(const QUrl &url);
    void installFile(const QString &filePath);

    /// Validates a raw ZIP or CRX3 package. For CRX3, parses CrxFileHeader,
    /// verifies all RSA/ECDSA-SHA256 proofs over the signed header data + ZIP
    /// payload, and checks that at least one proof's public key hashes to
    /// SignedData.crx_id.
    static Crx3VerificationResult verifyAndExtractCrx3(const QByteArray &package, QByteArray *zip);

signals:
    void progress(qint64 received, qint64 total);
    void statusChanged(const QString &message);
    void installed(const QString &extensionDir);
    void failed(const QString &message);

private:
    QString m_extensionsRoot;
    QNetworkAccessManager m_network;
    QNetworkReply *m_reply = nullptr;

    void installPackage(const QByteArray &package, const QString &sourceLabel);
    bool extractZip(const QByteArray &zip, const QString &destination, QString *error) const;
    static QString extensionDirectoryName(const QString &name);
};
