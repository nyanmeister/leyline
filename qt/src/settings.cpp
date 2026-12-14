#include "settings.h"
#include "theme.h"
#include "backdrop.h"
#include "keymap.h"
#include <QSlider>
#include <QButtonGroup>
#include <QHeaderView>
#include <QKeySequenceEdit>
#include <QStyledItemDelegate>
#include <QTabWidget>
#include <QTableWidget>
#include <QCheckBox>
#include <QHBoxLayout>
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
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QUrl>

// Settings live in an ini file on every platform (~/.config/leyline/leyline.ini,
// %APPDATA%\leyline\leyline.ini): QSettings(org, app) would use the registry on
// Windows, which nothing can redirect, and the test suites must keep their
// settings private (2026-10-21).
#include <QSpinBox>
#include <cmath>
#include <QPainterPath>
#include <QPainter>
#include <QGridLayout>
#include <QAbstractButton>

void Settings::load() {
    QSettings s(QSettings::IniFormat, QSettings::UserScope, "leyline", "leyline");
    fontFamily = s.value("reading/fontFamily", fontFamily).toString();
    fontSize = s.value("reading/fontSize", fontSize).toDouble();
    columnWidth = s.value("reading/columnWidth", columnWidth).toInt();
    interfaceScale = s.value("interface/scale", interfaceScale).toDouble();
    smoothScrolling = s.value("reading/smoothScrolling", smoothScrolling).toBool();
    theme = s.value("look/theme", theme).toString();
    backdrop = s.value("look/backdrop", backdrop).toString();
    if (!isTheme(theme)) {
        if (theme == "candlelight" && isTheme("scriptorium")) {
            // The picture setting is shared. Even an unrelated name selected
            // Cinder, the only picture Candlelight offered besides None.
            theme = "scriptorium";
            if (backdrop != "none") backdrop = "cinder";
        } else {
            theme = "dark";
        }
    }
    textWash = qBound(0, s.value("look/textWash", textWash).toInt(), 100);
    artMoves = s.value("look/artMoves", artMoves).toBool();
    artUnfocused = s.value("look/artUnfocused", artUnfocused).toBool();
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
    s.setValue("look/backdrop", backdrop);
    s.setValue("look/textWash", textWash);
    s.setValue("look/artMoves", artMoves);
    s.setValue("look/artUnfocused", artUnfocused);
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

namespace {
// One theme in the picker: a small picture of its window over its name.
class ThemeSwatch : public QAbstractButton {
public:
    // `split`, when given, is a second look drawn in the lower right half.
    explicit ThemeSwatch(const ThemeChoice &choice, const ThemeChoice *split = nullptr) : choice_(choice) {
        if (split) split_ = *split, hasSplit_ = true;
        setText(choice.title);
        setCheckable(true);
        setCursor(Qt::PointingHandCursor);
        // A name wider than the picture wraps to a second line and the swatch grows by it.
        const QFontMetricsF metrics(nameFont(true));
        setFixedSize(100, 78 + (metrics.horizontalAdvance(choice.title) > 100 ? int(std::ceil(metrics.lineSpacing())) : 0));
    }
protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QRectF card(3.5, 3.5, width() - 7, 50);
        QPainterPath shape;
        shape.addRoundedRect(card, 5, 5);
        p.save();
        p.setClipPath(shape);
        drawLook(p, card, choice_);
        if (hasSplit_) {
            QPainterPath half;
            half.moveTo(card.topRight());
            half.lineTo(card.bottomRight());
            half.lineTo(card.bottomLeft());
            half.closeSubpath();
            p.setClipPath(shape.intersected(half));
            drawLook(p, card, split_);
        }
        p.restore();
        QColor edge = palette().color(QPalette::WindowText);
        edge.setAlpha(underMouse() ? 150 : 70);
        p.setBrush(Qt::NoBrush);
        p.setPen(isChecked() ? QPen(palette().color(QPalette::Highlight), 2.5) : QPen(edge, 1));
        p.drawRoundedRect(card, 5, 5);
        if (hasFocus() && !isChecked()) {
            p.setPen(QPen(palette().color(QPalette::WindowText), 1, Qt::DotLine));
            p.drawRoundedRect(card.adjusted(-2, -2, 2, 2), 6, 6);
        }
        p.setFont(nameFont(isChecked()));
        p.setPen(palette().color(QPalette::WindowText));
        const QRectF name(0, card.bottom() + 4, width(), height() - card.bottom() - 4);
        p.drawText(name, Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap, text());
    }
    void enterEvent(QEnterEvent *event) override { update(); QAbstractButton::enterEvent(event); }
    void leaveEvent(QEvent *event) override { update(); QAbstractButton::leaveEvent(event); }
private:
    QFont nameFont(bool chosen) const {
        QFont f = font();
        f.setPointSizeF(f.pointSizeF() * 0.88);
        f.setBold(chosen);
        return f;
    }
    // The window in miniature: the sidebar with its selected row, then a heading and
    // three bulleted lines carrying a link and a tag.
    static void drawLook(QPainter &p, const QRectF &card, const ThemeChoice &c) {
        const Theme &t = c.look;
        const double side = card.width() * 0.28;
        QLinearGradient chrome(card.topLeft(), card.bottomLeft());
        chrome.setColorAt(0, c.windowTop);
        chrome.setColorAt(1, c.window);
        p.fillRect(card, t.surface);
        p.fillRect(QRectF(card.left(), card.top(), side, card.height()), chrome);
        auto bar = [&p](double x, double y, double w, const QColor &colour, double h = 3) {
            p.setPen(Qt::NoPen);
            p.setBrush(colour);
            p.drawRoundedRect(QRectF(x, y, w, h), h / 2, h / 2);
        };
        QColor ink = t.text;
        ink.setAlphaF(0.7);
        const double sx = card.left() + 4, sw = side - 8;
        bar(sx, card.top() + 7, sw * 0.8, ink);
        bar(sx, card.top() + 15, sw * 0.6, ink);
        bar(sx - 1, card.top() + 22, sw + 2, t.accent, 6);
        bar(sx, card.top() + 33, sw * 0.7, ink);
        const double x = card.left() + side + 7, w = card.right() - x - 6;
        bar(x, card.top() + 7, w * 0.5, t.heading, 5);
        const struct { double width; const QColor *tail; } lines[] = {{0.9, nullptr}, {0.55, &t.link}, {0.6, &t.tag}};
        double y = card.top() + 19;
        for (const auto &line : lines) {
            p.setPen(Qt::NoPen);
            if (t.glossy) {
                QRadialGradient orb(QPointF(x + 1, y + 0.6), 3.4);
                orb.setColorAt(0, Qt::white);
                orb.setColorAt(1, t.bullet);
                p.setBrush(orb);
                p.drawEllipse(QPointF(x + 1.5, y + 1.5), 2.4, 2.4);
            } else {
                p.setBrush(t.bullet);
                p.drawEllipse(QPointF(x + 1.5, y + 1.5), 1.7, 1.7);
            }
            const double lx = x + 7, lw = (w - 7) * line.width;
            bar(lx, y, line.tail ? lw * 0.6 : lw, ink);
            if (line.tail) bar(lx + lw * 0.6 + 3, y, lw * 0.4, *line.tail);
            y += 9;
        }
    }
    ThemeChoice choice_, split_;
    bool hasSplit_ = false;
};
}

