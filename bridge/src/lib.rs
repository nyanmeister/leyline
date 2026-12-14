//! The contract between the Rust engine and the C++ Qt shell. Everything the
//! shell knows about a graph comes through here; the shell owns no state the
//! engine does not. Archives are read-only; directories support causal editing.
use leyline::archive::{Archive, IndexedBlock, Page};
use leyline::file_editor::Outdent;
use leyline::file_history::History;
use leyline::inline;
use std::path::{Path, PathBuf};
use std::{cell::RefCell, collections::HashMap, rc::Rc};

mod math;
use math::{math_font, math_layout};

#[cxx::bridge(namespace = "leyline")]
mod ffi {
    #[derive(Clone)]
    struct IdentityChange {
        from: String,
        to: String,
    }
    struct EnsuredId {
        uuid: String,
        changes: Vec<IdentityChange>,
    }
    /// A paste: the ordinals of the first and last top-level pasted blocks
    /// and the offset-derived ids that moved below them.
    #[derive(Clone)]
    struct PasteOutcome {
        first: usize,
        last: usize,
        changes: Vec<IdentityChange>,
    }
    #[derive(Clone)]
    struct PageInfo {
        path: String,
        title: String,
        journal: bool,
        blocks: i64,
        /// A Logseq whiteboard shown as a read-only page of its cards (engine 0.7.33).
        whiteboard: bool,
    }
    /// A page title or an alias:: name with the page it opens (engine 0.7.22).
    #[derive(Clone)]
    struct PageNameInfo {
        name: String,
        path: String,
        alias: bool,
    }
    #[derive(Clone)]
    struct BlockInfo {
        id: String,
        page: String,
        ordinal: i64,
        depth: i64,
        parent: String,
        text: String,
    }
    /// One 200-block window of backlinks; `has_more` says another window exists.
    struct BacklinkPage {
        blocks: Vec<BlockInfo>,
        has_more: bool,
    }
    #[derive(Clone)]
    struct GraphLink {
        source_page: String,
        target_page: String,
        source_block: String,
        text: String,
        kind: String,
    }
    struct GraphEdge {
        source_page: String,
        target_page: String,
        source_blocks: i64,
    }
    #[repr(u8)]
    enum SpanKind {
        Text,
        PageRef,
        Tag,
        BlockRef,
        Link,
        Image,
        Code,
        Break,
        CodeBlock,
        Math,
        MathBlock,
    }
    struct Span {
        kind: SpanKind,
        text: String,
        target: String,
        style: u8, // BOLD 1, ITALIC 2, STRIKE 4, MARK 8
        // Source offsets in UTF-16 units of the block text (QString positions):
        // the construct is start..end, its rendered text begins at inner
        // (inner == end when nothing renders verbatim). See inline::Span.
        start: u32,
        inner: u32,
        end: u32,
    }
    struct Property {
        key: String,
        value: String,
    }
    struct Markup {
        heading: u8,
        task: String,
        collapsed: bool,
        properties: Vec<Property>,
        spans: Vec<Span>,
        body_end: u32, // UTF-16 offset past the last body line
    }
    struct Summary {
        pages: i64,
        blocks: i64,
        graph_id: String,
    }
    struct EditorUpdate {
        changed: bool,
        text: String,
        status: String,
        source_changed: bool,
        caret: u32,
        selection: u32,
    }
    struct SaveOutcome {
        projected: bool,
        status: String,
    }
    /// One result of applying the graph's lifecycle records (engine 0.7.32):
    /// kind "removed" (a stale copy went back to .recycle), "conflict" (a copy with
    /// newer changes stayed; `at`/`replica` say who deleted it when) or "restored".
    struct LifecycleOutcome {
        kind: String,
        path: String,
        at: String,
        replica: String,
    }
    /// A deleted record whose recycled file still exists: original and recycled paths.
    struct RecycledEntry {
        path: String,
        recycled: String,
    }
    /// One retained draft after a retry: `saved` once the file holds it.
    struct DraftRetry {
        page: String,
        saved: bool,
        status: String,
    }
    /// One thing to draw for a formula, in em of the text size from the
    /// formula's top-left corner, y downwards (bridge math.rs).
    enum MathItemKind {
        /// The character `code` of `font`, its origin on the baseline at
        /// (x, y), drawn at `scale` times the text size.
        Glyph,
        /// A filled box from (x, y), `width` by `height`: a fraction bar, a
        /// \colorbox. `dashed` for \hdashline.
        Rule,
        /// An outline (`steps`, relative to (x, y)): a radical sign, a
        /// stretched arrow. Filled, or stroked when not `filled`.
        Path,
    }
    struct MathStep {
        op: u8, // 'M' move, 'L' line, 'Q' quadratic, 'C' cubic, 'Z' close
        x1: f32,
        y1: f32,
        x2: f32,
        y2: f32,
        x: f32,
        y: f32,
    }
    struct MathItem {
        kind: MathItemKind,
        color: u32, // 0xAARRGGBB, or 0 for the colour of the surrounding text
        x: f32,
        y: f32,
        width: f32,
        height: f32,
        font: String, // a name for math_font, e.g. "Main-Regular"
        code: u32,
        scale: f32,
        dashed: bool,
        filled: bool,
        steps: Vec<MathStep>,
    }
    struct MathLayout {
        error: String, // why the TeX could not be typeset; empty when it was
        width: f32,
        height: f32, // above the baseline
        depth: f32,  // below it
        items: Vec<MathItem>,
    }
    extern "Rust" {
        /// TeX math typeset in text style, or display style for a formula on
        /// a line of its own.
        fn math_layout(tex: &str, display: bool) -> MathLayout;
        /// The TrueType file of a font a glyph names; empty when the name is
        /// not a KaTeX font and the text's own font should draw the glyph.
        fn math_font(name: &str) -> &'static [u8];
        fn configure_recovery(database: &str, keep: u32) -> Result<()>;
        type Graph;
        type Editor;
        type PageRemoval;
        fn rename_page(self: &mut Graph, page: &str, name: &str, database: &str) -> Result<()>;
        /// Add or drop an alias:: name through the rename header path (engine 0.7.22).
        fn add_alias(self: &mut Graph, page: &str, name: &str, database: &str) -> Result<()>;
        fn remove_alias(self: &mut Graph, page: &str, name: &str, database: &str) -> Result<()>;
        fn create_empty_page(self: &mut Graph, page: &str, database: &str) -> Result<()>;
        /// Try again to write every retained draft except `skip_page` (the one
        /// an open editor is handling). Empty when nothing is waiting.
        fn retry_drafts(
            self: &mut Graph,
            database: &str,
            skip_page: &str,
        ) -> Result<Vec<DraftRetry>>;
        /// Page lifecycle (engine 0.7.32, asked 2026-11-04): Trash is logseq/.recycle plus a
        /// record under logseq/.leyline/lifecycle that the graph's rsync carries. Returns the
        /// recycled file's absolute path. Pages, journals and assets.
        fn lifecycle_trash(self: &mut Graph, path: &str, database: &str) -> Result<String>;
        fn lifecycle_restore(self: &Graph, path: &str, database: &str) -> Result<()>;
        /// A conflicted page stays as it is here; a live record retires the deletion everywhere.
        fn lifecycle_keep(self: &Graph, path: &str, database: &str) -> Result<()>;
        fn lifecycle_reconcile(self: &mut Graph, database: &str) -> Result<Vec<LifecycleOutcome>>;
        fn lifecycle_recycled(self: &Graph, database: &str) -> Result<Vec<RecycledEntry>>;
        fn unused_assets(self: &Graph, database: &str) -> Result<Vec<String>>;
        fn begin_removal(self: &Graph, page: &str, database: &str) -> Result<Box<PageRemoval>>;
        fn removal_path(self: &PageRemoval) -> String;
        fn finish_removal(self: &mut Graph, removal: &PageRemoval) -> Result<()>;
        fn set_collapsed(
            self: &mut Graph,
            id: &str,
            collapsed: bool,
            database: &str,
            peer: &str,
        ) -> Result<Vec<IdentityChange>>;
        /// The block's durable `id::` UUID for a block reference (engine 0.7.30,
        /// asked 2026-10-22): its own when it has one, else assigned and saved
        /// first, so the clipboard never promises an id the file lacks. An
        /// anonymous block's identity changes from its source id to the uuid.
        fn ensure_block_id(
            self: &mut Graph,
            id: &str,
            database: &str,
            peer: &str,
        ) -> Result<EnsuredId>;
        /// Indent (outdent) the sibling run `first..=last`, subtrees included,
        /// as one unit (asked 2026-10-21: a selected list). `adopt_siblings` is
        /// Logseq's default outdent: later siblings become the run's children
        /// instead of the move being refused. A move with nothing to do (already
        /// at the top level, no block above) returns no changes and is not an error.
        fn indent_blocks(
            self: &mut Graph,
            first: &str,
            last: &str,
            outdent: bool,
            adopt_siblings: bool,
            database: &str,
            peer: &str,
        ) -> Result<Vec<IdentityChange>>;
        /// The Markdown of blocks `first..=last` (subtrees included), re-based
        /// to the margin, without `id::` lines: what Ctrl+C puts on the clipboard.
        fn copy_markdown(self: &Graph, first: &str, last: &str) -> Result<String>;
        fn cut_markdown(self: &Graph, first: &str, last: &str) -> Result<String>;
        /// Exactly the rows `first..=last` (no subtree beyond `last`), orphans
        /// promoted as `remove_rows` would: the "Promote orphaned blocks" option.
        fn copy_rows_markdown(self: &Graph, first: &str, last: &str) -> Result<String>;
        fn cut_rows_markdown(self: &Graph, first: &str, last: &str) -> Result<String>;
        fn remove_rows(
            self: &mut Graph,
            first: &str,
            last: &str,
            database: &str,
            peer: &str,
        ) -> Result<Vec<IdentityChange>>;
        fn remove_blocks(
            self: &mut Graph,
            first: &str,
            last: &str,
            database: &str,
            peer: &str,
        ) -> Result<Vec<IdentityChange>>;
        fn paste_markdown(
            self: &mut Graph,
            after: &str,
            markdown: &str,
            database: &str,
            peer: &str,
        ) -> Result<PasteOutcome>;
        fn begin_editor(self: &Graph, id: &str, database: &str, peer: &str) -> Result<Box<Editor>>;
        /// An editor on a page's bare pre-block (its non-property text before the first
        /// bullet), keyed by page path since the pre-block has no block id. Returns the
        /// same Editor the block path uses, so every editor_* op and the page history
        /// work unchanged (engine: FileEditor::open_pre_block). editor_id returns Sol's
        /// `pre-block:<len>:<path>` sentinel; structural ops on it are refused by the core.
        fn begin_pre_block_editor(self: &Graph, path: &str, database: &str, peer: &str) -> Result<Box<Editor>>;
        fn editor_text(self: &Editor) -> Result<String>;
        fn editor_id(self: &Editor) -> Result<String>;
        fn editor_splice(self: &mut Editor, at: u32, removed: u32, text: &str) -> Result<()>;
        fn editor_save(self: &mut Editor);
        fn editor_flush(self: &mut Editor) -> Result<SaveOutcome>;
        fn editor_poll(self: &mut Editor, caret: u32, selection: u32) -> Result<EditorUpdate>;
        fn editor_add_block(self: &mut Editor) -> Result<()>;
        /// `folded`: the shell shows this block folded with children hidden, so Enter at
        /// its end lands a sibling below the subtree (engine 0.7.29).
        fn editor_split(
            self: &mut Editor,
            caret: u32,
            selection: u32,
            outdent_empty: bool,
            folded: bool,
        ) -> Result<()>;
        fn editor_indent(
            self: &mut Editor,
            outdent: bool,
            adopt_siblings: bool,
            caret: u32,
        ) -> Result<bool>;
        fn editor_remove_empty(self: &mut Editor, backwards: bool, target: &str) -> Result<u32>;
        /// Join this block onto the end of `target`, the visible block above it (engine
        /// 0.7.31); the editor moves to the target. UTF16 caret at the seam; u32::MAX when
        /// nothing was done. Refused when both blocks have children.
        fn editor_join(self: &mut Editor, other: &str, backwards: bool) -> Result<u32>;
        /// Backspace at the start / Delete at the end against the visible neighbour
        /// `other`: an empty leaf there is removed (u32::MAX: keep the caret), else
        /// the blocks are joined when `join` allows. Nothing when neither applies.
        fn editor_pull(self: &mut Editor, other: &str, backwards: bool, join: bool) -> Result<u32>;
        /// true: the view shows id:: and collapsed:: lines as text (engine 0.7.31); false
        /// (the default) hides them. Set before the first editor_text.
        fn editor_set_attributes_visible(self: &mut Editor, visible: bool);
        // UTF16 caret after the action; u32::MAX means the history was empty.
        fn editor_undo(self: &mut Editor, redo: bool) -> Result<u32>;
        fn editor_boundary(self: &Editor);
        fn editor_pause(self: &Editor, paused: bool);
        // Local undo grouping: "word", "pause" (default) or "keystroke"; unknown -> pause.
        fn editor_set_grouping(self: &mut Editor, mode: &str);
        fn editor_refresh(self: &mut Editor, graph: &mut Graph) -> Result<Vec<IdentityChange>>;
        /// Re-read one page from its file into the index when it changed outside
        /// (engine 0.7.23); true when the index changed.
        fn reload_page(self: &mut Graph, path: &str, database: &str) -> Result<bool>;
        fn open_graph(path: &str) -> Result<Box<Graph>>;
        /// The pages to list, which leaves out Logseq's Contents file while nobody has
        /// written in it (see `untouched_contents`). `page` and `resolve_page` still know it.
        fn pages(self: &Graph) -> Vec<PageInfo>;
        fn page(self: &Graph, path: &str) -> Result<PageInfo>;
        fn blocks(self: &Graph, path: &str) -> Vec<BlockInfo>;
        /// Logseq's pre-block: the page's non-property text before its first bullet
        /// (engine 0.7.21), "" when there is none. Shown without a bullet, not edited.
        fn pre_block(self: &Graph, path: &str) -> Result<String>;
        /// Protected pre-merge drafts for `page` (engine 0.7.26 durability): the ids
        /// the engine kept when an outside writer destructively replaced the source
        /// mid-edit, oldest first, empty when none. This is the explicit recovery view,
        /// not the status poll (recovery_summary carries the latest id for that).
        fn page_recovery_snapshots(self: &Graph, page: &str, database: &str) -> Result<Vec<i64>>;
        /// Export one protected draft's text by id, scoped to this graph and page,
        /// without touching the source or the database (engine `recover_snapshot`).
        fn recover_snapshot(self: &Graph, page: &str, id: i64, database: &str) -> Result<String>;
        fn block(self: &Graph, id: &str) -> Result<BlockInfo>;
        fn resolve_page(self: &Graph, name: &str) -> Result<String>;
        /// The page's alias:: names in source order and case.
        fn page_aliases(self: &Graph, path: &str) -> Result<Vec<String>>;
        /// Every title and alias with its page, for completion and the sidebar filter.
        fn page_names(self: &Graph) -> Vec<PageNameInfo>;
        fn backlinks(self: &Graph, title: &str) -> Vec<BlockInfo>;
        fn backlinks_page(self: &Graph, title: &str, offset: u32) -> BacklinkPage;
        /// Plain mentions of the page's names outside links (engine 0.7.14).
        fn unlinked_references(self: &Graph, title: &str, fold_accents: bool) -> Vec<BlockInfo>;
        fn block_refs(self: &Graph, id: &str) -> Vec<BlockInfo>;
        fn page_links(self: &Graph, path: &str) -> Result<Vec<GraphLink>>;
        fn graph_edges(self: &Graph) -> Result<Vec<GraphEdge>>;
        fn search(self: &Graph, text: &str) -> Vec<BlockInfo>;
        fn summary(self: &Graph) -> Summary;
        fn markup(text: &str) -> Markup;
        /// Versions of the engine and of this bridge, for --version.
        fn engine_version() -> String;
        fn bridge_version() -> String;
        fn plain(text: &str) -> String;
        /// Empty when `name` can be a page name on every platform; else the reason.
        fn page_name_problem(name: &str) -> String;
        /// Whether line `line` of an editor's text is code (a fence marker or inside
        /// an open fence): Tab there is text, not an outline move.
        fn in_fence(text: &str, line: u32) -> bool;
    }
}

