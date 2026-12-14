#include "outline.h"
#include "tex_math.h"
#include "advanced_panel.h"
#include "text_fold.h"
#include "editing_keys.h"
#include "history_controls.h"
#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDir>
#include <QFileInfo>
#include <QPainterPath>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QImageReader>
#include <QKeyEvent>
#include <limits>
#include <QFontDatabase>
#include <QMenu>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QScreen>
#include <QScrollBar>
#include <QTimerEvent>
#include <QStyle>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextImageFormat>
#include <QTextLayout>
#include <QTextTable>
#include <QRegularExpression>
#include <QToolButton>
#include <QToolTip>
#include <QUrl>
#include <algorithm>
#include <cmath>

namespace {
// Every occurrence of `needle` in the document, accents and case ignored
// (asked 2026-10-21: Ctrl+F "cafe" must find café). foldText keeps lengths,
// so positions in the folded raw text are document positions.
QVector<QPair<int, int>> foldedHits(const QTextDocument &doc, const QString &needle) {
    QVector<QPair<int, int>> hits;
    const QString folded = foldText(needle);
    if (folded.isEmpty()) return hits;
    const QString text = foldText(doc.toRawText());
    for (int from = 0; (from = text.indexOf(folded, from)) >= 0; from += folded.size())
        hits.push_back({from, folded.size()});
    return hits;
}
// Whether a math span is drawn as a formula; one that is not shows its TeX.
bool typesets(const leyline::Span &s) {
    return texmath::problem(qs(s.text), s.kind == leyline::SpanKind::MathBlock).isEmpty();
}
}  // namespace

using leyline::SpanKind;
static constexpr int codeCopyProperty = QTextFormat::UserProperty + 1;
// On the source of a formula that could not be typeset: the reason, shown on hover.
static constexpr int mathProblemProperty = QTextFormat::UserProperty + 2;
// Anchor of a task's checkbox glyph; the block id follows.
static const QString taskHref = QStringLiteral("task:");

OutlineView::OutlineView(const Theme &theme, QWidget *parent) : QAbstractScrollArea(parent), theme_(theme) {
    font_ = font();
    setFrameShape(QFrame::NoFrame);
    viewport()->setAutoFillBackground(true);
    QPalette p = viewport()->palette();
    p.setColor(QPalette::Window, theme_.surface);
    viewport()->setPalette(p);
    viewport()->setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    // Keep the renderer's 200px minimum text column plus its existing margins.
    setMinimumWidth(256 + style()->pixelMetric(QStyle::PM_ScrollBarExtent));
    historyControls_ = new HistoryControls(theme_, viewport());
    connect(historyControls_->back, &QToolButton::clicked, this, [this] {
        setFocus(Qt::MouseFocusReason);
        emit backRequested();
    });
    connect(historyControls_->forward, &QToolButton::clicked, this, [this] {
        setFocus(Qt::MouseFocusReason);
        emit forwardRequested();
    });
    connect(&remoteImages_, &RemoteImages::available, this, [this](const QString &source) {
        bool changed = false;
        for (Row &r : rows_) {
            if (!r.markup) continue;
            const auto &spans = r.markup->spans;
            if (std::any_of(spans.begin(), spans.end(), [&](const auto &s) {
                    return s.kind == SpanKind::Image && qs(s.target) == source;
                })) {
                r.doc.reset();
                r.height = -1;
                changed = true;
            }
        }
        if (changed) {
            offsetsDirty_ = true;
            ensureOffsets();
            updateScrollRange();
            viewport()->update();
        }
    });
}

void OutlineView::setWarning(const QString &text) {
    if (warning_ == text) return;
    warning_ = text;
    for (auto &r : rows_)
        if (r.kind == RowKind::Title) {  // only the title row relayouts, for the sign's width
            r.warning = text;
            break;
        }
    viewport()->update();  // the sign sits in the margin: no row changes size
}

int OutlineView::hazardWidth() const {
    QFont tf = font_;
    tf.setPointSizeF(font_.pointSizeF() * 1.9);
    return QFontMetrics(tf).capHeight() + 10;
}

// A warning triangle the height of the title's capitals, in the theme's warn colour
// with the exclamation mark cut from it in the surface colour.
void OutlineView::paintHazard(QPainter &p, const Row &, int x, int y) const {
    QFont tf = font_;
    tf.setPointSizeF(font_.pointSizeF() * 1.9);
    const QFontMetrics fm(tf);
    const int s = fm.capHeight();
    const int top = y + fm.ascent() - s;
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    QPainterPath tri;
    tri.moveTo(x + s / 2.0, top);
    tri.lineTo(x + s, top + s);
    tri.lineTo(x, top + s);
    tri.closeSubpath();
    p.setPen(Qt::NoPen);
    p.setBrush(theme_.warn);
    p.drawPath(tri);
    QFont mark = font_;
    mark.setBold(true);
    mark.setPixelSize(std::max(6, int(s * 0.62)));
    p.setFont(mark);
    p.setPen(theme_.surface);
    p.drawText(QRect(x, top + s / 5, s, s * 4 / 5), Qt::AlignHCenter | Qt::AlignVCenter, "!");
    p.restore();
}

static bool sameRowLayout(const Row &a, const Row &b) {
    if (a.aliases != b.aliases || a.aliasAdd != b.aliasAdd || a.warning != b.warning) return false;
    if (a.kind != b.kind || a.depth != b.depth || a.text != b.text || a.target != b.target ||
        a.folded != b.folded || a.hidden != b.hidden || a.embed != b.embed ||
        a.embedding != b.embedding || a.sourceFold != b.sourceFold || bool(a.markup) != bool(b.markup))
        return false;
    if (!a.markup)
        return true;
    const auto &x = *a.markup, &y = *b.markup;
    if (x.heading != y.heading || x.task != y.task || x.collapsed != y.collapsed ||
        x.spans.size() != y.spans.size() || x.properties.size() != y.properties.size())
        return false;
    return std::equal(x.spans.begin(), x.spans.end(), y.spans.begin(),
                      [](const auto &p, const auto &q) {
                          return p.kind == q.kind && p.style == q.style && p.text == q.text &&
                                 p.target == q.target;
                      }) &&
           std::equal(
               x.properties.begin(), x.properties.end(), y.properties.begin(),
               [](const auto &p, const auto &q) { return p.key == q.key && p.value == q.value; });
}

void OutlineView::setRows(std::vector<Row> rows, bool keepScroll) {
    int value = verticalScrollBar()->value();
    for (auto &r : rows)
        if (r.kind == RowKind::Title) { r.warning = warning_; break; }
    // Keep measured heights for unchanged layouts. The first editor projection
    // adopts causal block IDs, so IDs alone cannot identify an unchanged row.
    for (size_t i = 0; i < rows.size(); ++i) {
        rows[i].height = -1;
        if (i < rows_.size() && rows_[i].height >= 0 && sameRowLayout(rows_[i], rows[i]))
            rows[i].height = rows_[i].height;
    }
    rows_ = std::move(rows);
    findCurrent_ = {};
    imageSources_.clear();
    // A selection outlives a re-render by id; one whose blocks are gone does not.
    if (hasSelection() && (rowOf(selectionAnchor_) < 0 || rowOf(selectionExtent_) < 0)) {
        selectionAnchor_.clear();
        selectionExtent_.clear();
    }
    for (auto &r : rows_) {
        r.chars = 0;
        r.images = 0;
        if ((r.kind == RowKind::Block || r.kind == RowKind::PreBlock) && r.markup) {
            for (const auto &s : r.markup->spans) {
                r.chars += int(s.text.size()) + 1;
                QString target = qs(s.target);
                QUrl url(target);
                bool local = !assetsRoot_.isEmpty() && target.startsWith("../assets/");
                bool remote = remoteEnabled_ && !remoteImages_.root().isEmpty() && !url.host().isEmpty() &&
                              (url.scheme() == "http" || url.scheme() == "https");
                if (s.kind == SpanKind::Image && (local || remote))
                    ++r.images;
            }
        } else {
            r.chars = r.text.size();
        }
    }
    offsetsDirty_ = true;
    ensureOffsets();
    updateScrollRange();
    jumpTo(keepScroll ? value : 0);
    positionEditor();
    viewport()->update();
}

void OutlineView::setEditor(const QString &id, QWidget *editor, int height, QWidget *margin) {
    editor_ = editor;
    editorId_ = id;
    editorHeight_ = height;
    editorMargin_ = margin;
    // Stack the editor above its margin once, here. positionEditor() runs on
    // every paint; raising two siblings there swapped their order each time,
    // and every swap invalidated the viewport: a paint loop at a full core.
    if (editorMargin_)
        editorMargin_->raise();
    editor_->raise();
    for (auto &row : rows_)
        if (row.id == id)
            row.height = -1;
    offsetsDirty_ = true;
    ensureOffsets();
    updateScrollRange();
    positionEditor();
    viewport()->update();
}
void OutlineView::clearEditor(){
    if(editor_)editor_->hide();editor_=nullptr;
    if (editorMargin_)
        editorMargin_->hide();
    editorMargin_ = nullptr;
    for(auto &row:rows_)if(row.id==editorId_)row.height=-1;
    editorId_.clear();offsetsDirty_=true;ensureOffsets();updateScrollRange();viewport()->update();
}

bool OutlineView::isAdvancedTitle(int i) const {
    // The disclosure belongs to the pane's own page: its title is row 0. Aggregate
    // panes (journals, references) stack several titles; only the first is offered one.
    return advancedAvailable_ && i == 0 && i < int(rows_.size()) && rows_[i].kind == RowKind::Title;
}

int OutlineView::advancedExtra(int i) const {
    return advancedOpen_ && isAdvancedTitle(i) ? advancedPanelHeight_ : 0;
}

void OutlineView::measureAdvancedPanel() {
    if (!advancedPanel_) { advancedPanelHeight_ = 0; return; }
    const int w = geometry().column;
    advancedPanel_->setFixedWidth(w);
    int h = advancedPanel_->heightForWidth(w);
    if (h <= 0) h = advancedPanel_->sizeHint().height();
    advancedPanelHeight_ = h;
}

