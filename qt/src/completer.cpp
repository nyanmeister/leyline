#include "completer.h"
#include <QKeyEvent>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QTextCursor>
#include <algorithm>

static constexpr int kRows = 8; // visible rows; the list scrolls past that

TagCompleter::TagCompleter(QPlainTextEdit *edit, Names names, CompleterVariant variant, QObject *parent)
    : QObject(parent), edit_(edit), loader_(std::move(names)), variant_(variant) {
    // A child of the top-level window, not a Qt::Popup: a popup grabs the
    // keyboard and the user is still typing into the editor.
    popup_ = new QListWidget(edit_->window());
    popup_->setObjectName("completerPopup");
    popup_->setFont(edit_->font());
    popup_->setFocusPolicy(Qt::NoFocus);
    popup_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    popup_->setUniformItemSizes(true);
    popup_->hide();
    // Installed after the owner's own filter, so this one runs first: Enter,
    // Tab, Esc and the arrows belong to the popup while it is open.
    edit_->installEventFilter(this);
    connect(edit_, &QPlainTextEdit::textChanged, this, [this] { refresh(true); });
    // A caret move never opens the popup; it only closes one whose context is gone.
    connect(edit_, &QPlainTextEdit::cursorPositionChanged, this, [this] {
        if (popup_->isVisible()) refresh(false);
    });
    connect(popup_, &QListWidget::itemClicked, this, [this] { accept(); });
}

// Found 2026-10-27: each block editor left one hidden popup behind in the window.
TagCompleter::~TagCompleter() { delete popup_; }
bool TagCompleter::popupVisible() const { return popup_->isVisible(); }
void TagCompleter::retrigger() { refresh(true); }

// The trigger nearest the caret, if any: an unclosed "[[" (with or without a
// leading '#') or a '#' starting a word. The bare-tag query may not cross a
// space unless the variant allows it.
TagCompleter::Context TagCompleter::context() const {
    Context c;
    // A selection is a query only when it is exactly what follows an unclosed
    // "[[": the editor wraps a selection twice into [[sel]] and keeps sel
    // selected, which opens the popup as typing "[[sel" would.
    QTextCursor cur = edit_->textCursor();
    const QString before = edit_->toPlainText().left(cur.selectionEnd());

    int bracketStart = -1;
    Kind bracketKind = None;
    QString bracketQuery;
    const int bb = before.lastIndexOf(QStringLiteral("[["));
    if (bb >= 0) {
        const QString q = before.mid(bb + 2);
        if (!q.contains(QStringLiteral("]]")) && !q.contains('\n')) {
            const bool hashed = bb > 0 && before[bb - 1] == '#';
            bracketStart = hashed ? bb - 1 : bb;
            bracketKind = hashed ? HashBracket : Bracket;
            bracketQuery = q;
        }
    }

    if (cur.hasSelection()) {
        if (bracketStart >= 0 && bb + 2 == cur.selectionStart()) {
            c.kind = bracketKind;
            c.start = bracketStart;
            c.query = bracketQuery;
        }
        return c;
    }

    int hashStart = -1;
    QString hashQuery;
    const int hh = before.lastIndexOf('#');
    if (hh >= 0 && (hh == 0 || before[hh - 1].isSpace()) &&
        !before.mid(hh + 1).startsWith(QStringLiteral("[["))) {
        const QString q = before.mid(hh + 1);
        if (!q.contains('\n') && (variant_.spaceInBareTag || !q.contains(' '))) {
            hashStart = hh;
            hashQuery = q;
        }
    }

    if (hashStart > bracketStart) {
        c.kind = Hash;
        c.start = hashStart;
        c.query = hashQuery;
    } else if (bracketStart >= 0) {
        c.kind = bracketKind;
        c.start = bracketStart;
        c.query = bracketQuery;
    }
    return c;
}

void TagCompleter::refresh(bool fromTyping) {
    if (applying_) return;
    ctx_ = context();
    if (ctx_.kind == None || (!fromTyping && !popup_->isVisible())) {
        hide();
        return;
    }
    if (!loaded_) {
        names_ = loader_ ? loader_() : QVector<PageName>();
        loaded_ = true;
    }
    const QString &q = ctx_.query;
    QVector<const PageName *> prefix, inner;
    for (const PageName &n : names_) {
        if (q.isEmpty() || n.name.startsWith(q, Qt::CaseInsensitive))
            prefix.push_back(&n);
        else if (n.name.contains(q, Qt::CaseInsensitive))
            inner.push_back(&n);
    }
    auto order = [this](const PageName *a, const PageName *b) {
        if (variant_.rankByRefs && a->refs != b->refs) return a->refs > b->refs;
        return QString::compare(a->name, b->name, Qt::CaseInsensitive) < 0;
    };
    std::sort(prefix.begin(), prefix.end(), order);
    std::sort(inner.begin(), inner.end(), order);
    prefix += inner;
    // Pages without blocks (empty files) go after every page with content,
    // in the same order among themselves (asked 2026-10-27).
    std::stable_partition(prefix.begin(), prefix.end(), [](const PageName *n) { return !n->empty; });
    if (prefix.isEmpty()) {
        hide();
        return;
    }
    popup_->clear();
    for (const PageName *n : prefix) {
        QString label = n->name;
        if (!n->target.isEmpty()) label += QStringLiteral(" → %1").arg(n->target);  // an alias
        if (variant_.rankByRefs) label += QStringLiteral("   (%1)").arg(n->refs);
        auto *item = new QListWidgetItem(label, popup_);
        item->setData(Qt::UserRole, n->name);
    }
    popup_->setCurrentRow(0);
    place();
    popup_->show();
    popup_->raise();
}

