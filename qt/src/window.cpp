#include "window.h"
#include "backdrop.h"
#include "recycle_dialog.h"
#include <QScopedValueRollback>
#include "favorites.h"
#include "keymap.h"
#include "text_fold.h"
#include "trace.h"
#include "tabbar.h"
#include "graph_setup.h"
#include <QMessageBox>
#include "setup_wizard.h"
#include "spelling.h"
#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QContextMenuEvent>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <cstdlib>
#include <QMenu>
#include <QMouseEvent>
#include <QKeyEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollBar>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSplitter>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>

static QIcon newPageIcon(const QColor &ink, const QColor &accent);  // below, beside newPage

Window::Window(Engine &engine, const Theme &theme, Settings settings)
    : engine_(engine), theme_(theme), settings_(settings), library_(engine.path()) {
    Spelling::setKeyboard(settings_.spellKeyboard);  // before any editor loads the dictionary
    folds_->overrides = library_.folds();
    setWindowTitle("Leyline");
    refreshPages();
    sidebar_ = new Sidebar;
    sidebar_->setObjectName("pageSidebar");
    auto *side = new QVBoxLayout(sidebar_);
    side->setContentsMargins(8, 8, 8, 8);
    side->setSpacing(6);
    // The title row holds the graph's name, or, while the filter box has text, the offer
    // to search every page for it (mockup B, 2026-10-22): the same row, so nothing shifts.
    graphName_ = new QLabel(QFileInfo(engine.path()).fileName());
    graphName_->setObjectName("graphName");
    graphName_->setTextInteractionFlags(Qt::LinksAccessibleByMouse);
    connect(graphName_, &QLabel::linkActivated, this, [this](const QString &) { handOffToPalette(); });
    side->addWidget(graphName_);
    search_ = new QLineEdit;
    search_->setObjectName("globalSearch");
    search_->setPlaceholderText("Filter pages");
    search_->setClearButtonEnabled(true);
    search_->setToolTip("Filters the page list as you type; Enter or Ctrl+K searches every page for the text");
    side->addWidget(search_);
    folds_->sourceFolds = settings_.foldsToFiles;
    setFoldAccents(settings_.foldAccents);
    Trace::setEnabled(settings_.traceTimings || Trace::enabled());
    auto feature = [this, side](const QString &text, const char *name, auto action) {
        auto *button = new QPushButton;
        button->setObjectName(name);
        button->setText(text);
        button->setFont(settings_.font());
        button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        button->setCheckable(true);
        connect(button, &QPushButton::clicked, this, action);
        side->addWidget(button);
        return button;
    };
    // A pane-opener's highlight shows where the reader is, not a toggle the click flips.
    // Qt flips a checkable button on every click, so clicking the lit one (already there)
    // would blank it while the reader stayed put (asked 2026-10-28). updateTabs re-asserts
    // the lit state from the primary's location, so a second click just keeps you there.
    journalsButton_ = feature("Journals", "navJournals", [this] { go({Location::Journals, {}, {}}); updateTabs(); });
    graphButton_ = feature("Page graph", "navGraph", [this] {
        if (primary_->state() && primary_->location().kind==Location::Graph && primary_->location().key.isEmpty()) primary_->focusSurface();
        else go({Location::Graph, {}, {}});
        updateTabs();
    });
    graphButton_->setToolTip("Show all pages and connections; Ctrl+G opens the current page's local graph");
    graphButton_->setEnabled(!pages_.isEmpty());
    // Recent and Pinned replace the page list in place, the way the graph name opens the
    // graph list (asked 2026-10-28): a click shows the list, another click (or Esc, or
    // opening a row) puts the pages back. They no longer spend a reading pane.
    recentButton_ = feature("Recent", "navRecent",
        [this] { showList(listMode_ == ListMode::Recent ? ListMode::Pages : ListMode::Recent); });
    recentButton_->setToolTip("Recently visited pages and views, in place of the page list");
    pinnedButton_ = feature("Pinned", "navPinned",
        [this] { showList(listMode_ == ListMode::Pinned ? ListMode::Pages : ListMode::Pinned); });
    pinnedButton_->setToolTip("Pinned pages, graphs and searches, in place of the page list");
    styleNav();
    auto *pinsRow = new QHBoxLayout;
    side->removeWidget(pinnedButton_);
    pinsRow->addWidget(pinnedButton_, 1);
    pinCurrent_ = new QToolButton;
    pinCurrent_->setObjectName("pinCurrent");
    pinCurrent_->setText("☆");
    pinCurrent_->setCheckable(true);
    pinCurrent_->setToolTip("Pin the current primary page, graph or search");
    connect(pinCurrent_, &QToolButton::clicked, this, [this] {
        QString error;
        if (!togglePin(engine_, library_, primary_->location(), &error) && !error.isEmpty())
            showStatus("Pin kept on this machine only: " + error);
        refreshLibraryViews(Location::Pinned);
        updateTabs();
    });
    pinsRow->addWidget(pinCurrent_);
    side->addLayout(pinsRow);
    pagesButton_ = new QToolButton;
    pagesButton_->setObjectName("pagesSection");
    pagesButton_->setText(QString("Pages · %1").arg(std::count_if(pages_.cbegin(), pages_.cend(), [](const auto &p) { return !p.journal; })));
    pagesButton_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    pagesButton_->setArrowType(Qt::DownArrow);
    pagesButton_->setCheckable(true);
    pagesButton_->setChecked(true);
    auto *pagesRow = new QHBoxLayout;
    pagesRow->addWidget(pagesButton_);
    pagesRow->addStretch(1);
    // New Page beside Pages (asked 2026-10-23; icon D with the words, and G, picked on
    // the 2026-10-27 sheet): the newcomer's way to a page. The click opens a name field
    // above the list, not a dialog; "#Page and click it" stays the fast way.
    auto *plus = new QToolButton;
    plus->setObjectName("newPage");
    plus->setIcon(newPageIcon(theme_.newPageInk, theme_.accent));
    plus->setText("New Page");
    plus->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    plus->setToolTip("New Page  (Ctrl+N)");
    connect(plus, &QToolButton::clicked, this, [this] { newPage(); });
    pagesRow->addWidget(plus);
    side->addLayout(pagesRow);
    newPageEntry_ = new QLineEdit;
    newPageEntry_->setObjectName("newPageEntry");
    newPageEntry_->setPlaceholderText("Page name");
    newPageEntry_->hide();
    connect(newPageEntry_, &QLineEdit::returnPressed, this, [this] { newPage(newPageEntry_->text()); });
    side->addWidget(newPageEntry_);
    newPageHint_ = new QLabel("Enter creates the page · Esc cancels");
    newPageHint_->setObjectName("newPageHint");
    QFont hintFont = font();
    hintFont.setPointSizeF(hintFont.pointSizeF() * 0.85);
    newPageHint_->setFont(hintFont);
    newPageHint_->setStyleSheet(QString("color: %1").arg(theme_.muted.name()));
    newPageHint_->hide();
    side->addWidget(newPageHint_);
    auto *openFolder = new QPushButton("Open Logseq folder…");
    auto *newGraph = new QPushButton("New graph…");
    newGraph->setObjectName("newGraph");
    reloadButton_ = new QPushButton("Reload files  (Ctrl+R)");
    reloadButton_->hide();
    // Two buttons in one row (asked 2026-10-27, mockup A): the everyday settings and
    // the switches with their costs.
    optionsButton_ = new QPushButton("Options…");
    optionsButton_->setObjectName("options");
    optionsButton_->setToolTip("Theme, font, column width, scrolling and spelling (Ctrl+,)");
    advancedButton_ = new QPushButton("Advanced…");
    advancedButton_->setObjectName("advancedOptions");
    advancedButton_->setToolTip("Switches with their costs spelled out: indentation, files, matching, timings");
    for (auto *button : {optionsButton_, advancedButton_}) button->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    pageList_ = new QListWidget;
    pageList_->setObjectName("pageIndex");
    pageList_->setToolTip("Middle-click: new tab · Right-click: page actions");
    pageList_->setFrameShape(QFrame::NoFrame);
    pageList_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    pageList_->setUniformItemSizes(true);
    pageList_->setItemDelegate(new OutlinedItems(pageList_));
    side->addWidget(pageList_, 1);
    graphList_ = new QListWidget;
    graphList_->setObjectName("graphIndex");
    graphList_->setFrameShape(QFrame::NoFrame);
    graphList_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    graphList_->setItemDelegate(new OutlinedItems(graphList_));
    graphList_->hide();
    side->addWidget(graphList_, 1);
    libraryList_ = new QListWidget;  // Recent or Pinned, by listMode_, in the page list's place
    libraryList_->setObjectName("libraryIndex");
    libraryList_->setToolTip("Middle-click: open in a new tab");
    libraryList_->setFrameShape(QFrame::NoFrame);
    libraryList_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    libraryList_->setUniformItemSizes(true);
    libraryList_->setItemDelegate(new OutlinedItems(libraryList_));
    libraryList_->hide();
    side->addWidget(libraryList_, 1);
    // The plain name is a button too: a click lists the graphs in place of the pages
    // (mockup D, 2026-10-27), another click puts the pages back. Not before the
    // lists exist: the filter reads them, and setCursor already sends an event.
    graphName_->installEventFilter(this);
    // The filter compares against the lists, so every watched widget joins here, once
    // they all exist. Installed where each widget is made, an early event (a style
    // sheet polishes a widget at once) reaches the filter with list pointers unset.
    newPageEntry_->installEventFilter(this);  // Esc cancels; an empty field goes with the focus
    pageList_->viewport()->installEventFilter(this);
    libraryList_->viewport()->installEventFilter(this);  // middle-click opens a background tab
    graphName_->setCursor(Qt::PointingHandCursor);
    connect(pagesButton_, &QToolButton::clicked, this, [this](bool visible) {
        pageList_->setVisible(visible);
        pagesButton_->setArrowType(visible ? Qt::DownArrow : Qt::RightArrow);
    });
    side->addStretch();
    side->addWidget(openFolder);
    side->addWidget(newGraph);
    side->addWidget(reloadButton_);
    auto *settingsRow = new QHBoxLayout;
    settingsRow->setSpacing(side->spacing());
    settingsRow->addWidget(optionsButton_, 1);
    settingsRow->addWidget(advancedButton_, 1);
    side->addLayout(settingsRow);
    status_ = new QLabel;
    QString recoveryError;
    if (!Engine::setRecoveryLimit(settings_.recoverySnapshots, &recoveryError)) showStatus(recoveryError);
    status_->setObjectName("windowStatus");
    // A draft the engine kept because the file could not be written (a handle held
    // open, a read-only folder) is retried here until it lands.
    draftRetry_ = new QTimer(this);
    draftRetry_->setInterval(5000);
    connect(draftRetry_, &QTimer::timeout, this, &Window::retryDrafts);
    status_->setWordWrap(true);
    status_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    showStatus(QString("%1 pages · %2 blocks · read-only").arg(pages_.size()).arg(engine_.blockCount()));
    side->addWidget(status_);
    filterPages({});
    updateTitleRow();
    applyBackdrop();

    primary_ = new Reader(engine_, pages_, theme_, settings_, library_, false);
    secondary_ = new Reader(engine_, pages_, theme_, settings_, library_, true);
    secondary_->hide();
    adoptLocalPins();
    refreshLibraryViews(Location::Recent);  // seed the nav-button counts from the library
    refreshLibraryViews(Location::Pinned);
    panes_ = new QSplitter;
    panes_->setObjectName("readerPanes");
    panes_->setChildrenCollapsible(false);
    panes_->setHandleWidth(5);
    panes_->addWidget(primary_);
    panes_->addWidget(secondary_);
    panes_->setStretchFactor(0, 1);
    panes_->setStretchFactor(1, 1);
    tabBar_ = new TabBar;
    tabBar_->setMarks(theme_.paneA, theme_.paneB);
    sidebarToggle_ = new QToolButton;
    sidebarToggle_->setObjectName("sidebarToggle");
    sidebarToggle_->setAccessibleName("Toggle page list");
    sidebarToggle_->setCheckable(true);
    sidebarToggle_->setChecked(true);
    sidebarToggle_->setAutoRaise(true);
    sidebarToggle_->setFocusPolicy(Qt::NoFocus);
    sidebarToggle_->setFixedSize(24, 24);
    sidebarToggle_->setToolTip("Hide page list (Ctrl+B)");
    QPixmap sidebarIcon(18, 16);
    sidebarIcon.fill(Qt::transparent);
    {
        QPainter painter(&sidebarIcon);
        painter.setPen(theme_.muted);
        painter.drawRect(1, 1, 16, 13);
        painter.drawLine(6, 1, 6, 14);
        painter.fillRect(3, 3, 2, 9, theme_.muted);
    }
    sidebarToggle_->setIcon(QIcon(sidebarIcon));
    connect(sidebarToggle_, &QToolButton::clicked, this, &Window::toggleSidebar);
    auto *tabsRow = new QHBoxLayout;
    tabsRow->setContentsMargins(2, 0, 4, 0);
    tabsRow->setSpacing(2);
    tabsRow->addWidget(sidebarToggle_);
    tabsRow->addWidget(tabBar_, 1);
    // Asked 2026-10-21: the keys overlay by mouse, at the right end of the tab row.
    auto *help = new QToolButton;
    help->setObjectName("helpButton");
    help->setText("Help");
    help->setAutoRaise(true);
    help->setFocusPolicy(Qt::NoFocus);
    help->setToolTip("Keys and what they do (?)");
    connect(help, &QToolButton::clicked, this, [this] { activeReader()->openHelp(); });
    tabsRow->addWidget(help);
    auto *reader = new QWidget;
    auto *readerLayout = new QVBoxLayout(reader);
    readerLayout->setContentsMargins(0, 0, 0, 0);
    readerLayout->setSpacing(0);
    readerLayout->addLayout(tabsRow);
    readerLayout->addWidget(panes_, 1);
    auto *split = new QSplitter;
    split->addWidget(sidebar_);
    split->addWidget(reader);
    split->setStretchFactor(0, 0);
    split->setStretchFactor(1, 1);
    split->setSizes({230, 1000});
    split->setHandleWidth(1);
    setCentralWidget(split);

    connect(tabBar_, &QTabBar::currentChanged, this, &Window::selectTab);
    connect(tabBar_, &TabBar::closeRequested, this, &Window::closeTab);
    connect(tabBar_, &TabBar::secondaryRequested, this, &Window::toggleSecondary);
    // A left-drag reorder moves tab data with the tab; only the index that
    // carries the right pane's marker has to be found again.
    connect(tabBar_, &QTabBar::tabMoved, this, [this] { updateTabs(); });
    for (Reader *pane : {primary_, secondary_}) {
        connect(pane, &Reader::newTabRequested, this, [this](const Location &loc) { addTab(loc); });
        connect(pane, &Reader::rightRequested, this, [this](const Location &loc) {
            const int index = addTab(loc);
            toggleSecondary(index);
            primary_->focusSurface();
        });
        connect(pane, &Reader::navigated, this, [this, pane] { onNavigation(pane); });
        connect(pane, &Reader::folded, this, [this, pane] {
            Reader *other = pane == primary_ ? secondary_ : primary_;
            if (other->state() && other->state() == pane->state()) other->render(true);
        });
        connect(pane, &Reader::message, this, [this](const QString &text) { showStatus(text); });
        connect(pane, &Reader::warning, this, [this](const QString &text) { showStatus(text, true); });
        connect(pane, &Reader::assetsFolderCreated, this, [this] { setAssetsRoot(QDir(sourcePath_).filePath("assets")); });
        pane->beforeNavigation=[this,pane]{
            auto *other=pane==primary_ ? secondary_ : primary_;
            return !other->state() || other->state()!=pane->state() || other->finishEditing();
        };
        connect(pane,&Reader::sourceChanged,this,&Window::sourceUpdated);
        connect(pane,&Reader::draftRetained,this,&Window::scheduleDraftRetry);
        connect(pane,&Reader::folded,this,[this,pane]{
            Reader *other=pane==primary_ ? secondary_ : primary_;
            if(other->state())other->render(true);  // folds are shared by every pane
        });
        connect(pane, &Reader::identitiesChanged, this, [this](const QHash<QString, QString> &map) {
            QHash<QString, bool> renamed;
            // Apply moves after unchanged entries, as SQLite's OR REPLACE does.
            for (auto it = folds_->overrides.cbegin(); it != folds_->overrides.cend(); ++it)
                if (remapFoldKey(it.key(), map) == it.key())
                    renamed.insert(it.key(), it.value());
            for (auto it = folds_->overrides.cbegin(); it != folds_->overrides.cend(); ++it) {
                const auto key = remapFoldKey(it.key(), map);
                if (key != it.key())
                    renamed.insert(key, it.value());
            }
            folds_->overrides = std::move(renamed);
            QSet<QString> revealed;
            for (const auto &id : folds_->revealed)
                revealed.insert(map.value(id, id));
            folds_->revealed = std::move(revealed);
            library_.renameFolds(map);
            for (auto &state : tabs_) {
                for (auto &loc : state->history)
                    if (map.contains(loc.focus))
                        loc.focus = map.value(loc.focus);
            }
        });
    }
    connect(search_, &QLineEdit::textChanged, this, [this](const QString &text) {
        switch (listMode_) {
        case ListMode::Pages:
            filterPages(text);
            return;
        case ListMode::Graphs:
            fillGraphList(graphList_, graphRows_, true, text.trimmed());
            for (int i = 0; i < graphList_->count(); ++i)
                if (graphList_->item(i)->flags() & Qt::ItemIsEnabled) { graphList_->setCurrentRow(i); break; }
            return;
        case ListMode::Recent:
        case ListMode::Pinned:
            fillLibraryList(text.trimmed());
            for (int i = 0; i < libraryList_->count(); ++i)
                if (libraryList_->item(i)->flags() & Qt::ItemIsEnabled) { libraryList_->setCurrentRow(i); break; }
            return;
        }
    });
    connect(search_, &QLineEdit::textChanged, this, &Window::updateTitleRow);
    connect(search_, &QLineEdit::returnPressed, this, [this] {
        if (listMode_ == ListMode::Graphs) chooseGraph(graphList_->currentItem());
        else if (listOverlay()) openLibraryItem(libraryList_->currentItem());
        else handOffToPalette();
    });
    connect(graphList_, &QListWidget::itemClicked, this, &Window::chooseGraph);
    connect(graphList_, &QListWidget::itemActivated, this, &Window::chooseGraph);
    connect(libraryList_, &QListWidget::itemClicked, this, &Window::openLibraryItem);
    connect(libraryList_, &QListWidget::itemActivated, this, &Window::openLibraryItem);
    auto activate = [this](QListWidgetItem *item) {
        const QString path = item->data(Qt::UserRole).toString();
        if (path == "journals") go({Location::Journals, {}, {}});
        else go({Location::PageView, path, {}});
    };
    connect(pageList_, &QListWidget::itemActivated, this, activate);
    connect(pageList_, &QListWidget::itemClicked, this, activate);
    connect(openFolder, &QPushButton::clicked, this, &Window::openSourceFolder);
    connect(newGraph, &QPushButton::clicked, this, &Window::newGraph);
    connect(reloadButton_, &QPushButton::clicked, this, &Window::reloadFiles);
    lifecycleWatch_ = new QTimer(this);
    lifecycleWatch_->setObjectName("lifecycleWatch");
    lifecycleWatch_->setInterval(30000);
    connect(lifecycleWatch_, &QTimer::timeout, this, [this] { reconcileLifecycle(false); });
    lifecycleWatch_->start();
    connect(optionsButton_, &QPushButton::clicked, this, &Window::openOptions);
    connect(advancedButton_, &QPushButton::clicked, this, &Window::openAdvanced);
    // Ctrl+K: the whole-graph search palette over the active pane (lab round 2,
    // option B, 2026-10-21). Text in the filter box goes with it and the box clears:
    // that was probably what was meant (asked 2026-10-22).
    // The rebindable keys (keymap.h; the Keys tab in Options sets them, asked
    // 2026-10-30). Each action's default is in the table there, not here.
    bindKey("search", [this] { handOffToPalette(); });
    // ? on the reading surface: the keys (asked 2026-10-21). A text field keeps
    // its question mark; the shortcut only fires where ? is not input.
    new QShortcut(QKeySequence(Qt::Key_Question), this, [this] { activeReader()->openHelp(); });
    bindKey("journals", [this] { go({Location::Journals, {}, {}}); });
    bindKey("graph", [this] { openGraph(); });
    bindKey("reload", [this] { reloadFiles(); });
    bindKey("newPage", [this] { newPage(); });
    bindKey("newTab", [this] { addTab({Location::Journals, {}, {}}, true); });  // asked 2026-10-30
    bindKey("closeTab", [this] { closeTab(tabBar_->currentIndex()); });
    bindKey("reopenTab", [this] { reopenClosedTab(); });  // asked 2026-11-01
    bindKey("find", [this] { openFind(); });
    bindKey("findNext", [this] { activeReader()->stepFind(1); });
    bindKey("findPrevious", [this] { activeReader()->stepFind(-1); });
    new QShortcut(QKeySequence(Qt::Key_Escape), this, [this] {
        if (listOverlay() && (graphList_->hasFocus() || libraryList_->hasFocus() || search_->hasFocus()))
            showList(ListMode::Pages);
        else activeReader()->closeFind();
    });
    bindKey("sidebar", [this] { toggleSidebar(); });
    bindKey("back", [this] { activeReader()->back(); });
    bindKey("forward", [this] { activeReader()->forward(); });
    bindKey("options", [this] { openOptions(); });
    bindKey("quit", [] { qApp->closeAllWindows(); });
    applyKeys();
}

