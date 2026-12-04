#include "block_editor.h"
#include "math_preview.h"
#include "rows.h"  // isPreBlockId / preBlockPage: the pre-block editor-id sentinel
#include "trace.h"
#include "editing_keys.h"
#include "assets.h"
#include "spelling.h"
#include <QContextMenuEvent>
#include <QMenu>
#include <QMimeData>
#include <memory>
#include <functional>
#include <QAbstractTextDocumentLayout>
#include <QCheckBox>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QInputMethodEvent>
#include <QStandardPaths>
#include <QClipboard>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QLabel>
#include <QPlainTextEdit>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextLayout>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <limits>

// QTextDocument::toPlainText() folds U+00A0 into a plain space, which would then be
// written into the file; toRawText() keeps every character but separates paragraphs
// with U+2029.
static QString documentText(const QTextDocument *document) {
    QString text = document->toRawText();
    text.replace(QChar(QChar::ParagraphSeparator), QLatin1Char('\n'));
    return text;
}
// The smallest replacement turning `before` into `after`: the lengths of the common
// prefix and suffix, never splitting a surrogate pair.
static void minimalEdit(const QString &before, const QString &after, int &prefix, int &suffix) {
    prefix = 0;
    while (prefix < std::min(before.size(), after.size()) && before[prefix] == after[prefix])
        ++prefix;
    if (prefix > 0 && prefix < before.size() && before[prefix].isLowSurrogate())
        --prefix;
    suffix = 0;
    while (suffix < before.size() - prefix && suffix < after.size() - prefix &&
           before[before.size() - 1 - suffix] == after[after.size() - 1 - suffix])
        ++suffix;
    if (suffix > 0 && suffix < before.size() - prefix && before[before.size() - suffix].isLowSurrogate())
        --suffix;
}