pub struct Graph {
    archive: Archive,
    source: Option<PathBuf>,
    histories: RefCell<HashMap<String, Rc<RefCell<History>>>>,
    structural_cache: RefCell<Option<leyline::files::CachedPage>>,
}
pub struct Editor {
    core: leyline::file_editor::FileEditor,
    root: PathBuf,
}
pub struct PageRemoval(leyline::files::PageRemoval);
impl PageRemoval {
    fn removal_path(&self) -> String {
        self.0.path.to_string_lossy().into_owned()
    }
}

/// Logseq writes `pages/contents.md` holding one bare bullet into every graph folder it
/// sets up, as the text of its Contents sidebar, and writes it again when it finds it gone.
/// Until someone types in it, it is Logseq's file and not a page anyone made, so it is
/// not listed; from its first character on it is a page like any other.
fn untouched_contents(page: &Page, archive: &Archive) -> bool {
    page.title.eq_ignore_ascii_case("contents")
        && !page.journal
        && !page.whiteboard
        && archive
            .source(&page.path)
            .is_ok_and(|source| only_bare_bullets(&source))
}

fn only_bare_bullets(source: &str) -> bool {
    source.lines().all(|line| matches!(line.trim(), "" | "-"))
}

fn page_info(p: Page) -> ffi::PageInfo {
    ffi::PageInfo {
        path: p.path,
        title: p.title,
        journal: p.journal,
        blocks: p.blocks,
        whiteboard: p.whiteboard,
    }
}

