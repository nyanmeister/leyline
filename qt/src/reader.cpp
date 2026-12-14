#include <QClipboard>
#include <QDialog>
#include <QFile>
#include <QFileDialog>
#include <QPlainTextEdit>
#include <QResizeEvent>
#include <QGuiApplication>
#include "reader.h"
#include "advanced_panel.h"
#include "assets.h"
#include <QMimeData>
#include "search_palette.h"
#include "help_overlay.h"
#include "trace.h"
#include "block_editor.h"
#include "graph_view.h"
#include <QApplication>
#include <QDate>
#include <QDesktopServices>
#include <QDir>
#include <QEvent>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSet>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>

Reader::Reader(Engine &engine, const QVector<PageInfo> &pages, const Theme &theme,
               const Settings &settings, Library &library, bool right, QWidget *parent)
    : QWidget(parent), engine_(engine), library_(library), pages_(pages), theme_(theme),
      settings_(settings), right_(right) {
    setObjectName(right ? "secondaryReader" : "primaryReader");
    outline_ = new OutlineView(theme_, this);
    outline_->setEditingEnabled(engine_.editable());
    outline_->setObjectName(right ? "secondaryOutline" : "primaryOutline");
    outline_->setDocumentFont(settings_.font());
    outline_->setColumnWidth(settings_.columnWidth);
    outline_->setRemoteImages(settings_.remoteImages);
    outline_->setShowAttributes(settings_.showAttributes);
    outline_->setExactSubtrees(settings_.promoteOrphans);
    outline_->blockPreview = [this](const QString &id) {
        const Block block = engine_.block(id);
        if (block.id.isEmpty()) return QString("missing block %1").arg(id.left(8));
        const QString text = Engine::plain(block.text);
        return text.isEmpty() ? QStringLiteral("(empty block)") : text;
    };
    // The per-page "Advanced" fold lives over the outline's viewport, in the height
    // the view reserves below the title (behaviour-lab B, 2026-10-29).
    advancedPanel_ = new AdvancedPanel(theme_, outline_->viewport());
    advancedPanel_->hide();
    connect(advancedPanel_, &AdvancedPanel::viewSnapshotRequested, this, &Reader::viewSnapshot);
    connect(advancedPanel_, &AdvancedPanel::exportSnapshotRequested, this, &Reader::exportSnapshot);
    connect(advancedPanel_, &AdvancedPanel::editPreBlockRequested, this, &Reader::editPreBlock);
    connect(advancedPanel_, &AdvancedPanel::metadataDoneRequested, this, &Reader::closePreBlock);
    findBar_ = new QWidget(this);
    auto *findLayout = new QHBoxLayout(findBar_);
    findLayout->setContentsMargins(8, 6, 8, 6);
    findEdit_ = new QLineEdit;
    findEdit_->setObjectName("findEdit");
    findEdit_->setPlaceholderText("Find in page");
    findEdit_->setClearButtonEnabled(true);
    findEdit_->installEventFilter(this);
    findLayout->addWidget(findEdit_, 1);
    findCount_ = new QLabel("0 matches");
    findCount_->setObjectName("findCount");
    findLayout->addWidget(findCount_);
    findPrevious_ = new QPushButton("‹");
    findPrevious_->setToolTip("Previous match (Shift+F3)");
    findNext_ = new QPushButton("›");
    findNext_->setToolTip("Next match (F3)");
    findLayout->addWidget(findPrevious_);
    findLayout->addWidget(findNext_);
    auto *global = new QPushButton("All pages");
    global->setObjectName("findAllPages");
    global->setToolTip("Search every page and block for this text (Ctrl+K)");
    findLayout->addWidget(global);
    // A big red X in the XP manner: a bevelled red button with a white X that sinks
    // in while pressed (mockup-20261027, option B, "with a little click-in frame";
    // asked 2026-10-27: "this is our project, free rein to have a little fun").
    auto *close = new QToolButton;
    close->setObjectName("findClose");
    close->setText("✕");
    close->setToolTip("Close find (Esc)");
    close->setFixedSize(24, 24);
    close->setStyleSheet(
        "QToolButton { color: white; font-weight: bold; font-size: 14px; border-radius: 4px;"
        "  border: 1px solid #6e1a0b; border-top-color: #f0a090; border-left-color: #f0a090;"
        "  background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #ec7a62, stop:0.5 #d3472b, stop:1 #b02e16); }"
        "QToolButton:hover { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #f58d75, stop:0.5 #e05337, stop:1 #bf3519); }"
        "QToolButton:pressed { padding-top: 2px; padding-left: 2px;"
        "  border-top-color: #6e1a0b; border-left-color: #6e1a0b; border-bottom-color: #f0a090; border-right-color: #f0a090;"
        "  background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #9c2812, stop:1 #c84328); }");
    findLayout->addWidget(close);
    findBar_->hide();
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(findBar_);
    journalActions_ = new QWidget(this);
    auto *journalLayout = new QHBoxLayout(journalActions_);
    journalLayout->setContentsMargins(12, 6, 12, 6);
    auto *addToday = new QPushButton("Add today's entry");
    addToday->setObjectName("addTodayJournal");
    journalLayout->addWidget(addToday);
    journalLayout->addStretch();
    journalActions_->hide();
    layout->addWidget(journalActions_);
    connect(addToday, &QPushButton::clicked, this, &Reader::addTodayJournal);
    pageActions_ = new QWidget(this);
    auto *pageLayout = new QHBoxLayout(pageActions_);
    pageLayout->setContentsMargins(12, 6, 12, 6);
    auto *addFirst = new QPushButton("Add first block");
    addFirst->setObjectName("addFirstBlock");
    pageLayout->addWidget(addFirst);
    pageLayout->addStretch();
    pageActions_->hide();
    layout->addWidget(pageActions_);
    connect(addFirst, &QPushButton::clicked, this, &Reader::addFirstBlock);
    // Date rollover and external creation only update the action, never the graph.
    // A pane with no editor open follows edits made outside the program (asked
    // 2026-10-27, after a pane went stale and refused every edit): a stat of each
    // shown page's file every two seconds, a re-read of the page when it moved.
    // An open editor's worker already merges the file, so the watch stands down.
    sourceWatch_ = new QTimer(this);
    sourceWatch_->setObjectName("sourceWatch");
    sourceWatch_->setInterval(2000);
    connect(sourceWatch_, &QTimer::timeout, this, &Reader::checkShownPages);
    sourceWatch_->start();
    auto *journalClock = new QTimer(this);
    journalClock->setInterval(60000);
    connect(journalClock, &QTimer::timeout, this, &Reader::updateJournalAction);
    journalClock->start();
    views_ = new QStackedWidget;
    views_->addWidget(outline_);
    layout->addWidget(views_, 1);
    connect(outline_, &OutlineView::linkActivated, this, [this](const QString &href) { onLink(href); });
    connect(outline_, &OutlineView::linkNewTabRequested, this, [this](const QString &href) { onLink(href, true); });
    connect(outline_, &OutlineView::foldToggled, this, &Reader::onFold);
    connect(outline_, &OutlineView::taskChangeRequested, this, &Reader::changeTask);
    connect(outline_, &OutlineView::blockReferenceRequested, this, &Reader::copyBlockReference);
    connect(outline_, &OutlineView::aliasAddRequested, this, &Reader::addAliasAt);
    connect(outline_, &OutlineView::aliasRemoveRequested, this, &Reader::removeAlias);
    connect(outline_, &OutlineView::editRequested, this, &Reader::startEditing);
    connect(outline_, &OutlineView::outsideClicked, this, [this] { finishEditing(); });
    // A selection and an editor never coexist: starting one closes the other.
    connect(outline_, &OutlineView::selectionChanged, this, [this] {
        if (outline_->hasSelection() && editor_) finishEditing();
    });
    connect(this, &Reader::identitiesChanged, outline_, &OutlineView::remapSelection);
    connect(outline_, &OutlineView::indentSelectionRequested, this, &Reader::indentSelection);
    connect(outline_, &OutlineView::copySelectionRequested, this, &Reader::copySelection);
    connect(outline_, &OutlineView::dragSelectionStarted, this, [this] { finishEditing(); });
    connect(outline_, &OutlineView::cutSelectionRequested, this, &Reader::cutSelection);
    connect(outline_, &OutlineView::deleteSelectionRequested, this, &Reader::deleteSelection);
    connect(outline_, &OutlineView::pasteSelectionRequested, this, &Reader::pasteSelection);
    connect(outline_, &OutlineView::undoRequested, this, [this](bool redo) {
        if (!engine_.editable() || location().kind != Location::PageView)
            return;
        if (!editor_) {
            const auto blocks = engine_.blocks(location().key);
            if (blocks.isEmpty())
                return;
            startEditing(blocks.first().id, -1);
        }
        if (editor_)
            editor_->undo(redo);
    });
    connect(outline_, &OutlineView::nearEnd, this, &Reader::loadMoreJournals);
    connect(outline_, &OutlineView::backRequested, this, &Reader::back);
    connect(outline_, &OutlineView::forwardRequested, this, &Reader::forward);
    connect(outline_->verticalScrollBar(), &QScrollBar::valueChanged, this, [this] {
        if (!rendering_) {
            if (outline_->scrollValue() != revealScroll_)
                revealAfterPaint_ = false;
            saveScroll();
        }
    });
    connect(outline_, &OutlineView::painted, this, [this] {
        if (!revealAfterPaint_)
            return;
        revealAfterPaint_ = false;
        const auto revision = revision_;
        const int scroll = revealScroll_;
        QTimer::singleShot(0, this, [this, revision, scroll] {
            if (editor_ && revision == revision_ && outline_->scrollValue() == scroll)
                revealEditorCaret();
        });
    });
    connect(findEdit_, &QLineEdit::textChanged, this, &Reader::updateFind);
    connect(findPrevious_, &QPushButton::clicked, this, [this] { stepFind(-1); });
    connect(findNext_, &QPushButton::clicked, this, [this] { stepFind(1); });
    connect(close, &QToolButton::clicked, this, [this] { closeFind(); });
    // Asked 2026-10-21: the find text carries into the Ctrl+K palette.
    connect(global, &QPushButton::clicked, this, [this] {
        const QString query = findEdit_->text().trimmed();
        closeFind(false);
        openSearchPalette(query);
    });
}

