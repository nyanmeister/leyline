// Thin C++ face of the Rust engine (bridge crate). QString in, QString out.
#pragma once
#include "rust/cxx.h"
#include "leyline-bridge/src/lib.rs.h"
#include "journal_format.h"
#include <QString>
#include <QHash>
#include <QVector>
#include <memory>

struct PageInfo {
    QString path, title;
    bool journal = false;
    qint64 blocks = 0;
    bool whiteboard = false;  // a Logseq whiteboard shown as a read-only page of its cards (engine 0.7.33)
};

struct Block {
    QString id, page, parent, text;
    int ordinal = 0, depth = 0;
};

struct GraphLink {
    QString sourcePage, targetPage, sourceBlock, text, kind;
};
struct GraphEdge {
    QString sourcePage, targetPage;
    qint64 sourceBlocks = 0;
};

inline QString qs(const rust::String &s) { return QString::fromUtf8(s.data(), int(s.size())); }

class Engine {
public:
    static bool setRecoveryLimit(int keep, QString *error);
    bool open(const QString &path, QString *error);
    QString path() const { return path_; }
    bool editable() const { return editable_; }
    const JournalFormat &journal() const { return journal_; }
    std::unique_ptr<rust::Box<leyline::Editor>> editBlock(const QString &id,const QString &database,const QString &peer,QString *error);
    // An editor on a page's bare pre-block, keyed by page path (the pre-block has no
    // block id). Returns the same Editor as editBlock; editor_id yields Sol's
    // pre-block:<len>:<path> sentinel (see preBlockSentinel in rows.h).
    std::unique_ptr<rust::Box<leyline::Editor>> beginPreBlockEditor(const QString &path,const QString &database,const QString &peer,QString *error);
    // The archive takes the editor's saved page; `identities` gets the renames of the
    // blocks it was showing (causal ids adopted on opening, moves of a structural edit).
    bool applyEditor(leyline::Editor &editor, QString *error, QHash<QString, QString> *identities = nullptr);
    // Re-read a page changed outside the program (asked 2026-10-27); `changed` says
    // whether the index moved. False with `error` when the file cannot be read.
    bool reloadPage(const QString &path, bool *changed, QString *error);
    // Replace `removed` UTF-16 units at `at` in block `id`'s text with `text`, as one undo
    // step through the file editor's save path. `expected` is the text the offsets were
    // taken from; anything else (a retained draft, a concurrent edit) is refused.
    bool spliceBlock(const QString &id, const QString &expected, int at, int removed, const QString &text,
                     const QString &peer, QHash<QString, QString> *identities, QString *error);
    bool setCollapsed(const QString &id, bool collapsed, const QString &peer, QHash<QString,QString> *identities, QString *error);
    // The block's durable id:: UUID for a reference, assigned and saved first when it has none
    // (engine 0.7.30). Empty on failure, with *error. Identity changes as setCollapsed reports them.
    QString ensureBlockId(const QString &id, const QString &peer, QHash<QString,QString> *identities, QString *error);
    // The sibling run first..last (subtrees included) one level in or out, as one undo step.
    // adoptSiblings: an outdent makes the later siblings the run's children (Logseq's default)
    // instead of refusing. A move with nothing to do succeeds with no identity changes.
    bool indentBlocks(const QString &first, const QString &last, bool outdent, bool adoptSiblings,
                      const QString &peer, QHash<QString, QString> *identities, QString *error);
    // Markdown of first..last for the clipboard: re-based, without id:: lines.
    QString copyMarkdown(const QString &first, const QString &last, QString *error = nullptr, bool exact = false) const;
    QString cutMarkdown(const QString &first, const QString &last, QString *error = nullptr, bool exact = false) const;  // keeps id:: lines; exact = the rows only
    // Remove the run first..=last with subtrees; renamed offset-derived ids come back in identities.
    bool removeBlocks(const QString &first, const QString &last, const QString &peer,
                      QHash<QString, QString> *identities, QString *error,
                      bool exact = false);  // exact: the rows only, orphans promoted
    // Paste block Markdown after `after`'s subtree (into it when it is an empty leaf);
    // first/last are the ordinals of the pasted top-level run.
    bool pasteMarkdown(const QString &after, const QString &markdown, const QString &peer, int *first, int *last,
                       QHash<QString, QString> *identities, QString *error);
    bool renamePage(const QString &page, const QString &name, QString *error);
    // Aliases (engine 0.7.22): a page's alias:: names in source order; every title and
    // alias with its page; add or drop one through the same header writer as rename.
    QStringList pageAliases(const QString &path) const;
    struct PageName { QString name, path; bool alias = false; };
    QVector<PageName> pageNames() const;
    bool addAlias(const QString &page, const QString &name, QString *error);
    bool removeAlias(const QString &page, const QString &name, QString *error);
    bool createEmptyPage(const QString &page, QString *error);
    struct DraftRetry { QString page; bool saved; QString status; };
    // Retry every retained draft except the page an open editor is handling.
    QVector<DraftRetry> retryDrafts(const QString &skipPage, QString *error);
    // Page lifecycle (engine 0.7.32, asked 2026-11-04): Trash is the graph's own
    // logseq/.recycle folder plus one record per path under logseq/.leyline/lifecycle, so
    // a deletion travels with the graph's rsync and the other machines apply it. A copy
    // that came back unchanged is recycled again; one with newer changes is a conflict the
    // user decides (keep or trash). Pages, journals and assets alike.
    bool trashPage(const QString &page, QString *error, QString *trashPath = nullptr);
    bool restorePath(const QString &path, QString *error);  // back from .recycle; a live record retires the deletion
    bool keepPath(const QString &path, QString *error);     // a conflicted page stays; the live record retires the deletion
    struct LifecycleOutcome { QString kind, path, at, replica; };  // kind: removed | conflict | restored
    QVector<LifecycleOutcome> reconcileLifecycle(QString *error);  // apply every record; conflicts kept in conflicts()
    struct Recycled { QString path, recycled; };
    QVector<Recycled> recycled() const;      // deleted records whose recycled file still exists
    QStringList unusedAssets() const;        // assets/ files no page mentions
    struct Conflict { QString at, replica; };
    const QHash<QString, Conflict> &conflicts() const { return conflicts_; }
    void clearConflict(const QString &path) { conflicts_.remove(path); }
    QVector<PageInfo> pages() const;
    PageInfo page(const QString &path) const;
    QVector<Block> blocks(const QString &path) const;
    // The page's text before its first bullet, Logseq's pre-block; empty when none.
    QString preBlock(const QString &path) const;
    // Protected recovery drafts for a page (engine 0.7.26 durability): the ids the
    // engine kept when an outside writer destructively replaced the source mid-edit,
    // oldest first. Empty when none (and for a read-only archive with no source dir).
    QVector<qint64> recoverySnapshots(const QString &page) const;
    // One protected draft's text for review/export; empty + *error set on failure.
    QString recoverSnapshot(const QString &page, qint64 id, QString *error) const;
    Block block(const QString &id) const;
    QString resolvePage(const QString &name, QString *error = nullptr) const;
    QVector<Block> backlinks(const QString &title) const;
    // One window of up to 200 backlinks from `offset`; hasMore says another follows.
    struct BacklinkPage { QVector<Block> blocks; bool hasMore = false; };
    BacklinkPage backlinksPage(const QString &title, int offset) const;
    // Plain mentions of the page's names outside links, at most 200 (engine 0.7.14).
    QVector<Block> unlinkedReferences(const QString &title, bool foldAccents = true) const;
    QVector<Block> blockRefs(const QString &id) const;
    QVector<GraphLink> pageLinks(const QString &path, QString *error = nullptr) const;
    QVector<GraphEdge> graphEdges(QString *error = nullptr) const;
    QVector<Block> search(const QString &text) const;
    qint64 pageCount() const { return pages_; }
    qint64 blockCount() const { return blocks_; }
    static leyline::Markup markup(const QString &text);
    static QString plain(const QString &text);
    // Empty when the name is allowed as a page name on every platform; else why not.
    static QString pageNameProblem(const QString &name);
private:
    void refreshSummary();
    // One structural edit through the bridge: `call` returns the engine's identity changes,
    // which land in `identities`; a bridge error lands in `error` and returns false.
    template <typename Call> bool structural(Call call, QHash<QString, QString> *identities, QString *error);
    QString path_;
    bool editable_ = false;
    JournalFormat journal_;
    std::unique_ptr<rust::Box<leyline::Graph>> graph_;
    QHash<QString, Conflict> conflicts_;  // path -> deleted elsewhere, this copy newer
    qint64 pages_ = 0, blocks_ = 0;
};