void OutlineView::setAdvanced(AdvancedPanel *panel, bool available) {
    advancedPanel_ = panel;
    const QString newPage = panel ? panel->page() : QString();
    if (newPage != advancedPage_) {  // a navigation: start collapsed
        advancedOpen_ = false;
        advancedPage_ = newPage;
    }
    advancedAvailable_ = available;
    if (!available) {
        advancedOpen_ = false;
        if (advancedPanel_) advancedPanel_->hide();
    }
    measureAdvancedPanel();
    advancedControlRect_ = QRect();  // recomputed at the next paint
    offsetsDirty_ = true;
    ensureOffsets();
    updateScrollRange();
    viewport()->update();
}

void OutlineView::paintAdvancedControl(QPainter &p, const Row &r, int rowTop) {
    // A small gold pill "Advanced ◀" (left triangle, collapsed) / "Advanced ▼"
    // (down, open), right-aligned in the title column, vertically centred on the
    // title's first line. The triangle matches the label text (asked 2026-10-29).
    const auto g = geometry();
    QFont label = font_;
    label.setPointSizeF(font_.pointSizeF() * 0.95);
    const QFontMetrics lfm(label);
    const QString text = advancedOpen_ ? QStringLiteral("Advanced ▼") : QStringLiteral("Advanced ◀");
    QFont tf = font_;
    tf.setPointSizeF(font_.pointSizeF() * 1.9);
    const int lineH = QFontMetrics(tf).lineSpacing();
    const int ph = lfm.height() + 8, pw = lfm.horizontalAdvance(text) + 18;
    const int x = g.left + g.column - pw;
    const int y = rowTop + padding(r) + (lineH - ph) / 2;
    QRect pill(x, y, pw, ph);
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(theme_.goldEdge, 1));
    p.setBrush(theme_.goldBg);
    p.drawRoundedRect(pill, corner(6), corner(6));
    p.setPen(theme_.goldText);
    p.setFont(label);
    p.drawText(pill, Qt::AlignCenter, text);
    p.restore();
    advancedControlRect_ = pill;
}

void OutlineView::positionAdvanced() {
    if (!advancedPanel_) return;
    if (!advancedOpen_ || !isAdvancedTitle(0) || rows_[0].height < 0) {
        advancedPanel_->hide();
        return;
    }
    ensureOffsets();
    const auto g = geometry();
    const int top = verticalScrollBar()->value();
    const int y = offsets_[0] - top + rows_[0].height;  // just below the title's content box
    advancedPanel_->setGeometry(g.left, y, g.column, advancedPanelHeight_);
    advancedPanel_->raise();
    advancedPanel_->show();
}

int OutlineView::rowOf(const QString &id) const {
    if (id.isEmpty()) return -1;
    for (int i = 0; i < int(rows_.size()); ++i)
        if (rows_[i].kind == RowKind::Block && rows_[i].id == id && rows_[i].embed.isEmpty()) return i;
    return -1;
}

void OutlineView::selectBlock(const QString &id) {
    if (rowOf(id) < 0) {
        clearSelection();
        return;
    }
    selectionAnchor_ = selectionExtent_ = id;
    viewport()->update();
    emit selectionChanged();
}

void OutlineView::selectRange(const QString &first, const QString &last) {
    if (rowOf(first) < 0 || rowOf(last) < 0) {
        clearSelection();
        return;
    }
    selectionAnchor_ = first;
    selectionExtent_ = last;
    viewport()->update();
    emit selectionChanged();
}

void OutlineView::clearSelection() {
    if (!hasSelection()) return;
    selectionAnchor_.clear();
    selectionExtent_.clear();
    viewport()->update();
    emit selectionChanged();
}

// The selection as the model defines it (asked 2026-10-21): a run of sibling
// blocks at one depth, their subtrees riding along. The anchor or extent may
// sit inside a subtree: Shift+Down from a parent reaches its child, a drag or
// Shift+click ends on one. The run is taken at the shallowest depth between
// them, so a parent reached through its child is the parent (asked 2026-10-26:
// Ctrl+X on a parent and child "simply copies"; the engine refused Rope..Hemp
// as not siblings after the clipboard was filled).
OutlineView::Run OutlineView::siblingRun() const {
    Run run;
    const int a = rowOf(selectionAnchor_), b = rowOf(selectionExtent_);
    if (a < 0 || b < 0) return run;
    const QString page = rows_[a].page;
    auto direct = [&](int i) {
        return i >= 0 && i < int(rows_.size()) && rows_[i].kind == RowKind::Block && rows_[i].embed.isEmpty() &&
               rows_[i].page == page;
    };
    int lo = std::min(a, b), hi = std::max(a, b);
    if (!direct(hi) || !direct(lo)) lo = hi = a;  // an extent off the page: the anchor alone
    int depth = rows_[lo].depth;
    for (int i = lo; i <= hi; ++i)
        if (direct(i)) depth = std::min(depth, rows_[i].depth);
    run.first = lo;
    for (int i = lo; direct(i); --i)
        if (rows_[i].depth <= depth) {  // lo's ancestor at the run's depth
            run.first = i;
            depth = rows_[i].depth;
            break;
        }
    run.last = hi;
    while (run.last > run.first && rows_[run.last].depth > depth) --run.last;
    run.through = run.last;
    while (direct(run.through + 1) && rows_[run.through + 1].depth > depth) ++run.through;
    run.depth = depth;
    return run;
}

OutlineView::Run OutlineView::selectionRun() const {
    Run run = siblingRun();
    if (!exactSubtrees_ || run.first < 0) return run;
    const int a = rowOf(selectionAnchor_), b = rowOf(selectionExtent_);
    const int lo = std::min(a, b), hi = std::max(a, b);
    if (lo == run.first && hi == run.last) return run;  // the selection never entered a subtree
    run.first = lo;
    run.last = hi;
    run.through = hi;
    run.exact = true;
    return run;
}

QString OutlineView::selectionFirst() const {
    const Run run = selectionRun();
    return run.first < 0 ? QString() : rows_[run.first].id;
}

QString OutlineView::selectionLast() const {
    const Run run = selectionRun();
    return run.last < 0 ? QString() : rows_[run.last].id;
}

// The run's own blocks, not the children riding along.
QStringList OutlineView::selectedBlockIds() const {
    QStringList ids;
    const Run run = selectionRun();
    for (int i = run.first; i >= 0 && i <= run.last; ++i)
        if (rows_[i].kind == RowKind::Block && rows_[i].embed.isEmpty() &&
            (run.exact || rows_[i].depth == run.depth))
            ids << rows_[i].id;
    return ids;
}

void OutlineView::remapSelection(const QHash<QString, QString> &identities) {
    selectionAnchor_ = identities.value(selectionAnchor_, selectionAnchor_);
    selectionExtent_ = identities.value(selectionExtent_, selectionExtent_);
    pressId_ = identities.value(pressId_, pressId_);  // a drag survives the editor it opened closing
}

// Move the extent to the next direct block row of the same page (a card's
// rows and another page's rows end the walk); without keepAnchor the whole
// selection moves there.
void OutlineView::extendSelection(bool down, bool keepAnchor) {
    const int e = rowOf(selectionExtent_);
    if (e < 0) return;
    int next = e;
    for (int i = e + (down ? 1 : -1); i >= 0 && i < int(rows_.size()); i += down ? 1 : -1) {
        if (rows_[i].kind != RowKind::Block) continue;
        if (rows_[i].embed.isEmpty() && rows_[i].page == rows_[e].page) next = i;
        break;
    }
    if (next == e) return;
    selectionExtent_ = rows_[next].id;
    if (!keepAnchor) selectionAnchor_ = selectionExtent_;
    ensureOffsets();
    revealRect(QRect(0, offsets_[next] - verticalScrollBar()->value(), viewport()->width(),
                     std::max(1, rows_[next].height)));
    viewport()->update();
    emit selectionChanged();
}

// Plain Up/Down leave the selection for the text beside it (asked 2026-11-15: moving
// the selection "is what shift multi-selecting is for"). Up opens the block above the
// run at its end; Down the block below the run, and below the children riding along,
// at its start. With no such block the run's own edge opens instead, so the key always
// lands in text.
void OutlineView::stepOutOfSelection(bool down) {
    const Run run = selectionRun();
    if (run.first < 0) return;
    const QString edge = rows_[down ? run.through : run.first].id;
    const QString beyond = adjacentBlockId(edge, !down);
    const bool outside = !beyond.isEmpty();
    clearSelection();
    // The caret: a source offset, or the end of the text (BlockEditor::caretAtEnd).
    emit editRequested(outside ? beyond : edge, down == outside ? 0 : std::numeric_limits<int>::max());
}

bool OutlineView::event(QEvent *e) {
    if (hasSelection()) {
        // Keep Esc and Ctrl+C from the window's shortcuts, and Tab from the
        // focus chain, while a selection owns them.
        if (e->type() == QEvent::ShortcutOverride) {
            auto *key = static_cast<QKeyEvent *>(e);
            if (key->key() == Qt::Key_Escape || key->matches(QKeySequence::Copy) || key->matches(QKeySequence::Cut) ||
                key->matches(QKeySequence::Paste) || key->matches(QKeySequence::Delete)) {
                e->accept();
                return true;
            }
        }
        if (e->type() == QEvent::KeyPress) {
            auto *key = static_cast<QKeyEvent *>(e);
            if (key->key() == Qt::Key_Tab || key->key() == Qt::Key_Backtab) {
                keyPressEvent(key);
                return true;
            }
        }
    }
    return QAbstractScrollArea::event(e);
}

QString OutlineView::adjacentBlockId(const QString &id, bool backwards) const {
    for (int i = 0; i < int(rows_.size()); ++i)
        if (rows_[i].kind == RowKind::Block && rows_[i].id == id) {
            const int next = i + (backwards ? -1 : 1);
            if (next >= 0 && next < int(rows_.size()) && rows_[next].kind == RowKind::Block &&
                rows_[next].page == rows_[i].page)
                return rows_[next].id;
            break;
        }
    return {};
}
void OutlineView::positionEditor(){
    if(!editor_)return;ensureOffsets();const auto g=geometry();
    for(int i=0;i<int(rows_.size());++i)if(rows_[i].id==editorId_){
            const int x = textX(rows_[i], g),
                      y = offsets_[i] - verticalScrollBar()->value() + padding(rows_[i]);
            int width = textWidth(rows_[i], g);
            if (editorMargin_) {
                // The viewport already has a right border beside its scrollbar.
                // Place compact controls there without taking width from the text.
                editorMargin_->setGeometry(viewport()->width() - 24, y, 20,
                                           std::max(120, editorHeight_));
                editorMargin_->show();
            }
            editor_->setGeometry(x, y, width, editorHeight_);
            editor_->show();
            return;
    }
    editor_->hide();
    if (editorMargin_)
        editorMargin_->hide();
}

