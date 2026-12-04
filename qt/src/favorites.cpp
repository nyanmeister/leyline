#include "favorites.h"
#include "engine.h"
#include "library.h"
#include "rows.h"
#include <QDir>
#include <QFile>
#include <QSaveFile>
#include <QSet>
#include <algorithm>

namespace {
const QString kKey = QStringLiteral(":favorites");

// Index just past a `:favorites` key outside comments and strings, or -1. Logseq ships
// commented-out examples above the live keys, so comments must not count (the journal
// format reader learned this on 2026-10-19).
int keyEnd(const QString &edn) {
    for (int i = 0; i < edn.size(); ++i) {
        const QChar c = edn[i];
        if (c == ';') {
            while (i < edn.size() && edn[i] != '\n') ++i;
        } else if (c == '"') {
            for (++i; i < edn.size() && edn[i] != '"'; ++i)
                if (edn[i] == '\\') ++i;
        } else if (c == ':' && edn.mid(i, kKey.size()) == kKey) {
            const int after = i + kKey.size();
            if (after == edn.size() || edn[after].isSpace() || QStringLiteral("[]{}()\"").contains(edn[after]))
                return after;
        }
    }
    return -1;
}

// The vector after `from`: the indices of its brackets and its top-level strings.
struct Vector {
    int open = -1, close = -1;
    QStringList names;
};
Vector vectorAt(const QString &edn, int from) {
    Vector v;
    int i = from;
    while (i < edn.size() && (edn[i].isSpace() || edn[i] == ',')) ++i;
    if (i >= edn.size() || edn[i] != '[') return v;
    int depth = 0;
    for (; i < edn.size(); ++i) {
        const QChar c = edn[i];
        if (c == ';') {
            while (i < edn.size() && edn[i] != '\n') ++i;
        } else if (c == '"') {
            QString value;
            for (++i; i < edn.size() && edn[i] != '"'; ++i) {
                if (edn[i] == '\\' && i + 1 < edn.size()) {
                    ++i;
                    value += edn[i] == 'n' ? QChar('\n') : edn[i] == 't' ? QChar('\t') : edn[i];
                } else {
                    value += edn[i];
                }
            }
            if (depth == 1) v.names << value;
        } else if (c == '[' || c == '(' || c == '{') {
            if (depth++ == 0) v.open = i;
        } else if (c == ']' || c == ')' || c == '}') {
            if (--depth == 0) {
                v.close = i;
                return v;
            }
        }
    }
    v.open = -1;  // unterminated
    return v;
}

QString quoted(const QString &name) {
    QString out = QStringLiteral("\"");
    for (const QChar c : name) {
        if (c == '"' || c == '\\') out += '\\';
        if (c == '\n') out += QStringLiteral("\\n");
        else out += c;
    }
    return out + '"';
}

QString vectorText(const QStringList &names) {
    QStringList items;
    for (const QString &name : names) items << quoted(name);
    return '[' + items.join(' ') + ']';
}

QString configPath(const QString &graphRoot) { return graphRoot + "/logseq/config.edn"; }
}

QStringList Favorites::parse(const QString &edn) {
    const int key = keyEnd(edn);
    return key < 0 ? QStringList() : vectorAt(edn, key).names;
}

QString Favorites::rewrite(const QString &edn, const QStringList &names, QString *error) {
    const QString vector = vectorText(names);
    if (edn.trimmed().isEmpty()) return "{" + kKey + " " + vector + "}\n";
    const int key = keyEnd(edn);
    if (key >= 0) {
        const Vector v = vectorAt(edn, key);
        if (v.open < 0) {
            if (error) *error = "config.edn's :favorites is not a vector";
            return {};
        }
        return edn.left(v.open) + vector + edn.mid(v.close + 1);
    }
    // No key: add one as the last entry of the top-level map.
    int close = edn.size() - 1;
    while (close >= 0 && edn[close].isSpace()) --close;
    if (close < 0 || edn[close] != '}') {
        if (error) *error = "config.edn does not end with }";
        return {};
    }
    QString before = edn.left(close);
    if (!before.endsWith('\n')) before += '\n';
    return before + " " + kKey + " " + vector + "\n" + edn.mid(close);
}

