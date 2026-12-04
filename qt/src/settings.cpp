#include "settings.h"
#include "keymap.h"
#include <QButtonGroup>
#include <QHeaderView>
#include <QKeySequenceEdit>
#include <QStyledItemDelegate>
#include <QTabWidget>
#include <QTableWidget>
#include <QCheckBox>
#include <QHBoxLayout>
#include <QRadioButton>
#include <QFrame>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFontComboBox>
#include <QFormLayout>
#include <QLabel>
#include <QPushButton>
#include <QSettings>
#include <QVBoxLayout>
#include <QScrollArea>
#include <QGuiApplication>
#include <QScreen>

// Settings live in an ini file on every platform (~/.config/leyline/leyline.conf,
// %APPDATA%\leyline\leyline.ini): QSettings(org, app) would use the registry on
// Windows, which nothing can redirect, and the test suites must keep their
// settings private (2026-10-21).
#include <QSpinBox>

void Settings::load() {
    QSettings s(QSettings::IniFormat, QSettings::UserScope, "leyline", "leyline");
    fontFamily = s.value("reading/fontFamily", fontFamily).toString();
    fontSize = s.value("reading/fontSize", fontSize).toDouble();
    columnWidth = s.value("reading/columnWidth", columnWidth).toInt();
    interfaceScale = s.value("interface/scale", interfaceScale).toDouble();
    smoothScrolling = s.value("reading/smoothScrolling", smoothScrolling).toBool();
    theme = s.value("look/theme", theme).toString();
    if (theme != "dark" && theme != "light" && theme != "system") theme = "dark";
    lastSource = s.value("graph/lastSource").toString();
    remoteImages = s.value("advanced/remoteImages", remoteImages).toBool();
    foldsToFiles = s.value("advanced/foldsToFiles", foldsToFiles).toBool();
    foldAccents = s.value("advanced/foldAccents", foldAccents).toBool();
    outdentOnEnter = s.value("advanced/outdentOnEnter", outdentOnEnter).toBool();
    promoteOrphans = s.value("advanced/promoteOrphans", promoteOrphans).toBool();
    adoptSiblings = s.value("advanced/adoptSiblings", adoptSiblings).toBool();
    mergeOnBackspace = s.value("advanced/mergeOnBackspace", mergeOnBackspace).toBool();
    showAttributes = s.value("advanced/showAttributes", showAttributes).toBool();
    undoGrouping = s.value("advanced/undoGrouping", undoGrouping).toString();
    spellCheck = s.value("advanced/spellCheck", spellCheck).toBool();
    mathPreview = s.value("advanced/mathPreview", mathPreview).toBool();
    spellKeyboard = s.value("advanced/spellKeyboard", spellKeyboard).toString();
    recoverySnapshots = qBound(1, s.value("advanced/recoverySnapshots", recoverySnapshots).toInt(), 10000);
    traceTimings = s.value("advanced/traceTimings", traceTimings).toBool();
    keys.clear();
    s.beginGroup("keys");
    for (const QString &id : s.childKeys()) keys.insert(id, s.value(id).toString());
    s.endGroup();
}

void Settings::rememberSource(const QString &path) {
    QSettings s(QSettings::IniFormat, QSettings::UserScope, "leyline", "leyline");
    s.setValue("graph/lastSource", path);
}

