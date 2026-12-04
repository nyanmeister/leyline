// A tab keeps navigation state; only the two visible panes own rendered rows.
#pragma once
#include "engine.h"
#include "location.h"
#include "library.h"
#include "outline.h"
#include "rows.h"
#include "settings.h"
#include "theme.h"
#include <QNetworkAccessManager>
#include <QPointer>
#include <QWidget>
#include <memory>

class QMimeData;
class QNetworkReply;
class GraphView;
class QStackedWidget;
class QLabel;
class QLineEdit;
class QPushButton;
class BlockEditor;
class SearchPalette;
class HelpOverlay;
class AdvancedPanel;

struct ReadingState {
    QVector<Location> history;
    int cursor = -1;
    std::shared_ptr<FoldState> fold;  // shared across tabs; local overrides persist in the Library, reveals do not
    int journalsShown = 0;
    // The references view of the page last rendered (rows.h); reset on another page.
    QString referencesPage;
    ReferencesView references;
};

class Reader : public QWidget {
    Q_OBJECT
public:
    void addFirstBlock();  // the empty page's first block, which creates its file; the window's New page uses it too
    Reader(Engine &engine, const QVector<PageInfo> &pages, const Theme &theme,
           const Settings &settings, Library &library, bool right, QWidget *parent = nullptr);
    ~Reader() override;
    void bind(const std::shared_ptr<ReadingState> &state);
    std::shared_ptr<ReadingState> state() const { return state_; }
    Location location() const;
    OutlineView *outline() const { return outline_; }
    void go(const Location &loc, bool record = true);
    void back();
    void forward();
    void render(bool keepScroll = false);
    void refresh();
    void saveScroll();
    void setAssetsRoot(const QString &path);
    void applySettings(const Settings &settings);
    void openGraph();
    void focusSurface();
    void openFind();
    void openSearchPalette(const QString &query = QString());  // Ctrl+K: whole-graph search over this pane
    void openHelp();           // ?: the keys, over this pane
    void closeFind(bool rerender = true);
    void stepFind(int direction);
    void screenshot(const QString &path);
    bool finishEditing();
    bool leaveEditorSelected();  // finish editing and select the block that was edited
    QString editingPage() const;
    void setFilePeer(const QString &peer) { filePeer_=peer; }
    bool editing() const { return editor_!=nullptr; }
    std::function<bool()> beforeNavigation;
signals:
    void assetsFolderCreated();  // the first image pasted into a graph without assets/
    void navigated();
    void folded();
    void newTabRequested(const Location &loc);
    void rightRequested(const Location &loc);
    void message(const QString &text);
    void warning(const QString &text);  // a refusal or a failed save: coloured status, hazard on the title
    void sourceChanged(const QString &page);
    void draftRetained(const QString &page);
    void identitiesChanged(const QHash<QString,QString> &identities);
protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
private:
    void onLink(const QString &href, bool newTab = false);
    void onFold(const QString &foldKey, bool collapsedDefault, bool sourceFold);
    void changeTask(const QString &id, const QString &task);
    // Copy block reference / embed (asked 2026-10-22): the block's durable id, assigned and
    // saved first when it has none, then ((uuid)) or {{embed ((uuid))}} on the clipboard.
    void copyBlockReference(const QString &id, bool embed);
    FoldState &folds();
    void loadMoreJournals();
    void updateJournalAction();
    void addTodayJournal();
    void updateFind();
    void selectFind(int index);
    void startEditing(const QString &id, int caret);  // caret: source offset, -1 keeps it
    void indentSelection(bool outdent);
    void copySelection();
    void cutSelection();     // Ctrl+X on a selection: copy with ids, then remove
    void deleteSelection();  // Delete/Backspace on a selection
    void pasteSelection();   // Ctrl+V on a selection: after its last block
    void pasteAfter(const QString &id, const QString &markdown);  // the engine op + re-selection
    void warn(const QString &text);        // emit warning + the title's hazard sign
    void checkShownPages();                // the 2 s watch: re-read a shown page whose file changed outside
    bool reloadSource(const QString &page);  // re-read one page; true when the index moved
    QTimer *sourceWatch_ = nullptr;
    QHash<QString, QPair<qint64, qint64>> watched_;  // page path -> (size, mtime ms) as last seen
    bool retryingEdit_ = false;
    void removeRun(const QString &first, const QString &last, const QString &verb, bool exact);
    // After a structural edit through the graph: renames out, re-render in place, select
    // the rows now at first..last (one row when last < 0), say `note`.
    void settleStructural(const QString &page, const QHash<QString, QString> &changes, int first, int last,
                          const QString &note);
    QString storeImages(const QMimeData *mime);  // Markdown for the clipboard's images, stored in assets; empty + message on failure
    // A pasted remote image URL: fetch it, store it in assets (keeping the URL as a
    // source:: property on the block), and fall back to pasting the URL as text on any
    // failure. The fetch is async; the editor may have moved on by the time it lands.
    void downloadRemoteImage(const QString &url);
    void finishRemoteImage(QNetworkReply *reply, const QString &url, const QString &blockId);
    QString storeRemoteBytes(const QByteArray &bytes, const QString &stem, const QString &suffix);
    void revealEditorCaret();
    // The per-page "Advanced" fold (behaviour-lab B, 2026-10-29): recovery snapshots
    // and pre-block/metadata editing. Refreshed after each render for the pane's page.
    void updateAdvanced();
    void viewSnapshot(const QString &page, qint64 id);
    void exportSnapshot(const QString &page, qint64 id);
    void editPreBlock(const QString &page);  // opens the pre-block editor inside the fold
    void closePreBlock();                     // finishes and tears down that editor
    int &savedScroll(Location &loc) const;
    Engine &engine_;
    Library &library_;
    QNetworkAccessManager net_;  // remote image downloads for a pasted image URL
    QHash<QString, Location> viewTargets_;
    const QVector<PageInfo> &pages_;
    Theme theme_;
    Settings settings_;
    const bool right_;
    std::shared_ptr<ReadingState> state_;
    bool loadingJournals_ = false;
    bool rendering_ = false;
    bool suppressSourceWatch_ = false;  // the optimistic fold render skips the outside-edit watch
    quint64 revision_ = 0;
    bool revealAfterPaint_ = false;
    int revealScroll_ = 0;
    OutlineView *outline_;
    QStackedWidget *views_;
    GraphView *graph_ = nullptr;
    BlockEditor *editor_ = nullptr;
    SearchPalette *searchPalette_ = nullptr;
    HelpOverlay *help_ = nullptr;
    AdvancedPanel *advancedPanel_ = nullptr;
    BlockEditor *preBlockEditor_ = nullptr;  // the metadata editor hosted in the fold
    QString filePeer_;
    QWidget *findBar_;
    QWidget *journalActions_;
    QWidget *pageActions_;
    QLineEdit *findEdit_;
    // The Add Alias chip's field, over the chip in the outline (picked 2026-10-27).
    QLineEdit *aliasEntry_ = nullptr;
    QString aliasPage_;
    void addAliasAt(const QString &page, const QRect &where);
    void commitAlias();
    void removeAlias(const QString &page, const QString &alias);
    QLabel *findCount_;
    QPushButton *findPrevious_;
    QPushButton *findNext_;
    QVector<FindMatch> findMatches_;
    int findIndex_ = -1;
    QString findPage_, findQuery_;
};
