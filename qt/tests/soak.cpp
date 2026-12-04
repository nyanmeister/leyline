// Freeze soak (asked 2026-10-27): the owner once came back to a frozen window on
// a real graph after a page had been edited outside the program, and nobody has
// a repro. This harness opens the real Window on a copy of that graph, opens a
// block editor on a big page, lets an outside writer do one thing to the file for
// a while, and watches the main thread from another thread. It changes nothing in
// the product; it is a hunt, not a test that is expected to pass.
//
//   leyline-soak <pattern> [seconds] [run-dir]
//
// The graph is copied from $SOAK_PRISTINE (default /tmp/leyline-freeze/pristine,
// a copy of any real Logseq graph) into <run-dir>/graph, and every XDG directory points inside <run-dir>,
// so the real database is never touched. One pattern per process: a freeze ends
// the process (exit 3) after printing the main thread's stack.
#include "engine.h"
#include "location.h"
#include "reader.h"
#include "outline.h"
#include "settings.h"
#include "theme.h"
#include "window.h"
#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QLabel>
#include <QPlainTextEdit>
#include <QProcess>
#include <QSettings>
#include <QTimer>
#include <QtTest>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <random>
#include <sstream>
#include <string>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
const Clock::time_point start = Clock::now();
int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
}
void sleepMs(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

// ---- Heartbeat and watchdog ------------------------------------------------
std::atomic<int64_t> lastBeat{0}, maxGap{0};
std::atomic<const char *> phase{"setup"}, stallPhase{nullptr};
std::atomic<bool> watching{false}, exitOnFreeze{true};
std::string pattern, runDir;
struct Stall { int64_t at, ms; std::string phase; };
std::mutex stallMutex;
std::vector<Stall> stalls;
std::atomic<int> stacksTaken{0};

void setPhase(const char *p) { phase = p; }
std::string slurp(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
}
// The main thread's stack (and every other thread's), from outside the process.
void dumpStack(const char *why) {
    const int n = ++stacksTaken;
    const std::string out = runDir + "/stack-" + std::to_string(n) + ".txt";
    // eu-stack exits nonzero when any one thread fails to unwind, so fall back
    // to gdb only when it printed no frames at all. No debuginfod: it stalls
    // the dump for many seconds fetching symbols.
    const std::string pid = std::to_string(getpid());
    const std::string cmd = "export DEBUGINFOD_URLS=; timeout 30 eu-stack -p " + pid + " >'" + out + "' 2>&1; grep -q '^#0' '" + out +
                            "' || timeout 60 gdb -p " + pid + " -batch -ex 'thread apply all bt' >>'" + out + "' 2>&1";
    std::fprintf(stderr, "STACK %d (%s, phase %s, gap %lld ms) -> %s\n", n, why, phase.load(),
                 (long long)(nowMs() - lastBeat), out.c_str());
    if (std::system(cmd.c_str()) != 0) std::fprintf(stderr, "stack tool failed\n");
    std::fprintf(stderr, "%s\n", slurp(out).c_str());
}
void watchdog() {
    bool stacked = false, frozen = false;
    for (;;) {
        sleepMs(25);
        if (!watching) { stacked = frozen = false; continue; }
        const int64_t gap = nowMs() - lastBeat;
        if (gap > 300 && !stallPhase) stallPhase = phase.load();
        if (gap < 300) stacked = frozen = false;
        if (gap > 1500 && !stacked && stacksTaken < 8) { stacked = true; dumpStack("stall"); }
        if (gap > 5000 && !frozen) {
            frozen = true;
            std::fprintf(stderr, "FROZEN %s phase=%s\n", pattern.c_str(), stallPhase.load() ? stallPhase.load() : "?");
            std::system(("import -window root -display \"$DISPLAY\" '" + runDir + "/frozen.png' 2>/dev/null").c_str());
            dumpStack("frozen");
            if (exitOnFreeze) {
                std::fprintf(stdout, "RESULT %s outcome=FROZEN phase=%s maxgap=>5000\n", pattern.c_str(),
                             stallPhase.load() ? stallPhase.load() : "?");
                std::fflush(stdout);
                _exit(3);
            }
        }
        if (gap > 60000) {
            std::fprintf(stdout, "RESULT %s outcome=FROZEN(60s) phase=%s\n", pattern.c_str(), phase.load());
            std::fflush(stdout);
            _exit(3);
        }
    }
}
void beat() {
    const int64_t now = nowMs(), gap = now - lastBeat.exchange(now);
    if (!watching) return;
    if (gap > maxGap) maxGap = gap;
    if (gap >= 400) {
        const char *p = stallPhase.load() ? stallPhase.load() : phase.load();
        std::lock_guard<std::mutex> lock(stallMutex);
        stalls.push_back({now - gap, gap, p});
        std::fprintf(stderr, "stall %lld ms at %.1f s in %s\n", (long long)gap, (now - gap) / 1000.0, p);
    }
    stallPhase = nullptr;
}

// ---- CPU accounting from /proc --------------------------------------------
struct ThreadTicks { std::string comm; long long ticks; };
std::map<int, ThreadTicks> threadTicks() {
    std::map<int, ThreadTicks> out;
    DIR *dir = opendir("/proc/self/task");
    if (!dir) return out;
    while (dirent *e = readdir(dir)) {
        if (e->d_name[0] == '.') continue;
        const std::string s = slurp(std::string("/proc/self/task/") + e->d_name + "/stat");
        const auto open = s.find('('), close = s.rfind(')');
        if (open == std::string::npos || close == std::string::npos) continue;
        std::istringstream rest(s.substr(close + 2));
        std::string f;
        long long utime = 0, stime = 0;
        for (int i = 3; i <= 15 && rest >> f; ++i) {
            if (i == 14) utime = std::stoll(f);
            if (i == 15) stime = std::stoll(f);
        }
        out[std::atoi(e->d_name)] = {s.substr(open + 1, close - open - 1), utime + stime};
    }
    closedir(dir);
    return out;
}
struct CpuWindow {
    std::map<int, ThreadTicks> before;
    int64_t at = 0;
    void begin() { before = threadTicks(); at = nowMs(); }
    // Whole-process percentage of one core, plus the busiest threads.
    std::string end(double *total) {
        const auto after = threadTicks();
        const double secs = std::max<int64_t>(1, nowMs() - at) / 1000.0, hz = sysconf(_SC_CLK_TCK);
        std::vector<std::pair<double, std::string>> rows;
        double sum = 0;
        for (const auto &[tid, t] : after) {
            const auto b = before.find(tid);
            const double pct = 100.0 * (t.ticks - (b == before.end() ? 0 : b->second.ticks)) / hz / secs;
            sum += pct;
            if (pct >= 1) rows.push_back({pct, t.comm + "/" + std::to_string(tid)});
        }
        std::sort(rows.rbegin(), rows.rend());
        std::string top;
        for (size_t i = 0; i < rows.size() && i < 5; ++i)
            top += (i ? ", " : "") + rows[i].second + " " + std::to_string(int(rows[i].first + .5)) + "%";
        *total = sum;
        return top;
    }
};

// ---- File operations from the outside writer --------------------------------
bool writeTrunc(const std::string &path, const std::string &data) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return false;
    const bool ok = ::write(fd, data.data(), data.size()) == ssize_t(data.size());
    ::close(fd);
    return ok;
}
bool writeRename(const std::string &path, const std::string &data) {
    const std::string tmp = path.substr(0, path.rfind('/') + 1) + ".soak.tmp";
    return writeTrunc(tmp, data) && ::rename(tmp.c_str(), path.c_str()) == 0;
}
// "- soak marker N" is appended to the soak pages before the engine opens; a
// writer bumps N, which changes one block the editor is not on.
std::string bumpMarker(std::string text, int n) {
    const std::string key = "- soak marker ";
    const auto at = text.find(key);
    if (at == std::string::npos) return text + key + std::to_string(n) + "\n";
    const auto stop = text.find_first_of("\r\n", at);
    return text.replace(at, (stop == std::string::npos ? text.size() : stop) - at, key + std::to_string(n));
}
std::string stamp(const std::string &path) {
    struct stat st {};
    if (::lstat(path.c_str(), &st) != 0) return "missing";
    return std::to_string(st.st_ino) + ":" + std::to_string(st.st_size) + ":" + std::to_string(st.st_mtim.tv_sec) +
           "." + std::to_string(st.st_mtim.tv_nsec) + ":" + std::to_string(st.st_mode);
}
// One "normalisation" a sync tool might apply: rotate through toggling a
// collapsed:: line under the first bullet, flipping the trailing newline, and CRLF.
std::string normalise(std::string text, int k) {
    switch (k % 3) {
    case 0: {
        const std::string line = "  collapsed:: true";
        const auto first = text.find("\n- ");
        if (first == std::string::npos) return text;
        const auto eol = text.find('\n', first + 1);
        if (eol == std::string::npos) return text;
        if (text.compare(eol + 1, line.size(), line) == 0)
            return text.erase(eol + 1, text.find('\n', eol + 1) - eol);  // the line and its ending
        return text.insert(eol + 1, line + (eol > 0 && text[eol - 1] == '\r' ? "\r\n" : "\n"));
    }
    case 1:
        if (!text.empty() && text.back() == '\n') text.pop_back();
        else text += '\n';
        return text;
    default: {
        std::string out;
        if (text.find("\r\n") != std::string::npos) {
            for (char c : text) if (c != '\r') out += c;
        } else {
            for (char c : text) { if (c == '\n') out += '\r'; out += c; }
        }
        return out;
    }
    }
}

