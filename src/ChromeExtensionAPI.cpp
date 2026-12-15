#include "ChromeExtensionAPI.h"
#include "DnrEngine.h"

#include <QDateTime>
#include <QSettings>
#include <QTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QJsonValue>
#include <QRegularExpression>
#include <QUrl>
#include <QWebEngineCookieStore>
#include <algorithm>

ChromeExtensionAPI::ChromeExtensionAPI(QObject *parent)
    : QObject(parent)
{
}

void ChromeExtensionAPI::setPermissionLookup(std::function<QStringList(const QString &)> fn)
{
    m_permissionLookup = std::move(fn);
}

void ChromeExtensionAPI::setHostPermissionLookup(std::function<QStringList(const QString &)> fn)
{
    m_hostPermissionLookup = std::move(fn);
}

void ChromeExtensionAPI::setTabsProvider(std::function<QString()> fn)
{
    m_tabsProvider = std::move(fn);
}

void ChromeExtensionAPI::setTabController(std::function<int(const QString &, bool)> createFn,
                                           std::function<bool(int, const QString &)> updateFn,
                                           std::function<bool(int)> removeFn)
{
    m_tabCreate = std::move(createFn);
    m_tabUpdate = std::move(updateFn);
    m_tabRemove = std::move(removeFn);
}

void ChromeExtensionAPI::setTabUrlLookup(std::function<QString(int)> fn)
{
    m_tabUrlLookup = std::move(fn);
}

void ChromeExtensionAPI::setScriptRunner(
    std::function<bool(int, const QString &, std::function<void(const QString &)>)> fn)
{
    m_scriptRunner = std::move(fn);
}

void ChromeExtensionAPI::setDnrEngine(DnrEngine *engine)
{
    m_dnrEngine = engine;
}

void ChromeExtensionAPI::setCookieStore(QWebEngineCookieStore *store)
{
    m_cookieStore = store;
    m_cookies.clear();
    if (!m_cookieStore)
        return;

    connect(m_cookieStore, &QWebEngineCookieStore::cookieAdded, this,
            [this](const QNetworkCookie &cookie) {
                for (int i = 0; i < m_cookies.size(); ++i) {
                    if (m_cookies.at(i).hasSameIdentifier(cookie)) {
                        m_cookies[i] = cookie;
                        return;
                    }
                }
                m_cookies.append(cookie);
            });
    connect(m_cookieStore, &QWebEngineCookieStore::cookieRemoved, this,
            [this](const QNetworkCookie &cookie) {
                m_cookies.erase(
                    std::remove_if(m_cookies.begin(), m_cookies.end(),
                                   [&](const QNetworkCookie &c) { return c.hasSameIdentifier(cookie); }),
                    m_cookies.end());
            });
    m_cookieStore->loadAllCookies();
}

void ChromeExtensionAPI::clearExtensionState(const QString &extensionId)
{
    alarmsClearAll(extensionId);
    m_sessionStorage.remove(extensionId);
    contextMenusRemoveAll(extensionId);
    if (m_dnrEngine)
        m_dnrEngine->clearExtension(extensionId);
}

// --- storage -----------------------------------------------------------

QString ChromeExtensionAPI::storageGroup(const QString &extensionId, const QString & /*area*/) const
{
    // Sanitize: extensionId is derived from a folder name, but never trust
    // it blindly when it ends up in a QSettings key path.
    QString safe = extensionId;
    safe.replace('/', '_').replace('\\', '_');
    return "webextensions/" + safe + "/storage";
}

