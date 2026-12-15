#include "NotificationToast.h"

#include "ClassicTheme.h"
#include "ThemeManager.h"

#include <QEnterEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QToolButton>
#include <QWebEngineNotification>

NotificationToast::NotificationToast(QWidget *parent) : QFrame(parent)
{
    // The rounded corners come from paintEvent(), so the widget itself must not
    // paint a rectangle behind them.
    setAttribute(Qt::WA_TranslucentBackground, true);
    setAttribute(Qt::WA_Hover, true);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::NoFocus);
}

void NotificationToast::setNotification(std::shared_ptr<QWebEngineNotification> notification)
{
    m_notification = std::move(notification);
}

QWebEngineNotification *NotificationToast::notification() const
{
    return m_notification.get();
}

void NotificationToast::setClickCallback(std::function<void()> callback)
{
    m_clickCallback = std::move(callback);
}

void NotificationToast::setContentWidgets(QLabel *title, QLabel *body, QLabel *origin, QToolButton *closeBtn)
{
    m_titleLabel = title;
    m_bodyLabel = body;
    m_originLabel = origin;
    m_closeButton = closeBtn;
    restyle();
}

void NotificationToast::restyle()
{
    const ThemeManager::Palette pal = ThemeManager::instance().palette();
    const bool classic = Theme::current() == Theme::ThemeStyle::Classic;
    const Theme::PopupColors colors = Theme::popupColors();
    const QColor textCol = classic ? colors.text : pal.text;
    const QColor dimCol = classic ? colors.dim : pal.dim;
    const QColor hoverCol = classic ? QColor("#e4eefb") : pal.hover;

    if (m_titleLabel) {
        m_titleLabel->setStyleSheet(
            QStringLiteral("color: %1; font-weight: 600; font-size: 12px; background: transparent;")
                .arg(textCol.name()));
    }
    if (m_bodyLabel) {
        m_bodyLabel->setStyleSheet(
            QStringLiteral("color: %1; font-size: 12px; background: transparent;")
                .arg(dimCol.name()));
    }
    if (m_originLabel) {
        m_originLabel->setStyleSheet(
            QStringLiteral("color: %1; font-size: 10px; background: transparent;")
                .arg(dimCol.name()));
    }
    if (m_closeButton) {
        m_closeButton->setIcon(Theme::icon(QStringLiteral("close"), 12));
        m_closeButton->setStyleSheet(
            QStringLiteral("QToolButton { border: none; background: transparent; }"
                           "QToolButton:hover { background: %1; border-radius: 4px; }")
                .arg(hoverCol.name()));
    }
    update();
}

void NotificationToast::dismiss()
{
    if (m_dismissed)
        return;
    m_dismissed = true;
    // close() first, then close the card: the page's close event is the part
    // that matters if the process is about to lose this widget.
    if (m_notification)
        m_notification->close();
    close();
}

void NotificationToast::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const ThemeManager::Palette pal = ThemeManager::instance().palette();
    const Theme::PopupColors popup = Theme::popupColors();
    const bool classic = Theme::current() == Theme::ThemeStyle::Classic;
    const qreal radius = classic ? 3.0 : 10.0;
    const QRectF box = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);

    p.setPen(Qt::NoPen);
    p.setBrush(QColor(0, 0, 0, 38));
    p.drawRoundedRect(box.translated(0, 1), radius, radius);

    QPainterPath path;
    path.addRoundedRect(box, radius, radius);
    p.setBrush(classic ? popup.surface : pal.chrome);
    const QColor borderCol = m_hovered ? ThemeManager::instance().accentColor()
                                       : (classic ? popup.border : pal.border);
    p.setPen(QPen(borderCol, 1));
    p.drawPath(path);
}

void NotificationToast::enterEvent(QEnterEvent *event)
{
    m_hovered = true;
    update();
    QFrame::enterEvent(event);
}

void NotificationToast::leaveEvent(QEvent *event)
{
    m_hovered = false;
    update();
    QFrame::leaveEvent(event);
}

void NotificationToast::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton)
        m_pressed = true;
    QFrame::mousePressEvent(event);
}

void NotificationToast::mouseReleaseEvent(QMouseEvent *event)
{
    const bool activate = m_pressed && event->button() == Qt::LeftButton
                          && rect().contains(event->pos());
    m_pressed = false;
    if (activate) {
        if (m_notification)
            m_notification->click();
        if (m_clickCallback)
            m_clickCallback();
        emit activated();
        dismiss();
        event->accept();
        return;
    }
    QFrame::mouseReleaseEvent(event);
}
