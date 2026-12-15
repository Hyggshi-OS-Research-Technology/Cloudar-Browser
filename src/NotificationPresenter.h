#pragma once

#include <QDateTime>
#include <QIcon>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QUrl>

#include <functional>
#include <memory>

class QWidget;
class QWebEngineProfile;
class QWebEngineNotification;
class QSystemTrayIcon;
class NotificationToast;

struct NotificationEntry {
    QString title;
    QString message;
    QString source;
    QUrl origin;
    QDateTime timestamp;
    bool read = false;
    std::function<void()> onClick;
};

// ---------------------------------------------------------------------------
// Unified Notification Presenter & Center.
//
// Handles:
//   * Website Notification API via QWebEngineProfile::setNotificationPresenter()
//   * Browser-internal alerts (download completed/failed, test alerts, etc.)
//   * Extension chrome.notifications.* alerts
//   * Recent notification history (Notification Center) + Do Not Disturb
//   * Optional OS desktop notification delivery via QSystemTrayIcon when the
//     platform provides a tray and the window is unfocused/minimized
//   * Customizable corner position and auto-dismiss duration
// ---------------------------------------------------------------------------
class NotificationPresenter : public QObject
{
    Q_OBJECT
public:
    explicit NotificationPresenter(QObject *parent = nullptr);

    void installOn(QWebEngineProfile *profile);
    void setHost(QWidget *host);
    void setActivateHandler(std::function<void(const QUrl &origin)> handler);

    // Posts a browser or extension notification toast (and OS toast if enabled).
    void notify(const QString &title, const QString &message,
                const QString &source = QString(), const QIcon &icon = QIcon(),
                std::function<void()> onClick = nullptr,
                const QUrl &origin = QUrl());

    void sendTestNotification();

    // History / Notification Center
    QList<NotificationEntry> history() const { return m_history; }
    int unreadCount() const;
    bool triggerHistoryEntry(int index);
    void markAllRead();
    void clearHistory();

    // Preferences (QSettings-backed)
    bool isEnabled() const;
    bool isDoNotDisturb() const;
    void setDoNotDisturb(bool dnd);
    QString position() const; // "bottom-right" | "bottom-left" | "top-right" | "top-left"
    int durationMs() const;
    QString deliveryMode() const; // "system" | "both" | "background" | "in-app"
    bool osDeliveryEnabled() const;
    static bool osNotificationsSupported();

    static int maxVisible();
    int visibleCount() const { return static_cast<int>(m_toasts.size()); }

public slots:
    // Re-applies light/dark palette to all live toasts and re-stacks them.
    void restyle();

signals:
    void shown(const QUrl &origin, const QString &title);
    void historyChanged();
    void doNotDisturbChanged(bool dnd);

private:
    void handle(std::unique_ptr<QWebEngineNotification> notification);
    void showCard(const QString &title, const QString &message, const QString &source,
                  const QPixmap &iconPixmap, std::shared_ptr<QWebEngineNotification> webNotif,
                  std::function<void()> onClick, const QUrl &origin);
    void recordHistory(const NotificationEntry &entry);
    void ensureTrayIcon();
    bool deliverOsNotification(const QString &title, const QString &message,
                               const QIcon &icon, std::function<void()> onClick);
    void evictOldest();
    void positionToasts();
    void removeToast(NotificationToast *toast);

    QPointer<QWidget> m_host;
    QSystemTrayIcon *m_trayIcon = nullptr;
    std::function<void()> m_lastOsClick;
    std::function<void(const QUrl &origin)> m_activate;
    QList<NotificationToast *> m_toasts; // oldest first
    QList<NotificationEntry> m_history;  // newest first
};
