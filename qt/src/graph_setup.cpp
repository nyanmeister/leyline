#include "graph_setup.h"
#include "engine.h"
#include "setup_wizard.h"
#include "text_fold.h"
#include "theme.h"
#include <QDate>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QContextMenuEvent>
#include <QListWidget>
#include <QMenu>
#include <QLocale>
#include <QPushButton>
#include "platform_probe.h"
#include <QProcess>
#include <QStandardPaths>
#include <QSysInfo>
#include <QUuid>
#include <QVBoxLayout>

QString defaultGraphParent() {
#ifdef Q_OS_WIN
    // Not Documents (asked 2026-11-01): Controlled folder access protects Documents,
    // Pictures, Music, Videos and Favorites against programs Windows does not know, and
    // an unsigned exe is one; the profile root is outside that list, so a graph here
    // works on such a machine without any allow step. Made when the first graph is.
    return QDir::toNativeSeparators(QDir::homePath() + "/Leyline");
#endif
    const QString documents = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    const QString logseq = QDir(documents).filePath("Logseq");
    if (QFileInfo(logseq).isDir()) return logseq;
    if (QFileInfo(documents).isDir()) return documents;
    return QDir::homePath();
}

QString writeProbe(const QString &dir) {
    if (!QFileInfo(dir).isDir()) return QString("%1 is not a folder").arg(dir);
    QFile probe(QDir(dir).filePath(".leyline-write-probe-" + QUuid::createUuid().toString(QUuid::WithoutBraces)));
    if (!probe.open(QIODevice::WriteOnly | QIODevice::NewOnly)) return probe.errorString();
    const bool written = probe.write("probe\n") == 6;
    probe.close();
    if (!probe.remove()) return probe.errorString();
    return written ? QString() : QString("the write did not complete");
}

QString probeFolderReport(const QString &dir) {
    QStringList out;
    const QString native = QDir::toNativeSeparators(QFileInfo(dir).absoluteFilePath());
    out << QString("leyline-qt %1 on %2; exe %3").arg(QCoreApplication::applicationVersion(), QSysInfo::prettyProductName(),
                                                      QDir::toNativeSeparators(QCoreApplication::applicationFilePath()));
    out << "folder: " + native;
    const QFileInfo info(dir);
    if (!info.exists()) return (out << "exists: no").join('\n');
    out << QString("exists: %1; writable by this user (Qt): %2").arg(info.isDir() ? "folder" : "not a folder", info.isWritable() ? "yes" : "no");
#ifdef Q_OS_WIN
    const QStringList flags = nativeFolderFlags(native);
    out << "attributes: " + (flags.isEmpty() ? QString("plain") : flags.join(", "));
    for (const char *var : {"OneDrive", "OneDriveConsumer", "OneDriveCommercial"})
        if (const QString root = qEnvironmentVariable(var); !root.isEmpty() && native.startsWith(QDir::toNativeSeparators(root), Qt::CaseInsensitive))
            out << QString("inside %1 sync root %2").arg(QLatin1String(var), root);
#endif
    auto step = [&](const QString &what, const QString &error) { out << QString("%1: %2").arg(what, error.isEmpty() ? "ok" : "REFUSED: " + error); };
    const QString stem = QDir(dir).filePath(".leyline-probe-" + QUuid::createUuid().toString(QUuid::WithoutBraces));
    QFile first(stem + ".md");
    QString error;
    if (!first.open(QIODevice::WriteOnly | QIODevice::NewOnly)) error = first.errorString();
    else if (first.write("- probe\n") != 8) error = "short write";
    first.close();
    step("create a file", error);
    if (error.isEmpty()) {
        QFile temp(stem + ".tmp");
        if (!temp.open(QIODevice::WriteOnly | QIODevice::NewOnly)) error = temp.errorString();
        else temp.write("- replaced\n");
        temp.close();
        step("create the temporary file", error);
        if (error.isEmpty()) {
            // What a save does: the temporary file renamed over the page (std::fs::rename;
            // MoveFileEx REPLACE_EXISTING on Windows, which an open handle without
            // share-delete refuses).
            error = renameOverNative(QDir::toNativeSeparators(stem + ".tmp"), QDir::toNativeSeparators(stem + ".md"));
            step("rename the temporary file over it", error);
        }
        QFile::remove(stem + ".tmp");
        step("remove the file", QFile::remove(stem + ".md") ? QString() : QString("could not remove"));
    }
    const QString sub = QDir(dir).filePath("logseq");
    const bool had = QFileInfo(sub).exists();
    error = QDir().mkpath(sub) ? QString() : QString("could not create");
    step(had ? "logseq/ subfolder already present" : "create the logseq/ subfolder", error);
    if (!had && error.isEmpty()) QDir().rmdir(sub);
#ifdef Q_OS_WIN
    QProcess ps;
    ps.start("powershell", {"-NoProfile", "-NonInteractive", "-Command",
                            "Get-CimInstance -Namespace root/SecurityCenter2 -ClassName AntiVirusProduct | ForEach-Object { $_.displayName + ' (state ' + $_.productState + ')' }"});
    if (ps.waitForFinished(8000) && ps.exitCode() == 0) {
        const QString names = QString::fromLocal8Bit(ps.readAllStandardOutput()).trimmed().replace('\n', "; ").replace('\r', "");
        out << "antivirus registered with Windows: " + (names.isEmpty() ? QString("none listed") : names);
    } else {
        ps.kill();
        out << "antivirus registered with Windows: could not ask";
    }
    ps.start("powershell", {"-NoProfile", "-NonInteractive", "-Command", "(Get-MpPreference).EnableControlledFolderAccess"});
    if (ps.waitForFinished(8000) && ps.exitCode() == 0) {
        const QString v = QString::fromLocal8Bit(ps.readAllStandardOutput()).trimmed();
        out << "Defender controlled folder access: " + (v == "1" ? QString("ON") : v == "0" ? QString("off") : v == "2" ? QString("audit") : v);
    } else ps.kill();
#endif
    return out.join('\n');
}