Reader *Window::activeReader() const {
    QWidget *focus = QApplication::focusWidget();
    return secondary_->isVisible() && (focus == secondary_ || secondary_->isAncestorOf(focus))
        ? secondary_ : primary_;
}

int Window::tabId(int index) const { return tabBar_->tabData(index).toInt(); }

QString Window::tabTitle(const ReadingState &state) const {
    if (state.cursor < 0) return "Leyline";
    return locationTitle(engine_, state.history[state.cursor]);
}

int Window::addTab(const Location &location, bool activate) {
    auto state = std::make_shared<ReadingState>();
    state->fold = folds_;
    state->history.push_back(location);
    state->cursor = 0;
    return addTab(state, activate);
}

int Window::addTab(const std::shared_ptr<ReadingState> &state, bool activate) {
    const int id = nextTab_++;
    tabs_.insert(id, state);
    int index;
    {
        QSignalBlocker blocked(tabBar_);
        index = tabBar_->addTab(tabTitle(*state).replace('&', "&&"));
        tabBar_->setTabData(index, id);
    }
    if (!primary_->state() || activate) {
        QSignalBlocker blocked(tabBar_);
        tabBar_->setCurrentIndex(index);
        selectTab(index);
    }
    updateTabs();
    return index;
}

void Window::selectTab(int index) {
    const auto state = tabs_.value(tabId(index));
    if (!state) return;
    // QTabBar re-emits currentChanged when a drag shifts the current tab's
    // index; the same tab stays primary, so nothing is rebound or refocused.
    if (primary_->state() == state) {
        updateTabs();
        return;
    }
    if(primary_->state()!=state && !primary_->finishEditing()){
        const QSignalBlocker blocked(tabBar_);
        for(int i=0;i<tabBar_->count();++i)if(tabs_.value(tabId(i))==primary_->state())tabBar_->setCurrentIndex(i);
        return;
    }
    primary_->bind(state);
    rememberView(primary_->location());
    primary_->focusSurface();
    updateTabs();
}

