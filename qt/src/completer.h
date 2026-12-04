// Tag/page-reference completion for a QPlainTextEdit: the popup under the caret
// that opens on '#', '#[[' or '[['. Chosen in the behaviour lab (round 1,
// 2026-10-21, option B): a bare '#' keeps matching across spaces while some
// page still matches, accepting a spaced name writes #[[Name]], Enter or Tab
// accepts. The variant struct stays so the lab (qt/lab) can show rivals.
#pragma once
#include <QObject>
#include <QString>
#include <QVector>
#include <functional>

class QPlainTextEdit;
class QListWidget;

struct PageName {
    QString name;
    int refs = 0; // how often the graph references the page, for ranking
    bool empty = false; // no blocks: listed after every page with content
    QString target; // an alias: the page it opens, shown as "name → target"
};

struct CompleterVariant {
    bool spaceInBareTag = true; // "#Lyza B" keeps matching while some page still matches
    bool enterAccepts = true;
    bool tabAccepts = true;
    bool rankByRefs = false; // within a tier, most-referenced first; otherwise alphabetical
};

class TagCompleter : public QObject {
    Q_OBJECT
  public:
    using Names = std::function<QVector<PageName>()>;
    // `names` is called once, on the first trigger: an edit that never types a
    // '#' never pays for the page list.
    TagCompleter(QPlainTextEdit *edit, Names names, CompleterVariant variant = {},
                 QObject *parent = nullptr);
    // The popup is a child of the window, not of this object: it goes with the completer.
    ~TagCompleter() override;
    bool eventFilter(QObject *watched, QEvent *event) override;
    bool popupVisible() const;
    // Look for a trigger as typing would: for an edit the owner made itself
    // and then placed the caret or selection after (a wrapped selection).
    void retrigger();

  signals:
    // Emitted just before an accepted name replaces the typed trigger, so the
    // owner can mark an undo boundary: the completion is its own step.
    void accepting();

  private:
    enum Kind { None, Hash, Bracket, HashBracket };
    struct Context {
        Kind kind = None;
        int start = 0; // source offset of the trigger ('#' or '[[')
        QString query;
    };
    Context context() const;
    void refresh(bool fromTyping);
    void accept();
    void move(int delta);
    void hide();
    void place();

    QPlainTextEdit *edit_;
    Names loader_;
    QVector<PageName> names_;
    bool loaded_ = false;
    CompleterVariant variant_;
    QListWidget *popup_;
    Context ctx_;
    bool applying_ = false;
};