// ---- The program under test --------------------------------------------------
struct Soak {
    Engine &engine;
    Window &window;
    std::string graph, pageFile, otherFile, pristine;
    QString page = "pages/Monsters.md", other = "pages/Fireball!.md";
    QVector<int> candidates;  // positions of plain one-line blocks near the top of the page
    std::atomic<bool> stop{false};
    std::atomic<int> writes{0}, rewrites{0}, foreign{0}, lateRewrites{0}, writeErrors{0};
    QString typed;  // everything the test typed, in order
    // Per candidate: its text when picked plus what was typed at its end, which
    // must appear verbatim in the file once the editor is closed.
    QMap<int, QString> expected;
    int current = -1, staleRefusals = 0;
    QMap<QString, int> statuses, messages;
    std::vector<std::string> notes;
    std::mutex noteMutex;
    void note(const std::string &n) {
        std::lock_guard<std::mutex> lock(noteMutex);
        notes.push_back(n);
        std::fprintf(stderr, "note: %s\n", n.c_str());
    }

    Reader *reader() { return window.findChild<Reader *>("primaryReader"); }
    // The open editor's text field. A block scrolled out of view still has a
    // live (hidden) editor; closed ones are hidden and awaiting deleteLater.
    QPlainTextEdit *liveText() {
        if (!reader()->editing()) return nullptr;
        QPlainTextEdit *last = nullptr;
        for (auto *edit : reader()->findChildren<QPlainTextEdit *>("blockText")) {
            if (edit->isVisible()) return edit;
            if (edit->parentWidget() && !edit->parentWidget()->isHidden()) last = edit;
        }
        return last;
    }
    void sampleStatus() {
        for (auto *label : window.findChildren<QLabel *>("editStatus"))
            if (!label->toolTip().isEmpty()) statuses[label->toolTip()]++;
    }
    void pickCandidates() {
        const auto blocks = engine.blocks(page);
        for (int i = 0; i < blocks.size(); ++i)
            if (const Block &b = blocks[i]; b.text.size() >= 3 && b.text.size() <= 120 && !b.text.contains('\n') && !b.text.contains('|') &&
                !b.text.contains("](") && !b.text.contains("{{") && !b.text.startsWith("soak marker"))
                if (candidates.size() < 12) {
                    candidates.push_back(i);
                    expected[int(candidates.size() - 1)] = b.text;
                    std::fprintf(stderr, "candidate %d: %s [%s] depth %d\n", int(candidates.size() - 1),
                                 qPrintable(b.text.left(60)), qPrintable(b.id), b.depth);
                }
    }
    // Open an editor the way a click does (Reader::startEditing via the outline's
    // signal). Ids of blocks without an id:: line are positional and change as
    // the page changes, so the id is looked up at each open. Returns the
    // milliseconds the open took, or -1.
    int openEditor(int index) {
        setPhase("open-editor");
        if (candidates.isEmpty()) return -1;
        QElapsedTimer t;
        t.start();
        QPlainTextEdit *const before = liveText();  // success means a different editor
        auto opened = [&] { return liveText() && liveText() != before; };
        const auto blocks = engine.blocks(page);
        const int at = candidates[index % candidates.size()];
        if (at >= blocks.size()) return -1;
        emit reader()->outline()->editRequested(blocks[at].id, -1);
        const QString stale = "Page changed since it was displayed; refresh before editing";
        while (!opened() && !messages.contains(stale) && t.elapsed() < 8000) QTest::qWait(10);
        for (int retry = 0; retry < 5 && !opened() && messages.contains(stale); ++retry) {
            // The product refuses a stale page; a user would press Ctrl+R and click again.
            staleRefusals++;
            messages.remove(stale);
            note("open " + std::to_string(index) + ": stale page refused, Ctrl+R and retry");
            window.activateWindow();
            (void)QTest::qWaitForWindowActive(&window, 2000);
            QTest::keyClick(&window, Qt::Key_R, Qt::ControlModifier);
            QTest::qWait(300);
            const auto fresh = engine.blocks(page);
            if (at < fresh.size()) emit reader()->outline()->editRequested(fresh[at].id, -1);
            while (!opened() && !messages.contains(stale) && t.elapsed() < 8000) QTest::qWait(10);
        }
        const int ms = opened() ? int(t.elapsed()) : -1;
        if (ms >= 0) current = index % candidates.size();
        if (ms < 0)
            std::fprintf(stderr, "open %d failed: editing=%d messages: %s\n", index, reader()->editing(),
                         qPrintable(QStringList(messages.keys()).join(" | ")));
        if (liveText()) QTest::keyClick(liveText(), Qt::Key_End);
        setPhase("editing");
        return ms;
    }
    int closeEditor() {
        setPhase("close-editor");
        QElapsedTimer t;
        t.start();
        if (auto *edit = liveText()) QTest::keyClick(edit, Qt::Key_Escape);
        while (reader()->editing() && t.elapsed() < 8000) QTest::qWait(10);
        setPhase("idle");
        return reader()->editing() ? -1 : int(t.elapsed());
    }
    void type(const QString &s) {
        setPhase("typing");
        if (auto *edit = liveText()) {
            QTest::keyClick(edit, Qt::Key_End);
            QTest::keyClicks(edit, s);
            typed += s;
            if (current >= 0) expected[current] += s;
        }
        setPhase("editing");
    }
    // Run the event loop for ms, calling each(tick) every period ms.
    void runFor(int ms, int period, const std::function<void(int)> &each) {
        QElapsedTimer t;
        t.start();
        for (int tick = 0; t.elapsed() < ms; ++tick) {
            if (each) each(tick);
            QTest::qWait(period);
        }
    }
    std::string read(const std::string &path) { return slurp(path); }
    bool fileHasTyped(const std::string &path) {
        const QString text = QString::fromStdString(read(path));
        for (auto it = expected.cbegin(); it != expected.cend(); ++it)
            if (!text.contains(it.value())) return false;
        return true;
    }
};