void OutlineView::setDocumentFont(const QFont &font) {
    font_ = font;
    invalidateHeights(true);
}

void OutlineView::setColumnWidth(int width) {
    columnWidth_ = width;
    invalidateHeights(true);
}

void OutlineView::setEmphasis(const QString &text) {
    if (emphasis_ == text) return;
    emphasis_ = text;
    for (auto &r : rows_) r.doc.reset();
    viewport()->update();
}

void OutlineView::setHistoryAvailable(bool back, bool forward) {
    historyControls_->setAvailable(back, forward);
}

QString OutlineView::searchableText(const Row &r) const {
    if ((r.kind != RowKind::Block && r.kind != RowKind::PreBlock) || !r.markup) return r.text;
    QString out;
    const auto &m = *r.markup;
    if (m.task.size()) {
        QString task = qs(m.task);
        out += (task == "DONE" || task.startsWith("CANCEL")) ? QStringLiteral("☑ ") : QStringLiteral("☐ ");
        if (task != "TODO" && task != "DONE") out += task + " ";
    }
    for (const auto &s : m.spans) {
        switch (s.kind) {
        case SpanKind::Break: out += '\n'; break;
        case SpanKind::Tag: out += "#" + qs(s.text); break;
        case SpanKind::BlockRef:
            out += blockPreview ? blockPreview(qs(s.target)) : QStringLiteral("…");
            break;
        // A loaded image occupies one document character; its alt text is not visible.
        case SpanKind::Image: out += QChar::ObjectReplacementCharacter; break;
        // So does a typeset formula; one that could not be typeset shows its source.
        case SpanKind::Math:
        case SpanKind::MathBlock:
            if (typesets(s)) out += QChar::ObjectReplacementCharacter;
            else out += qs(s.text);
            break;
        default: out += qs(s.text); break;
        }
    }
    QStringList props;
    for (const auto &p : m.properties) {
        QString key = qs(p.key);
        if (showAttributes_ || (key != "id" && key != "collapsed")) props << key + ": " + qs(p.value);
    }
    if (!props.isEmpty()) {
        if (!m.spans.empty()) out += '\n';
        out += props.join("  ·  ");
    }
    return out;
}

QVector<FindMatch> OutlineView::findMatches(const QString &text, const QString &page) const {
    QVector<FindMatch> matches;
    if (text.isEmpty()) return matches;
    const bool journals = page.isEmpty();
    for (int i = 0; i < int(rows_.size()); ++i) {
        const Row &r = rows_[i];
        if (journals) {
            if (r.kind == RowKind::Title && !r.target.startsWith("open:journals/")) continue;
            if (r.kind == RowKind::Block && !r.page.startsWith("journals/")) continue;
        } else {
            if (r.kind != RowKind::Title && (r.kind != RowKind::Block || r.page != page)) continue;
            // Linked-reference headings are not part of the current page.
            if (r.kind == RowKind::Title && i != 0) continue;
        }
        if (r.kind != RowKind::Title && r.kind != RowKind::Block) continue;
        const QString haystack = foldText(searchableText(r));  // same length as the text
        const QString needle = foldText(text);
        int from = 0, occurrence = 0;
        while ((from = haystack.indexOf(needle, from)) >= 0) {
            const QString matchPage = journals ?
                (r.kind == RowKind::Title ? r.target.mid(5) : r.page) : page;
            matches.push_back({i, occurrence++, matchPage});
            from += text.size();
        }
    }
    return matches;
}

void OutlineView::setFindCurrent(const FindMatch &match) {
    if (findCurrent_.row == match.row && findCurrent_.occurrence == match.occurrence) return;
    if (findCurrent_.row >= 0 && findCurrent_.row < int(rows_.size())) rows_[findCurrent_.row].doc.reset();
    findCurrent_ = match;
    if (findCurrent_.row >= 0 && findCurrent_.row < int(rows_.size())) rows_[findCurrent_.row].doc.reset();
    viewport()->update();
}

void OutlineView::setAssetsRoot(const QString &path) {
    assetsRoot_ = QFileInfo(path).canonicalFilePath();
    if (!QFileInfo(assetsRoot_).isDir()) assetsRoot_.clear();
    images_.clear();
    invalidateHeights(true);
}

void OutlineView::invalidateHeights(bool dropDocs) {
    for (auto &r : rows_) {
        r.height = -1;
        if (dropDocs) r.doc.reset();
    }
    measureAdvancedPanel();  // the fold's height tracks the column width and font
    offsetsDirty_ = true;
    ensureOffsets();
    updateScrollRange();
    viewport()->update();
}

OutlineView::Geometry OutlineView::geometry() const {
    int vw = viewport()->width();
    int column = std::min(columnWidth_, std::max(200, vw - 2 * margin_));
    return {(vw - column) / 2, column};
}

int OutlineView::textX(const Row &r, const Geometry &g) const {
    switch (r.kind) {
    case RowKind::Block: return g.left + r.depth * indent_ + bulletCol_;
    case RowKind::PreBlock:
    case RowKind::Crumb: return g.left + bulletCol_;
    default: return g.left;
    }
}

int OutlineView::textWidth(const Row &r, const Geometry &g) const {
    return std::max(80, g.left + g.column - textX(r, g));
}

int OutlineView::padding(const Row &r) const {
    switch (r.kind) {
    case RowKind::Title: return 10;
    case RowKind::Section: return 8;
    case RowKind::Group: return 6;
    case RowKind::Crumb: return 1;
    case RowKind::Gap: return 0;
    default: return 3;
    }
}

int OutlineView::estimate(const Row &r, int width) const {
    QFontMetrics fm(font_);
    if (r.kind == RowKind::Gap) return 14;
    double lines = std::max(1.0, std::ceil(r.chars * fm.averageCharWidth() / double(width)));
    double scale = r.kind == RowKind::Title ? 1.9 : 1.0;
    return int(lines * fm.lineSpacing() * scale) + r.images * 280 + 2 * padding(r);
}

bool OutlineView::insertImage(QTextCursor &cursor, QTextDocument &doc,
                              const QString &target, int width) {
    const QString prefix = QStringLiteral("../assets/");
    QString path;
    if (target.startsWith(prefix)) {
        if (assetsRoot_.isEmpty()) return false;
        QString name = target.mid(prefix.size());
        if (name.isEmpty() || name == "." || name == ".." || name.contains('/') || name.contains('\\'))
            return false;
        QFileInfo file(QDir(assetsRoot_).filePath(name));
        path = file.canonicalFilePath();
        if (!file.isFile() || QFileInfo(path).canonicalPath() != assetsRoot_) return false;
    } else {
        path = remoteEnabled_ ? remoteImages_.localPath(target) : QString();
        if (path.isEmpty()) return false;
    }

    QString key = path + ':' + QString::number(width);
    QImage image;
    if (auto *cached = images_.object(key)) {
        image = *cached;
    } else {
        QImageReader reader(path);
        reader.setAutoTransform(true);
        QSize size = reader.size();
        if (!size.isValid()) return false;
        QSize limit(std::min(width, 640), 420);
        if (size.width() > limit.width() || size.height() > limit.height())
            reader.setScaledSize(size.scaled(limit, Qt::KeepAspectRatio));
        image = reader.read();
        if (image.isNull()) return false;
        images_.insert(key, new QImage(image),
                       std::max(1, int((image.sizeInBytes() + 1023) / 1024)));
    }
    QUrl url = QUrl::fromLocalFile(path);
    doc.addResource(QTextDocument::ImageResource, url, image);
    QTextImageFormat format;
    format.setName(url.toString());
    format.setWidth(image.width());
    format.setHeight(image.height());
    cursor.insertImage(format);
    imageSources_.insert(path, target);
    return true;
}

// A block's spans as lines (split at Break). Runs of lines that start with "|" are
// Markdown tables, as Logseq renders them: one row per line, cells split at
// unescaped pipes, a |---| line dropped (and the line above it made the header),
// a line of empty cells dropped. The engine keeps a continuation line's leading
// whitespace, so a table line is recognised after trimming it.
namespace {
using Line = std::vector<leyline::Span>;
bool isTableLine(const Line &line) {
    for (const auto &s : line) {
        const QString t = qs(s.text);
        if (s.kind == SpanKind::Text && t.trimmed().isEmpty()) continue;
        return s.kind == SpanKind::Text && t.trimmed().startsWith('|');
    }
    return false;
}
bool isSeparatorLine(const Line &line) {
    static const QRegularExpression rule("^\\|?[\\s:|-]*-[\\s:|-]*\\|?$");
    QString text;
    for (const auto &s : line) {
        if (s.kind != SpanKind::Text) return false;
        text += qs(s.text);
    }
    return rule.match(text.trimmed()).hasMatch();
}
// Cells of one table line; "\|" is a literal pipe.
std::vector<Line> tableCells(const Line &line) {
    std::vector<Line> cells(1);
    bool first = true;  // text before the first pipe is the margin, not a cell
    for (const auto &s : line) {
        if (s.kind != SpanKind::Text) {
            cells.back().push_back(s);
            first = false;
            continue;
        }
        const QString text = qs(s.text);
        QString piece;
        int pieceStart = 0;  // offset of the piece in the span's text ("\\|" drifts it by one)
        auto flush = [&] {
            if (!piece.isEmpty()) {
                leyline::Span part = s;
                part.text = rust::String(piece.toUtf8().constData());
                part.inner = std::min(s.end, s.inner + uint32_t(pieceStart));
                cells.back().push_back(part);
                piece.clear();
            }
        };
        for (int i = 0; i < text.size(); ++i) {
            if (piece.isEmpty()) pieceStart = i;
            if (text[i] == '\\' && i + 1 < text.size() && text[i + 1] == '|') {
                piece += '|';
                ++i;
            } else if (text[i] == '|') {
                flush();
                if (first) cells.clear();
                first = false;
                cells.emplace_back();
            } else {
                piece += text[i];
            }
        }
        flush();
    }
    // the trailing pipe leaves an empty cell behind it
    auto blank = [](const Line &cell) {
        return std::all_of(cell.begin(), cell.end(), [](const auto &s) {
            return s.kind == SpanKind::Text && qs(s.text).trimmed().isEmpty();
        });
    };
    if (cells.size() > 1 && blank(cells.back())) cells.pop_back();
    for (auto &cell : cells)
        for (auto &s : cell)
            if (s.kind == SpanKind::Text) {
                const QString text = qs(s.text);
                int lead = 0;
                while (lead < text.size() && text[lead].isSpace()) ++lead;
                s.inner = std::min(s.end, s.inner + uint32_t(lead));
                s.text = rust::String(text.trimmed().toUtf8().constData());
            }
    return cells;
}
}  // namespace

