#include "engine.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>

static rust::Str str(const QByteArray &b) { return rust::Str(b.constData(), size_t(b.size())); }

static PageInfo toPage(const leyline::PageInfo &p) {
    return {qs(p.path), qs(p.title), p.journal, p.blocks, p.whiteboard};
}

static Block toBlock(const leyline::BlockInfo &b) {
    return {qs(b.id), qs(b.page), qs(b.parent), qs(b.text), int(b.ordinal), int(b.depth)};
}

template <typename V> static QVector<Block> toBlocks(const V &v) {
    QVector<Block> out;
    out.reserve(int(v.size()));
    for (const auto &b : v) out.push_back(toBlock(b));
    return out;
}

bool Engine::setRecoveryLimit(int keep, QString *error) {
    try {
        const auto db = (QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/leyline/files.sqlite").toUtf8();
        leyline::configure_recovery(str(db), uint32_t(keep));
        return true;
    } catch (const rust::Error &e) {
        if (error) *error = QString::fromUtf8(e.what());
        return false;
    }
}
bool Engine::open(const QString &path, QString *error) {
    try {
        QByteArray p = path.toUtf8();
        auto next = std::make_unique<rust::Box<leyline::Graph>>(leyline::open_graph(str(p)));
        auto s = (*next)->summary();
        graph_ = std::move(next);
        path_ = QFileInfo(path).canonicalFilePath();
        editable_ = QFileInfo(path).isDir();
        journal_ = editable_ ? JournalFormat::read(path_) : JournalFormat{};
        pages_ = s.pages;
        blocks_ = s.blocks;
        return true;
    } catch (const rust::Error &e) {
        if (error) *error = QString::fromUtf8(e.what());
        return false;
    }
}

std::unique_ptr<rust::Box<leyline::Editor>> Engine::editBlock(const QString &id,const QString &database,const QString &peer,QString *error) {
    try {
        const auto i=id.toUtf8(),d=database.toUtf8(),p=peer.toUtf8();
        return std::make_unique<rust::Box<leyline::Editor>>((*graph_)->begin_editor(str(i),str(d),str(p)));
    } catch (const rust::Error &e) { if(error)*error=QString::fromUtf8(e.what()); return {}; }
}
std::unique_ptr<rust::Box<leyline::Editor>> Engine::beginPreBlockEditor(const QString &path,const QString &database,const QString &peer,QString *error) {
    try {
        const auto pa=path.toUtf8(),d=database.toUtf8(),p=peer.toUtf8();
        return std::make_unique<rust::Box<leyline::Editor>>((*graph_)->begin_pre_block_editor(str(pa),str(d),str(p)));
    } catch (const rust::Error &e) { if(error)*error=QString::fromUtf8(e.what()); return {}; }
}
bool Engine::applyEditor(leyline::Editor &editor, QString *error, QHash<QString, QString> *identities) {
    try {
        const auto changes = editor.editor_refresh(**graph_);
        if (identities)
            for (const auto &change : changes)
                identities->insert(qs(change.from), qs(change.to));
        refreshSummary();
        return true;
    } catch (const rust::Error &e) {
        if (error) *error = QString::fromUtf8(e.what());
        return false;
    }
}
void Engine::refreshSummary() {
    const auto summary = (*graph_)->summary();
    pages_ = summary.pages;
    blocks_ = summary.blocks;
}
template <typename Call> bool Engine::structural(Call call, QHash<QString, QString> *identities, QString *error) {
    try {
        for (const auto &change : call())
            identities->insert(qs(change.from), qs(change.to));
        refreshSummary();
        return true;
    } catch (const rust::Error &e) {
        if (error) *error = QString::fromUtf8(e.what());
        return false;
    }
}

static QByteArray fileDatabase() {
    return QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation))
        .filePath("leyline/files.sqlite")
        .toUtf8();
}
bool Engine::reloadPage(const QString &path, bool *changed, QString *error) {
    try {
        const auto p = path.toUtf8(), d = fileDatabase();
        const bool moved = (*graph_)->reload_page(str(p), str(d));
        if (changed) *changed = moved;
        if (moved) refreshSummary();
        return true;
    } catch (const rust::Error &e) { if (error) *error = QString::fromUtf8(e.what()); return false; }
}
bool Engine::spliceBlock(const QString &id, const QString &expected, int at, int removed, const QString &text,
                         const QString &peer, QHash<QString, QString> *identities, QString *error) {
    auto editor = editBlock(id, QString::fromUtf8(fileDatabase()), peer, error);
    if (!editor)
        return false;
    try {
        if (qs((*editor)->editor_text()) != expected) {
            if (error)
                *error = "This block changed or has a retained draft; try again once it shows its saved text";
            return false;
        }
        const QByteArray inserted = text.toUtf8();
        (*editor)->editor_boundary();
        (*editor)->editor_splice(at, removed, rust::Str(inserted.constData(), size_t(inserted.size())));
        (*editor)->editor_boundary();
        const auto outcome = (*editor)->editor_flush();
        if (!outcome.projected) {
            if (error)
                *error = qs(outcome.status);
            return false;
        }
    } catch (const rust::Error &e) {
        if (error)
            *error = QString::fromUtf8(e.what());
        return false;
    }
    return applyEditor(**editor, error, identities);
}

