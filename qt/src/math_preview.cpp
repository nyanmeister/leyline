#include "math_preview.h"
#include "engine.h"
#include "tex_math.h"
#include <QEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <algorithm>
#include <cmath>

std::optional<CaretFormula> formulaAtCaret(const QString &text, int caret) {
    const leyline::Markup markup = Engine::markup(text);
    using leyline::SpanKind;
    for (const auto &s : markup.spans) {
        const bool math = s.kind == SpanKind::Math || s.kind == SpanKind::MathBlock;
        if (math && int(s.start) < caret && caret <= int(s.end))
            return CaretFormula{qs(s.text), s.kind == SpanKind::MathBlock, int(s.start)};
    }
    // Not closed yet: the last opener before the caret on its line, when it
    // lies in plain text (not in code, a link or a formula already closed).
    const int lineStart = text.lastIndexOf('\n', std::max(0, caret - 1)) + 1;
    int lineEnd = text.indexOf('\n', caret);
    if (lineEnd < 0) lineEnd = text.size();
    int open = -1;
    bool display = true;
    for (const QString &opener : {QStringLiteral("$$"), QStringLiteral("\\["), QStringLiteral("\\(")}) {
        const int at = caret >= 2 ? text.lastIndexOf(opener, caret - 2) : -1;
        if (at >= lineStart && at > open) {
            open = at;
            display = opener != QStringLiteral("\\(");
        }
    }
    if (open < 0 || (open > 0 && text[open - 1] == '\\')) return {};
    for (const auto &s : markup.spans)
        if (int(s.start) <= open && open < int(s.end) && s.kind != SpanKind::Text) return {};
    const QString tex = text.mid(open + 2, lineEnd - open - 2);
    if (tex.trimmed().isEmpty()) return {};
    return CaretFormula{tex, display, open};
}

MathPreview::MathPreview(QPlainTextEdit *editor, const Theme &theme, QWidget *surface)
    : QWidget(surface), editor_(editor), theme_(theme) {
    setObjectName("mathPreview");
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setFocusPolicy(Qt::NoFocus);
    hide();
    connect(editor_, &QPlainTextEdit::cursorPositionChanged, this, &MathPreview::refresh);
    connect(editor_, &QPlainTextEdit::textChanged, this, &MathPreview::refresh);
    // The editor moves with the page under it and is hidden when it closes.
    editor_->installEventFilter(this);
    if (editor_->parentWidget()) editor_->parentWidget()->installEventFilter(this);
}

void MathPreview::setActive(bool active) {
    active_ = active;
    refresh();
}

bool MathPreview::eventFilter(QObject *, QEvent *event) {
    switch (event->type()) {
    case QEvent::Move:
    case QEvent::Resize:
    case QEvent::Show:
    case QEvent::Hide:
    case QEvent::FocusIn:
    case QEvent::FocusOut:
        refresh();
        break;
    default:
        break;
    }
    return false;
}

void MathPreview::refresh() {
    const auto formula = active_ && editor_->isVisible() && editor_->hasFocus()
                             ? formulaAtCaret(editor_->toPlainText(), editor_->textCursor().position())
                             : std::nullopt;
    if (!formula) {
        drawn_ = {};
        problem_.clear();
        hide();
        return;
    }
    problem_ = texmath::problem(formula->tex, formula->display);
    if (problem_.isEmpty()) drawn_ = *formula;
    else if (drawn_.start != formula->start) drawn_ = {};  // another formula's leftovers

    const QFont font = editor_->font();
    const int pad = 8, gap = 4;
    const int room = std::max(60, parentWidget()->width() - 2 * gap - 2 * pad);
    em_ = texmath::emBeside(font);
    texmath::Box box;
    if (!drawn_.tex.isEmpty()) {
        box = texmath::extent(drawn_.tex, drawn_.display, em_);
        if (box.width > room) {
            em_ *= room / box.width;
            box = texmath::extent(drawn_.tex, drawn_.display, em_);
        }
    }
    QFont small = font;
    small.setPointSizeF(font.pointSizeF() * 0.85);
    const QFontMetrics note(small);
    const int noteWidth = problem_.isEmpty() ? 0 : std::min(room, note.horizontalAdvance(problem_));
    const int noteHeight = problem_.isEmpty() ? 0 : note.lineSpacing();
    const int formulaHeight = drawn_.tex.isEmpty() ? 0 : int(std::ceil(box.ascent + box.descent));
    const QSize size(std::max(int(std::ceil(box.width)), noteWidth) + 2 * pad,
                     formulaHeight + noteHeight + (formulaHeight && noteHeight ? gap : 0) + 2 * pad);

    // Under the caret's line, starting where the formula starts, so it does
    // not slide along with every character typed; above the line when the
    // page ends below it.
    QTextCursor start(editor_->document());
    start.setPosition(std::min(formula->start, editor_->document()->characterCount() - 1));
    const QRect caret = editor_->cursorRect();
    const QPoint below = editor_->viewport()->mapTo(parentWidget(), QPoint(editor_->cursorRect(start).left(), caret.bottom() + gap));
    const QPoint above = editor_->viewport()->mapTo(parentWidget(), QPoint(0, caret.top() - gap));
    const int x = std::clamp(below.x(), gap, std::max(gap, parentWidget()->width() - size.width() - gap));
    const int y = below.y() + size.height() <= parentWidget()->height() ? below.y() : above.y() - size.height();
    setGeometry(QRect(QPoint(x, y), size));
    show();
    raise();
    update();
}

void MathPreview::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(theme_.rule, 1));
    p.setBrush(theme_.raised);
    p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 4, 4);
    const int pad = 8, gap = 4;
    const QFont font = editor_->font();
    qreal y = pad;
    if (!drawn_.tex.isEmpty()) {
        const texmath::Box box = texmath::extent(drawn_.tex, drawn_.display, em_);
        p.setOpacity(problem_.isEmpty() ? 1.0 : 0.45);
        texmath::paint(p, QPointF(pad, y + box.ascent), drawn_.tex, drawn_.display, em_, theme_.text, font);
        p.setOpacity(1.0);
        y += std::ceil(box.ascent + box.descent) + gap;
    }
    if (!problem_.isEmpty()) {
        QFont small = font;
        small.setPointSizeF(font.pointSizeF() * 0.85);
        p.setFont(small);
        p.setPen(theme_.warn);
        const QFontMetrics note(small);
        p.drawText(QPointF(pad, y + note.ascent()), note.elidedText(problem_, Qt::ElideRight, width() - 2 * pad));
    }
}
