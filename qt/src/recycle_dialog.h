#pragma once
// The graph's recycle folder and its unused assets, in one dialog (asked 2026-11-04):
// what Trash moved to logseq/.recycle can come back with Restore, and assets/ files no
// page mentions can go there with Move to recycle. Both go through the engine's
// lifecycle records, so the other machines follow on their next sync.
#include "engine.h"
#include <QDialog>

class QListWidget;
class QPushButton;
class QLabel;

class RecycleDialog : public QDialog {
    Q_OBJECT
  public:
    explicit RecycleDialog(Engine &engine, QWidget *parent = nullptr);
    void reload();

  signals:
    void changed();  // something was restored or recycled: the window refreshes its lists

  private:
    void restoreSelected();
    void recycleChecked();
    Engine &engine_;
    QListWidget *recycled_ = nullptr;
    QListWidget *assets_ = nullptr;
    QPushButton *restore_ = nullptr;
    QPushButton *recycle_ = nullptr;
    QLabel *status_ = nullptr;
};
