#pragma once

#include <QFrame>

#include <functional>
#include <memory>

class QLabel;
class QToolButton;
class QWebEngineNotification;

// ---------------------------------------------------------------------------
// One notification card.
//
// Used for both website Notification() cards (backed by QWebEngineNotification)
// and browser-internal / extension notifications (backed by an optional click
// callback).
// ---------------------------------------------------------------------------
class NotificationToast : public QFrame
{
    Q_OBJECT
public:
    explicit NotificationToast(QWidget *parent = nullptr);

    void setNotification(std::shared_ptr<QWebEngineNotification> notification);
    QWebEngineNotification *notification() const;

    void setClickCallback(std::function<void()> callback);
    void setContentWidgets(QLabel *title, QLabel *body, QLabel *origin, QToolButton *closeBtn);
    void restyle();

    // Closes the card *and* the page's notification (if any). Idempotent.
    void dismiss();

signals:
    // The user clicked the card (not the dismiss button).
    void activated();

protected:
    void paintEvent(QPaintEvent *event) override;
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;

private:
    std::shared_ptr<QWebEngineNotification> m_notification;
    std::function<void()> m_clickCallback;
    QLabel *m_titleLabel = nullptr;
    QLabel *m_bodyLabel = nullptr;
    QLabel *m_originLabel = nullptr;
    QToolButton *m_closeButton = nullptr;
    bool m_hovered = false;
    bool m_pressed = false;
    bool m_dismissed = false;
};