BlockEditor::BlockEditor(Engine &engine, const QString &id, const QString &database,
                         const QString &peer, const QFont &font, const Theme &theme, QWidget *parent,
                         bool showAttributes)
    : QWidget(parent), engine_(engine) {
    setObjectName("blockEditor");
    // A pre-block: sentinel id names a page's bare first line, not a block; it has no
    // ordinal, so open the editor by page path instead of looking it up as a block.
    preBlock_ = isPreBlockId(id);
    page_ = preBlock_ ? preBlockPage(id) : engine.block(id).page;
    const auto old = engine.blocks(page_);
    model_ = preBlock_ ? engine.beginPreBlockEditor(page_, database, peer, &error_)
                       : engine.editBlock(id, database, peer, &error_);
    if (!model_)
        return;
    // Before the first editor_text(): the view either hides the bookkeeping lines
    // (id::, collapsed::) or shows the raw block (the "View block attributes in-line" option).
    (*model_)->editor_set_attributes_visible(showAttributes);
    if (!engine.applyEditor(**model_, &error_)) {
        model_.reset();
        return;
    }
    const auto next = engine.blocks(page_);
    for (int i = 0; i < std::min(old.size(), next.size()); ++i)
        if (old[i].id != next[i].id)
            remappings_.insert(old[i].id, next[i].id);
    try {
        id_ = qs((*model_)->editor_id());
        known_ = qs((*model_)->editor_text());
    } catch (const rust::Error &e) {
        error_ = QString::fromUtf8(e.what());
        model_.reset();
        return;
    }
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(3);
    // Paste goes through insertFromMimeData whether it comes from Ctrl+V, the
    // menu or a programmatic paste(); images are stored in assets rather than
    // dropped as text (asked 2026-10-26).
    class BlockText : public QPlainTextEdit {
      public:
        std::function<bool(const QMimeData *)> pasteHook;  // true = handled
      protected:
        bool canInsertFromMimeData(const QMimeData *source) const override {
            return (pasteHook && hasPastableImage(source)) || QPlainTextEdit::canInsertFromMimeData(source);
        }
        void insertFromMimeData(const QMimeData *source) override {
            if (pasteHook && pasteHook(source)) return;
            QPlainTextEdit::insertFromMimeData(source);
        }
    };
    auto *text = new BlockText;
    text->pasteHook = [this](const QMimeData *source) {
        if (hasPastableImage(source)) {
            separateEdit_ = true;
            emit pasteImageRequested(source);
            return true;
        }
        // A bare remote image URL ("Copy image address"): the reader downloads it into
        // assets, when the "Fetch remote images" option allows it; otherwise it falls
        // through to a plain-text paste of the URL.
        if (remoteImages_) {
            const QString url = remoteImageUrl(source);
            if (!url.isEmpty()) {
                emit pasteRemoteImageRequested(url);
                return true;
            }
        }
        return false;
    };
    text_ = text;
    text_->setObjectName("blockText");
    text_->setFont(font);
    text_->setPlainText(known_);
    // The Rust history owns identity-based undo across block widget lifetimes.
    text_->setUndoRedoEnabled(false);
    text_->setToolTip("Enter: split block · Shift+Enter: newline · Ctrl+Z: undo · "
                      "Ctrl+Shift+Z / Ctrl+Y: redo · Tab / Shift+Tab: indent / outdent · Ctrl+S: "
                      "save · Esc: finish");
    // The editor sits exactly where the rendered text was: no frame, no document
    // margin, one line tall at minimum, so opening it never moves the rows below.
    // The outline paints the same tint behind the whole row to mark the block.
    text_->setFrameShape(QFrame::NoFrame);
    text_->document()->setDocumentMargin(0);
    QPalette tint = text_->palette();
    tint.setColor(QPalette::Base, theme.edit);
    text_->setPalette(tint);
    minHeight_ = height_ = text_->fontMetrics().lineSpacing();
    text_->setFixedHeight(height_);
    text_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    // Lines wrap at the editor's width, but Qt counts a wrapped line's trailing
    // space toward the document width, so at some widths the document is a few
    // pixels wider than the viewport and a horizontal scrollbar appeared,
    // eating the second line (seen 2026-10-20: 816 px in an 812 px
    // editor). Nothing is ever to the right of the viewport, so never show it.
    text_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    text_->installEventFilter(this);
    text_->viewport()->installEventFilter(this);
    // Installed after this editor's own filter, so it runs first: the popup
    // owns Enter, Tab, Esc and the arrows while it is open. An accepted name
    // is its own undo step, like a paste.
    completer_ = new TagCompleter(text_, [this] { return pageNames(); }, {}, this);
    connect(completer_, &TagCompleter::accepting, this, [this] { separateEdit_ = true; });
    connect(text_, &QPlainTextEdit::cursorPositionChanged, this, [this] {
        if (!applying_ && text_->hasFocus())
            requestCaretReveal();
    });
    layout->addWidget(text_);
    preview_ = new MathPreview(text_, theme, parent ? parent : this);
    margin_ = new QWidget(parent);
    margin_->setObjectName("editMargin");
    auto *tools = new QVBoxLayout(margin_);
    tools->setContentsMargins(0, 4, 0, 0);
    status_ = new QLabel(margin_);
    status_->setObjectName("editStatus");
    status_->setWordWrap(false);
    status_->setAlignment(Qt::AlignHCenter | Qt::AlignTop);
    QFont statusFont = font;
    statusFont.setPointSizeF(std::max(8.0, font.pointSizeF() - 2));
    status_->setFont(statusFont);
    tools->addWidget(status_);
    setStatus("Saving…");
    if (!peer.isEmpty()) {
        auto *pause = new QCheckBox;
        pause->setObjectName("editPauseSync");
        pause->setToolTip("Pause sync");
        pause->setAccessibleName("Pause sync");
        tools->addWidget(pause, 0, Qt::AlignHCenter);
        connect(pause, &QCheckBox::toggled, this,
                [this, pause](bool value) {
                    const QString action = value ? "Resume sync" : "Pause sync";
                    pause->setToolTip(action);
                    pause->setAccessibleName(action);
                    (*model_)->editor_pause(value);
                });
    }
    tools->addStretch();
    autosave_.setSingleShot(true);
    autosave_.setInterval(350);
    connect(&autosave_, &QTimer::timeout, this, &BlockEditor::save);
    connect(text_->document(), &QTextDocument::contentsChange, this,
            [this](int at, int removed, int added) {
                if (applying_)
                    return;
                verticalGoal_.reset();
                const QString next = documentText(text_->document());
                // A pasted fragment is reported as the whole block removed and re-added,
                // counting the block's end marker, so the span runs one past the text
                // (Qt 6.x, QTextDocumentFragment insertion). Use the smallest edit that
                // turns the known text into the new one instead: the paste lands where
                // it was made and every character around it keeps its identity.
                if (at < 0 || at + removed > known_.size() ||
                    known_.size() - removed + added != next.size()) {
                    int prefix = 0, suffix = 0;
                    minimalEdit(known_, next, prefix, suffix);
                    at = prefix;
                    removed = known_.size() - prefix - suffix;
                    added = next.size() - prefix - suffix;
                }
                try {
                    if (separateEdit_)
                        (*model_)->editor_boundary();
                    const auto inserted = next.mid(at, added).toUtf8();
                    (*model_)->editor_splice(
                        at, removed, rust::Str(inserted.constData(), size_t(inserted.size())));
                    known_ = next;
                    if (separateEdit_)
                        (*model_)->editor_boundary();
                    setStatus("Saving…");
                    autosave_.start();
                } catch (const rust::Error &e) {
                    error_ = QString::fromUtf8(e.what());
                    applyText(known_);
                    setStatus(error_);
                    emit message(error_);
                }
                updateHeight();
            });
    connect(text_->document()->documentLayout(), &QAbstractTextDocumentLayout::documentSizeChanged,
            this, [this] { updateHeight(); });
    poller_.setInterval(100);
    connect(&poller_, &QTimer::timeout, this, &BlockEditor::poll);
    poller_.start();
    updateHeight();
}

