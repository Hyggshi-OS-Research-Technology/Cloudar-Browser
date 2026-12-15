#include "NotificationPresenter.h"

#include "NotificationToast.h"
#include "ClassicTheme.h"
#include "Language.h"
#include "PermissionStore.h"
#include "ThemeManager.h"

#include <QApplication>
#include <QFile>
#include <QHBoxLayout>
#include <QLabel>
#include <QProcess>
#include <QSettings>
#include <QStandardPaths>
#include <QSystemTrayIcon>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWebEngineNotification>
#include <QWebEngineProfile>
#include <QWidget>

namespace {

constexpr int kMaxVisible = 3;
constexpr int kMaxHistory = 50;
constexpr int kDefaultDurationSec = 6;
constexpr int kToastWidth = 320;
constexpr int kMinToastHeight = 84;
constexpr int kMargin = 16;
constexpr int kTopInset = 92; // clears title bar + toolbar + bookmark bar
constexpr int kBottomInset = 28; // clears status bar cleanly
constexpr int kSlotGap = 8;
constexpr int kMaxMessageChars = 240;

const char *kEnabledKey = "notifications/enabled";
const char *kDndKey = "notifications/doNotDisturb";
const char *kPositionKey = "notifications/position";
const char *kDurationKey = "notifications/durationSec";
const char *kOsDeliveryKey = "notifications/osDelivery";
const char *kDeliveryModeKey = "notifications/deliveryMode";

QString ensureAppNotificationIconPath()
{
    static QString cachedPath;
    if (!cachedPath.isEmpty() && QFile::exists(cachedPath))
        return cachedPath;
    const QString tmp = QStandardPaths::writableLocation(QStandardPaths::TempLocation);
    if (tmp.isEmpty())
        return QString();
    const QString dest = tmp + QStringLiteral("/cloudar-browser-notif.png");
    if (!QFile::exists(dest)) {
        QFile res(QStringLiteral(":/icon.png"));
        if (res.open(QIODevice::ReadOnly)) {
            QFile out(dest);
            if (out.open(QIODevice::WriteOnly)) {
                out.write(res.readAll());
                out.close();
            }
        }
    }
    if (QFile::exists(dest))
        cachedPath = dest;
    return cachedPath;
}

} // namespace

int NotificationPresenter::maxVisible()
{
    return kMaxVisible;
}

bool NotificationPresenter::osNotificationsSupported()
{
    if (QSystemTrayIcon::isSystemTrayAvailable() && QSystemTrayIcon::supportsMessages())
        return true;
#ifdef Q_OS_LINUX
    if (!QStandardPaths::findExecutable(QStringLiteral("notify-send")).isEmpty())
        return true;
#endif
    return false;
}

NotificationPresenter::NotificationPresenter(QObject *parent) : QObject(parent) {}

void NotificationPresenter::installOn(QWebEngineProfile *profile)
{
    if (!profile)
        return;
    profile->setNotificationPresenter(
        [this](std::unique_ptr<QWebEngineNotification> notification) {
            handle(std::move(notification));
        });
}

void NotificationPresenter::setHost(QWidget *host)
{
    m_host = host;
    // Pre-initialize the system tray icon as soon as a window exists so the OS
    // (especially Windows 10/11 Action Center) registers Cloudar before the
    // very first notification fires.
    if (m_host && osDeliveryEnabled()
        && QSystemTrayIcon::isSystemTrayAvailable() && QSystemTrayIcon::supportsMessages()) {
        ensureTrayIcon();
    }
}

void NotificationPresenter::ensureTrayIcon()
{
    if (m_trayIcon)
        return;
    if (!QSystemTrayIcon::isSystemTrayAvailable() || !QSystemTrayIcon::supportsMessages())
        return;
    m_trayIcon = new QSystemTrayIcon(QIcon(QStringLiteral(":/icon.png")), this);
    m_trayIcon->setToolTip(QStringLiteral("Cloudar Browser"));
    connect(m_trayIcon, &QSystemTrayIcon::messageClicked, this, [this]() {
        if (m_host) {
            if (m_host->isMinimized())
                m_host->showNormal();
            m_host->raise();
            m_host->activateWindow();
        }
        if (m_lastOsClick)
            m_lastOsClick();
    });
    m_trayIcon->show();
}

void NotificationPresenter::setActivateHandler(std::function<void(const QUrl &origin)> handler)
{
    m_activate = std::move(handler);
}

bool NotificationPresenter::isEnabled() const
{
    return QSettings().value(kEnabledKey, true).toBool();
}

bool NotificationPresenter::isDoNotDisturb() const
{
    return QSettings().value(kDndKey, false).toBool();
}