bool isRefusedWrite(const QString &error) {
    return error.contains("(os error 5)") || error.contains("(os error 13)") ||
           error.contains("Access is denied", Qt::CaseInsensitive) || error.contains("Permission denied", Qt::CaseInsensitive);
}

QString explainRefusedWrite(const QString &path, const QString &error) {
    QString why = error.trimmed();
    if (why.endsWith('.')) why.chop(1);
#ifdef Q_OS_WIN
    const QString elsewhere = QDir::toNativeSeparators(QDir::homePath() + "/Leyline");
    return QString("Windows did not let Leyline write in %1 (%2).\n\n"
                   "Leyline keeps a marker in a graph's folder and replaces page files when it saves, so it "
                   "needs to write there. The usual cause is Controlled folder access (Windows Security \u203a "
                   "Virus & threat protection \u203a Ransomware protection), which blocks programs it does not "
                   "know from changing Documents, Desktop and Pictures. Either allow leyline-qt.exe there (Allow "
                   "an app through Controlled folder access \u203a Recently blocked apps), or keep the graph in "
                   "a folder outside those, such as %3.")
        .arg(QDir::toNativeSeparators(path), why, elsewhere);
#else
    return QString("Leyline cannot write in %1 (%2). A graph's folder must be writable by you: Leyline keeps a "
                   "marker in it and replaces page files when it saves. Check the folder's permissions or "
                   "choose another folder.")
        .arg(path, why);
#endif
}