fn block_info(b: IndexedBlock) -> ffi::BlockInfo {
    ffi::BlockInfo {
        id: b.id,
        page: b.page,
        ordinal: b.ordinal,
        depth: b.depth,
        parent: b.parent.unwrap_or_default(),
        text: b.text,
    }
}

fn blocks_of(result: leyline::Result<Vec<IndexedBlock>>) -> Vec<ffi::BlockInfo> {
    result
        .unwrap_or_default()
        .into_iter()
        .map(block_info)
        .collect()
}

/// The shell's switch for the engine's outdent modes (Advanced options, "Outdent
/// adopts later siblings"); a bool crosses the cxx boundary, the enum does not.
fn outdent_mode(adopt_siblings: bool) -> Outdent {
    if adopt_siblings {
        Outdent::AdoptSiblings
    } else {
        Outdent::Logical
    }
}


/// The ordinal of the block the shell names `id` in the editor's page.
fn ordinal_in(core: &leyline::file_editor::FileEditor, id: &str) -> leyline::Result<usize> {
    core.front
        .block_identities()?
        .iter()
        .position(|x| x == id)
        .ok_or_else(|| leyline::invalid("The selected blocks changed; refresh and retry"))
}

/// The shell's ids that changed: each block the archive showed, paired with
/// its identity after the edit through the engine's survivor map, or ordinal
/// for ordinal when nothing moved.
fn identity_changes(
    before: &[IndexedBlock],
    after: &[String],
    survivors: &[Option<usize>],
) -> Vec<ffi::IdentityChange> {
    before
        .iter()
        .enumerate()
        .filter_map(|(i, old)| {
            let at = if survivors.len() == before.len() { survivors[i]? } else { i };
            after
                .get(at)
                .filter(|new| **new != old.id)
                .map(|new| ffi::IdentityChange {
                    from: old.id.clone(),
                    to: new.clone(),
                })
        })
        .collect()
}

fn configure_recovery(database: &str, keep: u32) -> Result<(), String> {
    leyline::files::set_recovery_limit(Path::new(database), keep).map_err(|e| e.to_string())
}
fn open_graph(path: &str) -> Result<Box<Graph>, String> {
    let path = Path::new(path);
    let archive = if path.is_dir() {
        Archive::from_directory(path)
    } else {
        Archive::open(path)
    };
    archive
        .map(|archive| {
            Box::new(Graph {
                archive,
                histories: RefCell::new(HashMap::new()),
                structural_cache: RefCell::new(None),
                source: if path.is_dir() {
                    leyline::portable::canonical(path).ok()
                } else {
                    None
                },
            })
        })
        .map_err(|e| e.to_string())
}