void TagCompleter::place() {
    QWidget *win = edit_->window();
    // The editor may have been parentless when the completer was attached (its
    // own window then); the popup must be a child of the real top-level window
    // or it is clipped to the editor (every pane but A, first lab smoke test).
    if (popup_->parentWidget() != win) popup_->setParent(win);
    const QRect caret = edit_->cursorRect();
    const QPoint below = edit_->viewport()->mapTo(win, caret.bottomLeft()) + QPoint(0, 2);
    const int frame = 2 * popup_->frameWidth();
    const int rows = std::min(popup_->count(), kRows);
    const int h = rows * popup_->sizeHintForRow(0) + frame;
    const int w = std::clamp(popup_->sizeHintForColumn(0) + frame + 24, 160, 440);
    QPoint pos = below;
    if (pos.y() + h > win->height()) // no room below the caret: open upwards
        pos.setY(edit_->viewport()->mapTo(win, caret.topLeft()).y() - h - 2);
    if (pos.x() + w > win->width()) pos.setX(std::max(0, win->width() - w));
    popup_->setGeometry(QRect(pos, QSize(w, h)));
}

void TagCompleter::hide() { popup_->hide(); }

void TagCompleter::move(int delta) {
    const int n = popup_->count();
    if (n == 0) return;
    popup_->setCurrentRow(std::clamp(popup_->currentRow() + delta, 0, n - 1));
}

// A bare tag can carry a name only when nothing in it would end the tag.
static bool needsBrackets(const QString &name) {
    for (QChar ch : name)
        if (ch.isSpace() || QStringLiteral(",;:()[]{}\"#").contains(ch)) return true;
    return false;
}

void TagCompleter::accept() {
    QListWidgetItem *item = popup_->currentItem();
    if (!item || ctx_.kind == None) return;
    const QString name = item->data(Qt::UserRole).toString();
    QString form;
    switch (ctx_.kind) {
    case Bracket: form = QStringLiteral("[[%1]]").arg(name); break;
    case HashBracket: form = QStringLiteral("#[[%1]]").arg(name); break;
    case Hash: form = needsBrackets(name) ? QStringLiteral("#[[%1]]").arg(name) : "#" + name; break;
    case None: return;
    }
    QTextCursor cur = edit_->textCursor();
    int end = cur.selectionEnd(); // the caret, or the end of a wrapped selection
    // An auto-closed "]]" after the caret belongs to this reference: consume it.
    if (ctx_.kind != Hash && edit_->toPlainText().mid(end, 2) == QStringLiteral("]]")) end += 2;
    emit accepting();
    applying_ = true;
    cur.setPosition(ctx_.start);
    cur.setPosition(end, QTextCursor::KeepAnchor);
    cur.insertText(form);
    edit_->setTextCursor(cur);
    applying_ = false;
    hide();
}

bool TagCompleter::eventFilter(QObject *watched, QEvent *event) {
    if (watched != edit_) return false;
    if (event->type() == QEvent::FocusOut) {
        hide();
        return false;
    }
    if (event->type() != QEvent::KeyPress || !popup_->isVisible()) return false;
    auto *key = static_cast<QKeyEvent *>(event);
    const Qt::KeyboardModifiers mods = key->modifiers() & ~Qt::KeypadModifier;
    switch (key->key()) {
    case Qt::Key_Down: move(+1); return true;
    case Qt::Key_Up: move(-1); return true;
    case Qt::Key_PageDown: move(+kRows); return true;
    case Qt::Key_PageUp: move(-kRows); return true;
    case Qt::Key_Escape: hide(); return true;
    case Qt::Key_Return:
    case Qt::Key_Enter:
        if (variant_.enterAccepts && mods == Qt::NoModifier) {
            accept();
            return true;
        }
        break;
    case Qt::Key_Tab:
        if (variant_.tabAccepts && mods == Qt::NoModifier) {
            accept();
            return true;
        }
        break;
    default: break;
    }
    return false;
}