QString createGraph(const QString &parent, const QString &name, QString *error) {
    auto fail = [&](const QString &why) {
        if (error) *error = why;
        return QString();
    };
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty()) return fail("Give the graph a name");
    // A graph folder follows the page file-name rules (decided 2026-10-20): the
    // same folder must open on Windows, and Logseq names the graph after it.
    const QString problem = Engine::pageNameProblem(trimmed);
    if (!problem.isEmpty()) return fail(problem);
    if (trimmed.contains('/') || trimmed.contains('\\')) return fail("A graph name cannot contain a path separator");
    if (!parent.isEmpty() && !QFileInfo(parent).exists() && QDir::cleanPath(parent) == QDir::cleanPath(defaultGraphParent()))
        QDir().mkpath(parent);  // the default location exists once something goes in it
    if (parent.isEmpty() || !QFileInfo(parent).isDir()) return fail("Choose an existing folder to create the graph in");
    if (const QString refusal = writeProbe(parent); !refusal.isEmpty()) return fail(explainRefusedWrite(parent, refusal));
    QDir root(QDir(parent).filePath(trimmed));
    if (root.exists() && !root.isEmpty(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden))
        return fail(QString("%1 already exists and is not empty").arg(root.path()));
    for (const char *sub : {"pages", "journals", "logseq"})
        if (!root.mkpath(QString::fromLatin1(sub))) return fail(QString("Could not create %1/%2").arg(root.path(), sub));
    // Only the keys Leyline reads; Logseq fills in the rest from its defaults, so the
    // folder opens in either program. Formats are Logseq's defaults, spelled out so
    // the journal file names and titles are the same on both sides.
    QFile config(root.filePath("logseq/config.edn"));
    if (config.exists()) return fail(root.filePath("logseq/config.edn") + " already exists");
    if (!config.open(QIODevice::WriteOnly | QIODevice::NewOnly)) return fail("Could not write " + config.fileName());
    const QByteArray edn = QString(
        "{:meta/version 1\n"
        " ;; Created by Leyline on %1. Logseq merges this with its defaults.\n"
        " :preferred-format :markdown\n"
        " :journal/page-title-format \"MMM do, yyyy\"\n"
        " :journal/file-name-format \"yyyy_MM_dd\"}\n")
        .arg(QDate::currentDate().toString(Qt::ISODate)).toUtf8();
    if (config.write(edn) != edn.size() || !config.flush()) return fail("Could not write " + config.fileName());
    config.close();
    return QFileInfo(root.path()).canonicalFilePath();
}

NewGraphForm::NewGraphForm(QWidget *parent) : QWidget(parent) {
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    auto *form = new QFormLayout;
    name_ = new QLineEdit;
    name_->setObjectName("graphName");
    name_->setPlaceholderText("My notes");
    form->addRow("Name", name_);
    auto *where = new QHBoxLayout;
    location_ = new QLineEdit(defaultGraphParent());
    location_->setObjectName("graphLocation");
    auto *browse = new QPushButton("Browse…");
    browse->setAutoDefault(false);
    where->addWidget(location_, 1);
    where->addWidget(browse);
    form->addRow("In folder", where);
    layout->addLayout(form);
    preview_ = new QLabel;
    preview_->setObjectName("graphPreview");
    preview_->setWordWrap(true);
    layout->addWidget(preview_);
    error_ = new QLabel;
    error_->setObjectName("graphError");
    error_->setWordWrap(true);
    error_->setStyleSheet("color: #e9a16b");
    layout->addWidget(error_);
    connect(browse, &QPushButton::clicked, this, [this] {
        const QString chosen = QFileDialog::getExistingDirectory(
            this, "Folder to create the graph in", location_->text(),
            QFileDialog::ShowDirsOnly | QFileDialog::DontUseNativeDialog);
        if (!chosen.isEmpty()) location_->setText(chosen);
    });
    connect(name_, &QLineEdit::textChanged, this, &NewGraphForm::preview);
    connect(location_, &QLineEdit::textChanged, this, &NewGraphForm::preview);
    preview();
}

QString NewGraphForm::name() const { return name_->text(); }
QString NewGraphForm::location() const { return location_->text(); }
void NewGraphForm::setName(const QString &name) { name_->setText(name); }
void NewGraphForm::setLocation(const QString &location) { location_->setText(location); }
void NewGraphForm::focusName() { name_->setFocus(); }

void NewGraphForm::preview() {
    const QString name = name_->text().trimmed();
    preview_->setText(name.isEmpty() ? QString("The graph gets its own folder with pages, journals and a Logseq config.")
                                     : QString("Creates %1").arg(QDir(location_->text()).filePath(name)));
    // A folder that refuses writes is said so here, before a name is typed into it;
    // probed once per folder, not per keystroke.
    const QString location = location_->text();
    if (location != probedLocation_) {
        probedLocation_ = location;
        const QString refusal = QFileInfo(location).isDir() ? writeProbe(location) : QString();
        probeMessage_ = refusal.isEmpty() ? QString() : explainRefusedWrite(location, refusal);
    }
    error_->setText(probeMessage_);
    emit changed();
}

QString NewGraphForm::create() {
    QString error;
    const QString path = createGraph(location_->text(), name_->text(), &error);
    if (path.isEmpty()) error_->setText(isRefusedWrite(error) ? explainRefusedWrite(location_->text(), error) : error);
    return path;
}

