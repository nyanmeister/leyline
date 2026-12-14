// The page-graph lab (2026-12-11): the program's map with its layouts lettered, fed
// a real graph's links, with a load test and frame timings. No engine: pages and
// links come from two text files. The letters are the round's: A was the fixed
// layout the map replaced, and B, C and D all shipped, B as the default.
#include "graph_canvas.h"
#include "theme.h"
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QCommandLineParser>
#include <QFile>
#include <QHBoxLayout>
#include <QHash>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QShortcut>
#include <QStyle>
#include <QTextStream>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
#include <cstdio>

#define LAB_VERSION "graph round 1"

namespace {
struct Graph {
    QVector<GraphPage> pages;
    QVector<GraphTie> ties;
};

// Pages: one path per line (pages/Name.md). Links: source<TAB>target<TAB>blocks, one
// direction per line; the two directions of a pair become one tie.
Graph load(const QString &pagesFile, const QString &linksFile, QString *error) {
    Graph graph;
    QHash<QString, int> index;
    QFile pages(pagesFile);
    if (!pages.open(QIODevice::ReadOnly)) {
        *error = QStringLiteral("cannot read --pages %1").arg(pagesFile);
        return graph;
    }
    QTextStream pageLines(&pages);
    while (!pageLines.atEnd()) {
        const QString path = pageLines.readLine();
        if (path.isEmpty()) continue;
        QString title = path.section('/', -1);
        if (title.endsWith(".md")) title.chop(3);
        title.replace("___", "/");
        index.insert(path, graph.pages.size());
        graph.pages.append({path, title});
    }
    QFile links(linksFile);
    if (!links.open(QIODevice::ReadOnly)) {
        *error = QStringLiteral("cannot read --links %1").arg(linksFile);
        return graph;
    }
    QHash<quint64, int> pair;  // (low page, high page) -> its tie
    QTextStream linkLines(&links);
    while (!linkLines.atEnd()) {
        const QStringList cells = linkLines.readLine().split('\t');
        if (cells.size() < 3) continue;
        const int a = index.value(cells[0], -1), b = index.value(cells[1], -1);
        if (a < 0 || b < 0 || a == b) continue;
        const quint64 key = (quint64(std::min(a, b)) << 32) | quint32(std::max(a, b));
        const auto found = pair.constFind(key);
        if (found == pair.constEnd()) {
            pair.insert(key, graph.ties.size());
            graph.ties.append({std::min(a, b), std::max(a, b), cells[2].toInt()});
        } else {
            graph.ties[*found].weight += cells[2].toInt();
        }
    }
    return graph;
}

// The same graph ten times over, each copy tied to the next through its three most
// linked pages: a load test with a real graph's shape.
Graph tenfold(const Graph &one) {
    Graph ten;
    const int n = one.pages.size();
    QVector<int> degree(n, 0);
    for (const GraphTie &t : one.ties) {
        ++degree[t.a];
        ++degree[t.b];
    }
    QVector<int> order(n);
    for (int i = 0; i < n; ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return degree[a] > degree[b]; });
    for (int copy = 0; copy < 10; ++copy) {
        for (const GraphPage &page : one.pages)
            ten.pages.append({page.key + QString::number(copy), copy ? page.title + QStringLiteral(" ·%1").arg(copy + 1) : page.title});
        for (const GraphTie &t : one.ties) ten.ties.append({t.a + copy * n, t.b + copy * n, t.weight});
        for (int k = 0; k < 3 && k < n; ++k) ten.ties.append({order[k] + copy * n, order[k] + ((copy + 1) % 10) * n, 1});
    }
    return ten;
}
}

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    app.setApplicationName("leyline-lab-graph");
    QCommandLineParser cli;
    cli.addHelpOption();
    cli.addOption({"pages", "Page paths, one per line.", "FILE"});
    cli.addOption({"links", "Links as source<TAB>target<TAB>blocks.", "FILE"});
    cli.addOption({"theme", "Theme token, as in Options.", "TOKEN", "dark"});
    cli.addOption({"font", "Font family.", "FAMILY", "Source Sans 3"});
    cli.addOption({"pt", "Font size in points.", "PT", "11"});
    cli.addOption({"mode", "Start on b, c or d.", "LETTER", "b"});
    cli.addOption({"find", "Select the page this text finds.", "TEXT"});
    cli.addOption({"tenfold", "Start with the graph ten times over."});
    cli.addOption({"shot", "Save a picture of the window after --wait and quit.", "PNG"});
    cli.addOption({"wait", "Milliseconds before --shot.", "MS", "2500"});
    cli.addOption({"size", "Window size.", "WxH", "1800x1100"});
    cli.process(app);
    applyTheme(cli.value("theme"), app.palette(), app.style()->name());
    const Theme theme = themeFromPalette();
    QString error;
    const Graph one = load(cli.value("pages"), cli.value("links"), &error);
    if (!error.isEmpty() || one.pages.isEmpty()) {
        std::fprintf(stderr, "leyline-lab-graph: %s\n", qPrintable(error.isEmpty() ? QStringLiteral("no pages read") : error));
        return 2;
    }
    const Graph ten = tenfold(one);

    QWidget win;
    win.setWindowTitle(QStringLiteral("Leyline lab: page graph"));
    QFont font(cli.value("font"));
    font.setPointSizeF(cli.value("pt").toDouble());
    auto *canvas = new GraphCanvas(theme);
    canvas->setFont(font);

    struct Option {
        const char *letter, *name, *rule;
        GraphCanvas::Mode mode;
    };
    const Option options[] = {
        {"B", "Constellation",
         "Alive. Drag any page and its links pull the rest along. Point at a page to light its links; names appear as you zoom in.",
         GraphCanvas::Mode::Constellation},
        {"C", "Atlas",
         "Pages that link among themselves gather into islands, each named for its busiest page. All the links between two islands "
         "are one line, wider when they are many. Drag a page, or a whole island by its ground.",
         GraphCanvas::Mode::Atlas},
        {"D", "Orbit",
         "Click a page and it takes the middle: its links ring it, their links ring those, the rest wait outside. Click another to "
         "travel there.",
         GraphCanvas::Mode::Orbit},
    };
    auto *outer = new QVBoxLayout(&win);
    auto *row = new QHBoxLayout;
    auto *rule = new QLabel;
    rule->setWordWrap(true);
    auto *letters = new QButtonGroup(&win);
    const QString start = cli.value("mode").toLower();
    for (const Option &option : options) {
        auto *button = new QPushButton(QStringLiteral("%1   %2").arg(option.letter, option.name));
        button->setCheckable(true);
        button->setCursor(Qt::PointingHandCursor);
        QFont big = button->font();
        big.setPointSizeF(big.pointSizeF() * 1.35);
        big.setBold(true);
        button->setFont(big);
        button->setStyleSheet(QStringLiteral("QPushButton {padding: 7px 18px; border: 1px solid %1; border-radius: 5px; background: transparent; color: %2;}"
                                             "QPushButton:hover {border-color: %3;}"
                                             "QPushButton:checked {background: %4; color: %5; border-color: %3;}")
                                  .arg(theme.rule.name(), theme.text.name(), theme.link.name(), theme.refBg.name(), theme.link.name()));
        letters->addButton(button);
        row->addWidget(button);
        const GraphCanvas::Mode mode = option.mode;
        const QString text = QString::fromUtf8(option.rule);
        QObject::connect(button, &QPushButton::toggled, canvas, [canvas, rule, mode, text](bool on) {
            if (!on) return;
            canvas->setMode(mode);
            rule->setText(text);
            canvas->setFocus();
        });
        auto *key = new QShortcut(QKeySequence(QString::fromLatin1(option.letter)), canvas);
        key->setContext(Qt::WidgetShortcut);
        QObject::connect(key, &QShortcut::activated, button, [button] { button->setChecked(true); });
        if (start == QString::fromLatin1(option.letter).toLower()) QTimer::singleShot(0, button, [button] { button->setChecked(true); });
    }
    row->addSpacing(18);
    auto *find = new QLineEdit;
    find->setPlaceholderText("Find a page…");
    find->setClearButtonEnabled(true);
    find->setFixedWidth(240);
    row->addWidget(find);
    auto *fit = new QPushButton("Fit");
    row->addWidget(fit);
    auto *load10 = new QCheckBox(QStringLiteral("Ten times the pages"));
    row->addWidget(load10);
    row->addStretch();
    auto *readout = new QLabel;
    row->addWidget(readout);
    outer->addLayout(row);
    outer->addWidget(rule);
    outer->addWidget(canvas, 1);
    auto *status = new QLabel(QStringLiteral("Wheel zooms at the pointer · drag the background to move · B C D switch while the graph has the keyboard · F fits"));
    outer->addWidget(status);
    QPalette quiet = status->palette();
    quiet.setColor(QPalette::WindowText, theme.muted);
    status->setPalette(quiet);
    readout->setPalette(quiet);

    const Graph *shown = &one;
    QVector<int> links;
    auto show = [&](const Graph &graph) {
        shown = &graph;
        links.fill(0, graph.pages.size());
        for (const GraphTie &t : graph.ties) {
            ++links[t.a];
            ++links[t.b];
        }
        canvas->setGraph(graph.pages, graph.ties);
    };
    auto describe = [&](int page, const QString &lead) {
        return QStringLiteral("%1%2 · %3 linked page(s)").arg(lead, shown->pages[page].title).arg(links[page]);
    };
    QObject::connect(canvas, &GraphCanvas::measured, readout, [&] {
        readout->setText(QStringLiteral("%1 pages · %2 links · draw %3 ms · step %4 ms · %5   ·   %6")
                             .arg(shown->pages.size())
                             .arg(shown->ties.size())
                             .arg(canvas->paintMs(), 0, 'f', 1)
                             .arg(canvas->stepMs(), 0, 'f', 2)
                             .arg(canvas->moving() ? QStringLiteral("moving") : QStringLiteral("at rest"), QStringLiteral(LAB_VERSION)));
    });
    QObject::connect(canvas, &GraphCanvas::pageHovered, status, [&](int page) {
        if (page >= 0) status->setText(describe(page, QString()));
    });
    QObject::connect(canvas, &GraphCanvas::pageSelected, status, [&](int page) {
        status->setText(page >= 0 ? describe(page, QStringLiteral("Selected: ")) : QStringLiteral("Nothing selected"));
    });
    QObject::connect(canvas, &GraphCanvas::pageActivated, status, [&](int page) {
        status->setText(QStringLiteral("A double-click would open %1").arg(shown->pages[page].title));
    });
    QObject::connect(find, &QLineEdit::returnPressed, canvas, [&] {
        if (!canvas->find(find->text())) status->setText(QStringLiteral("No page named like “%1”").arg(find->text()));
        canvas->setFocus();
    });
    QObject::connect(fit, &QPushButton::clicked, canvas, [canvas] { canvas->fit(); });
    auto *fitKey = new QShortcut(QKeySequence("F"), canvas);
    fitKey->setContext(Qt::WidgetShortcut);
    QObject::connect(fitKey, &QShortcut::activated, canvas, [canvas] { canvas->fit(); });
    auto *clearKey = new QShortcut(QKeySequence(Qt::Key_Escape), canvas);
    clearKey->setContext(Qt::WidgetShortcut);
    QObject::connect(clearKey, &QShortcut::activated, canvas, [canvas] { canvas->clearSelection(); });
    QObject::connect(load10, &QCheckBox::toggled, canvas, [&](bool on) { show(on ? ten : one); });

    const QStringList size = cli.value("size").split('x');
    win.resize(size.value(0).toInt(), size.value(1).toInt());
    if (cli.isSet("tenfold")) load10->setChecked(true);
    else show(one);
    win.show();
    canvas->setFocus();
    if (cli.isSet("find")) QTimer::singleShot(300, canvas, [&] { canvas->find(cli.value("find")); });
    if (cli.isSet("shot"))
        QTimer::singleShot(cli.value("wait").toInt(), &app, [&] {
            win.grab().save(cli.value("shot"));
            app.quit();
        });
    return app.exec();
}