impl Graph {
    /// The graph's directory; an archive has none and stays read-only.
    fn root(&self) -> Result<&Path, String> {
        self.source
            .as_deref()
            .ok_or_else(|| "Archives are read-only; open a Logseq directory to edit".into())
    }
    /// The archive takes a saved projection of `page` as the index shows it.
    fn adopt(
        &mut self,
        page: &str,
        projection: &leyline::files::Projection,
        graph: &str,
    ) -> leyline::Result<()> {
        let doc = leyline::file_doc::FileDoc::load(&projection.state, graph, page)?;
        self.archive
            .replace_page(page, doc.text()?.into_bytes(), &doc.block_identities()?)
    }
    fn create_empty_page(&mut self, page: &str, database: &str) -> Result<(), String> {
        let root = self.root()?;
        let mut store = leyline::files::FileStore::open(root, Path::new(database), None)
            .map_err(|e| e.to_string())?;
        store.create_empty_page(page).map_err(|e| e.to_string())?;
        let projection = store.sync(page, None).map_err(|e| e.to_string())?;
        if !projection.saved {
            return Err(projection.error);
        }
        self.adopt(page, &projection, &store.graph)
            .map_err(|e| e.to_string())
    }
    fn retry_drafts(
        &mut self,
        database: &str,
        skip_page: &str,
    ) -> Result<Vec<ffi::DraftRetry>, String> {
        let Some(root) = self.source.clone() else {
            return Ok(Vec::new());
        };
        let db = Path::new(database);
        if !db.exists() {
            return Ok(Vec::new());
        }
        let waiting: Vec<String> = leyline::files::recovery_summary(&root, db)
            .map_err(|e| e.to_string())?
            .into_iter()
            .filter(|draft| draft.pending && draft.page != skip_page)
            .map(|draft| draft.page)
            .collect();
        if waiting.is_empty() {
            return Ok(Vec::new());
        }
        let mut store =
            leyline::files::FileStore::open(&root, db, None).map_err(|e| e.to_string())?;
        let mut results = Vec::new();
        for page in waiting {
            let outcome = store.sync(&page, None).and_then(|projection| {
                if projection.saved {
                    self.adopt(&page, &projection, &store.graph)?;
                }
                Ok(projection)
            });
            results.push(match outcome {
                Ok(projection) => ffi::DraftRetry {
                    page,
                    saved: projection.saved,
                    status: projection.error,
                },
                Err(e) => ffi::DraftRetry {
                    page,
                    saved: false,
                    status: e.to_string(),
                },
            });
        }
        Ok(results)
    }
    fn rename_page(&mut self, page: &str, name: &str, database: &str) -> Result<(), String> {
        let root = self.root()?;
        let old = self.archive.page(page).map_err(|e| e.to_string())?;
        leyline::page_ops::validate_name(name).map_err(|e| e.to_string())?;
        if self
            .archive
            .find_page(name)
            .map_err(|e| e.to_string())?
            .is_some_and(|other| other.path != page)
        {
            return Err("Another page already uses that name or alias".into());
        }
        let mut store = leyline::files::FileStore::open(root, Path::new(database), None)
            .map_err(|e| e.to_string())?;
        let projection = store
            .rename_page(page, &old.title, name)
            .map_err(|e| e.to_string())?;
        if !projection.saved {
            return Err(format!(
                "Rename retained as a local draft: {}",
                projection.error
            ));
        }
        self.adopt(page, &projection, &store.graph)
            .map_err(|e| e.to_string())
    }
    fn lifecycle_store(&self, database: &str) -> Result<leyline::files::FileStore, String> {
        let root = self.root()?;
        leyline::files::FileStore::open(root, Path::new(database), None).map_err(|e| e.to_string())
    }
    fn lifecycle_trash(&mut self, path: &str, database: &str) -> Result<String, String> {
        let mut store = self.lifecycle_store(database)?;
        let recycled = leyline::lifecycle::trash(&mut store, &mut self.archive, path)
            .map_err(|e| e.to_string())?;
        let root = self.root()?;
        Ok(root.join(recycled).to_string_lossy().into_owned())
    }
    fn lifecycle_restore(&self, path: &str, database: &str) -> Result<(), String> {
        let store = self.lifecycle_store(database)?;
        leyline::lifecycle::restore(&store, path).map_err(|e| e.to_string())
    }
    fn lifecycle_keep(&self, path: &str, database: &str) -> Result<(), String> {
        let store = self.lifecycle_store(database)?;
        leyline::lifecycle::keep(&store, path).map_err(|e| e.to_string())
    }
    fn lifecycle_reconcile(&mut self, database: &str) -> Result<Vec<ffi::LifecycleOutcome>, String> {
        use leyline::lifecycle::LifecycleOutcome as O;
        let mut store = self.lifecycle_store(database)?;
        let outcomes = leyline::lifecycle::reconcile(&mut store, &mut self.archive)
            .map_err(|e| e.to_string())?;
        Ok(outcomes
            .into_iter()
            .map(|o| match o {
                O::Removed { path } => ffi::LifecycleOutcome { kind: "removed".into(), path, at: String::new(), replica: String::new() },
                O::Conflict { path, at, replica } => ffi::LifecycleOutcome { kind: "conflict".into(), path, at, replica },
                O::Restored { path } => ffi::LifecycleOutcome { kind: "restored".into(), path, at: String::new(), replica: String::new() },
            })
            .collect())
    }
    fn lifecycle_recycled(&self, database: &str) -> Result<Vec<ffi::RecycledEntry>, String> {
        let store = self.lifecycle_store(database)?;
        Ok(leyline::lifecycle::recycled(&store)
            .map_err(|e| e.to_string())?
            .into_iter()
            .map(|(path, recycled)| ffi::RecycledEntry { path, recycled })
            .collect())
    }
    fn unused_assets(&self, database: &str) -> Result<Vec<String>, String> {
        let store = self.lifecycle_store(database)?;
        leyline::lifecycle::unused_assets(&store).map_err(|e| e.to_string())
    }
    fn begin_removal(&self, page: &str, database: &str) -> Result<Box<PageRemoval>, String> {
        let root = self.root()?;
        self.archive.page(page).map_err(|e| e.to_string())?;
        leyline::files::FileStore::open(root, Path::new(database), None)
            .and_then(|store| store.prepare_removal(page))
            .map(|guard| Box::new(PageRemoval(guard)))
            .map_err(|e| e.to_string())
    }
    fn finish_removal(&mut self, removal: &PageRemoval) -> Result<(), String> {
        if self.source.as_deref() != Some(removal.0.root()) {
            return Err("Page belongs to a different graph".into());
        }
        removal.0.verify_removed().map_err(|e| e.to_string())?;
        self.archive
            .remove_page(&removal.0.page)
            .map_err(|e| e.to_string())
    }
    /// A structural edit on `id`'s page, through an editor opened on it: `edit`
    /// runs, the draft is flushed to the file, the archive takes the result and
    /// the shell gets the renames of the blocks it was showing.
    fn structural<T>(
        &mut self,
        id: &str,
        database: &str,
        peer: &str,
        edit: impl FnOnce(&mut leyline::file_editor::FileEditor) -> leyline::Result<T>,
    ) -> Result<(T, Vec<ffi::IdentityChange>), String> {
        let mut editor = self.block_editor(id, database, peer, true)?;
        let value = edit(&mut editor.core).map_err(|e| e.to_string())?;
        if !editor.core.flush().map_err(|e| e.to_string())? {
            return Err(editor.core.status.clone());
        }
        let changes = editor.editor_refresh(self)?;
        *self.structural_cache.get_mut() = editor.core.cache_acknowledged();
        Ok((value, changes))
    }
    fn set_collapsed(
        &mut self,
        id: &str,
        collapsed: bool,
        database: &str,
        peer: &str,
    ) -> Result<Vec<ffi::IdentityChange>, String> {
        self.structural(id, database, peer, |core| core.set_collapsed(collapsed))
            .map(|(_, changes)| changes)
    }
    fn ensure_block_id(
        &mut self,
        id: &str,
        database: &str,
        peer: &str,
    ) -> Result<ffi::EnsuredId, String> {
        let (uuid, changes) = self.structural(id, database, peer, |core| core.ensure_id())?;
        Ok(ffi::EnsuredId { uuid, changes })
    }
    /// Nothing to do (top level already, or no block above) is a silent no-op
    /// with no renames, as the inline editor already treats it (asked
    /// 2026-10-27: the first block's Tab and Shift+Tab used to report an error).
    fn indent_blocks(
        &mut self,
        first: &str,
        last: &str,
        outdent: bool,
        adopt_siblings: bool,
        database: &str,
        peer: &str,
    ) -> Result<Vec<ffi::IdentityChange>, String> {
        let (moved, changes) = self.structural(first, database, peer, |core| {
            let last = ordinal_in(core, last)?;
            core.indent_run(outdent, 0, Some(last), outdent_mode(adopt_siblings))
        })?;
        Ok(if moved { changes } else { Vec::new() })
    }

