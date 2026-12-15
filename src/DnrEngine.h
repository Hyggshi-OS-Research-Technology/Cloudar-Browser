#pragma once

#include <QByteArray>
#include <QHash>
#include <QJsonArray>
#include <QMutex>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVector>

struct DnrHeaderOp {
    QString header;
    QString operation; // "set" | "remove"
    QString value;
};

struct DnrRule {
    int id = 0;
    int priority = 1;
    QString actionType; // "block" | "allow" | "redirect" | "modifyHeaders"
    QString redirectUrl;
    QVector<DnrHeaderOp> requestHeaders;

    QString urlFilter;
    QString regexFilter;
    QStringList resourceTypes;
    QStringList initiatorDomains;
    QStringList excludedInitiatorDomains;
    QStringList requestDomains;
    QStringList excludedRequestDomains;
    bool isUrlFilterCaseSensitive = false;
};

/// Thread-safe Chrome `declarativeNetRequest` rule engine used by
/// `AdBlockInterceptor` on the Chromium IO thread and updated from the UI
/// thread by `WebExtensionManager` / `ChromeExtensionAPI`.
class DnrEngine
{
public:
    struct EvalResult {
        bool matched = false;
        QString actionType;
        QString redirectUrl;
        QVector<DnrHeaderOp> requestHeaders;
    };

    static QVector<DnrRule> parseRulesJson(const QByteArray &jsonData);
    static QJsonArray rulesToJson(const QVector<DnrRule> &rules);
    static bool matchesUrlFilter(const QString &urlFilter, const QString &url, bool caseSensitive);

    void setExtensionStaticRules(const QString &extensionId, const QVector<DnrRule> &rules);
    void setExtensionDynamicRules(const QString &extensionId, const QVector<DnrRule> &rules);
    QVector<DnrRule> dynamicRulesForExtension(const QString &extensionId) const;
    void clearExtension(const QString &extensionId);

    EvalResult evaluate(const QUrl &url, const QUrl &initiator, const QString &resourceType) const;

private:
    void rebuildSortedLocked();
    static bool domainMatchesList(const QString &host, const QStringList &domains);
    static bool ruleMatches(const DnrRule &rule, const QString &urlStr, const QString &reqHost,
                            const QString &initHost, const QString &resourceType);

    mutable QMutex m_mutex;
    QHash<QString, QVector<DnrRule>> m_staticRules;
    QHash<QString, QVector<DnrRule>> m_dynamicRules;
    QVector<DnrRule> m_sortedRules;
};
