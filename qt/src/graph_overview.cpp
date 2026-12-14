// The whole graph: what the map is given, the index beside it and what a selection
// shows. Shared widget wiring lives in graph_view.cpp.
#include "graph_view.h"
#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QSignalBlocker>
#include <QToolButton>
#include <algorithm>

namespace {
// Length-prefix the source: filenames may themselves contain punctuation.
QString edgeKey(const QString &source, const QString &target) {
    return "E:" + QString::number(source.size()) + ":" + source + target;
}
} // namespace

QString GraphView::selectedPage() const {
    if (!page_.isEmpty())
        return relations_.contains(selected_) ? selected_.mid(2) : QString();
    if (selected_.startsWith("P:") && pageIds_.contains(selected_.mid(2)))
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
    QVector<GraphPage> pages;
    for (auto it = pages_.cbegin(); it != pages_.cend(); ++it) {
        if (it->journal && !journals_->isChecked())
            continue;
        pageIds_[it.key()] = pages.size();
        pages.append({it.key(), it->title});
        degrees_[it.key()] = 0;
    }
    // The map draws one tie for a pair of pages whichever way they link; the directed
    // edges stay for the evidence.
    QVector<GraphTie> ties;
    QMap<std::pair<int, int>, int> tieOf;
    for (const auto &edge : allEdges) {
        if (!pageIds_.contains(edge.sourcePage) || !pageIds_.contains(edge.targetPage))
            continue;
        edgeIds_[edgeKey(edge.sourcePage, edge.targetPage)] = edges_.size();
        edges_.push_back(edge);
        const int a = pageIds_[edge.sourcePage], b = pageIds_[edge.targetPage];
        if (a == b) {
            edgeTie_.push_back(-1);
            continue;
        }
        const auto pair = std::minmax(a, b);
        const std::pair<int, int> identity{pair.first, pair.second};
        const auto known = tieOf.constFind(identity);
        if (known == tieOf.cend()) {
            tieOf[identity] = ties.size();
            edgeTie_.push_back(ties.size());
            tieEdge_.push_back(edges_.size() - 1);
            ties.append({identity.first, identity.second, int(edge.sourceBlocks)});
            ++degrees_[edge.sourcePage];
            ++degrees_[edge.targetPage];
        } else {
            edgeTie_.push_back(*known);
            ties[*known].weight += int(edge.sourceBlocks);
        }
    }
    // The same graph as last time keeps its map as it was left, pages dragged into
    // place included; only a changed graph is laid out again.
    if (pages != mapPages_ || ties != mapTies_) {
        mapPages_ = pages;
        mapTies_ = ties;
        map_->setGraph(pages, ties);
    }
    filterIndex();
    aroundPage_->setEnabled(!pages.isEmpty());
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
    // The map shows the same selection, whoever made it.
    const auto edgeId = edgeIds_.constFind(key);
    const int tie = edgeId == edgeIds_.cend() ? -1 : edgeTie_[*edgeId];
    if (selected && key.startsWith("P:")) {
        if (map_->selectedPage() != pageIds_[page]) map_->selectPage(pageIds_[page]);
    } else if (tie >= 0) {
        if (map_->selectedTie() != tie) map_->selectTie(tie);
    } else if (map_->selectedPage() >= 0 || map_->selectedTie() >= 0) {
        map_->selectPage(-1);
    }
    if (!selected) {
        evidenceHeading_->setText(QString("All pages · %1 pages · %2 directed connections\nSelect a page or "
                                          "connection to see its source blocks.")
                                      .arg(pageIds_.size())
                                      .arg(edges_.size()));
        return;
    }
    // A tie stands for the links both ways when both exist.
    QString source, target;
    bool bothWays = false;
    if (edgeId != edgeIds_.cend()) {
        source = edges_[*edgeId].sourcePage;
        target = edges_[*edgeId].targetPage;
        bothWays = edgeIds_.contains(edgeKey(target, source));
        evidenceHeading_->setText(title(source) + (bothWays ? " ↔ " : " → ") + title(target));
    } else
        evidenceHeading_->setText(title(page) + QString(" · %1 connected page(s)").arg(degrees_.value(page)));
    QString error;
    const auto links = engine_.pageLinks(page, &error);
    QMap<QString, bool> seen;
    for (const auto &link : links) {
        if (link.sourcePage == link.targetPage || !degrees_.contains(link.sourcePage) ||
            !degrees_.contains(link.targetPage))
            continue;
        if (!source.isEmpty()) {
            const bool forward = link.sourcePage == source && link.targetPage == target;
            const bool backward = bothWays && link.sourcePage == target && link.targetPage == source;
            if (!forward && !backward)
                continue;
        }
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
