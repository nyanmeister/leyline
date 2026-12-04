#include "graph_view.h"
#include "history_controls.h"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCompleter>
#include <QEvent>
#include <QFontMetrics>
#include <QGraphicsPathItem>
#include <QGraphicsScene>
#include <QGraphicsSceneMouseEvent>
#include <QGraphicsTextItem>
#include <QGraphicsView>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMouseEvent>
#include <QPainterPath>
#include <QPushButton>
#include <QSignalBlocker>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QSplitter>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <algorithm>
#include <functional>

namespace {
class RelationScene : public QGraphicsScene {
public:
    std::function<void(const QString &)> centerPage, newTab;
protected:
    QGraphicsItem *pageAt(const QPointF &point) const {
        const auto transform=views().isEmpty() ? QTransform() : views().front()->viewportTransform();
        QGraphicsItem *item = itemAt(point, transform);
        while (item && !item->data(0).isValid()) item = item->parentItem();
        return item && item->data(1).toBool() ? item : nullptr;
    }
    void mouseDoubleClickEvent(QGraphicsSceneMouseEvent *event) override {
        if (auto *item = pageAt(event->scenePos())) {
            centerPage(item->data(0).toString().mid(2));
            event->accept();
        } else QGraphicsScene::mouseDoubleClickEvent(event);
    }
    void mousePressEvent(QGraphicsSceneMouseEvent *event) override {
        if (event->button() == Qt::MiddleButton) {
            if (auto *item = pageAt(event->scenePos())) {
                newTab(item->data(0).toString().mid(2));
                event->accept();
                return;
            }
        }
        QGraphicsScene::mousePressEvent(event);
    }
};
}