void Settings::save() const {
    QSettings s(QSettings::IniFormat, QSettings::UserScope, "leyline", "leyline");
    s.setValue("reading/fontFamily", fontFamily);
    s.setValue("reading/fontSize", fontSize);
    s.setValue("reading/columnWidth", columnWidth);
    s.setValue("interface/scale", interfaceScale);
    s.setValue("reading/smoothScrolling", smoothScrolling);
    s.setValue("look/theme", theme);
    s.setValue("advanced/remoteImages", remoteImages);
    s.setValue("advanced/foldsToFiles", foldsToFiles);
    s.setValue("advanced/foldAccents", foldAccents);
    s.setValue("advanced/outdentOnEnter", outdentOnEnter);
    s.setValue("advanced/promoteOrphans", promoteOrphans);
    s.setValue("advanced/adoptSiblings", adoptSiblings);
    s.setValue("advanced/mergeOnBackspace", mergeOnBackspace);
    s.setValue("advanced/showAttributes", showAttributes);
    s.setValue("advanced/undoGrouping", undoGrouping);
    s.setValue("advanced/spellCheck", spellCheck);
    s.setValue("advanced/mathPreview", mathPreview);
    s.setValue("advanced/spellKeyboard", spellKeyboard);
    s.setValue("advanced/recoverySnapshots", recoverySnapshots);
    s.setValue("advanced/traceTimings", traceTimings);
    s.beginGroup("keys");
    s.remove("");  // the group is exactly the overrides
    for (auto it = keys.constBegin(); it != keys.constEnd(); ++it) s.setValue(it.key(), it.value());
    s.endGroup();
}