int runPattern(Soak &s, int seconds) {
    const int ms = seconds * 1000;
    auto every = [&](int period, std::function<void(int)> f) {
        return std::thread([&s, period, f] {
            for (int n = 0; !s.stop; ++n) {
                f(n);
                sleepMs(period);
            }
        });
    };
    std::vector<std::thread> threads;
    std::mt19937 rng(std::random_device{}());
    const std::string &file = s.pageFile;
    auto rmw = [&s](const std::string &path, int n) {  // read-modify-write, atomic replace
        if (!writeRename(path, bumpMarker(slurp(path), n))) s.writeErrors++;
        s.writes++;
    };
    auto rsync = [&s] {
        const std::string cmd = "rsync -a '" + s.pristine + "/' '" + s.graph + "/'";
        if (std::system(cmd.c_str()) != 0) s.writeErrors++;
        s.writes++;
    };
    // pingpong's writer reacts to every change it did not make.
    auto pingpong = [&s, &file](const std::atomic<bool> &late) {
        std::string ours = stamp(file), seen = ours;
        int k = 0;
        while (!s.stop) {
            const std::string now = stamp(file);
            if (now != seen) {
                seen = now;
                if (now != ours) {
                    s.foreign++;
                    sleepMs(200);
                    writeTrunc(file, normalise(slurp(file), k++));
                    ours = seen = stamp(file);
                    s.rewrites++;
                    if (late) s.lateRewrites++;
                }
            }
            sleepMs(20);
        }
    };
    const std::string p = pattern;
    // Anything a writer thread reads lives here, not in a branch: the threads
    // are joined after the branches, at the end of this function.
    const std::string aside = file + ".soak-aside", target = "Fireball!.md";
    std::string a, b;
    std::atomic<bool> late{false};
    if (p == "append") {
        threads.push_back(every(500, [&](int n) {
            std::ofstream(file, std::ios::app) << "- new line " << n << "\n";
            s.writes++;
        }));
        s.runFor(ms, 100, {});
    } else if (p == "rewrite") {
        threads.push_back(every(500, [&](int n) {
            if (!writeTrunc(file, bumpMarker(slurp(file), n))) s.writeErrors++;
            s.writes++;
        }));
        s.runFor(ms, 100, {});
    } else if (p == "rename-over") {
        threads.push_back(every(500, [&](int n) { rmw(file, n); }));
        s.runFor(ms, 100, {});
    } else if (p == "delete-recreate") {
        threads.push_back(every(1700, [&](int) {
            const std::string text = slurp(file);
            ::unlink(file.c_str());
            sleepMs(300);
            if (!writeTrunc(file, text)) s.writeErrors++;
            s.writes++;
        }));
        s.runFor(ms, 100, {});
    } else if (p == "rsync-over") {
        s.type(" typed");
        threads.push_back(every(2000, [&](int) { rsync(); }));
        s.runFor(ms, 1000, [&](int n) { s.type(QString::number(n % 10)); });
    } else if (p == "pingpong") {
        s.type(" ping");
        threads.emplace_back([&] { pingpong(late); });
        s.runFor(ms / 2, 1000, [&](int n) { s.type(QString::number(n % 10)); });
        late = true;  // typing stops; a writer still busy now is feeding on our own saves
        s.runFor(ms / 2, 100, {});
    } else if (p == "rapid") {
        a = slurp(file);
        b = bumpMarker(a, 99999);
        threads.push_back(every(50, [&](int n) {
            if (!writeTrunc(file, n % 2 ? b : a)) s.writeErrors++;
            s.writes++;
        }));
        s.runFor(ms, 100, {});
    } else if (p == "typing") {
        threads.push_back(every(500, [&](int n) { rmw(file, n); }));
        s.runFor(ms, 50, [&](int n) { s.type(QString::number(n % 10) + (n % 10 == 9 ? "," : "")); });
    } else if (p == "close-under-write") {
        QVector<int> closes;
        for (int i = 0; i < 50; ++i) {
            rmw(file, i);
            QTest::qWait(std::uniform_int_distribution<int>(0, 600)(rng));
            const int c = s.closeEditor();
            closes.push_back(c);
            if (c < 0) { s.note("iteration " + std::to_string(i) + ": editor would not close"); break; }
            if (s.openEditor(i + 1) < 0) { s.note("iteration " + std::to_string(i) + ": editor did not open"); break; }
            s.type("c");
            QTest::qWait(std::uniform_int_distribution<int>(100, 700)(rng));
        }
        std::sort(closes.begin(), closes.end());
        if (!closes.isEmpty())
            s.note("close ms median " + std::to_string(closes[closes.size() / 2]) + " max " +
                   std::to_string(closes.back()) + " over " + std::to_string(closes.size()));
    } else if (p == "flock-holder") {
        exitOnFreeze = false;  // the stall length is the measurement
        s.type(" before");
        QTest::qWait(1500);
        const QString lock = QDir(qEnvironmentVariable("XDG_DATA_HOME")).filePath("leyline/files.sqlite.lock");
        QProcess holder;
        holder.start("flock", {"-x", lock, "/usr/bin/sleep", "20"});
        holder.waitForStarted();
        QTest::qWait(500);
        s.note("flock(1) holding " + lock.toStdString() + " for 20 s from t=" + std::to_string(nowMs() / 1000));
        auto timed = [&](const char *name, const std::function<void()> &f) {
            QElapsedTimer t;
            t.start();
            f();
            s.note(std::string(name) + " took " + std::to_string(t.elapsed()) + " ms (call returned at t=" +
                   std::to_string(nowMs() / 1000) + " s)");
        };
        timed("type 'held'", [&] { s.type(" held"); });
        timed("wait 1 s", [&] { QTest::qWait(1000); });
        timed("Escape/close", [&] {
            const int c = s.closeEditor();
            if (c < 0) s.note("editor still open after Escape (finish refused or timed out)");
        });
        timed("open another block", [&] {
            if (s.openEditor(3) < 0) s.note("second editor did not open");
        });
        timed("Ctrl+R", [&] {
            setPhase("ctrl-r");
            s.window.activateWindow();
            (void)QTest::qWaitForWindowActive(&s.window, 2000);
            QTest::keyClick(&s.window, Qt::Key_R, Qt::ControlModifier);
            setPhase("idle");
        });
        timed("rest of hold", [&] { while (holder.state() != QProcess::NotRunning) QTest::qWait(100); });
        timed("open after release", [&] { if (!s.liveText()) s.openEditor(4); });
        s.type(" after");
        QTest::qWait(1500);
        // Phase B: no editor open when the lock is taken; then a click on a block
        // opens an editor, whose FileEditor::open syncs under the lock on the GUI thread.
        timed("close before phase B", [&] { if (s.closeEditor() < 0) s.note("phase B: editor would not close"); });
        QTest::qWait(1000);  // let deleteLater join the closed editor's worker before the lock is taken
        QProcess holder2;
        holder2.start("flock", {"-x", lock, "/usr/bin/sleep", "12"});
        holder2.waitForStarted();
        QTest::qWait(500);
        s.note("phase B: flock(1) holding for 12 s from t=" + std::to_string(nowMs() / 1000));
        timed("phase B: open a block (no editor before)", [&] { if (s.openEditor(5) < 0) s.note("phase B: editor did not open"); });
        timed("phase B: Ctrl+R", [&] {
            setPhase("ctrl-r");
            s.window.activateWindow();
            (void)QTest::qWaitForWindowActive(&s.window, 2000);
            QTest::keyClick(&s.window, Qt::Key_R, Qt::ControlModifier);
            setPhase("idle");
        });
        timed("phase B: rest of hold", [&] { while (holder2.state() != QProcess::NotRunning) QTest::qWait(100); });
        if (!s.liveText()) s.openEditor(6);
        s.type(" afterB");
        QTest::qWait(1500);
    } else if (p == "cli-peer-shared" || p == "cli-peer-separate") {
        const bool shared = p == "cli-peer-shared";
        const QString peerDir = QString::fromStdString(runDir + "/peer");
        QProcess peer;
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        for (const char *name : {"XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME", "XDG_DATA_HOME"})
            if (shared && std::string(name) == "XDG_DATA_HOME") continue;
            else env.insert(name, peerDir + "/" + QString(name).mid(4).toLower());
        env.insert("SOAK_GRAPH", QString::fromStdString(s.graph));
        peer.setProcessEnvironment(env);
        peer.setStandardOutputFile(peerDir + "/stdout.txt");
        peer.setStandardErrorFile(peerDir + "/stderr.txt");
        QDir().mkpath(peerDir);
        peer.start(QCoreApplication::applicationFilePath(), {"peer", QString::number(seconds), peerDir});
        // The leyline CLI against the same (or a separate) database: it has no
        // page-editing command, but file-status reads the shared files.sqlite.
        const QString cli = qEnvironmentVariable("LEYLINE_CLI");
        // Separate: the CLI reads the peer's own database, not ours.
        const std::string db = shared ? "" : "XDG_DATA_HOME='" + peerDir.toStdString() + "/data_home' ";
        if (!cli.isEmpty())
            threads.push_back(every(500, [&s, cli, db](int) {
                const std::string cmd = db + "'" + cli.toStdString() + "' file-status --graph '" + s.graph + "' >/dev/null 2>&1";
                if (std::system(cmd.c_str()) != 0) s.writeErrors++;
                s.writes++;
            }));
        else s.note("LEYLINE_CLI unset: no CLI contender");
        s.runFor(ms, 1000, [&](int n) { s.type(QString::number(n % 10)); });
        setPhase("wait-peer");
        while (peer.state() != QProcess::NotRunning) QTest::qWait(100);
        QFile out(peerDir + "/stdout.txt");
        if (out.open(QIODevice::ReadOnly)) s.note("peer: " + out.readAll().trimmed().toStdString());
        s.note("peer exit " + std::to_string(peer.exitCode()));
    } else if (p == "self-freeze") {  // proves the watchdog: block the main thread 7 s
        setPhase("self-freeze");
        sleepMs(7000);
    } else if (p == "peer") {
        exitOnFreeze = true;
        s.runFor(ms, 500, [&](int n) { s.type(QString(QChar('a' + n % 26))); });
    } else if (p == "not-a-file") {
        // Every step is checked: a failed restore is itself the finding.
        auto step = [&s](int rc, const char *what) {
            if (rc != 0) { s.writeErrors++; s.note(std::string(what) + " failed: " + std::strerror(errno)); }
        };
        threads.emplace_back([&, step] {
            for (int n = 0; !s.stop; ++n) {
                switch (n % 3) {
                case 0:
                    step(::rename(file.c_str(), aside.c_str()), "aside (dir)");
                    step(::mkdir(file.c_str(), 0755), "mkdir");
                    sleepMs(2000);
                    step(::rmdir(file.c_str()), "rmdir");
                    if (::rename(aside.c_str(), file.c_str()) != 0) {
                        const int e = errno;
                        s.note("restore (dir) failed: " + std::string(std::strerror(e)) + "; page now " + stamp(file) +
                               ", aside " + stamp(aside));
                        for (int i = 0; i < 20 && ::rename(aside.c_str(), file.c_str()) != 0; ++i) sleepMs(50);
                        s.note("after retries page is " + stamp(file));
                    }
                    break;
                case 1:
                    step(::rename(file.c_str(), aside.c_str()), "aside (symlink)");
                    step(::symlink(target.c_str(), file.c_str()), "symlink");
                    sleepMs(2000);
                    step(::unlink(file.c_str()), "unlink symlink");
                    step(::rename(aside.c_str(), file.c_str()), "restore (symlink)");
                    break;
                default:
                    step(::chmod(file.c_str(), 0), "chmod 000");
                    sleepMs(2000);
                    step(::chmod(file.c_str(), 0644), "chmod 644");
                }
                s.writes++;
                sleepMs(1000);
            }
        });
        s.runFor(ms, 1000, [&](int n) { s.type(QString::number(n % 10)); });
    } else if (p == "other-page") {
        threads.push_back(every(500, [&](int n) { rmw(s.otherFile, n); }));
        s.runFor(ms, 1000, [&](int n) {
            if (n % 5 != 4) { s.type(QString::number(n % 10)); return; }
            setPhase("toggle-page");
            s.window.go({Location::PageView, s.other, {}});
            QTest::qWait(800);
            s.window.go({Location::PageView, s.page, {}});
            QTest::qWait(300);
            if (!s.liveText()) s.openEditor(n);
        });
    } else if (p == "mixed") {
        threads.push_back(every(1000, [&](int n) {
            switch (std::uniform_int_distribution<int>(0, 3)(rng)) {
            case 0: std::ofstream(file, std::ios::app) << "- new line " << n << "\n"; s.writes++; break;
            case 1: rmw(file, n); break;
            case 2: if (n % 5 == 0) rsync(); break;
            default: writeTrunc(file, normalise(slurp(file), n)); s.writes++;
            }
        }));
        std::mt19937 local(7);
        s.runFor(ms, 1000, [&](int n) {
            if (std::uniform_int_distribution<int>(0, 5)(local) == 0) {
                if (s.closeEditor() < 0) s.note("editor would not close at tick " + std::to_string(n));
                s.openEditor(n);
            } else {
                s.type(QString::number(n % 10));
            }
        });
    } else {
        std::fprintf(stderr, "unknown pattern %s\n", p.c_str());
        return 2;
    }
    // Joining waits out the writer's current step (up to a 2 s hold) on this
    // thread: that gap is ours, not the product's, so it is not counted.
    s.stop = true;
    setPhase("join-writers");
    watching = false;
    for (auto &t : threads) t.join();
    lastBeat = nowMs();
    watching = true;
    return 0;
}

