#include "rows.h"
#include "favorites.h"
#include <QDate>

QString locationTitle(const Engine &engine, const Location &loc) {
    switch (loc.kind) {
    case Location::PageView: return pageTitle(engine, engine.page(loc.key));
    case Location::EmptyPage:
        return loc.key;
    case Location::Journals: return "Journals";
    case Location::Search: return loc.key.isEmpty() ? "Search" : "Search: " + loc.key;
    case Location::BlockRefs: return "Block references";
    case Location::Graph: return loc.key.isEmpty() ? "Graph · All pages" : "Graph · " + pageTitle(engine, engine.page(loc.key));
    case Location::Recent: return "Recent";
    case Location::Pinned: return "Pinned";
    }
    return "Leyline";
}

QVector<Location> libraryTargets(const Engine &engine, const Library &library, bool pins) {
    QVector<Location> out;
    // Recent repeats a page visited by name before it existed (EmptyPage "X") and again
    // as pages/X.md; only the engine knows that name's path, so the merge is here, not in
    // SQL. Pins stay as stored (you cannot pin an EmptyPage by name without a file).
    QSet<QPair<int, QString>> seen;
    if (pins) {
        // Pinned pages are the graph's :favorites (favorites.h), in Logseq's order; the
        // library's own page pins follow only while a config.edn refuses to take them.
        for (const QString &name : Favorites::read(engine.path())) {
            const QString path = favoritePath(engine, name);
            const QPair<int, QString> key{Location::PageView, path};
            if (path.isEmpty() || seen.contains(key)) continue;
            seen.insert(key);
            out.push_back({Location::PageView, path, {}});
        }
    }
    for (auto target : library.list(pins)) {
        if (!pins && target.kind == Location::EmptyPage) {
            if (const QString path = engine.resolvePage(target.key); !path.isEmpty())
                target = {Location::PageView, path, {}};
        }
        if (!pins || target.kind == Location::PageView) {
            const QPair<int, QString> key{target.kind, target.key};
            if (seen.contains(key)) continue;
            seen.insert(key);
        }
        if ((target.kind == Location::PageView || (target.kind == Location::Graph && !target.key.isEmpty())) &&
            engine.page(target.key).path.isEmpty()) continue;
        out.push_back(target);
    }
    return out;
}

QString journalTitle(const Engine &engine, const QString &raw) { return engine.journal().titleFor(raw); }

QString pageTitle(const Engine &engine, const PageInfo &p) {
    return p.journal ? journalTitle(engine, p.title) : p.title;
}

static Row textRow(RowKind kind, const QString &text, const QString &target = QString()) {
    Row r;
    r.kind = kind;
    r.text = text;
    r.target = target;
    return r;
}

// {{embed ((id))}} or {{embed [[Page]]}} and nothing else in the block.
struct EmbedTarget {
    leyline::SpanKind kind = leyline::SpanKind::Text;  // BlockRef or PageRef when set
    QString target;
};
static EmbedTarget embedTarget(const leyline::Markup &m) {
    EmbedTarget result;
    if (m.heading || !m.task.empty()) return result;
    int stage = 0;  // 0: expect "{{embed", 1: expect the reference, 2: expect "}}", 3: done
    for (const auto &s : m.spans) {
        const QString text = qs(s.text).trimmed();
        switch (stage) {
        case 0:
            if (s.kind != leyline::SpanKind::Text || text != "{{embed") return {};
            break;
        case 1:
            if (s.kind != leyline::SpanKind::BlockRef && s.kind != leyline::SpanKind::PageRef) return {};
            result.kind = s.kind;
            result.target = qs(s.target);
            break;
        case 2:
            if (s.kind != leyline::SpanKind::Text || text != "}}") return {};
            break;
        default:
            if (s.kind == leyline::SpanKind::Break || (s.kind == leyline::SpanKind::Text && text.isEmpty()))
                continue;
            return {};
        }
        ++stage;
    }
    return stage == 3 ? result : EmbedTarget{};
}