namespace {
QString openedText(const QDateTime &opened) {
    if (!opened.isValid()) return {};
    const QDate day = opened.date(), today = QDate::currentDate();
    if (day == today) return "today";
    if (day == today.addDays(-1)) return "yesterday";
    return QLocale().toString(day, day.year() == today.year() ? "MMM d" : "MMM d, yyyy");
}
QString count(int n, const QString &one) {
    return n < 0 ? QString("— %1s").arg(one) : QString("%1 %2%3").arg(n).arg(one, n == 1 ? "" : "s");
}
}  // namespace

void fillGraphList(QListWidget *list, const QVector<GraphRecord> &graphs, bool compact, const QString &filter) {
    const Theme theme = themeFromPalette();
    list->setResizeMode(QListView::Adjust);  // the row widgets follow the list's width
    list->clear();
    const QString home = QDir::homePath();
    for (const GraphRecord &graph : graphs) {
        if (!filter.isEmpty() && !foldText(graph.name).contains(foldText(filter))) continue;  // as the page filter
        const bool gone = !QFileInfo(graph.path).isDir();
        QString where = graph.path;
        if (where == home || where.startsWith(home + '/')) where = '~' + where.mid(home.size());
        QFont small = list->font();
        small.setPointSizeF(small.pointSizeF() * 0.85);
        QStringList detail;
        if (!compact) detail << QFontMetrics(small).elidedText(where, Qt::ElideMiddle, 300);  // counts stay in view
        if (gone) detail << "folder is gone";
        else {
            detail << count(graph.pages, "page");
            if (!compact) detail << count(graph.journals, "journal");
        }
        QString when = openedText(graph.opened);
        if (compact && !when.isEmpty() && !gone) detail << when;
        if (!compact && list->count() == 0 && !when.isEmpty()) when = "opened " + when;
        auto *row = new QWidget;
        auto *across = new QHBoxLayout(row);
        across->setContentsMargins(compact ? 4 : 12, compact ? 3 : 6, compact ? 4 : 12, compact ? 3 : 6);
        auto *lines = new QVBoxLayout;
        lines->setSpacing(compact ? 0 : 2);
        auto *name = new QLabel(graph.name);
        QFont font = list->font();
        if (!compact) font.setBold(true);  // Source Sans 3 ships Regular and Bold: DemiBold fell back to Regular
        name->setFont(font);
        auto *below = new QLabel(detail.join(" · "));
        below->setFont(small);
        for (auto *label : {name, below}) label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        const QString muted = QString("color: %1").arg(theme.muted.name());
        below->setStyleSheet(muted);
        if (gone) name->setStyleSheet(muted);
        lines->addWidget(name);
        lines->addWidget(below);
        across->addLayout(lines, 1);
        if (!compact) {
            auto *date = new QLabel(when);
            date->setFont(small);
            date->setStyleSheet(muted);
            across->addWidget(date, 0, Qt::AlignRight | Qt::AlignVCenter);
        }
        auto *item = new QListWidgetItem(list);
        item->setData(Qt::UserRole, graph.path);
        item->setToolTip(graph.path);
        if (gone) item->setFlags(Qt::NoItemFlags);  // keys and clicks pass it by
        item->setSizeHint(QSize(0, row->sizeHint().height()));  // as wide as the list, no wider
        list->setItemWidget(item, row);
    }
}

