#include "tabbar.h"
#include <QApplication>
#include <QMouseEvent>
#include <QPainter>

TabBar::TabBar(QWidget *parent) : QTabBar(parent) {
    setObjectName("pageTabs");
    setExpanding(false);
    setElideMode(Qt::ElideRight);
    setUsesScrollButtons(true);
    setDrawBase(false);
    // Left-drag reorders (asked 2026-10-20). Everything is keyed by tab data, so
    // the window only has to recompute which index carries the right pane.
    setMovable(true);
    setToolTip("Left-click: primary pane · Left-drag: reorder · Middle-click: close · "
               "Right-click: toggle right pane");
}

void TabBar::setSecondary(int index) {
    secondary_ = index;
    update();
}

void TabBar::mousePressEvent(QMouseEvent *event) {
    const int index = tabAt(event->position().toPoint());
    if (event->button() == Qt::MiddleButton || event->button() == Qt::RightButton) {
        if (index >= 0) {
            if (event->button() == Qt::MiddleButton) emit closeRequested(index);
            else emit secondaryRequested(index);
        }
        event->accept();
        return;
    }
    if (event->button() != Qt::LeftButton) {
        QTabBar::mousePressEvent(event);
        return;
    }
    // QTabBar selects on press. A press that turns into a drag must not switch
    // the primary pane (asked 2026-10-20), so the base press runs silently, the
    // previous selection is put back, and the release decides: a click selects,
    // a drag only reorders.
    const int previous = currentIndex();
    pending_ = index;
    pressPos_ = event->position().toPoint();
    dragged_ = false;
    {
        const QSignalBlocker silent(this);
        QTabBar::mousePressEvent(event);
        if (previous >= 0 && currentIndex() != previous)
            setCurrentIndex(previous);
    }
}

void TabBar::mouseMoveEvent(QMouseEvent *event) {
    if (pending_ >= 0 && (event->buttons() & Qt::LeftButton) &&
        (event->position().toPoint() - pressPos_).manhattanLength() >=
            QApplication::startDragDistance())
        dragged_ = true;
    QTabBar::mouseMoveEvent(event);
}

void TabBar::mouseReleaseEvent(QMouseEvent *event) {
    if (event->button() == Qt::MiddleButton || event->button() == Qt::RightButton) {
        event->accept();
        return;
    }
    QTabBar::mouseReleaseEvent(event);
    if (event->button() != Qt::LeftButton)
        return;
    const int pending = pending_;
    pending_ = -1;
    if (dragged_ || pending < 0 || pending >= count())
        return;
    // The tab under the release is the one that was pressed: nothing moved.
    if (tabAt(event->position().toPoint()) == pending)
        setCurrentIndex(pending);
}

void TabBar::paintEvent(QPaintEvent *event) {
    QTabBar::paintEvent(event);
    QPainter painter(this);
    if (currentIndex() >= 0) {
        const QRect rect = tabRect(currentIndex());
        painter.fillRect(QRect(rect.left() + 5, rect.bottom() - 2, rect.width() - 10, 3), QColor("#75b4ee"));
    }
    if (secondary_ >= 0 && secondary_ < count()) {
        const QRect rect = tabRect(secondary_);
        // Two adjacent markers remain visible if the same tab occupies both panes.
        const int y = rect.bottom() - (secondary_ == currentIndex() ? 6 : 2);
        painter.fillRect(QRect(rect.left() + 5, y, rect.width() - 10, 3), QColor("#91cbb4"));
    }
}
