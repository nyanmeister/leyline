// leyline-qt: Qt 6 Widgets reading/editing shell over the leyline engine.
#include "engine.h"
#include "graph_setup.h"
#include "setup_wizard.h"
#include "settings.h"
#include "spelling.h"
#include "theme.h"
#include <QTabWidget>
#include "window.h"
#include <QApplication>
#include <QEvent>
#include <QPointer>
#include <QDialog>
#include <QStyle>
#include <QFontDatabase>
#include <QIcon>
#include <QCommandLineParser>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QStyleFactory>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#ifdef Q_OS_WIN
#include <windows.h>
#include <cstdio>
// A GUI-subsystem process has no console. When started from a terminal (for
// --version, --help, --bench) attach to the parent's console so the text shows;
// a redirected stdout (a pipe or file) is inherited as is and left alone.
static void attachParentConsole() {
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (out != nullptr && out != INVALID_HANDLE_VALUE) return;
    if (!AttachConsole(ATTACH_PARENT_PROCESS)) return;
    FILE *f = nullptr;
    freopen_s(&f, "CONOUT$", "w", stdout);
    freopen_s(&f, "CONOUT$", "w", stderr);
}
#endif

// Resident set in KiB from procfs; -1 where there is none (Windows).
static long residentKiB() {
#ifdef Q_OS_LINUX
    QFile f("/proc/self/status");
    if (!f.open(QIODevice::ReadOnly)) return -1;
    for (const QByteArray &line : f.readAll().split('\n'))
        if (line.startsWith("VmRSS:")) return line.mid(6).trimmed().split(' ').first().toLong();
#endif
    return -1;
}

// Page-open benchmark. Endpoint: the outline view has painted the new page,
// then two more event-loop turns (an approximation of the two animation
// frames a Logseq page-open was measured over). One first visit and
// five warm visits per page, fixed sequence, no scrolling.
static void runBench(Window &w, const QStringList &pages, const Engine &engine) {
    struct Sample { QString page; double first = 0; QVector<double> warm; };
    auto *samples = new QVector<Sample>;
    for (const auto &p : pages) samples->push_back({p, 0, {}});
    auto *round = new int(0);
    auto *index = new int(0);
    auto *timer = new QElapsedTimer;
    auto *step = new std::function<void()>;
    *step = [&w, samples, round, index, timer, step, &engine] {
        if (*index >= samples->size()) {
            *index = 0;
            ++*round;
        }
        if (*round > 5) {
            std::printf("%-34s %10s %14s %18s\n", "page", "first ms", "warm median ms", "warm range ms");
            for (auto &s : *samples) {
                std::sort(s.warm.begin(), s.warm.end());
                double median = s.warm.size() % 2 ? s.warm[s.warm.size() / 2]
                                                  : (s.warm[s.warm.size() / 2 - 1] + s.warm[s.warm.size() / 2]) / 2;
                std::printf("%-34s %10.1f %14.1f %8.1f–%-8.1f\n", qPrintable(s.page), s.first, median, s.warm.first(), s.warm.last());
            }
            if (long kib = residentKiB(); kib >= 0)
                std::printf("resident set after benchmark: %.1f MiB\n", kib / 1024.0);
            qApp->quit();
            return;
        }
        Sample &s = (*samples)[*index];
        QMetaObject::Connection *conn = new QMetaObject::Connection;
        *conn = QObject::connect(w.outline(), &OutlineView::painted, [=, &s]() {
            QObject::disconnect(*conn);
            delete conn;
            QTimer::singleShot(0, [=, &s] {
                QTimer::singleShot(0, [=, &s] {
                    double ms = timer->nsecsElapsed() / 1e6;
                    if (*round == 0) s.first = ms; else s.warm.push_back(ms);
                    ++*index;
                    QTimer::singleShot(0, *step);
                });
            });
        });
        timer->start();
        w.go({Location::PageView, s.page, {}});
    };
    (void)engine;
    QTimer::singleShot(300, *step);
}

