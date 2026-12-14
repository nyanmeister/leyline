#pragma once
#include "reader.h"
#include <QHash>
#include <QShortcut>
#include <QMainWindow>
#include <QTimer>
#include <QPersistentModelIndex>
#include <QPointer>
#include <functional>
#include <memory>

class QLabel;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QPushButton;
class QSplitter;
class QToolButton;
class TabBar;
class QCloseEvent;

class Window : public QMainWindow {
    Q_OBJECT
public:
    Window(Engine &engine, const Theme &theme, Settings settings);
    void setAssetsRoot(const QString &path);
    void setSourcePath(const QString &path);
    bool reloadFiles();  // Reload files (Ctrl+R): re-open the graph, apply deletion records, rebuild the lists
    void go(const Location &loc, bool record = true);
    OutlineView *outline() const { return primary_->outline(); }
    void screenshot(const QString &path);
    void scrollToReferences();
    void toggleSidebar();
    void openGraph();
    void openFind();
    void setFilePeer(const QString &peer);
    void newPage(const QString &name = {});  // the + beside Pages and Ctrl+N; asks when no name is given
    void openOptions();   // the Options dialog (sidebar button, Ctrl+,)
    void openAdvanced();  // the Advanced options dialog
    Location location() const { return primary_->location(); }  // what the primary pane shows
    // A new window over the same engine, graph and location, built under the palette that
    // applyPalette sets: how a theme change applies without a restart (asked 2026-10-27).
    // Open editors are finished first; when one cannot be (a failed save), nothing is
    // applied, the status line says so and the result is null. The caller shows the new
    // window and closes this one.
    Window *rebuilt(const std::function<void()> &applyPalette);
    QString sourcePath() const { return sourcePath_; }
    bool finishEditors();
    // The whole session as JSON for a relaunch (asked 2026-11-01: a relaunch kept only the
    // edited page): every tab's history and cursor in bar order, the current tab, the right
    // pane's tab, the window's physical geometry (logical sizes differ across scales).
    QJsonObject sessionState() const;
    void restoreSession(const QJsonObject &session);
    int tabCount() const;
    void applySettings(const Settings &settings);  // every Options/Advanced change lands here
    // A lab renderer returns true when it takes over animation from the PNG player.
    void setBackdropRenderer(std::function<bool(const Settings &)> renderer);
signals:
    void themeChanged(const QString &theme);  // after the new theme setting is saved, or its folder read again
    void relaunchRequested();                 // a setting Qt reads only at start changed (interface scale)
protected:
    void resizeEvent(QResizeEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;
    void closeEvent(QCloseEvent *event) override;
private:
    void scheduleDraftRetry();
    void retryDrafts();
    bool refusalExplained_ = false;  // the refused-write dialog, once per window
    QTimer *draftRetry_ = nullptr;
    void refreshPages();
    void filterPages(const QString &text);
    void openSourceFolder();
    void newGraph();
    void openSourceAt(const QString &path);  // switch to another graph folder
    void updateTitleRow();      // the graph name, or the Ctrl+K offer while the filter has text
    void handOffToPalette();    // the filter's text goes to the Ctrl+K palette; the filter clears
    // The sidebar list under the title shows one of these in place of the others. Pages
    // is the default; the graph name opens Graphs (mockup D); Recent and Pinned replace
    // the page list the same way their buttons are pressed (streamline, 2026-10-28).
    enum class ListMode { Pages, Graphs, Recent, Pinned };
    void showList(ListMode mode);
    bool listOverlay() const { return listMode_ != ListMode::Pages; }  // a non-Pages list is up
    void chooseGraph(QListWidgetItem *item);
    void openLibraryItem(QListWidgetItem *item);  // a Recent/Pinned row: open it, back to Pages
    void fillLibraryList(const QString &filter);  // libraryRows_ -> libraryList_, by listMode_
    void setSidebarVisible(bool visible);
    Reader *activeReader() const;
    int addTab(const Location &location, bool activate = false);
    int addTab(const std::shared_ptr<ReadingState> &state, bool activate);
    void selectTab(int index);
    void closeTab(int index);
    void reopenClosedTab();  // Ctrl+Shift+T: the last closed tab, history and all
    void toggleSecondary(int index);
    void updateTabs();
    void onNavigation(Reader *reader);
    void rememberView(const Location &location);
    void refreshLibraryViews(Location::Kind kind);
    void adoptLocalPins();
    QString tabTitle(const ReadingState &state) const;
    int tabId(int index) const;
    void sourceUpdated(const QString &page);
    void pageMenu(const QString &path, const QPoint &position);
    void trashPage(const PageInfo &page);
    // Page lifecycle (asked 2026-11-04): records other machines wrote arrive with the graph's
    // sync; apply them on open, on Reload, and when the records folder changes (checked
    // every 30 s). A removed page leaves the lists; a conflict is announced and shown on
    // the page until the user keeps or trashes it.
    void reconcileLifecycle(bool announce);
    void openRecycleDialog();
    QTimer *lifecycleWatch_ = nullptr;
    QString lifecycleNote_;        // what the last reconcile did, re-shown after a reload's own status
    bool reloading_ = false;       // inside reloadFiles, which reconciles early itself
    bool lifecycleWarn_ = false;
    Engine &engine_;
    Theme theme_;
    Settings settings_;
    Library library_;
    std::shared_ptr<FoldState> folds_ = std::make_shared<FoldState>();  // one per window, from the Library
    QVector<PageInfo> pages_;
    QHash<int, std::shared_ptr<ReadingState>> tabs_;
    QHash<QString, QShortcut *> shortcuts_;  // by keymap.h action id; applyKeys() sets their keys
    void bindKey(const QString &id, const std::function<void()> &action);
    void applyKeys();
    std::function<bool(const Settings &)> backdropRenderer_;
    void applyBackdrop(bool reload = true);
    void styleNav();
    QString rowFill(const QColor &colour) const;
    QString selectionFill() const;
    QVector<std::shared_ptr<ReadingState>> closedTabs_;  // newest last, ten at most
    int nextTab_ = 1;
    int secondaryId_ = -1;
    bool sidebarManual_ = false;
    QString sourcePath_;
    QString recordedGraph_;  // the folder last written to the library's graphs table
    QLineEdit *search_;
    QListWidget *pageList_;
    QListWidget *graphList_;
    QListWidget *libraryList_;         // Recent or Pinned rows, shown by listMode_
    ListMode listMode_ = ListMode::Pages;
    QVector<GraphRecord> graphRows_;   // read when the Graphs list opens
    QVector<Location> libraryRows_;    // read when the Recent/Pinned list opens
    QPersistentModelIndex middlePage_;
    QLabel *status_;
    void showStatus(const QString &text, bool warning = false);  // warnings in theme_.warn, else muted
    QPushButton *graphButton_, *journalsButton_, *recentButton_, *pinnedButton_;
    QToolButton *pinCurrent_, *pagesButton_;
    QLineEdit *newPageEntry_ = nullptr;  // the New Page name field above the list, hidden until asked
    QHash<QString, QStringList> aliases_;  // page path -> alias:: names, so the filter finds Krow by Crow
    QLabel *newPageHint_ = nullptr;
    void hideNewPageEntry();
    QLabel *graphName_;
    QPushButton *reloadButton_;
    QPushButton *optionsButton_;
    QPushButton *advancedButton_;
    QPointer<QDialog> settingsDialog_;  // Options or Advanced: one open at a time, so neither saves a stale copy
    QString assetsRoot_, filePeer_;     // carried into a rebuilt window
    class Sidebar *sidebar_;
    QToolButton *sidebarToggle_;
    TabBar *tabBar_;
    QSplitter *panes_;
    Reader *primary_;
    Reader *secondary_;
};