    fn copy_markdown(&self, first: &str, last: &str) -> Result<String, String> {
        self.markdown_run(first, last, false)
    }

    // A cut keeps id:: lines: the only copy moves with the paste.
    fn cut_markdown(&self, first: &str, last: &str) -> Result<String, String> {
        self.markdown_run(first, last, true)
    }

    fn copy_rows_markdown(&self, first: &str, last: &str) -> Result<String, String> {
        self.markdown_rows(first, last, false)
    }

    fn cut_rows_markdown(&self, first: &str, last: &str) -> Result<String, String> {
        self.markdown_rows(first, last, true)
    }

    fn markdown_rows(&self, first: &str, last: &str, keep_ids: bool) -> Result<String, String> {
        let (page, f, l) = self.ordinals(first, last)?;
        page.markdown_rows(f, l, keep_ids)
            .map_err(|e| e.to_string())
    }

    /// The page's parse and the ordinals of two of its blocks.
    fn ordinals(
        &self,
        first: &str,
        last: &str,
    ) -> Result<(leyline::markdown::SourcePage, usize, usize), String> {
        let block = self.archive.block(first).map_err(|e| e.to_string())?;
        let blocks = self
            .archive
            .page_blocks(&block.page)
            .map_err(|e| e.to_string())?;
        let ordinal = |id: &str| {
            blocks
                .iter()
                .position(|b| b.id == id)
                .ok_or_else(|| "The selected blocks changed; refresh and retry".to_string())
        };
        let source = self
            .archive
            .source(&block.page)
            .map_err(|e| e.to_string())?;
        let page =
            leyline::markdown::SourcePage::parse(source.into_bytes()).map_err(|e| e.to_string())?;
        Ok((page, ordinal(first)?, ordinal(last)?))
    }

    fn markdown_run(&self, first: &str, last: &str, keep_ids: bool) -> Result<String, String> {
        let (page, f, l) = self.ordinals(first, last)?;
        page.markdown_of(f, l, keep_ids).map_err(|e| e.to_string())
    }

    /// Remove the run `first..=last` (siblings at one level) with their
    /// subtrees (asked 2026-10-21: cut or delete whole parents). Offset-derived
    /// ids below the run move up; the renames come back for the UI's selection.
    fn remove_blocks(
        &mut self,
        first: &str,
        last: &str,
        database: &str,
        peer: &str,
    ) -> Result<Vec<ffi::IdentityChange>, String> {
        self.remove_span(first, last, database, peer, false)
    }

    /// Remove exactly the rows `first..=last` and promote what they orphan
    /// (asked 2026-10-26: the "Promote orphaned blocks" option).
    fn remove_rows(
        &mut self,
        first: &str,
        last: &str,
        database: &str,
        peer: &str,
    ) -> Result<Vec<ffi::IdentityChange>, String> {
        self.remove_span(first, last, database, peer, true)
    }

    fn remove_span(
        &mut self,
        first: &str,
        last: &str,
        database: &str,
        peer: &str,
        exact: bool,
    ) -> Result<Vec<ffi::IdentityChange>, String> {
        let (_, changes) = self.structural(first, database, peer, |core| {
            let last = ordinal_in(core, last)?;
            if exact {
                core.remove_rows(Some(last))
            } else {
                core.remove_run(Some(last))
            }
        })?;
        Ok(changes)
    }

    /// Paste `markdown` after `after`'s subtree as its siblings (into it when
    /// it is an empty leaf). Returns the pasted top-level ordinals and the
    /// renames of offset-derived ids below the paste.
    fn paste_markdown(
        &mut self,
        after: &str,
        markdown: &str,
        database: &str,
        peer: &str,
    ) -> Result<ffi::PasteOutcome, String> {
        let ((first, last, _), changes) =
            self.structural(after, database, peer, |core| core.insert_markdown(markdown))?;
        Ok(ffi::PasteOutcome {
            first,
            last,
            changes,
        })
    }