void BlockEditor::focusText(int caret) {
    // setEditor has supplied the final text width. Size the field before placing
    // the caret: a one-line field would scroll internally to a lower line, then
    // keep that offset after the queued resize.
    resizeToContent();
    text_->setFocus(Qt::MouseFocusReason);
    if (caret >= 0) {
        auto cursor = text_->textCursor();
        cursor.setPosition(std::min(caret, text_->document()->characterCount() - 1));
        text_->setTextCursor(cursor);
    }
}
void BlockEditor::setStatus(const QString &text) {
    if (status_->toolTip() == text)
        return;
    const bool saved = text == "Saved" || text == "Saved locally · synced";
    // "Draft saved; file not written" is retained and retried, so it waits rather than fails.
    const bool waiting = text.startsWith("Saving") || text.startsWith("Saved locally") ||
                         text.startsWith("Draft saved");
    status_->setText(saved ? QStringLiteral("✓")
                           : waiting ? QStringLiteral("⏳") : QStringLiteral("!"));
    status_->setToolTip(text);
    status_->setAccessibleName(text);
    status_->setStyleSheet(saved || waiting ? QString() : QStringLiteral("color: #e9a16b"));
}
BlockEditor::~BlockEditor() {
    autosave_.stop();
    poller_.stop();
    if (model_) {
        disconnect(text_->document(), nullptr, this, nullptr);
        disconnect(text_->document()->documentLayout(), nullptr, this, nullptr);
    }
    delete margin_;
    delete preview_;
}
int BlockEditor::desiredHeight() const { return std::max(minHeight_, height_); }
QRect BlockEditor::caretRectIn(QWidget *parent) {
    text_->ensureCursorVisible();
    const QRect caret = text_->cursorRect();
    return QRect(text_->viewport()->mapTo(parent, caret.topLeft()), caret.size());
}
void BlockEditor::requestCaretReveal() {
    if (revealQueued_)
        return;
    revealQueued_ = true;
    QTimer::singleShot(0, this, [this] {
        revealQueued_ = false;
        if (text_->hasFocus())
            emit revealRequested();
    });
}
void BlockEditor::updateHeight() {
    if (heightQueued_)
        return;
    heightQueued_ = true;
    QTimer::singleShot(0, this, [this] {
        heightQueued_ = false;
        resizeToContent();
    });
}
void BlockEditor::resizeToContent() {
    // The laid-out height of every paragraph, as the reading row measures its
    // own document; a plain block therefore keeps its reading height exactly.
    auto *layout = text_->document()->documentLayout();
    qreal laid = 0;
    for (auto block = text_->document()->firstBlock(); block.isValid(); block = block.next())
        laid += layout->blockBoundingRect(block).height();
    // Very tall blocks scroll inside the editor instead of outgrowing the pane.
    const int cap = std::max(320, (parentWidget() ? parentWidget()->height() : 0) - 2 * minHeight_);
    const int textHeight = std::clamp(int(std::ceil(laid)), minHeight_, cap);
    // Sized to its text, the editor needs no scrollbar; a capped one does.
    text_->setVerticalScrollBarPolicy(laid > cap ? Qt::ScrollBarAsNeeded
                                                 : Qt::ScrollBarAlwaysOff);
    text_->setFixedHeight(textHeight);
    if (laid <= cap)
        text_->verticalScrollBar()->setValue(0);
    if (textHeight != height_) {
        height_ = textHeight;
        emit heightChanged();
        requestCaretReveal();
    }
}
void BlockEditor::applyText(const QString &value, int caret, int anchor) {
    applying_ = true;
    const int scroll = text_->verticalScrollBar()->value();
    QString before = documentText(text_->document());
    int left = 0, tail = 0;
    minimalEdit(before, value, left, tail);
    QTextCursor edit(text_->document());
    edit.setPosition(left);
    edit.setPosition(before.size() - tail, QTextCursor::KeepAnchor);
    edit.insertText(value.mid(left, value.size() - left - tail));
    if (caret >= 0) {
        QTextCursor selection(text_->document());
        selection.setPosition(std::clamp(anchor, 0, int(value.size())));
        selection.setPosition(std::clamp(caret, 0, int(value.size())), QTextCursor::KeepAnchor);
        text_->setTextCursor(selection);
    }
    text_->verticalScrollBar()->setValue(scroll);
    known_ = value;
    applying_ = false;
    updateHeight();
}
// Diagnostic (2026-10-21): a poll reply that replaces the editor's text is the
// suspected moment of a reported "typing stopped showing" fault that has not
// been reproduced. One line per event in <data>/leyline/editor-events.log:
// time, page, block, caret, the widget's text and the engine's, each capped.
static void logReplacement(const QString &page, const QString &id, int caret, const QString &was,
                           const QString &now) {
    const QString dir =
        QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)).filePath("leyline");
    QDir().mkpath(dir);
    QFile log(QDir(dir).filePath("editor-events.log"));
    if (!log.open(QIODevice::Append | QIODevice::Text))
        return;
    auto cap = [](QString s) {
        s.replace('\n', QStringLiteral("\\n"));
        return s.size() > 400 ? s.left(400) + QStringLiteral("…") : s;
    };
    log.write(QStringLiteral("%1\treplaced\t%2\t%3\tcaret %4\twidget[%5]\tengine[%6]\n")
                  .arg(QDateTime::currentDateTime().toString(Qt::ISODateWithMs), page, id)
                  .arg(caret)
                  .arg(cap(was), cap(now))
                  .toUtf8());
}