// `embed` names the card (the embedding block's id); `context` is that row's fold
// key, so folds inside the card are remembered apart from the page the block lives
// on; `rootOpen` lets the embedded block itself ignore its own collapsed:: property.
static void appendRows(const Engine &e, std::vector<Row> &rows, const QVector<Block> &blocks,
                       const FoldState &fold, int baseDepth, const QString &highlightId, int limit,
                       bool expandAll, const QString &embed, const QString &context, bool rootOpen,
                       QStringList &embedding);

// The embed block's own row carries the card; a missing or looping target is said
// in its place instead of a card.
static void appendEmbed(const Engine &e, std::vector<Row> &rows, Row &r, const EmbedTarget &target,
                        const FoldState &fold, bool expandAll, QStringList &embedding) {
    r.embedding = true;
    const QString key = target.kind == leyline::SpanKind::PageRef ? "page:" + target.target : target.target;
    // Folds inside the card are keyed by the place, not by the embedding block: its
    // page and what it embeds. A block without id:: gets a fresh provisional id on
    // every graph open, so a key built from the host's id could not be matched after
    // a restart; the page path and the target survive one. Two embeds of the same
    // target on one page share their folds, which is the smaller loss.
    const QString outer = r.foldKey.contains(FoldState::separator)
                              ? r.foldKey.left(r.foldKey.lastIndexOf(FoldState::separator)) + FoldState::separator
                              : QString();
    const QString context = outer + r.page + FoldState::separator + key;
    if (embedding.contains(key) || embedding.size() >= 4) {
        r.text = "Embed loops back into itself";
        rows.push_back(std::move(r));
        return;
    }
    const int depth = r.depth + 1;
    const QString id = r.id;
    if (target.kind == leyline::SpanKind::PageRef) {
        const QString path = e.resolvePage(target.target);
        const PageInfo page = path.isEmpty() ? PageInfo{} : e.page(path);
        if (page.path.isEmpty()) {
            r.text = "Embedded page not found: " + target.target;
            rows.push_back(std::move(r));
            return;
        }
        rows.push_back(std::move(r));
        Row title;
        title.kind = RowKind::Group;
        title.text = pageTitle(e, page);
        title.target = "open:" + page.path;
        title.depth = depth;
        title.embed = id;
        rows.push_back(std::move(title));
        embedding.push_back(key);
        appendRows(e, rows, e.blocks(page.path), fold, -depth, QString(), -1, expandAll, id, context, false,
                   embedding);
        embedding.pop_back();
        return;
    }
    const Block block = e.block(target.target);
    if (block.id.isEmpty()) {
        r.text = "Embedded block not found";
        rows.push_back(std::move(r));
        return;
    }
    rows.push_back(std::move(r));
    const QVector<Block> page = e.blocks(block.page);
    QVector<Block> subtree;  // the block and its descendants
    for (int i = 0; i < page.size(); ++i) {
        if (subtree.isEmpty()) {
            if (page[i].id == block.id) subtree.push_back(page[i]);
        } else if (page[i].depth > block.depth) {
            subtree.push_back(page[i]);
        } else {
            break;
        }
    }
    embedding.push_back(key);
    appendRows(e, rows, subtree, fold, block.depth - depth, QString(), -1, expandAll, id, context, true,
               embedding);
    embedding.pop_back();
}