    fn reload_page(&mut self, path: &str, database: &str) -> Result<bool, String> {
        let root = self.root()?;
        // The program's own saves write exactly the indexed text: no store work for
        // those. Only a file that differs is taken through the store's merge.
        let indexed = self.archive.source(path).map_err(|e| e.to_string())?;
        let on_disk = std::fs::read(root.join(path)).map_err(|e| e.to_string())?;
        if on_disk == indexed.as_bytes() {
            return Ok(false);
        }
        let mut store = leyline::files::FileStore::open(root, Path::new(database), None)
            .map_err(|e| e.to_string())?;
        let (text, ids, saved) = store.acknowledged_page(path).map_err(|e| e.to_string())?;
        if !saved || text == indexed {
            return Ok(false);  // a draft of ours still waiting to land, or nothing new
        }
        self.archive
            .replace_page(path, text.into_bytes(), &ids)
            .map_err(|e| e.to_string())?;
        Ok(true)
    }
    /// An editor on `page`'s block `ordinal`, or on its pre-block when None,
    /// sharing the page's undo history with every other editor on the page.
    fn editor(
        &self,
        page: &str,
        ordinal: Option<usize>,
        database: &str,
        peer: &str,
        structural: bool,
    ) -> Result<Box<Editor>, String> {
        let root = self.root()?;
        let source = self.archive.source(page).map_err(|e| e.to_string())?;
        let peer = if peer.is_empty() {
            None
        } else {
            Some(peer.parse().map_err(|_| "Invalid collaboration peer")?)
        };
        let database = Path::new(database);
        let mut core = match ordinal {
            Some(ordinal) if structural => leyline::file_editor::FileEditor::open_structural(
                root,
                database,
                page,
                ordinal,
                &source,
                peer,
                &mut self.structural_cache.borrow_mut(),
            ),
            Some(ordinal) => leyline::file_editor::FileEditor::open(root, database, page, ordinal, &source, peer),
            None => leyline::file_editor::FileEditor::open_pre_block(root, database, page, &source, peer),
        }
        .map_err(|e| e.to_string())?;
        let key = format!("{page}:{}", core.front.object().map_err(|e| e.to_string())?);
        core.history = self.histories.borrow_mut().entry(key).or_default().clone();
        core.history_boundary();
        Ok(Box::new(Editor {
            core,
            root: root.to_path_buf(),
        }))
    }
    fn begin_editor(&self, id: &str, database: &str, peer: &str) -> Result<Box<Editor>, String> {
        self.block_editor(id, database, peer, false)
    }
    fn block_editor(
        &self,
        id: &str,
        database: &str,
        peer: &str,
        structural: bool,
    ) -> Result<Box<Editor>, String> {
        let block = self.archive.block(id).map_err(|e| e.to_string())?;
        let ordinal = block.ordinal.try_into().map_err(|_| "Invalid block position")?;
        self.editor(&block.page, Some(ordinal), database, peer, structural)
    }
    fn begin_pre_block_editor(&self, path: &str, database: &str, peer: &str) -> Result<Box<Editor>, String> {
        self.editor(path, None, database, peer, false)
    }
    fn graph_edges(&self) -> Result<Vec<ffi::GraphEdge>, String> {
        Ok(self
            .archive
            .graph_edges()
            .map_err(|e| e.to_string())?
            .into_iter()
            .map(|edge| ffi::GraphEdge {
                source_page: edge.source_page,
                target_page: edge.target_page,
                source_blocks: edge.source_blocks,
            })
            .collect())
    }
    fn pages(&self) -> Vec<ffi::PageInfo> {
        self.archive
            .pages()
            .unwrap_or_default()
            .into_iter()
            .filter(|page| !untouched_contents(page, &self.archive))
            .map(page_info)
            .collect()
    }
    fn page(&self, path: &str) -> Result<ffi::PageInfo, String> {
        self.archive
            .page(path)
            .map(page_info)
            .map_err(|e| e.to_string())
    }
    fn pre_block(&self, path: &str) -> Result<String, String> {
        self.archive
            .pre_block(path)
            .map(Option::unwrap_or_default)
            .map_err(|e| e.to_string())
    }
    fn page_recovery_snapshots(&self, page: &str, database: &str) -> Result<Vec<i64>, String> {
        // An archive-only session has no source directory and so no durability
        // drafts; report none rather than error, as retry_drafts does.
        let Some(root) = self.source.as_ref() else {
            return Ok(Vec::new());
        };
        leyline::files::recovery_snapshots(root, Path::new(database), page).map_err(|e| e.to_string())
    }
    fn recover_snapshot(&self, page: &str, id: i64, database: &str) -> Result<String, String> {
        let root = self.root()?;
        leyline::files::recover_snapshot(root, Path::new(database), page, id)
            .map_err(|e| e.to_string())
    }
    fn blocks(&self, path: &str) -> Vec<ffi::BlockInfo> {
        blocks_of(self.archive.page_blocks(path))
    }
    fn block(&self, id: &str) -> Result<ffi::BlockInfo, String> {
        self.archive
            .block(id)
            .map(block_info)
            .map_err(|e| e.to_string())
    }
    fn resolve_page(&self, name: &str) -> Result<String, String> {
        self.archive
            .find_page(name)
            .map(|p| p.map_or_else(String::new, |p| p.path))
            .map_err(|e| e.to_string())
    }
    fn backlinks(&self, title: &str) -> Vec<ffi::BlockInfo> {
        blocks_of(self.archive.backlinks("page", title))
    }
    fn page_aliases(&self, path: &str) -> Result<Vec<String>, String> {
        self.archive.page_aliases(path).map_err(|e| e.to_string())
    }
    fn page_names(&self) -> Vec<ffi::PageNameInfo> {
        self.archive
            .page_names()
            .unwrap_or_default()
            .into_iter()
            .map(|n| ffi::PageNameInfo { name: n.name, path: n.path, alias: n.alias })
            .collect()
    }
    fn add_alias(&mut self, page: &str, name: &str, database: &str) -> Result<(), String> {
        let root = self.root()?.to_path_buf();
        leyline::page_ops::add_alias(&mut self.archive, &root, Path::new(database), page, name)
            .map_err(|e| e.to_string())
    }
    fn remove_alias(&mut self, page: &str, name: &str, database: &str) -> Result<(), String> {
        let root = self.root()?.to_path_buf();
        leyline::page_ops::remove_alias(&mut self.archive, &root, Path::new(database), page, name)
            .map_err(|e| e.to_string())
    }
    fn backlinks_page(&self, title: &str, offset: u32) -> ffi::BacklinkPage {
        match self
            .archive
            .backlinks_page("page", title, i64::from(offset))
        {
            Ok(page) => ffi::BacklinkPage {
                blocks: page.blocks.into_iter().map(block_info).collect(),
                has_more: page.has_more,
            },
            Err(_) => ffi::BacklinkPage {
                blocks: Vec::new(),
                has_more: false,
            },
        }
    }
    fn unlinked_references(&self, title: &str, fold_accents: bool) -> Vec<ffi::BlockInfo> {
        blocks_of(self.archive.unlinked_references(title, fold_accents))
    }
    fn block_refs(&self, id: &str) -> Vec<ffi::BlockInfo> {
        blocks_of(self.archive.backlinks("block", id))
    }
    fn page_links(&self, path: &str) -> Result<Vec<ffi::GraphLink>, String> {
        Ok(self
            .archive
            .page_links(path)
            .map_err(|e| e.to_string())?
            .into_iter()
            .map(|link| ffi::GraphLink {
                source_page: link.source_page,
                target_page: link.target_page,
                source_block: link.source_block,
                text: link.text,
                kind: link.kind,
            })
            .collect())
    }
    /// Plain text search: the user's words as one FTS5 phrase, so punctuation
    /// in a name never becomes query syntax.
    fn search(&self, text: &str) -> Vec<ffi::BlockInfo> {
        let query = fts_query(text);
        if query.is_empty() {
            return Vec::new();
        }
        blocks_of(self.archive.search(&query))
    }
    fn summary(&self) -> ffi::Summary {
        let v = self.archive.summary().unwrap_or_default();
        ffi::Summary {
            pages: v.get("files").and_then(|x| x.as_i64()).unwrap_or(0),
            blocks: v.get("blocks").and_then(|x| x.as_i64()).unwrap_or(0),
            graph_id: v
                .get("graph_id")
                .and_then(|x| x.as_str())
                .unwrap_or("")
                .to_owned(),
        }
    }
}