void OutlineView::insertLines(QTextCursor &c, const rust::Vec<leyline::Span> &spans,
                              const std::function<void(QTextCursor &, const leyline::Span &, bool)> &insertOne) {
    std::vector<Line> lines(1);
    for (const auto &s : spans) {
        if (s.kind == SpanKind::Break) lines.emplace_back();
        else lines.back().push_back(s);
    }
    bool firstLine = true;
    for (size_t i = 0; i < lines.size();) {
        if (!isTableLine(lines[i])) {
            if (!firstLine) c.insertBlock(QTextBlockFormat());  // not the centring of a displayed formula above
            firstLine = false;
            for (const auto &s : lines[i]) insertOne(c, s, false);
            ++i;
            continue;
        }
        size_t end = i;
        while (end < lines.size() && isTableLine(lines[end])) ++end;
        std::vector<std::vector<Line>> body;
        int header = -1;
        for (size_t k = i; k < end; ++k) {
            if (isSeparatorLine(lines[k])) {
                if (!body.empty() && header < 0 && int(body.size()) == 1) header = 0;
                continue;
            }
            auto cells = tableCells(lines[k]);
            const bool empty = std::all_of(cells.begin(), cells.end(), [](const Line &cell) { return cell.empty(); });
            if (!empty) body.push_back(std::move(cells));
        }
        i = end;
        if (body.empty()) continue;
        size_t columns = 1;
        for (const auto &row : body) columns = std::max(columns, row.size());
        QTextTableFormat tf;
        tf.setCellPadding(5);
        tf.setCellSpacing(0);
        tf.setBorder(0);
        tf.setTopMargin(2);
        tf.setBottomMargin(2);
        tf.setWidth(QTextLength(QTextLength::PercentageLength, 100));
        // A table that opens the block goes into the document's first block; a
        // later one starts its own block after the text above it.
        if (!firstLine) c.insertBlock(QTextBlockFormat());
        firstLine = false;
        QTextTable *table = c.insertTable(int(body.size()), int(columns), tf);
        for (int row = 0; row < int(body.size()); ++row) {
            for (int col = 0; col < int(columns); ++col) {
                QTextTableCell cell = table->cellAt(row, col);
                QTextCharFormat cf = cell.format();
                if (row % 2 == 1) cf.setBackground(theme_.code);
                cell.setFormat(cf);
                if (col >= int(body[row].size())) continue;
                QTextCursor cc = cell.firstCursorPosition();
                for (const auto &s : body[row][col]) insertOne(cc, s, row == header);
            }
        }
        c.movePosition(QTextCursor::End);
    }
}

void OutlineView::buildDocument(Row &r, int width) {
    r.doc = std::make_unique<QTextDocument>();
    r.segments.clear();
    r.bodyDocEnd = 0;
    QTextDocument &doc = *r.doc;
    doc.setDocumentMargin(0);
    doc.setDefaultFont(font_);
    QTextCursor c(&doc);
    QTextCharFormat base;
    base.setForeground(theme_.text);
    base.setFont(font_);
    QFont smallFont = font_;
    smallFont.setPointSizeF(font_.pointSizeF() * 0.85);
    switch (r.kind) {
    case RowKind::Title: {
        QTextCharFormat f = base;
        QFont tf = font_;
        tf.setPointSizeF(font_.pointSizeF() * 1.9);
        tf.setWeight(QFont::DemiBold);
        f.setFont(tf);
        f.setForeground(theme_.heading);
        if (!r.target.isEmpty()) {
            f.setAnchor(true);
            f.setAnchorHref(r.target);
        }
        c.insertText(r.text, f);
        break;
    }
    case RowKind::Section: {
        QTextCharFormat f = base;
        QFont sf = smallFont;
        sf.setLetterSpacing(QFont::AbsoluteSpacing, 1.2);
        sf.setCapitalization(QFont::AllUppercase);
        f.setFont(sf);
        f.setForeground(theme_.muted);
        if (!r.target.isEmpty()) {  // a section that is also a control (Unlinked references)
            f.setAnchor(true);
            f.setAnchorHref(r.target);
        }
        c.insertText(r.text, f);
        break;
    }
    case RowKind::Group: {
        QTextCharFormat f = base;
        QFont gf = font_;
        gf.setWeight(QFont::DemiBold);
        f.setFont(gf);
        f.setForeground(theme_.heading);
        f.setAnchor(true);
        f.setAnchorHref(r.target);
        c.insertText(r.text, f);
        break;
    }
    case RowKind::Crumb: {
        QTextCharFormat f = base;
        f.setFont(smallFont);
        f.setForeground(theme_.muted);
        c.insertText(r.text, f);
        break;
    }
    case RowKind::Note: {
        QTextCharFormat f = base;
        f.setForeground(theme_.muted);
        c.insertText(r.text, f);
        break;
    }
    case RowKind::Gap: break;
    case RowKind::PreBlock:
    case RowKind::Block: {
        const auto &m = *r.markup;
        if (r.embedding) {
            // The {{embed}} block: its content is the card below; only a failure shows here.
            QTextCharFormat f = base;
            f.setFont(smallFont);
            f.setForeground(theme_.muted);
            c.insertText(r.text, f);
            break;
        }
        QTextCharFormat body = base;
        if (m.heading) {
            static const double scale[] = {1.7, 1.45, 1.25, 1.1, 1.0, 1.0};
            QFont hf = font_;
            hf.setPointSizeF(font_.pointSizeF() * scale[std::min<int>(m.heading, 6) - 1]);
            hf.setWeight(QFont::DemiBold);
            body.setFont(hf);
            body.setForeground(theme_.heading);
        }
        if (m.task.size()) {
            QString task = qs(m.task);
            bool done = task == "DONE" || task.startsWith("CANCEL");
            QTextCharFormat tf = body;
            tf.setForeground(done ? theme_.muted : theme_.link);
            // The box is a control in an editable graph: a click toggles TODO and DONE,
            // a right-click offers every state (asked 2026-10-27). The space is not.
            QTextCharFormat box = tf;
            if (editingEnabled_) {
                box.setAnchor(true);
                box.setAnchorHref(taskHref + r.id);
            }
            c.insertText(done ? QStringLiteral("☑") : QStringLiteral("☐"), box);
            c.insertText(QStringLiteral(" "), tf);
            if (task != "TODO" && task != "DONE") {
                QTextCharFormat kf = body;
                kf.setFont(smallFont);
                kf.setForeground(theme_.muted);
                c.insertText(task + " ", kf);
            }
            // The marker glyphs stand for the keyword: a click on them is the block's
            // start, a click past them the start of the text after the keyword.
            const int after = m.spans.empty() ? int(m.body_end) : int(m.spans[0].start);
            r.segments.push_back({0, c.position(), 0, after, after, SpanKind::Text});
        }
        auto codeFont = [&] {
            QFont cf = font_;
            cf.setFamily(QFontDatabase::systemFont(QFontDatabase::FixedFont).family());  // "monospace" means nothing on Windows
            cf.setStyleHint(QFont::Monospace);
            cf.setPointSizeF(font_.pointSizeF() * 0.92);
            return cf;
        };
        // A displayed formula has a centred line to itself, as TeX and Logseq set it.
        auto afterDisplay = [](const QTextCursor &c) { return c.blockFormat().alignment() == Qt::AlignHCenter; };
        // One span, with the row's inline styling, at the cursor.
        auto insertStyled = [&](QTextCursor &c, const leyline::Span &s, bool bold) {
            QTextCharFormat f = body;
            if (bold) f.setFontWeight(QFont::Bold);
            if (s.style & 1) f.setFontWeight(QFont::Bold);
            if (s.style & 2) f.setFontItalic(true);
            if (s.style & 4) f.setFontStrikeOut(true);
            if (s.style & 8) {
                f.setBackground(theme_.mark);
                f.setForeground(theme_.markText);
            }
            QString text = qs(s.text), target = qs(s.target);
            switch (s.kind) {
            case SpanKind::Text: c.insertText(text, f); break;
            case SpanKind::Break: c.insertBlock(QTextBlockFormat()); break;
            case SpanKind::PageRef:
                f.setForeground(theme_.link);
                f.setAnchor(true);
                f.setAnchorHref("page:" + target);
                c.insertText(text, f);
                break;
            case SpanKind::Tag:
                f.setForeground(theme_.tag);
                f.setAnchor(true);
                f.setAnchorHref("page:" + target);
                c.insertText("#" + text, f);
                break;
            case SpanKind::BlockRef: {
                QString preview = blockPreview ? blockPreview(target) : QStringLiteral("…");
                f.setBackground(theme_.refBg);
                f.setAnchor(true);
                f.setAnchorHref("block:" + target);
                c.insertText(preview, f);
                break;
            }
            case SpanKind::Link:
                f.setForeground(theme_.link);
                f.setFontUnderline(true);
                f.setAnchor(true);
                f.setAnchorHref(target);
                c.insertText(text, f);
                break;
            case SpanKind::Image:
                if (!insertImage(c, doc, target, width)) {
                    f.setForeground(theme_.muted);
                    QUrl url(target);
                    if (url.scheme() == "http" || url.scheme() == "https") {
                        f.setAnchor(true);
                        f.setAnchorHref(target);
                        f.setFontUnderline(true);
                    }
                    c.insertText("▣ " + (text.isEmpty() ? target : text), f);
                }
                break;
            case SpanKind::Code:
            case SpanKind::CodeBlock:
                f.setFont(codeFont());
                f.setBackground(theme_.code);
                if (s.kind == SpanKind::Code)
                    f.setProperty(codeCopyProperty, text);
                c.insertText(text, f);
                break;
            case SpanKind::Math:
            case SpanKind::MathBlock:
                if (typesets(s)) {
                    texmath::insert(c, text, s.kind == SpanKind::MathBlock, f);
                } else {
                    // The source as written, so a click lands in it to correct it.
                    f.setFont(codeFont());
                    f.setForeground(theme_.warn);
                    f.setProperty(mathProblemProperty, texmath::problem(text, s.kind == SpanKind::MathBlock));
                    c.insertText(text, f);
                }
                break;
            }
        };
        // ...and where it landed, for mapping a click back to the source. A
        // displayed formula first takes its line; what follows one starts the
        // next line, without the space that parted them in the source.
        auto insertOne = [&](QTextCursor &c, const leyline::Span &given, bool bold) {
            const leyline::Span *s = &given;
            leyline::Span trimmed;
            if (s->kind == SpanKind::MathBlock && typesets(*s)) {
                QTextBlockFormat centred;
                centred.setAlignment(Qt::AlignHCenter);
                if (c.block().text().trimmed().isEmpty()) c.setBlockFormat(centred);
                else c.insertBlock(centred);
            } else if (afterDisplay(c)) {
                if (s->kind == SpanKind::Text) {
                    const QString text = qs(s->text);
                    int lead = 0;
                    while (lead < text.size() && text[lead].isSpace()) ++lead;
                    trimmed = given;
                    trimmed.inner = std::min(given.end, given.inner + uint32_t(lead));
                    trimmed.start = trimmed.inner;
                    trimmed.text = rust::String(text.mid(lead).toUtf8().constData());
                    s = &trimmed;
                }
                if (s->kind != SpanKind::Text || !s->text.empty()) c.insertBlock(QTextBlockFormat());
            }
            const int from = c.position();
            insertStyled(c, *s, bold);
            r.segments.push_back({from, c.position(), int(s->start), int(s->inner), int(s->end), s->kind});
        };
        insertLines(c, m.spans, insertOne);
        r.bodyDocEnd = c.position();
        if (afterDisplay(c) && (r.folded || !m.properties.empty())) c.insertBlock(QTextBlockFormat());
        if (r.folded) {
            QTextCharFormat f = base;
            f.setFont(smallFont);
            f.setForeground(theme_.muted);
            c.insertText(QString("  %1 hidden").arg(r.hidden), f);
        }
        QStringList props;
        for (const auto &p : m.properties) {
            QString key = qs(p.key);
            if (!showAttributes_ && (key == "id" || key == "collapsed")) continue;
            props << key + ": " + qs(p.value);
        }
        if (!props.isEmpty()) {
            if (!m.spans.empty() && !c.atBlockStart()) c.insertBlock(QTextBlockFormat());
            QTextCharFormat f = base;
            f.setFont(smallFont);
            f.setForeground(theme_.muted);
            c.insertText(props.join("  ·  "), f);
        }
        break;
    }
    }
    doc.setTextWidth(width);
    if (!emphasis_.isEmpty()) {
        int occurrence = 0;
        for (const auto &[start, length] : foldedHits(doc, emphasis_)) {
            QTextCursor hit(&doc);
            hit.setPosition(start);
            hit.setPosition(start + length, QTextCursor::KeepAnchor);
            QTextCharFormat fmt;
            const bool active = findCurrent_.row >= 0 && findCurrent_.row < int(rows_.size()) &&
                                &r == &rows_[findCurrent_.row] && occurrence == findCurrent_.occurrence;
            fmt.setBackground(active ? theme_.link : theme_.mark);
            fmt.setForeground(active ? theme_.surface : theme_.markText);
            hit.mergeCharFormat(fmt);
            ++occurrence;
        }
    }
}

