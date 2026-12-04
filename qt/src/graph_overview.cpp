// Whole-graph rendering, index and selection; shared widget wiring lives in graph_view.cpp.
#include "graph_layout.h"
#include "graph_view.h"
#include <QCheckBox>
#include <QComboBox>
#include <QFontMetrics>
#include <QGraphicsPathItem>
#include <QGraphicsScene>
#include <QGraphicsSimpleTextItem>
#include <QGraphicsView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPainter>
#include <QPainterPathStroker>
#include <QPushButton>
#include <QSignalBlocker>
#include <QToolButton>
#include <algorithm>
#include <cmath>

namespace {
// Length-prefix the source: filenames may themselves contain punctuation.
QString edgeKey(const GraphEdge &edge) {
    return "E:" + QString::number(edge.sourcePage.size()) + ":" + edge.sourcePage + edge.targetPage;
}
class OverviewCaption : public QGraphicsSimpleTextItem {
public:
    OverviewCaption(const QString &text, const QColor &background, QGraphicsItem *parent)
        : QGraphicsSimpleTextItem(text, parent), background_(background) {
        setFlag(ItemIgnoresTransformations);
        setAcceptedMouseButtons(Qt::NoButton);
    }
    QRectF boundingRect() const override {
        return QGraphicsSimpleTextItem::boundingRect().adjusted(-3, -1, 3, 1);
    }
    void paint(QPainter *p, const QStyleOptionGraphicsItem *option, QWidget *widget) override {
        p->fillRect(boundingRect(), background_);
        QGraphicsSimpleTextItem::paint(p, option, widget);
    }

private:
    QColor background_;
};
class OverviewNode : public QGraphicsItem {
public:
    OverviewNode(const QString &title, const QFont &font, const Theme &theme, int degree)
        : theme_(theme), radius_(5 + std::min(8., std::sqrt(degree))) {
        caption = new OverviewCaption(title, theme.surface, this);
        caption->setFont(font);
        caption->setBrush(theme.text);
        caption->hide();
        setFlag(ItemIsSelectable);
        setToolTip(
            title +
            QString(" · %1 connected page(s)\nClick to select; double-click to open; middle-click for a tab")
                .arg(degree));
    }
    QRectF boundingRect() const override {
        return {-radius_ - 4, -radius_ - 4, 2 * radius_ + 8, 2 * radius_ + 8};
    }
    QPainterPath shape() const override {
        QPainterPath path;
        path.addEllipse(QPointF(), radius_ + 3, radius_ + 3);
        return path;
    }
    void paint(QPainter *p, const QStyleOptionGraphicsItem *, QWidget *) override {
        p->setPen(QPen(isSelected() ? theme_.text : theme_.link, isSelected() ? 3 : 1));
        p->setBrush(theme_.link);
        p->drawEllipse(QPointF(), radius_, radius_);
    }
    OverviewCaption *caption;

private:
    Theme theme_;
    qreal radius_;
};
class OverviewEdge : public QGraphicsPathItem {
public:
    using QGraphicsPathItem::QGraphicsPathItem;
    QRectF boundingRect() const override { return QGraphicsPathItem::boundingRect().adjusted(-5, -5, 5, 5); }
    QPainterPath shape() const override {
        QPainterPathStroker stroke;
        stroke.setWidth(10);
        return stroke.createStroke(path());
    }
};
} // namespace

QString GraphView::selectedPage() const {
    if (!page_.isEmpty())
        return relations_.contains(selected_) ? selected_.mid(2) : QString();
    if (nodes_.contains(selected_))
        return selected_.mid(2);
    auto edge = edgeIds_.constFind(selected_);
    return edge == edgeIds_.cend() ? QString() : edges_[edge.value()].targetPage;
}