impl Editor {
    fn editor_text(&self) -> Result<String, String> {
        self.core.text().map_err(|e| e.to_string())
    }
    fn editor_id(&self) -> Result<String, String> {
        self.core.id().map_err(|e| e.to_string())
    }
    fn editor_splice(&mut self, at: u32, removed: u32, text: &str) -> Result<(), String> {
        self.core
            .splice(at as usize, removed as usize, text)
            .map_err(|e| e.to_string())
    }
    fn editor_save(&mut self) {
        self.core.save();
    }
    fn editor_flush(&mut self) -> Result<ffi::SaveOutcome, String> {
        let projected = self.core.flush().map_err(|e| e.to_string())?;
        Ok(ffi::SaveOutcome {
            projected,
            status: self.core.status.clone(),
        })
    }
    fn editor_poll(&mut self, caret: u32, selection: u32) -> Result<ffi::EditorUpdate, String> {
        self.core
            .poll_selection(caret as usize, selection as usize)
            .map(|u| ffi::EditorUpdate {
                changed: u.changed,
                text: u.text,
                status: u.status,
                source_changed: u.source_changed,
                caret: u.caret as u32,
                selection: u.selection as u32,
            })
            .map_err(|e| e.to_string())
    }
    fn editor_add_block(&mut self) -> Result<(), String> {
        self.core.add_block().map_err(|e| e.to_string())
    }
    fn editor_split(
        &mut self,
        caret: u32,
        selection: u32,
        outdent_empty: bool,
        folded: bool,
    ) -> Result<(), String> {
        self.core
            .split_block_with_options(caret as usize, selection as usize, outdent_empty, folded)
            .map_err(|e| e.to_string())
    }
    fn editor_remove_empty(&mut self, backwards: bool, target: &str) -> Result<u32, String> {
        self.core
            .remove_empty(backwards, target)
            .map(|at| at.map_or(u32::MAX, |at| at as u32))
            .map_err(|e| e.to_string())
    }
    fn editor_join(&mut self, other: &str, backwards: bool) -> Result<u32, String> {
        self.core
            .join(other, backwards)
            .map(|at| at.map_or(u32::MAX, |at| at as u32))
            .map_err(|e| e.to_string())
    }
    fn editor_pull(&mut self, other: &str, backwards: bool, join: bool) -> Result<u32, String> {
        self.core
            .pull(other, backwards, join)
            .map(|at| at.map_or(u32::MAX, |at| at as u32))
            .map_err(|e| e.to_string())
    }
    fn editor_set_attributes_visible(&mut self, visible: bool) {
        self.core.set_attributes_visible(visible);
    }
    fn editor_indent(
        &mut self,
        outdent: bool,
        adopt_siblings: bool,
        caret: u32,
    ) -> Result<bool, String> {
        self.core
            .indent_block(outdent, caret as usize, outdent_mode(adopt_siblings))
            .map_err(|e| e.to_string())
    }
    fn editor_undo(&mut self, redo: bool) -> Result<u32, String> {
        self.core
            .undo(redo)
            .map(|at| at.map_or(u32::MAX, |at| at as u32))
            .map_err(|e| e.to_string())
    }
    fn editor_boundary(&self) {
        self.core.history_boundary();
    }
    fn editor_pause(&self, paused: bool) {
        self.core.pause(paused);
    }
    fn editor_set_grouping(&mut self, mode: &str) {
        self.core.set_undo_grouping(mode);
    }
    /// The archive takes the editor's saved page. Returns the renames of the
    /// blocks the archive was showing: causal identities adopted on opening,
    /// and the moves of the last structural edit.
    fn editor_refresh(&mut self, graph: &mut Graph) -> Result<Vec<ffi::IdentityChange>, String> {
        if graph.source.as_ref() != Some(&self.root) {
            return Err("Editor belongs to a different source graph".into());
        }
        let page = self.core.front.page.clone();
        let before = graph.archive.page_blocks(&page).map_err(|e| e.to_string())?;
        let (text, ids) = self.core.acknowledged_page().map_err(|e| e.to_string())?;
        let survivors = self.core.take_survivors();
        graph
            .archive
            .replace_page(&page, text.into_bytes(), &ids)
            .map_err(|e| e.to_string())?;
        Ok(identity_changes(&before, &ids, &survivors))
    }
}

fn engine_version() -> String {
    env!("LEYLINE_ENGINE_VERSION").to_owned()
}

fn bridge_version() -> String {
    env!("CARGO_PKG_VERSION").to_owned()
}

fn markup(text: &str) -> ffi::Markup {
    let m = inline::parse(text);
    // Char offset -> UTF-16 offset, for QString positions on the shell side.
    let mut utf16 = Vec::with_capacity(text.len() + 1);
    utf16.push(0u32);
    for c in text.chars() {
        utf16.push(utf16.last().unwrap() + c.len_utf16() as u32);
    }
    let at = |chars: usize| utf16[chars.min(utf16.len() - 1)];
    ffi::Markup {
        body_end: at(m.body_end),
        heading: m.heading,
        task: m.task,
        collapsed: m.collapsed,
        properties: m
            .properties
            .into_iter()
            .map(|(key, value)| ffi::Property { key, value })
            .collect(),
        spans: m
            .spans
            .into_iter()
            .map(|s| ffi::Span {
                kind: match s.kind {
                    inline::Kind::Text => ffi::SpanKind::Text,
                    inline::Kind::PageRef => ffi::SpanKind::PageRef,
                    inline::Kind::Tag => ffi::SpanKind::Tag,
                    inline::Kind::BlockRef => ffi::SpanKind::BlockRef,
                    inline::Kind::Link => ffi::SpanKind::Link,
                    inline::Kind::Image => ffi::SpanKind::Image,
                    inline::Kind::Code => ffi::SpanKind::Code,
                    inline::Kind::CodeBlock => ffi::SpanKind::CodeBlock,
                    inline::Kind::Break => ffi::SpanKind::Break,
                    inline::Kind::Math => ffi::SpanKind::Math,
                    inline::Kind::MathBlock => ffi::SpanKind::MathBlock,
                },
                text: s.text,
                target: s.target,
                style: s.style,
                start: at(s.start),
                inner: at(s.inner),
                end: at(s.end),
            })
            .collect(),
    }
}

fn in_fence(text: &str, line: u32) -> bool {
    leyline::markdown::in_fence(text, line as usize)
}

fn page_name_problem(name: &str) -> String {
    leyline::page_ops::validate_name(name)
        .err()
        .map(|e| e.to_string())
        .unwrap_or_default()
}
fn plain(text: &str) -> String {
    inline::plain(text)
}