static void appendRows(const Engine &e, std::vector<Row> &rows, const QVector<Block> &blocks,
                       const FoldState &fold, int baseDepth, const QString &highlightId, int limit,
                       bool expandAll, const QString &embed, const QString &context, bool rootOpen,
                       QStringList &embedding) {
    int hideBelow = -1;
    int emitted = 0;
    for (int i = 0; i < blocks.size(); ++i) {
        const Block &b = blocks[i];
        if (hideBelow >= 0 && b.depth > hideBelow) continue;
        hideBelow = -1;
        if (limit >= 0 && emitted >= limit) break;
        Row r;
        r.kind = RowKind::Block;
        r.id = b.id;
        r.page = b.page;
        r.depth = b.depth - baseDepth;
        r.embed = embed;
        r.markup = std::make_shared<leyline::Markup>(Engine::markup(b.text));
        r.highlight = b.id == highlightId;
        r.foldKey = context.isEmpty() ? b.id : context + FoldState::separator + b.id;
        r.foldDefault = r.markup->collapsed && !(rootOpen && i == 0);
        if (!expandAll && fold.folded(r.foldKey, r.foldDefault)) {
            int hidden = 0;
            for (int j = i + 1; j < blocks.size() && blocks[j].depth > b.depth; ++j) ++hidden;
            if (hidden) {
                r.folded = true;
                r.hidden = hidden;
                hideBelow = b.depth;
            }
        }
        ++emitted;
        const EmbedTarget target = embedTarget(*r.markup);
        if (!target.target.isEmpty() && !r.folded) {
            appendEmbed(e, rows, r, target, fold, expandAll, embedding);
            continue;
        }
        rows.push_back(std::move(r));
    }
}

void appendOutline(const Engine &e, std::vector<Row> &rows, const QVector<Block> &blocks,
                   const FoldState &fold, int baseDepth, const QString &highlightId, int limit,
                   bool expandAll) {
    QStringList embedding;
    appendRows(e, rows, blocks, fold, baseDepth, highlightId, limit, expandAll, QString(), QString(), false,
               embedding);
}

static QString breadcrumb(const Engine &e, const Block &b) {
    QStringList parts;
    QString parent = b.parent;
    for (int guard = 0; !parent.isEmpty() && guard < 12; ++guard) {
        Block p = e.block(parent);
        if (p.id.isEmpty()) break;
        QString t = Engine::plain(p.text);
        if (t.size() > 48) t = t.left(46) + "…";
        parts.prepend(t);
        parent = p.parent;
    }
    return parts.join(" › ");
}

static void appendHits(std::vector<Row> &rows, const Engine &e, const QVector<Block> &hits, const FoldState &fold,
                       bool withSubtree) {
    QString currentPage;
    QVector<Block> pageBlocks;
    for (const Block &b : hits) {
        if (b.page != currentPage) {
            currentPage = b.page;
            PageInfo src = e.page(currentPage);
            rows.push_back(textRow(RowKind::Group, pageTitle(e, src), "open:" + currentPage));
            if (withSubtree) pageBlocks = e.blocks(currentPage);
        }
        QString crumb = breadcrumb(e, b);
        if (!crumb.isEmpty()) rows.push_back(textRow(RowKind::Crumb, crumb));
        QVector<Block> subtree;
        if (withSubtree) {
            for (int i = 0; i < pageBlocks.size(); ++i) {
                if (pageBlocks[i].id != b.id) continue;
                subtree.push_back(pageBlocks[i]);
                for (int j = i + 1; j < pageBlocks.size() && pageBlocks[j].depth > b.depth && subtree.size() < 12; ++j)
                    subtree.push_back(pageBlocks[j]);
                break;
            }
        }
        if (subtree.isEmpty()) subtree.push_back(b);
        appendOutline(e, rows, subtree, fold, b.depth, QString());
    }
}