void NotificationPresenter::setDoNotDisturb(bool dnd)
{
    if (dnd == isDoNotDisturb())
        return;
    QSettings().setValue(kDndKey, dnd);
    emit doNotDisturbChanged(dnd);
}

QString NotificationPresenter::position() const
{
    const QString pos = QSettings().value(kPositionKey, "bottom-right").toString().trimmed().toLower();
    if (pos == "bottom-left" || pos == "top-right" || pos == "top-left")
        return pos;
    return QStringLiteral("bottom-right");
}

int NotificationPresenter::durationMs() const
{
    const int sec = qBound(2, QSettings().value(kDurationKey, kDefaultDurationSec).toInt(), 30);
    return sec * 1000;
}

QString NotificationPresenter::deliveryMode() const
{
    QSettings s;
    if (s.contains(kDeliveryModeKey)) {
        const QString mode = s.value(kDeliveryModeKey, QStringLiteral("system")).toString().trimmed().toLower();
        if (mode == QLatin1String("system") || mode == QLatin1String("both")
            || mode == QLatin1String("background") || mode == QLatin1String("in-app")) {
            return mode;
        }
    }
    return s.value(kOsDeliveryKey, true).toBool()
        ? QStringLiteral("system")
        : QStringLiteral("in-app");
}

bool NotificationPresenter::osDeliveryEnabled() const
{
    return deliveryMode() != QLatin1String("in-app");
}

int NotificationPresenter::unreadCount() const
{
    int count = 0;
    for (const NotificationEntry &e : m_history) {
        if (!e.read)
            ++count;
    }
    return count;
}

void NotificationPresenter::markAllRead()
{
    bool changed = false;
    for (NotificationEntry &e : m_history) {
        if (!e.read) {
            e.read = true;
            changed = true;
        }
    }
    if (changed)
        emit historyChanged();
}

bool NotificationPresenter::triggerHistoryEntry(int index)
{
    if (index < 0 || index >= m_history.size())
        return false;
    NotificationEntry &entry = m_history[index];
    if (!entry.read) {
        entry.read = true;
        emit historyChanged();
    }
    if (entry.onClick)
        entry.onClick();
    return true;
}

void NotificationPresenter::clearHistory()
{
    if (m_history.isEmpty())
        return;
    m_history.clear();
    emit historyChanged();
}

void NotificationPresenter::recordHistory(const NotificationEntry &entry)
{
    m_history.prepend(entry);
    if (m_history.size() > kMaxHistory)
        m_history.resize(kMaxHistory);
    emit historyChanged();
}

void NotificationPresenter::restyle()
{
    for (NotificationToast *toast : m_toasts) {
        if (toast)
            toast->restyle();
    }
    positionToasts();
}

bool NotificationPresenter::deliverOsNotification(const QString &title, const QString &message,
                                                  const QIcon &icon, std::function<void()> onClick)
{
    const QString mode = deliveryMode();
    if (mode == QLatin1String("in-app") || !osNotificationsSupported())
        return false;

    const bool windowFocused = m_host && m_host->isActiveWindow() && !m_host->isMinimized();
    if (mode == QLatin1String("background") && windowFocused)
        return false;

    m_lastOsClick = std::move(onClick);
    const QString safeTitle = title.isEmpty() ? QStringLiteral("Cloudar Browser") : title;

    if (QSystemTrayIcon::isSystemTrayAvailable() && QSystemTrayIcon::supportsMessages()) {
        ensureTrayIcon();
        if (m_trayIcon) {
            const QIcon msgIcon = icon.isNull() ? QIcon(QStringLiteral(":/icon.png")) : icon;
            // If the tray icon was just created in this tick, wait a brief moment
            // before calling showMessage so Windows/Qt registers the tray handle.
            if (!m_trayIcon->isVisible()) {
                QPointer<QSystemTrayIcon> tray(m_trayIcon);
                const int ms = durationMs();
                QTimer::singleShot(80, this, [tray, safeTitle, message, msgIcon, ms]() {
                    if (tray)
                        tray->showMessage(safeTitle, message, msgIcon, ms);
                });
            } else {
                m_trayIcon->showMessage(safeTitle, message, msgIcon, durationMs());
            }
            return true;
        }
    }

#ifdef Q_OS_LINUX
    const QString notifySend = QStandardPaths::findExecutable(QStringLiteral("notify-send"));
    if (!notifySend.isEmpty()) {
        QStringList args;
        args << QStringLiteral("-a") << QStringLiteral("Cloudar Browser")
             << QStringLiteral("-t") << QString::number(durationMs());
        const QString iconPath = ensureAppNotificationIconPath();
        if (!iconPath.isEmpty())
            args << QStringLiteral("-i") << iconPath;
        args << safeTitle;
        if (!message.isEmpty())
            args << message;
        return QProcess::startDetached(notifySend, args);
    }
#endif
    return false;
}