void Window::closeTab(int index) {
    if (index < 0 || index >= tabBar_->count()) return;
    const int id = tabId(index);
    const bool primary = primary_->state() == tabs_.value(id);
    if(primary && !primary_->finishEditing())return;
    if(secondaryId_==id && !secondary_->finishEditing())return;
    if (secondaryId_ == id) {
        secondary_->bind({});
        secondary_->hide();
        secondaryId_ = -1;
    }
    if (primary) primary_->bind({});
    {
        QSignalBlocker blocked(tabBar_);
        tabBar_->removeTab(index);
    }
    // Kept whole (history, cursor, scroll) for Ctrl+Shift+T, the way Firefox does it.
    closedTabs_.push_back(tabs_.value(id));
    if (closedTabs_.size() > 10) closedTabs_.pop_front();
    tabs_.remove(id);
    if (primary && tabBar_->count()) selectTab(tabBar_->currentIndex());
    updateTabs();
}

int Window::tabCount() const { return tabBar_->count(); }

void Window::bindKey(const QString &id, const std::function<void()> &action) {
    auto *shortcut = new QShortcut(this);
    connect(shortcut, &QShortcut::activated, this, action);
    shortcuts_.insert(id, shortcut);
}

void Window::applyKeys() {
    for (auto it = shortcuts_.constBegin(); it != shortcuts_.constEnd(); ++it)
        it.value()->setKey(keyFor(settings_, it.key()));
}

namespace {
QJsonObject graphJson(const GraphState &g) {
    return {{"journals", g.journals}, {"selected", g.selected}, {"zoom", g.zoom}, {"cx", g.center.x()},
            {"cy", g.center.y()}, {"positioned", g.positioned}, {"indexVisible", g.indexVisible},
            {"filter", g.filter}, {"sort", g.sort}, {"indexWidth", g.indexWidth}, {"layout", g.layout}};
}
GraphState graphFromJson(const QJsonObject &o) {
    GraphState g;
    g.journals = o.value("journals").toBool();
    g.selected = o.value("selected").toString();
    g.zoom = o.value("zoom").toDouble(1);
    g.center = QPointF(o.value("cx").toDouble(), o.value("cy").toDouble());
    g.positioned = o.value("positioned").toBool();
    g.indexVisible = o.value("indexVisible").toBool(true);
    g.filter = o.value("filter").toString();
    g.sort = o.value("sort").toInt();
    g.indexWidth = o.value("indexWidth").toInt(240);
    g.layout = o.value("layout").toInt(-1);
    // A view saved before the map had layouts was measured on another map: fit instead.
    if (!o.contains("layout")) g.positioned = false;
    return g;
}
QJsonObject locationJson(const Location &l) {
    return {{"kind", int(l.kind)}, {"key", l.key}, {"focus", l.focus}, {"scroll", l.scroll},
            {"rightScroll", l.rightScroll}, {"graph", graphJson(l.graph)}, {"rightGraph", graphJson(l.rightGraph)}};
}
Location locationFromJson(const QJsonObject &o) {
    Location l;
    const int kind = o.value("kind").toInt();
    if (kind < Location::PageView || kind > Location::EmptyPage) return {};
    l.kind = Location::Kind(kind);
    l.key = o.value("key").toString();
    l.focus = o.value("focus").toString();
    l.scroll = o.value("scroll").toInt();
    l.rightScroll = o.value("rightScroll").toInt();
    l.graph = graphFromJson(o.value("graph").toObject());
    l.rightGraph = graphFromJson(o.value("rightGraph").toObject());
    return l;
}
}

