#include "advanced_panel.h"
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>

namespace {
QString hex(const QColor &c) { return c.name(QColor::HexRgb); }

// A small flat button in the panel. `accent` gives it the blue link treatment
// (the primary action); otherwise a quiet surface button. Matches the lab's btn().
QPushButton *button(const QString &text, const Theme &t, bool accent = false) {
    auto *b = new QPushButton(text);
    b->setCursor(Qt::PointingHandCursor);
    if (accent)
        b->setStyleSheet(QString("QPushButton{color:%1;background:%2;border:1px solid %3;"
                                 "border-radius:5px;padding:4px 12px;}QPushButton:hover{background:%4;}")
                             .arg(hex(t.link), hex(t.refBg), hex(t.link.darker(130)), hex(t.refBg.lighter(120))));
    else
        b->setStyleSheet(QString("QPushButton{color:%1;background:%2;border:1px solid %3;"
                                 "border-radius:5px;padding:4px 12px;}QPushButton:hover{background:%4;}")
                             .arg(hex(t.text), hex(t.surface.lighter(130)), hex(t.rule), hex(t.surface.lighter(160))));
    return b;
}
} // namespace

AdvancedPanel::AdvancedPanel(const Theme &theme, QWidget *parent)
    : QWidget(parent), theme_(theme) {
    root_ = new QVBoxLayout(this);
    root_->setContentsMargins(16, 14, 16, 14);
    root_->setSpacing(6);
}

void AdvancedPanel::setPage(const QString &page, const QVector<qint64> &snapshots, bool hasPreBlock) {
    page_ = page;
    snapshots_ = snapshots;
    hasPreBlock_ = hasPreBlock;
    rebuild();
}