GraphView::GraphView(Engine &engine, const Theme &theme, const QFont &font, QWidget *parent)
    : QWidget(parent), engine_(engine), theme_(theme), font_(font) {
    setObjectName("pageGraph");
    setFont(font_);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(28, 10, 12, 8);
    auto *heading = new QLabel("Page graph");
    QFont headingFont = font_;
    headingFont.setBold(true);
    headingFont.setPointSizeF(font_.pointSizeF() + 3);
    heading->setFont(headingFont);
    layout->addWidget(heading);
    auto *top = new QHBoxLayout;
    allPages_ = new QToolButton; allPages_->setText("All pages");
    allPages_->setObjectName("graphAllPages"); allPages_->setCheckable(true);
    aroundPage_ = new QToolButton; aroundPage_->setText("Around page");
    aroundPage_->setObjectName("graphAroundPage"); aroundPage_->setCheckable(true);
    top->addWidget(allPages_); top->addWidget(aroundPage_);
    centerLabel_ = new QLabel("Center:"); top->addWidget(centerLabel_);
    center_ = new QComboBox;
    center_->setObjectName("graphCenter");
    center_->setEditable(true);
    center_->setInsertPolicy(QComboBox::NoInsert);
    center_->completer()->setCaseSensitivity(Qt::CaseInsensitive);
    center_->setMinimumWidth(110);
    center_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    top->addWidget(center_, 1);
    journals_ = new QCheckBox("Journals");
    journals_->setObjectName("graphJournals");
    top->addWidget(journals_);
    layout->addLayout(top);
    connect(allPages_, &QToolButton::clicked, this, [this] {
        if (!page_.isEmpty()) emit centerRequested({});
        else allPages_->setChecked(true);
    });
    connect(aroundPage_, &QToolButton::clicked, this, [this] {
        if (!page_.isEmpty()) { aroundPage_->setChecked(true); return; }
        QString page=selectedPage();
        if (page.isEmpty() && index_->count()) page=index_->item(0)->data(Qt::UserRole).toString();
        if (page.isEmpty() && !degrees_.isEmpty()) page=degrees_.firstKey();
        if (!page.isEmpty()) emit centerRequested(page);
    });
    auto *tools = new QHBoxLayout;
    auto tool = [this, tools](const QString &text, const char *name, auto action) {
        auto *button = new QToolButton;
        button->setObjectName(name);
        button->setText(text);
        connect(button, &QToolButton::clicked, this, action);
        tools->addWidget(button);
        return button;
    };
    tool("−", "graphZoomOut", [this] { zoom(1 / 1.2); });
    tool("+", "graphZoomIn", [this] { zoom(1.2); });
    tool("Fit", "graphFit", [this] {
        fit();
        emit viewChanged();
    });
    indexToggle_=tool("Page index", "graphIndexToggle", [this] {
        const QPointF center=view_->mapToScene(view_->viewport()->rect().center());
        indexPanel_->setVisible(indexToggle_->isChecked());
        if (indexToggle_->isChecked()) horizontal_->setSizes({indexWidth_,std::max(1,horizontal_->width()-indexWidth_)});
        const auto revision=revision_;
        QTimer::singleShot(0,this,[this,revision,center] { if (revision==revision_) { view_->centerOn(center); emit viewChanged(); } });
        emit viewChanged();
    });
    indexToggle_->setCheckable(true);
    indexToggle_->setToolTip("Show or hide the graph's searchable page index");
    auto *hint = new QLabel("Drag to pan · Ctrl+wheel to zoom");
    hint->setWordWrap(true);
    tools->addWidget(hint, 1);
    layout->addLayout(tools);

    auto *scene = new RelationScene;
    scene_ = scene;
    scene->setParent(this);
    scene->centerPage = [this](const QString &page) {
        if (page_.isEmpty()) emit pageRequested(page,{});
        else emit centerRequested(page);
    };
    scene->newTab = [this](const QString &page) { emit newTabRequested(page); };
    view_ = new QGraphicsView(scene_);
    view_->setObjectName("graphCanvas");
    view_->setRenderHint(QPainter::Antialiasing);
    view_->setFrameShape(QFrame::NoFrame);
    view_->setBackgroundBrush(theme_.surface);
    view_->setAlignment(Qt::AlignHCenter | Qt::AlignTop);
    view_->setDragMode(QGraphicsView::ScrollHandDrag);
    view_->setTransformationAnchor(QGraphicsView::AnchorUnderMouse);
    view_->setToolTip("Click a connection for source blocks; double-click a page to center it; middle-click to open a tab.");
    for (auto *bar : {view_->horizontalScrollBar(),view_->verticalScrollBar()})
        connect(bar, &QScrollBar::valueChanged, this, [this] { refreshLabels(); emit viewChanged(); });

    auto *details = new QWidget;
    auto *detailLayout = new QVBoxLayout(details);
    detailLayout->setContentsMargins(0, 6, 0, 0);
    evidenceHeading_ = new QLabel("Select a connection to see its source blocks.");
    evidenceHeading_->setObjectName("graphEvidenceHeading");
    evidenceHeading_->setWordWrap(true);
    detailLayout->addWidget(evidenceHeading_);
    auto *actions = new QHBoxLayout;
    openPage_ = new QPushButton("Open page");
    openPage_->setObjectName("graphOpenPage");
    openRight_ = new QPushButton("Open on right");
    openRight_->setObjectName("graphOpenRight");
    actions->addWidget(openPage_);
    actions->addWidget(openRight_);
    exploreLocal_=new QPushButton("Explore local graph");
    exploreLocal_->setObjectName("graphExploreLocal");
    actions->addWidget(exploreLocal_);
    connect(exploreLocal_, &QPushButton::clicked, this, [this] {
        const auto page=selectedPage(); if (!page.isEmpty()) emit centerRequested(page);
    });
    actions->addStretch();
    detailLayout->addLayout(actions);
    evidence_ = new QListWidget;
    evidence_->setObjectName("graphEvidence");
    evidence_->setWordWrap(true);
    detailLayout->addWidget(evidence_);
    auto *split = new QSplitter(Qt::Vertical);
    split->setChildrenCollapsible(false);
    split->addWidget(view_);
    split->addWidget(details);
    split->setSizes({500, 220});
    indexPanel_=new QWidget;
    indexPanel_->setObjectName("graphIndexPanel");
    auto *indexLayout=new QVBoxLayout(indexPanel_); indexLayout->setContentsMargins(0,0,6,0);
    filter_=new QLineEdit; filter_->setObjectName("graphFilter");
    filter_->setPlaceholderText("Find in graph…"); filter_->setClearButtonEnabled(true);
    indexLayout->addWidget(filter_);
    sort_=new QComboBox; sort_->setObjectName("graphSort");
    sort_->addItems({"Most connected","Alphabetical"}); indexLayout->addWidget(sort_);
    index_=new QListWidget; index_->setObjectName("graphIndex"); index_->setUniformItemSizes(true);
    index_->setMinimumWidth(100);
    index_->setToolTip("Select without moving the map; double-click to open; middle-click for a new tab");
    indexLayout->addWidget(index_);
    horizontal_=new QSplitter; horizontal_->setChildrenCollapsible(false);
    horizontal_->addWidget(indexPanel_); horizontal_->addWidget(split);
    horizontal_->setStretchFactor(0,0); horizontal_->setStretchFactor(1,1);
    horizontal_->setSizes({240,850}); layout->addWidget(horizontal_,1);
    connect(horizontal_, &QSplitter::splitterMoved, this, [this] {
        if (indexPanel_->isVisible()) indexWidth_=horizontal_->sizes().first();
        emit viewChanged();
    });
    connect(filter_, &QLineEdit::textChanged, this, [this] { filterIndex(); emit viewChanged(); });
    connect(sort_, &QComboBox::currentIndexChanged, this, [this] { filterIndex(); emit viewChanged(); });
    connect(index_, &QListWidget::currentItemChanged, this, [this](QListWidgetItem *item) {
        if (!item) return;
        const QString key="P:"+item->data(Qt::UserRole).toString();
        QSignalBlocker blocker(scene_); scene_->clearSelection();
        if (auto *node=nodes_.value(key)) node->setSelected(true);
        selectRelation(key); emit viewChanged();
    });
    connect(index_, &QListWidget::itemActivated, this, [this](QListWidgetItem *item) {
        emit pageRequested(item->data(Qt::UserRole).toString(),{});
    });
    history_ = new HistoryControls(theme_, this);
    connect(history_->back, &QToolButton::clicked, this, [this] { focusCanvas(); emit backRequested(); });
    connect(history_->forward, &QToolButton::clicked, this, [this] { focusCanvas(); emit forwardRequested(); });
    connect(center_, &QComboBox::activated, this, [this](int index) {
        QString page = center_->itemData(index).toString();
        if (!page.isEmpty() && page != page_) emit centerRequested(page);
    });
    connect(journals_, &QCheckBox::toggled, this, [this] { rebuild(); refreshLabels(); emit viewChanged(); });
    connect(scene_, &QGraphicsScene::selectionChanged, this, [this] {
        auto items = scene_->selectedItems();
        selectRelation(items.isEmpty() ? QString() : items.first()->data(0).toString());
        emit viewChanged();
    });
    connect(openPage_, &QPushButton::clicked, this, [this] {
        const auto page=selectedPage(); if (!page.isEmpty()) emit pageRequested(page, {});
    });
    connect(openRight_, &QPushButton::clicked, this, [this] {
        const auto page=selectedPage(); if (!page.isEmpty()) emit rightRequested(page, {});
    });
    connect(evidence_, &QListWidget::itemActivated, this, [this](QListWidgetItem *item) {
        emit pageRequested(item->data(Qt::UserRole).toString(), item->data(Qt::UserRole + 1).toString());
    });
    // Reparenting into the splitters sends synchronous events. Install only
    // after every widget used by eventFilter exists.
    view_->installEventFilter(this);
    view_->viewport()->installEventFilter(this);
    index_->viewport()->installEventFilter(this);
}