void GraphView::filterIndex() {
    QSignalBlocker block(index_);
    index_->clear(); // Invalidates a held middle press if a filter changes.
    QStringList keys = degrees_.keys();
    std::sort(keys.begin(), keys.end(), [this](const QString &a, const QString &b) {
        if (sort_->currentIndex() == 0 && degrees_[a] != degrees_[b])
            return degrees_[a] > degrees_[b];
        const int compare = title(a).compare(title(b), Qt::CaseInsensitive);
        return compare == 0 ? a < b : compare < 0;
    });
    for (const auto &key : keys) {
        if (!title(key).contains(filter_->text(), Qt::CaseInsensitive))
            continue;
        auto *item = new QListWidgetItem(QString("%1  · %2").arg(title(key)).arg(degrees_[key]), index_);
        item->setData(Qt::UserRole, key);
        item->setToolTip(title(key) + QString(" · %1 connected page(s)").arg(degrees_[key]));
        if (selected_ == "P:" + key)
            index_->setCurrentItem(item);
    }
}

void GraphView::rebuildOverview() {
    QString error;
    const auto allEdges = engine_.graphEdges(&error);
    QStringList keys;
    QMap<QString, int> ids;
    for (auto it = pages_.cbegin(); it != pages_.cend(); ++it) {
        if (it->journal && !journals_->isChecked())
            continue;
        ids[it.key()] = keys.size();
        keys.push_back(it.key());
        degrees_[it.key()] = 0;
    }
    QVector<std::pair<int, int>> layoutEdges;
    QMap<std::pair<int, int>, bool> undirected;
    for (const auto &edge : allEdges) {
        if (!ids.contains(edge.sourcePage) || !ids.contains(edge.targetPage))
            continue;
        edges_.push_back(edge);
        const int a = ids[edge.sourcePage], b = ids[edge.targetPage];
        const auto pair = std::minmax(a, b);
        const std::pair<int, int> identity{pair.first, pair.second};
        if (!undirected.contains(identity)) {
            undirected[identity] = true;
            layoutEdges.push_back(identity);
            ++degrees_[edge.sourcePage];
            ++degrees_[edge.targetPage];
        }
    }
    const auto points = graphLayout(keys.size(), layoutEdges);
    for (int i = 0; i < edges_.size(); ++i) {
        const auto &edge = edges_[i];
        const QPointF a = points[ids[edge.sourcePage]], b = points[ids[edge.targetPage]];
        const QPointF delta = b - a;
        const qreal length = std::max(1., std::hypot(delta.x(), delta.y()));
        const QPointF normal(-delta.y() / length, delta.x() / length);
        QPainterPath path(a);
        path.quadTo((a + b) / 2 + normal * 12, b);
        const QPointF tip = path.pointAtPercent(.65);
        const QPointF tangent = tip - path.pointAtPercent(.64);
        const qreal tangentLength = std::max(.001, std::hypot(tangent.x(), tangent.y()));
        const QPointF unit = tangent / tangentLength;
        const QPointF wing(-unit.y() * 3, unit.x() * 3);
        path.moveTo(tip - unit * 7 + wing);
        path.lineTo(tip);
        path.lineTo(tip - unit * 7 - wing);
        auto *item = new OverviewEdge(path);
        scene_->addItem(item);
        item->setPen(QPen(theme_.rule, 1.4));
        const auto key = edgeKey(edge);
        edgeIds_[key] = i;
        item->setData(0, key);
        item->setFlag(QGraphicsItem::ItemIsSelectable);
        item->setToolTip(QString("%1 → %2 · %3 source block(s)")
                             .arg(title(edge.sourcePage), title(edge.targetPage))
                             .arg(edge.sourceBlocks));
        edgeItems_.push_back(item);
    }
    for (int i = 0; i < keys.size(); ++i) {
        const auto &key = keys[i];
        auto *node = new OverviewNode(title(key), font_, theme_, degrees_[key]);
        node->setData(0, "P:" + key);
        node->setData(1, true);
        node->setPos(points[i]);
        node->setZValue(2);
        scene_->addItem(node);
        nodes_["P:" + key] = node;
    }
    scene_->setSceneRect(scene_->itemsBoundingRect().adjusted(-30, -30, 30, 30));
    filterIndex();
    aroundPage_->setEnabled(!keys.isEmpty());
    selectOverview({});
    if (!error.isEmpty())
        evidenceHeading_->setText("Graph query failed: " + error);
}