int &Reader::savedScroll(Location &loc) const {
    return right_ ? loc.rightScroll : loc.scroll;
}

Reader::~Reader() {
    // Child teardown can signal scroll/graph changes; keep ReadingState alive
    // until those senders have gone away.
    delete views_;
}

void Reader::saveScroll() {
    if (!state_ || state_->cursor < 0) return;
    auto &loc = state_->history[state_->cursor];
    if (loc.kind == Location::Graph && graph_ && graph_->isVisible())
        (right_ ? loc.rightGraph : loc.graph) = graph_->state();
    else if (loc.kind != Location::Graph) savedScroll(loc) = outline_->scrollValue();
}

void Reader::bind(const std::shared_ptr<ReadingState> &state) {
    if(!finishEditing())return;
    saveScroll();
    closeFind(false);
    state_ = state;
    outline_->setWarning({});
    refresh();
}

void Reader::startEditing(const QString &id, int caret) {
    if(!engine_.editable())return;
    if (editor_ && editor_->blockId() == id) {
        editor_->focusText(caret);
        return;
    }
    if(!finishEditing())return;
    const QString database=QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)).filePath("leyline/files.sqlite");
    auto *widget=new BlockEditor(engine_,id,database,filePeer_,settings_.font(),theme_,outline_->viewport(),settings_.showAttributes);
    widget->setOutdentOnEnter(settings_.outdentOnEnter);
    widget->setAdoptSiblings(settings_.adoptSiblings);
    widget->setSpellCheck(settings_.spellCheck);
    widget->setMathPreview(settings_.mathPreview);
    widget->setUndoGrouping(settings_.undoGrouping);
    widget->setRemoteImages(settings_.remoteImages);
    // Keyed on the editor's own block id, the row form (a causal source: id for a
    // UUID-less block), not the id this call was given.
    widget->setFoldedQuery([this, widget] {
        for (const Row &r : outline_->rows())
            if (r.id == widget->blockId()) return r.folded;
        return false;
    });
    if(!widget->valid()){
        const QString error=widget->error();
        delete widget;
        // The file moved on under this pane (an outside editor, a sync job): take the
        // page as it is now and edit the block at the same position, once.
        if(!retryingEdit_ && error.contains("Page changed since it was displayed")){
            const QString page=engine_.block(id).page;
            const auto before=engine_.blocks(page);
            int ordinal=0;
            for(int i=0;i<before.size();++i)if(before[i].id==id)ordinal=i;
            if(reloadSource(page)){
                const auto after=engine_.blocks(page);
                if(!after.isEmpty()){
                    retryingEdit_=true;
                    startEditing(after[std::min(ordinal,int(after.size())-1)].id,caret);
                    retryingEdit_=false;
                    return;
                }
            }
        }
        warn(error);
        return;
    }
    outline_->setWarning({});
    editor_=widget;
    // The navigation target brought us here once. Editing now owns the view;
    // do not replay the old block jump when a save rebuilds the page.
    if (state_ && state_->cursor >= 0)
        state_->history[state_->cursor].focus.clear();
    connect(widget,&BlockEditor::message,this,&Reader::warn);
    connect(widget,&BlockEditor::draftRetained,this,&Reader::draftRetained);
    connect(widget,&BlockEditor::changed,this,[this](const QString &page){outline_->setWarning({});emit sourceChanged(page);});
    connect(widget, &BlockEditor::identitiesChanged, this, &Reader::identitiesChanged);
    connect(widget, &BlockEditor::doneRequested, this, [this] {
        // Esc just lets go of the text: the editor closes and nothing is selected
        // (asked 2026-11-15; from 2026-10-21 until then it left the block selected).
        // Blocks are selected with Shift+Up/Down from the text, Shift+click or a drag.
        if (finishEditing()) outline_->setFocus();
    });
    connect(widget, &BlockEditor::extendSelectionRequested, this, [this](bool backwards) {
        if (leaveEditorSelected()) {
            outline_->extendSelection(!backwards, true);
            outline_->setFocus();
        }
    });
    connect(widget, &BlockEditor::dragSelectRequested, this, [this](const QPoint &globalPos) {
        if (leaveEditorSelected())
            outline_->beginDragSelection(outline_->selectionFirst(), outline_->viewport()->mapFromGlobal(globalPos));
    });
    connect(widget, &BlockEditor::pasteBlocksRequested, this, [this](const QString &markdown) {
        // Block Markdown on the clipboard pastes as blocks after this one (into
        // it when it is empty), as a selection paste would (asked 2026-10-21).
        if (!editor_)
            return;
        const QString id = editor_->blockId();
        if (!finishEditing())
            return;
        pasteAfter(id, markdown);
    });
    connect(widget, &BlockEditor::pasteImageRequested, this, [this](const QMimeData *mime) {
        if (!editor_)
            return;
        const QString markdown = storeImages(mime);
        if (!markdown.isEmpty())
            editor_->insertAtCaret(markdown);
    });
    connect(widget, &BlockEditor::pasteRemoteImageRequested, this, &Reader::downloadRemoteImage);
    connect(widget, &BlockEditor::removeEmptyRequested, this, [this](bool backwards) {
        if (!editor_)
            return;
        const QString id = editor_->blockId();
        QString target = outline_->adjacentBlockId(id, backwards);
        // An empty parent at the top of its page has nothing above to move
        // into: its first child takes its place, and the caret (asked 2026-10-21).
        if (target.isEmpty() && backwards) {
            const QString below = outline_->adjacentBlockId(id, false);
            if (!below.isEmpty() && engine_.block(below).parent == id) {
                target = below;
                backwards = false;
            }
        }
        editor_->removeEmpty(backwards, target);
    });
    connect(widget, &BlockEditor::removeEmptyNeighborRequested, this, [this](bool backwards) {
        // Backspace at the start (Delete at the end) of a block: the engine removes
        // an empty leaf before (after) it with the caret kept (asked 2026-10-20), or
        // joins the two blocks as Logseq does when "Backspace joins onto the block
        // above" is on (asked 2026-11-04). The outline names the visible neighbour,
        // so a collapsed subtree does not steal the key.
        if (!editor_)
            return;
        const QString other = outline_->adjacentBlockId(editor_->blockId(), backwards);
        if (!other.isEmpty())
            editor_->pull(other, backwards, settings_.mergeOnBackspace);
    });
    connect(widget, &BlockEditor::horizontalRequested, this, [this](bool backwards) {
        // Left at the start of a block continues at the end of the block above;
        // Right at the end, at the start of the one below (asked 2026-10-21).
        if (!editor_)
            return;
        const QString target = outline_->adjacentBlockId(editor_->blockId(), backwards);
        if (target.isEmpty() || !finishEditing())
            return;
        startEditing(target, backwards ? BlockEditor::caretAtEnd : 0);
    });
    connect(widget, &BlockEditor::verticalRequested, this, [this](bool backwards, qreal globalX) {
        if (!editor_)
            return;
        const QString target = outline_->adjacentBlockId(editor_->blockId(), backwards);
        if (target.isEmpty() || !finishEditing())
            return;
        startEditing(target, -1);
        if (editor_ && editor_->blockId() == target)
            editor_->enterFromEdge(backwards, globalX);
    });
    connect(widget, &BlockEditor::blockChanged, this, [this](const QString &id) {
        auto block = engine_.block(id);
        while (!block.parent.isEmpty()) {
            folds().revealed.insert(block.parent);
            block = engine_.block(block.parent);
        }
        if (editor_)
            outline_->setEditor(id, editor_, editor_->desiredHeight(), editor_->marginWidget());
    });
    connect(widget, &BlockEditor::heightChanged, this, [this] {
        if (editor_)
            outline_->setEditor(editor_->blockId(), editor_, editor_->desiredHeight(),
                                editor_->marginWidget());
    });
    connect(widget, &BlockEditor::revealRequested, this, &Reader::revealEditorCaret);
    emit identitiesChanged(widget->remappings());
    saveScroll();refresh();
    outline_->setEditor(widget->blockId(), widget, widget->desiredHeight(), widget->marginWidget());
    widget->focusText(caret);
    revealEditorCaret();
    emit sourceChanged(widget->page());
}
void Reader::revealEditorCaret() {
    if (!editor_)
        return;
    // A selected caret supersedes any queued restoration of an older viewport.
    ++revision_;
    const int before = outline_->scrollValue();
    outline_->revealRect(editor_->caretRectIn(outline_->viewport()));
    if (outline_->scrollValue() != before) {
        // Lazy row measurement may change offsets in the next paint. Follow up
        // only while this reveal still owns the viewport, never after a new scroll.
        revealScroll_ = outline_->scrollValue();
        revealAfterPaint_ = true;
    }
}
QString Reader::editingPage() const { return editor_ ? editor_->page() : QString(); }
bool Reader::finishEditing(){
    if (preBlockEditor_) closePreBlock();  // the metadata editor saves and closes too
    if(!editor_)return true;
    if(!editor_->finish())return false;
    auto *old=editor_;editor_=nullptr;outline_->clearEditor();old->hide();old->deleteLater();
    saveScroll();refresh();outline_->setFocus();return true;
}