QString ChromeExtensionAPI::storageGet(const QString &extensionId, const QString &area,
                                        const QString &keysJson) const
{
    QStringList wanted;
    const QJsonDocument keysDoc = QJsonDocument::fromJson(keysJson.toUtf8());
    const bool wantAll = !keysDoc.isArray();
    if (!wantAll) {
        for (const QJsonValue &v : keysDoc.array())
            wanted << v.toString();
    }

    QJsonObject result;

    if (area == "session") {
        const QHash<QString, QString> store = m_sessionStorage.value(extensionId);
        const QStringList keys = wantAll ? store.keys() : wanted;
        for (const QString &key : keys) {
            if (!store.contains(key))
                continue;
            const QJsonDocument envelope = QJsonDocument::fromJson(store.value(key).toUtf8());
            if (envelope.isObject())
                result.insert(key, envelope.object().value("v"));
        }
    } else {
        QSettings settings;
        settings.beginGroup(storageGroup(extensionId, area));
        const QStringList allKeys = settings.childKeys();
        const QStringList keys = wantAll ? allKeys : wanted;
        for (const QString &key : keys) {
            if (!allKeys.contains(key))
                continue;
            // Every stored value is wrapped as {"v": <original value>} (see
            // storageSet) so scalars, arrays, objects, and booleans all
            // round-trip through QSettings without ambiguity.
            const QString raw = settings.value(key).toString();
            const QJsonDocument envelope = QJsonDocument::fromJson(raw.toUtf8());
            if (envelope.isObject())
                result.insert(key, envelope.object().value("v"));
        }
        settings.endGroup();
    }

    return QString::fromUtf8(QJsonDocument(result).toJson(QJsonDocument::Compact));
}

void ChromeExtensionAPI::storageSet(const QString &extensionId, const QString &area,
                                     const QString &itemsJson)
{
    const QJsonDocument doc = QJsonDocument::fromJson(itemsJson.toUtf8());
    if (!doc.isObject())
        return;
    const QJsonObject obj = doc.object();

    if (area == "session") {
        QHash<QString, QString> &store = m_sessionStorage[extensionId];
        for (auto it = obj.begin(); it != obj.end(); ++it) {
            QJsonObject envelope;
            envelope.insert("v", it.value());
            store.insert(it.key(), QString::fromUtf8(QJsonDocument(envelope).toJson(QJsonDocument::Compact)));
        }
        return;
    }

    QSettings settings;
    settings.beginGroup(storageGroup(extensionId, area));
    for (auto it = obj.begin(); it != obj.end(); ++it) {
        // Wrap every value as {"v": <value>} regardless of type, so a
        // scalar like `5` and an array like `[5]` can never be confused
        // when read back (see storageGet).
        QJsonObject envelope;
        envelope.insert("v", it.value());
        settings.setValue(it.key(), QString::fromUtf8(QJsonDocument(envelope).toJson(QJsonDocument::Compact)));
    }
    settings.endGroup();
}

void ChromeExtensionAPI::storageRemove(const QString &extensionId, const QString &area,
                                        const QString &keysJson)
{
    const QJsonDocument doc = QJsonDocument::fromJson(keysJson.toUtf8());
    if (!doc.isArray())
        return;

    if (area == "session") {
        QHash<QString, QString> &store = m_sessionStorage[extensionId];
        for (const QJsonValue &v : doc.array())
            store.remove(v.toString());
        return;
    }

    QSettings settings;
    settings.beginGroup(storageGroup(extensionId, area));
    for (const QJsonValue &v : doc.array())
        settings.remove(v.toString());
    settings.endGroup();
}

void ChromeExtensionAPI::storageClear(const QString &extensionId, const QString &area)
{
    if (area == "session") {
        m_sessionStorage.remove(extensionId);
        return;
    }

    QSettings settings;
    settings.beginGroup(storageGroup(extensionId, area));
    settings.remove(""); // removes every key under this group
    settings.endGroup();
}

// --- runtime messaging ---------------------------------------------------

void ChromeExtensionAPI::runtimeSendMessage(const QString &extensionId, const QString &senderContextId,
                                             const QString &messageJson)
{
    emit messageReceived(extensionId, senderContextId, messageJson);
}

void ChromeExtensionAPI::runtimeSendMessageWithId(const QString &extensionId, const QString &senderContextId,
                                                   const QString &requestId, const QString &messageJson)
{
    emit messageReceivedWithId(extensionId, senderContextId, requestId, messageJson);
}

void ChromeExtensionAPI::runtimeSendResponse(const QString &extensionId, const QString &requestId,
                                              const QString &responseJson)
{
    emit messageResponse(extensionId, requestId, responseJson);
}