AdvancedDialog::AdvancedDialog(Settings settings, QWidget *parent) : QDialog(parent), settings_(settings) {
    setWindowTitle("Leyline advanced options");
    setObjectName("advancedOptions");
    // A fixed width, and every note sized to its wrapped height at that width: a
    // dialog of word-wrapped labels otherwise opens too short and clips them to a
    // line and a half (seen on the owner's desktop, 2026-10-22).
    const int width = 480;
    setFixedWidth(width);
    auto *outer = new QVBoxLayout(this);
    auto *scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setFrameShape(QFrame::NoFrame);
    auto *content = new QWidget;
    auto *layout = new QVBoxLayout(content);
    scroll->setWidget(content);
    const int available = QGuiApplication::primaryScreen()->availableGeometry().height();
    scroll->setMinimumHeight(qMin(680, qMax(240, available - 180)));
    outer->addWidget(scroll);
    layout->setSpacing(6);
    const int indent = 24;
    const int noteWidth = width - outer->contentsMargins().left() - outer->contentsMargins().right() - layout->contentsMargins().left() - layout->contentsMargins().right() - indent - 24;
    QVector<std::pair<QCheckBox *, bool Settings::*>> rows;
    auto addNote = [&](const char *name, const QString &does, const QString &costs) {
        auto *note = new QLabel(does + "\n" + costs);
        note->setObjectName(QString(name) + "Note");
        note->setWordWrap(true);
        note->setStyleSheet(QString("color: %1").arg(palette().color(QPalette::Disabled, QPalette::WindowText).name()));
        note->setContentsMargins(indent, 0, 0, 10);
        const QFontMetrics metrics(note->font());
        const int lines = metrics.boundingRect(QRect(0, 0, noteWidth, 0), Qt::TextWordWrap, does).height() +
                          metrics.boundingRect(QRect(0, 0, noteWidth, 0), Qt::TextWordWrap, costs).height();
        note->setFixedSize(noteWidth + indent, lines + 10);
        layout->addWidget(note);
    };
    auto row = [&](const char *name, const QString &title, const QString &does, const QString &costs, bool Settings::*field) {
        auto *box = new QCheckBox(title);
        box->setObjectName(name);
        box->setChecked(settings_.*field);
        layout->addWidget(box);
        addNote(name, does, costs);
        rows.push_back({box, field});
        connect(box, &QCheckBox::toggled, this, [this, field](bool on) {
            settings_.*field = on;
            settings_.save();
            emit changed(settings_);
        });
    };
    auto heading = [&](const QString &title) {
        auto *label = new QLabel(title);
        QFont bold = label->font();
        bold.setBold(true);
        label->setFont(bold);
        label->setContentsMargins(0, layout->count() ? 10 : 0, 0, 2);
        layout->addWidget(label);
    };
    heading("Editing behaviour");
    row("outdentOnEnter", "Enter on an empty final child outdents",
        "Enter moves an empty last child out one level, as Logseq does; off creates another sibling. Shift+Enter still adds a newline.",
        "Costs: changes indentation using the same checks and undo as Shift+Tab.",
        &Settings::outdentOnEnter);
    row("promoteOrphans", "Promote orphaned blocks",
        "A selection that reaches into a subtree (Shift+Down from a parent onto its child) cuts or deletes exactly the highlighted rows, and the children left behind move up into the parent's place. Off, the selection is the parent with its whole subtree, as Logseq does.",
        "Costs: a cut can split a parent from some of its children; a parent selected on its own still takes its subtree either way.",
        &Settings::promoteOrphans);
    row("adoptSiblings", "Outdent adopts later siblings",
        "Shift+Tab on a block that has siblings below it makes them its children, as Logseq does by default: the override for a page whose nesting has got out of hand (asked 2026-10-26 as \"bypass indentation logic\"). Off, the outdent is refused until the later siblings are outdented first.",
        "Costs: one keypress can move blocks you did not select under the one you did; Ctrl+Z puts them back.",
        &Settings::adoptSiblings);
    row("mergeOnBackspace", "Backspace joins onto the block above",
        "Backspace at the start of a block joins its text onto the end of the block above, and its children move under it; Delete at the end of a block pulls the block below up the same way, as Logseq does. Off, those keys only remove an empty neighbour, so a block is only ever changed by editing it.",
        "Costs: one key rewrites two blocks at once, which can collide with someone else typing in the block above; off is the safer choice for a page several people edit live.",
        &Settings::mergeOnBackspace);
    row("showAttributes", "View block attributes in-line",
        "The editor shows a block's bookkeeping lines (id:: and collapsed::) as text where they sit in the file, and pages list them with the block's other properties. Off keeps them in the file but out of sight, as Logseq does.",
        "Costs: Enter and Backspace beside those lines treat them as text, and a mistyped edit can detach an id that other pages refer to.",
        &Settings::showAttributes);
    heading("Files");
    row("remoteImages", "Fetch remote images",
        "Pages that link to http(s) images download them for previews; off shows the link instead.",
        "Costs: every fetch tells that server your address and that you opened the page.",
        &Settings::remoteImages);
    row("foldsToFiles", "Write folds into the page files",
        "Folding a block on its own page writes collapsed:: into the Markdown, as Logseq does, so the fold survives and shows in Logseq; off keeps folds only in Leyline's database.",
        "Costs: Leyline edits a file for a fold, which another program watching the folder will see.",
        &Settings::foldsToFiles);
    auto *snapshots = new QSpinBox;
    snapshots->setObjectName("recoverySnapshots");
    snapshots->setRange(1, 10000);
    snapshots->setKeyboardTracking(false); // apply a typed count only when entry is complete
    snapshots->setValue(settings_.recoverySnapshots);
    auto *snapshotLabel = new QLabel("Snapshots kept per page");
    snapshotLabel->setBuddy(snapshots);
    layout->addWidget(snapshotLabel);
    // Seven digits wide and left-aligned, not the dialog's width: a full-width box
    // sat under the pointer and took the wheel, changing the count instead of
    // scrolling the dialog (asked 2026-10-27).
    snapshots->setFixedWidth(snapshots->sizeHint().width() +
                             snapshots->fontMetrics().horizontalAdvance(QStringLiteral("0000000")) -
                             snapshots->fontMetrics().horizontalAdvance(QString::number(snapshots->maximum())));
    layout->addWidget(snapshots, 0, Qt::AlignLeft);
    auto *snapshotNote = new QLabel("Local copies of a page before successful writes; lower counts apply on the next save. Pending drafts are kept separately.\nCosts: more copies use more disk space, especially on large pages.");
    snapshotNote->setObjectName("recoverySnapshotsNote");
    snapshotNote->setWordWrap(true);
    snapshotNote->setFixedWidth(noteWidth + indent);
    snapshotNote->setContentsMargins(indent, 0, 0, 10);
    snapshotNote->setMinimumHeight(snapshotNote->heightForWidth(noteWidth + indent));
    layout->addWidget(snapshotNote);
    connect(snapshots, &QSpinBox::valueChanged, this, [this](int keep) {
        settings_.recoverySnapshots = keep;
        settings_.save();
        emit changed(settings_);
    });
    heading("Undo");
    auto *undo = new QComboBox;
    undo->setObjectName("undoGrouping");
    undo->addItem("Per word", "word");
    undo->addItem("By pause", "pause");
    undo->addItem("Per keystroke", "keystroke");
    undo->setCurrentIndex(qMax(0, undo->findData(settings_.undoGrouping)));
    auto *undoLabel = new QLabel("Undo groups edits by");
    undoLabel->setBuddy(undo);
    layout->addWidget(undoLabel);
    // Left-aligned at its own width, not the dialog's: a full-width box under the
    // pointer takes the wheel and changes the choice instead of scrolling (as the
    // snapshots box did, 2026-10-27).
    undo->setFixedWidth(undo->sizeHint().width() + 12);
    layout->addWidget(undo, 0, Qt::AlignLeft);
    addNote("undoGrouping",
            "Per word undoes a word at a time whatever your pace; a space or newline starts the next word. By pause groups a burst typed within about three-quarters of a second, the original behaviour. Per keystroke undoes one character at a time.",
            "Costs: none — undo grouping is local; it does not change the file or collaboration.");
    connect(undo, &QComboBox::currentIndexChanged, this, [this, undo] {
        settings_.undoGrouping = undo->currentData().toString();
        settings_.save();
        emit changed(settings_);
    });
    heading("Matching and diagnostics");
    row("foldAccents", "Ignore accents when matching",
        "Search, Ctrl+F, the page filter and unlinked references treat accented and unaccented letters as the same: cafe finds café.",
        "Costs: an unaccented word can match a different word.",
        &Settings::foldAccents);
    row("traceTimings", "Trace timings",
        "Prints how long each render and edit stage took to the terminal (or the journal), for finding a slow page.",
        "Costs: one line per stage; nothing when the window is idle.",
        &Settings::traceTimings);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::RestoreDefaults | QDialogButtonBox::Close);
    outer->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::accept);
    connect(buttons->button(QDialogButtonBox::RestoreDefaults), &QPushButton::clicked, this, [rows, snapshots, undo] {
        const Settings fresh;
        snapshots->setValue(fresh.recoverySnapshots);
        undo->setCurrentIndex(qMax(0, undo->findData(fresh.undoGrouping)));  // the change saves and emits
        for (const auto &[box, field] : rows) box->setChecked(fresh.*field);  // each toggle saves and emits
    });
}