void AdvancedPanel::rebuild() {
    // Clear the previous page's widgets. The layout outlives the rebuild.
    QLayoutItem *item;
    while ((item = root_->takeAt(0))) {
        if (QWidget *w = item->widget()) w->deleteLater();
        if (QLayout *l = item->layout()) {
            QLayoutItem *inner;
            while ((inner = l->takeAt(0)))
                if (QWidget *iw = inner->widget()) { iw->deleteLater(); delete inner; }
            delete l;
        }
        delete item;
    }

    const Theme &t = theme_;
    auto head = [&](const QString &s, const QColor &c) {
        auto *l = new QLabel(s);
        l->setStyleSheet(QString("color:%1;font-weight:bold;font-size:15px;").arg(hex(c)));
        return l;
    };
    auto help = [&](const QString &s) {
        auto *l = new QLabel(s);
        l->setWordWrap(true);
        l->setStyleSheet(QString("color:%1;font-style:italic;font-size:12px;").arg(hex(t.muted)));
        return l;
    };

    // --- Recovered text ---
    root_->addWidget(head("Recovered text", snapshots_.isEmpty() ? t.muted : t.warn));
    if (snapshots_.isEmpty()) {
        root_->addWidget(help("No recovered text was kept for this page. Text shows here only "
                              "after an outside change removed something you had typed."));
    } else {
        auto *box = new QFrame;
        box->setObjectName("recoveryBox");
        // Scope the rule to the object name: QLabel is a QFrame subclass, so a bare
        // QFrame{...} rule would repaint the gold border on every inner label.
        box->setStyleSheet(QString("QFrame#recoveryBox{background:%1;border:1px solid %2;border-radius:7px;}")
                               .arg(hex(t.goldBg), hex(t.goldEdge.darker(140))));
        auto *bv = new QVBoxLayout(box);
        bv->setContentsMargins(12, 10, 12, 10);
        bv->setSpacing(6);
        auto *warnLine = new QLabel(snapshots_.size() == 1
                                        ? QStringLiteral("⚠ An outside change removed text you had typed on this page.")
                                        : QString("⚠ Outside changes removed text you had typed on this page, %1 times.")
                                              .arg(snapshots_.size()));
        warnLine->setWordWrap(true);
        warnLine->setStyleSheet(QString("color:%1;font-size:13px;border:none;").arg(hex(t.goldText)));
        bv->addWidget(warnLine);
        // Newest first: the most recent loss is the one most likely wanted.
        for (int i = snapshots_.size() - 1; i >= 0; --i) {
            const qint64 id = snapshots_[i];
            auto *row = new QHBoxLayout;
            auto *snap = new QLabel(QString("Snapshot %1 · #%2").arg(i + 1).arg(id));
            snap->setStyleSheet(QString("color:%1;font-size:13px;border:none;").arg(hex(t.text)));
            row->addWidget(snap);
            row->addStretch();
            auto *view = button("View", t);
            auto *exportBtn = button("Export…", t);
            connect(view, &QPushButton::clicked, this, [this, id] { emit viewSnapshotRequested(page_, id); });
            connect(exportBtn, &QPushButton::clicked, this, [this, id] { emit exportSnapshotRequested(page_, id); });
            row->addWidget(view);
            row->addWidget(exportBtn);
            bv->addLayout(row);
        }
        root_->addWidget(box);
        root_->addWidget(help("Exported as a new file — never reinserted into the page automatically."));
    }

    // --- Page metadata (always offered; editing happens inside the fold) ---
    root_->addSpacing(8);
    root_->addWidget(head("Page metadata · advanced", t.link));
    // The launcher: a description + the Edit button, hidden while editing.
    metadataLauncher_ = new QWidget;
    auto *lv = new QVBoxLayout(metadataLauncher_);
    lv->setContentsMargins(0, 0, 0, 0);
    lv->setSpacing(6);
    auto *desc = new QLabel("Edit the text above the first bullet — a heading, or page "
                            "properties like title:: / tags::.");
    desc->setWordWrap(true);
    desc->setStyleSheet(QString("color:%1;font-size:13px;").arg(hex(t.text)));
    lv->addWidget(desc);
    auto *edit = button("Edit page metadata…", t, true);
    connect(edit, &QPushButton::clicked, this, [this] { emit editPreBlockRequested(page_); });
    auto *er = new QHBoxLayout;
    er->addWidget(edit);
    er->addStretch();
    lv->addLayout(er);
    lv->addWidget(help("Changing it rewrites the top of the file, so Leyline leaves it "
                       "alone unless you ask here."));
    root_->addWidget(metadataLauncher_);

    // The editing area, hidden until setMetadataEditing(true): a heading, the host the
    // reader mounts the editor into, and a Done button.
    metadataEditArea_ = new QWidget;
    auto *ev = new QVBoxLayout(metadataEditArea_);
    ev->setContentsMargins(0, 0, 0, 0);
    ev->setSpacing(6);
    auto *editing = new QLabel("Editing the text above the first bullet");
    editing->setStyleSheet(QString("color:%1;font-size:13px;").arg(hex(t.muted)));
    ev->addWidget(editing);
    metadataHost_ = new QWidget;
    auto *hv = new QVBoxLayout(metadataHost_);
    hv->setContentsMargins(0, 0, 0, 0);
    hv->setSpacing(0);
    metadataHost_->setStyleSheet(QString("background:%1;border:1px solid %2;border-radius:6px;")
                                     .arg(hex(t.surface.darker(108)), hex(t.rule)));
    ev->addWidget(metadataHost_);
    auto *doneRow = new QHBoxLayout;
    doneRow->addStretch();
    auto *done = button("Done", t, true);
    connect(done, &QPushButton::clicked, this, [this] { emit metadataDoneRequested(); });
    doneRow->addWidget(done);
    ev->addLayout(doneRow);
    metadataEditArea_->setVisible(false);
    root_->addWidget(metadataEditArea_);
}

void AdvancedPanel::setMetadataEditing(bool on) {
    if (metadataLauncher_) metadataLauncher_->setVisible(!on);
    if (metadataEditArea_) metadataEditArea_->setVisible(on);
}
