#include "DnrEngine.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QMutexLocker>
#include <QRegularExpression>

#include <algorithm>

namespace {
QStringList jsonStringList(const QJsonArray &arr)
{
    QStringList out;
    for (const QJsonValue &v : arr) {
        if (v.isString())
            out << v.toString();
    }
    return out;
}

int actionRank(const QString &actionType)
{
    if (actionType == QLatin1String("allow"))
        return 3;
    if (actionType == QLatin1String("block"))
        return 2;
    if (actionType == QLatin1String("redirect"))
        return 1;
    return 0;
}

QString compileUrlFilterRegex(const QString &filter)
{
    QString f = filter;
    bool anchorDomain = false;
    bool anchorStart = false;
    bool anchorEnd = false;

    if (f.startsWith(QLatin1String("||"))) {
        anchorDomain = true;
        f = f.mid(2);
    } else if (f.startsWith(QLatin1Char('|'))) {
        anchorStart = true;
        f = f.mid(1);
    }
    if (f.endsWith(QLatin1Char('|'))) {
        anchorEnd = true;
        f.chop(1);
    }

    QString re;
    re.reserve(f.size() * 2 + 32);
    if (anchorDomain)
        re += QStringLiteral("^[a-zA-Z0-9+.-]+://([^/]+\\.)?");
    else if (anchorStart)
        re += QLatin1Char('^');

    for (const QChar ch : f) {
        if (ch == QLatin1Char('*')) {
            re += QStringLiteral(".*");
        } else if (ch == QLatin1Char('^')) {
            re += QStringLiteral("(?:[^a-zA-Z0-9_.-]|$)");
        } else {
            re += QRegularExpression::escape(QString(ch));
        }
    }

    if (anchorEnd)
        re += QLatin1Char('$');
    return re;
}
}

QVector<DnrRule> DnrEngine::parseRulesJson(const QByteArray &jsonData)
{
    QVector<DnrRule> out;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonData);
    if (!doc.isArray())
        return out;

    for (const QJsonValue &v : doc.array()) {
        if (!v.isObject())
            continue;
        const QJsonObject obj = v.toObject();
        const QJsonObject action = obj.value(QStringLiteral("action")).toObject();
        const QJsonObject cond = obj.value(QStringLiteral("condition")).toObject();

        DnrRule rule;
        rule.id = obj.value(QStringLiteral("id")).toInt(0);
        rule.priority = obj.value(QStringLiteral("priority")).toInt(1);
        rule.actionType = action.value(QStringLiteral("type")).toString();
        if (rule.id <= 0 || rule.actionType.isEmpty())
            continue;

        if (rule.actionType == QLatin1String("redirect"))
            rule.redirectUrl = action.value(QStringLiteral("redirect")).toObject().value(QStringLiteral("url")).toString();

        for (const QJsonValue &hv : action.value(QStringLiteral("requestHeaders")).toArray()) {
            const QJsonObject ho = hv.toObject();
            DnrHeaderOp op;
            op.header = ho.value(QStringLiteral("header")).toString();
            op.operation = ho.value(QStringLiteral("operation")).toString();
            op.value = ho.value(QStringLiteral("value")).toString();
            if (!op.header.isEmpty() && !op.operation.isEmpty())
                rule.requestHeaders.append(op);
        }

        rule.urlFilter = cond.value(QStringLiteral("urlFilter")).toString();
        rule.regexFilter = cond.value(QStringLiteral("regexFilter")).toString();
        rule.resourceTypes = jsonStringList(cond.value(QStringLiteral("resourceTypes")).toArray());
        rule.initiatorDomains = jsonStringList(cond.value(QStringLiteral("initiatorDomains")).toArray());
        rule.excludedInitiatorDomains = jsonStringList(cond.value(QStringLiteral("excludedInitiatorDomains")).toArray());
        rule.requestDomains = jsonStringList(cond.value(QStringLiteral("requestDomains")).toArray());
        rule.excludedRequestDomains = jsonStringList(cond.value(QStringLiteral("excludedRequestDomains")).toArray());
        rule.isUrlFilterCaseSensitive = cond.value(QStringLiteral("isUrlFilterCaseSensitive")).toBool(false);

        out.append(rule);
    }
    return out;
}

QJsonArray DnrEngine::rulesToJson(const QVector<DnrRule> &rules)
{
    QJsonArray arr;
    for (const DnrRule &rule : rules) {
        QJsonObject action;
        action.insert(QStringLiteral("type"), rule.actionType);
        if (!rule.redirectUrl.isEmpty()) {
            QJsonObject redir;
            redir.insert(QStringLiteral("url"), rule.redirectUrl);
            action.insert(QStringLiteral("redirect"), redir);
        }
        if (!rule.requestHeaders.isEmpty()) {
            QJsonArray hdrs;
            for (const DnrHeaderOp &op : rule.requestHeaders) {
                QJsonObject ho;
                ho.insert(QStringLiteral("header"), op.header);
                ho.insert(QStringLiteral("operation"), op.operation);
                if (!op.value.isEmpty())
                    ho.insert(QStringLiteral("value"), op.value);
                hdrs.append(ho);
            }
            action.insert(QStringLiteral("requestHeaders"), hdrs);
        }

        QJsonObject cond;
        if (!rule.urlFilter.isEmpty()) cond.insert(QStringLiteral("urlFilter"), rule.urlFilter);
        if (!rule.regexFilter.isEmpty()) cond.insert(QStringLiteral("regexFilter"), rule.regexFilter);
        if (!rule.resourceTypes.isEmpty()) cond.insert(QStringLiteral("resourceTypes"), QJsonArray::fromStringList(rule.resourceTypes));
        if (!rule.requestDomains.isEmpty()) cond.insert(QStringLiteral("requestDomains"), QJsonArray::fromStringList(rule.requestDomains));
        if (!rule.initiatorDomains.isEmpty()) cond.insert(QStringLiteral("initiatorDomains"), QJsonArray::fromStringList(rule.initiatorDomains));

        QJsonObject obj;
        obj.insert(QStringLiteral("id"), rule.id);
        obj.insert(QStringLiteral("priority"), rule.priority);
        obj.insert(QStringLiteral("action"), action);
        obj.insert(QStringLiteral("condition"), cond);
        arr.append(obj);
    }
    return arr;
}

