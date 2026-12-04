// leyline-lab: a behaviour lab. One floating window shows the same editor two or
// three times, lettered, each wired to a different variant of a behaviour under
// decision; the owner types into each and answers with a letter (asked
// 2026-10-21, after static mockups could not settle keyboard behaviour). The
// lab links no engine so a variant change rebuilds in seconds. lab/float.sh
// puts the window on the desktop and takes it down by PID.
//
// Round 1 (2026-10-21): tag/page-reference completion. Pick: B, now the
// default CompleterVariant in src/completer.h.
#include "completer.h"
#include "search.h"
#include "theme.h"
#include <QApplication>
#include <QCommandLineParser>
#include <QFile>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QPalette>
#include <QPlainTextEdit>
#include <QStyleFactory>
#include <QTextCursor>
#include <QVBoxLayout>
#include <cstdio>
#include <cstring>

#define LAB_VERSION "0.2.0"

struct LabVariant {
    QString letter, title, rule;
    CompleterVariant completer;
};

// Same dark fallback as leyline-qt's main.cpp.
static void forceDarkIfLight() {
    QPalette p = qApp->palette();
    if (p.color(QPalette::Window).lightness() < 128) return;
    QPalette d;
    d.setColor(QPalette::Window, QColor("#2b2b2b"));
    d.setColor(QPalette::WindowText, QColor("#e6e6e6"));
    d.setColor(QPalette::Base, QColor("#1e1e1e"));
    d.setColor(QPalette::AlternateBase, QColor("#262626"));
    d.setColor(QPalette::Text, QColor("#e6e6e6"));
    d.setColor(QPalette::Button, QColor("#2b2b2b"));
    d.setColor(QPalette::ButtonText, QColor("#e6e6e6"));
    d.setColor(QPalette::Highlight, QColor("#3c8ce6"));
    d.setColor(QPalette::HighlightedText, QColor("#ffffff"));
    d.setColor(QPalette::PlaceholderText, QColor("#8a8a8a"));
    qApp->setStyle(QStyleFactory::create("Fusion"));
    qApp->setPalette(d);
}

// "name<TAB>refs" per line (see the lab-20261021 review folder for the pipeline).
static QVector<PageName> loadNames(const QString &path) {
    QVector<PageName> names;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return names;
    for (const QByteArray &line : f.readAll().split('\n')) {
        const QString s = QString::fromUtf8(line).trimmed();
        if (s.isEmpty()) continue;
        const int tab = s.lastIndexOf('\t');
        names.push_back({tab < 0 ? s : s.left(tab), tab < 0 ? 0 : s.mid(tab + 1).toInt()});
    }
    return names;
}

static QWidget *pane(const LabVariant &v, const QVector<PageName> &names, const QFont &font,
                     const Theme &theme, const QString &seed) {
    auto *box = new QFrame;
    box->setFrameShape(QFrame::StyledPanel);
    auto *layout = new QVBoxLayout(box);
    auto *title = new QLabel(QStringLiteral("<b style='font-size:20pt'>%1</b>&nbsp;&nbsp;%2").arg(v.letter, v.title));
    auto *rule = new QLabel(v.rule);
    rule->setWordWrap(true);
    QPalette muted = rule->palette();
    muted.setColor(QPalette::WindowText, theme.muted);
    rule->setPalette(muted);
    auto *edit = new QPlainTextEdit;
    edit->setFont(font);
    edit->setFrameShape(QFrame::NoFrame);
    QPalette tint = edit->palette();
    tint.setColor(QPalette::Base, theme.edit);
    edit->setPalette(tint);
    edit->setPlainText(seed);
    QTextCursor cur = edit->textCursor();
    cur.movePosition(QTextCursor::End);
    edit->setTextCursor(cur);
    new TagCompleter(edit, [names] { return names; }, v.completer, edit);
    layout->addWidget(title);
    layout->addWidget(rule);
    layout->addWidget(edit, 1);
    return box;
}

