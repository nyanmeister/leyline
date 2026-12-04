// Logseq's :favorites vector in logseq/config.edn: the pin list that travels with the
// graph. Pinned pages live here (asked 2026-10-30: pins did not follow the graph between
// machines; the local library only knew its own). Logseq shows the same list under
// "Favorites", so a pin made in either program appears in both. Graph and search pins
// stay in the local library, which Logseq has no word for.
//
// The file is edited textually, the way Logseq's own rewrite-edn does: only the vector's
// characters change, comments and everything else stay byte for byte. Names are written
// as the page's title (journals as their formatted title, Logseq's original-name).
#pragma once
#include <QString>
#include <QStringList>

struct Favorites {
    // The names in :favorites, in file order; empty when the file or key is missing.
    static QStringList read(const QString &graphRoot, QString *error = nullptr);
    // Rewrites :favorites to exactly `names` (atomically, via QSaveFile). A missing key is
    // added before the map's closing brace; a missing file becomes a one-key map.
    static bool write(const QString &graphRoot, const QStringList &names, QString *error);

    // The text transforms, exposed for tests.
    static QStringList parse(const QString &edn);
    static QString rewrite(const QString &edn, const QStringList &names, QString *error);
};

class Engine;
class Library;
struct Location;
// The graph-carried name of a page: its title, journals as their formatted title.
QString favoriteName(const Engine &engine, const QString &path);
// The page path a favorite names, or empty when no page has that name.
QString favoritePath(const Engine &engine, const QString &name);
// Pin state across both stores: pages in :favorites, graphs and searches in the library.
bool isPinned(const Engine &engine, const Library &library, const Location &loc);
bool togglePin(const Engine &engine, Library &library, const Location &loc, QString *error);
// Page pins made before 0.7.76 sit in the library; move them into :favorites once.
bool migratePagePins(const Engine &engine, Library &library, QString *error);