QJsonObject Window::sessionState() const {
    QJsonArray tabs;
    int current = -1, secondary = -1;
    for (int i = 0; i < tabBar_->count(); ++i) {
        const int id = tabId(i);
        const auto state = tabs_.value(id);
        if (!state) continue;
        QJsonArray history;
        for (const Location &l : state->history) history.push_back(locationJson(l));
        tabs.push_back(QJsonObject{{"history", history}, {"cursor", state->cursor}});
        if (primary_->state() == state) current = tabs.size() - 1;
        if (secondaryId_ == id) secondary = tabs.size() - 1;
    }
    const qreal ratio = devicePixelRatioF();
    const QRect g = geometry();
    return {{"tabs", tabs}, {"current", current}, {"secondary", secondary}, {"sidebar", !sidebar_->isHidden()},
            {"geometry", QJsonObject{{"x", g.x() * ratio}, {"y", g.y() * ratio}, {"w", g.width() * ratio}, {"h", g.height() * ratio}}}};
}

void Window::restoreSession(const QJsonObject &session) {
    QVector<int> indexes;
    for (const QJsonValue &tab : session.value("tabs").toArray()) {
        auto state = std::make_shared<ReadingState>();
        state->fold = folds_;
        for (const QJsonValue &h : tab.toObject().value("history").toArray()) {
            const Location l = locationFromJson(h.toObject());
            if (l.kind == Location::PageView && l.key.isEmpty()) continue;  // not a location
            state->history.push_back(l);
        }
        if (state->history.isEmpty()) continue;
        state->cursor = qBound(0, tab.toObject().value("cursor").toInt(), int(state->history.size()) - 1);
        indexes.push_back(addTab(state, false));
    }
    if (indexes.isEmpty()) return;
    const int current = session.value("current").toInt(-1);
    if (current >= 0 && current < indexes.size()) {
        QSignalBlocker blocked(tabBar_);
        tabBar_->setCurrentIndex(indexes[current]);
        selectTab(indexes[current]);
    }
    const int secondary = session.value("secondary").toInt(-1);
    if (secondary >= 0 && secondary < indexes.size()) toggleSecondary(indexes[secondary]);
    const QJsonObject g = session.value("geometry").toObject();
    const qreal ratio = devicePixelRatioF();
    if (g.value("w").toDouble() > 0 && ratio > 0)
        setGeometry(QRect(int(g.value("x").toDouble() / ratio), int(g.value("y").toDouble() / ratio),
                          int(g.value("w").toDouble() / ratio), int(g.value("h").toDouble() / ratio)));
    // The same physical window holds less at a larger scale; the sidebar stays as it was
    // rather than auto-hiding for the narrower logical width.
    if (session.contains("sidebar")) setSidebarVisible(session.value("sidebar").toBool(true));
}

void Window::reopenClosedTab() {
    if (closedTabs_.isEmpty()) return;
    const auto state = closedTabs_.takeLast();
    addTab(state, true);
}

void Window::toggleSecondary(int index) {
    if (index < 0 || index >= tabBar_->count()) return;
    if(!secondary_->finishEditing())return;
    const int id = tabId(index);
    if (secondaryId_ == id) {
        secondary_->bind({});
        secondary_->hide();
        secondaryId_ = -1;
        primary_->focusSurface();
    } else {
        const bool opening = secondaryId_ < 0;
        secondaryId_ = id;
        secondary_->show();
        if (opening) panes_->setSizes({std::max(1, panes_->width() * 55 / 100), std::max(1, panes_->width() * 45 / 100)});
        secondary_->bind(tabs_.value(id));
        rememberView(secondary_->location());
    }
    updateTabs();
}

void Window::updateTabs() {
    int secondaryIndex = -1;
    for (int i = 0; i < tabBar_->count(); ++i) {
        const int id = tabId(i);
        const auto state = tabs_.value(id);
        if (!state) continue;
        tabBar_->setTabText(i, tabTitle(*state).replace('&', "&&"));
        tabBar_->setTabToolTip(i, tabTitle(*state) + "\nLeft: primary · Middle: close · Right: toggle right pane");
        if (id == secondaryId_) secondaryIndex = i;
    }
    tabBar_->setSecondary(secondaryIndex);
    graphButton_->setEnabled(!pages_.isEmpty());
    const Location loc = primary_->location();
    // Journals and Page graph are reader destinations: lit when the primary shows them.
    // Recent and Pinned light with the sidebar list they open, not the reader; showList
    // owns their checked state, so they stay out of this loop (else navigation clears them).
    for (auto pair : {std::make_pair(journalsButton_, Location::Journals),
                      std::make_pair(graphButton_, Location::Graph)})
        pair.first->setChecked(primary_->state() && loc.kind == pair.second);
    pinCurrent_->setEnabled(primary_->state() && Library::accepts(loc) && library_.error().isEmpty());
    const bool pinned = primary_->state() && isPinned(engine_, library_, loc);
    pinCurrent_->setChecked(pinned);
    pinCurrent_->setText(pinned ? "★" : "☆");
    pinCurrent_->setToolTip(pinned ? "Unpin this primary view" : "Pin the current primary page, graph or search");
    if (!library_.error().isEmpty()) showStatus("Recent/Pinned: " + library_.error());
    setWindowTitle(primary_->state() ? tabTitle(*primary_->state()) + " — Leyline" : "Leyline");
    if (primary_->state()) {
        const auto loc = primary_->location();
        const QString key = loc.kind == Location::Journals ? "journals" : loc.key;
        for (int i = 0; i < pageList_->count(); ++i)
            if (pageList_->item(i)->data(Qt::UserRole).toString() == key) {
                QSignalBlocker blocked(pageList_);
                pageList_->setCurrentRow(i);
                break;
            }
    }
}

// Page pins from before 0.7.76 move from the library into the graph's :favorites.
void Window::adoptLocalPins() {
    QString error;
    if (!migratePagePins(engine_, library_, &error) && !error.isEmpty())
        showStatus("Pinned pages stay on this machine: " + error);
}

void Window::onNavigation(Reader *reader) {
    rememberView(reader->location());
    // :favorites may have changed underneath (another machine's sync, Logseq): the pin
    // list is re-read on every navigation, a small file.
    refreshLibraryViews(Location::Pinned);
    Reader *other = reader == primary_ ? secondary_ : primary_;
    if (other->state() && other->state() == reader->state()) other->refresh();
    updateTabs();
}

void Window::refreshLibraryViews(Location::Kind kind) {
    for (auto *pane : {primary_, secondary_})
        if (pane->state() && pane->location().kind == kind) pane->render(true);
    // The nav button carries a live count of what its list holds (asked 2026-10-28): the
    // distinct recents, or the pins, dropping any whose page is gone — the same set the
    // list shows. Shown only when non-zero, so an empty button stays plain.
    if (kind == Location::Recent || kind == Location::Pinned) {
        const int n = libraryTargets(engine_, library_, kind == Location::Pinned).size();
        QPushButton *button = kind == Location::Pinned ? pinnedButton_ : recentButton_;
        const QString base = kind == Location::Pinned ? QStringLiteral("Pinned") : QStringLiteral("Recent");
        button->setText(n > 0 ? QStringLiteral("%1 · %2").arg(base).arg(n) : base);
    }
    // Keep the sidebar list live too, when it is the one that changed (a visit, a pin).
    if ((kind == Location::Recent && listMode_ == ListMode::Recent) ||
        (kind == Location::Pinned && listMode_ == ListMode::Pinned)) {
        libraryRows_ = libraryTargets(engine_, library_, listMode_ == ListMode::Pinned);
        fillLibraryList(search_->text().trimmed());
    }
}

void Window::rememberView(const Location &location) {
    if (!Library::accepts(location)) return;
    library_.visit(location);
    refreshLibraryViews(Location::Recent);
}

void Window::go(const Location &location, bool record) {
    if (!primary_->state()) addTab(location, true);
    else primary_->go(location, record);
}

void Window::setAssetsRoot(const QString &path) {
    assetsRoot_ = path;
    primary_->setAssetsRoot(path);
    secondary_->setAssetsRoot(path);
}

void Window::updateTitleRow() {
    const QString query = search_->text().trimmed();
    QFont font = settings_.font();
    QFont bold = font; bold.setBold(true);
    graphName_->setMinimumHeight(QFontMetrics(bold).height());  // the offer line keeps the name's height
    graphName_->setToolTip(listMode_ == ListMode::Graphs ? "Back to the pages" : query.isEmpty() ? "Switch graph" : QString());
    // The graph switcher is a page-list swapper: when its graph list is open it wears the
    // blue checked fill, like Recent and Pinned (asked 2026-10-28). Padding stays constant
    // so the name does not jump when it lights.
    graphName_->setStyleSheet(listMode_ == ListMode::Graphs
        ? QString("#graphName{background:%1; color:%2; border-radius:3px; padding:3px;}").arg(rowFill(theme_.refBg), theme_.link.name())
        : "#graphName{padding:3px;}");
    if (query.isEmpty() || listOverlay()) {  // an overlay list filters itself: no page-search offer
        font = bold;
        graphName_->setFont(font);
        graphName_->setWordWrap(true);
        graphName_->setTextFormat(Qt::PlainText);
        graphName_->setText(QFileInfo(sourcePath_.isEmpty() ? engine_.path() : sourcePath_).fileName());
        return;
    }
    // One line, a size under the name, the query elided: the row must not grow, or the
    // whole sidebar shifts while typing (the squish the mockup round was about).
    font.setPointSizeF(std::max(8.0, font.pointSizeF() - 1.5));
    graphName_->setWordWrap(false);
    graphName_->setFont(font);
    graphName_->setTextFormat(Qt::RichText);
    // The query comes first: the Ctrl+K hint rides along only while the whole query fits
    // beside it; otherwise the hint goes and the query is elided to what is left.
    const QFontMetrics metrics(font);
    const int width = graphName_->width() - 8;
    const int withKey = width - metrics.horizontalAdvance("Search all pages for “”  Ctrl+K");
    const bool key = metrics.horizontalAdvance(query) <= withKey;
    const int room = key ? withKey : width - metrics.horizontalAdvance("Search all pages for “”");
    const QString shown = metrics.elidedText(query, Qt::ElideRight, std::max(room, metrics.horizontalAdvance("MMMM")));
    graphName_->setText(QString("<a href=\"palette\" style=\"color:%1;text-decoration:none\">Search all pages for “%2”</a>%3")
                            .arg(theme_.link.name(), shown.toHtmlEscaped(),
                                 key ? QString("&nbsp;&nbsp;<span style=\"color:%1\">Ctrl+K</span>").arg(theme_.muted.name()) : QString()));
}