static QString counted(const QString &verb, int rows) {
    return rows == 1 ? QStringLiteral("%1 1 block").arg(verb) : QStringLiteral("%1 %2 blocks").arg(verb).arg(rows);
}

// After a structural edit on `page` through the graph (not the open editor): the
// renames reach the panes, the page re-renders in place, the rows now at
// first..last are selected (clamped to the page; one row when last < 0), and the
// status line gets `note`. Ordinals, not ids: a block without an id:: line is
// named by its position, and the edit may have renamed every block below it.
void Reader::settleStructural(const QString &page, const QHash<QString, QString> &changes, int first, int last,
                              const QString &note) {
    outline_->clearSelection();
    if (!changes.isEmpty())
        emit identitiesChanged(changes);
    render(true);
    const auto blocks = engine_.blocks(page);
    if (first >= 0 && !blocks.isEmpty()) {
        const int a = std::min(first, int(blocks.size()) - 1);
        const int b = std::min(last < 0 ? a : last, int(blocks.size()) - 1);
        if (a == b)
            outline_->selectBlock(blocks[a].id);
        else
            outline_->selectRange(blocks[a].id, blocks[b].id);
    }
    emit sourceChanged(page);
    if (!note.isEmpty())
        emit message(note);
}

void Reader::indentSelection(bool outdent) {
    // Indentation moves sibling runs whatever the selection option says.
    const auto run = outline_->siblingRun();
    if (run.first < 0 || !finishEditing())
        return;
    const QString first = outline_->rowId(run.first), last = outline_->rowId(run.last);
    const Block before = engine_.block(first);
    const int lastOrdinal = engine_.block(last).ordinal;
    QHash<QString, QString> changes;
    QString error;
    if (!engine_.indentBlocks(first, last, outdent, settings_.adoptSiblings, filePeer_, &changes, &error)) {
        warn(error);
        return;
    }
    settleStructural(before.page, changes, before.ordinal, lastOrdinal, {});
}

void Reader::copySelection() {
    const QString first = outline_->selectionFirst(), last = outline_->selectionLast();
    if (first.isEmpty())
        return;
    QString error;
    const QString text = engine_.copyMarkdown(first, last, &error, outline_->selectionRun().exact);
    if (text.isEmpty()) {
        emit message(error.isEmpty() ? QStringLiteral("Nothing to copy") : error);
        return;
    }
    QGuiApplication::clipboard()->setText(text);
    emit message(counted(QStringLiteral("Copied"), outline_->selectedBlockIds().size()));
}

bool Reader::leaveEditorSelected() {
    if (!editor_)
        return false;
    QString id = editor_->blockId();
    const Block was = engine_.block(id);
    const auto connection = connect(
        this, &Reader::identitiesChanged, this,
        [&id](const QHash<QString, QString> &map) { id = map.value(id, id); });
    const bool finished = finishEditing();
    disconnect(connection);
    if (!finished)
        return false;
    outline_->selectBlock(id);
    // An offset-derived id (no id:: line) changes with the edit; the
    // block's ordinal on its page does not.
    if (!outline_->hasSelection() && was.ordinal >= 0) {
        const auto blocks = engine_.blocks(was.page);
        if (was.ordinal < blocks.size())
            outline_->selectBlock(blocks[was.ordinal].id);
    }
    return true;
}

void Reader::cutSelection() {
    const QString first = outline_->selectionFirst(), last = outline_->selectionLast();
    if (first.isEmpty())
        return;
    const bool exact = outline_->selectionRun().exact;
    QString error;
    const QString text = engine_.cutMarkdown(first, last, &error, exact);
    if (text.isEmpty()) {
        emit message(error.isEmpty() ? QStringLiteral("Nothing to cut") : error);
        return;
    }
    QGuiApplication::clipboard()->setText(text);
    removeRun(first, last, QStringLiteral("Cut"), exact);
}

void Reader::deleteSelection() {
    const QString first = outline_->selectionFirst(), last = outline_->selectionLast();
    if (!first.isEmpty())
        removeRun(first, last, QStringLiteral("Deleted"), outline_->selectionRun().exact);
}

// Remove first..last with their subtrees as one undo step and select the block
// that now sits where the run began (or the one before it at the end).
void Reader::removeRun(const QString &first, const QString &last, const QString &verb, bool exact) {
    if (!finishEditing())
        return;
    const Block before = engine_.block(first);
    const int rows = outline_->selectedBlockIds().size();
    QHash<QString, QString> changes;
    QString error;
    if (!engine_.removeBlocks(first, last, filePeer_, &changes, &error, exact)) {
        warn(error);
        return;
    }
    settleStructural(before.page, changes, before.ordinal, -1, counted(verb, rows));
}

void Reader::pasteSelection() {
    const QString last = outline_->selectionLast();
    if (last.isEmpty())
        return;
    const QMimeData *mime = QGuiApplication::clipboard()->mimeData();
    if (hasPastableImage(mime)) {
        // An image pasted onto a selection becomes a block of its own after it.
        const QString markdown = storeImages(mime);
        if (markdown.isEmpty())
            return;
        QString blocks;
        for (const QString &line : markdown.split('\n'))
            blocks += "- " + line + "\n";
        pasteAfter(last, blocks);
        return;
    }
    pasteAfter(last, QGuiApplication::clipboard()->text());
}

