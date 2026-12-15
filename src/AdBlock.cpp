#include "AdBlock.h"
#include "BrowserResources.h"

AdBlockInterceptor::AdBlockInterceptor(QObject *parent)
    : QWebEngineUrlRequestInterceptor(parent), m_enabled(true), m_blockedCount(0) {
    m_adDomains = BrowserResources::getTrackingDomains();

    static const QSet<QString> extraAdDomains = {
        "doubleclick.net", "googlesyndication.com", "googleadservices.com",
        "adservice.google.com", "adnxs.com", "advertising.com", "adsafeprotected.com",
        "moatads.com", "scorecardresearch.com", "outbrain.com", "taboola.com",
        "criteo.com", "criteo.net", "rubiconproject.com", "pubmatic.com", "openx.net",
        "adform.net", "amazon-adsystem.com", "media.net", "adsrvr.org", "bidswitch.net",
        "casalemedia.com", "yieldmo.com", "3lift.com", "sharethrough.com", "adroll.com",
        "teads.tv", "spotxchange.com", "smartadserver.com", "gumgum.com"
    };
    m_adDomains.unite(extraAdDomains);

    m_adPathPatterns = {
        "/pagead/", "/api/stats/ads", "ptracking", "/doubleclick/", "/adservice/"
    };
}

void AdBlockInterceptor::resetCount() {
    QMutexLocker locker(&m_mutex);
    m_blockedCount = 0;
    emit blockedCountChanged(m_blockedCount);
}

bool AdBlockInterceptor::shouldBlock(const QUrl &url) const {
    QString host = url.host().toLower();
    QString path = url.path().toLower();

    // Check host suffix against domain list
    for (const QString &domain : m_adDomains) {
        if (host == domain || host.endsWith("." + domain)) {
            return true;
        }
    }

    // Check common ad paths
    for (const QString &pattern : m_adPathPatterns) {
        if (path.contains(pattern)) {
            return true;
        }
    }

    return false;
}

namespace {
QString resourceTypeName(QWebEngineUrlRequestInfo::ResourceType type)
{
    switch (type) {
    case QWebEngineUrlRequestInfo::ResourceTypeMainFrame: return QStringLiteral("main_frame");
    case QWebEngineUrlRequestInfo::ResourceTypeSubFrame: return QStringLiteral("sub_frame");
    case QWebEngineUrlRequestInfo::ResourceTypeStylesheet: return QStringLiteral("stylesheet");
    case QWebEngineUrlRequestInfo::ResourceTypeScript: return QStringLiteral("script");
    case QWebEngineUrlRequestInfo::ResourceTypeImage: return QStringLiteral("image");
    case QWebEngineUrlRequestInfo::ResourceTypeFontResource: return QStringLiteral("font");
    case QWebEngineUrlRequestInfo::ResourceTypeSubResource: return QStringLiteral("other");
    case QWebEngineUrlRequestInfo::ResourceTypeObject: return QStringLiteral("object");
    case QWebEngineUrlRequestInfo::ResourceTypeMedia: return QStringLiteral("media");
    case QWebEngineUrlRequestInfo::ResourceTypeXhr: return QStringLiteral("xmlhttprequest");
    case QWebEngineUrlRequestInfo::ResourceTypePing: return QStringLiteral("ping");
    case QWebEngineUrlRequestInfo::ResourceTypeWebSocket: return QStringLiteral("websocket");
    default: return QStringLiteral("other");
    }
}
}

void AdBlockInterceptor::interceptRequest(QWebEngineUrlRequestInfo &info) {
    const QUrl url = info.requestUrl();
    const DnrEngine::EvalResult dnr = m_dnrEngine.evaluate(
        url, info.initiator(), resourceTypeName(info.resourceType()));

    if (dnr.matched) {
        if (dnr.actionType == QLatin1String("allow")) {
            return;
        }
        if (dnr.actionType == QLatin1String("block")) {
            info.block(true);
            int count = 0;
            {
                QMutexLocker locker(&m_mutex);
                m_blockedCount++;
                count = m_blockedCount;
            }
            emit blockedCountChanged(count);
            return;
        }
        if (dnr.actionType == QLatin1String("redirect") && !dnr.redirectUrl.isEmpty()) {
            info.redirect(QUrl(dnr.redirectUrl));
            return;
        }
        if (dnr.actionType == QLatin1String("modifyHeaders")) {
            for (const DnrHeaderOp &op : dnr.requestHeaders) {
                if (op.operation == QLatin1String("set"))
                    info.setHttpHeader(op.header.toUtf8(), op.value.toUtf8());
                else if (op.operation == QLatin1String("remove"))
                    info.setHttpHeader(op.header.toUtf8(), QByteArray());
            }
        }
    }

    if (!m_enabled) return;

    if (shouldBlock(url)) {
        info.block(true);

        int count = 0;
        {
            QMutexLocker locker(&m_mutex);
            m_blockedCount++;
            count = m_blockedCount;
        }
        emit blockedCountChanged(count);
    }
}