void Window::handOffToPalette() {
    if (listOverlay()) showList(ListMode::Pages);  // the filter text named list items, not page text
    const QString query = search_->text().trimmed();
    search_->clear();  // the list and the title row follow through textChanged
    activeReader()->openSearchPalette(query);
}

void Window::showList(ListMode mode) {
    listMode_ = mode;
    const bool overlay = mode != ListMode::Pages;
    // Read the rows before clearing the filter: the clear fires textChanged, which fills
    // the visible list from these caches.
    if (mode == ListMode::Graphs) graphRows_ = Library::graphs({});
    else if (overlay) libraryRows_ = libraryTargets(engine_, library_, mode == ListMode::Pinned);
    search_->clear();
    search_->setPlaceholderText(mode == ListMode::Graphs ? "Filter graphs"
                                : mode == ListMode::Recent ? "Filter recent"
                                : mode == ListMode::Pinned ? "Filter pinned"
                                                           : "Filter pages");
    pagesButton_->setVisible(!overlay);
    pageList_->setVisible(mode == ListMode::Pages && pagesButton_->isChecked());
    graphList_->setVisible(mode == ListMode::Graphs);
    libraryList_->setVisible(mode == ListMode::Recent || mode == ListMode::Pinned);
    recentButton_->setChecked(mode == ListMode::Recent);
    pinnedButton_->setChecked(mode == ListMode::Pinned);
    if (mode == ListMode::Graphs) {
        fillGraphList(graphList_, graphRows_, true);
        const QString current = QFileInfo(sourcePath_.isEmpty() ? engine_.path() : sourcePath_).canonicalFilePath();
        for (int i = 0; i < graphList_->count(); ++i)
            if (graphList_->item(i)->data(Qt::UserRole).toString() == current) graphList_->setCurrentRow(i);
        graphList_->setFocus();
    } else if (overlay) {
        fillLibraryList({});
        for (int i = 0; i < libraryList_->count(); ++i)
            if (libraryList_->item(i)->flags() & Qt::ItemIsEnabled) { libraryList_->setCurrentRow(i); break; }
        libraryList_->setFocus();
    }
    updateTitleRow();
}

void Window::fillLibraryList(const QString &filter) {
    libraryList_->clear();
    const bool pins = listMode_ == ListMode::Pinned;
    const QString needle = foldText(filter);
    for (const Location &target : libraryRows_) {
        const QString label = locationTitle(engine_, target);
        if (!needle.isEmpty() && !foldText(label).contains(needle)) continue;
        auto *item = new QListWidgetItem(label, libraryList_);
        item->setData(Qt::UserRole, int(target.kind));      // kind + key reconstruct the Location
        item->setData(Qt::UserRole + 1, target.key);
    }
    if (libraryList_->count() == 0) {  // a note in the list's place, never a target
        auto *note = new QListWidgetItem(
            !libraryRows_.isEmpty() ? QStringLiteral("No match.")
            : pins ? QStringLiteral("Use the ★ beside Pinned to save the current page, graph or search.")
                   : QStringLiteral("Visited pages and views will appear here."),
            libraryList_);
        note->setFlags(Qt::NoItemFlags);
    }
}

void Window::openLibraryItem(QListWidgetItem *item) {
    if (!item || !(item->flags() & Qt::ItemIsEnabled)) return;  // the empty-state note
    const Location target{Location::Kind(item->data(Qt::UserRole).toInt()), item->data(Qt::UserRole + 1).toString(), {}};
    showList(ListMode::Pages);  // the pages return before the target opens, as choosing a graph does
    go(target);
}

void Window::chooseGraph(QListWidgetItem *item) {
    if (!item || !(item->flags() & Qt::ItemIsEnabled)) return;  // a gone folder
    const QString path = item->data(Qt::UserRole).toString();
    showList(ListMode::Pages);
    if (path != QFileInfo(sourcePath_).canonicalFilePath()) openSourceAt(path);  // closes editors first
}

void Window::setSourcePath(const QString &path) {
    sourcePath_ = path;
    updateTitleRow();
    reloadButton_->show();
    // The listed pages, journals included: the engine's own count would add a page the
    // lists leave out (Logseq's untouched contents file).
    showStatus(QString("%1 pages · %2 blocks").arg(pages_.size()).arg(engine_.blockCount()));
    status_->setToolTip(path);
    Settings::rememberSource(path);  // a bare start preselects this graph
    // Every open passes through here, and so does every save (sourceUpdated): the
    // chooser's record is written once per open, with the counts as opened.
    if (path != recordedGraph_) {
        recordedGraph_ = path;
        const auto journals = std::count_if(pages_.cbegin(), pages_.cend(), [](const auto &p) { return p.journal; });
        Library::rememberGraph({}, path, int(pages_.size() - journals), int(journals));
    }
    scheduleDraftRetry(); // drafts an earlier session could not write
    // A start opens the engine in main and lands here: apply the graph's deletion
    // records now rather than at the watch's first tick (a reload did it already).
    if (!reloading_) reconcileLifecycle(true);
}
void Window::scheduleDraftRetry() {
    if (engine_.editable() && !draftRetry_->isActive())
        draftRetry_->start();
}
void Window::retryDrafts() {
    QString skip = primary_->editingPage();
    if (skip.isEmpty() && secondary_)
        skip = secondary_->editingPage();
    QString error;
    const auto results = engine_.retryDrafts(skip, &error);
    if (!error.isEmpty()) {
        showStatus("Could not retry waiting drafts: " + error);
        draftRetry_->stop();
        return;
    }
    QStringList saved, waiting;
    QString reason;
    for (const auto &r : results) {
        const QString title = QFileInfo(r.page).completeBaseName();
        if (r.saved) saved << title; else { waiting << title; reason = r.status; }
    }
    for (const auto &r : results)
        if (r.saved) sourceUpdated(r.page);
    if (!waiting.isEmpty()) {
        showStatus(QString("Save waiting for %1 — %2 — retrying every 5 s").arg(waiting.join(", "), reason));
        // The platform refusing the write (Controlled folder access on Windows, a folder
        // not writable here) will not clear by retrying: say what to do, once.
        if (isRefusedWrite(reason) && !refusalExplained_) {
            refusalExplained_ = true;
            auto *box = new QMessageBox(QMessageBox::Warning, "Leyline cannot save here",
                                        explainRefusedWrite(sourcePath_, reason), QMessageBox::Ok, this);
            box->setObjectName("refusedWriteBox");
            box->setAttribute(Qt::WA_DeleteOnClose);
            box->setModal(false);
            box->show();
        }
    }
    else if (!saved.isEmpty())
        showStatus(QString("Saved %1 (the file was busy; the draft is written now)").arg(saved.join(", ")));
    if (waiting.isEmpty())
        draftRetry_->stop();
}

void Window::refreshPages() {
    pages_ = engine_.pages();
    aliases_.clear();
    for (const Engine::PageName &n : engine_.pageNames())
        if (n.alias) aliases_[n.path] << n.name;
    std::stable_sort(pages_.begin(), pages_.end(), [](const PageInfo &a, const PageInfo &b) {
        if (a.journal != b.journal) return a.journal;
        return a.journal && a.title > b.title;
    });
}

void Window::filterPages(const QString &text) {
    pageList_->clear();
    for (const auto &page : pages_) {
        if (page.journal) continue;
        QString shown = page.title;
        if (!text.isEmpty() && !foldText(page.title).contains(foldText(text))) {  // cafe finds café
            QString via;  // an alias matches: the page is listed with the name that found it
            for (const QString &alias : aliases_.value(page.path))
                if (foldText(alias).contains(foldText(text))) { via = alias; break; }
            if (via.isEmpty()) continue;
            shown = QString("%1  (%2)").arg(page.title, via);
        }
        if (page.whiteboard) shown = QStringLiteral("▦ ") + shown;  // a Logseq whiteboard: its cards as a page
        auto *item = new QListWidgetItem(shown);
        item->setData(Qt::UserRole, page.path);
        pageList_->addItem(item);
    }
}

void Window::openSourceFolder() {
    if(!finishEditors())return;
    QString start = sourcePath_.isEmpty() ? QDir::home().filePath("Documents/Logseq") : sourcePath_;
    if (!QFileInfo(start).isDir()) start = QDir::homePath();
    const QString path = QFileDialog::getExistingDirectory(this, "Open Logseq graph folder", start,
        QFileDialog::ShowDirsOnly | QFileDialog::DontUseNativeDialog);
    openSourceAt(path);
}

