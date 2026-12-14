// Virtualized outline view: one lazily built QTextDocument per visible row,
// heights estimated until measured, so a page costs its viewport, not its size.
#pragma once
#include "engine.h"
#include "remote_images.h"
#include "theme.h"
#include <QAbstractScrollArea>
#include <QCache>
#include <QFont>
#include <QHash>
#include <QImage>
#include <QPointer>
#include <QTextCharFormat>
#include <QBasicTimer>
#include <QEasingCurve>
#include <QElapsedTimer>
#include <QTextDocument>
#include <QVariant>
#include <QVector>
#include <functional>
#include <memory>
#include <vector>

// PreBlock: Logseq's pre-block, a page's non-property text before its first bullet.
// DORMANT since 0.7.69: the engine now parses a bare-heading first line as a normal
// block 0 (repaired to a `- ` bullet on save), so `pre_block()` returns "" and this row
// is no longer emitted on the default path. The kind, its rendering, and the editable
// pre-block plumbing (preBlockSentinel in rows.h, BlockEditor's preBlock_ path) are kept
// for a future "edit page metadata directly" feature (Wireleaf LATER, basis 0.7.68).
enum class RowKind { Title, Block, PreBlock, Section, Group, Crumb, Note, Gap };

// A chip beside a page title (picked 2026-10-27): an alias, or the dashed Add Alias.
struct Chip {
    QRect rect;  // viewport coordinates at the last paint
    QString text;
    bool add = false;
};

struct Row {
    RowKind kind = RowKind::Block;
    QString text;    // Title/Section/Group/Crumb/Note text
    QString target;  // href for Title/Group rows
    QStringList aliases;   // Title rows: the page's alias:: names, drawn as chips
    bool aliasAdd = false; // Title rows: offer Add Alias (an editable graph)
    QVector<Chip> chips;   // layout state: the chips as last painted
    QString warning;       // Title rows: the pane's outstanding warning, a hazard sign before the title
    QString id;      // block id
    QString page;    // owning page path
    int depth = 0;
    bool folded = false;
    int hidden = 0;
    bool highlight = false;
    QString embed;           // id of the {{embed}} block whose card this row is shown in
    bool embedding = false;  // the {{embed}} block itself: its text is the card that follows
    // Folding is remembered per place a block is shown: the block id on its own page,
    // the embedding row's key joined to it inside a card. The default is the block's
    // collapsed:: property, except that an embedded block itself opens: a stat block
    // can stay folded on Monsters and exploded where an article embeds it.
    QString foldKey;
    bool foldDefault = false;
    bool sourceFold = false;  // direct origin-page row in an editable graph
    std::shared_ptr<leyline::Markup> markup;  // Block rows
    // layout state
    int height = -1;
    int chars = 0;
    int images = 0;
    std::unique_ptr<QTextDocument> doc;
    // Rendered text of `doc` mapped back to the block's source: one segment per
    // inserted span, with the span's source offsets (UTF-16, see the bridge's
    // Span). Rebuilt with `doc`; a click on rendered text opens the editor at
    // the character under it (asked 2026-10-21).
    struct Segment {
        int docStart, docEnd;  // positions in `doc`
        int start, inner, end; // source offsets of the construct and its verbatim text
        leyline::SpanKind kind;
    };
    std::vector<Segment> segments;
    int bodyDocEnd = 0;  // `doc` position past the rendered body (before properties)
};

struct FindMatch {
    int row = -1;
    int occurrence = -1;
    QString page;
};

class HistoryControls;
class AdvancedPanel;

