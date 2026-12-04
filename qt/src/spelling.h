// Spell-checking for the block editor (asked 2026-10-23): hunspell with the system
// dictionary for the user's locale, a personal word list beside the library, and a
// highlighter that underlines what neither knows while leaving page references, tags,
// block references, code, links and property lines alone. Built without hunspell
// (no pkg-config module at configure time), every word is known.
#pragma once
#include <QHash>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QSyntaxHighlighter>
#include <memory>

class Hunspell;

class Spelling {
  public:
    static Spelling &instance();  // the dictionary loads once per process
    ~Spelling();
    bool available() const { return bool(hunspell_); }
    QString language() const { return language_; }
    QString dictionary() const { return stem_; }  // the loaded dictionary's path without extension; empty when none
    bool knows(const QString &word);
    QStringList suggest(const QString &word);
    void learn(const QString &word);  // into the personal list, kept across runs
    // Where the personal list lives: <data>/leyline/spelling-<language>.txt, one word a line.
    static QString personalListPath(const QString &language);
    // The word of the text at `pos`, or empty when that is not inside a checkable word.
    // A checkable word is letters (apostrophes inside), outside [[ ]], (( )), `code`,
    // #tags, URLs and key:: value lines, with no digits.
    static QString wordAt(const QString &text, int pos, int *start, int *length);
    // Every checkable word of the text as (start, length) pairs.
    static QList<std::pair<int, int>> words(const QString &text);

    // Keyboard layout for suggestion ranking (asked 2026-10-27): hunspell ranks a
    // neighbouring-key slip first, from the affix file's KEY rows (QWERTY when absent).
    // `setting` is auto, qwerty, norman, colemak, dvorak or workman; a dictionary
    // already loaded is reloaded with it. Takes effect for the first load when called
    // before instance().
    static void setKeyboard(const QString &setting);
    QString keyboard() const { return keyboard_; }  // the resolved layout in use
    // auto: the X11 variant from `setxkbmap -query` on xcb, the layout's name on
    // Windows, else qwerty; an unknown name is qwerty too.
    static QString resolveKeyboard(const QString &setting, const QString &platform);
    // The affix file to load for `layout`: the system one for qwerty, otherwise
    // <data>/leyline/hunspell/<language>-<layout>.aff, the system file with its KEY
    // line set to the layout's rows, written only when its content would change.
    static QString keyboardAffix(const QString &systemAffix, const QString &language, const QString &layout);

  private:
    Spelling();
    void load();
    QString stem_;      // the system dictionary, path without extension
    QString keyboard_;
    std::unique_ptr<Hunspell> hunspell_;
    bool latin1_ = false;  // the dictionary's encoding; UTF-8 otherwise
    QString language_;
    QHash<QString, bool> cache_;
    QSet<QString> personal_;
};

class SpellHighlighter : public QSyntaxHighlighter {
    Q_OBJECT
  public:
    explicit SpellHighlighter(QTextDocument *document);

  protected:
    void highlightBlock(const QString &text) override;
};