// What '#' and '[[' complete against: every page but the journals, whose
// titles are dates nobody prefix-types. Fetched on the first trigger only.
QVector<PageName> BlockEditor::pageNames() const {
    QVector<PageName> names;
    QHash<QString, QString> titles;
    for (const PageInfo &p : engine_.pages()) {
        if (!p.journal)
            names.push_back({p.title, 0, p.blocks == 0});
        titles.insert(p.path, p.title);
    }
    for (const Engine::PageName &n : engine_.pageNames())  // aliases complete too, as "Crow → Krow"
        if (n.alias)
            names.push_back({n.name, 0, false, titles.value(n.path)});
    return names;
}

void BlockEditor::poll() {
    if (composing_)
        return;
    try {
        const auto cursor = text_->textCursor();
        const auto update = (*model_)->editor_poll(cursor.position(), cursor.anchor());
        if (update.changed) {
            logReplacement(page_, id_, cursor.position(), text_->toPlainText(), qs(update.text));
            applyText(qs(update.text), update.caret, update.selection);
        }
        setStatus(qs(update.status));
        if (update.source_changed) {
            QString error;
            if (!engine_.applyEditor(**model_, &error)) {
                setStatus(error);
                emit message(error);
            } else {
                id_ = qs((*model_)->editor_id());
                emit blockChanged(id_);
                emit changed(page_);
            }
        }
    } catch (const rust::Error &e) {
        error_ = QString::fromUtf8(e.what());
        setStatus(error_);
        emit message(error_);
    }
}
void BlockEditor::save() {
    (*model_)->editor_save();
    poll();
}
bool BlockEditor::finish() {
    autosave_.stop();
    QString pending;
    try {
        const auto outcome = (*model_)->editor_flush();
        if (!outcome.projected)
            pending = qs(outcome.status);
    } catch (const rust::Error &e) {
        error_ = QString::fromUtf8(e.what());
        setStatus(error_);
        emit message("Cannot leave this edit until its draft is saved: " + error_);
        return false;
    }
    // The editor is leaving: a poll firing between here and deleteLater() would
    // apply and announce a source change from a widget that no longer shows one.
    poller_.stop();
    QString error;
    if (engine_.applyEditor(**model_, &error))
        emit changed(page_);
    else
        emit message(error);
    if (!pending.isEmpty()) {
        setStatus(pending);
        emit message(pending);
        emit draftRetained(page_);
    }
    return true;
}
void BlockEditor::addBlock() {
    try {
        (*model_)->editor_add_block();
        applyAction(0);
    } catch (const rust::Error &e) {
        setStatus(QString::fromUtf8(e.what()));
        emit message(QString::fromUtf8(e.what()));
    }
}
void BlockEditor::applyAction(int caret) {
    Trace whole("editor.applyAction");
    // The core action may already exist in memory when persistence fails.
    // Keep the displayed draft coherent with it before attempting the flush.
    applyText(qs((*model_)->editor_text()), caret, caret);
    const auto outcome = [&] { Trace t("editor.applyAction.flush"); return (*model_)->editor_flush(); }();
    if (outcome.projected)
        id_ = qs((*model_)->editor_id());
    applyText(qs((*model_)->editor_text()), caret, caret);
    QString error;
    QHash<QString, QString> renamed;
    if (!outcome.projected) {
        setStatus(qs(outcome.status));
        emit message(qs(outcome.status));
    } else if ([&] { Trace t("editor.applyAction.applyEditor"); return engine_.applyEditor(**model_, &error, &renamed); }()) {
        if (!renamed.isEmpty())
            emit identitiesChanged(renamed);
        emit blockChanged(id_);
        emit changed(page_);
    } else {
        setStatus(error);
        emit message(error);
    }
    if (outcome.projected)
        emit revealRequested();
    focusText();
}
void BlockEditor::splitBlock() {
    try {
        const auto cursor = text_->textCursor();
        (*model_)->editor_split(cursor.position(), cursor.anchor(), outdentOnEnter_, folded_ && folded_());
        applyAction(0);
    } catch (const rust::Error &e) {
        setStatus(QString::fromUtf8(e.what()));
        emit message(QString::fromUtf8(e.what()));
    }
}
void BlockEditor::indentBlock(bool outdent) {
    try {
        const auto cursor = text_->textCursor();
        if ((*model_)->editor_indent(outdent, adoptSiblings_, cursor.position())) {
            applyAction(cursor.position());
            auto selection = text_->textCursor();
            selection.setPosition(cursor.anchor());
            selection.setPosition(cursor.position(), QTextCursor::KeepAnchor);
            text_->setTextCursor(selection);
        }
    } catch (const rust::Error &e) {
        setStatus(QString::fromUtf8(e.what()));
        emit message(QString::fromUtf8(e.what()));
    }
}
void BlockEditor::insertAtCaret(const QString &text) {
    separateEdit_ = true;
    text_->insertPlainText(text);
}
void BlockEditor::insertImageWithSource(const QString &imageMarkdown, const QString &sourceUrl) {
    // The image lands at the caret; the URL becomes a `source:: <url>` property on its own
    // trailing line. A property line with text after it on the same line would pull that
    // text into the value (parser rule: inline.rs), so it must be the block's last line.
    // An existing source:: is extended with a comma (Logseq keeps it one value unless the
    // key is listed under :property/separated-by-commas). One edit through the normal change
    // path (the whole block re-set, diffed minimally) = one undo step.
    const QString block = documentText(text_->document());
    const int caret = std::min(text_->textCursor().position(), int(block.size()));
    const int newCaret = caret + int(imageMarkdown.size());
    QStringList lines = (block.left(caret) + imageMarkdown + block.mid(caret)).split('\n');
    bool extended = false;
    for (QString &line : lines) {
        if (line.startsWith("source:: ")) {
            line += ", " + sourceUrl;
            extended = true;
            break;
        }
    }
    if (!extended) {
        while (lines.size() > 1 && lines.last().trimmed().isEmpty()) lines.removeLast();
        lines << "source:: " + sourceUrl;
    }
    separateEdit_ = true;
    QTextCursor whole = text_->textCursor();
    whole.select(QTextCursor::Document);
    whole.insertText(lines.join('\n'));
    QTextCursor place = text_->textCursor();
    place.setPosition(std::min(newCaret, text_->document()->characterCount() - 1));
    text_->setTextCursor(place);
}
void BlockEditor::showStatus(const QString &text) { setStatus(text); }

