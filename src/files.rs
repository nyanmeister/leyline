//! Durable per-page merge state, source reconciliation and atomic projection.
//! Each machine keeps its own SQLite database; only causal documents travel.
use crate::portable::{OwnerOnly, canonical, identity, sync_directory};
use crate::{
    Result,
    file_doc::{FileDoc, MAX_PAGE},
    invalid,
    markdown::SourcePage,
};
use rusqlite::{Connection, OptionalExtension, params};
use std::{
    collections::{BTreeMap, BTreeSet},
    fs::{self, File, OpenOptions},
    io::{Read, Write},
    path::{Component, Path, PathBuf},
    sync::{
        Arc,
        atomic::{AtomicBool, Ordering},
    },
    time::{Duration, Instant},
};

#[derive(Clone)]
pub struct Projection {
    pub state: Vec<u8>,
    pub saved: bool,
    pub error: String,
    /// A durable recovery notice even when the merged source was saved.
    /// Separate from errors so an unchanged network reply remains successful.
    pub warning: String,
    pub version: i64,
    /// Heads of `state`, so a replica holding these changes need not load the
    /// bytes to learn whether it has anything newer. Empty when unknown.
    pub heads: Vec<automerge::ChangeHash>,
}
/// One loaded causal page and the exact SQLite state it represents.
pub struct CachedPage {
    pub(crate) version: i64,
    pub(crate) state: Vec<u8>,
    pub(crate) doc: FileDoc,
}

type Stamp = (i64, u64, u64, u64, i64, i64, i64, i64);
// Tolerate ordinary short saves, but return before a two-second UI stall.
pub(crate) const LIBRARY_LOCK_WAIT: Duration = Duration::from_millis(1500);
pub struct FileStore {
    /// Only the explicitly opened dormant metadata editor preserves bare text.
    pub(crate) preserve_pre_block: bool,
    pub(crate) root: PathBuf,
    pub(crate) key: String,
    pub graph: String,
    pub(crate) db: Connection,
    pub(crate) lock: File,
    cache: BTreeMap<String, (Stamp, Projection)>,
    // One loaded page, checked against the stored causal bytes under the lock.
    // Retaining all visited pages would turn a speedup into unbounded memory use.
    pub(crate) loaded: Option<CachedPage>,
    pub(crate) reconciling: Arc<AtomicBool>,
}

// The progress flag covers reconciliation through its durable projection,
// including early errors. It never serves as a durability acknowledgement.
struct ReconcileProgress(Arc<AtomicBool>);
impl Drop for ReconcileProgress {
    fn drop(&mut self) {
        self.0.store(false, Ordering::Release);
    }
}

/// Keeps cooperating writers excluded while the GUI transfers the source to
/// the operating system's Trash. Closing the owned lock file releases it.
pub struct PageRemoval {
    store: FileStore,
    pub page: String,
    pub path: PathBuf,
}
impl PageRemoval {
    pub fn root(&self) -> &Path {
        &self.store.root
    }
    pub fn verify_removed(&self) -> Result<()> {
        match fs::symlink_metadata(&self.path) {
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(()),
            Err(e) => Err(e.into()),
            Ok(_) => Err(invalid("Page still exists at its original path")),
        }
    }
}

/// Read either marker without changing a graph's identity. The old filename is
/// historical compatibility for graphs shared with releases before 0.7.
pub(crate) fn existing_graph_id(root: &Path) -> Result<Option<String>> {
    let config = root.join("logseq");
    if config.exists() && fs::symlink_metadata(&config)?.file_type().is_symlink() {
        return Err(invalid("Graph config directory is a symlink"));
    }
    let mut identity = None;
    for name in ["leyline.id", "wireleaf.id"] {
        let path = config.join(name);
        match fs::symlink_metadata(&path) {
            Ok(metadata) if metadata.file_type().is_symlink() => {
                return Err(invalid("Graph identity is a symlink"));
            }
            Ok(_) => {}
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => continue,
            Err(e) => return Err(e.into()),
        }
        let id = fs::read_to_string(path)?.trim().to_owned();
        uuid::Uuid::parse_str(&id)?;
        if identity.as_ref().is_some_and(|previous| previous != &id) {
            return Err(invalid("Graph identity markers disagree"));
        }
        identity = Some(id);
    }
    Ok(identity)
}

pub fn graph_id(root: &Path, expected: Option<&str>) -> Result<String> {
    let config = root.join("logseq");
    if config.exists() && fs::symlink_metadata(&config)?.file_type().is_symlink() {
        return Err(invalid("Graph config directory is a symlink"));
    }
    fs::create_dir_all(&config)?;
    let path = config.join("leyline.id");
    if existing_graph_id(root)?.is_none() {
        let id = expected
            .map(str::to_owned)
            .unwrap_or_else(|| uuid::Uuid::new_v4().to_string());
        match OpenOptions::new().create_new(true).write(true).open(&path) {
            Ok(mut file) => {
                file.write_all(id.as_bytes())?;
                file.sync_all()?;
                sync_directory(&config)?;
            }
            Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => {}
            Err(e) => return Err(e.into()),
        }
    }
    let id = existing_graph_id(root)?.ok_or_else(|| invalid("Graph identity is missing"))?;
    if expected.is_some_and(|expected| expected != id) {
        return Err(invalid(
            "This directory belongs to a different Leyline graph",
        ));
    }
    Ok(id)
}