// --- permissions ---------------------------------------------------------

bool ChromeExtensionAPI::hasPermission(const QString &extensionId, const QString &permission) const
{
    if (!m_permissionLookup)
        return false;
    return m_permissionLookup(extensionId).contains(permission);
}

// Chrome match-pattern matching: scheme://host/path with "*" wildcards and
// the "<all_urls>" shorthand. Mirrored from chrome-api-shim.js's
// __lbExtPatternTest so host-permission checks are enforced the same way
// on both sides — JS gates what's *offered*, this gates what's actually
// *allowed*, and the two need to agree.
bool ChromeExtensionAPI::urlMatchesPattern(const QString &pattern, const QString &url)
{
    if (pattern == QLatin1String("<all_urls>")) {
        static const QRegularExpression schemeRe(QStringLiteral("^(https?|file|ftp):"));
        return schemeRe.match(url).hasMatch();
    }

    static const QRegularExpression patternRe(
        QStringLiteral("^(\\*|https?|file|ftp)://(\\*|(?:\\*\\.)?[^/]+)(/.*)$"));
    const QRegularExpressionMatch pm = patternRe.match(pattern);
    if (!pm.hasMatch())
        return false;
    const QString scheme = pm.captured(1);
    const QString host = pm.captured(2);
    const QString path = pm.captured(3);

    static const QRegularExpression urlRe(QStringLiteral("^([a-zA-Z]+)://([^/]*)(/.*)?$"));
    const QRegularExpressionMatch um = urlRe.match(url);
    if (!um.hasMatch())
        return false;
    const QString uScheme = um.captured(1);
    const QString uHost = um.captured(2);
    QString uPath = um.captured(3);
    if (uPath.isEmpty())
        uPath = "/";

    if (scheme != "*" && scheme.compare(uScheme, Qt::CaseInsensitive) != 0)
        return false;

    if (host != "*") {
        if (host.startsWith("*.")) {
            const QString base = host.mid(2);
            if (uHost != base && !uHost.endsWith("." + base))
                return false;
        } else if (host != uHost) {
            return false;
        }
    }

    QStringList escapedParts;
    for (const QString &part : path.split('*'))
        escapedParts << QRegularExpression::escape(part);
    const QRegularExpression pathRe("^" + escapedParts.join(".*") + "$");
    return pathRe.match(uPath).hasMatch();
}

bool ChromeExtensionAPI::hasHostPermission(const QString &extensionId, const QString &url) const
{
    if (!m_hostPermissionLookup)
        return false;
    const QStringList patterns = m_hostPermissionLookup(extensionId);
    return std::any_of(patterns.begin(), patterns.end(), [&url](const QString &pattern) {
        return urlMatchesPattern(pattern, url);
    });
}

// --- tabs ------------------------------------------------------------------

QString ChromeExtensionAPI::tabsQuery(const QString & /*extensionId*/) const
{
    // Query filters (active/currentWindow/url/...) aren't implemented —
    // callers get every open tab back and filter client-side. Real
    // per-extension "tabs" permission gating happens both here (see the
    // other tabs* methods) and by chrome-api-shim.js simply not exposing
    // chrome.tabs at all when the manifest lacks the permission.
    if (!m_tabsProvider)
        return "[]";
    return m_tabsProvider();
}

int ChromeExtensionAPI::tabsCreate(const QString &extensionId, const QString &url, bool active)
{
    if (!hasPermission(extensionId, "tabs") || !m_tabCreate)
        return -1;
    return m_tabCreate(url, active);
}

bool ChromeExtensionAPI::tabsUpdate(const QString &extensionId, int tabId, const QString &url)
{
    if (!hasPermission(extensionId, "tabs") || !m_tabUpdate)
        return false;
    return m_tabUpdate(tabId, url);
}

bool ChromeExtensionAPI::tabsRemove(const QString &extensionId, int tabId)
{
    if (!hasPermission(extensionId, "tabs") || !m_tabRemove)
        return false;
    return m_tabRemove(tabId);
}

// --- scripting ---------------------------------------------------------