int main(int argc, char **argv) {
    for (int i = 1; i < argc; ++i)
        if (!std::strcmp(argv[i], "--version")) {
            std::printf("leyline-lab %s\n", LAB_VERSION);
            return 0;
        }
    QApplication app(argc, argv);
    app.setApplicationName("leyline-lab");
    forceDarkIfLight();

    QCommandLineParser cli;
    cli.addHelpOption();
    cli.addOption({"round", "Which lab round: completion or search.", "ROUND", "search"});
    cli.addOption({"blocks", "Every block of a graph as page<TAB>depth<TAB>text (search round).", "FILE"});
    cli.addOption({"names", "Page names with reference counts, one 'name<TAB>refs' per line.", "FILE"});
    cli.addOption({"font", "Font family.", "FAMILY", "Source Sans 3"});
    cli.addOption({"size", "Font size in points.", "PT", "12"});
    cli.addOption({"seed", "Text each pane starts with.", "TEXT",
                   "Vincent Trench knows Lyza Bauer by reputation. He was introduced to each of them "
                   "with real names, including "});
    cli.process(app);
    if (cli.value("round") == "search") {
        QFont font(cli.value("font"));
        font.setPointSizeF(cli.value("size").toDouble());
        QString error;
        QWidget *win = searchLabWindow(cli.value("blocks"), font, themeFromPalette(), &error);
        if (!win) {
            std::fprintf(stderr, "leyline-lab: %s\n", qPrintable(error));
            return 2;
        }
        win->show();
        return app.exec();
    }
    const QVector<PageName> names = loadNames(cli.value("names"));
    if (names.isEmpty()) {
        std::fprintf(stderr, "leyline-lab: no names read from --names %s\n", qPrintable(cli.value("names")));
        return 2;
    }
    QFont font(cli.value("font"));
    font.setPointSizeF(cli.value("size").toDouble());
    const Theme theme = themeFromPalette();

    const QVector<LabVariant> variants = {
        {"A", "Logseq-faithful",
         "A bare # ends at a space; #[[ and [[ take spaces.\nEnter accepts. Alphabetical, prefix matches first.",
         {false, true, false, false}},
        {"B", "Space-tolerant, Enter or Tab (shipped)",
         "A bare # keeps matching across spaces while some page still matches; accepting a spaced "
         "name writes #[[Name]].\nEnter or Tab accepts. Alphabetical, prefix matches first.",
         {true, true, true, false}},
        {"C", "Space-tolerant, Tab only, most-referenced first",
         "As B, but only Tab accepts (Enter stays the block split), and within a tier the pages "
         "you reference most come first, with the count shown.",
         {true, false, true, true}},
    };

    QWidget win;
    win.setWindowTitle(QStringLiteral("Leyline lab: tag completion, round 1"));
    auto *outer = new QVBoxLayout(&win);
    auto *head = new QLabel(QStringLiteral(
        "Type <b>#</b>, <b>#[[</b> or <b>[[</b> in each pane, against the sample page names "
        "(%1 pages). Up/Down pick, Esc closes the popup. Each pane is one block. Reply with a letter.")
                                .arg(names.size()));
    head->setWordWrap(true);
    outer->addWidget(head);
    auto *row = new QHBoxLayout;
    for (const LabVariant &v : variants) row->addWidget(pane(v, names, font, theme, cli.value("seed")), 1);
    outer->addLayout(row, 1);
    auto *foot = new QLabel(QStringLiteral("leyline-lab %1 · %2 %3 pt").arg(LAB_VERSION, font.family()).arg(font.pointSizeF()));
    QPalette muted = foot->palette();
    muted.setColor(QPalette::WindowText, theme.muted);
    foot->setPalette(muted);
    outer->addWidget(foot);
    win.resize(1560, 520);
    win.show();
    return app.exec();
}