bool Engine::setCollapsed(const QString &id, bool collapsed, const QString &peer,
                          QHash<QString, QString> *identities, QString *error) {
    const auto i = id.toUtf8(), p = peer.toUtf8(), db = fileDatabase();
    return structural([&] { return (*graph_)->set_collapsed(str(i), collapsed, str(db), str(p)); }, identities, error);
}
QString Engine::ensureBlockId(const QString &id, const QString &peer, QHash<QString, QString> *identities, QString *error) {
    const auto i = id.toUtf8(), p = peer.toUtf8(), db = fileDatabase();
    QString uuid;
    structural([&] {
        auto ensured = (*graph_)->ensure_block_id(str(i), str(db), str(p));
        uuid = qs(ensured.uuid);
        return std::move(ensured.changes);
    }, identities, error);
    return uuid;
}
bool Engine::indentBlocks(const QString &first, const QString &last, bool outdent, bool adoptSiblings,
                          const QString &peer, QHash<QString, QString> *identities, QString *error) {
    const auto f = first.toUtf8(), l = last.toUtf8(), p = peer.toUtf8(), db = fileDatabase();
    return structural([&] { return (*graph_)->indent_blocks(str(f), str(l), outdent, adoptSiblings, str(db), str(p)); },
                      identities, error);
}
QString Engine::copyMarkdown(const QString &first, const QString &last, QString *error, bool exact) const {
    try {
        const auto f = first.toUtf8(), l = last.toUtf8();
        return qs(exact ? (*graph_)->copy_rows_markdown(str(f), str(l)) : (*graph_)->copy_markdown(str(f), str(l)));
    } catch (const rust::Error &e) {
        if (error)
            *error = QString::fromUtf8(e.what());
        return {};
    }
}

QString Engine::cutMarkdown(const QString &first, const QString &last, QString *error, bool exact) const {
    try {
        const auto f = first.toUtf8(), l = last.toUtf8();
        return qs(exact ? (*graph_)->cut_rows_markdown(str(f), str(l)) : (*graph_)->cut_markdown(str(f), str(l)));
    } catch (const rust::Error &e) {
        if (error)
            *error = QString::fromUtf8(e.what());
        return {};
    }
}

bool Engine::removeBlocks(const QString &first, const QString &last, const QString &peer,
                          QHash<QString, QString> *identities, QString *error, bool exact) {
    const auto f = first.toUtf8(), l = last.toUtf8(), p = peer.toUtf8(), db = fileDatabase();
    return structural([&] {
        return exact ? (*graph_)->remove_rows(str(f), str(l), str(db), str(p))
                     : (*graph_)->remove_blocks(str(f), str(l), str(db), str(p));
    }, identities, error);
}

bool Engine::pasteMarkdown(const QString &after, const QString &markdown, const QString &peer, int *first, int *last,
                           QHash<QString, QString> *identities, QString *error) {
    const auto a = after.toUtf8(), m = markdown.toUtf8(), p = peer.toUtf8(), db = fileDatabase();
    return structural([&] {
        auto outcome = (*graph_)->paste_markdown(str(a), str(m), str(db), str(p));
        *first = int(outcome.first);
        *last = int(outcome.last);
        return std::move(outcome.changes);
    }, identities, error);
}
bool Engine::renamePage(const QString &page, const QString &name, QString *error) {
    try {
        const auto p = page.toUtf8(), n = name.toUtf8(), db = fileDatabase();
        (*graph_)->rename_page(str(p), str(n), str(db));
        refreshSummary();
        return true;
    } catch (const rust::Error &e) {
        if (error)
            *error = QString::fromUtf8(e.what());
        return false;
    }
}
QVector<Engine::DraftRetry> Engine::retryDrafts(const QString &skipPage, QString *error) {
    QVector<DraftRetry> out;
    try {
        const auto db = fileDatabase(), skip = skipPage.toUtf8();
        for (const auto &r : (*graph_)->retry_drafts(str(db), str(skip)))
            out.push_back({qs(r.page), r.saved, qs(r.status)});
        if (!out.isEmpty() && std::any_of(out.cbegin(), out.cend(), [](const DraftRetry &r) { return r.saved; })) {
            refreshSummary();
        }
    } catch (const rust::Error &e) {
        if (error)
            *error = QString::fromUtf8(e.what());
    }
    return out;
}
QStringList Engine::pageAliases(const QString &path) const {
    QStringList out;
    try {
        const auto p = path.toUtf8();
        for (const auto &alias : (*graph_)->page_aliases(str(p))) out << qs(alias);
    } catch (const rust::Error &) {}  // a path the engine refuses: no chips
    return out;
}