void NotificationPresenter::notify(const QString &title, const QString &message,
                                   const QString &source, const QIcon &icon,
                                   std::function<void()> onClick, const QUrl &origin)
{
    NotificationEntry entry;
    entry.title = title;
    entry.message = message;
    entry.source = source.isEmpty() ? QStringLiteral("Cloudar Browser") : source;
    entry.origin = origin;
    entry.timestamp = QDateTime::currentDateTime();
    entry.read = false;
    entry.onClick = onClick;
    recordHistory(entry);

    if (isDoNotDisturb())
        return;

    const QString osTitle = source.isEmpty() || source == QLatin1String("Cloudar Browser")
        ? title
        : QStringLiteral("%1 \u2014 %2").arg(title, source);
    const bool osDispatched = deliverOsNotification(osTitle, message, icon, onClick);

    const QString mode = deliveryMode();
    const bool showInApp = (mode == QLatin1String("both"))
        || (mode == QLatin1String("in-app"))
        || (mode == QLatin1String("background") && !osDispatched)
        || (mode == QLatin1String("system") && !osDispatched);
    if (!showInApp || !m_host)
        return;

    QPixmap pm = icon.isNull()
        ? Theme::icon(QStringLiteral("page"), 18).pixmap(18, 18)
        : icon.pixmap(18, 18);

    showCard(title, message, entry.source, pm, nullptr, std::move(onClick), origin);
}

void NotificationPresenter::sendTestNotification()
{
    notify(get_text("notification_test_title"),
           get_text("notification_test_body"),
           QStringLiteral("Cloudar Browser"),
           QIcon(QStringLiteral(":/icon.png")));
}

void NotificationPresenter::handle(std::unique_ptr<QWebEngineNotification> notification)
{
    if (!notification)
        return;
    const QUrl origin = notification->origin();
    const QString host = origin.host();

    if (!isEnabled()) {
        notification->close();
        return;
    }

    const QString decision = PermissionStore::decisionFor(host, QStringLiteral("notifications"));
    if (decision != QLatin1String("allow")) {
        notification->close();
        return;
    }

    auto shared = std::shared_ptr<QWebEngineNotification>(notification.release());
    const QString titleText = shared->title().isEmpty() ? host : shared->title();
    QString msgText = shared->message();

    auto activateCb = [this, origin, shared]() {
        if (shared)
            shared->click();
        if (m_activate && origin.isValid())
            m_activate(origin);
    };

    NotificationEntry entry;
    entry.title = titleText;
    entry.message = msgText;
    entry.source = host;
    entry.origin = origin;
    entry.timestamp = QDateTime::currentDateTime();
    entry.read = false;
    entry.onClick = activateCb;
    recordHistory(entry);

    if (isDoNotDisturb() || !m_host) {
        shared->close();
        return;
    }

    QPixmap sitePixmap;
    QIcon siteQIcon;
    const QImage siteIcon = shared->icon();
    if (!siteIcon.isNull()) {
        sitePixmap = QPixmap::fromImage(
            siteIcon.scaled(18, 18, Qt::KeepAspectRatio, Qt::SmoothTransformation));
        siteQIcon = QIcon(QPixmap::fromImage(siteIcon));
    } else {
        sitePixmap = Theme::icon(QStringLiteral("page"), 18).pixmap(18, 18);
        siteQIcon = QIcon(QStringLiteral(":/icon.png"));
    }

    const QString osTitle = host.isEmpty()
        ? titleText
        : QStringLiteral("%1 \u2014 %2").arg(titleText, host);
    const bool osDispatched = deliverOsNotification(osTitle, msgText, siteQIcon, activateCb);

    const QString mode = deliveryMode();
    const bool showInApp = (mode == QLatin1String("both"))
        || (mode == QLatin1String("in-app"))
        || (mode == QLatin1String("background") && !osDispatched)
        || (mode == QLatin1String("system") && !osDispatched);

    shared->show();
    if (showInApp) {
        showCard(titleText, msgText, host, sitePixmap, shared, nullptr, origin);
    } else {
        // OS desktop banner is handling display; release the WebEngine handle cleanly
        // after a short delay so the site sees the notification as shown.
        QTimer::singleShot(durationMs(), this, [shared]() {
            if (shared)
                shared->close();
        });
    }
    emit shown(origin, shared->title());
}