void OutlineView::measure(int index, const Geometry &g) {
    Row &r = rows_[index];
    if (r.kind == RowKind::Gap) {
        r.height = 14;
        return;
    }
    int width = textWidth(r, g);
    if (!r.doc) buildDocument(r, width);
    else if (int(r.doc->textWidth()) != width) r.doc->setTextWidth(width);
    int h = (editor_ && r.id==editorId_ ? editorHeight_ : int(std::ceil(r.doc->size().height()))) + 2 * padding(r);
    if (h != r.height) {
        r.height = h;
        offsetsDirty_ = true;
    }
}

void OutlineView::ensureOffsets() {
    if (!offsetsDirty_) return;
    Geometry g = geometry();
    offsets_.assign(rows_.size() + 1, 0);
    int y = margin_;
    for (size_t i = 0; i < rows_.size(); ++i) {
        offsets_[i] = y;
        const Row &r = rows_[i];
        y += (editor_ && r.id==editorId_ ? editorHeight_+2*padding(r) : (r.height >= 0 ? r.height : estimate(r, textWidth(r, g))))
             + advancedExtra(int(i));
    }
    offsets_[rows_.size()] = y + margin_;
    total_ = y + margin_;
    offsetsDirty_ = false;
}

void OutlineView::updateScrollRange() {
    int vh = viewport()->height();
    verticalScrollBar()->setRange(0, std::max(0, total_ - vh));
    verticalScrollBar()->setPageStep(vh);
    verticalScrollBar()->setSingleStep(QFontMetrics(font_).lineSpacing() * 3);
}

int OutlineView::rowAt(int contentY) const {
    if (rows_.empty()) return -1;
    auto it = std::upper_bound(offsets_.begin(), offsets_.end() - 1, contentY);
    int i = int(it - offsets_.begin()) - 1;
    if (i < 0 || i >= int(rows_.size())) return -1;
    return contentY < offsets_[i + 1] ? i : -1;
}

void OutlineView::paintEvent(QPaintEvent *) {
    ensureOffsets();
    Geometry g = geometry();
    int top = verticalScrollBar()->value();
    int bottom = top + viewport()->height();
    // Measure every row that touches the viewport before drawing, so positions
    // inside the viewport are exact; only the scroll range moves.
    int first = 0;
    // Measuring can shrink the total and clamp the scroll value, which moves the
    // window upward onto unmeasured rows; repeat until the window is stable.
    for (int pass = 0; pass < 4; ++pass) {
        first = std::max(0, rowAt(top));
        for (int i = first; i < int(rows_.size()); ++i) {
            if (offsets_[i] > bottom) break;
            measure(i, g);
            ensureOffsets();
        }
        updateScrollRange();
        int newTop = verticalScrollBar()->value();
        if (newTop == top) break;
        top = newTop;
        bottom = top + viewport()->height();
    }
    first = std::max(0, rowAt(top));

    QPainter p(viewport());
    p.setRenderHint(QPainter::Antialiasing);
    QAbstractTextDocumentLayout::PaintContext ctx;
    ctx.palette.setColor(QPalette::Text, theme_.text);
    int last = first;
    int selLo = -1, selHi = -1;
    if (hasSelection()) {
        const Run run = selectionRun();  // the run and the subtrees that ride along
        selLo = run.first;
        selHi = run.through;
    }
    for (int i = first; i < int(rows_.size()); ++i) {
        if (offsets_[i] > bottom) break;
        last = i;
        Row &r = rows_[i];
        int y = offsets_[i] - top;
        int h = r.height;
        if (r.kind == RowKind::Gap) continue;
        if (!r.doc) measure(i, g);  // belt and braces: never draw an unbuilt row
        if (!r.embed.isEmpty() && (i == first || rows_[i - 1].embed != r.embed)) {
            // The card behind an embedded block or page: from this run's first row
            // (which may start above the viewport) to its last, one indent in from
            // the embedding block's bullet.
            int start = i, end = i;
            while (start > 0 && rows_[start - 1].embed == r.embed) --start;
            while (end + 1 < int(rows_.size()) && rows_[end + 1].embed == r.embed) ++end;
            const int cardTop = offsets_[start] - top - 3;
            const int cardBottom = offsets_[end + 1] - top + 3;
            const int left = g.left + rows_[start].depth * indent_ - 4;
            p.setPen(QPen(theme_.rule, 1));
            p.setBrush(theme_.embed);
            p.drawRoundedRect(QRect(left, cardTop, g.left + g.column - left + 8, cardBottom - cardTop), corner(6), corner(6));
        }
        if (r.highlight || i == findCurrent_.row ||
            (i >= selLo && i <= selHi && r.kind == RowKind::Block && r.embed.isEmpty())) {
            p.setPen(Qt::NoPen);
            p.setBrush(theme_.highlight);
            p.drawRoundedRect(QRect(g.left - 6, y, g.column + 12, h), corner(4), corner(4));
        } else if (editor_ && r.id == editorId_) {
            // From this block's bullet to the column edge, in the editor's own tint.
            const int left = g.left + r.depth * indent_;
            p.setPen(Qt::NoPen);
            p.setBrush(theme_.edit);
            p.drawRoundedRect(QRect(left - 2, y, g.left + g.column - left + 8, h), corner(4), corner(4));
        }
        if (r.kind == RowKind::Block) {
            int cx = g.left + r.depth * indent_ + bulletCol_ / 2;
            p.setPen(QPen(theme_.rule, 1));
            for (int d = 0; d < r.depth; ++d) {
                int gx = g.left + d * indent_ + bulletCol_ / 2;
                p.drawLine(gx, y, gx, y + h);
            }
            double firstLine = QFontMetrics(r.doc->defaultFont()).lineSpacing();
            if (auto layout = r.doc->firstBlock().layout(); layout && layout->lineCount() > 0)
                firstLine = layout->lineAt(0).height();
            double cy = y + padding(r) + firstLine / 2.0;
            if (r.folded) {
                p.setPen(QPen(theme_.bullet, 1.5));
                p.setBrush(Qt::NoBrush);
                p.drawEllipse(QPointF(cx, cy), 4.5, 4.5);
                p.setPen(Qt::NoPen);
                p.setBrush(theme_.bullet);
                p.drawEllipse(QPointF(cx, cy), 2.0, 2.0);
            } else if (theme_.glossy) {
                // An orb lit from the upper left, big enough for the light to show.
                QRadialGradient orb(QPointF(cx - 1.2, cy - 1.4), 5.2);
                orb.setColorAt(0, Qt::white);
                orb.setColorAt(0.35, theme_.bullet.lighter(125));
                orb.setColorAt(1, theme_.bullet.darker(150));
                p.setPen(QPen(theme_.bullet.darker(140), 0.6));
                p.setBrush(orb);
                p.drawEllipse(QPointF(cx, cy), 3.8, 3.8);
            } else {
                p.setPen(Qt::NoPen);
                p.setBrush(theme_.bullet);
                p.drawEllipse(QPointF(cx, cy), 2.6, 2.6);
            }
        }
        // The editor replaces the row it edits. Its reading document is taller than
        // the editor for a heading, an image or a table, and painted here it showed
        // through below the editor and over the rows that had moved up (2026-10-20).
        if (!(editor_ && r.id == editorId_)) {
            p.save();
            p.translate(textX(r, g), y + padding(r));
            ctx.clip = QRectF(0, top - offsets_[i] - padding(r), textWidth(r, g), viewport()->height() + h);
            r.doc->documentLayout()->draw(&p, ctx);
            p.restore();
            if (r.kind == RowKind::Title) {
                paintChips(p, r, textX(r, g), y + padding(r));
                if (!r.warning.isEmpty()) paintHazard(p, r, std::max(2, g.left - hazardWidth()), y + padding(r));  // in the margin, the title stays put
                if (isAdvancedTitle(i)) paintAdvancedControl(p, r, y);
            }
        }
    }
    // Keep documents near the viewport; drop the rest, keeping their heights.
    for (int i = 0; i < int(rows_.size()); ++i)
        if ((i < first - 60 || i > last + 60) && rows_[i].doc) rows_[i].doc.reset();
    if (!rows_.empty() && last >= int(rows_.size()) - 3) emit nearEnd();
    positionEditor();
    positionAdvanced();
    // The control is painted only when the title row is on screen; if it scrolled
    // off, drop its hit rect so a click where it used to be does nothing.
    if (first > 0 || !isAdvancedTitle(0)) advancedControlRect_ = QRect();
    emit painted();
}