QString Reader::storeImages(const QMimeData *mime) {
    const bool hadAssets = QFileInfo(QDir(engine_.path()).filePath("assets")).isDir();
    const PastedImages stored = storePastedImages(engine_.path(), mime);
    if (stored.markdown.isEmpty()) {
        warn(stored.error);
        return {};
    }
    if (!hadAssets)
        emit assetsFolderCreated();  // the panes learn the folder, so the row renders the image
    return stored.markdown;
}

void Reader::downloadRemoteImage(const QString &url) {
    if (!editor_)
        return;
    const QString blockId = editor_->blockId();
    editor_->showStatus("Downloading image…");
    QNetworkRequest request{QUrl(url)};
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Leyline"));
    auto *reply = net_.get(request);
    // Cap the transfer so a mislabelled or hostile URL cannot exhaust memory, and bound
    // the wait so a dead host does not leave "Downloading…" on the block forever.
    connect(reply, &QNetworkReply::downloadProgress, reply, [reply](qint64 received, qint64) {
        if (received > 25 * 1024 * 1024)
            reply->abort();
    });
    QTimer::singleShot(15000, reply, [reply] {
        if (reply->isRunning())
            reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, url, blockId] {
        reply->deleteLater();
        finishRemoteImage(reply, url, blockId);
    });
}

void Reader::finishRemoteImage(QNetworkReply *reply, const QString &url, const QString &blockId) {
    // The editor may have closed or moved to another block while the fetch ran; only touch
    // it when the same block is still open. Nothing is lost either way: on any failure the
    // URL is pasted as plain text, so the paste still landed something.
    const bool sameBlock = editor_ && editor_->blockId() == blockId;
    const auto pasteAsText = [&] {
        if (sameBlock)
            editor_->insertAtCaret(url);
    };
    if (sameBlock)
        editor_->showStatus("Saving…");
    if (reply->error() != QNetworkReply::NoError) {
        pasteAsText();
        return;
    }
    const QString ctype = reply->header(QNetworkRequest::ContentTypeHeader).toString();
    QString suffix = imageSuffixForContentType(ctype);
    if (suffix.isEmpty()) {
        // Trust the URL's extension only when the server did not declare a non-image type
        // (a 200 page of HTML for a missing image would otherwise be stored as a .png).
        const QString declared = ctype.section(';', 0, 0).trimmed().toLower();
        if (!declared.isEmpty() && !declared.startsWith("image/")) {
            pasteAsText();
            return;
        }
        suffix = QFileInfo(QUrl(url).path()).suffix().toLower();
    }
    if (suffix.isEmpty()) {
        pasteAsText();
        return;
    }
    const QString stem = QFileInfo(QUrl(url).path()).completeBaseName();
    const QString markdown = storeRemoteBytes(reply->readAll(), stem, suffix);
    if (markdown.isEmpty()) {
        pasteAsText();
        return;
    }
    if (sameBlock)
        editor_->insertImageWithSource(markdown, url);
}

QString Reader::storeRemoteBytes(const QByteArray &bytes, const QString &stem, const QString &suffix) {
    const bool hadAssets = QFileInfo(QDir(engine_.path()).filePath("assets")).isDir();
    const PastedImages stored = storeDownloadedImage(engine_.path(), bytes, stem, suffix);
    if (stored.markdown.isEmpty()) {
        warn(stored.error);
        return {};
    }
    if (!hadAssets)
        emit assetsFolderCreated();
    return stored.markdown;
}

void Reader::pasteAfter(const QString &id, const QString &markdown) {
    if (markdown.trimmed().isEmpty()) {
        emit message(QStringLiteral("Nothing to paste"));
        return;
    }
    const Block target = engine_.block(id);
    int first = -1, last = -1;
    QHash<QString, QString> changes;
    QString error;
    if (!engine_.pasteMarkdown(id, markdown, filePeer_, &first, &last, &changes, &error)) {
        warn(error);
        return;
    }
    settleStructural(target.page, changes, first, last, counted(QStringLiteral("Pasted"), last - first + 1));
}

void Reader::refresh() {
    ++revision_;
    if (!state_ || state_->cursor < 0) {
        journalActions_->hide();
        pageActions_->hide();
        views_->setCurrentWidget(outline_);
        outline_->setHistoryAvailable(false, false);
        outline_->setRows({});
        return;
    }
    const int scroll = savedScroll(state_->history[state_->cursor]);
    render();
    outline_->setScrollValue(scroll);
    // Splitter/show geometry can arrive after binding. Restore once after that
    // layout, and discard the callback if this pane navigates or changes tabs.
    const auto revision = revision_;
    QTimer::singleShot(0, this, [this, revision, scroll] {
        if (revision == revision_ && state_ && location().kind != Location::Graph &&
            location().focus.isEmpty() && savedScroll(state_->history[state_->cursor]) == scroll)
            outline_->setScrollValue(scroll);
    });
}

Location Reader::location() const {
    return state_ && state_->cursor >= 0 ? state_->history[state_->cursor] : Location{};
}

void Reader::setAssetsRoot(const QString &path) { outline_->setAssetsRoot(path); }

void Reader::applySettings(const Settings &settings) {
    saveScroll();
    // The advanced switches change what the rows hold, so those re-render the pane.
    const bool rowsChange = settings.remoteImages != settings_.remoteImages ||
                            settings.foldsToFiles != settings_.foldsToFiles || settings.foldAccents != settings_.foldAccents ||
                            settings.showAttributes != settings_.showAttributes;
    settings_ = settings;
    if (editor_) {
        editor_->setOutdentOnEnter(settings.outdentOnEnter);
        editor_->setAdoptSiblings(settings.adoptSiblings);
        editor_->setSpellCheck(settings.spellCheck);
        editor_->setMathPreview(settings.mathPreview);
        editor_->setUndoGrouping(settings.undoGrouping);
        editor_->setRemoteImages(settings.remoteImages);
    }
    outline_->setDocumentFont(settings.font());
    outline_->setColumnWidth(settings.columnWidth);
    outline_->setSmoothScrolling(settings.smoothScrolling);
    outline_->setRemoteImages(settings.remoteImages);
    outline_->setShowAttributes(settings.showAttributes);
    outline_->setExactSubtrees(settings.promoteOrphans);
    if (state_ && state_->fold) state_->fold->sourceFolds = settings.foldsToFiles;
    if (graph_) graph_->setDocumentFont(settings.font());
    if (state_ && (location().kind == Location::Graph || rowsChange)) refresh();
}

void Reader::screenshot(const QString &path) {
    window()->grab().save(path);
}

void Reader::focusSurface() {
    if (location().kind == Location::Graph && graph_) graph_->focusCanvas();
    else outline_->setFocus();
}

// The dashed Add Alias chip beside a title: a field in its place. Enter adds the alias
// through the engine (the reason stays in the status line when it refuses), Esc or
// leaving the field cancels. An alias chip's menu removes that alias.
void Reader::addAliasAt(const QString &page, const QRect &where) {
    if (engine_.page(page).whiteboard) {  // a board's header is Logseq's; its cards' pages take aliases
        warn("Whiteboards are laid out in Logseq; open a card's page to edit it");
        return;
    }
    if (!engine_.editable() || page.isEmpty() || !finishEditing()) return;
    if (!aliasEntry_) {
        aliasEntry_ = new QLineEdit(outline_->viewport());
        aliasEntry_->setObjectName("aliasEntry");
        aliasEntry_->setPlaceholderText("Alias name");
        aliasEntry_->setToolTip("Enter adds the alias · Esc cancels");
        aliasEntry_->installEventFilter(this);
        connect(aliasEntry_, &QLineEdit::returnPressed, this, &Reader::commitAlias);
    }
    aliasPage_ = page;
    aliasEntry_->setGeometry(where.left(), where.top() - 3, std::max(where.width() + 90, 200), where.height() + 6);
    aliasEntry_->clear();
    aliasEntry_->show();
    aliasEntry_->raise();
    aliasEntry_->setFocus();
}

