// One row per distinct view, scoped to its source graph. No content is copied.
#pragma once
#include "location.h"
#include <QDateTime>
#include <QHash>
#include <QString>
#include <QVector>
#include <optional>
struct sqlite3;

// Fold keys are identity components separated by U+001F, including card owners.
QString remapFoldKey(const QString &key, const QHash<QString,QString> &identities);

// A graph folder Leyline has opened, for the chooser. Counts are -1 until known
// (a graph seeded from older views rows); opened is invalid for those too.
struct GraphRecord {
    QString path, name;
    int pages = -1, journals = -1;
    QDateTime opened;
};

class Library {
public:
    explicit Library(const QString &graph, const QString &database = {});
    ~Library();
    Library(const Library &) = delete;
    Library &operator=(const Library &) = delete;
    void setGraph(const QString &graph) { graph_ = graph; }
    QString error() const { return error_; }
    static bool accepts(const Location &location);
    void visit(const Location &location);
    bool pinned(const Location &location) const;
    void togglePin(const Location &location);
    QVector<Location> list(bool pins) const;
    // Fold overrides for the graph, by Row::foldKey (see outline.h): the places a
    // block was folded or opened against its collapsed:: property.
    QHash<QString, bool> folds() const;
    void setFold(const QString &key, std::optional<bool> folded);  // nullopt forgets the override
    void renameFolds(const QHash<QString,QString> &identities);
    void renameFold(const QString &from, const QString &to);       // a block's identity changed
    // The graphs table, outside any one graph. An empty database means the default file.
    static void rememberGraph(const QString &database, const QString &path, int pages, int journals,
                              const QDateTime &opened = QDateTime::currentDateTime());
    static QVector<GraphRecord> graphs(const QString &database);  // newest first
    static void forgetGraph(const QString &database, const QString &path);  // drops its record only
private:
    sqlite3 *db_ = nullptr;
    QString graph_, error_;
};