QFont Settings::font() const {
    QFont f(fontFamily);
    f.setPointSizeF(fontSize);
    return f;
}

namespace {
// The Shortcut column's editor: press the keys, the cell takes them; Backspace clears
// (an unbound action), Esc keeps what was there.
class KeyDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QWidget *createEditor(QWidget *parent, const QStyleOptionViewItem &, const QModelIndex &) const override {
        auto *edit = new QKeySequenceEdit(parent);
        edit->setObjectName("keyEdit");
        edit->setClearButtonEnabled(true);
        edit->setMaximumSequenceLength(1);
        connect(edit, &QKeySequenceEdit::editingFinished, this, [this, edit] {
            auto *self = const_cast<KeyDelegate *>(this);
            emit self->commitData(edit);
            emit self->closeEditor(edit);
        });
        return edit;
    }
    void setEditorData(QWidget *editor, const QModelIndex &index) const override {
        static_cast<QKeySequenceEdit *>(editor)->setKeySequence(
            QKeySequence(index.data(Qt::EditRole).toString(), QKeySequence::PortableText));
    }
    void setModelData(QWidget *editor, QAbstractItemModel *model, const QModelIndex &index) const override {
        model->setData(index, static_cast<QKeySequenceEdit *>(editor)->keySequence().toString(QKeySequence::PortableText), Qt::EditRole);
    }
};
}