/// What the search palette types, as an FTS5 query: every word a prefix term
/// (`"Lyza"* "B"*`, so a half-typed name finds its page), or the phrase itself
/// when the whole input is quoted. Empty when there is nothing to match.
/// Picked in the lab 2026-10-21: the old whole-word phrase gave "Lyza B" no hits.
fn fts_query(text: &str) -> String {
    let text = text.trim();
    let quote = |s: &str| format!("\"{}\"", s.replace('"', "\"\""));
    if text.len() > 1 && text.starts_with('"') && text.ends_with('"') {
        return quote(&text[1..text.len() - 1]);
    }
    text.split_whitespace()
        .map(|t| format!("{}*", quote(t)))
        .collect::<Vec<_>>()
        .join(" ")
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::fs;
    #[test]
    fn palette_text_becomes_prefix_terms_or_a_quoted_phrase() {
        assert_eq!(fts_query("Lyza B"), "\"Lyza\"* \"B\"*");
        assert_eq!(fts_query("  Tiger's   Eye "), "\"Tiger's\"* \"Eye\"*");
        assert_eq!(fts_query("\"Lyza Bauer\""), "\"Lyza Bauer\"");
        assert_eq!(fts_query("say \"hi\""), "\"say\"* \"\"\"hi\"\"\"*");
        assert_eq!(fts_query("   "), "");
    }

    #[test]
    fn retrying_drafts_on_a_fresh_graph_finds_nothing() {
        let stamp = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap()
            .as_nanos();
        let root = std::env::temp_dir().join(format!(
            "leyline-bridge-fresh-{}-{stamp}",
            std::process::id()
        ));
        fs::create_dir_all(root.join("pages")).unwrap();
        let mut graph = open_graph(root.to_str().unwrap()).unwrap();
        let db = root.join("files.sqlite");
        fs::write(&db, b"").unwrap(); // the path exists, as after any earlier session
        assert!(
            graph
                .retry_drafts(db.to_str().unwrap(), "")
                .unwrap()
                .is_empty()
        );
        fs::remove_dir_all(&root).unwrap();
    }

    #[test]
    fn only_bare_bullets_means_no_character_was_typed() {
        // Logseq's template, the two-bullet file one real graph holds, and nested or
        // spaced bullets are all still nothing.
        for untouched in ["", "-", "-\n", "-\n-", "- \n\t- \n", "\r\n-\r\n"] {
            assert!(only_bare_bullets(untouched), "{untouched:?}");
        }
        for written in ["- x", "-\n- [[A]]", "tags:: a\n-", "x", "- -", "--", "-\n\t- id:: 1"] {
            assert!(!only_bare_bullets(written), "{written:?}");
        }
    }

    #[test]
    fn an_untouched_contents_file_is_not_listed_until_it_is_written_in() {
        let stamp = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap()
            .as_nanos();
        let root = std::env::temp_dir().join(format!(
            "leyline-bridge-contents-{}-{stamp}",
            std::process::id()
        ));
        fs::create_dir_all(root.join("pages")).unwrap();
        let titles = |root: &Path| -> Vec<String> {
            let graph = open_graph(root.to_str().unwrap()).unwrap();
            // Hidden from the list is not gone: a link to it still finds the file.
            assert_eq!(graph.resolve_page("contents").unwrap(), "pages/contents.md");
            graph.pages().into_iter().map(|p| p.title).collect()
        };
        fs::write(root.join("pages/contents.md"), "-").unwrap();
        fs::write(root.join("pages/Stub.md"), "-").unwrap(); // the rule is the name, not emptiness
        fs::write(root.join("pages/Written.md"), "- [[contents]]").unwrap();
        assert_eq!(titles(&root), ["Stub", "Written"]);
        fs::write(root.join("pages/contents.md"), "- [[Written]]").unwrap();
        assert_eq!(titles(&root), ["contents", "Stub", "Written"]);
        // Logseq's page names ignore case, so a capitalised file is the same page.
        fs::remove_file(root.join("pages/contents.md")).unwrap();
        fs::write(root.join("pages/Contents.md"), "-\n-").unwrap();
        let graph = open_graph(root.to_str().unwrap()).unwrap();
        let listed: Vec<String> = graph.pages().into_iter().map(|p| p.title).collect();
        assert_eq!(listed, ["Stub", "Written"]);
        fs::remove_dir_all(&root).unwrap();
    }

    #[test]
    fn span_offsets_cross_the_bridge_in_utf16_units() {
        // The shell addresses QString positions: the emoji is one char, two units.
        let m = markup("🙂 [[Página]] é");
        assert_eq!(
            (m.spans[1].start, m.spans[1].inner, m.spans[1].end),
            (3, 5, 13)
        );
        assert_eq!(m.body_end, 15);
    }
    #[test]
    fn source_fold_round_trips_and_refuses_stale_display_after_caching() {
        let root = std::env::temp_dir().join(format!(
            "leyline-fold-cache-{}-{:?}",
            std::process::id(),
            std::thread::current().id()
        ));
        let page = "pages/A.md";
        fs::create_dir_all(root.join("pages")).unwrap();
        let original = "- Parent🙂\r\n  - Child\r\n- Tail\r\n";
        let folded = "- Parent🙂\r\n  collapsed:: true\r\n  - Child\r\n- Tail\r\n";
        fs::write(root.join(page), original).unwrap();
        let db = root.join("files.sqlite");
        let database = db.to_str().unwrap();
        let mut graph = open_graph(root.to_str().unwrap()).unwrap();
        let id = graph.archive.page_blocks(page).unwrap()[0].id.clone();
        graph.set_collapsed(&id, true, database, "").unwrap();
        let ids: Vec<_> = graph
            .archive
            .page_blocks(page)
            .unwrap()
            .into_iter()
            .map(|block| block.id)
            .collect();
        assert_eq!(fs::read_to_string(root.join(page)).unwrap(), folded);
        assert!(graph.set_collapsed(&ids[0], false, database, "").unwrap().is_empty());
        assert_eq!(fs::read_to_string(root.join(page)).unwrap(), original);

        // A second store commits an edit while this graph still displays the old source.
        let foreign = "- Parent🙂\r\n  - Child\r\n- Elsewhere\r\n";
        fs::write(root.join(page), foreign).unwrap();
        let mut store = leyline::files::FileStore::open(&root, &db, None).unwrap();
        let projection = store.sync(page, None).unwrap();
        assert!(projection.saved);
        let error = graph.set_collapsed(&ids[0], true, database, "").err().unwrap();
        assert!(error.contains("Page changed since it was displayed"));
        assert_eq!(fs::read_to_string(root.join(page)).unwrap(), foreign);
        assert!(graph.reload_page(page, database).unwrap());
        assert!(graph.set_collapsed(&ids[0], true, database, "").unwrap().is_empty());
        let expected = "- Parent🙂\r\n  collapsed:: true\r\n  - Child\r\n- Elsewhere\r\n";
        assert_eq!(graph.archive.source(page).unwrap(), expected);
        assert_eq!(fs::read_to_string(root.join(page)).unwrap(), expected);

        // A refresh leaves the previous fold's cached causal state available.
        // The next fold must use the new SQLite state and keep the other edit.
        let newer = expected.replace("Elsewhere", "New tail");
        fs::write(root.join(page), &newer).unwrap();
        assert!(store.sync(page, None).unwrap().saved);
        assert!(graph.reload_page(page, database).unwrap());
        assert!(graph.set_collapsed(&ids[0], false, database, "").unwrap().is_empty());
        let expected = "- Parent🙂\r\n  - Child\r\n- New tail\r\n";
        assert_eq!(fs::read_to_string(root.join(page)).unwrap(), expected);
        assert_eq!(leyline::files::recover(&root, &db, page).unwrap(), expected);
        drop(store);
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    #[cfg(unix)] // makes a directory read-only with a Unix mode
    fn source_fold_refuses_a_retained_draft_before_assigning_block_identities() {
        use std::os::unix::fs::PermissionsExt;
        let root = std::env::temp_dir().join(format!(
            "leyline-fold-draft-{}",
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        fs::create_dir_all(root.join("pages")).unwrap();
        let source = "- Parent\n  - Child\n";
        fs::write(root.join("pages/A.md"), source).unwrap();
        let db = root.join("files.sqlite");
        let mut graph = open_graph(root.to_str().unwrap()).unwrap();
        let id = graph.archive.page_blocks("pages/A.md").unwrap()[0]
            .id
            .clone();
        let mut editor = graph.begin_editor(&id, db.to_str().unwrap(), "").unwrap();
        fs::set_permissions(root.join("pages"), fs::Permissions::from_mode(0o555)).unwrap();
        editor.core.splice(0, 0, "DRAFT ").unwrap();
        assert!(!editor.core.flush().unwrap());
        drop(editor);
        let before = leyline::files::recover(&root, &db, "pages/A.md").unwrap();
        let result = graph.set_collapsed(&id, true, db.to_str().unwrap(), "");
        let after = leyline::files::recover(&root, &db, "pages/A.md").unwrap();
        let actual = fs::read_to_string(root.join("pages/A.md")).unwrap();
        fs::set_permissions(root.join("pages"), fs::Permissions::from_mode(0o755)).unwrap();
        fs::remove_dir_all(root).unwrap();
        assert!(result.is_err());
        assert_eq!(
            after, before,
            "An undisplayed retained draft must not be edited by a source fold"
        );
        assert_eq!(actual, source);
    }
}