// What Copy this theme has to say. A change of theme rebuilds the window and its
// Options dialog with it, so the note waits here for the dialog that comes back.
static QString themeNoteForNextDialog;

OptionsDialog::OptionsDialog(Settings settings, QWidget *parent) : QDialog(parent), settings_(settings) {
    setWindowTitle("Leyline options");
    setObjectName("options");
    const int width = 600, controlWidth = 170;
    setFixedWidth(width);
    const QString muted = palette().color(QPalette::Disabled, QPalette::WindowText).name();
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

    // The shipped themes fit in four rows. Extra themes scroll above the art controls.
    constexpr int columns = 5, visibleRows = 4;
    auto *themePage = new QWidget;
    auto *themeLayout = new QVBoxLayout(themePage);
    themeLayout->setSpacing(6);
    auto *themes = new QGridLayout;
    themes->setContentsMargins(4, 4, 0, 0);
    themes->setSpacing(6);
    auto *group = new QButtonGroup(this);
    const QList<ThemeChoice> choices = themeChoices();
    const auto lightChoice = std::find_if(choices.cbegin(), choices.cend(), [](const ThemeChoice &c) { return c.token == "light"; });
    for (int i = 0; i < choices.size(); ++i) {
        const ThemeChoice &choice = choices.at(i);
        // Follow the desktop cannot know the desktop's colours here: half dark, half light.
        auto *swatch = new ThemeSwatch(choice, choice.token == "system" && lightChoice != choices.cend() ? &*lightChoice : nullptr);
        swatch->setObjectName(QString("theme-%1").arg(choice.token));
        swatch->setProperty("theme", choice.token);
        swatch->setChecked(settings_.theme == choice.token);
        group->addButton(swatch);
        themes->addWidget(swatch, i / columns, i % columns, Qt::AlignTop);
    }
    auto *swatches = new QWidget;
    swatches->setLayout(themes);
    auto *swatchScroll = new QScrollArea;
    swatchScroll->setObjectName("themeSwatches");
    swatchScroll->setFrameShape(QFrame::NoFrame);
    swatchScroll->setWidgetResizable(true);
    swatchScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    swatchScroll->setWidget(swatches);
    // A scroll area fills behind its widget, in the window's colour; here both stand on the tab's.
    swatchScroll->viewport()->setAutoFillBackground(false);
    swatches->setAutoFillBackground(false);
    themeLayout->addWidget(swatchScroll);
    auto *themeNote = new QLabel("Applies at once. Dark is the default on every desktop.");
    themeNote->setObjectName("themeNote");
    themeNote->setStyleSheet(QString("color: %1").arg(muted));
    themeNote->setContentsMargins(4, 0, 0, 0);
    themeLayout->addWidget(themeNote);
    // Under a theme with art behind the sidebar: which picture, and the wash over it.
    QComboBox *backdrop = nullptr;
    QSlider *wash = nullptr;
    QCheckBox *moves = nullptr, *unfocused = nullptr;
    QString animationProblem;
    if (const QList<BackdropChoice> backdrops = themeBackdrops(settings_.theme); !backdrops.isEmpty()) {
        auto *art = new QGridLayout;
        art->setContentsMargins(4, 8, 0, 0);
        art->setColumnStretch(1, 1);
        backdrop = new QComboBox;
        backdrop->setObjectName("backdrop");
        backdrop->addItem("None", "none");
        for (const BackdropChoice &choice : backdrops) backdrop->addItem(choice.title, choice.token);
        backdrop->setCurrentIndex(qMax(0, backdrop->findData(backdropInUse(settings_.theme, settings_.backdrop))));
        wash = new QSlider(Qt::Horizontal);
        wash->setObjectName("textWash");
        wash->setRange(0, 100);
        wash->setPageStep(10);
        wash->setValue(settings_.textWash);
        wash->setToolTip("Fades the art behind sidebar text. At 0% only the text's outline is left.");
        auto *percent = new QLabel(QString("%1%").arg(settings_.textWash));
        percent->setObjectName("textWashValue");
        percent->setMinimumWidth(percent->fontMetrics().horizontalAdvance("100%"));
        // Offered while the picture in use is one that moves.
        moves = new QCheckBox("Animate");
        moves->setObjectName("artMoves");
        moves->setChecked(settings_.artMoves);
        moves->setToolTip("Turn off to show the still picture.");
        unfocused = new QCheckBox("Keep animating when unfocused");
        unfocused->setObjectName("artUnfocused");
        unfocused->setChecked(settings_.artUnfocused);
        unfocused->setEnabled(settings_.artMoves);
        unfocused->setToolTip("Keep the sidebar moving while working in another app. Uses extra power. Minimizing still pauses it.");
        const auto offerMoves = [this, moves, unfocused](QString *problem = nullptr) {
            const bool animated = !backdropMotion(settings_.theme, settings_.backdrop, problem).frames.isEmpty();
            moves->setVisible(animated);
            unfocused->setVisible(animated);
        };
        offerMoves(&animationProblem);
        auto *pictureLabel = new QLabel("Sidebar art");
        pictureLabel->setBuddy(backdrop);
        art->addWidget(pictureLabel, 0, 0);
        art->addWidget(backdrop, 0, 1, 1, 2);
        auto *playback = new QHBoxLayout;
        playback->setSpacing(20);
        playback->addWidget(moves);
        playback->addWidget(unfocused);
        playback->addStretch();
        art->addLayout(playback, 1, 1, 1, 2);
        auto *washLabel = new QLabel("Text wash");
        washLabel->setBuddy(wash);
        art->addWidget(washLabel, 2, 0);
        art->addWidget(wash, 2, 1);
        art->addWidget(percent, 2, 2);
        themeLayout->addLayout(art);
        connect(backdrop, &QComboBox::currentIndexChanged, this, [this, backdrop, offerMoves, save] {
            settings_.backdrop = backdrop->currentData().toString();
            offerMoves();
            save();
        });
        connect(moves, &QCheckBox::toggled, unfocused, &QWidget::setEnabled);
        connect(moves, &QCheckBox::toggled, this, [this, save](bool on) {
            settings_.artMoves = on;
            save();
        });
        connect(unfocused, &QCheckBox::toggled, this, [this, save](bool on) {
            settings_.artUnfocused = on;
            save();
        });
        connect(wash, &QSlider::valueChanged, this, [this, percent, save](int value) {
            settings_.textWash = value;
            percent->setText(QString("%1%").arg(value));
            save();
        });
    }
    // The user's own themes (theme.h): a copy of this one to edit, their folder, and a
    // second read of it. Under those, what kept a folder from being a theme and, for a
    // theme of the user's own, what in it is hard to read.
    auto *own = new QHBoxLayout;
    own->setContentsMargins(4, 8, 0, 0);
    auto *copy = new QPushButton("Copy this theme");
    copy->setObjectName("copyTheme");
    copy->setToolTip("Copies this theme into your themes folder and switches to the copy. Edit its theme.ini to change it.");
    auto *openFolder = new QPushButton("Open themes folder");
    openFolder->setObjectName("openThemes");
    auto *reload = new QPushButton("Reload themes");
    reload->setObjectName("reloadThemes");
    reload->setToolTip("Reads your themes folder again.");
    for (QPushButton *button : {copy, openFolder, reload}) {
        button->setAutoDefault(false);
        own->addWidget(button);
    }
    own->addStretch();
    themeLayout->addLayout(own);
    QStringList notes;
    if (!themeNoteForNextDialog.isEmpty()) notes << themeNoteForNextDialog;
    themeNoteForNextDialog.clear();
    if (const QStringList problems = themeProblems(); !problems.isEmpty()) {
        notes << "Theme and artwork problems:";
        notes << problems.mid(0, 6);
        if (problems.size() > 6) notes << QString("and %1 more").arg(problems.size() - 6);
    }
    notes << themeUpdates().mid(0, 3);
    const auto current = std::find_if(choices.cbegin(), choices.cend(), [this](const ThemeChoice &c) { return c.token == settings_.theme; });
    if (current != choices.cend())
        if (const QStringList low = themeReadability(*current); !low.isEmpty()) {
            notes << "Hard to read in this theme:";
            notes << low.mid(0, 6);
        }
    // An animation that cannot be played shows as its still; say so, or its maker never learns why.
    if (!animationProblem.isEmpty())
        notes << QString("The sidebar picture does not move: %1.").arg(animationProblem);
    auto *themeNotes = new QLabel(notes.join("\n"));
    themeNotes->setObjectName("themeNotes");
    themeNotes->setWordWrap(true);
    themeNotes->setTextFormat(Qt::PlainText);
    themeNotes->setTextInteractionFlags(Qt::TextSelectableByMouse);
    themeNotes->setStyleSheet(QString("color: %1").arg(muted));
    themeNotes->setContentsMargins(4, 0, 0, 0);
    themeNotes->setVisible(!notes.isEmpty());
    themeLayout->addWidget(themeNotes);
    // Four rows of pictures at most, less the height the notes take (never under two
    // rows): with thirty themes and a fault to report the dialog is as tall as with the
    // shipped themes alone, which is what fits a laptop screen.
    const int rows = (choices.size() + columns - 1) / columns;
    const int all = swatches->sizeHint().height(), oneRow = all / qMax(rows, 1);
    const int noted = notes.isEmpty() ? 0 : themeNotes->heightForWidth(width - 56) + themeLayout->spacing();
    swatchScroll->setFixedHeight(qMax(2 * oneRow, (rows <= visibleRows ? all : visibleRows * oneRow) - noted));
    // The chosen theme is in view when the dialog opens, wherever it is in the list;
    // queued, since a scroll area knows its extent only once it has been laid out.
    if (QAbstractButton *chosen = group->checkedButton())
        QMetaObject::invokeMethod(swatchScroll, [swatchScroll, chosen] { swatchScroll->ensureWidgetVisible(chosen, 0, 6); }, Qt::QueuedConnection);
    connect(copy, &QPushButton::clicked, this, [this, save, themeNotes] {
        QString error;
        const QString folder = copyTheme(settings_.theme, &error);
        const QString token = QFileInfo(folder).fileName();
        if (!folder.isEmpty()) reloadThemes();
        if (folder.isEmpty() || !isTheme(token)) {
            themeNotes->setText(folder.isEmpty() ? error : themeProblems().join("\n"));
            themeNotes->show();
            return;
        }
        themeNoteForNextDialog = QString("Copied to %1. Edit theme.ini there, then click Reload themes.").arg(QDir::toNativeSeparators(folder));
        settings_.theme = token;
        save();
    });
    connect(openFolder, &QPushButton::clicked, this, [] {
        QDir().mkpath(userThemesFolder());
        QDesktopServices::openUrl(QUrl::fromLocalFile(userThemesFolder()));
    });
    connect(reload, &QPushButton::clicked, this, [this, save] {
        reloadThemes();
        if (isTheme(settings_.theme)) {
            emit themesReloaded();
        } else {  // its folder is gone, or no longer a theme
            settings_.theme = "dark";
            save();
        }
    });
    themeLayout->addStretch();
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
    tabs->addTab(themePage, "Theme");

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
            [this, group, family, size, column, smooth, spell, preview, keyboard, backdrop, wash, moves, unfocused, fillKeys, save] {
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
                if (backdrop) backdrop->setCurrentIndex(qMax(0, backdrop->findData(fresh.backdrop)));
                if (wash) wash->setValue(fresh.textWash);
                if (moves) {
                    moves->setChecked(fresh.artMoves);
                    unfocused->setChecked(fresh.artUnfocused);
                } else if (settings_.artMoves != fresh.artMoves || settings_.artUnfocused != fresh.artUnfocused) {
                    settings_.artMoves = fresh.artMoves;
                    settings_.artUnfocused = fresh.artUnfocused;
                    save();
                }
                for (auto *button : group->buttons())  // last, since a theme change rebuilds the window
                    if (button->property("theme").toString() == fresh.theme) button->setChecked(true);
            });
}