// A bracket or emphasis mark typed over a selection wraps it, as Logseq does
// (asked 2026-10-27): [sel] (sel) `sel` ~sel~ *sel* _sel_ "sel" {sel}; a closing
// bracket wraps the same way. So does a dollar, which Logseq does not wrap with:
// $sel$ is math. The selection stays on the inner text, so a second press
// doubles the mark ([[sel]], ~~sel~~, $$sel$$). One replacement through the
// normal change path: one splice, one undo step.
bool BlockEditor::wrapSelection(const QKeyEvent *key) {
    static const QString opens = QStringLiteral("[(`~*_\"{$"), closes = QStringLiteral("])`~*_\"}$");
    // Control or Meta make a shortcut; Ctrl+Alt together is AltGr on Windows.
    const auto held = key->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier);
    if (held && held != (Qt::ControlModifier | Qt::AltModifier))
        return false;
    if (key->text().size() != 1)
        return false;
    int mark = opens.indexOf(key->text()[0]);
    if (mark < 0)
        mark = closes.indexOf(key->text()[0]);
    QTextCursor cursor = text_->textCursor();
    if (mark < 0 || !cursor.hasSelection())
        return false;
    const int start = cursor.selectionStart(), end = cursor.selectionEnd();
    // selectedText() would turn a newline into U+2029; read the source text.
    const QString all = documentText(text_->document());
    if (all[start].isLowSurrogate() || (end < all.size() && all[end].isLowSurrogate()))
        return false;  // a selection set in the middle of a character: leave it to Qt
    const QString inner = all.mid(start, end - start);
    separateEdit_ = true;
    cursor.insertText(opens[mark] + inner + closes[mark]);
    cursor.setPosition(start + 1);
    cursor.setPosition(start + 1 + int(inner.size()), QTextCursor::KeepAnchor);
    text_->setTextCursor(cursor);
    completer_->retrigger();  // "[[" around a selection opens the popup like typed "[["
    return true;
}

// Ctrl+B is bold and Ctrl+I italic while a block is being edited (asked 2026-11-15, in
// place of selecting and typing *). The stars on each side, 0 for any other key.
static int emphasisStars(const QKeyEvent *key) {
    if ((key->modifiers() & ~Qt::KeypadModifier) != Qt::ControlModifier)
        return 0;
    return key->key() == Qt::Key_B ? 2 : key->key() == Qt::Key_I ? 1 : 0;
}

// The marks go around the selection (around the caret when nothing is selected, ready
// to type between) and come off again on a second press. What is already there is read
// from the stars touching the selection, inside or outside it: two or more is bold, an
// odd count italic, so ***both*** loses only the ones asked for. The selection ends on
// the bare text. One replacement, one undo step, like wrapSelection.
bool BlockEditor::emphasize(const QKeyEvent *key) {
    const int width = emphasisStars(key);
    if (!width)
        return false;
    QTextCursor cursor = text_->textCursor();
    const int start = cursor.selectionStart(), end = cursor.selectionEnd();
    const QString all = documentText(text_->document());
    if ((start < all.size() && all[start].isLowSurrogate()) || (end < all.size() && all[end].isLowSurrogate()))
        return true;  // a selection set in the middle of a character: nothing sensible to mark
    const QString inner = all.mid(start, end - start);
    int before = 0, after = 0, lead = 0, trail = 0;
    while (before < start && all[start - before - 1] == u'*') ++before;
    while (end + after < all.size() && all[end + after] == u'*') ++after;
    while (lead < inner.size() && inner[lead] == u'*') ++lead;
    while (trail < inner.size() - lead && inner[inner.size() - trail - 1] == u'*') ++trail;
    const QString core = inner.mid(lead, inner.size() - lead - trail);
    const int left = before + lead, right = after + trail, stars = std::min(left, right);
    const int change = (width == 2 ? stars >= 2 : stars % 2 == 1) ? -width : width;
    separateEdit_ = true;
    cursor.setPosition(start - before);
    cursor.setPosition(end + after, QTextCursor::KeepAnchor);
    cursor.insertText(QString(left + change, u'*') + core + QString(right + change, u'*'));
    const int bare = start - before + left + change;
    cursor.setPosition(bare);
    cursor.setPosition(bare + int(core.size()), QTextCursor::KeepAnchor);
    text_->setTextCursor(cursor);
    return true;
}