void Reader::commitAlias() {
    const QString name = aliasEntry_->text().trimmed();
    if (name.isEmpty()) return;
    QString error;
    if (!engine_.addAlias(aliasPage_, name, &error)) {
        warn(error);
        return;
    }
    aliasEntry_->hide();
    emit sourceChanged(aliasPage_);
    refresh();
}

void Reader::removeAlias(const QString &page, const QString &alias) {
    if (!finishEditing()) return;
    QString error;
    if (!engine_.removeAlias(page, alias, &error)) {
        warn(error);
        return;
    }
    emit sourceChanged(page);
    refresh();
}

bool Reader::eventFilter(QObject *watched, QEvent *event) {
    if (watched == aliasEntry_) {
        if (event->type() == QEvent::ShortcutOverride && static_cast<QKeyEvent *>(event)->key() == Qt::Key_Escape) {
            event->accept();  // before the window's Escape shortcut (Find) takes it
            return true;
        }
        if (event->type() == QEvent::KeyPress && static_cast<QKeyEvent *>(event)->key() == Qt::Key_Escape) {
            aliasEntry_->hide();
            return true;
        }
        if (event->type() == QEvent::FocusOut) aliasEntry_->hide();
        return false;
    }
    if (watched == findEdit_ && event->type() == QEvent::KeyPress) {
        auto *key = static_cast<QKeyEvent *>(event);
        if (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) {
            stepFind(key->modifiers() & Qt::ShiftModifier ? -1 : 1);
            return true;
        }
        if (key->key() == Qt::Key_Escape) {
            closeFind();
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}


void Reader::openSearchPalette(const QString &query) {
    if (!searchPalette_) {
        searchPalette_ = new SearchPalette(engine_, settings_.font(), theme_, this);
        connect(searchPalette_, &SearchPalette::openRequested, this, [this](const Location &loc) { go(loc); });
        connect(searchPalette_, &SearchPalette::newTabRequested, this, [this](const Location &loc) { emit newTabRequested(loc); });
    }
    searchPalette_->place(views_->geometry());
    searchPalette_->open(query);
}

void Reader::openHelp() {
    if (!help_) help_ = new HelpOverlay(settings_.font(), theme_, settings_, this);
    help_->place(views_->geometry());
    help_->open();
}

void Reader::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    if (searchPalette_) searchPalette_->place(views_->geometry());
    if (help_) help_->place(views_->geometry());
}

void Reader::openFind() {
    if (!state_ || state_->cursor < 0 || (state_->history[state_->cursor].kind != Location::PageView &&
                        state_->history[state_->cursor].kind != Location::Journals)) {
        emit message("Open a page or Journals to find within it. Use Ctrl+K to search all pages.");
        return;
    }
    const bool journals = state_->history[state_->cursor].kind == Location::Journals;
    findPage_ = journals ? QString() : state_->history[state_->cursor].key;
    findEdit_->setPlaceholderText(journals ? "Find in journals" : "Find in page");
    findBar_->show();
    findEdit_->setFocus();
    findEdit_->selectAll();
}


void Reader::closeFind(bool rerender) {
    if (!findBar_->isVisible()) return;
    const bool expanded = !findQuery_.isEmpty();
    const QString journal = rerender && state_->cursor >= 0 && state_->history[state_->cursor].kind == Location::Journals &&
                            findIndex_ >= 0 && findIndex_ < findMatches_.size() ?
                            findMatches_[findIndex_].page : QString();
    findBar_->hide();
    {
        QSignalBlocker blocked(findEdit_);
        findEdit_->clear();
    }
    findQuery_.clear();
    findPage_.clear();
    findMatches_.clear();
    findIndex_ = -1;
    outline_->setFindCurrent({});
    outline_->setEmphasis({});
    if (rerender && expanded && state_->cursor >= 0 &&
        (state_->history[state_->cursor].kind == Location::PageView || state_->history[state_->cursor].kind == Location::Journals)) {
        render(true);
        if (!journal.isEmpty()) outline_->scrollToJournal(journal);
    }
    outline_->setFocus();
}


void Reader::updateFind() {
    if (!findBar_->isVisible() || !state_ || state_->cursor < 0 ||
        (state_->history[state_->cursor].kind != Location::PageView && state_->history[state_->cursor].kind != Location::Journals)) return;
    QString query = findEdit_->text();
    const bool expansionChanged = findQuery_.isEmpty() != query.isEmpty();
    const QString journal = expansionChanged && query.isEmpty() &&
                            state_->history[state_->cursor].kind == Location::Journals &&
                            findIndex_ >= 0 && findIndex_ < findMatches_.size() ?
                            findMatches_[findIndex_].page : QString();
    findQuery_ = query;
    if (expansionChanged) {
        render(true);
        if (!journal.isEmpty()) outline_->scrollToJournal(journal);
    }
    else outline_->setEmphasis(query);
    findMatches_ = outline_->findMatches(query, findPage_);
    selectFind(findMatches_.isEmpty() ? -1 : 0);
}


void Reader::selectFind(int index) {
    findIndex_ = index;
    const bool found = index >= 0 && index < findMatches_.size();
    findPrevious_->setEnabled(found);
    findNext_->setEnabled(found);
    findCount_->setText(found ? QString("%1 / %2").arg(index + 1).arg(findMatches_.size())
                              : QStringLiteral("0 matches"));
    if (!found) {
        outline_->setFindCurrent({});
        return;
    }
    const FindMatch match = findMatches_[index];
    outline_->setFindCurrent(match);
    outline_->scrollToFindMatch(match, findQuery_);
}


void Reader::stepFind(int direction) {
    if (!findBar_->isVisible() || findMatches_.isEmpty()) return;
    selectFind((findIndex_ + direction + findMatches_.size()) % findMatches_.size());
}


void Reader::go(const Location &loc, bool record) {
    if(beforeNavigation && !beforeNavigation())return;
    if(!finishEditing())return;
    if (!state_) return;
    ++revision_;
    outline_->setWarning({});
    if (record) {
        saveScroll();
        state_->history.resize(state_->cursor + 1);
        // Clicking the page you are already on (list, link or double-click)
        // revisits it; it does not add a Back step that lands on the same page.
        const bool same = state_->cursor >= 0 && [&] {
            const Location &here = state_->history[state_->cursor];
            return here.kind == loc.kind && here.key == loc.key;
        }();
        if (same)
            state_->history[state_->cursor] = loc;
        else
            state_->history.push_back(loc);
        state_->cursor = state_->history.size() - 1;
    }
    render();
    focusSurface();
    emit navigated();
}


void Reader::back() {
    if(beforeNavigation && !beforeNavigation())return;
    if(!finishEditing())return;
    if (state_ && state_->cursor > 0) {
        saveScroll();
        --state_->cursor;
        refresh();
        focusSurface();
        emit navigated();
    }
}


void Reader::forward() {
    if(beforeNavigation && !beforeNavigation())return;
    if(!finishEditing())return;
    if (state_ && state_->cursor + 1 < state_->history.size()) {
        saveScroll();
        ++state_->cursor;
        refresh();
        focusSurface();
        emit navigated();
    }
}


void Reader::render(bool keepScroll) {
    if (!state_ || state_->cursor < 0) return;
    Trace t("reader.render");
    updateJournalAction();
    outline_->setHistoryAvailable(state_->cursor > 0, state_->cursor + 1 < state_->history.size());
    QScopedValueRollback<bool> rendering(rendering_, true);
    const Location &loc = state_->history[state_->cursor];
    auto references = [this](const QString &key) -> ReferencesView {
        if (state_->referencesPage != key) {
            state_->referencesPage = key;
            state_->references = {};
        }
        auto refs = state_->references;
        refs.foldAccents = settings_.foldAccents;
        return refs;
    };
    if (loc.kind == Location::PageView) {
        const auto conflict = engine_.conflicts().constFind(loc.key);
        if (conflict != engine_.conflicts().cend())
            outline_->setWarning(QString("Deleted on %1 at %2, but this copy has newer changes. Right-click the "
                                         "page in the list: Keep this page, or Move to Trash.")
                                     .arg(conflict->replica, conflict->at));
    }
    pageActions_->setVisible(loc.kind == Location::EmptyPage && engine_.editable() &&
                             engine_.resolvePage(loc.key).isEmpty());
    viewTargets_.clear();
    views_->setCurrentWidget(outline_);
    const bool sameFindView = (loc.kind == Location::PageView && loc.key == findPage_) ||
                              (loc.kind == Location::Journals && findPage_.isEmpty());
    if (findBar_->isVisible() && !sameFindView)
        closeFind(false);
    const bool finding = findBar_->isVisible() && sameFindView && !findQuery_.isEmpty();
    outline_->setEmphasis(loc.kind == Location::Search ? loc.key : finding ? findQuery_ : QString());
    switch (loc.kind) {
    case Location::Graph: {
        if (!graph_) {
            graph_ = new GraphView(engine_, theme_, settings_.font());
            views_->addWidget(graph_);
            connect(graph_, &GraphView::backRequested, this, &Reader::back);
            connect(graph_, &GraphView::forwardRequested, this, &Reader::forward);
            connect(graph_, &GraphView::viewChanged, this, [this] { if (!rendering_) saveScroll(); });
            connect(graph_, &GraphView::centerRequested, this, [this](const QString &path) {
                Location next{Location::Graph, path, {}};
                const auto current=graph_->state();
                next.graph.journals = next.rightGraph.journals = current.journals;
                next.graph.indexVisible=next.rightGraph.indexVisible=current.indexVisible;
                next.graph.indexWidth=next.rightGraph.indexWidth=current.indexWidth;
                next.graph.layout=next.rightGraph.layout=current.layout;
                go(next);
            });
            connect(graph_, &GraphView::pageRequested, this, [this](const QString &path, const QString &block) {
                go({Location::PageView, path, block});
            });
            connect(graph_, &GraphView::rightRequested, this, [this](const QString &path, const QString &block) {
                emit rightRequested({Location::PageView, path, block});
            });
            connect(graph_, &GraphView::newTabRequested, this, [this](const QString &path) {
                emit newTabRequested({Location::PageView, path, {}});
            });
        }
        outline_->setRows({});
        views_->setCurrentWidget(graph_);
        graph_->setPage(loc.key, right_ ? loc.rightGraph : loc.graph);
        graph_->setHistoryAvailable(state_->cursor > 0, state_->cursor + 1 < state_->history.size());
        break;
    }
    case Location::EmptyPage: {
        const QString path = engine_.resolvePage(loc.key);
        const auto page = path.isEmpty() ? PageInfo{{}, loc.key, false, 0} : engine_.page(path);
        outline_->setRows(pageRows(engine_, page, folds(), {}, finding, references(loc.key)), keepScroll);
        break;
    }
    case Location::PageView: {
        PageInfo p = engine_.page(loc.key);
        outline_->setRows(pageRows(engine_, p, folds(), loc.focus, finding, references(loc.key)), keepScroll);
        if (!loc.focus.isEmpty() && !keepScroll) {
            outline_->scrollToRowWithId(loc.focus);
            QString id = loc.focus;
            const auto revision = revision_;
            QTimer::singleShot(0, this, [this, id, revision] {
                if (revision == revision_) outline_->scrollToRowWithId(id);
            });
        }
        break;
    }
    case Location::Journals: {
        int consumed = 0;
        const int count = finding ? pages_.size() : std::max(8, state_->journalsShown);
        auto rows = journalRows(engine_, pages_, folds(), 0, count, &consumed, finding);
        state_->journalsShown = consumed;
        outline_->setRows(std::move(rows), keepScroll);
        break;
    }
    case Location::Search: {
        if (loc.key.isEmpty()) {
            Row title; title.kind = RowKind::Title; title.text = "Search";
            Row note; note.kind = RowKind::Note;
            note.text = "Enter a query in Search all pages, then press Enter.";
            std::vector<Row> rows; rows.push_back(std::move(title)); rows.push_back(std::move(note));
            outline_->setRows(std::move(rows));
            break;
        }
        auto hits = engine_.search(loc.key);
        std::stable_sort(hits.begin(), hits.end(), [](const Block &a, const Block &b) {
            return a.page != b.page ? a.page < b.page : a.ordinal < b.ordinal;
        });
        outline_->setRows(resultRows(engine_, "Search", QString("“%1” · %2 blocks").arg(loc.key).arg(hits.size()), hits), keepScroll);
        break;
    }
    case Location::BlockRefs: {
        auto hits = engine_.blockRefs(loc.key);
        outline_->setRows(resultRows(engine_, "Block references", QString("%1 blocks embed this one").arg(hits.size()), hits), keepScroll);
        break;
    }
    case Location::Recent:
    case Location::Pinned: {
        const bool pins = loc.kind == Location::Pinned;
        std::vector<Row> rows;
        Row title; title.kind = RowKind::Title; title.text = pins ? "Pinned" : "Recent";
        rows.push_back(std::move(title));
        // The distinct targets (the name/path merge and the gone-page drop) are shared
        // with the sidebar list that replaces the page list; see libraryTargets in rows.
        for (const auto &target : libraryTargets(engine_, library_, pins)) {
            const QString href = "view:" + QString::number(viewTargets_.size());
            viewTargets_.insert(href, target);
            Row row; row.kind = RowKind::Group; row.text = locationTitle(engine_, target); row.target = href;
            rows.push_back(std::move(row));
        }
        if (viewTargets_.isEmpty()) {
            Row row; row.kind = RowKind::Note;
            row.text = pins ? "Use the star beside Pinned to save the current page, graph or search." : "Visited pages and views will appear here.";
            rows.push_back(std::move(row));
        }
        outline_->setRows(std::move(rows), keepScroll);
        break;
    }
    }
    // The optimistic fold render (below) must not run the outside-edit watch: it would
    // reload a page that changed on disk and so hide the staleness that the collapsed::
    // write is about to catch. The watch runs on the real render that follows the write.
    if (!suppressSourceWatch_)
        checkShownPages();  // seed the stamps of the pages just shown
    updateAdvanced();   // offer the page's recovery / metadata fold
}

void Reader::updateAdvanced() {
    // While the metadata editor is open in the fold, leave the panel as it is: a
    // re-render (its own save triggers one) must not rebuild the host out from under it.
    if (preBlockEditor_) return;
    // The fold belongs to a single page the pane is showing: a page view or its
    // references. Aggregate panes (journals, search, the graph) have no one page.
    const Location loc = location();
    const QString page = loc.kind == Location::PageView ? loc.key : QString();
    if (page.isEmpty() || !engine_.editable()) {
        outline_->setAdvanced(advancedPanel_, false);
        return;
    }
    const QVector<qint64> snaps = engine_.recoverySnapshots(page);
    const bool hasPreBlock = !engine_.preBlock(page).isEmpty();
    advancedPanel_->setPage(page, snaps, hasPreBlock);
    // The disclosure is always offered on a page's own view (asked 2026-10-29): it is
    // the home for per-page advanced actions, not only shown when text was recovered.
    outline_->setAdvanced(advancedPanel_, true);
}

void Reader::viewSnapshot(const QString &page, qint64 id) {
    QString error;
    const QString text = engine_.recoverSnapshot(page, id, &error);
    if (!error.isEmpty()) { warn(error); return; }
    auto *dlg = new QDialog(this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->setWindowTitle(QString("Recovered text · %1").arg(QFileInfo(page).fileName()));
    dlg->resize(640, 480);
    auto *v = new QVBoxLayout(dlg);
    auto *note = new QLabel("The text Leyline kept before an outside change removed it. "
                            "Read-only; use Export to save it as a new file.");
    note->setWordWrap(true);
    note->setStyleSheet(QString("color:%1;").arg(theme_.muted.name()));
    v->addWidget(note);
    auto *view = new QPlainTextEdit;
    view->setReadOnly(true);
    view->setPlainText(text);
    view->setFont(settings_.font());
    v->addWidget(view, 1);
    auto *row = new QHBoxLayout;
    row->addStretch();
    auto *exportBtn = new QPushButton("Export…");
    auto *closeBtn = new QPushButton("Close");
    row->addWidget(exportBtn);
    row->addWidget(closeBtn);
    v->addLayout(row);
    connect(exportBtn, &QPushButton::clicked, dlg, [this, page, id] { exportSnapshot(page, id); });
    connect(closeBtn, &QPushButton::clicked, dlg, &QDialog::accept);
    dlg->show();
}

void Reader::exportSnapshot(const QString &page, qint64 id) {
    QString error;
    const QString text = engine_.recoverSnapshot(page, id, &error);
    if (!error.isEmpty()) { warn(error); return; }
    const QString base = QFileInfo(page).completeBaseName();
    const QString suggestion = QDir(QDir::homePath()).filePath(QString("%1-recovered-%2.md").arg(base).arg(id));
    const QString path = QFileDialog::getSaveFileName(this, "Export recovered text", suggestion,
                                                      "Markdown (*.md);;All files (*)");
    if (path.isEmpty()) return;
    QFile out(path);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        warn(QString("Could not write %1: %2").arg(path, out.errorString()));
        return;
    }
    out.write(text.toUtf8());
    out.close();
    emit message(QString("Recovered text saved to %1").arg(path));
}

void Reader::editPreBlock(const QString &page) {
    // Open the page's pre-block (the raw text above the first bullet) in an editor
    // hosted inside the Advanced fold (asked 2026-10-29). Keyed by the pre-block
    // sentinel id, so BlockEditor opens the engine's pre-block session.
    if (!engine_.editable() || !advancedPanel_) return;
    if (preBlockEditor_) { preBlockEditor_->focusText(); return; }
    if (!finishEditing()) return;  // the outline editor, if any, saves first
    const QString database = QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation))
                                 .filePath("leyline/files.sqlite");
    auto *widget = new BlockEditor(engine_, preBlockSentinel(page), database, filePeer_,
                                   settings_.font(), theme_, advancedPanel_->metadataHost(),
                                   settings_.showAttributes);
    widget->setSpellCheck(settings_.spellCheck);
    widget->setMathPreview(settings_.mathPreview);
    widget->setUndoGrouping(settings_.undoGrouping);
    widget->setRemoteImages(settings_.remoteImages);
    if (!widget->valid()) {
        const QString error = widget->error();
        delete widget;
        warn(error);  // e.g. an engine that can't yet open an empty pre-block
        return;
    }
    preBlockEditor_ = widget;
    // The save-status margin is positioned by the outline overlay, which this editor
    // bypasses; in the fold it would sit over the text. Hide it — the Done button and
    // the status line carry save state here.
    if (widget->marginWidget()) widget->marginWidget()->hide();
    advancedPanel_->metadataHost()->layout()->addWidget(widget);
    advancedPanel_->setMetadataEditing(true);
    connect(widget, &BlockEditor::message, this, &Reader::warn);
    connect(widget, &BlockEditor::draftRetained, this, &Reader::draftRetained);
    connect(widget, &BlockEditor::changed, this, [this](const QString &page) {
        outline_->setWarning({});
        emit sourceChanged(page);
    });
    connect(widget, &BlockEditor::identitiesChanged, this, &Reader::identitiesChanged);
    connect(widget, &BlockEditor::doneRequested, this, &Reader::closePreBlock);
    widget->focusText(BlockEditor::caretAtEnd);
}