GraphChooser::GraphChooser(const QVector<GraphRecord> &graphs, const QString &preselect,
                           std::function<QString(const QString &)> tryOpen, const QFont &font, QWidget *parent)
    : QDialog(parent), tryOpen_(std::move(tryOpen)) {
    setWindowTitle("Leyline");
    if (font != QFont()) setFont(font);  // before the rows, whose heights follow it
    const Theme theme = themeFromPalette();
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(24, 20, 24, 20);
    layout->setSpacing(10);
    auto *title = new QLabel("Leyline");
    QFont big = title->font();
    big.setPointSizeF(big.pointSizeF() * 1.6);
    big.setWeight(QFont::DemiBold);
    title->setFont(big);
    layout->addWidget(title);
    auto *buttons = new QHBoxLayout;
    auto *quit = new QPushButton("Quit");
    quit->setObjectName("chooserQuit");
    quit->setAutoDefault(false);
    connect(quit, &QPushButton::clicked, this, &QDialog::reject);
    auto *lead = new QLabel("Open a graph. Enter opens the first; a folder's name is its graph's name.");
    lead->setStyleSheet(QString("color: %1").arg(theme.muted.name()));
    layout->addWidget(lead);
    list_ = new QListWidget;
    list_->setObjectName("chooserGraphs");
    list_->setFrameShape(QFrame::NoFrame);
    list_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    list_->setSpacing(3);
    list_->setStyleSheet(QString("QListWidget {background: transparent;}"
                                 "QListWidget::item {background: %1; border: 1px solid transparent; border-radius: 4px;}"
                                 "QListWidget::item:selected {background: %2; border-color: %3;}")
                             .arg(theme.raised.name(), theme.refBg.name(), theme.accent.name()));
    fillGraphList(list_, graphs, false);
    layout->addWidget(list_, 1);
    const QString wanted = QFileInfo(preselect).canonicalFilePath();
    int first = -1;
    for (int i = 0; i < list_->count(); ++i) {
        if (!(list_->item(i)->flags() & Qt::ItemIsEnabled)) continue;
        if (first < 0) first = i;
        if (!wanted.isEmpty() && list_->item(i)->data(Qt::UserRole).toString() == wanted) { first = i; break; }
    }
    if (first >= 0) list_->setCurrentRow(first);
    connect(list_, &QListWidget::itemActivated, this, &GraphChooser::openSelected);
    auto *open = new QPushButton("Open another folder…");
    open->setObjectName("chooserOpen");
    open->setAutoDefault(false);  // Enter belongs to the list
    auto *create = new QPushButton("New graph…");
    create->setObjectName("chooserNew");
    create->setAutoDefault(false);
    buttons->addWidget(open);
    buttons->addWidget(create);
    buttons->addStretch();
    buttons->addWidget(quit);
    connect(open, &QPushButton::clicked, this, &GraphChooser::openFolder);
    connect(create, &QPushButton::clicked, this, &GraphChooser::newGraph);
    list_->setFocus();
    message_ = new QLabel;
    message_->setObjectName("chooserMessage");
    message_->setWordWrap(true);
    message_->setStyleSheet("color: #e9a16b");
    layout->addWidget(message_);
    layout->addLayout(buttons);
    setMinimumSize(480, 320);
    resize(640, 420);
}

void GraphChooser::setMessage(const QString &text) { message_->setText(text); }

void GraphChooser::attempt(const QString &path) {
    if (path.isEmpty()) return;
    const QString error = tryOpen_(path);
    if (!error.isEmpty()) {
        message_->setText(isRefusedWrite(error) ? explainRefusedWrite(path, error) : QString("%1: %2").arg(path, error));
        return;
    }
    path_ = path;
    accept();
}

void GraphChooser::openSelected() {
    const QListWidgetItem *item = list_ ? list_->currentItem() : nullptr;
    if (item && (item->flags() & Qt::ItemIsEnabled)) attempt(item->data(Qt::UserRole).toString());
}

void GraphChooser::openFolder() {
    attempt(QFileDialog::getExistingDirectory(this, "Open Logseq graph folder", defaultGraphParent(),
                                              QFileDialog::ShowDirsOnly | QFileDialog::DontUseNativeDialog));
}

void GraphChooser::newGraph() {
    SetupWizard wizard(tryOpen_, false, font(), this);
    if (wizard.exec() != QDialog::Accepted) return;
    path_ = wizard.path();  // the wizard opened it already
    accept();
}

// A right-click on a row: "Forget this graph" takes it off the list and tells the
// owner to drop its record. The folder is not touched (asked 2026-10-27: a stale
// scratch graph sat in the real list with no way out).
void GraphChooser::contextMenuEvent(QContextMenuEvent *event) {
    if (!list_) return;
    QListWidgetItem *item = list_->itemAt(list_->viewport()->mapFrom(this, event->pos()));
    if (!item) return;
    list_->setCurrentItem(item);
    QMenu menu(this);
    QAction *forget = menu.addAction("Forget this graph");
    forget->setObjectName("chooserForget");
    if (menu.exec(event->globalPos()) == forget) forgetSelected();
    event->accept();
}

void GraphChooser::forgetSelected() {
    if (!list_ || !list_->currentItem()) return;
    const int row = list_->currentRow();
    const QString path = list_->currentItem()->data(Qt::UserRole).toString();
    delete list_->takeItem(row);
    for (int i = std::min(row, list_->count() - 1); i >= 0; --i)
        if (list_->item(i)->flags() & Qt::ItemIsEnabled) { list_->setCurrentRow(i); break; }
    emit forgotten(path);
}
