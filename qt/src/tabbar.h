#pragma once
#include <QTabBar>

// Right/middle clicks must not first activate the tab as QTabBar normally does.
class TabBar : public QTabBar {
    Q_OBJECT
public:
    explicit TabBar(QWidget *parent = nullptr);
    void setSecondary(int index);
    // The colours of the marks under the left pane's tab and the right pane's.
    void setMarks(const QColor &primary, const QColor &secondary) { primaryMark_ = primary; secondaryMark_ = secondary; update(); }
    int secondary() const { return secondary_; }
signals:
    void closeRequested(int index);
    void secondaryRequested(int index);
protected:
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
private:
    int secondary_ = -1;
    QColor primaryMark_, secondaryMark_;
    // A left press waits for its release: a click selects, a drag only reorders.
    int pending_ = -1;
    QPoint pressPos_;
    bool dragged_ = false;
};