void BlockEditor::undo(bool redo) {
    if (composing_)
        return;
    try {
        Trace whole("editor.undo");
        const auto at = [&] { Trace t("editor.undo.engine"); return (*model_)->editor_undo(redo); }();
        if (at != std::numeric_limits<uint32_t>::max())
            applyAction(int(at));
    } catch (const rust::Error &e) {
        setStatus(QString::fromUtf8(e.what()));
        emit message(QString::fromUtf8(e.what()));
    }
}
void BlockEditor::removeEmpty(bool backwards, const QString &target) {
    try {
        const auto bytes = target.toUtf8();
        const auto at = (*model_)->editor_remove_empty(
            backwards, rust::Str(bytes.constData(), size_t(bytes.size())));
        applyAction(at == std::numeric_limits<uint32_t>::max() ? text_->textCursor().position()
                                                               : int(at));
    } catch (const rust::Error &e) {
        setStatus(QString::fromUtf8(e.what()));
        emit message(QString::fromUtf8(e.what()));
    }
}
void BlockEditor::pull(const QString &other, bool backwards, bool join) {
    try {
        const auto bytes = other.toUtf8();
        const auto at = (*model_)->editor_pull(rust::Str(bytes.constData(), size_t(bytes.size())), backwards, join);
        applyAction(at == std::numeric_limits<uint32_t>::max() ? text_->textCursor().position()
                                                               : int(at));
    } catch (const rust::Error &e) {
        setStatus(QString::fromUtf8(e.what()));
        emit message(QString::fromUtf8(e.what()));
    }
}

static qreal layoutX(const QTextCursor &cursor) {
    const auto *layout = cursor.block().layout();
    const auto line = layout->lineForTextPosition(cursor.positionInBlock());
    return line.isValid() ? line.cursorToX(cursor.positionInBlock()) : 0;
}

void BlockEditor::enterFromEdge(bool fromBelow, qreal globalX) {
    verticalGoal_ = globalX;
    QTextCursor edge(text_->document());
    edge.movePosition(fromBelow ? QTextCursor::End : QTextCursor::Start);
    text_->setTextCursor(edge);
    text_->ensureCursorVisible();
    const int origin = text_->viewport()->mapToGlobal(QPoint()).x();
    auto cursor = text_->cursorForPosition(
        QPoint(qRound(globalX - origin), text_->cursorRect().center().y()));
    text_->setTextCursor(cursor);
    // Retain the intended X even when this line is too short. Qt uses layout
    // coordinates for its native vertical goal, while panes/indentation move
    // each editor's viewport. Convert using the actual rendered caret.
    cursor.setVerticalMovementX(
        std::max(0, qRound(layoutX(cursor) + globalX - origin - text_->cursorRect().left())));
    text_->setTextCursor(cursor);
    text_->ensureCursorVisible();
    focusText();
}

void BlockEditor::setMathPreview(bool enabled) {
    if (preview_) preview_->setActive(enabled);
}

void BlockEditor::setSpellCheck(bool enabled) {
    if (!text_) return;  // an editor the engine refused never made its text widget
    if (enabled && !spell_) {
        spell_ = new SpellHighlighter(text_->document());
    } else if (!enabled && spell_) {
        spell_->setDocument(nullptr);  // takes its underlines with it
        delete spell_;
        spell_ = nullptr;
    }
}

void BlockEditor::setUndoGrouping(const QString &mode) {
    if (!valid()) return;  // an editor the engine refused has no model to set the policy on
    const auto bytes = mode.toUtf8();
    (*model_)->editor_set_grouping(rust::Str(bytes.constData(), size_t(bytes.size())));
}

