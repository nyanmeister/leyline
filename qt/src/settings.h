// Reading settings, persisted with QSettings; a small dialog edits them live.
#pragma once
#include <QDialog>
#include <QHash>
#include <QFont>
#include <QString>

struct Settings {
    QString fontFamily = "Source Sans 3";
    double fontSize = 12.0;
    int columnWidth = 860;
    bool smoothScrolling = true;  // wheel notches and paging glide; precise devices never do
    // dark, light, system (asked 2026-10-27) or the name of a theme's folder (theme.h).
    // Dark is the default on every desktop: a light desktop gets the built-in dark
    // palette unless this says otherwise.
    QString theme = "dark";
    // Art behind the sidebar under a theme that has some (backdrop.h): the name of one
    // of the theme's pictures or "none"; and how much of the page's colour is laid over it behind text,
    // 0 to 100 (0 leaves the outline alone to keep text readable).
    QString backdrop = "leylines";
    int textWash = 65;
    // Whether a picture that is an animation plays (asked 2026-12-13). Off, it shows
    // as its still.
    bool artMoves = true;
    bool artUnfocused = false;  // keep a visible sidebar moving when another program has focus
    // Whole-interface scale (asked 2026-10-30, "DPI + font settings"): 0 follows the
    // desktop, else a factor Qt reads once at start (QT_SCALE_FACTOR), so a change
    // relaunches Leyline on the same graph and view.
    double interfaceScale = 0;
    QString lastSource;           // the graph folder opened last; a bare start reopens it
    // Advanced options (asked 2026-10-22): each a switch with its cost spelled out in
    // AdvancedDialog. Defaults are the behaviour before the dialog existed.
    bool remoteImages = true;   // download http(s) images for previews
    bool foldsToFiles = true;   // a fold on a block's own page writes collapsed:: into the Markdown
    bool foldAccents = true;    // search, find and the page filter ignore accents
    bool outdentOnEnter = true; // Enter on an empty final child outdents one level
    bool promoteOrphans = false; // a selection reaching into a subtree takes exactly its rows; orphans move up
    bool adoptSiblings = false;  // Shift+Tab on a block with later siblings makes them its children (Logseq's default)
    // Backspace at the start of a block joins it onto the block above (Delete at the end
    // pulls the block below up), as Logseq does (asked 2026-11-04). Off is the choice for
    // a page several people edit live: one key then never rewrites two blocks at once.
    bool mergeOnBackspace = true;
    // The editor shows a block's bookkeeping lines (id::, collapsed::) as text where they
    // sit in the file, and pages list them with the other properties (asked 2026-11-04,
    // "view block attributes in-line"). Off hides them, as Logseq does.
    bool showAttributes = false;
    // How the editor groups keystrokes into one undo step (asked 2026-10-29): "word"
    // (a word at a time whatever the pace), "pause" (a burst within ~0.75 s, the
    // original behaviour), or "keystroke" (one character at a time). Local only.
    QString undoGrouping = "pause";
    bool spellCheck = true;      // the block editor underlines words the dictionary does not know
    bool mathPreview = true;     // the formula at the editor's caret is shown typeset under it
    QString spellKeyboard = "auto"; // whose key neighbours rank suggestions: auto, qwerty, norman, colemak, dvorak, workman
    int recoverySnapshots = 200; // pre-save copies per page, local to this machine
    bool traceTimings = false;  // stage timings to stderr (what LEYLINE_QT_TRACE does)
    // Rebound window keys by action id (keymap.h), QKeySequence portable text; an entry
    // with empty text unbinds the action. Absent means the default.
    QHash<QString, QString> keys;
    void load();
    void save() const;
    static void rememberSource(const QString &path);  // writes only lastSource
    QFont font() const;
};

// The Advanced options dialog: the switches above, each with a plain sentence on what
// it does and one on what it costs, and Restore defaults. Saves on every change.
class AdvancedDialog : public QDialog {
    Q_OBJECT
public:
    explicit AdvancedDialog(Settings settings, QWidget *parent = nullptr);
signals:
    void changed(const Settings &settings);
private:
    Settings settings_;
};

// The Options dialog (asked 2026-10-27, mockup A): the everyday settings beside the
// Advanced switches, on three tabs: General (text, reading, math, spelling), Theme
// and Keys. Saves on every change.
class OptionsDialog : public QDialog {
    Q_OBJECT
public:
    explicit OptionsDialog(Settings settings, QWidget *parent = nullptr);
signals:
    void changed(const Settings &settings);
    // The themes folder was read again and the theme in use is still there, perhaps
    // changed: it wants applying again. (A theme that is gone arrives as a change to dark.)
    void themesReloaded();
private:
    Settings settings_;
};
