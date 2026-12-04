// Row builders: engine data -> rows for the OutlineView.
#pragma once
#include "engine.h"
#include "library.h"
#include "location.h"
#include "outline.h"
#include <QHash>
#include <QSet>
#include <QVector>
#include <vector>

struct FoldState {
    QHash<QString, bool> overrides; // user toggles by Row::foldKey; default is Row::foldDefault
    QSet<QString> revealed;         // transient ancestor expansion for editing/navigation
    // A fold whose collapsed:: write to the file is still in flight (asked 2026-11-30:
    // a fold on a 227 KB page spent ~350 ms in the engine before the view moved). The
    // shell shows the toggle at once by recording the wanted state here, which wins over
    // the file's collapsed:: default below, then clears it once the write lands. Never
    // loaded from the library or persisted: it exists only for the length of one write.
    QHash<QString, bool> pending;
    bool sourceDefaults = false;    // view policy on a shallow copy, never persisted
    bool sourceFolds = true;        // Advanced option: a fold on an origin page writes collapsed::
    bool folded(const QString &key, bool collapsed) const {
        if (revealed.contains(key))
            return false;
        if (const auto it = pending.constFind(key); it != pending.cend())
            return *it;
        if (sourceDefaults && !key.contains(separator))
            return collapsed;
        return overrides.value(key, collapsed);
    }

    // Keys inside cards end in the block id after this separator (see Row::foldKey).
    static constexpr QChar separator = QChar(0x1f);
};

// The pre-block editor-id sentinel (Sol's engine, SOL-DONE.md 2026-10-29):
// "pre-block:<UTF-8 byte length of page path>:<full page path>", disjoint from block
// UUIDs and generated source: ids. A bare-heading first line has no block id, so its
// row and its editor are keyed by this instead. Computed here for the row id; the
// engine's editor_id() returns the identical string, and the editing test asserts the
// two match so the format cannot drift apart silently.
inline QString preBlockSentinel(const QString &page) {
    return QStringLiteral("pre-block:%1:%2").arg(page.toUtf8().size()).arg(page);
}
inline bool isPreBlockId(const QString &id) { return id.startsWith(QStringLiteral("pre-block:")); }
// The page path a sentinel carries: everything after its second colon (the path may
// itself contain a colon; the length prefix is for injectivity, not needed to split).
inline QString preBlockPage(const QString &id) {
    const int first = id.indexOf(QChar(':'));
    const int second = first < 0 ? -1 : id.indexOf(QChar(':'), first + 1);
    return second < 0 ? QString() : id.mid(second + 1);
}

QString journalTitle(const Engine &engine, const QString &raw);  // 2026_10_04 -> Oct 4th, 2026, per config.edn
QString pageTitle(const Engine &engine, const PageInfo &p);
QString locationTitle(const Engine &engine, const Location &loc);

// The distinct targets behind the Recent (pins=false) or Pinned (pins=true) view, in
// the order the library returns them. Recent merges a page first visited by name
// (EmptyPage) with the real page once its file exists and lists it once; both drop a
// target whose page no longer has a file. One source of truth for the reader's
// Recent/Pinned view and the sidebar list that replaces the page list.
QVector<Location> libraryTargets(const Engine &engine, const Library &library, bool pins);

// Blocks of one page as rows, folding applied; depth is relative to baseDepth.
// A block that is exactly {{embed ((id))}} or {{embed [[Page]]}} is followed by the
// target's rows in a card (Row::embed names the embedding block); they belong to
// their own page, so editing one edits that page.
void appendOutline(const Engine &e, std::vector<Row> &rows, const QVector<Block> &blocks,
                   const FoldState &fold, int baseDepth, const QString &highlightId,
                   int limit = -1, bool expandAll = false);
// How much of a page's references the reader has asked for (reader state, per page).
struct ReferencesView {
    int backlinkWindows = 1;  // 200-block windows of Linked references; Show more adds one
    bool unlinked = false;    // the Unlinked references section is open (queried only then)
    bool foldAccents = true;
};
std::vector<Row> pageRows(const Engine &e, const PageInfo &p, const FoldState &fold,
                          const QString &highlightId, bool expandAll = false,
                          const ReferencesView &refs = {});
std::vector<Row> journalRows(const Engine &e, const QVector<PageInfo> &pages, const FoldState &fold,
                             int offset, int count, int *consumed, bool expandAll = false);
std::vector<Row> resultRows(const Engine &e, const QString &title, const QString &subtitle, const QVector<Block> &hits);