// Right-click on a word the dictionary does not know (asked 2026-10-23): the closest
// spellings first, then "Add to dictionary", then the editor's usual menu. A spelling
// replaces the word as a paste would, one undo step.
bool BlockEditor::spellMenu(QContextMenuEvent *event) {
    if (!spell_ || !Spelling::instance().available()) return false;
    const QPoint at = event->pos();  // the viewport's coordinates: the event arrives there
    const QTextCursor cursor = text_->cursorForPosition(at);
    const QTextBlock block = cursor.block();
    int start = 0, length = 0;
    const QString word = Spelling::wordAt(block.text(), cursor.positionInBlock(), &start, &length);
    if (word.isEmpty() || Spelling::instance().knows(word)) return false;
    QMenu menu(text_);
    menu.setObjectName("spellMenu");
    QStringList suggestions = Spelling::instance().suggest(word);
    suggestions.removeIf([](const QString &s) { return s.contains(QLatin1Char(' ')); });  // "T eh": never in a note
    suggestions = suggestions.mid(0, 8);  // hunspell ranks "The" ninth for "Teh", behind the splits
    for (const QString &spelling : suggestions) menu.addAction(spelling)->setObjectName("spellSuggestion");
    if (suggestions.isEmpty()) menu.addAction("No suggestions")->setEnabled(false);
    menu.addSeparator();
    QAction *learn = menu.addAction(QString("Add “%1” to dictionary").arg(word));
    learn->setObjectName("spellLearn");
    menu.addSeparator();
    const std::unique_ptr<QMenu> standard(text_->createStandardContextMenu(at));
    for (QAction *action : standard->actions()) menu.addAction(action);
    const QAction *chosen = menu.exec(event->globalPos());
    if (!chosen) return true;
    if (chosen == learn) {
        Spelling::instance().learn(word);
        spell_->rehighlight();
    } else if (chosen->objectName() == "spellSuggestion") {
        QTextCursor replace(block);
        replace.setPosition(block.position() + start);
        replace.setPosition(block.position() + start + length, QTextCursor::KeepAnchor);
        text_->setTextCursor(replace);
        insertAtCaret(chosen->text());
    }
    return true;
}