fn local_key(root: &Path, graph: &str) -> String {
    format!(
        "{}:{}{}",
        root.to_string_lossy().len(),
        root.to_string_lossy(),
        graph
    )
}
#[derive(serde::Serialize)]
pub struct DraftInfo {
    pub page: String,
    pub pending: bool,
    pub version: i64,
    pub backups: i64,
    /// Latest protected pre-merge draft. Listing all IDs is an explicit action;
    /// the shell polls this summary, so its cost must not grow with history.
    pub recovery_snapshot: Option<i64>,
}
fn inspect(root: &Path, database: &Path) -> Result<(Connection, String, String)> {
    let root = canonical(root)?;
    let graph = existing_graph_id(&root)?.ok_or_else(|| invalid("Graph identity is missing"))?;
    let db = Connection::open_with_flags(database, rusqlite::OpenFlags::SQLITE_OPEN_READ_ONLY)?;
    Ok((db, local_key(&root, &graph), graph))
}
pub fn recovery_summary(root: &Path, database: &Path) -> Result<Vec<DraftInfo>> {
    // A graph that was never edited has no identity marker yet, so it can have
    // no drafts either: nothing waiting, not an error (a new graph's window
    // showed "Graph identity is missing" in its footer, 2026-10-21).
    if existing_graph_id(&canonical(root)?)?.is_none() {
        return Ok(Vec::new());
    }
    let (db, key, _) = inspect(root, database)?;
    // Inspecting a pre-upgrade database remains read-only; FileStore::open
    // creates the new table when an actual writer is opened.
    let retained = if has_retained(&db)? {
        "(SELECT max(id) FROM file_retained r WHERE r.root=p.root AND r.page=p.page)"
    } else {
        "NULL"
    };
    let mut query = db.prepare(&format!("SELECT page,(pending IS NOT NULL OR state != baseline),version,(SELECT COUNT(*) FROM file_recovery r WHERE r.root=p.root AND r.page=p.page),{retained} FROM file_pages p WHERE root=?1 ORDER BY page"))?;
    Ok(query
        .query_map([key], |r| {
            Ok(DraftInfo {
                page: r.get(0)?,
                pending: r.get(1)?,
                version: r.get(2)?,
                backups: r.get(3)?,
                recovery_snapshot: r.get(4)?,
            })
        })?
        .collect::<std::result::Result<_, _>>()?)
}
fn has_retained(db: &Connection) -> rusqlite::Result<bool> {
    db.query_row(
        "SELECT EXISTS(SELECT 1 FROM sqlite_master WHERE type='table' AND name='file_retained')",
        [],
        |r| r.get(0),
    )
}
/// List protected pre-merge drafts for an explicit recovery view/export.
pub fn recovery_snapshots(root: &Path, database: &Path, page: &str) -> Result<Vec<i64>> {
    let (db, key, _) = inspect(root, database)?;
    if !has_retained(&db)? {
        return Ok(Vec::new());
    }
    let mut query =
        db.prepare("SELECT id FROM file_retained WHERE root=?1 AND page=?2 ORDER BY id")?;
    Ok(query
        .query_map(params![key, page], |r| r.get(0))?
        .collect::<std::result::Result<_, _>>()?)
}

pub fn recover(root: &Path, database: &Path, page: &str) -> Result<String> {
    let (db, key, graph) = inspect(root, database)?;
    let state: Vec<u8> = db.query_row(
        "SELECT state FROM file_pages WHERE root=?1 AND page=?2",
        params![key, page],
        |r| r.get(0),
    )?;
    FileDoc::load(&state, &graph, page)?.text()
}

/// Export a protected pre-merge draft without modifying the source or database.
/// Scope the ID to both graph and page; an ID alone is never authority.
pub fn recover_snapshot(root: &Path, database: &Path, page: &str, id: i64) -> Result<String> {
    let (db, key, _) = inspect(root, database)?;
    let bytes: Vec<u8> = db.query_row(
        "SELECT bytes FROM file_retained WHERE root=?1 AND page=?2 AND id=?3",
        params![key, page, id],
        |r| r.get(0),
    )?;
    Ok(String::from_utf8(bytes)?)
}

const RECOVERY_SETTINGS_SCHEMA: &str = "CREATE TABLE IF NOT EXISTS file_recovery_settings(id INTEGER PRIMARY KEY CHECK(id=1),keep_count INTEGER NOT NULL CHECK(keep_count BETWEEN 1 AND 10000));";