void NotificationPresenter::showCard(const QString &titleText, const QString &rawMessage,
                                     const QString &sourceText, const QPixmap &iconPixmap,
                                     std::shared_ptr<QWebEngineNotification> webNotif,
                                     std::function<void()> onClick, const QUrl &origin)
{
    if (!m_host)
        return;

    evictOldest();

    auto *toast = new NotificationToast(m_host);
    toast->setObjectName(QStringLiteral("NotificationToast"));
    toast->setAttribute(Qt::WA_DeleteOnClose, true);
    toast->setFixedWidth(kToastWidth);
    if (webNotif)
        toast->setNotification(std::move(webNotif));
    if (onClick)
        toast->setClickCallback(std::move(onClick));

    auto *layout = new QVBoxLayout(toast);
    layout->setContentsMargins(12, 10, 10, 10);
    layout->setSpacing(2);

    auto *titleRow = new QHBoxLayout();
    titleRow->setContentsMargins(0, 0, 0, 0);
    titleRow->setSpacing(8);

    auto *icon = new QLabel(toast);
    icon->setFixedSize(18, 18);
    icon->setPixmap(iconPixmap);
    titleRow->addWidget(icon, 0, Qt::AlignTop);

    auto *title = new QLabel(titleText, toast);
    title->setWordWrap(true);
    title->setMaximumWidth(kToastWidth - 70);
    titleRow->addWidget(title, 1);

    auto *closeButton = new QToolButton(toast);
    closeButton->setObjectName(QStringLiteral("NotificationCloseButton"));
    closeButton->setIconSize(QSize(12, 12));
    closeButton->setAutoRaise(true);
    closeButton->setFixedSize(20, 20);
    closeButton->setCursor(Qt::ArrowCursor);
    closeButton->setToolTip(get_text("notification_dismiss"));
    titleRow->addWidget(closeButton, 0, Qt::AlignTop);
    layout->addLayout(titleRow);

    QString message = rawMessage;
    if (message.size() > kMaxMessageChars)
        message = message.left(kMaxMessageChars) + QStringLiteral("\u2026");
    auto *body = new QLabel(message, toast);
    body->setWordWrap(true);
    body->setMaximumWidth(kToastWidth - 24);
    layout->addWidget(body);

    auto *originLabel = new QLabel(sourceText, toast);
    layout->addWidget(originLabel);

    for (QLabel *label : toast->findChildren<QLabel *>())
        label->setAttribute(Qt::WA_TransparentForMouseEvents, true);

    toast->setContentWidgets(title, body, originLabel, closeButton);

    auto *timer = new QTimer(toast);
    timer->setSingleShot(true);
    timer->setInterval(durationMs());
    connect(timer, &QTimer::timeout, toast, &NotificationToast::dismiss);
    timer->start();

    connect(closeButton, &QToolButton::clicked, toast, &NotificationToast::dismiss);
    connect(toast, &QObject::destroyed, this, [this, toast]() { removeToast(toast); });
    connect(toast, &NotificationToast::activated, this, [this, origin]() {
        if (m_activate && origin.isValid())
            m_activate(origin);
    });

    m_toasts.append(toast);
    toast->show();
    positionToasts();
}

void NotificationPresenter::removeToast(NotificationToast *toast)
{
    m_toasts.removeAll(toast);
    positionToasts();
}

void NotificationPresenter::evictOldest()
{
    if (m_toasts.size() < kMaxVisible)
        return;
    if (NotificationToast *oldest = m_toasts.takeFirst())
        oldest->dismiss();
}

void NotificationPresenter::positionToasts()
{
    if (!m_host)
        return;
    const QRect area = m_host->rect();
    const QString pos = position();
    const bool alignLeft = pos.endsWith(QLatin1String("left"));
    const bool alignTop = pos.startsWith(QLatin1String("top"));
    const int x = alignLeft ? (area.left() + kMargin)
                            : (area.right() - kMargin - kToastWidth);

    if (alignTop) {
        int y = area.top() + kTopInset;
        for (NotificationToast *toast : m_toasts) {
            if (!toast)
                continue;
            const int h = qMax(kMinToastHeight, toast->sizeHint().height());
            if (toast->height() != h)
                toast->setFixedHeight(h);
            toast->move(x, y);
            toast->raise();
            y += h + kSlotGap;
        }
    } else {
        int y = area.bottom() - kBottomInset;
        for (NotificationToast *toast : m_toasts) {
            if (!toast)
                continue;
            const int h = qMax(kMinToastHeight, toast->sizeHint().height());
            if (toast->height() != h)
                toast->setFixedHeight(h);
            y -= h;
            toast->move(x, y);
            toast->raise();
            y -= kSlotGap;
        }
    }
}
