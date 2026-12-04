#include "help_overlay.h"
#include "keymap.h"
#include "settings.h"
#include <QKeyEvent>
#include <QLabel>
#include <QVBoxLayout>

namespace {
// Keep in step with qt/README.md's Keys line and docs/file-editing.md.
const char *const kHelp = R"(
<table cellspacing='0' cellpadding='3' style='width:100%'>
<tr><td colspan='2' style='color:%MUTED%;letter-spacing:1px;font-size:small'>READING</td></tr>
<tr><td><b>%K:search%</b></td><td>search every page and block (palette over the page; accents do not matter: cafe finds café) &nbsp;·&nbsp; <b>Middle click</b> / <b>Ctrl+Enter</b> opens a result in a new tab &nbsp;·&nbsp; <b>Shift+Enter</b> every hit as a page</td></tr>
<tr><td><b>%K:find%</b></td><td>find in this page or the journals, accents ignored &nbsp;·&nbsp; <b>%K:findNext%</b> / <b>%K:findPrevious%</b> next / previous &nbsp;·&nbsp; <b>All pages</b> hands the text to %K:search%</td></tr>
<tr><td><b>%K:journals%</b> &nbsp; <b>%K:graph%</b></td><td>journals &nbsp;·&nbsp; page graph (local graph on a page)</td></tr>
<tr><td><b>%K:newTab%</b> &nbsp; <b>%K:closeTab%</b> &nbsp; <b>%K:reopenTab%</b></td><td>new tab on the journals &nbsp;·&nbsp; close this tab &nbsp;·&nbsp; reopen the last closed tab</td></tr>
<tr><td><b>%K:back%</b> / <b>%K:forward%</b></td><td>history back / forward &nbsp;·&nbsp; <b>Backspace</b> / <b>Shift+Backspace</b> on the page do the same</td></tr>
<tr><td><b>%K:sidebar%</b> &nbsp; <b>%K:options%</b> &nbsp; <b>%K:reload%</b></td><td>sidebar &nbsp;·&nbsp; options &nbsp;·&nbsp; reload the source files</td></tr>
<tr><td><b>Middle click</b></td><td>open a link in a new tab &nbsp;·&nbsp; click a bullet to fold</td></tr>
<tr><td><b>Right click</b> a block</td><td>copy a reference ((…)) or an embed of it, to paste into any block; the id is written to the file once</td></tr>
<tr><td colspan='2' style='color:%MUTED%;letter-spacing:1px;font-size:small;padding-top:8px'>EDITING (click a block)</td></tr>
<tr><td><b>Enter</b> &nbsp; <b>Shift+Enter</b></td><td>split the block &nbsp;·&nbsp; new line inside it &nbsp;·&nbsp; <b>Ctrl+Enter</b> adds a sibling</td></tr>
<tr><td><b>Tab</b> / <b>Shift+Tab</b></td><td>indent / outdent the block with its children</td></tr>
<tr><td><b>Ctrl+B</b> &nbsp; <b>Ctrl+I</b></td><td>bold &nbsp;·&nbsp; italic, around the selection or the caret; again takes them off</td></tr>
<tr><td><b>#</b> &nbsp; <b>#[[</b> &nbsp; <b>[[</b></td><td>page completion as you type; a bare # keeps matching across spaces</td></tr>
<tr><td><b>Backspace</b> in an empty block</td><td>removes it; an empty parent's children move up into its place</td></tr>
<tr><td><b>Ctrl+Z</b> &nbsp; <b>Ctrl+Y</b> &nbsp; <b>Ctrl+S</b></td><td>undo &nbsp;·&nbsp; redo &nbsp;·&nbsp; save now (it autosaves)</td></tr>
<tr><td><b>Esc</b></td><td>leave the text, as a click out in the page margin does &nbsp;·&nbsp; <b>Shift+↑</b> / <b>Shift+↓</b> at the edge take the whole text, then the block and its neighbour</td></tr>
<tr><td colspan='2' style='color:%MUTED%;letter-spacing:1px;font-size:small;padding-top:8px'>SELECTED BLOCKS</td></tr>
<tr><td><b>Shift+↑</b> / <b>Shift+↓</b> &nbsp; <b>Shift+click</b> &nbsp; <b>drag</b></td><td>extend the selection (a drag across blocks starts one) &nbsp;·&nbsp; <b>↑</b> / <b>↓</b> leave it for the end of the block above / the start of the one below</td></tr>
<tr><td><b>Tab</b> / <b>Shift+Tab</b></td><td>move the selected run in / out, as one undo step</td></tr>
<tr><td><b>Ctrl+C</b> &nbsp; <b>Ctrl+X</b> &nbsp; <b>Delete</b></td><td>copy &nbsp;·&nbsp; cut &nbsp;·&nbsp; remove the selected blocks with their subtrees</td></tr>
<tr><td><b>Ctrl+V</b></td><td>paste blocks after the selection (in an editor: after that block, into it when empty)</td></tr>
<tr><td><b>Esc</b> or a click</td><td>clear the selection</td></tr>
<tr><td colspan='2' style='color:%MUTED%;padding-top:10px'><b>?</b> or the <b>Help</b> button shows this &nbsp;·&nbsp; <b>%K:quit%</b> quits</td></tr>
</table>)";
}  // namespace