void OutlineView::resizeEvent(QResizeEvent *e) {
    QAbstractScrollArea::resizeEvent(e);
    int top = verticalScrollBar()->value();
    int first = std::max(0, rowAt(top));
    int within = first >= 0 && !offsets_.empty() ? top - offsets_[first] : 0;
    for (auto &r : rows_) r.height = -1;
    measureAdvancedPanel();  // the column width changed with the viewport
    offsetsDirty_ = true;
    ensureOffsets();
    updateScrollRange();
    if (!rows_.empty()) jumpTo(offsets_[first] + within);
    viewport()->update();
}

void OutlineView::scrollContentsBy(int, int) {
    positionEditor();
    positionAdvanced();
    viewport()->update();
}

QString OutlineView::anchorAt(const QPoint &pos, int *rowIndex, bool *onBullet) const {
    *rowIndex = -1;
    *onBullet = false;
    if (offsetsDirty_) return {};
    int top = verticalScrollBar()->value();
    int i = rowAt(pos.y() + top);
    if (i < 0) return {};
    const Row &r = rows_[i];
    *rowIndex = i;
    Geometry g = geometry();
    if (r.kind == RowKind::Block) {
        int cx = g.left + r.depth * indent_ + bulletCol_ / 2;
        if (std::abs(pos.x() - cx) <= 9) {
            *onBullet = true;
            return {};
        }
    }
    if (!r.doc) return {};
    QPointF local(pos.x() - textX(r, g), pos.y() + top - offsets_[i] - padding(r));
    return r.doc->documentLayout()->anchorAt(local);
}

QString OutlineView::imagePathAt(const QPoint &pos) const {
    if (offsetsDirty_ || (assetsRoot_.isEmpty() && remoteImages_.root().isEmpty())) return {};
    int top = verticalScrollBar()->value();
    int i = rowAt(pos.y() + top);
    if (i < 0) return {};
    const Row &r = rows_[i];
    if (!r.doc) return {};
    Geometry g = geometry();
    QPointF local(pos.x() - textX(r, g), pos.y() + top - offsets_[i] - padding(r));
    QUrl url(r.doc->documentLayout()->imageAt(local));
    if (!url.isLocalFile()) return {};
    QString path = QFileInfo(url.toLocalFile()).canonicalFilePath();
    QString parent = QFileInfo(path).canonicalPath();
    return parent == assetsRoot_ || parent == remoteImages_.root() ? path : QString{};
}

QTextFormat OutlineView::formatAt(const QPoint &pos) const {
    if (offsetsDirty_)
        return {};
    const int top = verticalScrollBar()->value();
    const int i = rowAt(pos.y() + top);
    if (i < 0 || !rows_[i].doc)
        return {};
    const Row &row = rows_[i];
    const auto g = geometry();
    const QPointF local(pos.x() - textX(row, g), pos.y() + top - offsets_[i] - padding(row));
    return row.doc->documentLayout()->formatAt(local);
}

QVariant OutlineView::codeAt(const QPoint &pos) const {
    return formatAt(pos).property(codeCopyProperty);
}

QString OutlineView::mathProblemAt(const QPoint &pos) const {
    return formatAt(pos).stringProperty(mathProblemProperty);
}

// The alias chips beside a page title (mockup C, 2026-10-27): the dashed one opens the
// Add Alias field; an alias chip is not a link (it would only lead back here), its
// menu removes it. Fresh rows after a repaint carry the rects.
void OutlineView::paintChips(QPainter &p, Row &r, int x, int y) {
    r.chips.clear();
    if (r.aliases.isEmpty() && !r.aliasAdd) return;
    const QTextLayout *layout = r.doc->lastBlock().layout();
    if (!layout || layout->lineCount() == 0) return;
    const QTextLine line = layout->lineAt(layout->lineCount() - 1);
    const QRectF last = r.doc->documentLayout()->blockBoundingRect(r.doc->lastBlock());
    QFont chipFont = font_;
    chipFont.setPointSizeF(font_.pointSizeF() * 0.85);
    const QFontMetrics fm(chipFont);
    const int h = fm.height() + 6;
    int cx = x + int(last.left() + line.naturalTextWidth()) + 14;
    const int cy = y + int(last.top() + line.y() + line.height() / 2);
    p.save();
    p.setFont(chipFont);
    p.setRenderHint(QPainter::Antialiasing);
    auto chip = [&](const QString &text, bool add) {
        const QRect rect(cx, cy - h / 2, fm.horizontalAdvance(text) + 18, h);
        if (add) {
            QPen pen(theme_.muted, 1);
            pen.setStyle(Qt::DashLine);
            p.setPen(pen);
            p.setBrush(Qt::NoBrush);
        } else {
            p.setPen(QPen(theme_.accent, 1));
            p.setBrush(theme_.refBg);
        }
        p.drawRoundedRect(QRectF(rect).adjusted(0.5, 0.5, -0.5, -0.5), corner(h / 2.0), corner(h / 2.0));
        p.setPen(add ? theme_.muted : theme_.link);
        p.drawText(rect, Qt::AlignCenter, text);
        r.chips.push_back({rect, text, add});
        cx += rect.width() + 6;
    };
    for (const QString &alias : r.aliases) chip(alias, false);
    if (r.aliasAdd) chip(r.aliases.isEmpty() ? QStringLiteral("Add Alias +") : QStringLiteral("+"), true);
    p.restore();
}

const Chip *OutlineView::chipAt(const QPoint &pos, int *rowIndex) const {
    int i;
    bool bullet;
    anchorAt(pos, &i, &bullet);
    if (i < 0 || rows_[i].kind != RowKind::Title) return nullptr;
    for (const Chip &c : rows_[i].chips)
        if (c.rect.contains(pos)) {
            if (rowIndex) *rowIndex = i;
            return &c;
        }
    return nullptr;
}

void OutlineView::mousePressEvent(QMouseEvent *e) {
    if (e->button() != Qt::LeftButton && e->button() != Qt::MiddleButton) return;
    if (e->button() == Qt::LeftButton && advancedControlRect_.isValid() && advancedControlRect_.contains(e->pos())) {
        advancedOpen_ = !advancedOpen_;
        measureAdvancedPanel();
        offsetsDirty_ = true;
        ensureOffsets();
        updateScrollRange();
        viewport()->update();
        e->accept();
        return;
    }
    if (e->button() == Qt::LeftButton) {
        int i;
        if (const Chip *c = chipAt(e->pos(), &i)) {
            if (c->add) emit aliasAddRequested(rows_[i].page, c->rect);
            e->accept();
            return;
        }
    }
    if (e->button() == Qt::MiddleButton) {
        int row;
        bool bullet;
        const QString href = anchorAt(e->pos(), &row, &bullet);
        if (!bullet && !href.isEmpty() && !href.startsWith(taskHref)) emit linkNewTabRequested(href);
        e->accept();
        return;
    }
    if (e->modifiers() & Qt::ShiftModifier) {
        // Shift+click: extend the selection to this row, starting from the
        // block being edited when there is no selection yet.
        int i;
        bool bullet;
        anchorAt(e->pos(), &i, &bullet);
        if (i >= 0 && rows_[i].kind == RowKind::Block && rows_[i].embed.isEmpty()) {
            if (!hasSelection())
                selectionAnchor_ = rowOf(editorId_) >= 0 ? editorId_ : rows_[i].id;
            selectionExtent_ = rows_[i].id;
            viewport()->update();
            emit selectionChanged();
            e->accept();
            return;
        }
    }
    if (hasSelection()) clearSelection();
    pressId_.clear();
    dragging_ = false;
    const QVariant code = codeAt(e->pos());
    if (code.isValid()) {
        // Asked 2026-10-21: the primary selection too, so a middle click pastes
        // the code into a terminal.
        QGuiApplication::clipboard()->setText(code.toString());
        if (QGuiApplication::clipboard()->supportsSelection())
            QGuiApplication::clipboard()->setText(code.toString(), QClipboard::Selection);
        QToolTip::showText(e->globalPosition().toPoint(), "Copied", viewport(), QRect(), 1200);
        e->accept();
        return;
    }
    QString image = imagePathAt(e->pos());
    if (!image.isEmpty()) {
        emit linkActivated(QUrl::fromLocalFile(image).toString());
        return;
    }
    int i;
    bool bullet;
    QString href = anchorAt(e->pos(), &i, &bullet);
    if (bullet) {
        emit foldToggled(rows_[i].foldKey, rows_[i].foldDefault, rows_[i].sourceFold);
        return;
    }
    if (href.startsWith(taskHref) && i >= 0 && rows_[i].markup) {
        // DONE and a cancelled task (both drawn checked) go back to TODO; any other
        // state is finished. The receiver may rebuild rows: pass copies.
        const QString task = qs(rows_[i].markup->task);
        const bool checked = task == "DONE" || task.startsWith("CANCEL");
        emit taskChangeRequested(QString(rows_[i].id), checked ? QStringLiteral("TODO") : QStringLiteral("DONE"));
        return;
    }
    // A click out in the page margin, well clear of the text column, lets go of the text
    // (asked 2026-11-15): the editor closes and nothing is selected, whatever row is level
    // with it. Inside that band a click beside a short line still lands at its end.
    const auto g = geometry();
    const int far = 2 * fontMetrics().height();
    const bool margin = e->pos().x() < g.left - far || e->pos().x() > g.left + g.column + far;
    if (!href.isEmpty()) emit linkActivated(href);
    else if (editingEnabled_ && i >= 0 && !margin &&
             (rows_[i].kind == RowKind::Block || rows_[i].kind == RowKind::PreBlock)) {
        // The pre-block (bare first line) is editable since 0.7.68: its row carries a
        // pre-block: sentinel id and the editor opens on the page's preamble region.
        if (rows_[i].embed.isEmpty()) pressId_ = rows_[i].id;
        emit editRequested(rows_[i].id, sourceCaret(i, e->pos()));
    }
    else if (editingEnabled_)
        emit outsideClicked();
}

