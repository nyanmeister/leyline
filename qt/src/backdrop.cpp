#include "backdrop.h"
#include "theme.h"
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QPainter>
#include <QStyle>
#include <QTimerEvent>

namespace {
// The sidebar's usual width, in its own units. Art is fitted to the sidebar's width
// and never drawn narrower than this, so a slim sidebar crops it instead of shrinking it.
const int kDesignWidth = 250;
// The eight neighbours a one-pixel outline is made of.
const QPoint kAround[] = {{-1, -1}, {0, -1}, {1, -1}, {-1, 0}, {1, 0}, {-1, 1}, {0, 1}, {1, 1}};

// The file of the picture a setting shows under a theme; empty for "none".
QString backdropFile(const QString &theme, const QString &setting) {
    const QString token = backdropInUse(theme, setting);
    if (token == "none") return {};
    QString folder;
    themeBackdrops(theme, &folder);
    const QString tried = qEnvironmentVariable("LEYLINE_SIDEBAR_ART");
    return tried.isEmpty() ? QDir(folder).filePath(token + ".png") : tried;
}

}  // namespace

QString backdropInUse(const QString &theme, const QString &setting) {
    const QList<BackdropChoice> offered = themeBackdrops(theme);
    if (offered.isEmpty() || setting == "none") return "none";
    for (const BackdropChoice &choice : offered)
        if (choice.token == setting) return setting;
    return offered.first().token;
}

QImage backdropArt(const QString &theme, const QString &setting) {
    const QString file = backdropFile(theme, setting);
    return file.isEmpty() ? QImage() : QImage(file);
}

Apng backdropMotion(const QString &theme, const QString &setting, QString *problem) {
    if (problem) problem->clear();
    const QString path = backdropFile(theme, setting);
    if (path.isEmpty()) return {};
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? readApng(file.readAll(), problem) : Apng();
}

Sidebar::Sidebar(QWidget *parent) : QWidget(parent) {
    connect(qApp, &QGuiApplication::applicationStateChanged, this, [this] { pace(); });
}

void Sidebar::setBackdrop(const QImage &art, const Apng &motion, const QColor &ground) {
    player_.set(art, motion);
    ground_ = ground;
    timer_.stop();
    pace();
    update();
}

void Sidebar::setPresentation(int wash, bool unfocused) {
    wash_ = qBound(0, wash, 100);
    unfocused_ = unfocused;
    pace();
    update();
}

qreal Sidebar::artScale() const { return qMax(width(), kDesignWidth) / qreal(player_.picture().width()); }

bool Sidebar::canAnimate(const QWidget *widget, bool unfocused) {
    const auto state = QGuiApplication::applicationState();
    return widget->isVisible() && !widget->window()->isMinimized() &&
           (state == Qt::ApplicationActive || (unfocused && state == Qt::ApplicationInactive));
}

void Sidebar::pace() {
    const bool run = player_.moves() && canAnimate(this, unfocused_);
    if (!run) timer_.stop();
    else if (!timer_.isActive()) timer_.start(std::chrono::milliseconds(player_.wait()), this);
}

void Sidebar::timerEvent(QTimerEvent *event) {
    if (event->timerId() != timer_.timerId()) {
        QWidget::timerEvent(event);
        return;
    }
    // Only what the frame changed is repainted, with a pixel to spare for the
    // smoothing at its edge: the cost of a moving picture is the part that moves.
    const qreal scale = artScale();
    QRegion repaint;
    for (const QRect &part : player_.step())
        repaint += QRectF(part.x() * scale, part.y() * scale, part.width() * scale, part.height() * scale).toAlignedRect().adjusted(-1, -1, 1, 1);
    if (!repaint.isEmpty()) update(repaint);
    if (player_.moves()) timer_.start(std::chrono::milliseconds(player_.wait()), this);
    else timer_.stop();
}

void Sidebar::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    pace();
}

void Sidebar::hideEvent(QHideEvent *event) {
    QWidget::hideEvent(event);
    timer_.stop();
}

void Sidebar::paintEvent(QPaintEvent *) {
    const QImage &art = player_.picture();
    if (art.isNull()) return;
    QPainter p(this);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    const qreal scale = artScale();
    p.drawImage(QRectF(0, 0, art.width() * scale, art.height() * scale), art, QRectF(art.rect()));
    if (wash_ == 0) return;
    QColor veil = ground_;
    veil.setAlphaF(wash_ / 100.0);
    QColor clear = ground_;
    clear.setAlpha(0);
    QLinearGradient across(0, 0, width(), 0);
    across.setColorAt(0, veil);
    across.setColorAt(0.45, veil);
    across.setColorAt(0.8, clear);
    p.fillRect(rect(), across);
}

void TextOutline::draw(QPainter *painter) {
    QPoint offset;
    const QPixmap source = sourcePixmap(Qt::DeviceCoordinates, &offset, PadToEffectiveBoundingRect);
    if (source.isNull()) return;
    // The stencil: the widget's own picture in the outline's colour, as solid as the
    // picture is beyond a lit row's fill, and absent where it is no more solid than that.
    QImage edge = source.toImage().convertToFormat(QImage::Format_ARGB32);
    const int fill = qRound(kLitOverArt * 255) + 3;  // the fill's alpha, with room for rounding
    for (int y = 0; y < edge.height(); ++y) {
        auto *row = reinterpret_cast<QRgb *>(edge.scanLine(y));
        for (int x = 0; x < edge.width(); ++x) {
            const int alpha = qAlpha(row[x]);
            row[x] = qRgba(colour_.red(), colour_.green(), colour_.blue(), alpha <= fill ? 0 : (alpha - fill) * 255 / (255 - fill));
        }
    }
    painter->save();
    painter->setWorldTransform(QTransform());
    for (const QPoint &step : kAround) painter->drawImage(offset + step, edge);
    painter->drawPixmap(offset, source);
    painter->restore();
}

void OutlinedItems::paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const {
    QStyleOptionViewItem item = option;
    initStyleOption(&item, index);
    if (!colour_.isValid()) {
        QStyledItemDelegate::paint(painter, option, index);
        return;
    }
    // The selected row is drawn like the rest, in the text's own colour with the outline:
    // over art its bar is see-through (Window::applyBackdrop), so it is no ground for the
    // white text a solid bar carries.
    const QWidget *widget = item.widget;
    QStyle *style = widget ? widget->style() : QApplication::style();
    // Where the style would put the text, then the row without it, then the text twice.
    const QRect textRect = style->subElementRect(QStyle::SE_ItemViewItemText, &item, widget);
    const int margin = style->pixelMetric(QStyle::PM_FocusFrameHMargin, nullptr, widget) + 1;
    const QRect at = textRect.adjusted(margin, 0, -margin, 0);
    const QString text = item.fontMetrics.elidedText(item.text, item.textElideMode, at.width());
    item.text.clear();
    style->drawControl(QStyle::CE_ItemViewItem, &item, painter, widget);
    const QPalette::ColorGroup group = (item.state & QStyle::State_Enabled) ? QPalette::Normal : QPalette::Disabled;
    const int flags = int(item.displayAlignment) | Qt::TextSingleLine;
    painter->save();
    painter->setFont(item.font);
    painter->setPen(colour_);
    for (const QPoint &step : kAround) painter->drawText(at.translated(step), flags, text);
    painter->setPen(item.palette.color(group, QPalette::Text));
    painter->drawText(at, flags, text);
    painter->restore();
}