bool BlockEditor::eventFilter(QObject *watched, QEvent *event) {
    // A scroll area's context-menu event reaches its viewport first; filters on the
    // editor widget itself never see it.
    if (watched == text_->viewport() && event->type() == QEvent::ContextMenu &&
        spellMenu(static_cast<QContextMenuEvent *>(event)))
        return true;
    if (watched == text_->viewport() && event->type() == QEvent::MouseButtonPress) {
        verticalGoal_.reset();
        (*model_)->editor_boundary();
    }
    if (watched == text_ && event->type() == QEvent::ShortcutOverride &&
        (static_cast<QKeyEvent *>(event)->key() == Qt::Key_Escape ||
         static_cast<QKeyEvent *>(event)->matches(QKeySequence::Undo) ||
         isRedoKey(static_cast<QKeyEvent *>(event)) ||
         emphasisStars(static_cast<QKeyEvent *>(event)))) {  // Ctrl+B is the window's sidebar key elsewhere
        event->accept();
        return true;
    }
    if (watched == text_->viewport() && event->type() == QEvent::MouseMove) {
        auto *mouse = static_cast<QMouseEvent *>(event);
        if ((mouse->buttons() & Qt::LeftButton) && !dragLeft_ &&
            (mouse->position().y() < 0 || mouse->position().y() >= text_->viewport()->height())) {
            dragLeft_ = true;  // the reader closes this editor; one signal is enough
            emit dragSelectRequested(mouse->globalPosition().toPoint());
            return true;
        }
    }
    if (watched == text_ && event->type() == QEvent::InputMethod) {
        verticalGoal_.reset();
        auto *input = static_cast<QInputMethodEvent *>(event);
        composing_ = !input->preeditString().isEmpty();
        separateEdit_ = true;
    }
    if (watched == text_ && event->type() == QEvent::KeyPress) {
        auto *key = static_cast<QKeyEvent *>(event);
        // The keypad's Enter arrives with KeypadModifier set; it is still Enter.
        const Qt::KeyboardModifiers mods = key->modifiers() & ~Qt::KeypadModifier;
        const bool vertical = !composing_ && mods == Qt::NoModifier &&
                              (key->key() == Qt::Key_Up || key->key() == Qt::Key_Down);
        if (!vertical)
            verticalGoal_.reset();
        separateEdit_ = key->matches(QKeySequence::Paste) || key->matches(QKeySequence::Cut);
        if (!composing_ && key->matches(QKeySequence::Paste)) {
            const QString clip = QGuiApplication::clipboard()->text();
            if (BlockEditor::looksLikeBlocks(clip)) {
                emit pasteBlocksRequested(clip);
                event->accept();
                return true;
            }
        }
        if (!composing_ && preBlock_) {
            // The pre-block (bare first line) has no bullet structure: Tab/Shift+Tab do
            // nothing, and every Enter inserts a newline — saved as text through the
            // normal splice — rather than splitting into or adding a bullet. The engine
            // refuses those structural ops anyway (SOL-DONE.md); suppressing them here
            // keeps a keypress from surfacing a refusal.
            if (key->key() == Qt::Key_Tab || key->key() == Qt::Key_Backtab)
                return true;
            if ((key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) &&
                (mods == Qt::NoModifier || mods == Qt::ShiftModifier || mods == Qt::ControlModifier)) {
                text_->insertPlainText("\n");
                return true;
            }
        }
        if (!composing_ && (key->key() == Qt::Key_Tab || key->key() == Qt::Key_Backtab) &&
            (mods == Qt::NoModifier || mods == Qt::ShiftModifier)) {
            // Tabs inside fences are code input (the engine's own fence rule).
            // Outside, they are outline actions.
            const QByteArray whole = text_->toPlainText().toUtf8();
            if (!leyline::in_fence(rust::Str(whole.constData(), size_t(whole.size())),
                                   uint32_t(text_->textCursor().blockNumber()))) {
                indentBlock(key->key() == Qt::Key_Backtab || mods == Qt::ShiftModifier);
                return true;
            }
        }
        if (!composing_ && !preBlock_ && mods == Qt::NoModifier &&
            (key->key() == Qt::Key_Backspace || key->key() == Qt::Key_Delete) &&
            text_->document()->isEmpty()) {
            emit removeEmptyRequested(key->key() == Qt::Key_Backspace);
            return true;
        }
        if (!composing_ && !preBlock_ && mods == Qt::NoModifier &&
            (key->key() == Qt::Key_Backspace || key->key() == Qt::Key_Delete) &&
            !text_->textCursor().hasSelection() &&
            (key->key() == Qt::Key_Backspace ? text_->textCursor().atStart()
                                             : text_->textCursor().atEnd())) {
            // Nothing to delete inside this block; an empty neighbor goes instead. The
            // pre-block has no block neighbour to merge into, so this is skipped for it.
            emit removeEmptyNeighborRequested(key->key() == Qt::Key_Backspace);
            return true;
        }
        if (key->key() == Qt::Key_Left || key->key() == Qt::Key_Right || key->key() == Qt::Key_Up ||
            key->key() == Qt::Key_Down || key->key() == Qt::Key_Home || key->key() == Qt::Key_End)
            (*model_)->editor_boundary();
        if (!composing_ && mods == Qt::NoModifier &&
            (key->key() == Qt::Key_Left || key->key() == Qt::Key_Right) &&
            !text_->textCursor().hasSelection() &&
            (key->key() == Qt::Key_Left ? text_->textCursor().atStart()
                                        : text_->textCursor().atEnd())) {
            emit horizontalRequested(key->key() == Qt::Key_Left);
            return true;
        }
        if (!composing_ && mods == Qt::ShiftModifier && (key->key() == Qt::Key_Up || key->key() == Qt::Key_Down)) {
            // Shift+Up/Down at the block's edge: first the whole block's text,
            // then a block selection growing from it (asked 2026-10-21).
            const auto cursor = text_->textCursor();
            auto probe = cursor;
            const bool backwards = key->key() == Qt::Key_Up;
            const bool edge = !probe.movePosition(backwards ? QTextCursor::Up : QTextCursor::Down, QTextCursor::KeepAnchor) ||
                              text_->cursorRect(probe).top() == text_->cursorRect(cursor).top();
            if (edge) {
                const int length = text_->document()->characterCount() - 1;
                const bool whole = cursor.selectionStart() == 0 && cursor.selectionEnd() == length;
                if (whole) {
                    emit extendSelectionRequested(backwards);
                } else {
                    auto all = cursor;
                    all.setPosition(backwards ? length : 0);
                    all.setPosition(backwards ? 0 : length, QTextCursor::KeepAnchor);
                    text_->setTextCursor(all);
                }
                return true;
            }
        }
        if (vertical) {
            const auto cursor = text_->textCursor();
            if (cursor.hasSelection())
                verticalGoal_.reset();
            auto probe = cursor;
            const bool backwards = key->key() == Qt::Key_Up;
            if (!cursor.hasSelection() &&
                (!probe.movePosition(backwards ? QTextCursor::Up : QTextCursor::Down) ||
                 text_->cursorRect(probe).top() == text_->cursorRect(cursor).top())) {
                const qreal goal =
                    cursor.verticalMovementX() < 0 ? layoutX(cursor) : cursor.verticalMovementX();
                // Qt's layout goal cannot encode a position left of this
                // editor's viewport; keep that unclamped screen X explicitly.
                const qreal globalX = verticalGoal_.value_or(
                    text_->viewport()->mapToGlobal(QPoint()).x() +
                    text_->cursorRect(cursor).left() + goal - layoutX(cursor));
                emit verticalRequested(backwards, globalX);
                return true;
            }
        }
        if (composing_ && (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter ||
                           key->key() == Qt::Key_Tab || key->key() == Qt::Key_Backtab)) {
            // The input context commits the composition. A key that also
            // reaches the widget must not become a block split or newline.
            return true;
        }
        if (!composing_ && (emphasize(key) || wrapSelection(key)))
            return true;
        if (!composing_ && (key->matches(QKeySequence::Undo) || isRedoKey(key))) {
            undo(isRedoKey(key));
            return true;
        }
        if (!composing_ && key->matches(QKeySequence::Save)) {
            save();
            return true;
        }
        if (!composing_ && key->key() == Qt::Key_Escape) {
            emit doneRequested();
            return true;
        }
        if (!composing_ && (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) &&
            mods == Qt::NoModifier) {
            splitBlock();
            return true;
        }
        if (!composing_ && (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) &&
            mods == Qt::ShiftModifier) {
            text_->insertPlainText("\n");
            return true;
        }
        if (!composing_ && (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) &&
            mods == Qt::ControlModifier) {
            addBlock();
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}
