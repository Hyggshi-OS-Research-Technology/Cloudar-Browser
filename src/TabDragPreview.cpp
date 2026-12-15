#include "TabDragPreview.h"

#include "BrowserSidebar.h"
#include "BrowserTabWidget.h"
#include "ClassicTheme.h"
#include "Language.h"
#include "ThemeManager.h"

#include <QApplication>
#include <QFontMetrics>
#include <QPainter>
#include <QPainterPath>
#include <QScreen>
#include <QTabBar>

namespace {
constexpr int kPillWidth = 210;
constexpr int kPillHeight = 36;
constexpr int kCardWidth = 250;
constexpr int kCardHeight = 164;

QList<TabDragRegistry::Surface> &surfaces()
{
    static QList<TabDragRegistry::Surface> list;
    return list;
}
} // namespace

TabDragPreview::TabDragPreview(QWidget *parent)
    : QWidget(parent, Qt::ToolTip | Qt::FramelessWindowHint | Qt::WindowDoesNotAcceptFocus)
{
    setAttribute(Qt::WA_TranslucentBackground, true);
    setAttribute(Qt::WA_ShowWithoutActivating, true);
    setAttribute(Qt::WA_TransparentForMouseEvents, true);
    setFixedSize(kPillWidth, kPillHeight);
}

void TabDragPreview::setTabData(const QIcon &icon, const QString &title, const QUrl &url,
                                const QPixmap &thumbnail)
{
    m_icon = icon;
    m_title = title.isEmpty() ? get_text("new_tab_title") : title;
    m_url = url;
    m_thumbnail = thumbnail;
    update();
}

void TabDragPreview::setMode(Mode mode)
{
    if (m_mode == mode)
        return;
    m_mode = mode;
    if (m_mode == Mode::TabPill)
        setFixedSize(kPillWidth, kPillHeight);
    else
        setFixedSize(kCardWidth, kCardHeight);
    update();
}

void TabDragPreview::setTargetWindowHint(bool mergingIntoExistingWindow)
{
    if (m_merging == mergingIntoExistingWindow)
        return;
    m_merging = mergingIntoExistingWindow;
    update();
}

void TabDragPreview::followCursor(const QPoint &globalPos)
{
    QPoint target = m_mode == Mode::TabPill
        ? globalPos + QPoint(14, -kPillHeight / 2)
        : globalPos - QPoint(kCardWidth / 2, 18);

    if (const QScreen *screen = QApplication::screenAt(globalPos)) {
        const QRect avail = screen->availableGeometry();
        target.setX(qBound(avail.left(), target.x(), avail.right() - width() + 1));
        target.setY(qBound(avail.top(), target.y(), avail.bottom() - height() + 1));
    }
    move(target);
}