void GraphView::selectOverview(const QString &key) {
    const QString page = selectedPage();
    const bool selected = !page.isEmpty();
    openPage_->setEnabled(selected);
    openRight_->setEnabled(selected);
    exploreLocal_->setEnabled(selected);
    QSignalBlocker blocker(index_);
    index_->clearSelection();
    index_->setCurrentItem(nullptr);
    for (int row = 0; row < index_->count(); ++row)
        if (key.startsWith("P:") && index_->item(row)->data(Qt::UserRole).toString() == page)
            index_->setCurrentItem(index_->item(row));
    for (int i = 0; i < edgeItems_.size(); ++i) {
        const auto &edge = edges_[i];
        const bool highlight = key == edgeKey(edge) ||
                               (key.startsWith("P:") && (edge.sourcePage == page || edge.targetPage == page));
        edgeItems_[i]->setPen(QPen(highlight ? theme_.link : theme_.rule, highlight ? 2.5 : 1.4));
        edgeItems_[i]->setZValue(highlight ? 1 : 0);
    }
    refreshLabels();
    if (!selected) {
        evidenceHeading_->setText(QString("All pages · %1 pages · %2 directed connections\nSelect a page or "
                                          "connection to see its source blocks.")
                                      .arg(nodes_.size())
                                      .arg(edges_.size()));
        return;
    }
    QString source, target;
    if (edgeIds_.contains(key)) {
        const auto &edge = edges_[edgeIds_[key]];
        source = edge.sourcePage;
        target = edge.targetPage;
        evidenceHeading_->setText(title(source) + " → " + title(target));
    } else
        evidenceHeading_->setText(title(page) + QString(" · %1 connected page(s)").arg(degrees_.value(page)));
    QString error;
    const auto links = engine_.pageLinks(page, &error);
    QMap<QString, bool> seen;
    for (const auto &link : links) {
        if (link.sourcePage == link.targetPage || !degrees_.contains(link.sourcePage) ||
            !degrees_.contains(link.targetPage))
            continue;
        if (!source.isEmpty() && (link.sourcePage != source || link.targetPage != target))
            continue;
        if (seen.contains(link.sourceBlock))
            continue;
        seen[link.sourceBlock] = true;
        QString snippet = Engine::plain(link.text).simplified();
        if (snippet.size() > 260)
            snippet = snippet.left(259) + "…";
        auto *item = new QListWidgetItem(
            QString("%1 → %2 · %3").arg(title(link.sourcePage), title(link.targetPage), snippet), evidence_);
        item->setData(Qt::UserRole, link.sourcePage);
        item->setData(Qt::UserRole + 1, link.sourceBlock);
        item->setToolTip("Double-click to open the source block");
    }
    if (!error.isEmpty())
        evidenceHeading_->setText("Graph query failed: " + error);
    else if (evidence_->count() == 0)
        evidenceHeading_->setText(title(page) + " · No connections in this view.");
}

void GraphView::refreshLabels() {
    if (rebuilding_ || !page_.isEmpty())
        return;
    auto keys = nodes_.keys();
    std::sort(keys.begin(), keys.end(), [this](const QString &a, const QString &b) {
        if ((a == selected_) != (b == selected_))
            return a == selected_;
        const int da = degrees_.value(a.mid(2)), db = degrees_.value(b.mid(2));
        return da == db ? a < b : da > db;
    });
    const qreal scale = view_->transform().m11();
    QVector<QRectF> occupied;
    for (int i = 0; i < keys.size(); ++i) {
        auto *node = static_cast<OverviewNode *>(nodes_[keys[i]]);
        const QPoint point = view_->mapFromScene(node->pos());
        const auto size = node->caption->boundingRect().size();
        QRectF label(QPointF(point.x() + 12, point.y() - size.height() / 2), size);
        bool visible = (i < 10 || scale > .9 || node->isSelected()) &&
                       view_->viewport()->rect().contains(label.toAlignedRect());
        for (const auto &other : occupied)
            if (other.intersects(label.adjusted(-3, -2, 3, 2)))
                visible = false;
        node->caption->setVisible(visible);
        if (visible) {
            node->caption->setPos(12 / scale, -size.height() / (2 * scale));
            occupied.push_back(label);
        }
    }
}
