#include "recycle_dialog.h"
#include <QDialogButtonBox>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QVBoxLayout>

RecycleDialog::RecycleDialog(Engine &engine, QWidget *parent) : QDialog(parent), engine_(engine) {
    setObjectName("recycleDialog");
    setWindowTitle("Recycle folder and unused assets");
    setMinimumWidth(520);
    auto *layout = new QVBoxLayout(this);
    auto heading = [&](const QString &text) {
        auto *label = new QLabel(text);
        QFont bold = label->font();
        bold.setBold(true);
        label->setFont(bold);
        layout->addWidget(label);
    };
    heading("In the recycle folder");
    auto *recycledNote = new QLabel(
        "Pages and assets moved to Trash sit in the graph's logseq/.recycle folder, where Logseq keeps "
        "its own. Restore puts one back and tells the other machines to keep it.");
    recycledNote->setWordWrap(true);
    layout->addWidget(recycledNote);
    recycled_ = new QListWidget;
    recycled_->setObjectName("recycledList");
    recycled_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    layout->addWidget(recycled_, 1);
    restore_ = new QPushButton("Restore selected");
    restore_->setObjectName("restoreRecycled");
    layout->addWidget(restore_, 0, Qt::AlignLeft);
    heading("Unused assets");
    auto *assetsNote = new QLabel(
        "Files under assets/ that no page mentions. Tick the ones to move to the recycle folder; "
        "they can be restored from the list above.");
    assetsNote->setWordWrap(true);
    layout->addWidget(assetsNote);
    assets_ = new QListWidget;
    assets_->setObjectName("unusedAssetsList");
    layout->addWidget(assets_, 1);
    recycle_ = new QPushButton("Move ticked assets to recycle");
    recycle_->setObjectName("recycleAssets");
    layout->addWidget(recycle_, 0, Qt::AlignLeft);
    status_ = new QLabel;
    status_->setObjectName("recycleStatus");
    status_->setWordWrap(true);
    layout->addWidget(status_);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
    connect(restore_, &QPushButton::clicked, this, &RecycleDialog::restoreSelected);
    connect(recycle_, &QPushButton::clicked, this, &RecycleDialog::recycleChecked);
    connect(recycled_, &QListWidget::itemSelectionChanged, this,
            [this] { restore_->setEnabled(!recycled_->selectedItems().isEmpty()); });
    reload();
}

void RecycleDialog::reload() {
    recycled_->clear();
    for (const auto &entry : engine_.recycled()) {
        auto *item = new QListWidgetItem(entry.path, recycled_);
        item->setData(Qt::UserRole, entry.path);
        item->setToolTip(entry.recycled);
    }
    if (recycled_->count() == 0) {
        auto *empty = new QListWidgetItem("Nothing in the recycle folder.", recycled_);
        empty->setFlags(Qt::NoItemFlags);
    }
    restore_->setEnabled(false);
    assets_->clear();
    for (const QString &asset : engine_.unusedAssets()) {
        auto *item = new QListWidgetItem(asset, assets_);
        item->setData(Qt::UserRole, asset);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(Qt::Unchecked);
    }
    if (assets_->count() == 0) {
        auto *empty = new QListWidgetItem("Every asset is mentioned by a page.", assets_);
        empty->setFlags(Qt::NoItemFlags);
        recycle_->setEnabled(false);
    } else {
        recycle_->setEnabled(true);
    }
}

void RecycleDialog::restoreSelected() {
    int restored = 0;
    QString error;
    for (auto *item : recycled_->selectedItems()) {
        const QString path = item->data(Qt::UserRole).toString();
        if (path.isEmpty()) continue;
        if (engine_.restorePath(path, &error))
            ++restored;
        else
            break;
    }
    status_->setText(error.isEmpty() ? QString("Restored %1 item(s).").arg(restored) : error);
    if (restored) emit changed();
    reload();
}

void RecycleDialog::recycleChecked() {
    int moved = 0;
    QString error;
    for (int i = 0; i < assets_->count(); ++i) {
        auto *item = assets_->item(i);
        if (item->checkState() != Qt::Checked) continue;
        if (engine_.trashPage(item->data(Qt::UserRole).toString(), &error))
            ++moved;
        else
            break;
    }
    status_->setText(error.isEmpty() ? QString("Moved %1 asset(s) to the recycle folder.").arg(moved) : error);
    if (moved) emit changed();
    reload();
}
