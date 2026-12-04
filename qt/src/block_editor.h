#pragma once
#include "completer.h"
#include "engine.h"
#include "theme.h"
#include <QHash>
#include <QPointer>
#include <QTimer>
#include <QWidget>
#include <functional>
#include <limits>
#include <optional>

class QPlainTextEdit;
class QMimeData;
class QLabel;
class QKeyEvent;

class QContextMenuEvent;
class SpellHighlighter;
class MathPreview;

class BlockEditor : public QWidget {
    Q_OBJECT
  public:
    BlockEditor(Engine &engine, const QString &id, const QString &database, const QString &peer,
                const QFont &font, const Theme &theme, QWidget *parent = nullptr,
                bool showAttributes = false);  // the engine's view shows id::/collapsed:: lines as text
    ~BlockEditor() override;
    void setOutdentOnEnter(bool enabled) { outdentOnEnter_ = enabled; }
    void setAdoptSiblings(bool enabled) { adoptSiblings_ = enabled; }
    // Whether this block is shown folded with children hidden, asked at each Enter: a
    // split at the end of a folded parent lands a sibling below its subtree (asked
    // 2026-10-30), where an open parent gets a first child.
    void setFoldedQuery(std::function<bool()> query) { folded_ = std::move(query); }
    void setSpellCheck(bool enabled);  // a red underline under unknown words; right-click one for spellings
    void setUndoGrouping(const QString &mode);  // how keystrokes coalesce into one undo: "word" | "pause" | "keystroke"
    void setRemoteImages(bool enabled) { remoteImages_ = enabled; }  // download a pasted remote image URL into assets
    void setMathPreview(bool enabled);  // the formula at the caret, typeset under it while it is typed
    bool valid() const { return bool(model_); }
    QString error() const { return error_; }
    QString blockId() const { return id_; }
    QString page() const { return page_; }
    QHash<QString, QString> remappings() const { return remappings_; }
    bool finish();
    int desiredHeight() const;
    // Focus the text; caret >= 0 places the caret at that source offset
    // (caretAtEnd for the end of the text), -1 leaves it where it is.
    static constexpr int caretAtEnd = std::numeric_limits<int>::max();
    void focusText(int caret = -1);
    void insertAtCaret(const QString &text);  // as a paste would: one edit, through the normal change path
    // A downloaded remote image: ![](../assets/..) at the caret and a trailing `source:: <url>`
    // property line (its own line, or trailing text would merge into the value). One undo step.
    void insertImageWithSource(const QString &imageMarkdown, const QString &sourceUrl);
    void showStatus(const QString &text);  // let the reader show "Downloading image…" while a fetch runs
    QWidget *marginWidget() const { return margin_; }
    void undo(bool redo = false);
    void removeEmpty(bool backwards, const QString &target);
    // Backspace at the start / Delete at the end against the visible neighbour `other`
    // above (`backwards`) or below: the engine removes an empty leaf there (caret kept),
    // or joins the two blocks as Logseq does when `join` allows (asked 2026-11-04): the
    // editor lands on the keeper with the caret at the seam. Refused with a message when
    // both blocks have children; nothing happens when neither case applies.
    void pull(const QString &other, bool backwards, bool join);
    void enterFromEdge(bool fromBelow, qreal globalX);
    QRect caretRectIn(QWidget *parent);
    // The first non-blank line is a bullet: "- " after optional indentation.
    static bool looksLikeBlocks(const QString &text) {
        for (const QString &line : text.split('\n')) {
            const QString bare = line.trimmed();
            if (bare.isEmpty()) continue;
            return bare == QStringLiteral("-") || bare.startsWith(QStringLiteral("- "));
        }
        return false;
    }

  signals:
    void changed(const QString &page);
    void blockChanged(const QString &id);
    void doneRequested();
    void heightChanged();
    void message(const QString &text);
    // The editor closed with its draft kept but the file not written (the window retries).
    void draftRetained(const QString &page);
    void revealRequested();
    void removeEmptyRequested(bool backwards);
    // Ctrl+V with block Markdown on the clipboard: the reader pastes blocks
    // after this one (into it when empty) instead of text into it.
    void pasteBlocksRequested(const QString &markdown);
    void pasteImageRequested(const QMimeData *mime);  // image data or image files on the clipboard; valid during the call
    void pasteRemoteImageRequested(const QString &url);  // a remote image URL to download into assets (reader does the fetch)
    // Shift+Up on the first line (Shift+Down on the last) with the whole text
    // already selected: the reader leaves the editor and grows a block
    // selection that way (asked 2026-10-21, as Logseq does).
    void extendSelectionRequested(bool backwards);
    // A left drag that left the text above or below it: block selection from
    // this block to the row under globalPos.
    void dragSelectRequested(const QPoint &globalPos);
    // Backspace at the start or Delete at the end of a non-empty block: the
    // Reader removes the adjacent block if it is empty (asked 2026-10-20).
    void removeEmptyNeighborRequested(bool backwards);
    void verticalRequested(bool backwards, qreal globalX);
    // Left at the start or Right at the end of the text: continue in the neighbor.
    void horizontalRequested(bool backwards);
    void identitiesChanged(const QHash<QString, QString> &identities);

  protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    bool spellMenu(QContextMenuEvent *event);  // on a misspelled word: spellings, learn, then the usual menu
    SpellHighlighter *spell_ = nullptr;

  private:
    void poll();
    void save();
    void addBlock();
    void splitBlock();
    void indentBlock(bool outdent);
    void applyAction(int caret);
    void applyText(const QString &text, int caret = -1, int anchor = -1);
    void updateHeight();
    void resizeToContent();
    void setStatus(const QString &text);
    void requestCaretReveal();
    QVector<PageName> pageNames() const;
    bool wrapSelection(const QKeyEvent *key);
    bool emphasize(const QKeyEvent *key);  // Ctrl+B / Ctrl+I
    TagCompleter *completer_ = nullptr;
    Engine &engine_;
    std::unique_ptr<rust::Box<leyline::Editor>> model_;
    QString id_, page_, known_, error_;
    QHash<QString, QString> remappings_;
    QPlainTextEdit *text_ = nullptr;
    QLabel *status_ = nullptr;
    QPointer<QWidget> margin_;
    QPointer<MathPreview> preview_;  // a child of the surface the editor lies on, like margin_
    QTimer autosave_, poller_;
    bool applying_ = false, composing_ = false, heightQueued_ = false;
    bool outdentOnEnter_ = true;
    bool adoptSiblings_ = false;
    std::function<bool()> folded_;
    bool remoteImages_ = true;   // download a pasted remote image URL into assets (the "Fetch remote images" option)
    bool dragLeft_ = false;  // a left drag already left the text; see dragSelectRequested
    bool separateEdit_ = false;
    bool preBlock_ = false;  // editing a page's bare pre-block (no bullet structure): Tab,
                             // Enter-as-split and neighbour-merge are suppressed, so Enter
                             // inserts a newline and the text saves through the normal splice.
    bool revealQueued_ = false;
    int height_ = 0, minHeight_ = 0;
    std::optional<qreal> verticalGoal_;
};