HelpOverlay::HelpOverlay(const QFont &font, const Theme &theme, const Settings &settings, QWidget *parent) : QFrame(parent) {
    setObjectName("helpOverlay");
    setFrameShape(QFrame::StyledPanel);
    setAutoFillBackground(true);
    setFocusPolicy(Qt::StrongFocus);
    QPalette pal = palette();
    pal.setColor(QPalette::Window, theme.embed);
    setPalette(pal);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(16, 12, 16, 12);
    // %K:id% is the action's current key (keymap.h): the overlay follows the Keys tab.
    QString html = QString::fromUtf8(kHelp).replace(QStringLiteral("%MUTED%"), theme.muted.name());
    for (const KeyAction &a : keyActions()) {
        const QKeySequence key = keyFor(settings, QString::fromUtf8(a.id));
        html.replace(QStringLiteral("%K:") + QLatin1String(a.id) + QLatin1Char('%'),
                     key.isEmpty() ? QStringLiteral("(unbound)") : key.toString(QKeySequence::NativeText).toHtmlEscaped());
    }
    auto *text = new QLabel(html);
    text->setFont(font);
    text->setWordWrap(true);
    text->setTextFormat(Qt::RichText);
    layout->addWidget(text);
    wanted_ = text->sizeHint().height() + 24;
    hide();
}

void HelpOverlay::place(const QRect &over) {
    const int w = std::min(over.width() - 40, 720);
    const int h = std::min(over.height() - 48, std::max(wanted_, 200));
    setGeometry(over.left() + (over.width() - w) / 2, over.top() + 24, std::max(w, 240), h);
}

void HelpOverlay::open() {
    show();
    raise();
    setFocus();
}

bool HelpOverlay::event(QEvent *event) {
    if (event->type() == QEvent::ShortcutOverride) {
        auto *key = static_cast<QKeyEvent *>(event);
        if (key->key() == Qt::Key_Escape || key->key() == Qt::Key_Question) {
            event->accept();
            return true;
        }
    }
    return QFrame::event(event);
}

void HelpOverlay::keyPressEvent(QKeyEvent *event) {
    if (event->key() == Qt::Key_Escape || event->key() == Qt::Key_Question || event->text() == QStringLiteral("?")) {
        hide();
        event->accept();
        return;
    }
    QFrame::keyPressEvent(event);
}

void HelpOverlay::mousePressEvent(QMouseEvent *) { hide(); }

void HelpOverlay::focusOutEvent(QFocusEvent *event) {
    QFrame::focusOutEvent(event);
    hide();
}