QString GraphView::title(const QString &path) const {
    auto it = pages_.constFind(path);
    return it == pages_.cend() ? path : it->title;
}

GraphView::~GraphView() {
    // Scene deletion emits selectionChanged. Stop those callbacks and destroy
    // it while our relation map and the view widgets still exist.
    rebuilding_=true;
    view_->removeEventFilter(this);
    view_->viewport()->removeEventFilter(this);
    index_->viewport()->removeEventFilter(this);
    disconnect(scene_, nullptr, this, nullptr);
    delete scene_;
}

void GraphView::setPage(const QString &page, const GraphState &saved) {
    page_ = page;
    QSignalBlocker centerBlock(center_), journalBlock(journals_), filterBlock(filter_), sortBlock(sort_), toggleBlock(indexToggle_);
    center_->clear();
    pages_.clear();
    for (const auto &p : engine_.pages()) {
        pages_.insert(p.path, p);
        if (!p.journal || p.path == page) center_->addItem(p.title, p.path);
    }
    center_->setCurrentIndex(center_->findData(page));
    journals_->setChecked(saved.journals);
    filter_->setText(saved.filter); sort_->setCurrentIndex(saved.sort==1 ? 1 : 0);
    indexWidth_=std::max(100,saved.indexWidth);
    indexToggle_->setChecked(saved.indexVisible);
    const bool whole=page.isEmpty();
    view_->setToolTip(whole ? "Click a page or connection for source blocks; double-click a page to open; middle-click for a new tab."
                           : "Click for source blocks; double-click a page to center it; middle-click for a new tab.");
    allPages_->setChecked(whole); aroundPage_->setChecked(!whole);
    centerLabel_->setVisible(!whole); center_->setVisible(!whole);
    indexToggle_->setVisible(whole); indexPanel_->setVisible(whole && saved.indexVisible);
    exploreLocal_->setVisible(whole);
    if (whole && saved.indexVisible) horizontal_->setSizes({indexWidth_,std::max(1,horizontal_->width()-indexWidth_)});
    rebuild();
    for (auto *item : scene_->items()) {
        if (!saved.selected.isEmpty() && item->data(0).toString() == saved.selected &&
            item->flags().testFlag(QGraphicsItem::ItemIsSelectable)) {
            item->setSelected(true);
            break;
        }
    }
    const auto revision = ++revision_;
    QTimer::singleShot(0, this, [this, revision, saved] {
        if (revision != revision_) return;
        if (!saved.positioned && page_.isEmpty()) { fit(); emit viewChanged(); return; }
        const qreal scale = saved.positioned ? saved.zoom :
            std::min<qreal>(1, std::max<qreal>(.35, (view_->viewport()->width() - 10) / 1100.));
        view_->setTransform(QTransform::fromScale(scale, scale));
        if (saved.positioned) view_->centerOn(saved.center);
        else view_->centerOn(550, view_->viewport()->height() / (2 * scale));
        refreshLabels();
        emit viewChanged();
    });
}