// The event loop, then whichever window is left (a theme change replaces the first one)
// is deleted while the engine it reads still exists.
static int runAndClose(QApplication &app) {
    const int code = app.exec();
    // A theme change leaves the old window closed with WA_DeleteOnClose, i.e. a deferred
    // delete still posted at quit. Deliver those first so the old windows are gone, then
    // only the live window(s) remain. The old loop deleted top-levels while iterating a
    // snapshot, and deleting one freed another entry it then cast — a use-after-free that
    // segfaulted on quit after a theme switch (core 2026-10-28). Casting every top-level
    // before deleting any, through a QPointer, keeps a cascade from biting even so.
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QVector<QPointer<Window>> windows;
    for (QWidget *top : QApplication::topLevelWidgets())
        if (auto *open = qobject_cast<Window *>(top)) windows.append(open);
    for (const QPointer<Window> &open : windows)
        if (open) delete open;
    return code;
}

int main(int argc, char **argv) {
#ifdef Q_OS_WIN
    attachParentConsole();
#endif
    for (int i = 1; i < argc; ++i)
        if (!std::strcmp(argv[i], "--version")) {
            // The engine rides inside this binary; name it, or two shells of one
            // version can carry different engines unnoticed (2026-10-22).
            std::printf("leyline-qt %s (engine %s, bridge %s)\n", LEYLINE_QT_VERSION,
                        std::string(leyline::engine_version()).c_str(), std::string(leyline::bridge_version()).c_str());
            return 0;
        }
    {
        // Interface scale (asked 2026-10-30): Qt reads QT_SCALE_FACTOR once, before the
        // application exists, so the saved factor is applied here. An explicit
        // environment wins; LEYLINE_SCALE_SET marks ours so a relaunch can replace it.
        QSettings saved(QSettings::IniFormat, QSettings::UserScope, "leyline", "leyline");
        const double scale = saved.value("interface/scale", 0.0).toDouble();
        if (scale > 0 && !qEnvironmentVariableIsSet("QT_SCALE_FACTOR")) {
            qputenv("QT_SCALE_FACTOR", QByteArray::number(scale));
            qputenv("LEYLINE_SCALE_SET", "1");
        }
    }
    QApplication app(argc, argv);
    QApplication::setWindowIcon(QIcon(QStringLiteral(":/icons/leyline.png")));
    // The reading font is bundled (qt/fonts, OFL) for platforms without it:
    // Windows substituted something else until 0.7.44. An installed copy wins.
    if (!QFontDatabase::hasFamily(QStringLiteral("Source Sans 3")))
        for (const char *file : {"SourceSans3-Regular.otf", "SourceSans3-Bold.otf", "SourceSans3-It.otf", "SourceSans3-BoldIt.otf"})
            QFontDatabase::addApplicationFont(QStringLiteral(":/fonts/%1").arg(QLatin1String(file)));
    // A user-local Qt image plugin can supply WebP on minimal installations.
    QCoreApplication::addLibraryPath(QDir(QStandardPaths::writableLocation(
        QStandardPaths::GenericDataLocation)).filePath("leyline/qt6-plugins"));
    QCoreApplication::setOrganizationName("leyline");
    QCoreApplication::setApplicationName("leyline-qt");
    // Application identity follows the canonical product name.
    QApplication::setApplicationDisplayName("Leyline");
    QCoreApplication::setApplicationVersion(LEYLINE_QT_VERSION);
    QCommandLineParser parser;
    parser.addHelpOption();
    parser.addOption({"archive", "Leyline source archive (SQLite)", "path"});
    parser.addOption({"source", "read Logseq pages and journals directly from this directory", "directory"});
    parser.addOption({"assets", "copied Logseq assets directory for local image previews", "path"});
    parser.addOption({"page", "page path to open, e.g. pages/Notes.md", "path"});
    parser.addOption({"graph", "open the whole graph, or the local graph with --page"});
    parser.addOption({"file-peer", "file collaboration relay through localhost (SSH forwarding between machines)", "address"});
    parser.addOption({"journals", "open the journals view"});
    parser.addOption({"search", "open a search results view", "text"});
    // Not "session": QApplication eats -session/--session for X11 session management
    // before the parser sees it (found 2026-11-01: the flag never arrived).
    parser.addOption({"restore", "restore the tabs and panes a relaunch saved to this file, then remove it", "path"});
    parser.addOption({"font", "override the reading font family for this run", "family"});
    parser.addOption({"pt", "override the reading font size for this run", "n"});
    parser.addOption({"size", "window size WxH", "wxh", "1400x900"});
    parser.addOption({"no-sidebar", "start with the sidebar hidden"});
    parser.addOption({"screenshot", "render, save a PNG and exit", "png"});
    parser.addOption({"refs", "scroll to the end (linked references) before a screenshot"});
    parser.addOption({"bench", "page-open benchmark over comma-separated page paths, then exit", "pages"});
    parser.addOption({"spelling", "report the spelling dictionary and keyboard layout in use, then exit"});
    parser.addOption({"probe", "report what this folder lets Leyline do (the save sequence, attributes, antivirus), then exit", "directory"});
    parser.process(app);
    if (parser.isSet("archive") && parser.isSet("source")) {
        std::fprintf(stderr, "leyline-qt: choose one of --archive or --source\n");
        return 2;
    }
    QString sourceDir;
    Settings settings;
    settings.load();
    // A screenshot shows a moving picture as its still: which frame is up when the
    // shot is taken is chance, and two shots of one thing should be the same file.
    if (parser.isSet("screenshot")) settings.artMoves = false;
    if (parser.isSet("probe")) {
        std::printf("%s\n", qPrintable(probeFolderReport(parser.value("probe"))));
        return 0;
    }
    if (parser.isSet("spelling")) {
        // A support check (2026-11-01, for the Windows port): which dictionary loaded,
        // from where, and which layout ranks the suggestions.
        Spelling::setKeyboard(settings.spellKeyboard);
        Spelling &spelling = Spelling::instance();
        std::printf("spell-checking: %s\n", spelling.available() ? "on" : "off (no hunspell dictionary found)");
        std::printf("language: %s\n", qPrintable(spelling.language()));
        std::printf("dictionary: %s\n", qPrintable(spelling.dictionary().isEmpty() ? QStringLiteral("none") : spelling.dictionary()));
        std::printf("keyboard: %s (setting %s, platform %s)\n", qPrintable(spelling.keyboard()), qPrintable(settings.spellKeyboard),
                    qPrintable(QGuiApplication::platformName()));
        std::printf("personal list: %s\n", qPrintable(Spelling::personalListPath(spelling.language())));
        if (spelling.available())
            std::printf("probe: 'the' %s; 'Teh' -> %s\n", spelling.knows("the") ? "known" : "UNKNOWN",
                        qPrintable(spelling.suggest("Teh").mid(0, 5).join(", ")));
        return 0;
    }
    // The desktop's palette and style as they came, before any theme is applied: the
    // reference for every later switch (applyTheme in theme.cpp).
    const QPalette desktopPalette = app.palette();
    const QString desktopStyle = app.style()->name();
    applyTheme(settings.theme, desktopPalette, desktopStyle);
    Engine engine;
    QString err;
    if (parser.isSet("font")) settings.fontFamily = parser.value("font");
    if (parser.isSet("pt")) settings.fontSize = parser.value("pt").toDouble();
    if (!parser.isSet("archive") && !parser.isSet("source")) {
        // A bare start (a double-click on the program, the menu entry): the graph
        // chooser, always (asked 2026-10-27: the first thing the primary entry
        // opens), with the graph open last time selected so Enter reopens it. With
        // no graph remembered it is the setup wizard instead.
        auto tryOpen = [&engine](const QString &path) {
            QString error;
            return engine.open(path, &error) ? QString() : error;
        };
        auto screenshotOf = [&parser](QDialog *dialog) {  // --screenshot captures the dialog, then quits
            if (!parser.isSet("screenshot")) return;
            const QString out = parser.value("screenshot");
            QTimer::singleShot(900, dialog, [dialog, out] {
                dialog->grab().save(out);
                dialog->reject();
            });
        };
        const QVector<GraphRecord> graphs = Library::graphs({});
        QString chosen;
        if (graphs.isEmpty()) {
            SetupWizard wizard(tryOpen, true, settings.font());
            screenshotOf(&wizard);
            if (wizard.exec() != QDialog::Accepted) return 0;
            chosen = wizard.path();
        } else {
            GraphChooser chooser(graphs, settings.lastSource, tryOpen, settings.font());
            QObject::connect(&chooser, &GraphChooser::forgotten, [](const QString &path) { Library::forgetGraph({}, path); });
            screenshotOf(&chooser);
            if (chooser.exec() != QDialog::Accepted) return 0;
            chosen = chooser.path();
        }
        sourceDir = QFileInfo(chosen).canonicalFilePath();
    }
    if (parser.isSet("source")) {
        QFileInfo source(parser.value("source"));
        if (!source.isDir()) {
            std::fprintf(stderr, "leyline-qt: --source must name a Logseq graph directory\n");
            return 2;
        }
        sourceDir = source.canonicalFilePath();
    }
    if (parser.isSet("assets") && !QFileInfo(parser.value("assets")).isDir()) {
        std::fprintf(stderr, "leyline-qt: --assets must name an existing directory\n");
        return 2;
    }
    QElapsedTimer openTimer;
    openTimer.start();
    const QString input = sourceDir.isEmpty() ? parser.value("archive") : sourceDir;
    if (!engine.path().isEmpty() && engine.path() == QFileInfo(input).canonicalFilePath()) {
        // already open from the bare start above
    } else if (!engine.open(input, &err)) {
        std::fprintf(stderr, "leyline-qt: %s: %s\n", qPrintable(input), qPrintable(err));
        return 1;
    }

    Theme theme = themeFromPalette();
    auto *window = new Window(engine, theme, settings);
    Window &w = *window;
    // A theme change rebuilds the window under the new palette (asked 2026-10-27: it
    // applies at once): the same graph, page and geometry, and the Options dialog open
    // again where it was. The setting is saved before the signal.
    std::function<void(Window *)> followTheme = [&](Window *current) {
        // The interface scale is read before the application exists, so it cannot change
        // in place: the same binary starts again on the same graph and view (editors
        // saved first), without the factor we set in our own environment, and this one quits.
        QObject::connect(current, &Window::relaunchRequested, current, [&app, current] {
            if (!current->finishEditors()) return;
            QStringList args;
            if (!current->sourcePath().isEmpty()) args << "--source" << current->sourcePath();
            // The whole session rides along in a file the next process reads once and
            // removes (asked 2026-11-01: the first version kept only the edited page). The
            // view flags stay as a fallback should the file not be readable there.
            const QString sessionPath = QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation))
                                            .filePath("leyline/relaunch-session.json");
            QSaveFile session(sessionPath);
            if (session.open(QIODevice::WriteOnly) &&
                session.write(QJsonDocument(current->sessionState()).toJson(QJsonDocument::Compact)) > 0 && session.commit())
                args << "--restore" << sessionPath;
            const Location loc = current->location();
            if (loc.kind == Location::PageView) args << "--page" << loc.key;
            else if (loc.kind == Location::Journals) args << "--journals";
            else if (loc.kind == Location::Search) args << "--search" << loc.key;
            else if (loc.kind == Location::Graph) args << "--graph";
            QProcess next;
            next.setProgram(QCoreApplication::applicationFilePath());
            next.setArguments(args);
            QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
            if (env.contains("LEYLINE_SCALE_SET")) {
                env.remove("QT_SCALE_FACTOR");
                env.remove("LEYLINE_SCALE_SET");
            }
            next.setProcessEnvironment(env);
            if (next.startDetached()) QTimer::singleShot(0, &app, &QCoreApplication::quit);
        });
        QObject::connect(current, &Window::themeChanged, current, [&, current](const QString &name) {
            QTimer::singleShot(0, current, [&, current, name] {  // after the dialog's own slot returns
                QDialog *options = current->findChild<QDialog *>("options");
                const QRect at = options ? options->geometry() : QRect();  // the client area, frame aside
                // The dialog that comes back shows the same tab with the same control
                // focused: a theme is picked on the Theme tab, by mouse or arrow keys,
                // and the next pick starts from there.
                const auto *tabs = options ? options->findChild<QTabWidget *>("optionTabs") : nullptr;
                const int tab = tabs ? tabs->currentIndex() : 0;
                const QString focused = options && options->focusWidget() ? options->focusWidget()->objectName() : QString();
                Window *fresh = current->rebuilt([&, name] { applyTheme(name, desktopPalette, desktopStyle); });
                if (!fresh) return;  // an editor could not be finished; the window says so
                followTheme(fresh);
                fresh->show();
                if (options) {
                    fresh->openOptions();
                    if (auto *again = fresh->findChild<QDialog *>("options")) {
                        again->setGeometry(QRect(at.topLeft(), again->size()));
                        if (auto *sameTabs = again->findChild<QTabWidget *>("optionTabs")) sameTabs->setCurrentIndex(tab);
                        if (auto *same = focused.isEmpty() ? nullptr : again->findChild<QWidget *>(focused)) same->setFocus();
                    }
                }
                current->setAttribute(Qt::WA_DeleteOnClose);
                current->close();
            });
        });
    };
    followTheme(window);
    w.setFilePeer(parser.value("file-peer"));
    if (!sourceDir.isEmpty()) w.setSourcePath(sourceDir);
    if (parser.isSet("assets")) w.setAssetsRoot(parser.value("assets"));
    else if (!sourceDir.isEmpty() && QFileInfo(QDir(sourceDir).filePath("assets")).isDir())
        w.setAssetsRoot(QDir(sourceDir).filePath("assets"));
    auto wh = parser.value("size").split('x');
    if (wh.size() == 2) w.resize(wh[0].toInt(), wh[1].toInt());
    if (parser.isSet("no-sidebar")) w.toggleSidebar();
    if (parser.isSet("bench")) {
        w.show();
        runBench(w, parser.value("bench").split(','), engine);
        return runAndClose(app);
    }
    bool restored = false;
    if (parser.isSet("restore")) {
        QFile file(parser.value("restore"));
        if (file.open(QIODevice::ReadOnly)) {
            const QJsonObject session = QJsonDocument::fromJson(file.readAll()).object();
            file.close();
            file.remove();
            w.restoreSession(session);
            restored = w.tabCount() > 0;
        }
    }
    if (restored) {}
    else if (parser.isSet("journals")) w.go({Location::Journals, {}, {}});
    else if (parser.isSet("search")) w.go({Location::Search, parser.value("search"), {}});
    else if (parser.isSet("page")) w.go({Location::PageView, parser.value("page"), {}});
    else if (!sourceDir.isEmpty()) {
        auto pages = engine.pages();
        const bool hasJournals = std::any_of(pages.begin(), pages.end(), [](const PageInfo &p) { return p.journal; });
        // A graph without journals opens on its first page; an empty graph (just
        // created) on Journals, where "Add today's entry" is.
        if (!hasJournals && !pages.isEmpty()) w.go({Location::PageView, pages.front().path, {}});
        else w.go({Location::Journals, {}, {}});
    } else w.go({Location::Journals, {}, {}});
    w.show();
    if (parser.isSet("graph")) {
        if (parser.isSet("page")) w.openGraph();
        else w.go({Location::Graph, {}, {}});
    }
    if (parser.isSet("refs")) QTimer::singleShot(200, &w, [&w] { w.scrollToReferences(); });
    if (parser.isSet("screenshot")) {
        QString out = parser.value("screenshot");
        QTimer::singleShot(900, &app, [&w, out] { w.screenshot(out); qApp->quit(); });
    }
    return runAndClose(app);
}