OptionsDialog::OptionsDialog(Settings settings, QWidget *parent) : QDialog(parent), settings_(settings) {
    setWindowTitle("Leyline options");
    setObjectName("options");
    const int width = 480, controlWidth = 170;
    setFixedWidth(width);
    const QString muted = palette().color(QPalette::Disabled, QPalette::WindowText).name();
    // Two tabs (mockup C, 2026-11-01: "room for expansion"; Advanced may join later):
    // General holds the sections below, Keys the rebindable shortcuts.
    auto *outer = new QVBoxLayout(this);
    auto *tabs = new QTabWidget;
    tabs->setObjectName("optionTabs");
    auto *general = new QWidget;
    auto *layout = new QVBoxLayout(general);
    layout->setSpacing(6);
    auto save = [this] {
        settings_.save();
        emit changed(settings_);
    };
    // A section: its name in small capitals over a rule, as in the mockup.
    auto heading = [&](const QString &title) {
        auto *label = new QLabel(title.toUpper());
        QFont small = label->font();
        small.setPointSizeF(small.pointSizeF() * 0.85);
        small.setLetterSpacing(QFont::PercentageSpacing, 112);
        label->setFont(small);
        label->setStyleSheet(QString("color: %1").arg(muted));
        label->setContentsMargins(0, layout->count() ? 12 : 0, 0, 0);
        layout->addWidget(label);
        auto *rule = new QFrame;
        rule->setFrameShape(QFrame::HLine);
        rule->setFrameShadow(QFrame::Plain);
        rule->setStyleSheet(QString("color: %1").arg(muted));
        layout->addWidget(rule);
    };
    // A labelled control: the name at the left, the control at the right, one width for all.
    auto row = [&](const QString &title, QWidget *control) {
        auto *line = new QHBoxLayout;
        auto *label = new QLabel(title);
        label->setBuddy(control);
        line->setContentsMargins(4, 0, 0, 0);
        line->addWidget(label);
        line->addStretch();
        control->setFixedWidth(controlWidth);
        line->addWidget(control);
        layout->addLayout(line);
    };
    auto check = [&](const char *name, const QString &title, bool Settings::*field) {
        auto *box = new QCheckBox(title);
        box->setObjectName(name);
        box->setChecked(settings_.*field);
        box->setContentsMargins(4, 0, 0, 0);
        layout->addWidget(box);
        connect(box, &QCheckBox::toggled, this, [this, field, save](bool on) {
            settings_.*field = on;
            save();
        });
        return box;
    };

    heading("Theme");
    auto *themes = new QHBoxLayout;
    themes->setContentsMargins(4, 0, 0, 0);
    themes->setSpacing(18);
    auto *group = new QButtonGroup(this);
    const std::pair<const char *, const char *> choices[] = {{"dark", "Dark"}, {"light", "Light"}, {"system", "Follow the desktop"}};
    for (const auto &[token, title] : choices) {
        auto *radio = new QRadioButton(title);
        radio->setObjectName(QString("theme-%1").arg(token));
        radio->setProperty("theme", QString(token));
        radio->setChecked(settings_.theme == token);
        group->addButton(radio);
        themes->addWidget(radio);
    }
    themes->addStretch();
    layout->addLayout(themes);
    auto *themeNote = new QLabel("Applies at once. Dark is the default on every desktop.");
    themeNote->setObjectName("themeNote");
    themeNote->setStyleSheet(QString("color: %1").arg(muted));
    themeNote->setContentsMargins(4, 0, 0, 0);
    layout->addWidget(themeNote);
    connect(group, &QButtonGroup::buttonToggled, this, [this, save](QAbstractButton *button, bool on) {
        if (!on) return;  // the button going off reports too; only the new choice saves
        settings_.theme = button->property("theme").toString();
        save();
    });

    heading("Text");
    auto *family = new QFontComboBox;
    family->setObjectName("fontFamily");
    family->setCurrentFont(QFont(settings_.fontFamily));
    row("Font", family);
    auto *size = new QDoubleSpinBox;
    size->setObjectName("fontSize");
    size->setRange(8, 24);
    size->setSingleStep(0.5);
    size->setDecimals(1);
    size->setSuffix(" pt");
    size->setValue(settings_.fontSize);
    row("Size", size);
    auto *column = new QSpinBox;
    column->setObjectName("columnWidth");
    column->setRange(500, 1600);
    column->setSingleStep(20);
    column->setSuffix(" px");
    column->setValue(settings_.columnWidth);
    row("Column width", column);
    connect(family, &QFontComboBox::currentFontChanged, this, [this, save](const QFont &f) {
        settings_.fontFamily = f.family();
        save();
    });
    connect(size, &QDoubleSpinBox::valueChanged, this, [this, save](double v) {
        settings_.fontSize = v;
        save();
    });
    connect(column, &QSpinBox::valueChanged, this, [this, save](int v) {
        settings_.columnWidth = v;
        save();
    });
    // Whole-interface scale: everything, not only the reading text. Qt reads the
    // factor once before the application exists, so a change relaunches Leyline.
    auto *scale = new QComboBox;
    scale->setObjectName("interfaceScale");
    const std::pair<double, const char *> scales[] = {{0, "Follow the desktop"}, {1.0, "100 %"}, {1.25, "125 %"},
                                                       {1.5, "150 %"}, {1.75, "175 %"}, {2.0, "200 %"}, {2.5, "250 %"}};
    for (const auto &[factor, title] : scales) {
        scale->addItem(title, factor);
        if (factor == settings_.interfaceScale) scale->setCurrentIndex(scale->count() - 1);
    }
    row("Interface scale", scale);
    auto *scaleNote = new QLabel("Everything, not only the text. A change relaunches Leyline on the same page (editors saved first).");
    scaleNote->setObjectName("scaleNote");
    scaleNote->setWordWrap(true);
    scaleNote->setMinimumHeight(scaleNote->fontMetrics().lineSpacing() * 2 + 2);  // two lines fit without clipping
    scaleNote->setStyleSheet(QString("color: %1").arg(muted));
    scaleNote->setContentsMargins(4, 0, 0, 0);
    layout->addWidget(scaleNote);
    connect(scale, &QComboBox::currentIndexChanged, this, [this, scale, save](int index) {
        settings_.interfaceScale = scale->itemData(index).toDouble();
        save();
    });

    heading("Reading");
    auto *smooth = check("smoothScrolling", "Smooth scrolling", &Settings::smoothScrolling);

    heading("Math");
    auto *preview = check("mathPreview", "Show a formula under the caret while it is typed", &Settings::mathPreview);
    preview->setToolTip("TeX between $…$ or $$…$$ is drawn as you write it, with what is wrong with it when it "
                        "cannot be. A formula opened with a single $ shows once its closing $ is typed.");

    heading("Spelling");
    auto *spell = check("spellCheck", "Underline words the dictionary does not know", &Settings::spellCheck);
    spell->setToolTip("Right-click an underlined word for the closest spellings or to add it to your own list. "
                      "Page references, tags, code and links are never checked.");
    auto *keyboard = new QComboBox;
    keyboard->setObjectName("spellKeyboard");
    for (const char *name : {"Auto", "QWERTY", "Norman", "Colemak", "Dvorak", "Workman"})
        keyboard->addItem(name, QString(name).toLower());
    keyboard->setCurrentIndex(qMax(0, keyboard->findData(settings_.spellKeyboard)));
    keyboard->setToolTip("Spellings one key away on this layout come first. Auto reads the X11 layout's "
                         "variant, or the Windows layout's name, when the dictionary loads; elsewhere it is QWERTY.");
    row("Keyboard layout for spelling suggestions", keyboard);
    connect(keyboard, &QComboBox::currentIndexChanged, this, [this, keyboard, save] {
        settings_.spellKeyboard = keyboard->currentData().toString();
        save();
    });

    layout->addStretch();
    tabs->addTab(general, "General");

    // Keys: one row per action (keymap.h), the Default beside the current key so a change
    // is visible. A key another action holds is refused with a note; Backspace unbinds.
    auto *keysPage = new QWidget;
    auto *keysLayout = new QVBoxLayout(keysPage);
    auto *table = new QTableWidget(int(keyActions().size()), 3);
    table->setObjectName("keyTable");
    table->setHorizontalHeaderLabels({"Action", "Shortcut", "Default"});
    table->verticalHeader()->hide();
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::SelectedClicked | QAbstractItemView::EditKeyPressed);
    table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    table->setItemDelegateForColumn(1, new KeyDelegate(table));
    auto fillKeys = [this, table] {
        QSignalBlocker blocked(table);
        int row = 0;
        for (const KeyAction &a : keyActions()) {
            auto *action = new QTableWidgetItem(QString::fromUtf8(a.title));
            action->setFlags(action->flags() & ~Qt::ItemIsEditable);
            action->setData(Qt::UserRole, QString::fromUtf8(a.id));
            auto *key = new QTableWidgetItem(keyFor(settings_, QString::fromUtf8(a.id)).toString(QKeySequence::PortableText));
            auto *fallback = new QTableWidgetItem(QString::fromUtf8(a.defaultKey));
            fallback->setFlags(fallback->flags() & ~Qt::ItemIsEditable);
            fallback->setForeground(table->palette().color(QPalette::Disabled, QPalette::Text));
            table->setItem(row, 0, action);
            table->setItem(row, 1, key);
            table->setItem(row, 2, fallback);
            ++row;
        }
    };
    fillKeys();
    keysLayout->addWidget(table, 1);
    auto *keyNote = new QLabel("Double-click a shortcut and press the new keys; Backspace leaves it unbound. Editor keys (Enter, Tab, Ctrl+Z) are not here.");
    keyNote->setObjectName("keyNote");
    keyNote->setWordWrap(true);
    keyNote->setStyleSheet(QString("color: %1").arg(muted));
    keyNote->setMinimumHeight(keyNote->fontMetrics().lineSpacing() * 2 + 2);
    keysLayout->addWidget(keyNote);
    connect(table, &QTableWidget::itemChanged, this, [this, table, keyNote, muted, save](QTableWidgetItem *item) {
        if (item->column() != 1) return;
        const QString id = table->item(item->row(), 0)->data(Qt::UserRole).toString();
        const QKeySequence wanted(item->text(), QKeySequence::PortableText);
        const QString owner = keyOwner(settings_, wanted, id);
        if (!owner.isEmpty()) {
            QString title;
            for (const KeyAction &a : keyActions()) if (owner == QLatin1String(a.id)) title = QString::fromUtf8(a.title);
            keyNote->setStyleSheet("color: #d9a62e");
            keyNote->setText(QString("%1 is already “%2”; choose another or clear that one first.")
                                 .arg(wanted.toString(QKeySequence::NativeText), title));
            QSignalBlocker blocked(table);
            item->setText(keyFor(settings_, id).toString(QKeySequence::PortableText));
            return;
        }
        keyNote->setStyleSheet(QString("color: %1").arg(muted));
        keyNote->setText("Double-click a shortcut and press the new keys; Backspace leaves it unbound. Editor keys (Enter, Tab, Ctrl+Z) are not here.");
        const QString text = wanted.toString(QKeySequence::PortableText);
        QString fallback;
        for (const KeyAction &a : keyActions()) if (id == QLatin1String(a.id)) fallback = QString::fromUtf8(a.defaultKey);
        if (text == fallback) settings_.keys.remove(id); else settings_.keys.insert(id, text);
        {
            QSignalBlocker blocked(table);
            item->setText(text);  // normalized spelling
        }
        save();
    });
    tabs->addTab(keysPage, "Keys");
    outer->addWidget(tabs);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::RestoreDefaults | QDialogButtonBox::Close);
    outer->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::accept);
    connect(buttons->button(QDialogButtonBox::RestoreDefaults), &QPushButton::clicked, this,
            [this, group, family, size, column, smooth, spell, preview, keyboard, fillKeys, save] {
                const Settings fresh;  // each control saves and emits as it changes
                if (!settings_.keys.isEmpty()) {
                    settings_.keys.clear();
                    fillKeys();
                    save();
                }
                family->setCurrentFont(QFont(fresh.fontFamily));
                size->setValue(fresh.fontSize);
                column->setValue(fresh.columnWidth);
                smooth->setChecked(fresh.smoothScrolling);
                spell->setChecked(fresh.spellCheck);
                preview->setChecked(fresh.mathPreview);
                keyboard->setCurrentIndex(keyboard->findData(fresh.spellKeyboard));
                for (auto *button : group->buttons())  // last, since a theme change rebuilds the window
                    if (button->property("theme").toString() == fresh.theme) button->setChecked(true);
            });
}