void TabDragPreview::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    const ThemeManager::Palette pal = ThemeManager::instance().palette();
    const QColor accent = ThemeManager::instance().accentColor();
    const Theme::PopupColors popup = Theme::popupColors();
    const bool classic = Theme::current() == Theme::ThemeStyle::Classic;

    const QRectF box = QRectF(rect()).adjusted(2, 2, -2, -2);

    // Subtle drop shadow
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(0, 0, 0, 70));
    p.drawRoundedRect(box.translated(0, 2), classic ? 4.0 : 10.0, classic ? 4.0 : 10.0);

    if (m_mode == Mode::TabPill) {
        QPainterPath path;
        const qreal r = classic ? 3.0 : 8.0;
        path.addRoundedRect(box, r, r);
        p.setBrush(classic ? popup.surface : pal.chrome);
        p.setPen(QPen(accent, 1.5));
        p.drawPath(path);

        if (!m_icon.isNull())
            m_icon.paint(&p, QRect(12, (height() - 16) / 2, 16, 16));

        p.setPen(classic ? popup.text : pal.text);
        QFont f = font();
        f.setPointSize(10);
        f.setWeight(QFont::DemiBold);
        p.setFont(f);
        const QRect textRect(34, 4, width() - 44, height() - 8);
        p.drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft,
                   QFontMetrics(f).elidedText(m_title, Qt::ElideRight, textRect.width()));
        return;
    }

    // WindowMode: Chrome-style mini browser window preview
    const qreal r = classic ? 4.0 : 12.0;
    QPainterPath cardPath;
    cardPath.addRoundedRect(box, r, r);
    p.save();
    p.setClipPath(cardPath);

    // Background
    p.fillRect(box, classic ? popup.surface : pal.window);

    // Mini title bar
    const QRectF barRect(box.left(), box.top(), box.width(), 28);
    p.fillRect(barRect, classic ? QColor("#d4d0c8") : accent);

    const QColor barText = classic ? QColor("#1a1a1a") : ThemeManager::readableTextOn(accent);
    if (!m_icon.isNull())
        m_icon.paint(&p, QRect(int(barRect.left()) + 8, int(barRect.top()) + 6, 16, 16));

    QFont titleFont = font();
    titleFont.setPointSize(9);
    titleFont.setWeight(QFont::DemiBold);
    p.setFont(titleFont);
    p.setPen(barText);
    const QRect titleRect(int(barRect.left()) + 28, int(barRect.top()), int(barRect.width()) - 60, 28);
    p.drawText(titleRect, Qt::AlignVCenter | Qt::AlignLeft,
               QFontMetrics(titleFont).elidedText(m_title, Qt::ElideRight, titleRect.width()));

    // Mini window control dots on right
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(barText.red(), barText.green(), barText.blue(), 140));
    for (int i = 0; i < 3; ++i)
        p.drawEllipse(QPointF(barRect.right() - 12 - i * 9, barRect.center().y()), 2.5, 2.5);

    // Mini omnibox strip
    const QRectF omniRect(box.left() + 8, barRect.bottom() + 6, box.width() - 16, 20);
    p.setBrush(classic ? QColor("#ffffff") : pal.input);
    p.setPen(QPen(classic ? QColor("#a0a0a0") : pal.border, 1));
    p.drawRoundedRect(omniRect, classic ? 2.0 : 9.0, classic ? 2.0 : 9.0);

    QFont urlFont = font();
    urlFont.setPointSize(8);
    p.setFont(urlFont);
    p.setPen(classic ? popup.dim : pal.dim);
    const QString hostText = m_url.host().isEmpty() ? m_url.toString() : m_url.host();
    const QRect urlTextRect = omniRect.adjusted(8, 0, -8, 0).toRect();
    p.drawText(urlTextRect, Qt::AlignVCenter | Qt::AlignLeft,
               QFontMetrics(urlFont).elidedText(hostText, Qt::ElideRight, urlTextRect.width()));

    // Mini viewport thumbnail or clean placeholder
    const QRectF bodyRect(box.left() + 8, omniRect.bottom() + 6, box.width() - 16,
                          box.bottom() - omniRect.bottom() - 32);
    if (!m_thumbnail.isNull()) {
        p.drawPixmap(bodyRect.toRect(),
                     m_thumbnail.scaled(bodyRect.size().toSize(),
                                        Qt::KeepAspectRatioByExpanding,
                                        Qt::SmoothTransformation));
    } else {
        p.setBrush(classic ? popup.placeholder : pal.chrome);
        p.setPen(Qt::NoPen);
        p.drawRoundedRect(bodyRect, 4, 4);
    }

    // Bottom hint banner
    const QRectF hintRect(box.left(), box.bottom() - 22, box.width(), 22);
    p.fillRect(hintRect, QColor(accent.red(), accent.green(), accent.blue(), 36));
    QFont hintFont = font();
    hintFont.setPointSize(8);
    hintFont.setWeight(QFont::DemiBold);
    p.setFont(hintFont);
    p.setPen(classic ? popup.text : pal.text);
    const QString hintText = m_merging
        ? get_text("tab_drag_move_to_window")
        : get_text("tab_drag_new_window");
    p.drawText(hintRect.toRect(), Qt::AlignCenter, hintText);

    p.restore();

    // Outer border
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(accent, 1.5));
    p.drawRoundedRect(box, r, r);
}

namespace TabDragRegistry {

void registerSurface(BrowserTabWidget *tabs, BrowserSidebar *sidebar)
{
    if (!tabs)
        return;
    for (Surface &s : surfaces()) {
        if (s.tabs == tabs) {
            s.sidebar = sidebar;
            return;
        }
    }
    surfaces().append(Surface{tabs, sidebar});
}

void unregisterSurface(BrowserTabWidget *tabs)
{
    auto &list = surfaces();
    for (int i = list.size() - 1; i >= 0; --i) {
        if (!list[i].tabs || list[i].tabs == tabs)
            list.removeAt(i);
    }
}

DropTarget findDropTarget(const QPoint &globalPos, const BrowserTabWidget *excludeTabs)
{
    auto &list = surfaces();
    for (int i = list.size() - 1; i >= 0; --i) {
        const Surface &s = list[i];
        if (!s.tabs || s.tabs == excludeTabs)
            continue;
        QWidget *win = s.tabs->window();
        if (!win || !win->isVisible() || win->isMinimized())
            continue;

        if (s.sidebar && s.sidebar->isVisible()) {
            const QRect sbRect(s.sidebar->mapToGlobal(QPoint(0, 0)), s.sidebar->size());
            if (sbRect.adjusted(-12, -12, 12, 12).contains(globalPos)) {
                return DropTarget{s.tabs.data(), s.sidebar.data(), win, true};
            }
        }
        if (s.tabs->tabBar() && s.tabs->tabBar()->isVisible()) {
            QTabBar *bar = s.tabs->tabBar();
            const QRect barRect(bar->mapToGlobal(QPoint(0, 0)), bar->size());
            if (barRect.adjusted(-12, -12, 12, 16).contains(globalPos)) {
                return DropTarget{s.tabs.data(), s.sidebar.data(), win, false};
            }
        }
    }
    return DropTarget{};
}

void clearAllIndicators(const BrowserTabWidget *excludeTabs)
{
    for (const Surface &s : surfaces()) {
        if (s.tabs && s.tabs != excludeTabs && s.sidebar)
            s.sidebar->clearExternalDropIndicator();
    }
}

} // namespace TabDragRegistry