void ChromeExtensionAPI::scriptingExecute(const QString &extensionId, const QString &contextId,
                                           int tabId, const QString &code, const QString &requestId)
{
    bool allowed = hasPermission(extensionId, "scripting") && m_scriptRunner;
    if (allowed) {
        const QString tabUrl = m_tabUrlLookup ? m_tabUrlLookup(tabId) : QString();
        allowed = hasPermission(extensionId, "activeTab")
                  || (!tabUrl.isEmpty() && hasHostPermission(extensionId, tabUrl));
    }

    if (!allowed) {
        emit scriptExecuted(extensionId, contextId, requestId, QStringLiteral("{\"error\":\"not permitted\"}"));
        return;
    }

    const QString id = extensionId; // captured by value: lambda may outlive this call
    m_scriptRunner(tabId, code, [this, id, contextId, requestId](const QString &resultJson) {
        emit scriptExecuted(id, contextId, requestId, resultJson);
    });
}

// --- alarms --------------------------------------------------------------

void ChromeExtensionAPI::alarmsCreate(const QString &extensionId, const QString &name,
                                       double delayInMinutes, double periodInMinutes)
{
    if (!hasPermission(extensionId, "alarms"))
        return;

    alarmsClear(extensionId, name); // replaces any existing alarm of the same name, like Chrome

    QTimer *timer = new QTimer(this);
    timer->setSingleShot(true);

    connect(timer, &QTimer::timeout, this, [this, extensionId, name]() {
        emit alarmFired(extensionId, name);
        auto extIt = m_alarms.find(extensionId);
        if (extIt == m_alarms.end())
            return;
        auto entryIt = extIt->find(name);
        if (entryIt == extIt->end())
            return;
        if (entryIt->periodInMinutes > 0.0) {
            entryIt->timer->start(static_cast<int>((std::max)(1.0, entryIt->periodInMinutes) * 60000.0));
        } else {
            entryIt->timer->deleteLater();
            extIt->remove(name);
        }
    });

    m_alarms[extensionId].insert(name, AlarmEntry{timer, periodInMinutes});
    timer->start(static_cast<int>((std::max)(0.0, delayInMinutes) * 60000.0));
}

void ChromeExtensionAPI::alarmsClear(const QString &extensionId, const QString &name)
{
    auto extIt = m_alarms.find(extensionId);
    if (extIt == m_alarms.end())
        return;
    auto entryIt = extIt->find(name);
    if (entryIt == extIt->end())
        return;
    entryIt->timer->stop();
    entryIt->timer->deleteLater();
    extIt->remove(name);
}

void ChromeExtensionAPI::alarmsClearAll(const QString &extensionId)
{
    auto extIt = m_alarms.find(extensionId);
    if (extIt == m_alarms.end())
        return;
    for (AlarmEntry &entry : extIt.value()) {
        entry.timer->stop();
        entry.timer->deleteLater();
    }
    m_alarms.remove(extensionId);
}

QString ChromeExtensionAPI::alarmsGetAll(const QString &extensionId) const
{
    QJsonArray arr;
    const auto extIt = m_alarms.find(extensionId);
    if (extIt != m_alarms.end()) {
        for (auto nameIt = extIt->begin(); nameIt != extIt->end(); ++nameIt) {
            QJsonObject o;
            o["name"] = nameIt.key();
            o["periodInMinutes"] = nameIt->periodInMinutes;
            arr.append(o);
        }
    }
    return QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact));
}

// --- action ----------------------------------------------------------------

void ChromeExtensionAPI::actionSetBadgeText(const QString &extensionId, const QString &text)
{
    m_badgeText[extensionId] = text;
    emit badgeChanged(extensionId, text, m_badgeColor.value(extensionId));
}

void ChromeExtensionAPI::actionSetBadgeBackgroundColor(const QString &extensionId, const QString &color)
{
    m_badgeColor[extensionId] = color;
    emit badgeChanged(extensionId, m_badgeText.value(extensionId), color);
}

void ChromeExtensionAPI::actionSetTitle(const QString &extensionId, const QString &title)
{
    emit titleChanged(extensionId, title);
}