GraphState GraphView::state() const {
    GraphState state{journals_->isChecked(), selected_, view_->transform().m11(),
                     view_->mapToScene(view_->viewport()->rect().center()), true};
    state.indexVisible=indexToggle_->isChecked(); state.filter=filter_->text();
    state.sort=sort_->currentIndex(); state.indexWidth=indexWidth_;
    return state;
}
void GraphView::fit() {
    if (!scene_->sceneRect().isEmpty()) view_->fitInView(scene_->sceneRect(),Qt::KeepAspectRatio);
    refreshLabels();
}
void GraphView::setHistoryAvailable(bool back, bool forward) { history_->setAvailable(back, forward); history_->raise(); }
void GraphView::focusCanvas() { view_->setFocus(); }
void GraphView::setDocumentFont(const QFont &font) { font_ = font; setFont(font); }
void GraphView::zoom(qreal factor) {
    const qreal current = view_->transform().m11();
    view_->scale(std::clamp(current * factor, .15, 3.) / current,
                 std::clamp(current * factor, .15, 3.) / current);
    refreshLabels();
    emit viewChanged();
}

bool GraphView::eventFilter(QObject *watched, QEvent *event) {
    if (watched==index_->viewport()) {
        auto *mouse=dynamic_cast<QMouseEvent *>(event);
        if (mouse && mouse->button()==Qt::MiddleButton) {
            if (event->type()==QEvent::MouseButtonPress) {
                middleIndex_=index_->indexAt(mouse->position().toPoint()); return true;
            }
            if (event->type()==QEvent::MouseButtonRelease) {
                const auto released=index_->indexAt(mouse->position().toPoint());
                const auto pressed=middleIndex_; middleIndex_=QPersistentModelIndex();
                if (pressed.isValid() && pressed==released)
                    emit newTabRequested(pressed.data(Qt::UserRole).toString());
                return true;
            }
            if (event->type()==QEvent::MouseButtonDblClick) return true;
        }
        return QWidget::eventFilter(watched,event);
    }
    if (event->type() == QEvent::KeyPress) {
        auto *key = static_cast<QKeyEvent *>(event);
        QWidget *focus = QApplication::focusWidget();
        if (key->key() == Qt::Key_Backspace && (focus == view_ || focus == view_->viewport()) &&
            (key->modifiers() == Qt::NoModifier || key->modifiers() == Qt::ShiftModifier)) {
            if (key->modifiers() == Qt::ShiftModifier) emit forwardRequested();
            else emit backRequested();
            return true;
        }
    }
    if (event->type() == QEvent::Wheel) {
        auto *wheel = static_cast<QWheelEvent *>(event);
        if (wheel->modifiers() == Qt::ControlModifier) {
            zoom(wheel->angleDelta().y() > 0 ? 1.2 : 1 / 1.2);
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void GraphView::selectRelation(const QString &key) {
    selected_ = key;
    evidence_->clear();
    if (page_.isEmpty()) { selectOverview(key); return; }
    auto it = relations_.constFind(key);
    const bool found = it != relations_.cend();
    openPage_->setEnabled(found);
    openRight_->setEnabled(found);
    if (!found) {
        evidenceHeading_->setText("Select a connection to see its source blocks.");
        return;
    }
    const QString neighbor = key.mid(2);
    const bool incoming = key.startsWith("I:");
    evidenceHeading_->setText(QString("%1 · %2 source block%3")
        .arg(incoming ? title(neighbor) + " → " + title(page_) : title(page_) + " → " + title(neighbor))
        .arg(it->size()).arg(it->size() == 1 ? "" : "s"));
    for (const GraphLink &link : *it) {
        QString snippet = Engine::plain(link.text).simplified();
        if (snippet.size() > 260) snippet = snippet.left(259) + "…";
        auto *item = new QListWidgetItem(QString("%1 · %2%3")
            .arg(title(link.sourcePage), link.kind == "page" ? "" : link.kind + " ref · ", snippet));
        item->setData(Qt::UserRole, link.sourcePage);
        item->setData(Qt::UserRole + 1, link.sourceBlock);
        item->setToolTip("Double-click to open the source block");
        evidence_->addItem(item);
    }
}

void GraphView::rebuild() {
    QScopedValueRollback<bool> rebuilding(rebuilding_,true);
    QSignalBlocker block(scene_);
    scene_->clear();
    nodes_.clear(); edgeItems_.clear(); edges_.clear(); edgeIds_.clear(); degrees_.clear();
    relations_.clear();
    selected_.clear();
    evidence_->clear();
    openPage_->setEnabled(false);
    openRight_->setEnabled(false);
    evidenceHeading_->setText("Select a connection to see its source blocks.");
    if (page_.isEmpty()) { rebuildOverview(); return; }

    QString error;
    for (const GraphLink &link : engine_.pageLinks(page_, &error)) {
        if (link.sourcePage == link.targetPage) continue;
        QString neighbor = link.sourcePage == page_ ? link.targetPage : link.sourcePage;
        auto it = pages_.constFind(neighbor);
        if (it == pages_.cend() || (it->journal && !journals_->isChecked())) continue;
        QString key = (link.sourcePage == page_ ? "O:" : "I:") + neighbor;
        auto &blocks = relations_[key];
        auto existing = std::find_if(blocks.begin(), blocks.end(), [&link](const GraphLink &other) {
            return other.sourceBlock == link.sourceBlock;
        });
        if (existing == blocks.end()) blocks.push_back(link);
        else if (existing->kind != link.kind) existing->kind = "page + block";
    }
    QStringList incoming, outgoing;
    for (auto it = relations_.cbegin(); it != relations_.cend(); ++it)
        (it.key().startsWith("I:") ? incoming : outgoing).push_back(it.key());
    auto byTitle = [this](const QString &a, const QString &b) {
        return title(a.mid(2)).compare(title(b.mid(2)), Qt::CaseInsensitive) < 0;
    };
    std::sort(incoming.begin(), incoming.end(), byTitle);
    std::sort(outgoing.begin(), outgoing.end(), byTitle);

    const qreal cardW = 270, cardH = 38, step = 49;
    const int rows = std::max(incoming.size(), outgoing.size());
    const qreal centerY = 58;
    const qreal centerX = 413;
    auto node = [this, cardW, cardH](qreal x, qreal y, const QString &label,
                                      const QString &key, bool center) {
        QPainterPath shape;
        shape.addRoundedRect(x, y, cardW, cardH, 9, 9);
        auto *box = scene_->addPath(shape, QPen(center ? theme_.link : theme_.rule, center ? 2 : 1),
                                     center ? theme_.refBg : theme_.surface.lighter(125));
        box->setZValue(2);
        if (!center) {
            box->setData(0, key);
            box->setData(1, true);
            box->setFlag(QGraphicsItem::ItemIsSelectable);
            box->setToolTip("Click for link evidence; double-click to center this page");
        }
        QFont font = font_;
        font.setBold(center);
        QString text = QFontMetrics(font).elidedText(label, Qt::ElideRight, int(cardW - 28));
        auto *caption = new QGraphicsTextItem(text, box);
        caption->setAcceptedMouseButtons(Qt::NoButton);
        caption->setFont(font);
        caption->setDefaultTextColor(theme_.text);
        caption->setPos(x + 10, y + (cardH - QFontMetrics(font).height()) / 2 - 4);
    };
    auto heading = [this](qreal x, const QString &label) {
        auto *item = scene_->addText(label);
        item->setFont(font_);
        item->setDefaultTextColor(theme_.muted);
        item->setPos(x, 136);
    };
    heading(28, QString("LINKS TO THIS PAGE · %1").arg(incoming.size()));
    heading(802, QString("REFERENCED FROM THIS PAGE · %1").arg(outgoing.size()));
    for (bool left : {true, false}) {
        const int count = left ? incoming.size() : outgoing.size();
        if (!count) continue;
        qreal trunk = left ? 355 : 730;
        qreal root = left ? centerX : centerX + cardW;
        auto *branch = scene_->addLine(root, centerY + cardH / 2, trunk, centerY + cardH / 2,
                                        QPen(theme_.muted, 2));
        branch->setZValue(0);
        auto *spine = scene_->addLine(trunk, centerY + cardH / 2, trunk,
                                     176 + (count - 1) * step + cardH / 2,
                                     QPen(theme_.muted, 2));
        spine->setZValue(0);
    }

    auto drawSide = [this, &node, cardW, cardH, step]
                    (const QStringList &keys, bool left) {
        qreal x = left ? 28 : 802;
        for (int i = 0; i < keys.size(); ++i) {
            const QString &key = keys[i];
            qreal y = 176 + i * step;
            QPainterPath path;
            path.moveTo(left ? x + cardW : 730, y + cardH / 2);
            path.lineTo(left ? 355 : x, y + cardH / 2);
            auto *edge = scene_->addPath(path, QPen(theme_.link, 4, Qt::SolidLine, Qt::RoundCap));
            edge->setZValue(1);
            edge->setData(0, key);
            edge->setFlag(QGraphicsItem::ItemIsSelectable);
            edge->setToolTip(QString("%1 source block(s); click for evidence")
                             .arg(relations_[key].size()));
            node(x, y, title(key.mid(2)) + QString("  (%1)").arg(relations_[key].size()), key, false);
        }
    };
    drawSide(incoming, true);
    drawSide(outgoing, false);
    node(centerX, centerY, title(page_), {}, true);
    scene_->setSceneRect(0, 0, 1100, std::max<qreal>(240, 190 + rows * step));
    if (!error.isEmpty()) evidenceHeading_->setText("Graph query failed: " + error);
    else if (relations_.isEmpty()) evidenceHeading_->setText("No page links in this view.");
}
