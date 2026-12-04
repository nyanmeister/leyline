#include "library.h"
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
#include <QStringList>
#include <sqlite3.h>

namespace {
struct Statement {
    sqlite3_stmt *value = nullptr;
    Statement(sqlite3 *db, const char *sql, const QString &graph, const Location &loc = {}) {
        if (!db || sqlite3_prepare_v2(db, sql, -1, &value, nullptr) != SQLITE_OK) return;
        const QByteArray path = graph.toUtf8(), key = loc.key.toUtf8();
        sqlite3_bind_text(value, 1, path.constData(), path.size(), SQLITE_TRANSIENT);
        if (sqlite3_bind_parameter_count(value) >= 2) sqlite3_bind_int(value, 2, loc.kind);
        if (sqlite3_bind_parameter_count(value) >= 3)
            sqlite3_bind_text(value, 3, key.constData(), key.size(), SQLITE_TRANSIENT);
    }
    ~Statement() { sqlite3_finalize(value); }
    bool done() { return value && sqlite3_step(value) == SQLITE_DONE; }
};
}

namespace {
// Opens (creating as needed) the library file with every table. The graphs table is
// seeded once, when it is first made, from the graph folders older views rows name.
sqlite3 *openLibrary(const QString &database, QString *error) {
    QString path = database;
    if (path.isEmpty()) path = QDir(QStandardPaths::writableLocation(
        QStandardPaths::GenericDataLocation)).filePath("leyline/library.sqlite");
    sqlite3 *db = nullptr;
    if (!QDir().mkpath(QFileInfo(path).absolutePath()) ||
        sqlite3_open_v2(path.toUtf8().constData(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK) {
        *error = "Cannot open the local Recent/Pinned database.";
        sqlite3_close(db);
        return nullptr;
    }
    sqlite3_busy_timeout(db, 1000);
    const char *sql =
        "CREATE TABLE IF NOT EXISTS views (graph TEXT NOT NULL, kind INTEGER NOT NULL,"
        " target TEXT NOT NULL, visited INTEGER NOT NULL DEFAULT 0, pinned INTEGER NOT NULL DEFAULT 0,"
        " PRIMARY KEY(graph,kind,target));"
        "CREATE INDEX IF NOT EXISTS recent_views ON views(graph,visited DESC);"
        "CREATE TABLE IF NOT EXISTS folds (graph TEXT NOT NULL, key TEXT NOT NULL,"
        " folded INTEGER NOT NULL, PRIMARY KEY(graph,key));";
    // The probe and the seed share one write transaction, so two first starts racing
    // each other seed once.
    if (sqlite3_exec(db, sql, nullptr, nullptr, nullptr) != SQLITE_OK ||
        sqlite3_exec(db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) != SQLITE_OK) {
        *error = QString::fromUtf8(sqlite3_errmsg(db));
    } else {
        sqlite3_stmt *probe = nullptr;
        sqlite3_prepare_v2(db, "SELECT 1 FROM sqlite_master WHERE type='table' AND name='graphs'", -1, &probe, nullptr);
        const bool fresh = probe && sqlite3_step(probe) == SQLITE_DONE;
        sqlite3_finalize(probe);
        bool ok = true;
        if (fresh) {
            QStringList seeds;
            sqlite3_stmt *views = nullptr;
            if (sqlite3_prepare_v2(db, "SELECT DISTINCT graph FROM views", -1, &views, nullptr) == SQLITE_OK)
                while (sqlite3_step(views) == SQLITE_ROW) {
                    const QString graph = QString::fromUtf8(reinterpret_cast<const char *>(sqlite3_column_text(views, 0)));
                    const QString canonical = QFileInfo(graph).canonicalFilePath();
                    if (QFileInfo(graph).isDir() && !seeds.contains(canonical)) seeds << canonical;  // archives are files
                }
            sqlite3_finalize(views);
            ok = sqlite3_exec(db, "CREATE TABLE graphs (path TEXT PRIMARY KEY, name TEXT NOT NULL,"
                                  " pages INTEGER, journals INTEGER, opened TEXT)", nullptr, nullptr, nullptr) == SQLITE_OK;
            for (const QString &graph : seeds) {
                sqlite3_stmt *insert = nullptr;
                ok = ok && sqlite3_prepare_v2(db, "INSERT INTO graphs(path,name) VALUES(?1,?2)", -1, &insert, nullptr) == SQLITE_OK;
                const QByteArray path = graph.toUtf8(), name = QFileInfo(graph).fileName().toUtf8();
                if (ok) {
                    sqlite3_bind_text(insert, 1, path.constData(), path.size(), SQLITE_TRANSIENT);
                    sqlite3_bind_text(insert, 2, name.constData(), name.size(), SQLITE_TRANSIENT);
                    ok = sqlite3_step(insert) == SQLITE_DONE;
                }
                sqlite3_finalize(insert);
            }
        }
        if (!ok || sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK) {
            *error = QString::fromUtf8(sqlite3_errmsg(db));
            sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
        }
    }
    if (!error->isEmpty()) { sqlite3_close(db); return nullptr; }
    return db;
}
}  // namespace

Library::Library(const QString &graph, const QString &database) : graph_(graph) {
    db_ = openLibrary(database, &error_);
}
Library::~Library() { sqlite3_close(db_); }

bool Library::accepts(const Location &loc) {
    return loc.kind == Location::Journals || loc.kind == Location::Graph ||
           ((loc.kind == Location::PageView || loc.kind == Location::EmptyPage ||
             loc.kind == Location::Search) &&
            !loc.key.isEmpty());
}
void Library::visit(const Location &loc) {
    if (!accepts(loc)) return;
    Statement query(db_,
        "INSERT INTO views(graph,kind,target,visited) VALUES(?1,?2,?3,"
        " (SELECT COALESCE(MAX(visited),0)+1 FROM views WHERE graph=?1))"
        " ON CONFLICT(graph,kind,target) DO UPDATE SET visited=excluded.visited", graph_, loc);
    if (db_ && !query.done()) error_ = QString::fromUtf8(sqlite3_errmsg(db_));
}
bool Library::pinned(const Location &loc) const {
    if (!accepts(loc)) return false;
    Statement query(db_, "SELECT pinned FROM views WHERE graph=?1 AND kind=?2 AND target=?3", graph_, loc);
    return query.value && sqlite3_step(query.value) == SQLITE_ROW && sqlite3_column_int(query.value, 0);
}
void Library::togglePin(const Location &loc) {
    if (!accepts(loc)) return;
    Statement query(db_,
        "INSERT INTO views(graph,kind,target,pinned) VALUES(?1,?2,?3,1)"
        " ON CONFLICT(graph,kind,target) DO UPDATE SET pinned=1-pinned", graph_, loc);
    if (db_ && !query.done()) error_ = QString::fromUtf8(sqlite3_errmsg(db_));
}
QVector<Location> Library::list(bool pins) const {
    Statement query(db_, pins ?
        "SELECT kind,target FROM views WHERE graph=?1 AND pinned=1 ORDER BY target COLLATE NOCASE,kind" :
        "SELECT kind,target FROM views WHERE graph=?1 AND visited>0 ORDER BY visited DESC LIMIT 50", graph_);
    QVector<Location> result;
    while (query.value && sqlite3_step(query.value) == SQLITE_ROW) {
        const int kind = sqlite3_column_int(query.value, 0);
        // Persistent discriminants are append-only in Location::Kind. Validate disk input.
        if (kind != Location::PageView && kind != Location::EmptyPage && kind != Location::Graph &&
            kind != Location::Search && kind != Location::Journals)
            continue;
        Location loc{static_cast<Location::Kind>(kind), QString::fromUtf8(
            reinterpret_cast<const char *>(sqlite3_column_text(query.value, 1))), {}};
        if (accepts(loc)) result.push_back(loc);
    }
    return result;
}

namespace {
// A statement over text parameters in order, for the folds table.
struct Texts {
    sqlite3_stmt *value = nullptr;
    Texts(sqlite3 *db, const char *sql, const QStringList &args) {
        if (!db || sqlite3_prepare_v2(db, sql, -1, &value, nullptr) != SQLITE_OK) return;
        for (int i = 0; i < args.size(); ++i) {
            const QByteArray text = args[i].toUtf8();
            sqlite3_bind_text(value, i + 1, text.constData(), text.size(), SQLITE_TRANSIENT);
        }
    }
    ~Texts() { sqlite3_finalize(value); }
    bool done() { return value && sqlite3_step(value) == SQLITE_DONE; }
};
}  // namespace

QHash<QString, bool> Library::folds() const {
    QHash<QString, bool> result;
    Texts query(db_, "SELECT key,folded FROM folds WHERE graph=?1", {graph_});
    while (query.value && sqlite3_step(query.value) == SQLITE_ROW)
        result.insert(QString::fromUtf8(reinterpret_cast<const char *>(sqlite3_column_text(query.value, 0))),
                      sqlite3_column_int(query.value, 1) != 0);
    return result;
}
void Library::setFold(const QString &key, std::optional<bool> folded) {
    if (!db_ || key.isEmpty()) return;
    Texts query(db_,
                folded ? "INSERT INTO folds(graph,key,folded) VALUES(?1,?2,?3)"
                         " ON CONFLICT(graph,key) DO UPDATE SET folded=excluded.folded"
                       : "DELETE FROM folds WHERE graph=?1 AND key=?2",
                folded ? QStringList{graph_, key, *folded ? "1" : "0"} : QStringList{graph_, key});
    if (!query.done()) error_ = QString::fromUtf8(sqlite3_errmsg(db_));
}
QString remapFoldKey(const QString &key, const QHash<QString, QString> &identities) {
    auto parts = key.split(QChar(0x1f));
    for (auto &part : parts)
        part = identities.value(part, part);
    return parts.join(QChar(0x1f));
}
void Library::renameFolds(const QHash<QString, QString> &identities) {
    if (!db_ || identities.isEmpty())
        return;
    const auto existing = folds();
    QVector<QPair<QString, QString>> changes;
    for (auto it = existing.cbegin(); it != existing.cend(); ++it) {
        const auto key = remapFoldKey(it.key(), identities);
        if (key != it.key())
            changes.push_back({it.key(), key});
    }
    if (changes.isEmpty())
        return;
    if (sqlite3_exec(db_, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) != SQLITE_OK) {
        error_ = QString::fromUtf8(sqlite3_errmsg(db_));
        return;
    }
    for (const auto &change : changes) {
        Texts query(db_, "UPDATE OR REPLACE folds SET key=?3 WHERE graph=?1 AND key=?2",
                    {graph_, change.first, change.second});
        if (!query.done()) {
            error_ = QString::fromUtf8(sqlite3_errmsg(db_));
            sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
            return;
        }
    }
    if (sqlite3_exec(db_, "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK) {
        error_ = QString::fromUtf8(sqlite3_errmsg(db_));
        sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
    }
}
void Library::renameFold(const QString &from, const QString &to) {
    if (from.isEmpty() || to.isEmpty() || from == to)
        return;
    renameFolds({{from, to}});
}

void Library::rememberGraph(const QString &database, const QString &path, int pages, int journals,
                            const QDateTime &opened) {
    QString error;
    sqlite3 *db = openLibrary(database, &error);
    if (!db) return;
    const QString canonical = QFileInfo(path).canonicalFilePath().isEmpty() ? path : QFileInfo(path).canonicalFilePath();
    {
        Texts query(db,
            "INSERT INTO graphs(path,name,pages,journals,opened) VALUES(?1,?2,?3,?4,?5)"
            " ON CONFLICT(path) DO UPDATE SET name=excluded.name, pages=excluded.pages,"
            " journals=excluded.journals, opened=excluded.opened",
            {canonical, QFileInfo(canonical).fileName(), QString::number(pages), QString::number(journals),
             opened.toString(Qt::ISODateWithMs)});
        query.done();
    }
    sqlite3_close(db);
}

void Library::forgetGraph(const QString &database, const QString &path) {
    QString error;
    sqlite3 *db = openLibrary(database, &error);
    if (!db) return;
    const QString canonical = QFileInfo(path).canonicalFilePath().isEmpty() ? path : QFileInfo(path).canonicalFilePath();
    {
        Texts query(db, "DELETE FROM graphs WHERE path=?1 OR path=?2", {canonical, path});
        query.done();
    }
    sqlite3_close(db);
}

QVector<GraphRecord> Library::graphs(const QString &database) {
    QVector<GraphRecord> result;
    QString error;
    sqlite3 *db = openLibrary(database, &error);
    if (!db) return result;
    {
        Texts query(db, "SELECT path,name,pages,journals,opened FROM graphs"
                        " ORDER BY opened IS NULL, opened DESC, name COLLATE NOCASE", {});
        auto text = [&](int column) {
            return QString::fromUtf8(reinterpret_cast<const char *>(sqlite3_column_text(query.value, column)));
        };
        while (query.value && sqlite3_step(query.value) == SQLITE_ROW) {
            GraphRecord row;
            row.path = text(0);
            row.name = text(1);
            if (sqlite3_column_type(query.value, 2) != SQLITE_NULL) row.pages = sqlite3_column_int(query.value, 2);
            if (sqlite3_column_type(query.value, 3) != SQLITE_NULL) row.journals = sqlite3_column_int(query.value, 3);
            if (sqlite3_column_type(query.value, 4) != SQLITE_NULL) row.opened = QDateTime::fromString(text(4), Qt::ISODateWithMs);
            result.push_back(row);
        }
    }
    sqlite3_close(db);
    return result;
}