void ChromeExtensionAPI::notifyActionClicked(const QString &extensionId, int tabId)
{
    emit actionClicked(extensionId, tabId);
}

void ChromeExtensionAPI::notificationsCreate(const QString &extensionId,
                                             const QString &notificationId,
                                             const QString &title,
                                             const QString &message)
{
    if (!hasPermission(extensionId, QStringLiteral("notifications")))
        return;
    emit notificationRequested(extensionId, notificationId, title, message);
}

bool ChromeExtensionAPI::dnrUpdateDynamicRules(const QString &extensionId,
                                                const QString &removeRuleIdsJson,
                                                const QString &addRulesJson)
{
    if (!m_dnrEngine)
        return false;
    if (!hasPermission(extensionId, QStringLiteral("declarativeNetRequest"))
        && !hasPermission(extensionId, QStringLiteral("declarativeNetRequestWithHostAccess"))) {
        return false;
    }

    QVector<DnrRule> current = m_dnrEngine->dynamicRulesForExtension(extensionId);
    const QJsonDocument removeDoc = QJsonDocument::fromJson(removeRuleIdsJson.toUtf8());
    if (removeDoc.isArray()) {
        QSet<int> toRemove;
        for (const QJsonValue &v : removeDoc.array())
            toRemove.insert(v.toInt());
        current.erase(std::remove_if(current.begin(), current.end(),
                                     [&](const DnrRule &r) { return toRemove.contains(r.id); }),
                      current.end());
    }

    const QVector<DnrRule> added = DnrEngine::parseRulesJson(addRulesJson.toUtf8());
    QSet<int> addedIds;
    for (const DnrRule &r : added)
        addedIds.insert(r.id);
    current.erase(std::remove_if(current.begin(), current.end(),
                                 [&](const DnrRule &r) { return addedIds.contains(r.id); }),
                  current.end());
    current.append(added);

    m_dnrEngine->setExtensionDynamicRules(extensionId, current);
    return true;
}

QString ChromeExtensionAPI::dnrGetDynamicRules(const QString &extensionId) const
{
    if (!m_dnrEngine)
        return QStringLiteral("[]");
    if (!hasPermission(extensionId, QStringLiteral("declarativeNetRequest"))
        && !hasPermission(extensionId, QStringLiteral("declarativeNetRequestWithHostAccess"))) {
        return QStringLiteral("[]");
    }
    return QString::fromUtf8(QJsonDocument(DnrEngine::rulesToJson(m_dnrEngine->dynamicRulesForExtension(extensionId)))
                                 .toJson(QJsonDocument::Compact));
}

// --- cookies ---------------------------------------------------------------

static QJsonObject cookieToJson(const QNetworkCookie &c)
{
    QJsonObject o;
    o.insert(QStringLiteral("name"), QString::fromUtf8(c.name()));
    o.insert(QStringLiteral("value"), QString::fromUtf8(c.value()));
    o.insert(QStringLiteral("domain"), c.domain());
    o.insert(QStringLiteral("hostOnly"), !c.domain().startsWith(QLatin1Char('.')));
    o.insert(QStringLiteral("path"), c.path());
    o.insert(QStringLiteral("secure"), c.isSecure());
    o.insert(QStringLiteral("httpOnly"), c.isHttpOnly());
    o.insert(QStringLiteral("session"), c.isSessionCookie());
    if (!c.isSessionCookie() && c.expirationDate().isValid())
        o.insert(QStringLiteral("expirationDate"), double(c.expirationDate().toSecsSinceEpoch()));
    return o;
}

static bool cookieDomainMatches(const QString &cookieDomain, const QString &host)
{
    const QString cd = cookieDomain.toLower();
    const QString h = host.toLower();
    if (cd.startsWith(QLatin1Char('.'))) {
        const QString base = cd.mid(1);
        return h == base || h.endsWith(cd);
    }
    return h == cd;
}