void OutlineView::mouseDoubleClickEvent(QMouseEvent *e) {
    // A fold is cheap now (2026-11-30), so a quick second click on a bullet lands
    // inside Qt's double-click interval and arrives here as a MouseButtonDblClick
    // rather than a second press — which would silently drop the toggle. Treat a
    // double-click on a bullet as another fold, so two clicks are two toggles. Any
    // other target already acted on the first press; leave it to the base class.
    if (e->button() == Qt::LeftButton) {
        int i;
        bool bullet;
        anchorAt(e->pos(), &i, &bullet);
        if (bullet) {
            emit foldToggled(rows_[i].foldKey, rows_[i].foldDefault, rows_[i].sourceFold);
            e->accept();
            return;
        }
    }
    QAbstractScrollArea::mouseDoubleClickEvent(e);
}

int OutlineView::sourceCaret(int i, const QPoint &pos) {
    if (i < 0 || i >= int(rows_.size()) || offsetsDirty_) return -1;
    const auto g = geometry();
    // A click can follow a refresh before the next paint rebuilt the document.
    if (!rows_[i].doc) measure(i, g);
    const Row &row = rows_[i];
    if (!row.doc) return -1;
    // A click in the row's padding belongs to the nearest line; a fuzzy hit
    // above or below the document would otherwise answer its first or last
    // position whatever the x.
    const qreal y = std::clamp<qreal>(pos.y() + verticalScrollBar()->value() - offsets_[i] - padding(row),
                                      0, std::max<qreal>(0, row.doc->size().height() - 1));
    const QPointF local(pos.x() - textX(row, g), y);
    return sourceCaret(i, row.doc->documentLayout()->hitTest(local, Qt::FuzzyHit));
}

// Within a span, the k-th rendered character sits at inner + k; a tag's leading
// '#' is drawn by the renderer, so its name starts one rendered character later.
// At the seam between two pieces the caret goes after the earlier piece's source:
// past a reference's closing brackets, but before the `==` that opens a highlight,
// so Backspace there deletes the space and not the marker. Past the body it goes
// to the body's end, before any property lines.
int OutlineView::sourceCaret(int i, int pos) const {
    if (i < 0 || i >= int(rows_.size()) || !rows_[i].doc || !rows_[i].markup) return -1;
    const Row &row = rows_[i];
    if (pos < 0) return -1;
    if (pos >= row.bodyDocEnd) return int(row.markup->body_end);
    for (const auto &s : row.segments) {
        if (pos == s.docEnd) return s.end;
        if (pos >= s.docStart && pos < s.docEnd) {
            int k = pos - s.docStart;
            if (k == 0) return s.start;
            if (s.kind == SpanKind::Tag) --k;
            return std::min(s.inner + k, s.end);
        }
    }
    return int(row.markup->body_end);
}

void OutlineView::mouseMoveEvent(QMouseEvent *e) {
    if (!pressId_.isEmpty() && (e->buttons() & Qt::LeftButton)) {
        extendDragTo(e->pos());
        return;
    }
    if (dragging_) dragging_ = false;  // released outside the viewport
    int i;
    bool bullet;
    QString href = anchorAt(e->pos(), &i, &bullet);
    const bool code = codeAt(e->pos()).isValid();
    viewport()->setToolTip(code ? "Click to copy" : mathProblemAt(e->pos()));
    bool clickable = code || bullet || !href.isEmpty() || !imagePathAt(e->pos()).isEmpty();
    viewport()->setCursor(clickable ? Qt::PointingHandCursor : (editingEnabled_ && i>=0 && rows_[i].kind==RowKind::Block ? Qt::IBeamCursor : Qt::ArrowCursor));
}

void OutlineView::mouseReleaseEvent(QMouseEvent *e) {
    if (e->button() == Qt::LeftButton) {
        pressId_.clear();
        dragging_ = false;
    }
    QAbstractScrollArea::mouseReleaseEvent(e);
}

void OutlineView::beginDragSelection(const QString &id, const QPoint &viewportPos) {
    pressId_ = id;
    dragging_ = true;
    extendDragTo(viewportPos);
}

// The row under `pos`, or the nearest direct block row when the pointer is
// above or below the page, becomes the selection's extent; the pressed block
// is its anchor. The first move onto another block closes the editor the
// press opened (dragSelectionStarted) before the run is selected.
void OutlineView::extendDragTo(const QPoint &pos) {
    int i;
    bool bullet;
    anchorAt(pos, &i, &bullet);
    auto direct = [this](int k) {
        return k >= 0 && k < int(rows_.size()) && rows_[k].kind == RowKind::Block && rows_[k].embed.isEmpty();
    };
    if (!direct(i)) {
        if (pos.y() < 0) {
            for (i = 0; i < int(rows_.size()) && !direct(i); ++i) {}
        } else if (pos.y() >= viewport()->height()) {
            for (i = int(rows_.size()) - 1; i >= 0 && !direct(i); --i) {}
        }
        if (!direct(i)) return;
    }
    const QString target = rows_[i].id;
    if (!dragging_) {
        if (target == pressId_) return;
        dragging_ = true;
        emit dragSelectionStarted();  // may re-render: rows_ is stale past here
    }
    if (rowOf(pressId_) < 0 || rowOf(target) < 0) return;
    if (selectionAnchor_ == pressId_ && selectionExtent_ == target) return;
    selectionAnchor_ = pressId_;
    selectionExtent_ = target;
    viewport()->update();
    emit selectionChanged();
}

void OutlineView::contextMenuEvent(QContextMenuEvent *e) {
    // A task's box has its own menu; anywhere else falls through to the image menu.
    int i;
    bool bullet;
    if (const Chip *c = chipAt(e->pos(), &i); c && !c->add) {
        const QString page = rows_[i].page, alias = c->text;  // copies: exec() may rebuild rows_
        QMenu menu(this);
        menu.setObjectName("aliasMenu");
        QAction *remove = menu.addAction(QString("Remove alias “%1”").arg(alias));
        remove->setObjectName("aliasRemove");
        if (menu.exec(e->globalPos()) == remove) emit aliasRemoveRequested(page, alias);
        e->accept();
        return;
    }
    if (const QString href = anchorAt(e->pos(), &i, &bullet); href.startsWith(taskHref) && i >= 0 && rows_[i].markup) {
        const QString id = rows_[i].id, current = qs(rows_[i].markup->task);
        QMenu menu(this);
        menu.setObjectName("taskMenu");
        for (const char *state : {"TODO", "DOING", "DONE", "LATER", "NOW", "WAITING", "CANCELED"}) {
            QAction *action = menu.addAction(QString::fromLatin1(state));
            action->setObjectName(QString::fromLatin1(state));
            action->setCheckable(true);
            action->setChecked(current == state || (current == "CANCELLED" && qstrcmp(state, "CANCELED") == 0));
        }
        // exec() runs a nested loop in which a poll can rebuild rows_: only copies are used after it.
        // The checked entry is the current state (CANCELLED shows as CANCELED): no edit.
        const QAction *chosen = menu.exec(e->globalPos());
        const QString state = chosen ? chosen->objectName() : QString();
        if (!state.isEmpty() && state != current && !(state == "CANCELED" && current == "CANCELLED"))
            emit taskChangeRequested(id, state);
        e->accept();
        return;
    }
    QString tex;
    bool display = false;
    if (texmath::formulaOf(formatAt(e->pos()), &tex, &display)) {
        // A formula: its TeX, or a picture of it, for somewhere else.
        QMenu menu(this);
        menu.setObjectName("formulaMenu");
        QAction *copyTex = menu.addAction("Copy TeX");
        QAction *copyPicture = menu.addAction("Copy as image");
        const QAction *chosen = menu.exec(e->globalPos());
        if (chosen == copyTex) QGuiApplication::clipboard()->setText(tex);
        else if (chosen == copyPicture) QGuiApplication::clipboard()->setImage(texmath::image(tex, display, font_));
        e->accept();
        return;
    }
    QString path = imagePathAt(e->pos());
    if (path.isEmpty()) {
        // A block's own menu: a reference or an embed of it for the clipboard. The id is
        // settled (and written) only when chosen, never on the right-click itself.
        if (i < 0 || i >= int(rows_.size()) || rows_[i].kind != RowKind::Block || rows_[i].id.isEmpty()) return;
        const QString id = rows_[i].id;  // a copy: exec() may rebuild rows_
        QMenu menu(this);
        menu.setObjectName("blockMenu");
        QAction *reference = menu.addAction("Copy block reference");
        reference->setObjectName("copyReference");
        QAction *embed = menu.addAction("Copy block embed");
        embed->setObjectName("copyEmbed");
        const QAction *chosen = menu.exec(e->globalPos());
        if (chosen == reference) emit blockReferenceRequested(id, false);
        else if (chosen == embed) emit blockReferenceRequested(id, true);
        e->accept();
        return;
    }
    QMenu menu(this);
    QAction *open = menu.addAction("Open image");
    QAction *folder = menu.addAction("Open containing folder");
    menu.addSeparator();
    QAction *copyImage = menu.addAction("Copy image");
    QAction *copyPath = menu.addAction("Copy file path");
    QAction *copyLink = menu.addAction("Copy Logseq link");
    QAction *chosen = menu.exec(e->globalPos());
    if (chosen == open) emit linkActivated(QUrl::fromLocalFile(path).toString());
    else if (chosen == folder)
        emit linkActivated(QUrl::fromLocalFile(QFileInfo(path).absolutePath()).toString());
    else if (chosen == copyImage) {
        QImageReader reader(path);
        reader.setAutoTransform(true);
        QImage image = reader.read();
        if (!image.isNull()) QGuiApplication::clipboard()->setImage(image);
    }
    else if (chosen == copyPath) QGuiApplication::clipboard()->setText(path);
    else if (chosen == copyLink)
        QGuiApplication::clipboard()->setText("![image](" + imageSources_.value(path) + ")");
}