void Reader::closePreBlock() {
    if (!preBlockEditor_) return;
    BlockEditor *editor = preBlockEditor_;
    preBlockEditor_ = nullptr;  // clear first: finish() -> changed -> render must not re-enter
    editor->finish();
    editor->deleteLater();
    if (advancedPanel_) advancedPanel_->setMetadataEditing(false);
    updateAdvanced();  // rebuild the fold for the page as it now stands
    outline_->setFocus();
}

void Reader::openGraph() {
    if (state_ && location().kind == Location::Graph) { focusSurface(); return; }
    QString page = location().kind == Location::PageView ? location().key : QString();
    if (page.isEmpty() && state_) {
        for (int i = state_->cursor; i >= 0; --i)
            if (state_->history[i].kind == Location::PageView || state_->history[i].kind == Location::Graph) {
                page = state_->history[i].key;
                break;
            }
    }
    if (page.isEmpty()) {
        auto first = std::find_if(pages_.cbegin(), pages_.cend(), [](const auto &p) { return !p.journal; });
        if (first != pages_.cend()) page = first->path;
    }
    go({Location::Graph, page, {}});
}

void Reader::updateJournalAction() {
    const QString page = "journals/" + engine_.journal().fileStem(QDate::currentDate()) + ".md";
    journalActions_->setVisible(location().kind == Location::Journals && engine_.editable() &&
                                !QFileInfo::exists(QDir(engine_.path()).filePath(page)));
}