QStringList Favorites::read(const QString &graphRoot, QString *error) {
    QFile file(configPath(graphRoot));
    if (!file.exists()) return {};
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = "Cannot read " + file.fileName();
        return {};
    }
    return parse(QString::fromUtf8(file.readAll()));
}

bool Favorites::write(const QString &graphRoot, const QStringList &names, QString *error) {
    QString edn;
    QFile file(configPath(graphRoot));
    if (file.exists()) {
        if (!file.open(QIODevice::ReadOnly)) {
            if (error) *error = "Cannot read " + file.fileName();
            return false;
        }
        edn = QString::fromUtf8(file.readAll());
        file.close();
    }
    const QString text = rewrite(edn, names, error);
    if (text.isEmpty()) return false;
    if (!QDir(graphRoot).mkpath("logseq")) {
        if (error) *error = "Cannot create " + graphRoot + "/logseq";
        return false;
    }
    QSaveFile out(file.fileName());
    if (!out.open(QIODevice::WriteOnly) || out.write(text.toUtf8()) < 0 || !out.commit()) {
        if (error) *error = "Cannot write " + file.fileName() + ": " + out.errorString();
        return false;
    }
    return true;
}

QString favoriteName(const Engine &engine, const QString &path) {
    const PageInfo page = engine.page(path);
    return page.path.isEmpty() ? QString() : pageTitle(engine, page);
}

QString favoritePath(const Engine &engine, const QString &name) {
    if (const QString path = engine.resolvePage(name); !path.isEmpty()) return path;
    // A journal favorite is its formatted title ("2026-06-30", "Oct 4th, 2026"); the engine
    // knows journals by their file stem.
    const JournalFormat &journal = engine.journal();
    const QDate date = JournalFormat::parse(name, journal.title);
    if (!date.isValid()) return {};
    const QString path = "journals/" + journal.fileStem(date) + ".md";
    return engine.page(path).path.isEmpty() ? QString() : path;
}

namespace {
bool sameName(const QString &a, const QString &b) { return a.compare(b, Qt::CaseInsensitive) == 0; }
bool inFavorites(const QStringList &names, const QString &name) {
    for (const QString &n : names)
        if (sameName(n, name)) return true;
    return false;
}
}

bool isPinned(const Engine &engine, const Library &library, const Location &loc) {
    if (loc.kind != Location::PageView) return library.pinned(loc);
    if (library.pinned(loc)) return true;  // a local pin the config could not take yet
    const QString name = favoriteName(engine, loc.key);
    return !name.isEmpty() && inFavorites(Favorites::read(engine.path()), name);
}

bool togglePin(const Engine &engine, Library &library, const Location &loc, QString *error) {
    if (loc.kind != Location::PageView) {
        library.togglePin(loc);
        return library.error().isEmpty();
    }
    const QString name = favoriteName(engine, loc.key);
    if (name.isEmpty()) {
        if (error) *error = "Not a page that can be pinned";
        return false;
    }
    QStringList names = Favorites::read(engine.path());
    const bool pinned = isPinned(engine, library, loc);
    if (pinned) {
        names.erase(std::remove_if(names.begin(), names.end(), [&](const QString &n) { return sameName(n, name); }),
                    names.end());
    } else {
        names << name;
    }
    if (!Favorites::write(engine.path(), names, error)) {
        // The graph refused the write (read-only folder, odd config.edn): keep the pin
        // working on this machine at least.
        if (library.pinned(loc) == pinned) library.togglePin(loc);
        return false;
    }
    if (library.pinned(loc)) library.togglePin(loc);  // the config holds it now
    return true;
}

bool migratePagePins(const Engine &engine, Library &library, QString *error) {
    QStringList names = Favorites::read(engine.path());
    QVector<Location> local;
    for (const Location &loc : library.list(true)) {
        if (loc.kind != Location::PageView) continue;
        const QString name = favoriteName(engine, loc.key);
        if (name.isEmpty()) continue;  // the page is gone; the row stays in the library
        local.push_back(loc);
        if (!inFavorites(names, name)) names << name;
    }
    if (local.isEmpty()) return true;
    if (!Favorites::write(engine.path(), names, error)) return false;
    for (const Location &loc : local) library.togglePin(loc);
    return true;
}