fn open_database(database: &Path) -> Result<Connection> {
    if let Some(parent) = database.parent() {
        fs::create_dir_all(parent)?;
    }
    match OpenOptions::new()
        .create_new(true)
        .write(true)
        .owner_only()
        .open(database)
    {
        Ok(file) => drop(file),
        Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => {}
        Err(e) => return Err(e.into()),
    }
    let db = Connection::open(database)?;
    db.busy_timeout(Duration::from_secs(3))?;
    db.execute_batch("PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL;
        CREATE TABLE IF NOT EXISTS file_pages(root TEXT NOT NULL,page TEXT NOT NULL,state BLOB NOT NULL,baseline BLOB NOT NULL,projected BLOB NOT NULL,pending BLOB,pending_state BLOB,version INTEGER NOT NULL DEFAULT 0,PRIMARY KEY(root,page));
        CREATE TABLE IF NOT EXISTS file_recovery(id INTEGER PRIMARY KEY,root TEXT NOT NULL,page TEXT NOT NULL,bytes BLOB NOT NULL,state BLOB NOT NULL,created TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP);
        CREATE TABLE IF NOT EXISTS file_events(id INTEGER PRIMARY KEY,root TEXT NOT NULL,page TEXT NOT NULL,kind TEXT NOT NULL,detail TEXT NOT NULL,bytes BLOB NOT NULL,previous BLOB NOT NULL,created TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP);")?;
    db.execute_batch(
        "CREATE TABLE IF NOT EXISTS file_retained(id INTEGER PRIMARY KEY,root TEXT NOT NULL,page TEXT NOT NULL,bytes BLOB NOT NULL);
        CREATE INDEX IF NOT EXISTS file_retained_page ON file_retained(root,page,id)",
    )?;
    db.execute_batch(RECOVERY_SETTINGS_SCHEMA)?;
    Ok(db)
}

/// Configure this local database's recovery snapshot count (1..=10000).
/// Existing workers read it at their next successful save; pending drafts stay intact.
pub fn set_recovery_limit(database: &Path, keep: u32) -> Result<()> {
    if !(1..=10000).contains(&keep) {
        return Err(invalid(
            "Keep between 1 and 10000 recovery snapshots per page",
        ));
    }
    let db = open_database(database)?;
    db.execute("INSERT INTO file_recovery_settings(id,keep_count) VALUES(1,?1) ON CONFLICT(id) DO UPDATE SET keep_count=excluded.keep_count",[keep])?;
    Ok(())
}
impl FileStore {
    pub(crate) fn lock_library(&self, wait: Duration) -> Result<()> {
        let deadline = Instant::now() + wait;
        loop {
            match self.lock.try_lock() {
                Ok(()) => return Ok(()),
                Err(std::fs::TryLockError::Error(error)) => return Err(error.into()),
                Err(std::fs::TryLockError::WouldBlock) => {}
            }
            let remaining = deadline.saturating_duration_since(Instant::now());
            if remaining.is_zero() {
                return Err(invalid(
                    "Another Leyline process is using the library; try again in a moment",
                ));
            }
            std::thread::sleep(remaining.min(Duration::from_millis(10)));
        }
    }
    pub fn prepare_removal(mut self, page: &str) -> Result<PageRemoval> {
        self.lock_library(LIBRARY_LOCK_WAIT)?;
        let projection = self.sync_locked(page, None)?;
        if !projection.saved {
            return Err(invalid(projection.error));
        }
        self.read(page)?;
        let path = self.path(page)?;
        Ok(PageRemoval {
            store: self,
            page: page.into(),
            path,
        })
    }
    pub fn rename_page(&mut self, page: &str, old: &str, new: &str) -> Result<Projection> {
        self.edit_header(page, |doc| crate::page_ops::rename(doc, old, new))
    }
    pub(crate) fn edit_header(
        &mut self,
        page: &str,
        edit: impl FnOnce(&mut FileDoc) -> Result<()>,
    ) -> Result<Projection> {
        self.path(page)?;
        self.lock_library(LIBRARY_LOCK_WAIT)?;
        let result = (|| {
            let initial = self.sync_locked(page, None)?;
            if !initial.saved {
                return Err(invalid(initial.error));
            }
            let mut doc = FileDoc::load(&initial.state, &self.graph, page)?;
            edit(&mut doc)?;
            self.sync_locked(page, Some(&mut doc))
        })();
        let unlock = self.lock.unlock();
        result.and_then(|value| {
            unlock?;
            Ok(value)
        })
    }
    pub fn baseline(&self, page: &str) -> Result<Vec<u8>> {
        Ok(self.db.query_row(
            "SELECT baseline FROM file_pages WHERE root=?1 AND page=?2",
            params![self.key, page],
            |r| r.get(0),
        )?)
    }
    pub fn has_page(&self, page: &str) -> Result<bool> {
        Ok(self.db.query_row(
            "SELECT EXISTS(SELECT 1 FROM file_pages WHERE root=?1 AND page=?2)",
            params![self.key, page],
            |r| r.get(0),
        )?)
    }
    /// A remote replica must share the original causal genesis. Never invent
    /// an independent genesis and then merge two unrelated text objects.
    pub fn adopt(&mut self, page: &str, state: &[u8]) -> Result<()> {
        self.path(page)?;
        self.lock_library(LIBRARY_LOCK_WAIT)?;
        let result = (|| -> Result<()> {
            if self.has_page(page)? {
                return Ok(());
            }
            let doc = FileDoc::load(state, &self.graph, page)?;
            let current = self.read(page)?;
            if doc.text()? != current {
                return Err(invalid(
                    "First sync needs a matching page copy; existing file was kept",
                ));
            }
            self.db.execute("INSERT INTO file_pages(root,page,state,baseline,projected,version) VALUES(?1,?2,?3,?3,?4,1)",params![self.key,page,state,current.as_bytes()])?;
            self.loaded = None;
            Ok(())
        })();
        let unlock = self.lock.unlock();
        result?;
        unlock?;
        Ok(())
    }
    pub fn open(root: &Path, database: &Path, expected: Option<&str>) -> Result<Self> {
        let root = canonical(root)?;
        let graph = graph_id(&root, expected)?;
        if let Some(parent) = database.parent() {
            fs::create_dir_all(parent)?;
        }
        let mut lock_path = database.as_os_str().to_owned();
        lock_path.push(".lock");
        let lock = OpenOptions::new()
            .create(true)
            .truncate(false)
            .read(true)
            .write(true)
            .owner_only()
            .open(lock_path)?;
        let db = open_database(database)?;
        Ok(Self {
            preserve_pre_block: false,
            key: local_key(&root, &graph),
            root,
            graph,
            db,
            lock,
            cache: BTreeMap::new(),
            loaded: None,
            reconciling: Arc::new(AtomicBool::new(false)),
        })
    }
    /// The page as the store has it after merging any outside change to the file:
    /// its text and the block identities a read projection needs. For a pane that
    /// follows external edits with no editor open (asked 2026-10-27).
    /// `saved` is false while a draft of the page is still waiting to be written:
    /// the state then holds that draft, not the file, and a view must not take it
    /// for an outside change.
    pub fn acknowledged_page(&mut self, page: &str) -> Result<(String, Vec<String>, bool)> {
        let projection = self.sync(page, None)?;
        let doc = FileDoc::load(&projection.state, &self.graph, page)?;
        Ok((doc.text()?, doc.block_identities()?, projection.saved))
    }
    pub fn read(&self, page: &str) -> Result<String> {
        let path = self.path(page)?;
        let meta = fs::symlink_metadata(&path)?;
        if !meta.is_file() || meta.file_type().is_symlink() || meta.len() > MAX_PAGE as u64 {
            return Err(invalid(
                "Source must be a regular Markdown file under 64 MiB",
            ));
        }
        let mut bytes = Vec::new();
        File::open(path)?
            .take(MAX_PAGE as u64 + 1)
            .read_to_end(&mut bytes)?;
        if bytes.len() > MAX_PAGE {
            return Err(invalid("Source grew beyond 64 MiB"));
        }
        Ok(String::from_utf8(bytes)?)
    }
    fn source_path(&self, page: &str) -> Result<PathBuf> {
        let parts: Vec<_> = Path::new(page).components().collect();
        if parts.len() != 2
            || !matches!(parts[0],Component::Normal(s) if s=="pages" || s=="journals")
            || !matches!(parts[1], Component::Normal(_))
            || !page.ends_with(".md")
        {
            return Err(invalid("Source path is outside pages/journals"));
        }
        Ok(self.root.join(page))
    }
    fn path(&self, page: &str) -> Result<PathBuf> {
        let path = self.source_path(page)?;
        let parent = path.parent().unwrap();
        if fs::symlink_metadata(parent)?.file_type().is_symlink() {
            return Err(invalid("Source directory is a symlink"));
        }
        Ok(path)
    }
    /// Explicit creation only. Publish complete bytes without replacing a racing
    /// writer's file; retained drafts of removed pages require an explicit restore.
    pub fn create_empty_page(&mut self, page: &str) -> Result<String> {
        let path = self.source_path(page)?;
        self.lock_library(LIBRARY_LOCK_WAIT)?;
        let result = (|| {
            let parent = path.parent().unwrap();
            match fs::create_dir(parent) {
                Ok(()) => sync_directory(&self.root)?,
                Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => {}
                Err(e) => return Err(e.into()),
            }
            self.path(page)?;
            match fs::symlink_metadata(&path) {
                Ok(_) => return self.read(page),
                Err(e) if e.kind() == std::io::ErrorKind::NotFound => {}
                Err(e) => return Err(e.into()),
            }
            if self.has_page(page)? {
                return Err(invalid(
                    "This removed page has a retained draft; restore it from Trash or recover it before recreating it",
                ));
            }
            let temporary = parent.join(format!(".leyline-create-{}", uuid::Uuid::new_v4()));
            let mut file = OpenOptions::new()
                .create_new(true)
                .write(true)
                .open(&temporary)?;
            let publish = (|| -> Result<()> {
                file.write_all(b"- \n")?;
                file.sync_all()?;
                match fs::hard_link(&temporary, &path) {
                    Ok(()) => sync_directory(parent)?,
                    Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => {}
                    Err(e) => return Err(e.into()),
                }
                Ok(())
            })();
            let cleanup = fs::remove_file(&temporary);
            publish?;
            cleanup?;
            crate::lifecycle::mark_created(self, page)?;
            self.read(page)
        })();
        let unlock = self.lock.unlock();
        let text = result?;
        unlock?;
        Ok(text)
    }
    pub fn sync(&mut self, page: &str, incoming: Option<&[u8]>) -> Result<Projection> {
        self.sync_observed(page, incoming, || {})
    }
    // The observer lets the regression suite schedule an external writer at the
    // projection/cache boundary, instead of depending on a timing lottery.
    fn sync_observed(
        &mut self,
        page: &str,
        incoming: Option<&[u8]>,
        observed: impl FnOnce(),
    ) -> Result<Projection> {
        let mut doc = incoming
            .map(|bytes| FileDoc::load(bytes, &self.graph, page))
            .transpose()?;
        self.sync_document_observed(page, doc.as_mut(), observed, LIBRARY_LOCK_WAIT)
    }
    pub(crate) fn fork_loaded(&mut self, page: &str, version: i64) -> Option<FileDoc> {
        self.loaded
            .as_mut()
            .filter(|loaded| loaded.version == version && loaded.doc.page == page)
            .map(|loaded| loaded.doc.fork())
    }
    pub(crate) fn sync_document(
        &mut self,
        page: &str,
        doc: Option<&mut FileDoc>,
    ) -> Result<Projection> {
        self.sync_document_observed(page, doc, || {}, LIBRARY_LOCK_WAIT)
    }
    // Stop must not start a second full lock wait after an in-flight sync's
    // deadline expires. Normal GUI close has already flushed its edits.
    pub(crate) fn try_sync_document(
        &mut self,
        page: &str,
        doc: Option<&mut FileDoc>,
    ) -> Result<Projection> {
        self.sync_document_observed(page, doc, || {}, Duration::ZERO)
    }
    fn sync_document_observed(
        &mut self,
        page: &str,
        incoming: Option<&mut FileDoc>,
        observed: impl FnOnce(),
        wait: Duration,
    ) -> Result<Projection> {
        self.path(page)?;
        self.lock_library(wait)?;
        let result = (|| {
            let before = self.stamp(page).ok();

            if incoming.is_none() {
                if let (Some((stamp, cached)), Some(now)) = (self.cache.get(page), before.as_ref())
                {
                    if stamp == now {
                        return Ok(cached.clone());
                    }
                }
            }
            // Incoming drafts may change SQLite even when projection fails or
            // the source stamp returns to an earlier value. Retire that cache.
            self.cache.remove(page);
            let mut value = self.sync_locked(page, incoming)?;
            if value.saved {
                let retained: Option<i64> = self.db.query_row(
                    "SELECT max(id) FROM file_retained WHERE root=?1 AND page=?2",
                    params![self.key, page],
                    |r| r.get(0),
                )?;
                if let Some(id) = retained {
                    value.warning = format!(
                        "Saved; outside change removed text. Recovery snapshot {id} retained; export with file-recover --snapshot {id}"
                    );
                }
            }
            observed();
            // A noncooperating writer may change the file after sync_locked
            // read/projected it. Never tag that older result with the new stamp.
            if value.saved
                && let (Some(before), Ok(stamp)) = (before, self.stamp(page))
                && before == stamp
            {
                if self.cache.len() >= 8 {
                    self.cache.clear();
                }
                self.cache.insert(page.into(), (stamp, value.clone()));
            }
            Ok(value)
        })();
        let unlock = self.lock.unlock();
        match result {
            Ok(value) => {
                unlock?;
                Ok(value)
            }
            Err(e) => Err(e),
        }
    }
    fn stamp(&self, page: &str) -> Result<Stamp> {
        let version = self.db.query_row("PRAGMA data_version", [], |r| r.get(0))?;
        let meta = fs::symlink_metadata(self.path(page)?)?;
        if !meta.is_file() {
            return Err(invalid("Source is not a regular file"));
        }
        let (dev, ino, mtime, mtime_nsec, ctime, ctime_nsec) = identity(&meta);
        Ok((
            version,
            dev,
            ino,
            meta.len(),
            mtime,
            mtime_nsec,
            ctime,
            ctime_nsec,
        ))
    }
    pub(crate) fn sync_locked(
        &mut self,
        page: &str,
        incoming: Option<&mut FileDoc>,
    ) -> Result<Projection> {
        let _progress = ReconcileProgress(self.reconciling.clone());
        type Saved = (
            Vec<u8>,
            Vec<u8>,
            Vec<u8>,
            Option<Vec<u8>>,
            Option<Vec<u8>>,
            i64,
        );
        let saved:Option<Saved>=self.db.query_row("SELECT state,baseline,projected,pending,pending_state,version FROM file_pages WHERE root=?1 AND page=?2",params![self.key,page],|r|Ok((r.get(0)?,r.get(1)?,r.get(2)?,r.get(3)?,r.get(4)?,r.get(5)?))).optional()?;
        let existed = saved.is_some();
        let (mut doc, mut state, mut baseline, mut projected, pending, pending_state, mut version) =
            if let Some((state, base, bytes, pending, pending_state, version)) = saved {
                (
                    match self.loaded.take() {
                        Some(loaded)
                            if loaded.doc.page == page
                                && loaded.doc.graph == self.graph
                                && loaded.state == state =>
                        {
                            loaded.doc
                        }
                        _ => FileDoc::load(&state, &self.graph, page)?,
                    },
                    state,
                    base,
                    bytes,
                    pending,
                    pending_state,
                    version,
                )
            } else {
                let current = self.read(page)?;
                let mut doc = FileDoc::new(&self.graph, page, &current)?;
                let state = doc.save();
                (doc, state.clone(), state, current.into_bytes(), None, None, 0)
            };
        let changed = if let Some(incoming) = incoming {
            doc.merge_doc(incoming)?
        } else {
            false
        };
        // The stored bytes already represent an unchanged document. Only a
        // new causal state needs serialization before reading/writing source.
        if changed {
            state = doc.save();
        }
        if changed || !existed {
            version += 1;
            self.db.execute("INSERT INTO file_pages(root,page,state,baseline,projected,pending,pending_state,version) VALUES(?1,?2,?3,?4,?5,?6,?7,?8) ON CONFLICT(root,page) DO UPDATE SET state=excluded.state,version=excluded.version",params![self.key,page,state,baseline,projected,pending,pending_state,version])?;
        }
        let current = match self.read(page) {
            Ok(text) => text,
            Err(e) => {
                return Ok(Projection {
                    state,
                    saved: false,
                    error: format!("Draft saved; source unavailable: {e}"),
                    version,
                    warning: String::new(),
                    heads: doc.doc.get_heads(),
                });
            }
        };
        if existed
            && !changed
            && pending.is_none()
            && state == baseline
            && current.as_bytes() == projected
        {
            let heads = doc.doc.get_heads();
            self.loaded = Some(CachedPage {
                version,
                state: state.clone(),
                doc,
            });
            return Ok(Projection {
                state,
                saved: true,
                error: String::new(),
                version,
                warning: String::new(),
                heads,
            });
        }
        let mut retained = None;
        let mut merged_external = false;
        if pending.as_deref() == Some(current.as_bytes()) {
            // The rename completed before a previous crash/SQLite failure.
            baseline = pending_state
                .clone()
                .ok_or_else(|| invalid("Missing pending causal state"))?;
            projected = current.as_bytes().to_vec();
        } else if current.as_bytes() != projected {
            self.reconciling.store(true, Ordering::Release);
            // Diagnostic (2026-10-21): a file changed under an open edit is the
            // leading suspect for "typing stopped showing and left garbage with
            // an indent"; keep what was found and what had been written, so
            // the next occurrence can be read back from the store.
            self.db.execute(
                "INSERT INTO file_events(root,page,kind,detail,bytes,previous) VALUES(?1,?2,'external',?3,?4,?5)",
                params![
                    self.key,
                    page,
                    format!("file {} bytes, last projected {} bytes", current.len(), projected.len()),
                    current.as_bytes(),
                    projected
                ],
            )?;
            let mut external = FileDoc::load(&baseline, &self.graph, page)?;
            if external.reconcile_external(&current)? {
                // A writer may have read an older file before our last save.
                // Its deletion and an intentional deletion are indistinguishable.
                // Keep the complete pre-merge draft (including in-flight edits),
                // rather than silently treating either as permission to lose it.
                retained = Some(doc.text()?);
            }
            baseline = external.save();
            merged_external = doc.merge_doc(&mut external)?;
            projected = current.as_bytes().to_vec();
        }
        let mut desired = doc.text()?;
        // Reading/reconciling a source never repairs it. Normalize only when
        // projecting a genuine pending edit, including edits from non-GUI callers.
        let repaired = desired != current
            && !self.preserve_pre_block
            && !doc.preserves_pre_block()?
            && doc.repair_first_block()?;
        if repaired {
            desired = doc.text()?;
        }
        if merged_external || repaired {
            state = doc.save();
        }
        let validation = self.validate(page, &desired, std::str::from_utf8(&projected)?);
        let prepared = pending.as_deref() == Some(desired.as_bytes())
            && pending_state.as_deref() == Some(state.as_slice())
            && projected == current.as_bytes();
        // Retry projection without committing the identical draft or adding the
        // same pre-write backup on every worker scan. Prepare the backup and
        // pending state together, so a crash cannot leave only one of them.
        if !prepared {
            version += 1;
            let tx = self.db.transaction()?;
            if let Some(text) = retained {
                tx.execute(
                    "INSERT INTO file_retained(root,page,bytes) VALUES(?1,?2,?3)",
                    params![self.key, page, text.as_bytes()],
                )?;
            }
            tx.execute("UPDATE file_pages SET state=?3,baseline=?4,projected=?5,pending=?6,pending_state=?3,version=?7 WHERE root=?1 AND page=?2",params![self.key,page,state,baseline,projected,desired.as_bytes(),version])?;
            // Validation may become successful later without a new A edit
            // (e.g. a duplicate UUID is removed from another page). Prepare its
            // source backup now as well, before any such retry can project it.
            if desired != current {
                tx.execute(
                    "INSERT INTO file_recovery(root,page,bytes,state) VALUES(?1,?2,?3,?4)",
                    params![self.key, page, current.as_bytes(), baseline],
                )?;
            }
            tx.commit()?;
        }
        if let Err(e) = validation {
            return Ok(Projection {
                state,
                saved: false,
                error: format!("Draft saved; Markdown needs correction: {e}"),
                version,
                warning: String::new(),
                heads: doc.doc.get_heads(),
            });
        }
        if desired != current {
            if let Err(e) = self.project(page, &current, &desired) {
                return Ok(Projection {
                    state,
                    saved: false,
                    error: format!("Draft saved; file not written: {e}"),
                    version,
                    warning: String::new(),
                    heads: doc.doc.get_heads(),
                });
            }
        }
        let tx = self.db.transaction()?;
        tx.execute("UPDATE file_pages SET baseline=?3,projected=?4,pending=NULL,pending_state=NULL WHERE root=?1 AND page=?2",params![self.key,page,state,desired.as_bytes()])?;
        // Read the local limit here so existing workers see changes on their next save.
        tx.execute("DELETE FROM file_recovery WHERE id IN (SELECT id FROM file_recovery WHERE root=?1 AND page=?2 ORDER BY id DESC LIMIT -1 OFFSET COALESCE((SELECT keep_count FROM file_recovery_settings WHERE id=1),200))",params![self.key,page])?;
        tx.commit()?;
        let heads = doc.doc.get_heads();
        self.loaded = Some(CachedPage {
            version,
            state: state.clone(),
            doc,
        });
        Ok(Projection {
            state,
            saved: true,
            error: String::new(),
            version,
            warning: String::new(),
            heads,
        })
    }
    fn validate(&self, page: &str, text: &str, previous: &str) -> Result<()> {
        let parsed = SourcePage::parse(text.as_bytes().to_vec())?;
        let mut ids = BTreeSet::new();
        for block in parsed.blocks {
            if let Some(id) = block.explicit_id {
                if !ids.insert(id) {
                    return Err(invalid("A block UUID occurs twice on this page"));
                }
            }
        }
        let previous_ids: BTreeSet<_> = SourcePage::parse(previous.as_bytes().to_vec())
            .map(|p| p.blocks.into_iter().filter_map(|b| b.explicit_id).collect())
            .unwrap_or_default();
        let added: BTreeSet<_> = ids.difference(&previous_ids).cloned().collect();
        if added.is_empty() {
            return Ok(());
        }
        for directory in ["pages", "journals"] {
            let dir = self.root.join(directory);
            if !dir.exists() {
                continue;
            }
            for entry in fs::read_dir(dir)? {
                let entry = entry?;
                let name = entry.file_name();
                let Some(name) = name.to_str() else {
                    continue;
                };
                if !name.ends_with(".md") {
                    continue;
                }
                let other = format!("{directory}/{name}");
                if other == page {
                    continue;
                }
                for block in SourcePage::parse(self.read(&other)?.into_bytes())?.blocks {
                    if block.explicit_id.is_some_and(|id| added.contains(&id)) {
                        return Err(invalid("A block UUID already belongs to another page"));
                    }
                }
            }
        }
        Ok(())
    }
    fn project(&self, page: &str, expected: &str, text: &str) -> Result<()> {
        let path = self.path(page)?;
        let tmp = path.with_file_name(format!(".leyline-{}.tmp", uuid::Uuid::new_v4()));
        let result = (|| -> Result<()> {
            let mut file = OpenOptions::new()
                .write(true)
                .create_new(true)
                .owner_only()
                .open(&tmp)?;
            file.set_permissions(fs::metadata(&path)?.permissions())?;
            file.write_all(text.as_bytes())?;
            file.sync_all()?;
            if self.read(page)? != expected {
                return Err(invalid(
                    "Source changed during save; retry will reconcile it",
                ));
            }
            fs::rename(&tmp, &path)?;
            sync_directory(path.parent().unwrap())?;
            Ok(())
        })();
        if tmp.exists() {
            let _ = fs::remove_file(tmp);
        }
        result
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn recovery_limit_changes_apply_to_open_writers_and_keep_newest_sources() {
        let root = std::env::temp_dir().join(format!("leyline-retention-{}", uuid::Uuid::new_v4()));
        fs::create_dir_all(root.join("pages")).unwrap();
        let db = root.join("local/files.sqlite");
        fs::write(root.join("pages/A.md"), "- zero\n").unwrap();
        let mut store = FileStore::open(&root, &db, None).unwrap();
        let first = store.sync("pages/A.md", None).unwrap();
        let mut doc = FileDoc::load(&first.state, &store.graph, "pages/A.md").unwrap();
        set_recovery_limit(&db, 3).unwrap();
        for word in ["one", "two", "three", "four"] {
            let len = doc.text().unwrap().chars().count();
            doc.splice(2, len - 3, word).unwrap();
            store.sync("pages/A.md", Some(&doc.save())).unwrap();
        }
        let count = || {
            store
                .db
                .query_row("SELECT COUNT(*) FROM file_recovery", [], |r| {
                    r.get::<_, u32>(0)
                })
                .unwrap()
        };
        assert_eq!(count(), 3);
        set_recovery_limit(&db, 1).unwrap();
        let len = doc.text().unwrap().chars().count();
        doc.splice(2, len - 3, "five").unwrap();
        store.sync("pages/A.md", Some(&doc.save())).unwrap();
        let rows = store
            .db
            .prepare("SELECT bytes FROM file_recovery ORDER BY id")
            .unwrap()
            .query_map([], |r| r.get::<_, Vec<u8>>(0))
            .unwrap()
            .collect::<std::result::Result<Vec<_>, _>>()
            .unwrap();
        assert_eq!(rows, vec![b"- four\n".to_vec()]);
        assert!(set_recovery_limit(&db, 0).is_err());
        assert!(set_recovery_limit(&db, 10001).is_err());
        drop(store);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn a_never_edited_graph_has_no_drafts_rather_than_no_identity() {
        let root = std::env::temp_dir().join(format!("leyline-fresh-{}", uuid::Uuid::new_v4()));
        fs::create_dir_all(root.join("pages")).unwrap();
        let db = root.join("files.sqlite");
        assert!(recovery_summary(&root, &db).unwrap().is_empty());
        assert!(
            !root.join("logseq/leyline.id").exists(),
            "a summary must not mint an identity"
        );
        // Other inspections still need the identity.
        assert!(recover(&root, &db, "pages/A.md").is_err());
        fs::remove_dir_all(&root).unwrap();
    }
    #[test]
    fn loaded_snapshot_checks_other_writers_version_and_retains_only_one_page() {
        let (root, db) = setup();
        let mut a = FileStore::open(&root, &db, None).unwrap();
        let first = a.sync("pages/A.md", None).unwrap();
        let mut local = a.fork_loaded("pages/A.md", first.version).unwrap();
        local.splice(2, 0, "LEFT ").unwrap();
        let mut b = FileStore::open(&root, &db, None).unwrap();
        let initial = b.sync("pages/A.md", None).unwrap();
        let mut foreign = b.fork_loaded("pages/A.md", initial.version).unwrap();
        foreign.splice(13, 0, " RIGHT").unwrap();
        b.sync_document("pages/A.md", Some(&mut foreign)).unwrap();
        let merged = a.sync_document("pages/A.md", Some(&mut local)).unwrap();
        assert_eq!(a.read("pages/A.md").unwrap(), "- LEFT north south RIGHT\n");
        assert!(merged.version > first.version);
        let mut unrelated = FileDoc::new(&a.graph, "pages/A.md", "- INDEPENDENT\n").unwrap();
        assert!(a.sync_document("pages/A.md", Some(&mut unrelated)).is_err());
        assert_eq!(a.read("pages/A.md").unwrap(), "- LEFT north south RIGHT\n");
        a.sync("pages/A.md", None).unwrap();
        fs::write(root.join("pages/B.md"), "- other\n").unwrap();
        let other = a.sync("pages/B.md", None).unwrap();
        assert!(a.fork_loaded("pages/A.md", merged.version).is_none());
        assert!(a.fork_loaded("pages/B.md", other.version).is_some());
        drop(a);
        drop(b);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn an_external_write_after_projection_cannot_cache_an_old_document_under_its_new_stamp() {
        let (root, db) = setup();
        let mut store = FileStore::open(&root, &db, None).unwrap();
        store.sync("pages/A.md", None).unwrap();
        fs::write(root.join("pages/A.md"), "- trigger north south\n").unwrap();
        let external = "- trigger north FOREIGN south\n";
        store
            .sync_observed("pages/A.md", None, || {
                fs::write(root.join("pages/A.md"), external).unwrap();
            })
            .unwrap();
        let next = store.sync("pages/A.md", None).unwrap();
        let doc = FileDoc::load(&next.state, &store.graph, "pages/A.md").unwrap();
        assert_eq!(doc.text().unwrap(), external);
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            external
        );
        drop(store);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn explicit_creation_is_complete_and_preserves_existing_sources_and_removed_drafts() {
        let (root, db) = setup();
        let page = "journals/2026_10_19.md";
        let mut store = FileStore::open(&root, &db, None).unwrap();
        assert_eq!(store.create_empty_page(page).unwrap(), "- \n");
        assert_eq!(fs::read(root.join(page)).unwrap(), b"- \n");
        fs::write(root.join(page), b"- Other instance's entry\r\n").unwrap();
        assert_eq!(
            store.create_empty_page(page).unwrap(),
            "- Other instance's entry\r\n"
        );
        store.sync(page, None).unwrap();
        fs::remove_file(root.join(page)).unwrap();
        assert!(
            store
                .create_empty_page(page)
                .unwrap_err()
                .to_string()
                .contains("retained draft")
        );
        assert!(!root.join(page).exists());
        assert_eq!(
            recover(&root, &db, page).unwrap(),
            "- Other instance's entry\r\n"
        );
        assert!(store.create_empty_page("../outside.md").is_err());
        assert!(store.create_empty_page("other/new.md").is_err());
        assert!(!root.join("other").exists());
        drop(store);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    #[cfg(unix)] // creates symlinks; Windows needs a privilege for that
    fn explicit_creation_rejects_symlink_directories_and_files() {
        let (root, db) = setup();
        let mut store = FileStore::open(&root, &db, None).unwrap();
        std::os::unix::fs::symlink(root.join("pages"), root.join("journals")).unwrap();
        assert!(store.create_empty_page("journals/New.md").is_err());
        assert!(!root.join("pages/New.md").exists());
        std::os::unix::fs::symlink(root.join("pages/A.md"), root.join("pages/Link.md")).unwrap();
        assert!(store.create_empty_page("pages/Link.md").is_err());
        assert_eq!(
            fs::read(root.join("pages/A.md")).unwrap(),
            b"- north south\n"
        );
        drop(store);
        fs::remove_dir_all(root).unwrap();
    }
    fn setup() -> (PathBuf, PathBuf) {
        let root = std::env::temp_dir().join(format!("leyline-files-{}", uuid::Uuid::new_v4()));
        fs::create_dir_all(root.join("pages")).unwrap();
        fs::write(root.join("pages/A.md"), b"- north south\n").unwrap();
        (root.clone(), root.join("state.sqlite"))
    }
    #[test]
    fn removal_holds_writer_lock_keeps_recovery_and_never_recreates_source() {
        let (root, db) = setup();
        let guard = FileStore::open(&root, &db, None)
            .unwrap()
            .prepare_removal("pages/A.md")
            .unwrap();
        let lock = File::open(root.join("state.sqlite.lock")).unwrap();
        assert!(lock.try_lock().is_err());
        assert!(guard.verify_removed().is_err());
        assert_eq!(guard.path, root.join("pages/A.md"));
        fs::rename(&guard.path, root.join("recoverable-trash.md")).unwrap();
        guard.verify_removed().unwrap();
        drop(guard);
        lock.try_lock().unwrap();
        lock.unlock().unwrap();
        assert_eq!(
            recover(&root, &db, "pages/A.md").unwrap(),
            "- north south\n"
        );
        let mut reopened = FileStore::open(&root, &db, None).unwrap();
        let result = reopened.sync("pages/A.md", None).unwrap();
        assert!(!result.saved);
        assert!(!root.join("pages/A.md").exists());
        let mut late = FileDoc::load(&result.state, &reopened.graph, "pages/A.md").unwrap();
        late.splice(2, 0, "late ").unwrap();
        assert!(
            !reopened
                .sync("pages/A.md", Some(&late.save()))
                .unwrap()
                .saved
        );
        assert_eq!(
            recover(&root, &db, "pages/A.md").unwrap(),
            "- late north south\n"
        );
        assert!(!root.join("pages/A.md").exists());
        drop(reopened);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn rename_reconciles_external_text_and_refuses_stale_page_name() {
        let (root, db) = setup();
        let mut store = FileStore::open(&root, &db, None).unwrap();
        let first = store.sync("pages/A.md", None).unwrap();
        let ids = FileDoc::load(&first.state, &store.graph, "pages/A.md")
            .unwrap()
            .block_identities()
            .unwrap();
        fs::write(root.join("pages/A.md"), "- external north south\n").unwrap();
        let saved = store.rename_page("pages/A.md", "A", "New").unwrap();
        assert!(saved.saved);
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            "title:: New\nalias:: [[A]]\n- external north south\n"
        );
        assert_eq!(
            FileDoc::load(&saved.state, &store.graph, "pages/A.md")
                .unwrap()
                .block_identities()
                .unwrap(),
            ids
        );
        assert!(store.rename_page("pages/A.md", "A", "Stale").is_err());
        assert!(!root.join("pages/New.md").exists());
        drop(store);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    #[cfg(unix)] // creates symlinks; Windows needs a privilege for that
    fn removal_rejects_symlinks_and_escaping_paths() {
        let (root, db) = setup();
        fs::write(root.join("outside.md"), "- keep\n").unwrap();
        std::os::unix::fs::symlink(root.join("outside.md"), root.join("pages/Link.md")).unwrap();
        for path in ["../outside.md", "pages/../outside.md", "pages/Link.md"] {
            assert!(
                FileStore::open(&root, &db, None)
                    .unwrap()
                    .prepare_removal(path)
                    .is_err()
            );
        }
        assert_eq!(
            fs::read_to_string(root.join("outside.md")).unwrap(),
            "- keep\n"
        );
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn two_stores_and_external_editor_keep_all_three_edits_after_restart() {
        let (root, db) = setup();
        let mut a = FileStore::open(&root, &db, None).unwrap();
        let mut b = FileStore::open(&root, &db, None).unwrap();
        let initial = a.sync("pages/A.md", None).unwrap().state;
        let mut left = FileDoc::load(&initial, &a.graph, "pages/A.md").unwrap();
        let mut right = FileDoc::load(&initial, &a.graph, "pages/A.md").unwrap();
        left.splice(2, 0, "LEFT ").unwrap();
        right.splice(13, 0, " RIGHT").unwrap();
        fs::write(root.join("pages/A.md"), b"- north SOUTH\n").unwrap();
        a.sync("pages/A.md", Some(&left.save())).unwrap();
        b.sync("pages/A.md", Some(&right.save())).unwrap();
        assert_eq!(a.read("pages/A.md").unwrap(), "- LEFT north SOUTH RIGHT\n");
        drop(a);
        drop(b);
        let mut reopened = FileStore::open(&root, &db, None).unwrap();
        let state = reopened.sync("pages/A.md", None).unwrap();
        assert!(state.saved);
        assert_eq!(
            FileDoc::load(&state.state, &reopened.graph, "pages/A.md")
                .unwrap()
                .text()
                .unwrap(),
            "- LEFT north SOUTH RIGHT\n"
        );
        drop(reopened);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn invalid_markdown_retains_draft_and_original_file() {
        let (root, db) = setup();
        let mut store = FileStore::open(&root, &db, None).unwrap();
        let mut doc = FileDoc::load(
            &store.sync("pages/A.md", None).unwrap().state,
            &store.graph,
            "pages/A.md",
        )
        .unwrap();
        doc.reconcile("- text\n  id:: invalid\n").unwrap();
        let result = store.sync("pages/A.md", Some(&doc.save())).unwrap();
        assert!(!result.saved);
        assert!(result.error.contains("Draft saved"));
        assert_eq!(store.read("pages/A.md").unwrap(), "- north south\n");
        doc.reconcile("- corrected\n").unwrap();
        assert!(store.sync("pages/A.md", Some(&doc.save())).unwrap().saved);
        drop(store);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn missing_source_retains_local_draft_and_paths_cannot_escape() {
        let (root, db) = setup();
        let mut store = FileStore::open(&root, &db, None).unwrap();
        let mut doc = FileDoc::load(
            &store.sync("pages/A.md", None).unwrap().state,
            &store.graph,
            "pages/A.md",
        )
        .unwrap();
        doc.splice(2, 0, "kept ").unwrap();
        fs::remove_file(root.join("pages/A.md")).unwrap();
        let saved = store.sync("pages/A.md", Some(&doc.save())).unwrap();
        assert!(!saved.saved);
        assert!(
            FileDoc::load(&saved.state, &store.graph, "pages/A.md")
                .unwrap()
                .text()
                .unwrap()
                .contains("kept")
        );
        assert!(store.sync("../A.md", None).is_err());
        #[cfg(unix)]
        {
            std::os::unix::fs::symlink(root.join("state.sqlite"), root.join("pages/Link.md"))
                .unwrap();
            assert!(store.sync("pages/Link.md", None).is_err());
        }
        drop(store);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn external_insert_is_imported_once_even_if_a_draft_cannot_be_projected() {
        let (root, db) = setup();
        let mut store = FileStore::open(&root, &db, None).unwrap();
        let mut doc = FileDoc::load(
            &store.sync("pages/A.md", None).unwrap().state,
            &store.graph,
            "pages/A.md",
        )
        .unwrap();
        doc.splice(13, 0, "\n  id:: invalid").unwrap();
        fs::write(root.join("pages/A.md"), b"- EXTERNAL north south\n").unwrap();
        assert!(!store.sync("pages/A.md", Some(&doc.save())).unwrap().saved);
        drop(store);
        let mut store = FileStore::open(&root, &db, None).unwrap();
        let result = store.sync("pages/A.md", None).unwrap();
        assert!(!result.saved);
        let text = FileDoc::load(&result.state, &store.graph, "pages/A.md")
            .unwrap()
            .text()
            .unwrap();
        assert_eq!(text.matches("EXTERNAL").count(), 1);
        assert!(text.contains("id:: invalid"));
        drop(store);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn rename_before_sqlite_ack_uses_the_older_pending_causal_baseline() {
        let (root, db) = setup();
        let mut store = FileStore::open(&root, &db, None).unwrap();
        let initial = store.sync("pages/A.md", None).unwrap().state;
        let mut left = FileDoc::load(&initial, &store.graph, "pages/A.md").unwrap();
        left.splice(2, 0, "LEFT ").unwrap();
        let pending = store.sync("pages/A.md", Some(&left.save())).unwrap().state;
        // Simulate a crash after rename, before its projection acknowledgement.
        store
            .db
            .execute(
                "UPDATE file_pages SET baseline=?1,projected=?2,pending=?3,pending_state=?4",
                params![
                    initial,
                    b"- north south\n".as_slice(),
                    b"- LEFT north south\n".as_slice(),
                    pending
                ],
            )
            .unwrap();
        let mut right = FileDoc::load(&initial, &store.graph, "pages/A.md").unwrap();
        right.splice(13, 0, "\n  id:: invalid").unwrap();
        assert!(!store.sync("pages/A.md", Some(&right.save())).unwrap().saved);
        fs::write(root.join("pages/A.md"), b"- LEFT NORTH south\n").unwrap();
        let result = store.sync("pages/A.md", None).unwrap();
        assert!(!result.saved);
        let text = FileDoc::load(&result.state, &store.graph, "pages/A.md")
            .unwrap()
            .text()
            .unwrap();
        assert!(text.contains("NORTH"));
        assert!(text.contains("id:: invalid"));
        drop(store);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn idle_probes_do_not_write_and_duplicate_ids_cannot_break_other_pages() {
        let (root, db) = setup();
        let mut store = FileStore::open(&root, &db, None).unwrap();
        let initial = store.sync("pages/A.md", None).unwrap().state;
        let changes = |s: &FileStore| {
            s.db.query_row("SELECT total_changes()", [], |r| r.get::<_, i64>(0))
                .unwrap()
        };
        let before = changes(&store);
        for _ in 0..20 {
            store.sync("pages/A.md", None).unwrap();
        }
        store.sync("pages/A.md", Some(&initial)).unwrap();
        assert_eq!(changes(&store), before);
        fs::write(
            root.join("pages/B.md"),
            b"- other\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n",
        )
        .unwrap();
        let mut doc = FileDoc::load(&initial, &store.graph, "pages/A.md").unwrap();
        doc.reconcile("- text\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n")
            .unwrap();
        assert!(!store.sync("pages/A.md", Some(&doc.save())).unwrap().saved);
        assert_eq!(store.read("pages/A.md").unwrap(), "- north south\n");
        drop(store);
        fs::remove_dir_all(root).unwrap();
    }
}
