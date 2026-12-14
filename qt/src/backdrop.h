// The picture behind the sidebar, for the themes that have one, and what keeps the
// text over it readable. The rule is the one a full-art card uses (asked 2026-12-12):
// a wash of the page's own colour behind the text, and the text outlined in that
// colour, so a word stays readable where the art happens to match its ink. The wash
// alone lets such a word sink; the outline alone leaves text lost on busy art.
#pragma once
#include "apng.h"
#include <QBasicTimer>
#include <QColor>
#include <QGraphicsEffect>
#include <QImage>
#include <QString>
#include <QStyledItemDelegate>
#include <QWidget>

// How solid the fill of a lit, hovered or selected sidebar row is over art, so the
// picture shows through it (asked 2026-12-12). The outline below leaves out anything
// no more solid than this.
inline constexpr double kLitOverArt = 0.45;

// Which of a theme's pictures (themeBackdrops in theme.h) a backdrop setting shows:
// the one it names, the theme's first when it names none of them, and "none" when it
// says so or the theme has no pictures. The setting is one for all themes, so under a
// theme with other pictures than the one last chosen it falls to that theme's first.
QString backdropInUse(const QString &theme, const QString &setting);
// That picture; null for "none". LEYLINE_SIDEBAR_ART=<png> replaces it, to try a
// picture in the real sidebar without putting it in a theme's folder.
QImage backdropArt(const QString &theme, const QString &setting);
// Its animation, when the picture is an animated PNG; no frames when it is a still, and
// no frames and the reason when it is an animation that cannot be played.
Apng backdropMotion(const QString &theme, const QString &setting, QString *problem = nullptr);

// The sidebar: paints the art at its top left, fitted to its width, and the wash over
// it, at full strength under the labels on the left and gone before the right edge,
// where the picture is. Pausing holds the current frame.
class Sidebar : public QWidget {
public:
    explicit Sidebar(QWidget *parent = nullptr);
    // motion with no frames leaves the picture still.
    void setBackdrop(const QImage &art, const Apng &motion, const QColor &ground);
    void setPresentation(int wash, bool unfocused);
    static bool canAnimate(const QWidget *widget, bool unfocused);
    bool hasBackdrop() const { return !player_.picture().isNull(); }
    // The frame of the animation now shown, and whether the next one is on its way.
    int frame() const { return player_.frame(); }
    bool moving() const { return timer_.isActive(); }

protected:
    void paintEvent(QPaintEvent *event) override;
    void timerEvent(QTimerEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;

private:
    void pace();
    qreal artScale() const;

    ApngPlayer player_;
    QBasicTimer timer_;
    QColor ground_;
    int wash_ = 0;
    bool unfocused_ = false;
};

// Outlines what its widget paints solidly, one pixel wide: on a label or a flat
// button, the text. A lit row's see-through fill casts no outline; eight copies of it
// around the row would add up to a solid block and hide the art again.
class TextOutline : public QGraphicsEffect {
public:
    TextOutline(const QColor &colour, QObject *parent) : QGraphicsEffect(parent), colour_(colour) {}
    QColor colour() const { return colour_; }

protected:
    QRectF boundingRectFor(const QRectF &rect) const override { return rect.adjusted(-1, -1, 1, 1); }
    void draw(QPainter *painter) override;

private:
    QColor colour_;
};

// A list's rows with their text outlined while a colour is set, the selected row
// included; without one the rows are the style's own.
class OutlinedItems : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void setOutline(const QColor &colour) { colour_ = colour; }
    QColor outline() const { return colour_; }
    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override;

private:
    QColor colour_;
};