void Reader::addTodayJournal() {
    if (location().kind != Location::Journals || !engine_.editable())
        return;
    if (beforeNavigation && !beforeNavigation())
        return;
    if (!finishEditing())
        return;
    const QString page = "journals/" + engine_.journal().fileStem(QDate::currentDate()) + ".md";
    QString error;
    if (!engine_.createEmptyPage(page, &error)) {
        warn(error);
        return;
    }
    emit sourceChanged(page);
    closeFind(false);
    int journals = 0;
    for (const auto &p : pages_) {
        if (p.journal)
            ++journals;
        if (p.path == page)
            break;
    }
    state_->journalsShown = std::max(state_->journalsShown, journals);
    outline_->setScrollValue(0);
    refresh();
    const auto blocks = engine_.blocks(page);
    if (!blocks.isEmpty())
        startEditing(blocks.first().id, -1);
}

void Reader::addFirstBlock() {
    if (location().kind != Location::EmptyPage || !engine_.editable())
        return;
    const QString name = location().key;
    // The engine owns the page-name rules (Windows file-name rules, Logseq's ___).
    if (const QString problem = Engine::pageNameProblem(name); !problem.isEmpty()) {
        warn(problem);
        return;
    }
    QString stem = name;
    stem.replace('/', "___");
    if (beforeNavigation && !beforeNavigation())
        return;
    if (!finishEditing())
        return;
    QString error;
    QString page = engine_.resolvePage(name, &error);
    if (!error.isEmpty()) {
        warn(error);
        return;
    }
    if (page.isEmpty()) {
        page = "pages/" + stem + ".md";
        if (QFileInfo::exists(QDir(engine_.path()).filePath(page))) {
            emit message("A file already uses this page name. Reload files before editing it.");
            return;
        }
        if (!engine_.createEmptyPage(page, &error)) {
            warn(error);
            return;
        }
        emit sourceChanged(page);
    }
    go({Location::PageView, page, {}});
    const auto blocks = engine_.blocks(page);
    if (!blocks.isEmpty())
        startEditing(blocks.first().id, -1);
}

void Reader::loadMoreJournals() {
    if (!state_ || state_->cursor < 0 || state_->history[state_->cursor].kind != Location::Journals || loadingJournals_) return;
    loadingJournals_ = true;
    const auto revision = revision_;
    QTimer::singleShot(0, this, [this, revision] {
        loadingJournals_ = false;
        if (revision != revision_ || !state_ || state_->cursor < 0 || state_->history[state_->cursor].kind != Location::Journals ||
            (findBar_->isVisible() && !findQuery_.isEmpty())) return;
        int consumed = 0;
        const auto remaining = std::count_if(pages_.cbegin(), pages_.cend(), [](const PageInfo &page) { return page.journal; });
        if (state_->journalsShown >= remaining) return;
        state_->journalsShown = std::min(int(remaining), state_->journalsShown + 8);
        // Rebuild with the larger window; cheap because rows are lazy.
        int total = state_->journalsShown;
        auto rows = journalRows(engine_, pages_, folds(), 0, total, &consumed);
        QScopedValueRollback<bool> rendering(rendering_, true);
        outline_->setRows(std::move(rows), true);
    });
}


