// Starting without a graph: the graph chooser that opens or creates one, and the
// folder a new graph gets. Asked 2026-10-21 so a Windows user can double-click
// the exe and attach to an existing Logseq graph or make a new one; the chooser
// replaced the plain welcome window on 2026-10-27.
#pragma once
#include "library.h"
#include <QDialog>
#include <QFont>
#include <QString>
#include <functional>

class QContextMenuEvent;
class QLabel;
class QLineEdit;
class QListWidget;

// Where new graphs go by default: ~/Documents/Logseq if it exists, else Documents; on
// Windows the profile's Leyline folder, outside Controlled folder access's protected set.
QString defaultGraphParent();

// A folder that refuses writes (asked 2026-11-01: a Windows 10 laptop's Documents under
// Controlled folder access answered every open with "Access is denied (os error 5)" and
// nothing said why). Opening a graph writes its marker and every save replaces a page
// file, so the folder has to take a write from this very process.
// writeProbe: makes and removes a file in `dir`; empty when that worked, else why not.
QString writeProbe(const QString &dir);
// Whether an error from the engine or Qt is the platform refusing a write.
bool isRefusedWrite(const QString &error);
// The refusal with what to do about it: on Windows the Controlled folder access steps
// and a folder outside the protected ones; elsewhere the folder's permissions.
QString explainRefusedWrite(const QString &path, const QString &error);
// A report of what the folder lets this process do (leyline-qt --probe DIR; asked
// 2026-11-01 for a Windows machine that refused Documents): one line per step of the
// save sequence (create, write, rename over, subfolder), the folder's attributes, and on
// Windows the registered antivirus products. For pasting into a support thread.
QString probeFolderReport(const QString &dir);

// Creates parent/name with pages/, journals/ and a minimal logseq/config.edn
// that Logseq merges with its defaults. Returns the folder, or empty with the
// reason in *error (a name the file-name rules refuse, an existing non-empty
// folder, a failed write).
QString createGraph(const QString &parent, const QString &name, QString *error);

// Name and location fields for a new graph, with the folder it will make and why not.
// The setup wizard's Name and folder page (setup_wizard.h).
class NewGraphForm : public QWidget {
    Q_OBJECT
  public:
    explicit NewGraphForm(QWidget *parent = nullptr);
    QString name() const;
    QString location() const;
    void setName(const QString &name);
    void setLocation(const QString &location);
    QString create();  // the new folder, or empty with the reason shown
    void focusName();

  signals:
    void changed();  // either field

  private:
    void preview();
    QLineEdit *name_ = nullptr, *location_ = nullptr;
    QLabel *preview_ = nullptr, *error_ = nullptr;
    QString probedLocation_, probeMessage_;  // the last folder probed and its refusal, if any
};

// One row per graph in a list: name over path and counts, the last open at the right
// (compact: name over counts and the last open, for the sidebar). A graph whose folder
// is gone is listed but cannot be selected. Qt::UserRole holds the path.
void fillGraphList(QListWidget *list, const QVector<GraphRecord> &graphs, bool compact, const QString &filter = {});

// The first thing a bare start shows when a graph has been opened before (mockup B,
// picked 2026-10-27): the graphs opened before, newest first, Enter opening the
// selected one. With none, main shows the SetupWizard instead (setup_wizard.h).
// tryOpen(path) returns an error or empty; on empty the dialog accepts with path().
class GraphChooser : public QDialog {
    Q_OBJECT
  public:
    GraphChooser(const QVector<GraphRecord> &graphs, const QString &preselect,
                 std::function<QString(const QString &)> tryOpen, const QFont &font = QFont(),
                 QWidget *parent = nullptr);
    QString path() const { return path_; }
    void setMessage(const QString &text);
    void attempt(const QString &path);  // what every way of choosing does once a folder is known
    void openSelected();
    void openFolder();
    void newGraph();  // the setup wizard from Name and folder; accepts with the graph it made
    void forgetSelected();  // drops the selected row; the owner forgets the record (asked 2026-10-27)

  signals:
    void forgotten(const QString &path);

  protected:
    void contextMenuEvent(QContextMenuEvent *event) override;

  private:
    std::function<QString(const QString &)> tryOpen_;
    QListWidget *list_ = nullptr;
    QLabel *message_ = nullptr;
    QString path_;
};
