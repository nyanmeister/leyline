// The body of a page's "Advanced" fold (behaviour-lab round 2, pick B, 2026-10-29):
// recovered text the durability layer kept after an outside writer replaced the source
// mid-edit (engine 0.7.26), and a launcher for editing the page's pre-block / metadata.
// The content is one widget; OutlineView folds it inline under the title (option B) and
// reserves its height. The panel owns no engine state: it is told a page's snapshot ids
// and whether the page has an editable pre-block, and emits what the reader should do.
#pragma once
#include "theme.h"
#include <QVector>
#include <QWidget>
class QVBoxLayout;

class AdvancedPanel : public QWidget {
    Q_OBJECT
public:
    explicit AdvancedPanel(const Theme &theme, QWidget *parent = nullptr);
    // Point the panel at a page: its protected recovery snapshot ids (oldest first,
    // empty when none) and whether the page currently has an editable pre-block. The
    // panel is only shown for pages where at least one of those is true (available()).
    void setPage(const QString &page, const QVector<qint64> &snapshots, bool hasPreBlock);
    QString page() const { return page_; }
    QVector<qint64> snapshots() const { return snapshots_; }
    bool hasPreBlock() const { return hasPreBlock_; }
    bool available() const { return !snapshots_.isEmpty() || hasPreBlock_; }
    // The metadata editor lives inside the fold (asked 2026-10-29): the reader mounts a
    // BlockEditor on the page's pre-block into metadataHost() and calls this with true,
    // which hides the launcher and reveals the host + a Done button; false restores it.
    QWidget *metadataHost() const { return metadataHost_; }
    void setMetadataEditing(bool on);

signals:
    void viewSnapshotRequested(const QString &page, qint64 id);
    void exportSnapshotRequested(const QString &page, qint64 id);
    void editPreBlockRequested(const QString &page);
    void metadataDoneRequested();

private:
    void rebuild();
    Theme theme_;
    QString page_;
    QVector<qint64> snapshots_;
    bool hasPreBlock_ = false;
    QVBoxLayout *root_ = nullptr;
    // Rebuilt each setPage(); the metadata editor mounts into metadataHost_ and the
    // launcher row is hidden while editing. Both are owned by the layout.
    QWidget *metadataLauncher_ = nullptr;
    QWidget *metadataEditArea_ = nullptr;
    QWidget *metadataHost_ = nullptr;
};