void OutlineView::keyPressEvent(QKeyEvent *e) {
    QWidget *focus = QApplication::focusWidget();
    if ((focus == this || focus == viewport()) &&
        (e->matches(QKeySequence::Undo) || isRedoKey(e))) {
        emit undoRequested(isRedoKey(e));
        e->accept();
        return;
    }
    if (hasSelection()) {
        const auto mods = e->modifiers() & ~Qt::KeypadModifier;
        if (e->matches(QKeySequence::Copy)) {
            emit copySelectionRequested();
            e->accept();
            return;
        }
        if (e->matches(QKeySequence::Cut)) {
            emit cutSelectionRequested();
            e->accept();
            return;
        }
        if (e->matches(QKeySequence::Paste)) {
            emit pasteSelectionRequested();
            e->accept();
            return;
        }
        if (e->matches(QKeySequence::Delete) || (e->key() == Qt::Key_Backspace && mods == Qt::NoModifier)) {
            emit deleteSelectionRequested();
            e->accept();
            return;
        }
        switch (e->key()) {
        case Qt::Key_Escape:
            clearSelection();
            e->accept();
            return;
        case Qt::Key_Up:
        case Qt::Key_Down:
            if (mods == Qt::NoModifier || mods == Qt::ShiftModifier) {
                const bool down = e->key() == Qt::Key_Down;
                // A page that cannot be edited has no text to step into: the selection moves.
                if (mods == Qt::NoModifier && editingEnabled_) stepOutOfSelection(down);
                else extendSelection(down, mods == Qt::ShiftModifier);
                e->accept();
                return;
            }
            break;
        case Qt::Key_Tab:
        case Qt::Key_Backtab:
            emit indentSelectionRequested(e->key() == Qt::Key_Backtab || mods == Qt::ShiftModifier);
            e->accept();
            return;
        default: break;
        }
    }
    auto *bar = verticalScrollBar();
    switch (e->key()) {
    case Qt::Key_Backspace: {
        // This is the read-only surface's fallback, never a window shortcut.
        // An editor child must own Backspace even if it ignores a boundary key.
        QWidget *focus = QApplication::focusWidget();
        const auto modifiers = e->modifiers();
        if ((modifiers == Qt::NoModifier || modifiers == Qt::ShiftModifier) &&
            (focus == this || focus == viewport())) {
            if (modifiers == Qt::ShiftModifier) emit forwardRequested();
            else emit backRequested();
            e->accept();
        } else QAbstractScrollArea::keyPressEvent(e);
        break;
    }
    case Qt::Key_PageDown: glideBy(bar->pageStep()); break;
    case Qt::Key_PageUp: glideBy(-bar->pageStep()); break;
    case Qt::Key_Home: glideTo(0); break;
    case Qt::Key_End: glideTo(bar->maximum()); break;
    case Qt::Key_Down: glideBy(bar->singleStep()); break;
    case Qt::Key_Up: glideBy(-bar->singleStep()); break;
    default: QAbstractScrollArea::keyPressEvent(e);
    }
}

void OutlineView::scrollToRowWithId(const QString &id) {
    ensureOffsets();
    for (size_t i = 0; i < rows_.size(); ++i)
        if (rows_[i].kind == RowKind::Block && rows_[i].id == id) {
            jumpTo(std::max(0, offsets_[i] - viewport()->height() / 3));
            return;
        }
}

void OutlineView::revealRect(const QRect &rect) {
    int delta = 0;
    if (rect.top() < 0)
        delta = rect.top();
    else if (rect.bottom() >= viewport()->height())
        delta = rect.bottom() - viewport()->height() + 1;
    if (delta)
        jumpTo(verticalScrollBar()->value() + delta);
}

void OutlineView::scrollToFindMatch(const FindMatch &match, const QString &text) {
    if (match.row < 0 || match.row >= int(rows_.size())) return;
    ensureOffsets();
    Geometry g = geometry();
    measure(match.row, g);
    ensureOffsets();
    updateScrollRange();
    Row &r = rows_[match.row];
    int target = offsets_[match.row] + padding(r);
    if (r.doc && !text.isEmpty()) {
        const auto hits = foldedHits(*r.doc, text);
        QTextCursor cursor(r.doc.get());
        if (match.occurrence < hits.size()) {
            cursor.setPosition(hits[match.occurrence].first);
            cursor.setPosition(hits[match.occurrence].first + hits[match.occurrence].second, QTextCursor::KeepAnchor);
        } else {
            cursor = QTextCursor();
        }
        if (!cursor.isNull()) {
            QTextBlock block = cursor.block();
            if (auto *layout = block.layout()) {
                QTextLine line = layout->lineForTextPosition(cursor.selectionStart() - block.position());
                if (line.isValid())
                    target += int(r.doc->documentLayout()->blockBoundingRect(block).top() + line.y());
            }
        }
    }
    jumpTo(std::max(0, target - viewport()->height() / 3));
    viewport()->update();
}

void OutlineView::scrollToJournal(const QString &page) {
    ensureOffsets();
    const QString target = "open:" + page;
    for (size_t i = 0; i < rows_.size(); ++i)
        if (rows_[i].kind == RowKind::Title && rows_[i].target == target) {
            jumpTo(std::max(0, offsets_[i] - viewport()->height() / 4));
            return;
        }
}

int OutlineView::scrollValue() const {
    return scrolling() ? scrollTarget_ : verticalScrollBar()->value();
}
void OutlineView::setScrollValue(int value) { jumpTo(value); }
bool OutlineView::scrolling() const { return glideTimer_.isActive(); }

void OutlineView::jumpTo(int value) {
    glideTimer_.stop();
    verticalScrollBar()->setValue(value);
}

// Reveals and navigation jump: they put the eyes somewhere. Wheel notches and
// paging glide: a short ease-out, longer for a longer way, never more than a
// quarter second, so a distant End still arrives before the hand leaves the key.
void OutlineView::glideTo(int target) {
    auto *bar = verticalScrollBar();
    target = std::clamp(target, 0, bar->maximum());
    if (!smooth_) {
        jumpTo(target);
        return;
    }
    const int from = bar->value();
    if (target == from) {
        glideTimer_.stop();
        return;
    }
    scrollTarget_ = target;
    glideFrom_ = from;
    glideDuration_ = std::clamp(120 + std::abs(target - from) / 8, 120, 250);
    glideClock_.start();
    // One sample per refresh of the screen this view is on (165 Hz as readily as
    // 60), between 4 and 16 ms; the position is a function of elapsed time, so a
    // missed sample costs a frame, not a change of speed.
    qreal rate = 60;
    if (auto *s = screen()) rate = s->refreshRate() > 0 ? s->refreshRate() : rate;
    glideTimer_.start(std::clamp(int(std::lround(1000.0 / rate)), 4, 16), Qt::PreciseTimer, this);
}

void OutlineView::glideBy(int delta) { glideTo(scrollValue() + delta); }

void OutlineView::timerEvent(QTimerEvent *e) {
    if (e->timerId() != glideTimer_.timerId()) {
        QAbstractScrollArea::timerEvent(e);
        return;
    }
    const qreal t = std::min(1.0, glideClock_.elapsed() / qreal(glideDuration_));
    const int at = glideFrom_ + int(std::lround((scrollTarget_ - glideFrom_) * glideCurve_.valueForProgress(t)));
    if (t >= 1.0) glideTimer_.stop();  // before setValue: the target is the resting position now
    verticalScrollBar()->setValue(at);
}

// A whole wheel notch glides by what Qt's scroll bar would have moved for it. A
// gesture in progress (phases, touchpads on Wayland and macOS) and anything finer
// than a notch (a touchpad on X11, a high-resolution wheel) already move smoothly
// and are applied as they come, or they would feel like dragging through syrup.
// Pixel deltas are not a signal: on X11 Qt reports one for an ordinary mouse
// whenever libinput's scroll distance is above 1 (it is 15 by default).
void OutlineView::wheelEvent(QWheelEvent *e) {
    auto *bar = verticalScrollBar();
    const int units = e->inverted() ? e->angleDelta().y() : -e->angleDelta().y();
    if (!smooth_ || e->phase() == Qt::ScrollUpdate || e->phase() == Qt::ScrollMomentum ||
        (units != 0 && std::abs(units) < 120)) {
        glideTimer_.stop();
        QAbstractScrollArea::wheelEvent(e);
        return;
    }
    if (units == 0) {
        QAbstractScrollArea::wheelEvent(e);
        return;
    }
    wheelRemainder_ += units / 120.0;
    const double notches = std::trunc(wheelRemainder_ * 8) / 8;  // eighth-notch resolution
    wheelRemainder_ -= notches;
    int delta = int(std::lround(notches * QApplication::wheelScrollLines() * bar->singleStep()));
    delta = std::clamp(delta, -bar->pageStep(), bar->pageStep());
    if (delta) glideBy(delta);
    e->accept();
}