void Reader::onLink(const QString &href, bool newTab) {
    if (href.startsWith("refs:")) {
        // Controls inside the page's references sections (rows.cpp pageRows), not navigation.
        if (!state_ || state_->cursor < 0) return;
        if (href == "refs:more") ++state_->references.backlinkWindows;
        else if (href == "refs:unlinked") state_->references.unlinked = !state_->references.unlinked;
        else return;
        render(true);
        return;
    }
    Location target;
    if (viewTargets_.contains(href)) {
        target = viewTargets_.value(href);
    } else if (href.startsWith("page:")) {
        QString error;
        QString path = engine_.resolvePage(href.mid(5), &error);
        if (!error.isEmpty()) {
            warn(error);
            return;
        }
        if (path.isEmpty()) {
            target = {Location::EmptyPage, href.mid(5), {}};
        } else {
            target = {Location::PageView, path, {}};
        }
    } else if (href.startsWith("open:")) {
        const auto page = engine_.page(href.mid(5));
        if (page.path.isEmpty()) return;
        target = {Location::PageView, page.path, {}};
    } else if (href.startsWith("block:")) {
        Block b = engine_.block(href.mid(6));
        if (b.id.isEmpty()) return;
        target = {Location::PageView, b.page, b.id};
    } else {
        if (!QDesktopServices::openUrl(QUrl(href)))
            emit message("Could not open the link in its default application.");
        return;
    }
    if (newTab) emit newTabRequested(target);
    else go(target);
}

void Reader::onFold(const QString &foldKey, bool collapsedDefault, bool sourceFold) {
    Trace timing("reader.fold");
    if (!state_)
        return;
    if (findBar_->isVisible())
        closeFind(false);
    if (sourceFold) {
        auto policy = folds();
        policy.sourceDefaults = true;
        const bool now = !policy.folded(foldKey, collapsedDefault);
        QString target = foldKey;
        // Finishing a UUID-less edit can adopt causal identities for this page.
        const auto connection = connect(
            this, &Reader::identitiesChanged, this,
            [&target](const QHash<QString, QString> &map) { target = map.value(target, target); });
        const bool finished = finishEditing();
        disconnect(connection);
        if (!finished)
            return;
        // Show the fold at once. The collapsed:: write below reserialises the whole page
        // through the engine (~350 ms on a 227 KB page), so without this the view sat
        // still until it returned. The wanted state goes in folds().pending, which wins
        // over the file's collapsed:: in the render, and a forced repaint paints it before
        // the blocking write. pending is cleared the moment the write lands (either way).
        {
            Trace showIt("reader.fold.show");  // time to the fold appearing, before the write
            folds().pending[foldKey] = now;
            suppressSourceWatch_ = true;
            render(true);
            suppressSourceWatch_ = false;
            outline_->viewport()->repaint();
        }
        const auto block = engine_.block(target);
        QHash<QString, QString> changes;
        QString error;
        const bool ok = engine_.setCollapsed(target, now, filePeer_, &changes, &error);
        folds().pending.remove(foldKey);
        target = changes.value(target, target);
        folds().pending.remove(target);
        if (!ok) {
            warn(error);
            render(true);  // the write did not land: fall back to the file's collapsed::
            return;
        }
        if (!changes.isEmpty())
            emit identitiesChanged(changes);
        folds().revealed.remove(target);
        folds().overrides.remove(target);
        library_.setFold(target, std::nullopt);
        render(true);
        emit sourceChanged(block.page);
        return;
    }
    const bool now = !folds().folded(foldKey, collapsedDefault);
    folds().revealed.remove(foldKey);
    if (now == collapsedDefault)
        folds().overrides.remove(foldKey);
    else
        folds().overrides[foldKey] = now;
    library_.setFold(foldKey, now == collapsedDefault ? std::nullopt : std::optional<bool>(now));
    render(true);
    emit folded();
}

// Where the engine's task keyword sits in a block's text (UTF-16), or -1. The markup
// says which keyword and where the body after it starts, not where the keyword is:
// it is the last whole-word occurrence ending before that body (after any heading
// `#`s or leading property lines; only whitespace and style markers lie between).
static int taskMarkerAt(const QString &text, const leyline::Markup &m) {
    const QString task = qs(m.task);
    if (task.isEmpty())
        return -1;
    const int body = m.spans.empty() ? int(m.body_end) : int(m.spans[0].start);
    if (body < task.size())
        return -1;
    for (int at = text.lastIndexOf(task, body - task.size()); at >= 0; at = at ? text.lastIndexOf(task, at - 1) : -1) {
        const int end = at + task.size();
        if ((at == 0 || text[at - 1].isSpace()) && (end == text.size() || text[end].isSpace()))
            return at;
    }
    return -1;
}

// The task box (asked 2026-10-27): the keyword is replaced in the block's text by one
// edit through the file editor, so it saves, undoes and syncs like typing it would.
void Reader::copyBlockReference(const QString &id, bool embed) {
    if (!state_ || !engine_.editable())
        return;
    QString target = id;
    // Finishing a UUID-less edit can adopt causal identities for this page (as changeTask).
    const auto connection = connect(
        this, &Reader::identitiesChanged, this,
        [&target](const QHash<QString, QString> &map) { target = map.value(target, target); });
    const bool finished = finishEditing();
    disconnect(connection);
    if (!finished)
        return;
    const Block block = engine_.block(target);
    QHash<QString, QString> changes;
    QString error;
    const QString uuid = engine_.ensureBlockId(target, filePeer_, &changes, &error);
    if (uuid.isEmpty()) {
        warn(error.isEmpty() ? QStringLiteral("Could not settle the block's id") : error);
        return;
    }
    if (!changes.isEmpty())
        emit identitiesChanged(changes);
    const QString text = embed ? QStringLiteral("{{embed ((%1))}}").arg(uuid) : QStringLiteral("((%1))").arg(uuid);
    QGuiApplication::clipboard()->setText(text);
    if (!changes.isEmpty() || !block.page.isEmpty()) {
        render(true);
        emit sourceChanged(block.page);
    }
    emit message(embed ? QStringLiteral("Block embed copied: paste it into any block")
                       : QStringLiteral("Block reference copied: paste it into any block"));
}

void Reader::changeTask(const QString &id, const QString &task) {
    if (!state_ || !engine_.editable())
        return;
    QString target = id;
    // Finishing a UUID-less edit can adopt causal identities for this page (as onFold).
    const auto connection = connect(
        this, &Reader::identitiesChanged, this,
        [&target](const QHash<QString, QString> &map) { target = map.value(target, target); });
    const bool finished = finishEditing();
    disconnect(connection);
    if (!finished)
        return;
    const Block block = engine_.block(target);
    const auto markup = Engine::markup(block.text);
    const int at = taskMarkerAt(block.text, markup);
    const QString current = qs(markup.task);
    if (at < 0 || current == task)
        return;
    QHash<QString, QString> changes;
    QString error;
    if (!engine_.spliceBlock(target, block.text, at, current.size(), task, filePeer_, &changes, &error)) {
        warn(error);
        return;
    }
    if (!changes.isEmpty())
        emit identitiesChanged(changes);
    render(true);
    emit sourceChanged(block.page);
}

FoldState &Reader::folds() {
    if (!state_->fold) state_->fold = std::make_shared<FoldState>();  // a state made outside Window
    return *state_->fold;
}


void Reader::warn(const QString &text) {
    outline_->setWarning(text);
    emit warning(text);
}

bool Reader::reloadSource(const QString &page) {
    bool changed = false;
    QString error;
    if (!engine_.reloadPage(page, &changed, &error)) {
        warn(error);
        return false;
    }
    if (changed) emit sourceChanged(page);  // the window re-renders both panes and the list
    return changed;
}

void Reader::checkShownPages() {
    if (!state_ || state_->cursor < 0 || engine_.path().isEmpty()) return;
    QHash<QString, QPair<qint64, qint64>> seen;
    for (const Row &r : outline_->rows()) {
        if (r.page.isEmpty() || seen.contains(r.page)) continue;
        const QFileInfo info(QDir(engine_.path()).filePath(r.page));
        seen.insert(r.page, {info.size(), info.lastModified().toMSecsSinceEpoch()});
    }
    QString moved;
    for (auto it = seen.cbegin(); it != seen.cend(); ++it) {
        const auto was = watched_.constFind(it.key());
        if (was != watched_.cend() && *was != it.value()) { moved = it.key(); break; }
    }
    watched_ = seen;
    // With an editor open its worker merges the file; the stamps still follow it so
    // the first tick after the editor closes does not re-read an unchanged page.
    if (!moved.isEmpty() && !editor_) reloadSource(moved);
}