QVector<Engine::PageName> Engine::pageNames() const {
    QVector<PageName> out;
    for (const auto &n : (*graph_)->page_names()) out.push_back({qs(n.name), qs(n.path), n.alias});
    return out;
}

bool Engine::addAlias(const QString &page, const QString &name, QString *error) {
    try {
        const auto p = page.toUtf8(), n = name.toUtf8(), db = fileDatabase();
        (*graph_)->add_alias(str(p), str(n), str(db));
        return true;
    } catch (const rust::Error &e) {
        if (error) *error = QString::fromUtf8(e.what());
        return false;
    }
}

bool Engine::removeAlias(const QString &page, const QString &name, QString *error) {
    try {
        const auto p = page.toUtf8(), n = name.toUtf8(), db = fileDatabase();
        (*graph_)->remove_alias(str(p), str(n), str(db));
        return true;
    } catch (const rust::Error &e) {
        if (error) *error = QString::fromUtf8(e.what());
        return false;
    }
}

bool Engine::createEmptyPage(const QString &page, QString *error) {
    try {
        const auto p = page.toUtf8(), db = fileDatabase();
        (*graph_)->create_empty_page(str(p), str(db));
        refreshSummary();
        return true;
    } catch (const rust::Error &e) {
        if (error)
            *error = QString::fromUtf8(e.what());
        return false;
    }
}
bool Engine::trashPage(const QString &page, QString *error, QString *trashPath) {
    try {
        const auto p = page.toUtf8(), db = fileDatabase();
        const QString destination = qs((*graph_)->lifecycle_trash(str(p), str(db)));
        if (trashPath)
            *trashPath = destination;
        conflicts_.remove(page);
        refreshSummary();
        return true;
    } catch (const rust::Error &e) {
        if (error)
            *error = QString::fromUtf8(e.what());
        return false;
    }
}
bool Engine::restorePath(const QString &path, QString *error) {
    try {
        const auto p = path.toUtf8(), db = fileDatabase();
        (*graph_)->lifecycle_restore(str(p), str(db));
        conflicts_.remove(path);
        return true;
    } catch (const rust::Error &e) {
        if (error)
            *error = QString::fromUtf8(e.what());
        return false;
    }
}
bool Engine::keepPath(const QString &path, QString *error) {
    try {
        const auto p = path.toUtf8(), db = fileDatabase();
        (*graph_)->lifecycle_keep(str(p), str(db));
        conflicts_.remove(path);
        return true;
    } catch (const rust::Error &e) {
        if (error)
            *error = QString::fromUtf8(e.what());
        return false;
    }
}
QVector<Engine::LifecycleOutcome> Engine::reconcileLifecycle(QString *error) {
    QVector<LifecycleOutcome> out;
    if (!graph_ || !editable_) return out;
    try {
        const auto db = fileDatabase();
        for (const auto &o : (*graph_)->lifecycle_reconcile(str(db))) {
            LifecycleOutcome item{qs(o.kind), qs(o.path), qs(o.at), qs(o.replica)};
            if (item.kind == "conflict")
                conflicts_.insert(item.path, {item.at, item.replica});
            else
                conflicts_.remove(item.path);
            out.push_back(item);
        }
        refreshSummary();
    } catch (const rust::Error &e) {
        if (error)
            *error = QString::fromUtf8(e.what());
    }
    return out;
}
QVector<Engine::Recycled> Engine::recycled() const {
    QVector<Recycled> out;
    if (!graph_) return out;
    try {
        const auto db = fileDatabase();
        for (const auto &r : (*graph_)->lifecycle_recycled(str(db)))
            out.push_back({qs(r.path), qs(r.recycled)});
    } catch (const rust::Error &) {
    }
    return out;
}
QStringList Engine::unusedAssets() const {
    QStringList out;
    if (!graph_) return out;
    try {
        const auto db = fileDatabase();
        for (const auto &a : (*graph_)->unused_assets(str(db)))
            out << qs(a);
    } catch (const rust::Error &) {
    }
    return out;
}