bool DnrEngine::matchesUrlFilter(const QString &urlFilter, const QString &url, bool caseSensitive)
{
    if (urlFilter.isEmpty())
        return true;

    const QRegularExpression::PatternOptions opts = caseSensitive
        ? QRegularExpression::NoPatternOption
        : QRegularExpression::CaseInsensitiveOption;
    const QRegularExpression re(compileUrlFilterRegex(urlFilter), opts);
    return re.isValid() && re.match(url).hasMatch();
}

bool DnrEngine::domainMatchesList(const QString &host, const QStringList &domains)
{
    if (host.isEmpty())
        return false;
    const QString lower = host.toLower();
    for (const QString &d : domains) {
        const QString dl = d.toLower();
        if (lower == dl || lower.endsWith(QLatin1Char('.') + dl))
            return true;
    }
    return false;
}

bool DnrEngine::ruleMatches(const DnrRule &rule, const QString &urlStr, const QString &reqHost,
                            const QString &initHost, const QString &resourceType)
{
    if (!rule.resourceTypes.isEmpty() && !rule.resourceTypes.contains(resourceType))
        return false;
    if (!rule.requestDomains.isEmpty() && !domainMatchesList(reqHost, rule.requestDomains))
        return false;
    if (!rule.excludedRequestDomains.isEmpty() && domainMatchesList(reqHost, rule.excludedRequestDomains))
        return false;
    if (!rule.initiatorDomains.isEmpty() && !domainMatchesList(initHost, rule.initiatorDomains))
        return false;
    if (!rule.excludedInitiatorDomains.isEmpty() && domainMatchesList(initHost, rule.excludedInitiatorDomains))
        return false;
    if (!rule.urlFilter.isEmpty() && !matchesUrlFilter(rule.urlFilter, urlStr, rule.isUrlFilterCaseSensitive))
        return false;
    if (!rule.regexFilter.isEmpty()) {
        const QRegularExpression::PatternOptions opts = rule.isUrlFilterCaseSensitive
            ? QRegularExpression::NoPatternOption
            : QRegularExpression::CaseInsensitiveOption;
        const QRegularExpression re(rule.regexFilter, opts);
        if (!re.isValid() || !re.match(urlStr).hasMatch())
            return false;
    }
    return true;
}

void DnrEngine::setExtensionStaticRules(const QString &extensionId, const QVector<DnrRule> &rules)
{
    QMutexLocker lock(&m_mutex);
    if (rules.isEmpty())
        m_staticRules.remove(extensionId);
    else
        m_staticRules.insert(extensionId, rules);
    rebuildSortedLocked();
}

void DnrEngine::setExtensionDynamicRules(const QString &extensionId, const QVector<DnrRule> &rules)
{
    QMutexLocker lock(&m_mutex);
    if (rules.isEmpty())
        m_dynamicRules.remove(extensionId);
    else
        m_dynamicRules.insert(extensionId, rules);
    rebuildSortedLocked();
}

QVector<DnrRule> DnrEngine::dynamicRulesForExtension(const QString &extensionId) const
{
    QMutexLocker lock(&m_mutex);
    return m_dynamicRules.value(extensionId);
}

void DnrEngine::clearExtension(const QString &extensionId)
{
    QMutexLocker lock(&m_mutex);
    m_staticRules.remove(extensionId);
    m_dynamicRules.remove(extensionId);
    rebuildSortedLocked();
}

void DnrEngine::rebuildSortedLocked()
{
    m_sortedRules.clear();
    for (const auto &vec : m_staticRules)
        m_sortedRules.append(vec);
    for (const auto &vec : m_dynamicRules)
        m_sortedRules.append(vec);

    std::stable_sort(m_sortedRules.begin(), m_sortedRules.end(), [](const DnrRule &a, const DnrRule &b) {
        if (a.priority != b.priority)
            return a.priority > b.priority;
        return actionRank(a.actionType) > actionRank(b.actionType);
    });
}

DnrEngine::EvalResult DnrEngine::evaluate(const QUrl &url, const QUrl &initiator, const QString &resourceType) const
{
    QMutexLocker lock(&m_mutex);
    if (m_sortedRules.isEmpty())
        return {};

    const QString urlStr = url.toString();
    const QString reqHost = url.host();
    const QString initHost = initiator.host();

    EvalResult res;
    for (const DnrRule &rule : m_sortedRules) {
        if (!ruleMatches(rule, urlStr, reqHost, initHost, resourceType))
            continue;
        res.matched = true;
        res.actionType = rule.actionType;
        res.redirectUrl = rule.redirectUrl;
        res.requestHeaders = rule.requestHeaders;
        return res;
    }
    return {};
}