int run(int argc, char **argv) {
    const int seconds = argc > 2 ? std::atoi(argv[2]) : 60;
    const bool isPeer = pattern == "peer";
    const QString pristine = qEnvironmentVariable("SOAK_PRISTINE", "/tmp/leyline-freeze/pristine");
    const QString graph = isPeer ? qEnvironmentVariable("SOAK_GRAPH") : QString::fromStdString(runDir + "/graph");
    if (!isPeer) {
        QDir(graph).removeRecursively();
        QDir().mkpath(graph);
        if (QProcess::execute("cp", {"-a", pristine + "/.", graph}) != 0) {
            std::fprintf(stderr, "copy failed\n");
            return 2;
        }
        for (const char *name : {"/pages/Monsters.md", "/pages/Fireball!.md"}) {
            std::ofstream(graph.toStdString() + name, std::ios::app) << "- soak marker 0\n";
        }
    }
    Engine engine;
    QString error;
    QElapsedTimer t;
    t.start();
    if (!engine.open(graph, &error)) {
        std::fprintf(stdout, "RESULT %s outcome=error open: %s\n", pattern.c_str(), qPrintable(error));
        return 2;
    }
    const qint64 openMs = t.elapsed();
    Window window(engine, themeFromPalette(), Settings{});
    window.resize(1400, 900);
    window.setSourcePath(graph);
    window.go({Location::PageView, "pages/Monsters.md", {}});
    window.show();
    window.raise();
    window.activateWindow();
    if (!isPeer) (void)QTest::qWaitForWindowActive(&window, 5000);
    else (void)QTest::qWaitForWindowExposed(&window, 5000);
    Soak s{engine, window};
    s.graph = graph.toStdString();
    s.pristine = pristine.toStdString();
    s.pageFile = s.graph + "/pages/Monsters.md";
    s.otherFile = s.graph + "/pages/Fireball!.md";
    for (auto *r : window.findChildren<Reader *>())
        QObject::connect(r, &Reader::message, [&s](const QString &m) { s.messages[m.left(200)]++; });
    QTimer heart;
    heart.setTimerType(Qt::PreciseTimer);
    QObject::connect(&heart, &QTimer::timeout, beat);
    heart.start(100);
    QTimer sampler;
    QObject::connect(&sampler, &QTimer::timeout, [&s] { s.sampleStatus(); });
    sampler.start(250);
    QTest::qWait(500);
    s.pickCandidates();
    lastBeat = nowMs();
    watching = true;
    const int firstOpen = s.openEditor(isPeer ? 1 : 0);
    if (firstOpen < 0) {
        std::fprintf(stdout, "RESULT %s outcome=error no-editor candidates=%d\n", pattern.c_str(), int(s.candidates.size()));
        return 2;
    }
    // Idle first: an editor open and nothing happening. A pegged core shows here.
    setPhase("idle-baseline");
    CpuWindow idle;
    idle.begin();
    QTest::qWait(3000);
    double idleCpu = 0;
    const std::string idleTop = idle.end(&idleCpu);
    setPhase("pattern");
    CpuWindow busy;
    busy.begin();
    const int64_t patternStart = nowMs();
    if (const int rc = runPattern(s, seconds)) return rc;
    double cpu = 0;
    const std::string busyTop = busy.end(&cpu);
    const int64_t patternMs = nowMs() - patternStart;
    // Settle, then leave the editor: the flush and the worker join.
    QTest::qWait(1500);
    const int finalClose = s.reader()->editing() ? s.closeEditor() : 0;
    QTest::qWait(500);
    const bool kept = s.fileHasTyped(s.pageFile);
    window.grab().save(QString::fromStdString(runDir + "/final.png"));
    watching = false;
    s.sampleStatus();
    // Report.
    std::string outcome = "ok";
    if (maxGap >= 1000) outcome = "stall " + std::to_string(maxGap / 100 / 10.0).substr(0, 4) + " s";
    std::ostringstream r;
    r << "RESULT " << pattern << " outcome=" << outcome << " maxgap=" << maxGap << "ms cpu=" << int(cpu + .5)
      << "% idlecpu=" << int(idleCpu + .5) << "% pattern_s=" << patternMs / 1000 << " open_ms=" << openMs
      << " first_editor_ms=" << firstOpen << " final_close_ms=" << finalClose << " writes=" << s.writes
      << " write_errors=" << s.writeErrors << " stale_refusals=" << s.staleRefusals;
    if (pattern == "pingpong" || pattern == "mixed")
        r << " rewrites=" << s.rewrites << " foreign=" << s.foreign << " late_rewrites=" << s.lateRewrites;
    if (pattern != "rsync-over" && pattern != "mixed")
        r << " typed_kept=" << (kept ? "yes" : "NO") << " typed_len=" << s.typed.size();
    std::fprintf(stdout, "%s\n", r.str().c_str());
    std::fprintf(stdout, "  cpu threads: %s\n  idle threads: %s\n", busyTop.c_str(), idleTop.c_str());
    {
        std::lock_guard<std::mutex> lock(stallMutex);
        for (const auto &st : stalls)
            std::fprintf(stdout, "  stall %lld ms at %.1f s in %s\n", (long long)st.ms, st.at / 1000.0, st.phase.c_str());
    }
    for (auto it = s.statuses.cbegin(); it != s.statuses.cend(); ++it)
        std::fprintf(stdout, "  status x%d: %s\n", it.value(), qPrintable(it.key().left(200)));
    for (auto it = s.messages.cbegin(); it != s.messages.cend(); ++it)
        std::fprintf(stdout, "  message x%d: %s\n", it.value(), qPrintable(it.key()));
    for (const auto &n : s.notes) std::fprintf(stdout, "  note: %s\n", n.c_str());
    if (!kept && pattern != "rsync-over" && pattern != "mixed") {
        const QString text = QString::fromStdString(slurp(s.pageFile));
        for (auto it = s.expected.cbegin(); it != s.expected.cend(); ++it) {
            if (text.contains(it.value())) continue;
            int have = 0;
            while (have < it.value().size() && text.contains(it.value().left(have + 1))) ++have;
            std::fprintf(stdout, "  lost text in candidate %d: file has %d of %d chars of [%s]\n", it.key(), have,
                         int(it.value().size()), qPrintable(it.value().right(70)));
        }
        // Whether the draft is retained in the database (pending) rather than gone.
        QProcess status;
        status.start(qEnvironmentVariable("LEYLINE_CLI", "leyline"), {"file-status", "--graph", QString::fromStdString(s.graph)});
        status.waitForFinished(10000);
        const QString out = QString::fromUtf8(status.readAllStandardOutput());
        const int at = out.indexOf("pages/Monsters.md");
        std::fprintf(stdout, "  file-status Monsters: %s\n",
                     qPrintable(at < 0 ? "not listed" : out.mid(at, 90).simplified()));
    }
    if (pattern == "not-a-file") {
        const std::string fire = slurp(s.otherFile), base = slurp(s.pristine + "/pages/Fireball!.md") + "- soak marker 0\n";
        std::fprintf(stdout, "  Fireball!.md (symlink target) %s\n", fire == base ? "unchanged" : "CHANGED");
    }
    std::fflush(stdout);
    // Teardown can hang too (the editor's worker join): watch it separately.
    std::thread([] {
        sleepMs(15000);
        std::fprintf(stderr, "TEARDOWN-HANG %s\n", pattern.c_str());
        dumpStack("teardown");
        _exit(4);
    }).detach();
    return 0;
}
}  // namespace