class OutlineView : public QAbstractScrollArea {
    Q_OBJECT
public:
    explicit OutlineView(const Theme &theme, QWidget *parent = nullptr);
    void setRows(std::vector<Row> rows, bool keepScroll = false);
    const std::vector<Row> &rows() const { return rows_; }
    // A refusal or failed save for this pane (asked 2026-10-27): a yellow hazard sign
    // before the first title until the pane navigates or an edit succeeds. Empty clears.
    void setWarning(const QString &text);
    QString warning() const { return warning_; }  // the amber line under the title, if any
    void setDocumentFont(const QFont &font);
    void setColumnWidth(int width);
    QFont documentFont() const { return font_; }
    int columnWidth() const { return columnWidth_; }
    void setEmphasis(const QString &text);
    void setHistoryAvailable(bool back, bool forward);
    QVector<FindMatch> findMatches(const QString &text, const QString &page) const;
    void setFindCurrent(const FindMatch &match);
    void scrollToFindMatch(const FindMatch &match, const QString &text);
    void scrollToJournal(const QString &page);
    void setAssetsRoot(const QString &path);
    void scrollToRowWithId(const QString &id);
    void revealRect(const QRect &viewportRect);
    // The resting position: the glide's target while one is running. Everything
    // that remembers or compares a scroll position reads this, never the bar.
    int scrollValue() const;
    void setScrollValue(int value);  // jumps; stops any glide
    void setSmoothScrolling(bool on) { smooth_ = on; }
    bool scrolling() const;  // a glide is in progress
    int rowCount() const { return int(rows_.size()); }
    const Row &row(int index) const { return rows_[index]; }
    void setEditor(const QString &id, QWidget *editor, int height, QWidget *margin = nullptr);
    void clearEditor();
    // The per-page "Advanced" fold (behaviour-lab B, 2026-10-29): recovery snapshots
    // and pre-block/metadata editing. The reader owns the panel (a child of the
    // viewport) and, after each render, tells this view whether the page's own title
    // should offer the disclosure. The view paints the "Advanced ◀/▼" control
    // on the title row, toggles it, reserves the panel's height below the title and
    // keeps the panel positioned there. `available` false also closes an open fold.
    void setAdvanced(AdvancedPanel *panel, bool available);
    bool advancedOpen() const { return advancedOpen_; }
    QString adjacentBlockId(const QString &id, bool backwards) const;
    // Block selection on the reading surface (asked 2026-10-21): Esc from an
    // editor selects its block; Shift+Up/Down and Shift+click extend it over
    // the page's direct rows; Up/Down move it; Tab/Shift+Tab move the run;
    // Ctrl+C copies it; Esc or a plain click clears it. Ids, not indices, so
    // it survives a re-render.
    void selectBlock(const QString &id);
    void selectRange(const QString &first, const QString &last);  // both must be direct rows
    void clearSelection();
    void extendSelection(bool down, bool keepAnchor);  // one direct row further; keepAnchor grows the run
    void stepOutOfSelection(bool down);  // plain Up/Down: into the text above or below the run
    // A drag that started in an editor at `id` and left it (asked 2026-10-21,
    // Logseq's drag-select): the run from `id` to the row under viewportPos.
    void beginDragSelection(const QString &id, const QPoint &viewportPos);
    bool hasSelection() const { return !selectionAnchor_.isEmpty(); }
    QString selectionFirst() const;  // first and last selected ids in row order
    QString selectionLast() const;
    QStringList selectedBlockIds() const;
    // The selection normalized to the model: sibling rows first..last at one
    // depth; through = the last row of last's subtree (what the highlight covers).
    // With exact subtrees on (the "Promote orphaned blocks" option) a selection
    // that reaches into a subtree is instead exactly the rows anchor..extent
    // (exact = true, depths mixed); siblingRun() ignores the option.
    struct Run { int first = -1, last = -1, through = -1, depth = 0; bool exact = false; };
    Run selectionRun() const;
    Run siblingRun() const;
    QString rowId(int row) const { return row >= 0 && row < int(rows_.size()) ? rows_[row].id : QString(); }
    void setExactSubtrees(bool on) { exactSubtrees_ = on; viewport()->update(); }
    void remapSelection(const QHash<QString, QString> &identities);
    void setEditingEnabled(bool enabled) { editingEnabled_=enabled; }
    void setRemoteImages(bool on) { remoteEnabled_ = on; }  // rows must be rebuilt after a change
    void setShowAttributes(bool on) { showAttributes_ = on; }  // id::/collapsed:: listed with the properties; rebuild rows after
    std::function<QString(const QString &)> blockPreview;  // BlockRef target -> text
    // Hit-test: the anchor href under a viewport point (tests find links by it).
    QString anchorAt(const QPoint &viewportPos, int *rowIndex, bool *onBullet) const;
    // The source caret for a click on a Block row's rendered text: the character
    // under the point, through Row::segments; -1 when the row has no document.
    int sourceCaret(int row, const QPoint &viewportPos);  // builds the row's document if needed
    int sourceCaret(int row, int documentPosition) const;

signals:
    void linkActivated(const QString &href);
    void linkNewTabRequested(const QString &href);
    void aliasAddRequested(const QString &page, const QRect &where);  // the Add Alias chip, viewport rect
    void aliasRemoveRequested(const QString &page, const QString &alias);
    void backRequested();
    void forwardRequested();
    // Direct receivers can rebuild rows during delivery; own the target ID.
    void foldToggled(QString foldKey, bool collapsedDefault, bool sourceFold);
    void nearEnd();
    void painted();
    // caret: source offset for the editor, -1 to leave the caret where it is.
    void editRequested(QString id, int caret);
    // A click on nothing editable (below the page, a heading, the margin): the
    // reader closes its editor as Escape would (asked 2026-10-21).
    void outsideClicked();
    // The task box of block `id`: set its marker to `task` (TODO, DONE, ...).
    void taskChangeRequested(QString id, QString task);
    // Right-click on a block: Copy block reference / Copy block embed (asked 2026-10-22).
    void blockReferenceRequested(QString id, bool embed);
    void undoRequested(bool redo);
    void selectionChanged();
    void indentSelectionRequested(bool outdent);
    void copySelectionRequested();
    // A left drag from one block onto another: the reader closes the editor
    // the press opened, then the run is selected.
    void dragSelectionStarted();
    // Asked 2026-10-21: whole parents, several at once, with their subtrees.
    void cutSelectionRequested();
    void deleteSelectionRequested();
    void pasteSelectionRequested();