QVector<PageInfo> Engine::pages() const {
    QVector<PageInfo> out;
    for (const auto &p : (*graph_)->pages()) out.push_back(toPage(p));
    return out;
}

PageInfo Engine::page(const QString &path) const {
    try {
        QByteArray p = path.toUtf8();
        return toPage((*graph_)->page(str(p)));
    } catch (const rust::Error &) {
        return {};
    }
}

QVector<Block> Engine::blocks(const QString &path) const {
    QByteArray p = path.toUtf8();
    return toBlocks((*graph_)->blocks(str(p)));
}

QString Engine::preBlock(const QString &path) const {
    try {
        QByteArray p = path.toUtf8();
        return qs((*graph_)->pre_block(str(p)));
    } catch (const rust::Error &) {
        return {};
    }
}

QVector<qint64> Engine::recoverySnapshots(const QString &page) const {
    QVector<qint64> out;
    try {
        const auto db = fileDatabase(), p = page.toUtf8();
        for (qint64 id : (*graph_)->page_recovery_snapshots(str(p), str(db)))
            out.push_back(id);
    } catch (const rust::Error &) {}  // no source dir / unreadable: no recovery view
    return out;
}

QString Engine::recoverSnapshot(const QString &page, qint64 id, QString *error) const {
    try {
        const auto db = fileDatabase(), p = page.toUtf8();
        return qs((*graph_)->recover_snapshot(str(p), id, str(db)));
    } catch (const rust::Error &e) {
        if (error)
            *error = QString::fromUtf8(e.what());
        return {};
    }
}

Block Engine::block(const QString &id) const {
    try {
        QByteArray i = id.toUtf8();
        return toBlock((*graph_)->block(str(i)));
    } catch (const rust::Error &) {
        return {};
    }
}

QString Engine::resolvePage(const QString &name, QString *error) const {
    QByteArray n = name.toUtf8();
    try {
        return qs((*graph_)->resolve_page(str(n)));
    } catch (const rust::Error &e) {
        if (error)
            *error = QString::fromUtf8(e.what());
        return {};
    }
}

QVector<Block> Engine::backlinks(const QString &title) const {
    QByteArray t = title.toUtf8();
    return toBlocks((*graph_)->backlinks(str(t)));
}

Engine::BacklinkPage Engine::backlinksPage(const QString &title, int offset) const {
    QByteArray t = title.toUtf8();
    const auto page = (*graph_)->backlinks_page(str(t), uint32_t(std::max(0, offset)));
    return {toBlocks(page.blocks), page.has_more};
}

QVector<Block> Engine::unlinkedReferences(const QString &title, bool foldAccents) const {
    QByteArray t = title.toUtf8();
    return toBlocks((*graph_)->unlinked_references(str(t), foldAccents));
}

QVector<Block> Engine::blockRefs(const QString &id) const {
    QByteArray i = id.toUtf8();
    return toBlocks((*graph_)->block_refs(str(i)));
}

QVector<GraphLink> Engine::pageLinks(const QString &path, QString *error) const {
    QByteArray p = path.toUtf8();
    QVector<GraphLink> out;
    try {
        for (const auto &link : (*graph_)->page_links(str(p)))
            out.push_back({qs(link.source_page), qs(link.target_page), qs(link.source_block),
                           qs(link.text), qs(link.kind)});
    } catch (const rust::Error &e) {
        if (error) *error = QString::fromUtf8(e.what());
    }
    return out;
}

QVector<GraphEdge> Engine::graphEdges(QString *error) const {
    QVector<GraphEdge> out;
    try {
        for (const auto &edge : (*graph_)->graph_edges())
            out.push_back({qs(edge.source_page), qs(edge.target_page), edge.source_blocks});
    } catch (const rust::Error &e) {
        if (error) *error = QString::fromUtf8(e.what());
    }
    return out;
}

QVector<Block> Engine::search(const QString &text) const {
    QByteArray t = text.toUtf8();
    return toBlocks((*graph_)->search(str(t)));
}

leyline::Markup Engine::markup(const QString &text) {
    QByteArray t = text.toUtf8();
    return leyline::markup(str(t));
}

QString Engine::plain(const QString &text) {
    QByteArray t = text.toUtf8();
    return qs(leyline::plain(str(t)));
}
QString Engine::pageNameProblem(const QString &name) {
    const auto n = name.toUtf8();
    return qs(leyline::page_name_problem(str(n)));
}