void Window::newGraph() {
    if(!finishEditors())return;
    // The setup wizard from Name and folder; the window opens the graph it made.
    SetupWizard wizard([](const QString &) { return QString(); }, false, font(), this);
    if (wizard.exec() == QDialog::Accepted) openSourceAt(wizard.path());
}

// The New Page icon: a page with a folded corner and a + badge in its corner
// (mockup D, 2026-10-27). Painted at 2x; QIcon scales it for 1x screens.
static QIcon newPageIcon(const QColor &ink, const QColor &accent) {
    QPixmap pixmap(32, 32);
    pixmap.fill(Qt::transparent);
    QPainter p(&pixmap);
    p.setRenderHint(QPainter::Antialiasing);
    QPen pen(ink, 2.4);
    pen.setJoinStyle(Qt::RoundJoin);
    p.setPen(pen);
    p.setBrush(Qt::NoBrush);
    QPainterPath page;
    page.moveTo(6, 3);
    page.lineTo(18, 3);
    page.lineTo(25, 10);
    page.lineTo(25, 29);
    page.lineTo(6, 29);
    page.closeSubpath();
    p.drawPath(page);
    p.drawPolyline(QPolygonF({QPointF(18, 3), QPointF(18, 10), QPointF(25, 10)}));
    QColor lines = ink;
    lines.setAlphaF(0.55);
    p.setPen(QPen(lines, 1.6));
    p.drawLine(QPointF(10, 17), QPointF(21, 17));
    p.drawLine(QPointF(10, 22), QPointF(21, 22));
    p.setPen(Qt::NoPen);
    p.setBrush(accent);
    p.drawEllipse(QPointF(24.5, 24.5), 7.5, 7.5);
    p.setPen(QPen(Qt::white, 2.2));
    p.drawLine(QPointF(20.5, 24.5), QPointF(28.5, 24.5));
    p.drawLine(QPointF(24.5, 20.5), QPointF(24.5, 28.5));
    pixmap.setDevicePixelRatio(2);
    return QIcon(pixmap);
}

// With no name (the button, Ctrl+N): the name field above the page list. With one:
// the path a click on a missing [[page]] takes, the empty-page view, whose first
// block creates the file and opens for typing. A name that is already a page just
// opens it. A refused name leaves the field up with the reason in the status line.
void Window::newPage(const QString &given) {
    if (!engine_.editable()) {
        showStatus("This graph is read-only; pages are added to a Logseq folder.");
        return;
    }
    const QString name = given.trimmed();
    if (name.isEmpty()) {
        newPageEntry_->show();
        newPageHint_->show();
        newPageEntry_->setFocus();
        newPageEntry_->selectAll();
        return;
    }
    if (const QString problem = Engine::pageNameProblem(name); !problem.isEmpty()) {
        showStatus(problem);
        return;
    }
    hideNewPageEntry();
    if (const QString existing = engine_.resolvePage(name); !existing.isEmpty()) {
        go({Location::PageView, existing, {}});
        return;
    }
    go({Location::EmptyPage, name, {}});
    activeReader()->addFirstBlock();
}

void Window::hideNewPageEntry() {
    newPageEntry_->clear();
    newPageEntry_->hide();
    newPageHint_->hide();
}

void Window::openSourceAt(const QString &path) {
    if (path.isEmpty()) return;
    const QString previous = sourcePath_;
    sourcePath_ = QFileInfo(path).canonicalFilePath();
    if (!reloadFiles()) sourcePath_ = previous;
    else setSourcePath(sourcePath_);
}

bool Window::reloadFiles() {
    if(!finishEditors())return false;
    if (sourcePath_.isEmpty()) return false;
    QScopedValueRollback<bool> reloading(reloading_, true);
    QString error;
    if (!engine_.open(sourcePath_, &error)) {
        showStatus("Reload failed: " + error);
        return false;
    }
    reconcileLifecycle(true);  // deletions other machines recorded, before the lists are built
    // New imports can assign new IDs: stale block targets/history are discarded.
    library_.setGraph(engine_.path());
    adoptLocalPins();
    folds_->overrides = library_.folds();
    primary_->bind({});
    secondary_->bind({});
    secondary_->hide();
    secondaryId_ = -1;
    refreshPages();
    for (auto &state : tabs_) {
        Location target = state->history[state->cursor];
        target.focus.clear();
        target.scroll = target.rightScroll = 0;
        if (target.kind == Location::BlockRefs ||
            ((target.kind == Location::PageView || (target.kind == Location::Graph && !target.key.isEmpty())) && engine_.page(target.key).path.isEmpty()))
            target = {Location::Journals, {}, {}};
        if (target.kind == Location::Journals &&
            std::none_of(pages_.cbegin(), pages_.cend(), [](const PageInfo &page) { return page.journal; }) && !pages_.isEmpty())
            target = {Location::PageView, pages_.front().path, {}};
        *state = ReadingState{};
        state->fold = folds_;
        state->history.push_back(target);
        state->cursor = 0;
    }
    filterPages(search_->text());
    pagesButton_->setText(QString("Pages · %1").arg(std::count_if(pages_.cbegin(), pages_.cend(), [](const auto &p) { return !p.journal; })));
    setAssetsRoot(QDir(sourcePath_).filePath("assets"));
    if (tabBar_->count()) selectTab(tabBar_->currentIndex());
    else go({Location::Journals, {}, {}});
    recordedGraph_.clear();  // a reload is an open: fresh counts and time
    setSourcePath(sourcePath_);
    if (!lifecycleNote_.isEmpty()) showStatus(lifecycleNote_, lifecycleWarn_);  // over the counts line
    updateTabs();
    return true;
}

void Window::toggleSidebar() {
    sidebarManual_ = true;
    setSidebarVisible(sidebar_->isHidden());
}

void Window::setSidebarVisible(bool visible) {
    sidebar_->setVisible(visible);
    sidebarToggle_->setChecked(visible);
    sidebarToggle_->setToolTip(visible ? "Hide page list (Ctrl+B)" : "Show page list (Ctrl+B)");
}

void Window::resizeEvent(QResizeEvent *event) {
    QMainWindow::resizeEvent(event);
    if (!sidebarManual_) setSidebarVisible(event->size().width() >= 1000);
}

bool Window::eventFilter(QObject *watched, QEvent *event) {
    if (watched == newPageEntry_) {
        // Escape is also the window's shortcut (it closes Find); the field claims it
        // first, at the override step, or an active window never delivers the key.
        if (event->type() == QEvent::ShortcutOverride && static_cast<QKeyEvent *>(event)->key() == Qt::Key_Escape) {
            event->accept();
            return true;
        }
        if (event->type() == QEvent::KeyPress && static_cast<QKeyEvent *>(event)->key() == Qt::Key_Escape) {
            hideNewPageEntry();
            return true;
        }
        if (event->type() == QEvent::FocusOut && newPageEntry_->text().trimmed().isEmpty()) hideNewPageEntry();
        return false;
    }
    if (watched == graphName_ && event->type() == QEvent::MouseButtonRelease &&
        static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton &&
        (listOverlay() || search_->text().trimmed().isEmpty())) {  // not the offer line: that is a link
        showList(listMode_ == ListMode::Graphs ? ListMode::Pages : ListMode::Graphs);
        return true;
    }
    if (watched == pageList_->viewport() && event->type() == QEvent::ContextMenu) {
        auto *context = static_cast<QContextMenuEvent *>(event);
        if (context->reason() == QContextMenuEvent::Keyboard && pageList_->currentItem()) {
            const auto *item = pageList_->currentItem();
            pageMenu(item->data(Qt::UserRole).toString(),
                     pageList_->viewport()->mapToGlobal(pageList_->visualItemRect(item).center()));
        }
        return true; // Mouse requests are handled on release below.
    }
    if (watched == pageList_->viewport() &&
        (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonDblClick ||
         event->type() == QEvent::MouseButtonRelease)) {
        auto *mouse = static_cast<QMouseEvent *>(event);
        if (mouse->button() == Qt::RightButton) {
            if (event->type() == QEvent::MouseButtonRelease) {
                const auto index = pageList_->indexAt(mouse->pos());
                if (index.isValid())
                    pageMenu(index.data(Qt::UserRole).toString(),
                             mouse->globalPosition().toPoint());
            }
            return true;
        }
        if (mouse->button() == Qt::MiddleButton) {
            const QModelIndex index = pageList_->indexAt(mouse->pos());
            if (event->type() != QEvent::MouseButtonRelease) middlePage_ = index;
            else {
                const bool clicked = middlePage_.isValid() && middlePage_ == index;
                middlePage_ = QPersistentModelIndex{};
                if (clicked) addTab({Location::PageView, index.data(Qt::UserRole).toString(), {}});
            }
            return true; // Keep selection and the primary page unchanged.
        }
    }
    // A Recent/Pinned row opens in a background tab on middle-click, as a page does, and
    // the list stays up: the target carries its kind and key in the item's data roles.
    if (watched == libraryList_->viewport() &&
        (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonRelease)) {
        auto *mouse = static_cast<QMouseEvent *>(event);
        if (mouse->button() == Qt::MiddleButton) {
            const QModelIndex index = libraryList_->indexAt(mouse->pos());
            if (event->type() != QEvent::MouseButtonRelease) middlePage_ = index;
            else {
                const bool clicked = middlePage_.isValid() && middlePage_ == index;
                middlePage_ = QPersistentModelIndex{};
                if (clicked && (index.flags() & Qt::ItemIsEnabled))
                    addTab({Location::Kind(index.data(Qt::UserRole).toInt()), index.data(Qt::UserRole + 1).toString(), {}});
            }
            return true;  // the primary page and the open list stay as they are
        }
    }
    return QMainWindow::eventFilter(watched, event);
}