  protected:
    bool event(QEvent *) override;
    void paintEvent(QPaintEvent *) override;
    void resizeEvent(QResizeEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void mouseDoubleClickEvent(QMouseEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;
    void extendDragTo(const QPoint &viewportPos);
    void contextMenuEvent(QContextMenuEvent *) override;
    void keyPressEvent(QKeyEvent *) override;
    void scrollContentsBy(int dx, int dy) override;
    void wheelEvent(QWheelEvent *) override;
    void timerEvent(QTimerEvent *) override;
private:
    struct Geometry {
        int left, column;
    };
    Geometry geometry() const;
    int textX(const Row &r, const Geometry &g) const;
    int textWidth(const Row &r, const Geometry &g) const;
    int padding(const Row &r) const;
    void paintChips(QPainter &p, Row &r, int x, int y);  // after the title's last line
    int hazardWidth() const;  // the sign and its gap, drawn in the margin before the title
    void paintHazard(QPainter &p, const Row &r, int x, int y) const;
    // The "Advanced" disclosure: available only on the page's own title (row 0).
    bool isAdvancedTitle(int i) const;
    int advancedExtra(int i) const;  // reserved panel height below the title when open
    void paintAdvancedControl(QPainter &p, const Row &r, int rowTop);  // stores advancedControlRect_
    void positionAdvanced();         // place/hide the panel in its reserved space
    void measureAdvancedPanel();     // recompute advancedPanelHeight_ from the panel
    QString warning_;
    const Chip *chipAt(const QPoint &pos, int *rowIndex) const;
    void buildDocument(Row &r, int width);
    bool insertImage(QTextCursor &cursor, QTextDocument &doc, const QString &target, int width);
    void insertSpan(QTextCursor &c, const QString &text, QTextCharFormat fmt);
    void insertLines(QTextCursor &c, const rust::Vec<leyline::Span> &spans,
                     const std::function<void(QTextCursor &, const leyline::Span &, bool)> &insertOne);
    int estimate(const Row &r, int width) const;
    void measure(int index, const Geometry &g);
    void ensureOffsets();
    void invalidateHeights(bool dropDocs);
    int rowAt(int contentY) const;
    void updateScrollRange();
    void positionEditor();
    void jumpTo(int value);
    void glideTo(int target);
    void glideBy(int delta);
    QString imagePathAt(const QPoint &viewportPos) const;
    QTextFormat formatAt(const QPoint &viewportPos) const;
    QVariant codeAt(const QPoint &viewportPos) const;
    // Why the formula under the pointer could not be typeset; empty elsewhere.
    QString mathProblemAt(const QPoint &viewportPos) const;
    QString searchableText(const Row &row) const;
    int rowOf(const QString &id) const;  // the block's direct row (not a card), -1 if none
    QString selectionAnchor_, selectionExtent_;
    bool exactSubtrees_ = false;

    Theme theme_;
    // A corner radius as the theme draws it: none under the bevelled schemes.
    double corner(double radius) const { return theme_.square ? 0 : radius; }
    HistoryControls *historyControls_;
    QFont font_;
    int columnWidth_ = 860;
    int indent_ = 26, bulletCol_ = 22, margin_ = 28;
    QString emphasis_;
    FindMatch findCurrent_;
    QString assetsRoot_;
    RemoteImages remoteImages_{this};
    bool remoteEnabled_ = true;  // Advanced option "Fetch remote images"
    bool showAttributes_ = false;  // the "View block attributes in-line" option
    QHash<QString, QString> imageSources_;  // canonical file path -> Logseq target
    QCache<QString, QImage> images_{32 * 1024};  // KiB of scaled previews
    std::vector<Row> rows_;
    std::vector<int> offsets_;  // rows_.size()+1 entries
    bool offsetsDirty_ = true;
    int total_ = 0;
    QWidget *editor_ = nullptr;
    QPointer<QWidget> editorMargin_;
    QString editorId_;
    // The "Advanced" fold, owned by the reader, positioned over the viewport in the
    // height reserved below the page title. advancedControlRect_ is the painted
    // disclosure's hit rect in viewport coordinates at the last paint.
    QPointer<AdvancedPanel> advancedPanel_;
    QString advancedPage_;  // the fold stays open across a same-page re-render, closes on navigation
    bool advancedAvailable_ = false;
    bool advancedOpen_ = false;
    int advancedPanelHeight_ = 0;
    QRect advancedControlRect_;
    QString pressId_;  // the block a left press landed on, until release
    bool dragging_ = false;
    int editorHeight_ = 0;
    bool editingEnabled_ = false;
    // Smooth scrolling: the bar eases from glideFrom_ to scrollTarget_ over
    // glideDuration_ ms of wall time, sampled on a timer at the screen's refresh
    // interval; a slow frame drops, it never stretches the motion. A new notch
    // moves the target and restarts the glide from where the bar is now.
    QBasicTimer glideTimer_;
    QElapsedTimer glideClock_;
    QEasingCurve glideCurve_{QEasingCurve::OutCubic};
    int glideFrom_ = 0, glideDuration_ = 0;
    int scrollTarget_ = 0;
    double wheelRemainder_ = 0;  // fractional notches from high-resolution wheels
    bool smooth_ = true;
};