QString ChromeExtensionAPI::cookiesGetAll(const QString &extensionId, const QString &detailsJson) const
{
    if (!hasPermission(extensionId, QStringLiteral("cookies")))
        return QStringLiteral("[]");

    const QJsonObject details = QJsonDocument::fromJson(detailsJson.toUtf8()).object();
    const QString filterUrl = details.value(QStringLiteral("url")).toString();
    const QString filterName = details.value(QStringLiteral("name")).toString();
    const QString filterDomain = details.value(QStringLiteral("domain")).toString();
    const QString filterPath = details.value(QStringLiteral("path")).toString();
    const bool hasSecure = details.contains(QStringLiteral("secure"));
    const bool filterSecure = details.value(QStringLiteral("secure")).toBool();
    const bool hasSession = details.contains(QStringLiteral("session"));
    const bool filterSession = details.value(QStringLiteral("session")).toBool();

    QUrl parsedUrl;
    if (!filterUrl.isEmpty()) {
        if (!hasHostPermission(extensionId, filterUrl))
            return QStringLiteral("[]");
        parsedUrl = QUrl(filterUrl);
    }

    QJsonArray arr;
    for (const QNetworkCookie &c : m_cookies) {
        if (!filterName.isEmpty() && QString::fromUtf8(c.name()) != filterName)
            continue;
        if (!filterDomain.isEmpty() && !cookieDomainMatches(c.domain(), filterDomain))
            continue;
        if (!filterPath.isEmpty() && c.path() != filterPath)
            continue;
        if (hasSecure && c.isSecure() != filterSecure)
            continue;
        if (hasSession && c.isSessionCookie() != filterSession)
            continue;
        if (parsedUrl.isValid()) {
            if (!cookieDomainMatches(c.domain(), parsedUrl.host()))
                continue;
            const QString reqPath = parsedUrl.path().isEmpty() ? QStringLiteral("/") : parsedUrl.path();
            if (!c.path().isEmpty() && !reqPath.startsWith(c.path()))
                continue;
            if (c.isSecure() && parsedUrl.scheme() != QLatin1String("https"))
                continue;
        } else {
            const QString scheme = c.isSecure() ? QStringLiteral("https://") : QStringLiteral("http://");
            const QString host = c.domain().startsWith(QLatin1Char('.')) ? c.domain().mid(1) : c.domain();
            if (!hasHostPermission(extensionId, scheme + host + QStringLiteral("/")))
                continue;
        }
        arr.append(cookieToJson(c));
    }
    return QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact));
}

QString ChromeExtensionAPI::cookiesGet(const QString &extensionId, const QString &detailsJson) const
{
    const QJsonArray arr = QJsonDocument::fromJson(cookiesGetAll(extensionId, detailsJson).toUtf8()).array();
    if (arr.isEmpty())
        return QStringLiteral("null");
    return QString::fromUtf8(QJsonDocument(arr.first().toObject()).toJson(QJsonDocument::Compact));
}

QString ChromeExtensionAPI::cookiesSet(const QString &extensionId, const QString &detailsJson)
{
    if (!m_cookieStore || !hasPermission(extensionId, QStringLiteral("cookies")))
        return QStringLiteral("null");

    const QJsonObject d = QJsonDocument::fromJson(detailsJson.toUtf8()).object();
    const QString urlStr = d.value(QStringLiteral("url")).toString();
    const QUrl url(urlStr);
    if (!url.isValid() || !hasHostPermission(extensionId, urlStr))
        return QStringLiteral("null");

    QNetworkCookie cookie(d.value(QStringLiteral("name")).toString().toUtf8(),
                          d.value(QStringLiteral("value")).toString().toUtf8());
    const QString domain = d.value(QStringLiteral("domain")).toString();
    cookie.setDomain(domain.isEmpty() ? url.host() : domain);
    const QString path = d.value(QStringLiteral("path")).toString();
    cookie.setPath(path.isEmpty() ? QStringLiteral("/") : path);
    cookie.setSecure(d.value(QStringLiteral("secure")).toBool(url.scheme() == QLatin1String("https")));
    cookie.setHttpOnly(d.value(QStringLiteral("httpOnly")).toBool(false));
    if (d.contains(QStringLiteral("expirationDate"))) {
        const qint64 secs = qint64(d.value(QStringLiteral("expirationDate")).toDouble());
        cookie.setExpirationDate(QDateTime::fromSecsSinceEpoch(secs));
    }

    m_cookieStore->setCookie(cookie, url);
    return QString::fromUtf8(QJsonDocument(cookieToJson(cookie)).toJson(QJsonDocument::Compact));
}