int main(int argc, char **argv) {
    if (argc > 1 && std::string(argv[1]) == "--version") {
        std::printf("leyline-soak %s\n", LEYLINE_QT_VERSION);
        return 0;
    }
    if (argc < 2) {
        std::fprintf(stderr,
                     "usage: leyline-soak <pattern> [seconds] [run-dir]\npatterns: append rewrite rename-over "
                     "delete-recreate rsync-over pingpong rapid typing close-under-write flock-holder "
                     "cli-peer-shared cli-peer-separate not-a-file other-page mixed\n");
        return 2;
    }
    pattern = argv[1];
    runDir = argc > 3 ? argv[3] : "/tmp/leyline-freeze/runs/" + pattern;
    QDir().mkpath(QString::fromStdString(runDir));
    // Private XDG directories before QApplication (QSettings fixes its path then).
    for (const char *name : {"XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME"}) {
        if (pattern == "peer" && qEnvironmentVariableIsSet(name)) continue;  // the parent chose them
        const QString dir = QString::fromStdString(runDir) + "/" + QString(name).mid(4).toLower();
        QDir().mkpath(dir);
        qputenv(name, dir.toUtf8());
    }
    QDir().mkpath(qEnvironmentVariable("XDG_CONFIG_HOME"));
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, qEnvironmentVariable("XDG_CONFIG_HOME"));
    // eu-stack is our child; Yama (ptrace_scope 1) only lets ancestors attach.
    prctl(PR_SET_PTRACER, PR_SET_PTRACER_ANY, 0, 0, 0);
    std::thread(watchdog).detach();
    QApplication app(argc, argv);
    const int rc = run(argc, argv);
    std::fflush(stdout);
    return rc;
}