std::vector<Row> pageRows(const Engine &e, const PageInfo &p, const FoldState &fold,
                          const QString &highlightId, bool expandAll, const ReferencesView &refs) {
    std::vector<Row> rows;
    rows.push_back(textRow(RowKind::Title, pageTitle(e, p)));
    if (!p.path.isEmpty()) {
        // The alias chips beside the title (mockup C, 2026-10-27), and Add Alias when
        // the files can be written.
        rows.back().page = p.path;
        rows.back().aliases = e.pageAliases(p.path);
        rows.back().aliasAdd = e.editable();
        // Logseq's pre-block (asked 2026-10-27: a page whose first line is a bare
        // heading showed nothing for it, and its children could not be outdented).
        if (const QString pre = e.preBlock(p.path); !pre.isEmpty()) {
            Row r;
            r.kind = RowKind::PreBlock;
            r.text = pre;
            r.page = p.path;
            r.id = preBlockSentinel(p.path);  // editable since 0.7.68: a click opens its editor
            r.markup = std::make_shared<leyline::Markup>(Engine::markup(pre));
            rows.push_back(std::move(r));
        }
        const bool toFiles = e.editable() && fold.sourceFolds;
        auto sourceFold = fold; // QHash/QSet copies share storage, no per-row map copy
        sourceFold.sourceDefaults = toFiles;
        appendOutline(e, rows, e.blocks(p.path), sourceFold, 0, highlightId, -1, expandAll);
        for (auto &row : rows)
            row.sourceFold = toFiles && row.kind == RowKind::Block && row.embed.isEmpty();
    }
    // Linked references arrive in windows of 200 (engine 0.7.14, backlinks_page).
    // Show more asks for one window more; every render re-reads from the start,
    // so an edit between two requests cannot skip or repeat a block.
    QVector<Block> hits;
    bool more = false;
    for (int window = 0; window < std::max(1, refs.backlinkWindows); ++window) {
        const auto page = e.backlinksPage(p.title, hits.size());
        hits += page.blocks;
        more = page.hasMore;
        if (!more || page.blocks.isEmpty()) break;
    }
    rows.push_back(textRow(RowKind::Section, QString("Linked references · %1%2").arg(hits.size()).arg(more ? "+" : "")));
    if (hits.isEmpty())
        rows.push_back(textRow(RowKind::Note, "Nothing links here yet."));
    else
        appendHits(rows, e, hits, fold, true);
    if (more)
        rows.push_back(textRow(RowKind::Group, "Show more", "refs:more"));
    // Unlinked references, Logseq's section: plain mentions of the page's names
    // outside links. Queried only while open; a common word is a wide FTS scan.
    if (!refs.unlinked) {
        rows.push_back(textRow(RowKind::Section, "Unlinked references ▸", "refs:unlinked"));
    } else {
        const QVector<Block> mentions = e.unlinkedReferences(p.title, refs.foldAccents);
        rows.push_back(textRow(RowKind::Section,
                               QString("Unlinked references · %1%2 ▾").arg(mentions.size()).arg(mentions.size() >= 200 ? "+" : ""),
                               "refs:unlinked"));
        if (mentions.isEmpty())
            rows.push_back(textRow(RowKind::Note, "No plain mentions of this page."));
        else
            appendHits(rows, e, mentions, fold, true);
    }
    return rows;
}

std::vector<Row> journalRows(const Engine &e, const QVector<PageInfo> &pages, const FoldState &fold,
                             int offset, int count, int *consumed, bool expandAll) {
    std::vector<Row> rows;
    int seen = 0, taken = 0;
    for (const PageInfo &p : pages) {
        if (!p.journal) continue;
        if (seen++ < offset) continue;
        if (taken >= count) break;
        if (!rows.empty()) rows.push_back(textRow(RowKind::Gap, QString()));
        rows.push_back(textRow(RowKind::Title, journalTitle(e, p.title), "open:" + p.path));
        // A journal's own blocks are origin-page rows here as on the page itself: a
        // fold writes collapsed:: to the journal file, so it survives a restart and
        // shows in Logseq, where a SQLite override keyed by a provisional id would not.
        const bool toFiles = e.editable() && fold.sourceFolds;
        auto sourceFold = fold;
        sourceFold.sourceDefaults = toFiles;
        const size_t first = rows.size();
        appendOutline(e, rows, e.blocks(p.path), sourceFold, 0, QString(), -1, expandAll);
        for (size_t i = first; i < rows.size(); ++i)
            rows[i].sourceFold = toFiles && rows[i].kind == RowKind::Block && rows[i].embed.isEmpty();
        ++taken;
    }
    *consumed = taken;
    return rows;
}

std::vector<Row> resultRows(const Engine &e, const QString &title, const QString &subtitle, const QVector<Block> &hits) {
    std::vector<Row> rows;
    rows.push_back(textRow(RowKind::Title, title));
    rows.push_back(textRow(RowKind::Note, subtitle));
    if (hits.isEmpty()) rows.push_back(textRow(RowKind::Note, "No matches."));
    FoldState none;
    appendHits(rows, e, hits, none, false);
    return rows;
}
