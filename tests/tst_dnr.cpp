#include "DnrEngine.h"

#include <QUrl>
#include <QtTest>

class TestDnrEngine : public QObject
{
    Q_OBJECT

private slots:
    void matchesUrlFilterPatterns();
    void blocksAndAllowsByPriority();
    void filtersByResourceTypeAndDomain();
    void redirectsAndModifiesHeaders();
    void dynamicRulesReplaceAndRemove();
};

void TestDnrEngine::matchesUrlFilterPatterns()
{
    QVERIFY(DnrEngine::matchesUrlFilter("||doubleclick.net^", "https://ad.doubleclick.net/pixel.js", false));
    QVERIFY(DnrEngine::matchesUrlFilter("||doubleclick.net^", "https://doubleclick.net", false));
    QVERIFY(!DnrEngine::matchesUrlFilter("||doubleclick.net^", "https://notdoubleclick.net/a", false));
    QVERIFY(DnrEngine::matchesUrlFilter("|https://example.com/api/*", "https://example.com/api/v1/user", false));
    QVERIFY(!DnrEngine::matchesUrlFilter("|https://example.com/api/*", "http://example.com/api/v1/user", false));
}

void TestDnrEngine::blocksAndAllowsByPriority()
{
    const QByteArray json = R"([
        {
            "id": 1,
            "priority": 1,
            "action": { "type": "block" },
            "condition": { "urlFilter": "||ads.example.com^" }
        },
        {
            "id": 2,
            "priority": 2,
            "action": { "type": "allow" },
            "condition": { "urlFilter": "||ads.example.com/safe.js" }
        }
    ])";

    DnrEngine engine;
    engine.setExtensionStaticRules("ext1", DnrEngine::parseRulesJson(json));

    const auto blocked = engine.evaluate(QUrl("https://ads.example.com/tracker.js"), QUrl("https://site.com"), "script");
    QVERIFY(blocked.matched);
    QCOMPARE(blocked.actionType, QStringLiteral("block"));

    const auto allowed = engine.evaluate(QUrl("https://ads.example.com/safe.js"), QUrl("https://site.com"), "script");
    QVERIFY(allowed.matched);
    QCOMPARE(allowed.actionType, QStringLiteral("allow"));
}

void TestDnrEngine::filtersByResourceTypeAndDomain()
{
    const QByteArray json = R"([
        {
            "id": 10,
            "priority": 1,
            "action": { "type": "block" },
            "condition": {
                "urlFilter": "*analytics*",
                "resourceTypes": ["script", "xmlhttprequest"],
                "initiatorDomains": ["news.example.org"],
                "excludedRequestDomains": ["trusted.example.org"]
            }
        }
    ])";

    DnrEngine engine;
    engine.setExtensionStaticRules("ext1", DnrEngine::parseRulesJson(json));

    // Matches script + news.example.org
    QVERIFY(engine.evaluate(QUrl("https://cdn.example.net/analytics.js"), QUrl("https://www.news.example.org/"), "script").matched);
    // Wrong resourceType
    QVERIFY(!engine.evaluate(QUrl("https://cdn.example.net/analytics.png"), QUrl("https://www.news.example.org/"), "image").matched);
    // Wrong initiatorDomain
    QVERIFY(!engine.evaluate(QUrl("https://cdn.example.net/analytics.js"), QUrl("https://other.org/"), "script").matched);
    // Excluded requestDomain
    QVERIFY(!engine.evaluate(QUrl("https://trusted.example.org/analytics.js"), QUrl("https://news.example.org/"), "script").matched);
}

void TestDnrEngine::redirectsAndModifiesHeaders()
{
    const QByteArray json = R"([
        {
            "id": 20,
            "priority": 2,
            "action": {
                "type": "redirect",
                "redirect": { "url": "https://mirror.example.com/lib.js" }
            },
            "condition": { "urlFilter": "||oldcdn.example.com/lib.js" }
        },
        {
            "id": 21,
            "priority": 1,
            "action": {
                "type": "modifyHeaders",
                "requestHeaders": [
                    { "header": "X-Custom", "operation": "set", "value": "cloudar" }
                ]
            },
            "condition": { "urlFilter": "||api.example.com/" }
        }
    ])";

    DnrEngine engine;
    engine.setExtensionStaticRules("ext1", DnrEngine::parseRulesJson(json));

    const auto redir = engine.evaluate(QUrl("https://oldcdn.example.com/lib.js"), QUrl(), "script");
    QVERIFY(redir.matched);
    QCOMPARE(redir.actionType, QStringLiteral("redirect"));
    QCOMPARE(redir.redirectUrl, QStringLiteral("https://mirror.example.com/lib.js"));

    const auto hdr = engine.evaluate(QUrl("https://api.example.com/data"), QUrl(), "xmlhttprequest");
    QVERIFY(hdr.matched);
    QCOMPARE(hdr.actionType, QStringLiteral("modifyHeaders"));
    QCOMPARE(hdr.requestHeaders.size(), 1);
    QCOMPARE(hdr.requestHeaders.first().header, QStringLiteral("X-Custom"));
    QCOMPARE(hdr.requestHeaders.first().value, QStringLiteral("cloudar"));
}

void TestDnrEngine::dynamicRulesReplaceAndRemove()
{
    DnrEngine engine;
    const auto rules = DnrEngine::parseRulesJson(R"([
        { "id": 1, "action": { "type": "block" }, "condition": { "urlFilter": "||bad.test^" } }
    ])");
    engine.setExtensionDynamicRules("ext1", rules);
    QCOMPARE(engine.dynamicRulesForExtension("ext1").size(), 1);
    QVERIFY(engine.evaluate(QUrl("https://bad.test/a"), QUrl(), "script").matched);

    engine.clearExtension("ext1");
    QVERIFY(!engine.evaluate(QUrl("https://bad.test/a"), QUrl(), "script").matched);
}

QTEST_GUILESS_MAIN(TestDnrEngine)
#include "tst_dnr.moc"
