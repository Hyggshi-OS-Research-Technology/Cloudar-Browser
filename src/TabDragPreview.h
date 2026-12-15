#pragma once

#include <QIcon>
#include <QPixmap>
#include <QPointer>
#include <QUrl>
#include <QWidget>

class BrowserSidebar;
class BrowserTabWidget;

// Floating Chrome-style preview shown while dragging a tab:
//  - Mode::TabPill: compact tab chip while reordering inside a sidebar/strip.
//  - Mode::NewWindowCard: mini browser window silhouette when pulled past the
//    tear-off threshold (or hovering over another window to merge into it).
class TabDragPreview : public QWidget
{
    Q_OBJECT
public:
    enum class Mode { TabPill, NewWindowCard };

    explicit TabDragPreview(QWidget *parent = nullptr);

    void setTabData(const QIcon &icon, const QString &title, const QUrl &url,
                    const QPixmap &thumbnail);
    void setMode(Mode mode);
    void setTargetWindowHint(bool mergingIntoExistingWindow);
    void followCursor(const QPoint &globalPos);

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    Mode m_mode = Mode::TabPill;
    bool m_merging = false;
    QIcon m_icon;
    QString m_title;
    QUrl m_url;
    QPixmap m_thumbnail;
};

// Lightweight process-wide registry of live tab surfaces so a dragged tab from
// one window can detect and drop into another Cloudar window's sidebar or
// horizontal tab strip.
namespace TabDragRegistry {

struct Surface {
    QPointer<BrowserTabWidget> tabs;
    QPointer<BrowserSidebar> sidebar;
};

struct DropTarget {
    BrowserTabWidget *tabs = nullptr;
    BrowserSidebar *sidebar = nullptr;
    QWidget *window = nullptr;
    bool onSidebar = false;
};

void registerSurface(BrowserTabWidget *tabs, BrowserSidebar *sidebar);
void unregisterSurface(BrowserTabWidget *tabs);
DropTarget findDropTarget(const QPoint &globalPos, const BrowserTabWidget *excludeTabs);
void clearAllIndicators(const BrowserTabWidget *excludeTabs);

} // namespace TabDragRegistry