void Window::pageMenu(const QString &path, const QPoint &position) {
    const PageInfo page = engine_.page(path); // Own values: list refreshes may invalidate its rows.
    if (page.path.isEmpty())
        return;
    const Location location{Location::PageView, page.path, {}};
    auto *menu = new QMenu(this);
    menu->setObjectName("pageMenu");
    menu->setAttribute(Qt::WA_DeleteOnClose);
    auto action = [this, menu](const QString &name, const QString &text, auto run) {
        auto *item = menu->addAction(text);
        item->setObjectName(name);
        connect(item, &QAction::triggered, this, run);
        return item;
    };
    action("pageOpenTab", "Open in new tab", [this, location] { addTab(location); });
    action("pageOpenRight", "Open in right pane",
           [this, location] { toggleSecondary(addTab(location)); });
    menu->addSeparator();
    action("pageRename", "Rename…", [this, page] {
        QInputDialog dialog(this);
        dialog.setObjectName("renamePageDialog");
        dialog.setWindowTitle("Rename page");
        dialog.setLabelText("Page name");
        dialog.setTextValue(page.title);
        if (dialog.exec() != QDialog::Accepted)
            return;
        if (!finishEditors())
            return;
        QString error;
        if (!engine_.renamePage(page.path, dialog.textValue().trimmed(), &error)) {
            showStatus(error);
            return;
        }
        // Folds inside cards are keyed by the host page's path (rows.cpp appendEmbed).
        const QString renamed = engine_.resolvePage(dialog.textValue().trimmed());
        if (!renamed.isEmpty() && renamed != page.path) {
            const QHash<QString, QString> moved{{page.path, renamed}};
            QHash<QString, bool> keys;
            for (auto it = folds_->overrides.cbegin(); it != folds_->overrides.cend(); ++it)
                keys.insert(remapFoldKey(it.key(), moved), it.value());
            folds_->overrides = std::move(keys);
            library_.renameFolds(moved);
        }
        sourceUpdated(page.path);
        showStatus("Page renamed; links using the old name still work.");
    })->setEnabled(engine_.editable() && !page.whiteboard);  // a board is Logseq's to rename or trash
    action("pageTrash", "Move to Trash", [this, page] {
        trashPage(page);
    })->setEnabled(engine_.editable() && !page.whiteboard);
    if (engine_.conflicts().contains(page.path)) {
        // Deleted on another machine, changed here since: the user's call (asked 2026-11-04).
        action("pageKeep", "Keep this page (deleted elsewhere)", [this, page] {
            QString error;
            if (engine_.keepPath(page.path, &error)) {
                showStatus("Kept “" + page.title + "”; other machines keep it too.");
                for (auto *reader : {primary_, secondary_})
                    if (reader->state()) reader->refresh();
            } else {
                showStatus(error, true);
            }
        });
    }
    action("recycleDialog", "Recycle folder and unused assets…", [this] { openRecycleDialog(); })
        ->setEnabled(engine_.editable());
    menu->addSeparator();
    action("pagePin", library_.pinned(location) ? "Unpin" : "Pin", [this, location] {
        library_.togglePin(location);
        refreshLibraryViews(Location::Pinned);
        updateTabs();
    })->setEnabled(library_.error().isEmpty());
    action("pageCopyReference", "Copy page reference",
           [page] { QApplication::clipboard()->setText("[[" + page.title + "]]"); });
    action("pageGraph", "Page graph", [this, page] { go({Location::Graph, page.path, {}}); });
    action("pageShowFolder", "Show in file manager", [this, page] {
        const auto folder = QFileInfo(QDir(engine_.path()).filePath(page.path)).absolutePath();
        if (!QDesktopServices::openUrl(QUrl::fromLocalFile(folder)))
            showStatus("Could not open the page folder.");
    })->setEnabled(engine_.editable());
    menu->popup(position);
}

void Window::trashPage(const PageInfo &page) {
    if (!finishEditors())
        return;
    QString error;
    if (!engine_.trashPage(page.path, &error)) {
        showStatus(error);
        return;
    }
    for (auto &state : tabs_)
        for (auto &location : state->history) {
            if (location.kind == Location::PageView && location.key == page.path) {
                location.kind = Location::EmptyPage;
                location.key = page.title;
                location.focus.clear();
                location.scroll = location.rightScroll = 0;
            } else if (location.kind == Location::Graph && location.key == page.path) {
                location.key.clear();
                location.graph = {};
                location.rightGraph = {};
            }
        }
    sourceUpdated(page.path);
    showStatus("Moved “" + page.title + "” to the graph's recycle folder; other machines follow on their next sync.");
}

void Window::reconcileLifecycle(bool announce) {
    if (!engine_.editable() || sourcePath_.isEmpty()) return;
    // The watch runs the whole pass every time: a sync can bring a deleted page's file
    // back without touching the records folder, and the pass is a few stats when
    // nothing changed. `announce` is a reload: its note is re-shown after the counts line.
    // No records folder: nothing to apply, and no file store to open (opening one writes
    // the graph's identity marker, which a graph only looked at must not get).
    if (!QFileInfo::exists(QDir(engine_.path()).filePath("logseq/.leyline/lifecycle"))) return;
    QString error;
    const auto outcomes = engine_.reconcileLifecycle(&error);
    if (!error.isEmpty()) {
        showStatus("Could not apply the graph's deletion records: " + error, true);
        return;
    }
    int removed = 0;
    QStringList conflicts;
    for (const auto &o : outcomes) {
        if (o.kind == "removed") ++removed;
        else if (o.kind == "conflict") conflicts << o.path;
    }
    lifecycleNote_.clear();
    if (removed == 0 && conflicts.isEmpty()) return;
    if (removed) {
        if (!finishEditors()) return;
        refreshPages();
        filterPages(search_->text());  // refreshPages fills the data; the list is rebuilt here
        pagesButton_->setText(QString("Pages · %1").arg(std::count_if(pages_.cbegin(), pages_.cend(), [](const auto &p) { return !p.journal; })));
        for (auto *reader : {primary_, secondary_})
            if (reader->state()) reader->refresh();
    }
    QString text = removed ? QString("%1 page(s) recorded as deleted were moved to the recycle folder.").arg(removed) : QString();
    if (!conflicts.isEmpty())
        text += (text.isEmpty() ? QString() : QString(" ")) +
                QString("%1 page(s) deleted elsewhere but changed here: open them to decide.").arg(conflicts.size());
    lifecycleNote_ = text;
    lifecycleWarn_ = !conflicts.isEmpty();
    showStatus(text, lifecycleWarn_);
}

