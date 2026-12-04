// Shared margin controls for the reading surface and embedded graph.
#pragma once
#include "theme.h"
#include <QPainter>
#include <QToolButton>
#include <QWidget>

class HistoryControls : public QWidget {
public:
    HistoryControls(const Theme &theme, QWidget *parent) : QWidget(parent), color_(theme.muted) {
        setObjectName("historyControls");
        move(0, 2);
        back = makeButton("historyBack", "Back (Alt+Left / Backspace)", false, theme.text);
        forward = makeButton("historyForward", "Forward (Alt+Right / Shift+Backspace)", true, theme.text);
        setAvailable(false, false);
    }
    void setAvailable(bool canBack, bool canForward) {
        both_ = canBack && canForward;
        setFixedSize(both_ ? QSize(28, 44) : QSize(20, 20));
        back->move(0, 0);
        forward->move(both_ ? QPoint(8, 24) : QPoint(0, 0));
        back->setVisible(canBack);
        forward->setVisible(canForward);
        setVisible(canBack || canForward);
        update();
    }
    QToolButton *back;
    QToolButton *forward;
protected:
    void paintEvent(QPaintEvent *) override {
        if (!both_) return;
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(color_, 1));
        painter.drawLine(QPointF(4, 41), QPointF(24, 1));
    }
private:
    QToolButton *makeButton(const char *name, const char *tip, bool right, const QColor &color) {
        auto *button = new QToolButton(this);
        button->setObjectName(name);
        button->setToolTip(tip);
        button->setAccessibleName(right ? "Forward" : "Back");
        button->setAutoRaise(true);
        button->setFocusPolicy(Qt::NoFocus);
        button->setFixedSize(20, 20);
        QPixmap pixmap(16, 16);
        pixmap.fill(Qt::transparent);
        QPainter painter(&pixmap);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(color, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        if (right) { painter.translate(16, 0); painter.scale(-1, 1); }
        painter.drawLine(QPointF(2, 8), QPointF(14, 8));
        painter.drawPolyline(QPolygonF{QPointF(7, 3), QPointF(2, 8), QPointF(7, 13)});
        painter.end();
        button->setIcon(QIcon(pixmap));
        button->setIconSize(QSize(16, 16));
        return button;
    }
    QColor color_;
    bool both_ = false;
};