QString ChromeExtensionAPI::cookiesRemove(const QString &extensionId, const QString &detailsJson)
{
    if (!m_cookieStore || !hasPermission(extensionId, QStringLiteral("cookies")))
        return QStringLiteral("null");

    const QJsonObject d = QJsonDocument::fromJson(detailsJson.toUtf8()).object();
    const QString urlStr = d.value(QStringLiteral("url")).toString();
    const QString name = d.value(QStringLiteral("name")).toString();
    const QUrl url(urlStr);
    if (!url.isValid() || name.isEmpty() || !hasHostPermission(extensionId, urlStr))
        return QStringLiteral("null");

    for (const QNetworkCookie &c : m_cookies) {
        if (QString::fromUtf8(c.name()) == name && cookieDomainMatches(c.domain(), url.host())) {
            m_cookieStore->deleteCookie(c, url);
            QJsonObject out;
            out.insert(QStringLiteral("url"), urlStr);
            out.insert(QStringLiteral("name"), name);
            return QString::fromUtf8(QJsonDocument(out).toJson(QJsonDocument::Compact));
        }
    }
    return QStringLiteral("null");
}

// --- contextMenus ----------------------------------------------------------

void ChromeExtensionAPI::contextMenusCreate(const QString &extensionId, const QString &id,
                                              const QString &title, const QString &contextsJson)
{
    if (!hasPermission(extensionId, QStringLiteral("contextMenus")) || id.isEmpty() || title.isEmpty())
        return;

    contextMenusRemove(extensionId, id);
    ContextMenuEntry entry;
    entry.extensionId = extensionId;
    entry.id = id;
    entry.title = title;
    const QJsonArray arr = QJsonDocument::fromJson(contextsJson.toUtf8()).array();
    for (const QJsonValue &v : arr) {
        if (v.isString())
            entry.contexts.append(v.toString());
    }
    if (entry.contexts.isEmpty())
        entry.contexts << QStringLiteral("page");
    m_contextMenus.append(entry);
}

void ChromeExtensionAPI::contextMenusRemove(const QString &extensionId, const QString &id)
{
    m_contextMenus.erase(
        std::remove_if(m_contextMenus.begin(), m_contextMenus.end(),
                       [&](const ContextMenuEntry &e) {
                           return e.extensionId == extensionId && e.id == id;
                       }),
        m_contextMenus.end());
}

void ChromeExtensionAPI::contextMenusRemoveAll(const QString &extensionId)
{
    m_contextMenus.erase(
        std::remove_if(m_contextMenus.begin(), m_contextMenus.end(),
                       [&](const ContextMenuEntry &e) { return e.extensionId == extensionId; }),
        m_contextMenus.end());
}

QList<ChromeExtensionAPI::ContextMenuEntry> ChromeExtensionAPI::contextMenusForContexts(
    const QStringList &activeContexts) const
{
    QList<ContextMenuEntry> out;
    for (const ContextMenuEntry &e : m_contextMenus) {
        if (e.contexts.contains(QStringLiteral("all"))) {
            out.append(e);
            continue;
        }
        for (const QString &ctx : activeContexts) {
            if (e.contexts.contains(ctx)) {
                out.append(e);
                break;
            }
        }
    }
    return out;
}

void ChromeExtensionAPI::notifyContextMenuClicked(const QString &extensionId,
                                                  const QString &menuItemId,
                                                  const QString &infoJson)
{
    emit contextMenuClicked(extensionId, menuItemId, infoJson);
}

void ChromeExtensionAPI::notifyWebNavigation(const QString &eventName, const QString &detailsJson)
{
    emit webNavigationEvent(eventName, detailsJson);
}