void Window::openRecycleDialog() {
    auto *dialog = new RecycleDialog(engine_, this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    // A restored page is a new file to the index: the full reload re-reads the graph.
    connect(dialog, &RecycleDialog::changed, this, [this] { reloadFiles(); });
    dialog->show();
}

template <typename Dialog>
static Dialog *openSettingsDialog(QPointer<QDialog> &open, const Settings &settings, QWidget *parent) {
    if (auto *same = qobject_cast<Dialog *>(open.data())) {
        same->raise();
        same->activateWindow();
        return nullptr;
    }
    if (open) open->close();  // the other dialog holds a copy that would go stale
    auto *dialog = new Dialog(settings, parent);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    open = dialog;
    return dialog;
}

void Window::openOptions() {
    if (auto *dialog = openSettingsDialog<OptionsDialog>(settingsDialog_, settings_, this)) {
        connect(dialog, &OptionsDialog::changed, this, &Window::applySettings);
        connect(dialog, &OptionsDialog::themesReloaded, this, [this] { emit themeChanged(settings_.theme); });
        dialog->show();
    }
}

void Window::openAdvanced() {
    if (auto *dialog = openSettingsDialog<AdvancedDialog>(settingsDialog_, settings_, this)) {
        connect(dialog, &AdvancedDialog::changed, this, &Window::applySettings);
        dialog->show();
    }
}

Window *Window::rebuilt(const std::function<void()> &applyPalette) {
    if (!finishEditors()) {
        showStatus("The theme is saved but applies at the next start: this page could not be saved first.", true);
        return nullptr;
    }
    applyPalette();
    auto *fresh = new Window(engine_, themeFromPalette(), settings_);
    fresh->setFilePeer(filePeer_);
    if (!sourcePath_.isEmpty()) fresh->setSourcePath(sourcePath_);
    if (!assetsRoot_.isEmpty()) fresh->setAssetsRoot(assetsRoot_);
    if (sidebarManual_) {  // a sidebar shown or hidden by hand stays so; else the width decides
        fresh->sidebarManual_ = true;
        fresh->setSidebarVisible(!sidebar_->isHidden());
    }
    if (primary_->state()) fresh->go(primary_->location());
    fresh->setGeometry(geometry());
    if (isMaximized()) fresh->setWindowState(windowState());
    return fresh;
}

void Window::applySettings(const Settings &settings) {
    const bool themeSwitched = settings.theme != settings_.theme;
    const bool backdropChanged = settings.backdrop != settings_.backdrop || settings.artMoves != settings_.artMoves;
    const bool presentationChanged = settings.textWash != settings_.textWash || settings.artUnfocused != settings_.artUnfocused;
    const bool recoveryChanged = settings.recoverySnapshots != settings_.recoverySnapshots;
    const bool scaleChanged = settings.interfaceScale != settings_.interfaceScale;
    // The layout only reorders suggestions, so underlines already drawn stay right.
    if (settings.spellKeyboard != settings_.spellKeyboard) Spelling::setKeyboard(settings.spellKeyboard);
    settings_ = settings;
    QString error;
    if (recoveryChanged && !Engine::setRecoveryLimit(settings.recoverySnapshots, &error)) showStatus(error);
    primary_->applySettings(settings);
    secondary_->applySettings(settings);
    for (auto *button : {journalsButton_, graphButton_, recentButton_, pinnedButton_})
        button->setFont(settings.font());
    folds_->sourceFolds = settings.foldsToFiles;
    setFoldAccents(settings.foldAccents);
    Trace::setEnabled(settings.traceTimings || std::getenv("LEYLINE_QT_TRACE") != nullptr);
    applyKeys();
    if (backdropChanged || presentationChanged) applyBackdrop(backdropChanged);
    if (scaleChanged) emit relaunchRequested();  // main relaunches on the same graph and view
    filterPages(search_->text());  // the accent switch changes what the filter matches
    updateTitleRow();
    if (themeSwitched) emit themeChanged(settings.theme);  // the dialog has saved it already
}

// The fill behind a lit or hovered sidebar row: solid, or over art let through so the
// picture shows through the row.
QString Window::rowFill(const QColor &colour) const {
    if (!sidebar_->hasBackdrop()) return colour.name();
    return QString("rgba(%1,%2,%3,%4)").arg(colour.red()).arg(colour.green()).arg(colour.blue()).arg(kLitOverArt);
}

// The selected row of a sidebar list over art: the accent, as see-through as a lit nav
// row. The gel themes keep their light from above, a paler top half with a hard line
// at the middle.
QString Window::selectionFill() const {
    const QColor accent = theme_.accent;
    if (!theme_.glossy) return rowFill(accent);
    return QString("qlineargradient(x1:0,y1:0,x2:0,y2:1, stop:0 %1, stop:0.48 %2, stop:0.5 %3, stop:1 %4)")
        .arg(rowFill(accent.lighter(160)), rowFill(accent.lighter(125)), rowFill(accent), rowFill(accent.lighter(120)));
}

// A lit nav row is coloured by the weight of what it does (mockup D, 2026-10-28): a
// pane-opener (Journals, Page graph) gets a gold left bar and a warm tint; a page-list
// swapper (Recent, Pinned) gets the blue fill, as the graph name does when its list is
// open. So Journals no longer reads the same as Recent.
void Window::styleNav() {
    for (QPushButton *button : {journalsButton_, graphButton_, recentButton_, pinnedButton_}) {
        const bool pane = button == journalsButton_ || button == graphButton_;
        const QString checked = pane
            ? QString("QPushButton:checked {background:%1; color:%2; border-left:3px solid %3; padding-left:3px;}")
                  .arg(rowFill(theme_.goldBg), theme_.goldText.name(), theme_.goldEdge.name())
            : QString("QPushButton:checked {background:%1; color:%2;}").arg(rowFill(theme_.refBg), theme_.link.name());
        button->setStyleSheet(QString("QPushButton {text-align:left; padding:6px; border:0; border-radius:3px;}"
            "%1 QPushButton:hover {background:%2;}").arg(checked, rowFill(theme_.rule)));
    }
}

void Window::setBackdropRenderer(std::function<bool(const Settings &)> renderer) {
    backdropRenderer_ = std::move(renderer);
    applyBackdrop();
}

// The art behind the sidebar, where the theme has some. With it the lists take the
// wash as their ground and the text that sits on the picture is outlined in the
// page's colour (backdrop.h); without it all three are as the theme left them.
void Window::applyBackdrop(bool reload) {
    const bool rendered = backdropRenderer_ && backdropRenderer_(settings_);
    // Dragging Text wash or changing the focus policy must preserve the current frame.
    if (reload) {
        const QImage art = backdropArt(theme_.scheme, settings_.backdrop);
        const Apng motion = settings_.artMoves && !rendered ? backdropMotion(theme_.scheme, settings_.backdrop) : Apng();
        sidebar_->setBackdrop(art, motion, theme_.surface);
        styleNav();        // lit rows let the picture through
        updateTitleRow();  // and so does the graph name when it is lit
    }
    sidebar_->setPresentation(settings_.textWash, settings_.artUnfocused);
    const bool on = sidebar_->hasBackdrop();
    const QColor ground = theme_.surface;
    QString sheet;
    if (on) {
        sheet = QString("#pageSidebar QListWidget { background: rgba(%1,%2,%3,%4); }"
                        "#pageSidebar QListWidget::item:selected { background: %5; }")
                    .arg(ground.red()).arg(ground.green()).arg(ground.blue()).arg(settings_.textWash / 100.0)
                    .arg(selectionFill());
        // A sheetless theme's buttons are opaque and block the picture. Over art, give the
        // sidebar's own chrome buttons (the same ones a sheet styles by these selectors,
        // never the nav toggles) a translucent face so the scene carries through them, the
        // way the gel sheets do without the rest of that look (asked 2026-12-13). A theme
        // with a sheet styles its own buttons and is left alone.
        if (!theme_.hasSheet) {
            auto rgba = [](const QColor &c, double a) {
                return QString("rgba(%1,%2,%3,%4)").arg(c.red()).arg(c.green()).arg(c.blue()).arg(a, 0, 'f', 2);
            };
            // The chrome buttons a sheet styles (not the nav toggles). A pseudo-state must
            // be put on every selector in the list, not on the list: a comma list with one
            // ":hover" suffix would style the others in their resting state.
            const QStringList sel = {"#pageSidebar QPushButton[checkable=\"false\"]",
                                     "#pageSidebar QToolButton#pagesSection",
                                     "#pageSidebar QToolButton#pinCurrent",
                                     "#pageSidebar QToolButton#newPage"};
            auto with = [&sel](const QString &suffix) {
                QStringList out;
                for (const QString &s : sel) out << s + suffix;
                return out.join(", ");
            };
            sheet += QString("%1 { background: %2; border: 1px solid %3; border-radius: 5px;"
                             " padding: 4px 10px; color: %4; }"
                             "%5 { background: %6; border-color: %7; }"
                             "%8 { background: %9; }")
                         .arg(with(QString()), rgba(ground, 0.34), rgba(theme_.text, 0.28), theme_.text.name(),
                              with(":hover"), rgba(theme_.accent, 0.42), rgba(theme_.accent, 0.85),
                              with(":pressed"))
                         .arg(rgba(theme_.accent, 0.60));
        }
    }
    sidebar_->setStyleSheet(sheet);
    if (!reload) return;
    for (QWidget *text : std::initializer_list<QWidget *>{graphName_, journalsButton_, graphButton_, recentButton_, pinnedButton_, newPageHint_, status_})
        text->setGraphicsEffect(on ? new TextOutline(ground, text) : nullptr);
    for (QListWidget *list : {pageList_, graphList_, libraryList_})
        static_cast<OutlinedItems *>(list->itemDelegate())->setOutline(on ? ground : QColor());
    sidebar_->update();
}

void Window::openGraph() {
    if (activeReader()->state()) activeReader()->openGraph();
    else {
        auto page = std::find_if(pages_.cbegin(), pages_.cend(), [](const auto &p) { return !p.journal; });
        if (page != pages_.cend()) go({Location::Graph, page->path, {}});
    }
}
void Window::openFind() { activeReader()->openFind(); }
void Window::screenshot(const QString &path) { activeReader()->screenshot(path); }
void Window::scrollToReferences() { outline()->setScrollValue(outline()->verticalScrollBar()->maximum()); }

bool Window::finishEditors(){return primary_->finishEditing() && secondary_->finishEditing();}
void Window::closeEvent(QCloseEvent *event){if(!finishEditors())event->ignore();else QMainWindow::closeEvent(event);}
void Window::setFilePeer(const QString &peer){filePeer_=peer;primary_->setFilePeer(peer);secondary_->setFilePeer(peer);}
void Window::sourceUpdated(const QString &){
    Trace trace("window.sourceUpdated");
    refreshPages();filterPages(search_->text());
    pagesButton_->setText(QString("Pages · %1").arg(std::count_if(pages_.cbegin(),pages_.cend(),[](const auto &p){return !p.journal;})));
    for(auto *pane:{primary_,secondary_})if(pane->state()){pane->saveScroll();pane->refresh();}
    if(!sourcePath_.isEmpty())setSourcePath(sourcePath_);
    updateTabs();
}

void Window::showStatus(const QString &text, bool warning) {
    // A refusal or a failed save reads in the warn colour until the next plain line
    // (asked 2026-10-27: the grey line was missed on a pane that had gone stale).
    status_->setStyleSheet(QString("color: %1").arg((warning ? theme_.warn : theme_.muted).name()));
    status_->setText(text);
}
