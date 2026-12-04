//! Immutable source snapshot and read indexes, separate from live CRDT replicas.
use crate::{
    Result,
    inline::{self, Kind},
    invalid,
    markdown::{SourcePage, aliases},
};
use rusqlite::{Connection, OpenFlags, OptionalExtension, params};
use serde::Serialize;
use std::{
    collections::BTreeSet,
    fs,
    io::Read,
    path::{Component, Path},
};
use unicode_normalization::{UnicodeNormalization, char::is_combining_mark};

const MAX_FILE: u64 = 64 * 1024 * 1024;
const BACKLINK_PAGE_SIZE: usize = 200;
pub struct Archive(Connection, bool, bool); // name index, folded mention index

#[derive(Clone, Serialize)]
pub struct Page {
    pub path: String,
    pub title: String,
    pub journal: bool,
    pub whiteboard: bool,
    pub blocks: i64,
}
#[derive(Clone, Debug, PartialEq, Eq, Serialize)]
pub struct PageName {
    pub name: String,
    pub path: String,
    pub alias: bool,
}
#[derive(Clone, Serialize)]
pub struct IndexedBlock {
    pub id: String,
    pub page: String,
    pub ordinal: i64,
    pub depth: i64,
    pub parent: Option<String>,
    pub text: String,
}
#[derive(Clone, Serialize)]
pub struct BacklinkPage {
    pub blocks: Vec<IndexedBlock>,
    pub has_more: bool,
}
#[derive(Clone, Serialize)]
pub struct GraphLink {
    pub source_page: String,
    pub target_page: String,
    pub source_block: String,
    pub text: String,
    pub kind: String,
}
/// A directed page pair for overview rendering; source text is fetched only
/// when the user selects a page or edge.
#[derive(Clone, Debug, PartialEq, Eq, Serialize)]
pub struct GraphEdge {
    pub source_page: String,
    pub target_page: String,
    pub source_blocks: i64,
}
struct Input {
    path: String,
    title: String,
    journal: bool,
    whiteboard: bool,
    parsed: SourcePage,
}

/// Remove Unicode combining marks after decomposition so precomposed and
/// combining accents agree. The same fold feeds the mention index and check.
fn fold_mention(text: &str) -> String {
    text.nfd()
        .filter(|c| !is_combining_mark(*c))
        .flat_map(char::to_lowercase)
        .collect()
}

fn plain_mention(raw: &str, name: &str, fold_accents: bool) -> bool {
    let normalize = |text: &str| {
        if fold_accents {
            fold_mention(text)
        } else {
            text.nfc().flat_map(char::to_lowercase).collect()
        }
    };
    let needle = normalize(name);
    if needle.is_empty() {
        return false;
    }
    let mut visible = String::new();
    for span in inline::parse(raw).spans {
        match span.kind {
            Kind::Text => visible.push_str(&span.text),
            Kind::Break => visible.push(' '),
            _ => visible.push('\0'),
        }
    }
    let visible = normalize(&visible);
    let first_word = needle.chars().next().is_some_and(char::is_alphanumeric);
    let last_word = needle
        .chars()
        .next_back()
        .is_some_and(char::is_alphanumeric);
    visible.match_indices(&needle).any(|(at, _)| {
        let before = visible[..at].chars().next_back();
        let after = visible[at + needle.len()..].chars().next();
        (!first_word || !before.is_some_and(char::is_alphanumeric))
            && (!last_word || !after.is_some_and(char::is_alphanumeric))
    })
}
fn index_page(
    tx: &rusqlite::Transaction<'_>,
    input: Input,
    identities: Option<&[String]>,
) -> Result<()> {
    // The path also identifies boards in older-schema read-only archives.
    debug_assert_eq!(input.whiteboard, input.path.starts_with("whiteboards/"));
    tx.execute(
        "INSERT INTO source_files VALUES(?1,?2,?3,?4)",
        params![input.path, input.title, input.journal, input.parsed.bytes],
    )?;
    let mut names = vec![input.title.clone()];
    if let Some(value) = input.parsed.properties.get("alias") {
        names.extend(aliases(value));
    }
    for name in names {
        tx.execute(
            "INSERT OR IGNORE INTO page_names VALUES(?1,?2)",
            params![name.to_lowercase(), input.path],
        )?;
    }
    let mut insert_block = tx.prepare_cached("INSERT INTO blocks VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10)")?;
    let mut insert_search = tx.prepare_cached("INSERT INTO block_search VALUES(?1,?2)")?;
    let mut insert_mention = tx.prepare_cached("INSERT INTO block_mention_search VALUES(?1,?2)")?;
    let mut insert_ref = tx.prepare_cached("INSERT INTO refs VALUES(?1,?2,?3)")?;
    let mut ancestors: Vec<(usize, String)> = Vec::new();
    for (ordinal, block) in input.parsed.blocks.into_iter().enumerate() {
        let id = block
            .explicit_id
            .clone()
            .or_else(|| identities.and_then(|ids| ids.get(ordinal)).cloned())
            .unwrap_or_else(|| uuid::Uuid::new_v4().to_string());
        while ancestors
            .last()
            .is_some_and(|(depth, _)| *depth >= block.depth)
        {
            ancestors.pop();
        }
        let parent = ancestors.last().map(|(_, id)| id.clone());
        insert_block.execute(params![
            id,
            input.path,
            i64::try_from(ordinal)?,
            i64::try_from(block.depth)?,
            parent,
            block.text,
            i64::try_from(block.start)?,
            i64::try_from(block.end)?,
            serde_json::to_string(&block.properties)?,
            block.explicit_id.is_some()
        ])?;
        insert_search.execute(params![id, block.text])?;
        insert_mention.execute(params![id, fold_mention(&block.text)])?;
        for reference in block.references {
            insert_ref.execute(params![id, reference.kind, reference.target])?;
        }
        ancestors.push((block.depth, id));
    }
    Ok(())
}

fn valid_path(path: &str) -> Result<()> {
    let parts: Vec<_> = Path::new(path).components().collect();
    if parts.len() != 2
        || !matches!(parts[0], Component::Normal(s) if s == "pages" || s == "journals")
        || !matches!(parts[1], Component::Normal(_))
    {
        return Err(invalid("Archive source path is outside pages/journals"));
    }
    Ok(())
}
fn read_inputs(root: &Path) -> Result<Vec<Input>> {
    let mut inputs = Vec::new();
    let mut graph_directory = false;
    for directory in ["pages", "journals", "whiteboards"] {
        let path = root.join(directory);
        if !path.exists() {
            continue;
        }
        if fs::symlink_metadata(&path)?.file_type().is_symlink() {
            return Err(invalid("Graph directory symlinks need review"));
        }
        graph_directory = true;
        let mut files: Vec<_> = fs::read_dir(path)?.collect::<std::io::Result<Vec<_>>>()?;
        files.sort_by_key(|e| e.file_name());
        for entry in files {
            let name = entry
                .file_name()
                .into_string()
                .map_err(|_| invalid("Non-UTF8 graph filename"))?;
            let whiteboard = directory == "whiteboards";
            if !name.ends_with(if whiteboard { ".edn" } else { ".md" }) {
                continue;
            }
            let meta = entry.path().symlink_metadata()?;
            if !meta.is_file() || meta.file_type().is_symlink() {
                return Err(invalid(format!("Not a regular graph source file: {name}")));
            }
            if meta.len() > MAX_FILE {
                return Err(invalid(format!(
                    "File exceeds 64 MiB staging limit: {name}"
                )));
            }
            let mut bytes = Vec::new();
            fs::File::open(entry.path())?
                .take(MAX_FILE + 1)
                .read_to_end(&mut bytes)?;
            if bytes.len() as u64 > MAX_FILE {
                return Err(invalid("Source grew beyond staging limit"));
            }
            let (parsed, title) = if whiteboard {
                let Ok(board) = crate::whiteboard::synthesize(&bytes) else {
                    continue;
                };
                if uuid::Uuid::parse_str(&board.name).is_ok() {
                    continue;
                }
                let title = if board.name.is_empty() {
                    name.trim_end_matches(".edn").to_owned()
                } else {
                    board.name
                };
                let Ok(parsed) = SourcePage::parse(board.markdown.into_bytes()) else {
                    continue;
                };
                (parsed, title)
            } else {
                let parsed = SourcePage::parse(bytes)
                    .map_err(|e| invalid(format!("{directory}/{name}: {e}")))?;
                if parsed.covered_bytes() != parsed.bytes {
                    return Err(invalid("Source coverage differs from input"));
                }
                let title = parsed
                    .properties
                    .get("title")
                    .cloned()
                    .unwrap_or_else(|| name.trim_end_matches(".md").replace("___", "/"));
                (parsed, title)
            };
            inputs.push(Input {
                path: format!("{directory}/{name}"),
                title,
                journal: directory == "journals",
                whiteboard,
                parsed,
            });
        }
    }
    if !graph_directory {
        return Err(invalid("No pages, journals or whiteboards directory found"));
    }
    let mut explicit = BTreeSet::new();
    for input in &inputs {
        for block in &input.parsed.blocks {
            if let Some(id) = &block.explicit_id
                && !explicit.insert(id.clone())
            {
                return Err(invalid(format!(
                    "Duplicate block UUID {id} in {}; import needs review",
                    input.path
                )));
            }
        }
    }
    Ok(inputs)
}
impl Archive {
    /// Refresh one read projection after an acknowledged source edit. The
    /// authoring layer supplies stable CRDT-character identities for UUID-less
    /// blocks; untouched pages and their identities remain unchanged.
    pub fn replace_page(
        &mut self,
        path: &str,
        bytes: Vec<u8>,
        identities: &[String],
    ) -> Result<()> {
        valid_path(path)?;
        let parsed = SourcePage::parse(bytes)?;
        if identities.len() != parsed.blocks.len() {
            return Err(invalid("Source block identity count does not match"));
        }
        let title = parsed.properties.get("title").cloned().unwrap_or_else(|| {
            Path::new(path)
                .file_stem()
                .unwrap()
                .to_string_lossy()
                .replace("___", "/")
        });
        let tx = self.0.transaction()?;
        tx.execute(
            "DELETE FROM refs WHERE source IN (SELECT id FROM blocks WHERE page=?1)",
            [path],
        )?;
        tx.execute(
            "DELETE FROM block_search WHERE id IN (SELECT id FROM blocks WHERE page=?1)",
            [path],
        )?;
        tx.execute(
            "DELETE FROM block_mention_search WHERE id IN (SELECT id FROM blocks WHERE page=?1)",
            [path],
        )?;
        tx.execute("DELETE FROM blocks WHERE page=?1", [path])?;
        tx.execute("DELETE FROM page_names WHERE page=?1", [path])?;
        tx.execute("DELETE FROM source_files WHERE path=?1", [path])?;
        index_page(
            &tx,
            Input {
                path: path.into(),
                title,
                journal: path.starts_with("journals/"),
                whiteboard: false,
                parsed,
            },
            Some(identities),
        )?;
        tx.commit()?;
        Ok(())
    }
    pub fn import(root: &Path, path: &Path) -> Result<Self> {
        let inputs = read_inputs(root)?;
        // Never replace a pre-existing database, particularly a live replica.
        if let Some(parent) = path.parent() {
            fs::create_dir_all(parent)?;
        }
        let reservation = fs::OpenOptions::new()
            .write(true)
            .create_new(true)
            .open(path)?;
        let archive = Self::index(Connection::open(path)?, inputs)?;
        drop(reservation);
        Ok(archive)
    }
    /// Read a Logseq directory into an ephemeral index. Source files are never
    /// opened for writing, and no archive is created in the graph directory.
    pub fn from_directory(root: &Path) -> Result<Self> {
        Self::index(Connection::open_in_memory()?, read_inputs(root)?)
    }
    fn index(mut conn: Connection, inputs: Vec<Input>) -> Result<Self> {
        conn.execute_batch("PRAGMA foreign_keys=ON; PRAGMA synchronous=FULL;
            CREATE TABLE graph_metadata(key TEXT PRIMARY KEY, value TEXT NOT NULL);
            CREATE TABLE source_files(path TEXT PRIMARY KEY, title TEXT NOT NULL, journal INTEGER NOT NULL, bytes BLOB NOT NULL);
            CREATE TABLE page_names(name TEXT NOT NULL, page TEXT NOT NULL REFERENCES source_files(path), PRIMARY KEY(name,page));
            CREATE INDEX page_names_by_page ON page_names(page);
            CREATE TABLE blocks(id TEXT PRIMARY KEY, page TEXT NOT NULL REFERENCES source_files(path), ordinal INTEGER NOT NULL, depth INTEGER NOT NULL, parent TEXT, text TEXT NOT NULL, start INTEGER NOT NULL, end INTEGER NOT NULL, properties TEXT NOT NULL, explicit_id INTEGER NOT NULL, UNIQUE(page, ordinal));
            CREATE INDEX block_pages ON blocks(page, ordinal);
            CREATE TABLE refs(source TEXT NOT NULL REFERENCES blocks(id), kind TEXT NOT NULL, target TEXT NOT NULL, PRIMARY KEY(source,kind,target));
            CREATE INDEX backlink_targets ON refs(kind,target);
            CREATE VIRTUAL TABLE block_search USING fts5(id UNINDEXED, text);
            CREATE VIRTUAL TABLE block_mention_search USING fts5(id UNINDEXED, text);")?;
        let tx = conn.transaction()?;
        tx.execute(
            "INSERT INTO graph_metadata VALUES('format','wireleaf-source-archive-v1')",
            [],
        )?;
        tx.execute(
            "INSERT INTO graph_metadata VALUES('graph_id',?1)",
            [uuid::Uuid::new_v4().to_string()],
        )?;
        for input in inputs {
            index_page(&tx, input, None)?;
        }
        tx.commit()?;
        Ok(Self(conn, true, true))
    }
    pub fn open(path: &Path) -> Result<Self> {
        let conn = Connection::open_with_flags(path, OpenFlags::SQLITE_OPEN_READ_ONLY)?;
        let format: String = conn.query_row(
            "SELECT value FROM graph_metadata WHERE key='format'",
            [],
            |r| r.get(0),
        )?;
        if format != "wireleaf-source-archive-v1" {
            return Err(invalid("Unsupported source archive format"));
        }
        let has_page_names: bool = conn.query_row(
            "SELECT EXISTS(SELECT 1 FROM sqlite_master WHERE type='table' AND name='page_names')",
            [],
            |r| r.get(0),
        )?;
        let has_mention_search: bool = conn.query_row(
            "SELECT EXISTS(SELECT 1 FROM sqlite_master WHERE type='table' AND name='block_mention_search')",
            [],
            |r| r.get(0),
        )?;
        Ok(Self(conn, has_page_names, has_mention_search))
    }
    pub fn pages(&self) -> Result<Vec<Page>> {
        let mut query = self.0.prepare("SELECT path,title,journal,(SELECT count(*) FROM blocks WHERE page=path) FROM source_files ORDER BY journal DESC,title COLLATE NOCASE")?;
        Ok(query
            .query_map([], Self::page_row)?
            .collect::<std::result::Result<_, _>>()?)
    }
    fn page_row(r: &rusqlite::Row<'_>) -> rusqlite::Result<Page> {
        let path: String = r.get(0)?;
        Ok(Page {
            whiteboard: path.starts_with("whiteboards/"),
            path,
            title: r.get(1)?,
            journal: r.get(2)?,
            blocks: r.get(3)?,
        })
    }
    /// Alias spelling and order come from the retained source, not index keys.
    pub fn page_aliases(&self, path: &str) -> Result<Vec<String>> {
        if path.starts_with("whiteboards/") && self.page(path)?.whiteboard {
            return Ok(Vec::new());
        }
        valid_path(path)?;
        let parsed = SourcePage::parse(self.source(path)?.into_bytes())?;
        Ok(parsed
            .properties
            .get("alias")
            .map_or_else(Vec::new, |v| aliases(v)))
    }
    /// Titles first, then aliases in source order, with pages ordered by path.
    /// Sources retain original case even in archives with the old name index.
    pub fn page_names(&self) -> Result<Vec<PageName>> {
        let mut query = self
            .0
            .prepare("SELECT path,title,bytes FROM source_files ORDER BY path")?;
        let mut rows = query.query([])?;
        let mut names = Vec::new();
        while let Some(row) = rows.next()? {
            let path: String = row.get(0)?;
            names.push(PageName {
                name: row.get(1)?,
                path: path.clone(),
                alias: false,
            });
            let parsed = SourcePage::parse(row.get(2)?)?;
            if let Some(value) = parsed.properties.get("alias") {
                names.extend(aliases(value).into_iter().map(|name| PageName {
                    name,
                    path: path.clone(),
                    alias: true,
                }));
            }
        }
        Ok(names)
    }
    fn block_row(r: &rusqlite::Row<'_>) -> rusqlite::Result<IndexedBlock> {
        Ok(IndexedBlock {
            id: r.get(0)?,
            page: r.get(1)?,
            ordinal: r.get(2)?,
            depth: r.get(3)?,
            parent: r.get(4)?,
            text: r.get(5)?,
        })
    }
    pub fn page_blocks(&self, page: &str) -> Result<Vec<IndexedBlock>> {
        let mut q = self.0.prepare(
            "SELECT id,page,ordinal,depth,parent,text FROM blocks WHERE page=?1 ORDER BY ordinal",
        )?;
        Ok(q.query_map([page], Self::block_row)?
            .collect::<std::result::Result<_, _>>()?)
    }
    /// Compatibility accessor for pre-block readers. Bare leading text is now
    /// indexed as a normal block, so default reads return None.
    pub fn pre_block(&self, page: &str) -> Result<Option<String>> {
        Ok(SourcePage::parse(self.source(page)?.into_bytes())?.pre_block)
    }
    /// Raw region for the advanced metadata editor, including properties and
    /// blank lines. Default block indexing and pre_block() remain unchanged.
    pub fn raw_pre_block(&self, page: &str) -> Result<String> {
        let source = self.source(page)?;
        let parsed = SourcePage::parse_pre_block(source.as_bytes().to_vec())?;
        Ok(source[parsed.raw_pre_block_span()].to_owned())
    }
    pub fn block(&self, id: &str) -> Result<IndexedBlock> {
        Ok(self.0.query_row(
            "SELECT id,page,ordinal,depth,parent,text FROM blocks WHERE id=?1",
            [id],
            Self::block_row,
        )?)
    }
    pub fn page(&self, path: &str) -> Result<Page> {
        Ok(self.0.query_row("SELECT path,title,journal,(SELECT count(*) FROM blocks WHERE page=path) FROM source_files WHERE path=?1", [path], Self::page_row)?)
    }
    pub fn resolve_page(&self, target: &str) -> Result<Page> {
        self.find_page(target)?
            .ok_or_else(|| invalid(format!("Page does not exist in this snapshot: {target}")))
    }
    /// Absence is an ordinary unwritten page; ambiguous names remain an error.
    pub fn find_page(&self, target: &str) -> Result<Option<Page>> {
        if self.1 {
            let matches = self.named_paths(target)?;
            return match matches.len() {
                1 => self.page(&matches[0]).map(Some),
                0 => Ok(None),
                _ => Err(invalid(format!(
                    "More than one page has that name: {target}"
                ))),
            };
        }
        let matches: Vec<_> = self
            .pages()?
            .into_iter()
            .filter(|p| p.title.to_lowercase() == target.to_lowercase())
            .collect();
        match matches.len() {
            1 => Ok(matches.into_iter().next()),
            0 => Ok(None),
            _ => Err(invalid(format!(
                "More than one page has that title: {target}"
            ))),
        }
    }
    /// Remove outgoing index data while keeping other pages' links to this name.
    pub fn remove_page(&mut self, path: &str) -> Result<()> {
        valid_path(path)?;
        let tx = self.0.transaction()?;
        tx.execute(
            "DELETE FROM refs WHERE source IN (SELECT id FROM blocks WHERE page=?1)",
            [path],
        )?;
        tx.execute(
            "DELETE FROM block_search WHERE id IN (SELECT id FROM blocks WHERE page=?1)",
            [path],
        )?;
        tx.execute(
            "DELETE FROM block_mention_search WHERE id IN (SELECT id FROM blocks WHERE page=?1)",
            [path],
        )?;
        tx.execute("DELETE FROM blocks WHERE page=?1", [path])?;
        tx.execute("DELETE FROM page_names WHERE page=?1", [path])?;
        tx.execute("DELETE FROM source_files WHERE path=?1", [path])?;
        tx.commit()?;
        Ok(())
    }
    fn named_paths(&self, target: &str) -> Result<Vec<String>> {
        let mut q = self
            .0
            .prepare("SELECT page FROM page_names WHERE name=?1 ORDER BY page LIMIT 2")?;
        Ok(q.query_map([target.to_lowercase()], |r| r.get(0))?
            .collect::<std::result::Result<_, _>>()?)
    }
    pub fn source(&self, path: &str) -> Result<String> {
        let bytes: Option<Vec<u8>> = self
            .0
            .query_row(
                "SELECT bytes FROM source_files WHERE path=?1",
                [path],
                |r| r.get(0),
            )
            .optional()?;
        Ok(String::from_utf8(
            bytes.ok_or_else(|| invalid("Page not found"))?,
        )?)
    }
    pub fn search(&self, query: &str) -> Result<Vec<IndexedBlock>> {
        let mut q = self.0.prepare("SELECT b.id,b.page,b.ordinal,b.depth,b.parent,substr(b.text,1,500) FROM block_search s JOIN blocks b ON b.id=s.id WHERE block_search MATCH ?1 ORDER BY rank LIMIT 200")?;
        Ok(q.query_map([query], Self::block_row)?
            .collect::<std::result::Result<_, _>>()?)
    }
    pub fn backlinks(&self, kind: &str, target: &str) -> Result<Vec<IndexedBlock>> {
        Ok(self.backlinks_page(kind, target, 0)?.blocks)
    }
    /// A stable 200-block window; `has_more` distinguishes an exact 200 from
    /// a truncated result without counting every backlink on each page open.
    pub fn backlinks_page(&self, kind: &str, target: &str, offset: i64) -> Result<BacklinkPage> {
        if !matches!(kind, "page" | "block") {
            return Err(invalid("Expected page or block reference"));
        }
        if offset < 0 {
            return Err(invalid("Backlink offset cannot be negative"));
        }
        let fetch = i64::try_from(BACKLINK_PAGE_SIZE + 1)?;
        if kind == "page" && self.1 {
            let matches = self.named_paths(target)?;
            if matches.len() > 1 {
                return Err(invalid(format!(
                    "More than one page has that name: {target}"
                )));
            }
            if let Some(page) = matches.first() {
                let mut q = self.0.prepare("SELECT DISTINCT b.id,b.page,b.ordinal,b.depth,b.parent,substr(b.text,1,500) FROM refs r JOIN blocks b ON b.id=r.source WHERE r.kind='page' AND r.target IN (SELECT name FROM page_names WHERE page=?1) ORDER BY b.page,b.ordinal LIMIT ?2 OFFSET ?3")?;
                let mut blocks: Vec<_> = q
                    .query_map(params![page, fetch, offset], Self::block_row)?
                    .collect::<std::result::Result<_, _>>()?;
                let has_more = blocks.len() > BACKLINK_PAGE_SIZE;
                blocks.truncate(BACKLINK_PAGE_SIZE);
                return Ok(BacklinkPage { blocks, has_more });
            }
        }
        let mut q = self.0.prepare("SELECT b.id,b.page,b.ordinal,b.depth,b.parent,substr(b.text,1,500) FROM refs r JOIN blocks b ON b.id=r.source WHERE kind=?1 AND target=?2 ORDER BY b.page,b.ordinal LIMIT ?3 OFFSET ?4")?;
        let mut blocks: Vec<_> = q
            .query_map(
                params![kind, target.to_lowercase(), fetch, offset],
                Self::block_row,
            )?
            .collect::<std::result::Result<_, _>>()?;
        let has_more = blocks.len() > BACKLINK_PAGE_SIZE;
        blocks.truncate(BACKLINK_PAGE_SIZE);
        Ok(BacklinkPage { blocks, has_more })
    }
    /// Plain-text mentions of a page name (or alias) in other pages. The
    /// folded FTS5 index narrows candidates; older archives without that index
    /// scan blocks. The rendered-text check removes matches in markup and
    /// enforces word boundaries. Explicit links are already backlinks.
    pub fn unlinked_references(
        &self,
        target: &str,
        fold_accents: bool,
    ) -> Result<Vec<IndexedBlock>> {
        let path = if self.1 {
            let matches = self.named_paths(target)?;
            if matches.len() > 1 {
                return Err(invalid(format!(
                    "More than one page has that name: {target}"
                )));
            }
            matches.into_iter().next()
        } else {
            self.find_page(target)?.map(|page| page.path)
        };
        let names: Vec<String> = if let Some(path) = &path {
            if self.1 {
                let mut q = self
                    .0
                    .prepare("SELECT name FROM page_names WHERE page=?1")?;
                q.query_map([path], |r| r.get(0))?
                    .collect::<std::result::Result<_, _>>()?
            } else {
                vec![target.to_owned()]
            }
        } else {
            vec![target.to_owned()]
        };
        let link_key = match &path {
            Some(path) if self.1 => path.clone(),
            Some(path) => self.page(path)?.title.to_lowercase(),
            None => target.to_lowercase(),
        };
        let mut found = std::collections::BTreeMap::new();
        for name in names {
            if name.trim().is_empty() {
                continue;
            }
            // FTS5 has no token for punctuation-only names. Older archives
            // lack the folded index and use the same scan for correctness.
            let folded = fold_mention(&name);
            let phrase = format!("\"{}\"", folded.replace('"', "\"\""));
            let indexed = self.2 && folded.chars().any(char::is_alphanumeric);
            let candidate = if indexed {
                "FROM block_mention_search s JOIN blocks b ON b.id=s.id WHERE block_mention_search MATCH ?1"
            } else {
                "FROM blocks b WHERE ?1 IS NOT NULL"
            };
            let linked = if path.is_some() && self.1 {
                "r.target IN (SELECT name FROM page_names WHERE page=?2)"
            } else {
                "r.target=?2"
            };
            let sql = format!(
                "SELECT b.id,b.page,b.ordinal,b.depth,b.parent,b.text {candidate} AND NOT EXISTS(SELECT 1 FROM refs r WHERE r.source=b.id AND r.kind='page' AND {linked})"
            );
            let mut q = self.0.prepare(&sql)?;
            let mut rows = q.query(params![phrase, link_key])?;
            while let Some(row) = rows.next()? {
                let mut block = Self::block_row(row)?;
                let key = (block.page.clone(), block.ordinal);
                if path.as_deref() == Some(&block.page) || found.contains_key(&key) {
                    continue;
                }
                if found.len() == 200
                    && found
                        .last_key_value()
                        .is_some_and(|(last, _)| key.cmp(last) != std::cmp::Ordering::Less)
                {
                    continue;
                }
                if plain_mention(&block.text, &name, fold_accents) {
                    block.text = block.text.chars().take(500).collect();
                    found.insert(key, block);
                    if found.len() > 200 {
                        found.pop_last();
                    }
                }
            }
        }
        Ok(found.into_values().collect())
    }
    /// Explicit links touching a page. A link retains its originating block so
    /// the graph can explain an edge instead of just drawing one.
    pub fn page_links(&self, page: &str) -> Result<Vec<GraphLink>> {
        self.page(page)?;
        let names = if self.1 {
            "SELECT name, MIN(page) AS page FROM page_names GROUP BY name HAVING COUNT(*)=1"
        } else {
            "SELECT lower(title) AS name, MIN(path) AS page FROM source_files GROUP BY lower(title) HAVING COUNT(*)=1"
        };
        let sql = format!(
            "WITH names AS ({names})
             SELECT b.page, n.page, b.id, b.text, 'page'
             FROM refs r JOIN blocks b ON b.id=r.source
             JOIN names n ON n.name=r.target
             WHERE r.kind='page' AND (b.page=?1 OR n.page=?1)
             UNION ALL
             SELECT b.page, target.page, b.id, b.text, 'block'
             FROM refs r JOIN blocks b ON b.id=r.source
             JOIN blocks target ON target.id=r.target
             WHERE r.kind='block' AND (b.page=?1 OR target.page=?1)
             ORDER BY 1,2,3,5"
        );
        let mut q = self.0.prepare(&sql)?;
        Ok(q.query_map([page], |r| {
            Ok(GraphLink {
                source_page: r.get(0)?,
                target_page: r.get(1)?,
                source_block: r.get(2)?,
                text: r.get(3)?,
                kind: r.get(4)?,
            })
        })?
        .collect::<std::result::Result<_, _>>()?)
    }
    /// One query for the entire resolved graph. Repeated refs and mixed
    /// page/block refs in the same block count once for that directed pair.
    pub fn graph_edges(&self) -> Result<Vec<GraphEdge>> {
        let names = if self.1 {
            "SELECT name, MIN(page) AS page FROM page_names GROUP BY name HAVING COUNT(*)=1"
        } else {
            "SELECT lower(title) AS name, MIN(path) AS page FROM source_files GROUP BY lower(title) HAVING COUNT(*)=1"
        };
        let sql = format!(
            "WITH names AS ({names}), links AS (
             SELECT b.page AS source, n.page AS target, b.id AS block
             FROM refs r JOIN blocks b ON b.id=r.source
             JOIN names n ON n.name=r.target WHERE r.kind='page'
             UNION ALL
             SELECT b.page, target.page, b.id
             FROM refs r JOIN blocks b ON b.id=r.source
             JOIN blocks target ON target.id=r.target WHERE r.kind='block')
             SELECT source,target,COUNT(DISTINCT block) FROM links
             WHERE source<>target GROUP BY source,target ORDER BY source,target"
        );
        let mut q = self.0.prepare(&sql)?;
        Ok(q.query_map([], |r| {
            Ok(GraphEdge {
                source_page: r.get(0)?,
                target_page: r.get(1)?,
                source_blocks: r.get(2)?,
            })
        })?
        .collect::<std::result::Result<_, _>>()?)
    }
    pub fn summary(&self) -> Result<serde_json::Value> {
        let count = |table: &str| -> Result<i64> {
            Ok(self
                .0
                .query_row(&format!("SELECT count(*) FROM {table}"), [], |r| r.get(0))?)
        };
        let graph: String = self.0.query_row(
            "SELECT value FROM graph_metadata WHERE key='graph_id'",
            [],
            |r| r.get(0),
        )?;
        let explicit: i64 =
            self.0
                .query_row("SELECT count(*) FROM blocks WHERE explicit_id=1", [], |r| {
                    r.get(0)
                })?;
        let missing: i64 = self.0.query_row("SELECT count(*) FROM refs WHERE kind='block' AND NOT EXISTS(SELECT 1 FROM blocks WHERE id=target)", [], |r| r.get(0))?;
        Ok(
            serde_json::json!({"graph_id":graph,"files":count("source_files")?,"blocks":count("blocks")?,"references":count("refs")?,"explicit_ids":explicit,"unresolved_block_refs":missing}),
        )
    }
    pub fn export(&self, root: &Path) -> Result<()> {
        let mut q = self
            .0
            .prepare("SELECT path,bytes FROM source_files ORDER BY path")?;
        let files: Vec<(String, Vec<u8>)> = q
            .query_map([], |r| Ok((r.get(0)?, r.get(1)?)))?
            .collect::<std::result::Result<_, _>>()?;
        for (path, _) in &files {
            valid_path(path)?;
        }
        fs::create_dir(root)?;
        for (path, bytes) in files {
            let target = root.join(path);
            fs::create_dir_all(target.parent().unwrap())?;
            let mut file = fs::OpenOptions::new()
                .write(true)
                .create_new(true)
                .open(target)?;
            use std::io::Write;
            file.write_all(&bytes)?;
            file.sync_all()?;
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn alias_names_keep_source_order_case_and_journals() {
        let root =
            std::env::temp_dir().join(format!("leyline-page-names-{}", uuid::Uuid::new_v4()));
        fs::create_dir_all(root.join("pages")).unwrap();
        fs::create_dir_all(root.join("journals")).unwrap();
        fs::write(
            root.join("pages/A.md"),
            "title:: Council\nalias:: [[The Wise]], council\n- body\n",
        )
        .unwrap();
        fs::write(root.join("pages/Zebra.md"), "- body\n").unwrap();
        fs::write(
            root.join("journals/2026_10_27.md"),
            "title:: October 27th, 2026\n- today\n",
        )
        .unwrap();
        let archive = Archive::from_directory(&root).unwrap();
        assert_eq!(
            archive.page_aliases("pages/A.md").unwrap(),
            ["The Wise", "council"]
        );
        assert!(archive.page_aliases("pages/Zebra.md").unwrap().is_empty());
        for path in [
            "../A.md",
            "pages/../A.md",
            "elsewhere/A.md",
            "pages/missing.md",
        ] {
            assert!(archive.page_aliases(path).is_err(), "{path}");
        }
        let expected = vec![
            PageName {
                name: "October 27th, 2026".into(),
                path: "journals/2026_10_27.md".into(),
                alias: false,
            },
            PageName {
                name: "Council".into(),
                path: "pages/A.md".into(),
                alias: false,
            },
            PageName {
                name: "The Wise".into(),
                path: "pages/A.md".into(),
                alias: true,
            },
            PageName {
                name: "council".into(),
                path: "pages/A.md".into(),
                alias: true,
            },
            PageName {
                name: "Zebra".into(),
                path: "pages/Zebra.md".into(),
                alias: false,
            },
        ];
        assert_eq!(archive.page_names().unwrap(), expected);
        // Original spelling also survives reopening an immutable archive.
        let db = root.join("archive.sqlite");
        drop(Archive::import(&root, &db).unwrap());
        assert_eq!(Archive::open(&db).unwrap().page_names().unwrap(), expected);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn bare_leading_text_is_indexed_as_the_first_block() {
        let root = std::env::temp_dir().join(format!("leyline-pre-block-{}", uuid::Uuid::new_v4()));
        fs::create_dir_all(root.join("pages")).unwrap();
        fs::write(
            root.join("pages/A.md"),
            "title:: X\nBare paragraph\n\t- child\n- Later\n",
        )
        .unwrap();
        fs::write(root.join("pages/B.md"), "title:: B\n- first\n").unwrap();
        let archive = Archive::from_directory(&root).unwrap();
        assert_eq!(archive.pre_block("pages/A.md").unwrap(), None);
        assert_eq!(archive.pre_block("pages/B.md").unwrap(), None);
        assert_eq!(
            archive.raw_pre_block("pages/A.md").unwrap(),
            "title:: X\nBare paragraph\n"
        );
        assert_eq!(archive.raw_pre_block("pages/B.md").unwrap(), "title:: B\n");
        assert!(archive.pre_block("pages/missing.md").is_err());
        let blocks = archive.page_blocks("pages/A.md").unwrap();
        assert_eq!(blocks.len(), 3);
        assert_eq!(
            (blocks[0].ordinal, blocks[0].depth, blocks[0].text.as_str()),
            (0, 0, "Bare paragraph")
        );
        assert_eq!(blocks[1].text, "child");
        assert_eq!(blocks[1].depth, 1);
        assert_eq!(blocks[2].text, "Later");
        assert_eq!(
            archive.source("pages/A.md").unwrap(),
            "title:: X\nBare paragraph\n\t- child\n- Later\n"
        );
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn unlinked_references_respect_the_accent_switch() {
        let root = std::env::temp_dir().join(format!("leyline-accents-{}", uuid::Uuid::new_v4()));
        fs::create_dir_all(root.join("pages")).unwrap();
        fs::write(root.join("pages/Café.md"), "alias:: Brûlée\n- home\n").unwrap();
        fs::write(
            root.join("pages/Visitor.md"),
            "- Cafe\n- CAFÉ\n- Cafe\u{301}\n- Brulee\n- BRÛLÉE\n- [[Café]]\n",
        )
        .unwrap();
        let archive = Archive::from_directory(&root).unwrap();
        let ordinals = |fold| {
            archive
                .unlinked_references("Café", fold)
                .unwrap()
                .into_iter()
                .map(|b| b.ordinal)
                .collect::<Vec<_>>()
        };
        assert_eq!(ordinals(true), [0, 1, 2, 3, 4]);
        assert_eq!(ordinals(false), [1, 2, 4]);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn removing_a_page_preserves_incoming_links_and_allows_an_empty_graph() {
        let root =
            std::env::temp_dir().join(format!("leyline-trash-index-{}", uuid::Uuid::new_v4()));
        fs::create_dir_all(root.join("pages")).unwrap();
        fs::write(root.join("pages/A.md"), "alias:: Alias\n- outgoing [[B]]\n").unwrap();
        fs::write(root.join("pages/B.md"), "- incoming [[A]]\n").unwrap();
        let mut index = Archive::from_directory(&root).unwrap();
        index.remove_page("pages/A.md").unwrap();
        assert!(index.find_page("A").unwrap().is_none());
        assert!(index.find_page("Alias").unwrap().is_none());
        assert!(index.search("outgoing").unwrap().is_empty());
        assert_eq!(index.backlinks("page", "A").unwrap().len(), 1);
        assert!(index.backlinks("page", "B").unwrap().is_empty());
        fs::remove_file(root.join("pages/A.md")).unwrap();
        fs::remove_file(root.join("pages/B.md")).unwrap();
        assert!(
            Archive::from_directory(&root)
                .unwrap()
                .pages()
                .unwrap()
                .is_empty()
        );
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn directory_read_is_ephemeral_and_picks_up_disk_changes() {
        let root =
            std::env::temp_dir().join(format!("leyline-directory-read-{}", uuid::Uuid::new_v4()));
        fs::create_dir_all(root.join("pages")).unwrap();
        fs::write(root.join("pages/Start.md"), b"- Original [[Other]]").unwrap();

        let first = Archive::from_directory(&root).unwrap();
        assert_eq!(
            first.page_blocks("pages/Start.md").unwrap()[0].text,
            "Original [[Other]]"
        );
        assert_eq!(first.search("Original").unwrap().len(), 1);
        assert_eq!(first.backlinks("page", "Other").unwrap().len(), 1);
        assert_eq!(fs::read_dir(&root).unwrap().count(), 1);
        drop(first);

        fs::write(root.join("pages/Start.md"), b"- Revised [[Elsewhere]]").unwrap();
        let second = Archive::from_directory(&root).unwrap();
        assert_eq!(second.search("Original").unwrap().len(), 0);
        assert_eq!(second.search("Revised").unwrap().len(), 1);
        assert_eq!(second.backlinks("page", "Elsewhere").unwrap().len(), 1);
        assert_eq!(fs::read_dir(&root).unwrap().count(), 1);
        drop(second);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn roundtrip_identity_search_backlinks_and_existing_path_guards() {
        let root =
            std::env::temp_dir().join(format!("leyline-archive-test-{}", uuid::Uuid::new_v4()));
        fs::create_dir_all(root.join("input/pages")).unwrap();
        let bytes = b"- NPC [[Millbrook]] #Tag\r\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\r\n\t- Child notes\r\n- {{embed ((6987e31a-b962-425a-ad5d-35200975c732))}}";
        fs::write(root.join("input/pages/NPC.md"), bytes).unwrap();
        let db = root.join("archive.sqlite");
        let a = Archive::import(&root.join("input"), &db).unwrap();
        let blocks = a.page_blocks("pages/NPC.md").unwrap();
        let ids: Vec<_> = blocks.iter().map(|b| b.id.clone()).collect();
        assert_eq!(a.resolve_page("npc").unwrap().path, "pages/NPC.md");
        assert_eq!(a.page("pages/NPC.md").unwrap().title, "NPC");
        assert_eq!(a.block(&ids[1]).unwrap().text.trim(), "Child notes");
        assert_eq!(a.source("pages/NPC.md").unwrap().as_bytes(), bytes);
        assert!(a.resolve_page("Missing page").is_err());
        assert_eq!(ids[0], "6987e31a-b962-425a-ad5d-35200975c732");
        assert_eq!(blocks[1].parent.as_ref(), Some(&ids[0]));
        assert_eq!(a.backlinks("page", "MILLBROOK").unwrap().len(), 1);
        assert_eq!(a.backlinks("block", &ids[0]).unwrap().len(), 1);
        assert_eq!(a.search("Child").unwrap().len(), 1);
        assert_eq!(a.pages().unwrap()[0].blocks, 3);
        assert_eq!(a.summary().unwrap()["unresolved_block_refs"], 0);
        a.export(&root.join("output")).unwrap();
        assert_eq!(fs::read(root.join("output/pages/NPC.md")).unwrap(), bytes);
        assert!(a.export(&root.join("input")).is_err());
        assert!(Archive::import(&root.join("input"), &db).is_err());
        drop(a);
        let a = Archive::open(&db).unwrap();
        assert_eq!(
            a.page_blocks("pages/NPC.md")
                .unwrap()
                .into_iter()
                .map(|b| b.id)
                .collect::<Vec<_>>(),
            ids
        );
        drop(a);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn page_aliases_resolve_and_collect_backlinks_without_changing_source() {
        let root =
            std::env::temp_dir().join(format!("leyline-alias-test-{}", uuid::Uuid::new_v4()));
        fs::create_dir_all(root.join("input/pages")).unwrap();
        let source = b"title:: The Wise\r\nalias:: Sage, [[Wizards, Inc.]]\r\n- Original\r\n";
        fs::write(root.join("input/pages/Mentor.md"), source).unwrap();
        fs::write(
            root.join("input/pages/Visitor.md"),
            b"- [[Sage]] [[The Wise]]\n- [[Wizards, Inc.]]\n- The Wise smiled\n",
        )
        .unwrap();
        let db = root.join("archive.sqlite");
        let archive = Archive::import(&root.join("input"), &db).unwrap();
        assert_eq!(
            archive.resolve_page("sage").unwrap().path,
            "pages/Mentor.md"
        );
        assert_eq!(
            archive.resolve_page("Wizards, Inc.").unwrap().path,
            "pages/Mentor.md"
        );
        assert_eq!(archive.backlinks("page", "The Wise").unwrap().len(), 2);
        assert_eq!(archive.backlinks("page", "sage").unwrap().len(), 2);
        assert_eq!(
            archive.unlinked_references("The Wise", true).unwrap().len(),
            1
        );
        archive.export(&root.join("output")).unwrap();
        assert_eq!(
            fs::read(root.join("output/pages/Mentor.md")).unwrap(),
            source
        );
        drop(archive);

        let archive = Archive::open(&db).unwrap();
        assert_eq!(
            archive.resolve_page("sage").unwrap().path,
            "pages/Mentor.md"
        );
        drop(archive);
        // Existing v1 archives lack the additive name index and remain readable.
        let conn = Connection::open(&db).unwrap();
        conn.execute_batch("DROP TABLE page_names").unwrap();
        drop(conn);
        let old = Archive::open(&db).unwrap();
        assert_eq!(
            old.resolve_page("The Wise").unwrap().path,
            "pages/Mentor.md"
        );
        assert!(old.resolve_page("sage").is_err());
        assert_eq!(old.unlinked_references("The Wise", true).unwrap().len(), 1);
        drop(old);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn backlink_pages_report_more_only_when_another_distinct_block_exists() {
        const ID: &str = "6987e31a-b962-425a-ad5d-35200975c732";
        let root =
            std::env::temp_dir().join(format!("leyline-backlink-page-{}", uuid::Uuid::new_v4()));
        fs::create_dir_all(root.join("pages")).unwrap();
        fs::write(
            root.join("pages/Target.md"),
            format!("alias:: Alias\n- target\n  id:: {ID}\n"),
        )
        .unwrap();
        let line = format!("- [[Target]] [[Alias]] (({ID}))\n");
        fs::write(root.join("pages/Visitor.md"), line.repeat(201)).unwrap();
        let archive = Archive::from_directory(&root).unwrap();
        let first = archive.backlinks_page("page", "Alias", 0).unwrap();
        assert_eq!(first.blocks.len(), 200);
        assert!(first.has_more);
        assert_eq!(first.blocks.first().unwrap().ordinal, 0);
        assert_eq!(first.blocks.last().unwrap().ordinal, 199);
        let second = archive.backlinks_page("page", "Target", 200).unwrap();
        assert_eq!(second.blocks.len(), 1);
        assert_eq!(second.blocks[0].ordinal, 200);
        assert!(!second.has_more);
        assert_eq!(archive.backlinks("page", "Target").unwrap().len(), 200);
        assert!(archive.backlinks_page("block", ID, 0).unwrap().has_more);
        assert!(archive.backlinks_page("page", "Target", -1).is_err());
        drop(archive);

        fs::write(root.join("pages/Visitor.md"), line.repeat(200)).unwrap();
        let archive = Archive::from_directory(&root).unwrap();
        let exact = archive.backlinks_page("page", "Target", 0).unwrap();
        assert_eq!(exact.blocks.len(), 200);
        assert!(!exact.has_more);
        assert!(
            archive
                .backlinks_page("page", "Target", 200)
                .unwrap()
                .blocks
                .is_empty()
        );
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn unlinked_references_find_plain_names_and_aliases_after_reindex() {
        let root = std::env::temp_dir().join(format!("leyline-unlinked-{}", uuid::Uuid::new_v4()));
        fs::create_dir_all(root.join("pages")).unwrap();
        fs::write(
            root.join("pages/Mentor.md"),
            b"alias:: Sage\n- Sage on this page\n",
        )
        .unwrap();
        fs::write(root.join("pages/Visitor.md"), b"- The sage spoke.\n- [[Sage]] spoke.\n- `Sage` in code.\n- [Sage](https://example.org).\n- Sages are here.\n- Another **Sage** spoke.\n- sage and [[Mentor]]\n- Unwritten appears.\n- [[Unwritten]] is linked.\n").unwrap();
        let mut archive = Archive::from_directory(&root).unwrap();
        let hits = archive.unlinked_references("Mentor", true).unwrap();
        assert_eq!(hits.len(), 2);
        assert!(hits[0].text.contains("sage spoke"));
        assert!(hits[1].text.contains("**Sage**"));
        assert_eq!(archive.unlinked_references("Sage", true).unwrap().len(), 2);
        assert_eq!(
            archive
                .unlinked_references("Unwritten", true)
                .unwrap()
                .len(),
            1
        );

        archive
            .replace_page(
                "pages/Visitor.md",
                b"- Sage spoke again.\n- [[Sage]] linked.\n".to_vec(),
                &["new-1".into(), "new-2".into()],
            )
            .unwrap();
        assert_eq!(
            archive.unlinked_references("Mentor", true).unwrap().len(),
            1
        );
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn unlinked_references_handle_punctuation_and_tokenless_names() {
        let root =
            std::env::temp_dir().join(format!("leyline-unlinked-names-{}", uuid::Uuid::new_v4()));
        fs::create_dir_all(root.join("pages")).unwrap();
        fs::write(root.join("pages/C++.md"), b"- language\n").unwrap();
        fs::write(
            root.join("pages/Visitor.md"),
            "- C++ is here.\n- [[C++]] is linked.\n- 🦊 appeared.\n- [[🦊]] is linked.\n",
        )
        .unwrap();
        let archive = Archive::from_directory(&root).unwrap();
        assert_eq!(archive.unlinked_references("C++", true).unwrap().len(), 1);
        assert_eq!(archive.unlinked_references("🦊", true).unwrap().len(), 1);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn unlinked_references_fold_diacritics_in_visible_words_and_aliases() {
        let root =
            std::env::temp_dir().join(format!("leyline-unlinked-accents-{}", uuid::Uuid::new_v4()));
        fs::create_dir_all(root.join("pages")).unwrap();
        fs::write(root.join("pages/Café.md"), "alias:: Brûlée\n- Subject\n").unwrap();
        fs::write(root.join("pages/Visitor.md"), "- Cafe arrived.\n- Café returned.\n- Brulee spoke.\n- Brûlées is different.\n- [[Café]] and Cafe.\n- `Cafe` is code.\n- [Brulee](https://example.org) is a link.\n- #[[Brûlée]] is a tag.\n").unwrap();
        let mut archive = Archive::from_directory(&root).unwrap();
        let hits = archive.unlinked_references("Café", true).unwrap();
        assert_eq!(hits.len(), 3);
        assert_eq!(
            hits.iter().map(|b| b.ordinal).collect::<Vec<_>>(),
            vec![0, 1, 2]
        );
        assert_eq!(
            archive.unlinked_references("Brûlée", true).unwrap().len(),
            3
        );
        archive
            .replace_page(
                "pages/Visitor.md",
                "- Cafe returned.\n".as_bytes().to_vec(),
                &["replacement".into()],
            )
            .unwrap();
        assert_eq!(archive.unlinked_references("Café", true).unwrap().len(), 1);
        archive.remove_page("pages/Visitor.md").unwrap();
        assert!(
            archive
                .unlinked_references("Café", true)
                .unwrap()
                .is_empty()
        );
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn unlinked_references_fold_beyond_the_default_fts_tokenizer() {
        let root = std::env::temp_dir().join(format!(
            "leyline-unlinked-fold-index-{}",
            uuid::Uuid::new_v4()
        ));
        fs::create_dir_all(root.join("pages")).unwrap();
        fs::write(root.join("pages/Ha.md"), "- Subject\n").unwrap();
        fs::write(root.join("pages/καλημερα.md"), "- Subject\n").unwrap();
        fs::write(
            root.join("pages/Visitor.md"),
            "- Hắ arrived.\n- καλημέρα arrived.\n",
        )
        .unwrap();
        let db = root.join("archive.sqlite");
        let archive = Archive::import(&root, &db).unwrap();
        assert_eq!(archive.unlinked_references("Ha", true).unwrap().len(), 1);
        assert_eq!(
            archive.unlinked_references("καλημερα", true).unwrap().len(),
            1
        );
        drop(archive);
        // Older archives remain readable and use a block scan for accuracy.
        let conn = Connection::open(&db).unwrap();
        conn.execute_batch("DROP TABLE block_mention_search")
            .unwrap();
        drop(conn);
        let old = Archive::open(&db).unwrap();
        assert_eq!(old.unlinked_references("Ha", true).unwrap().len(), 1);
        assert_eq!(old.unlinked_references("καλημερα", true).unwrap().len(), 1);
        drop(old);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn unlinked_references_filter_links_before_the_result_cap() {
        let root =
            std::env::temp_dir().join(format!("leyline-unlinked-cap-{}", uuid::Uuid::new_v4()));
        fs::create_dir_all(root.join("pages")).unwrap();
        fs::write(root.join("pages/Target.md"), b"- subject\n").unwrap();
        let mut visitor = String::new();
        for _ in 0..250 {
            visitor.push_str("- [[Target]] linked\n");
        }
        for _ in 0..205 {
            visitor.push_str("- Target mentioned without a link\n");
        }
        fs::write(root.join("pages/Visitor.md"), visitor).unwrap();
        let archive = Archive::from_directory(&root).unwrap();
        let hits = archive.unlinked_references("Target", true).unwrap();
        assert_eq!(hits.len(), 200);
        assert_eq!(hits.first().unwrap().ordinal, 250);
        assert_eq!(hits.last().unwrap().ordinal, 449);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn alias_collision_is_reported_as_ambiguous() {
        let root =
            std::env::temp_dir().join(format!("leyline-alias-collision-{}", uuid::Uuid::new_v4()));
        fs::create_dir_all(root.join("pages")).unwrap();
        fs::write(root.join("pages/Mentor.md"), b"alias:: Sage\n- One\n").unwrap();
        fs::write(root.join("pages/Sage.md"), b"- Two\n").unwrap();
        let archive = Archive::import(&root, &root.join("archive.sqlite")).unwrap();
        assert!(archive.resolve_page("Sage").is_err());
        assert!(archive.backlinks("page", "Sage").is_err());
        drop(archive);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn page_links_keep_direction_and_source_block_for_page_and_block_refs() {
        let root =
            std::env::temp_dir().join(format!("leyline-graph-links-{}", uuid::Uuid::new_v4()));
        fs::create_dir_all(root.join("pages")).unwrap();
        fs::write(
            root.join("pages/A.md"),
            b"- Visit #B. and [[Alias]]\n- ((6987e31a-b962-425a-ad5d-35200975c732))\n",
        )
        .unwrap();
        fs::write(
            root.join("pages/B.md"),
            b"- See [[A]]\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n",
        )
        .unwrap();
        fs::write(root.join("pages/C.md"), b"alias:: Alias\n- Other\n").unwrap();
        let archive = Archive::import(&root, &root.join("archive.sqlite")).unwrap();
        let links = archive.page_links("pages/A.md").unwrap();
        assert_eq!(links.len(), 4);
        assert_eq!(
            links
                .iter()
                .filter(|l| l.source_page == "pages/A.md" && l.target_page == "pages/B.md")
                .count(),
            2
        );
        assert!(
            links
                .iter()
                .any(|l| l.kind == "block" && l.target_page == "pages/B.md")
        );
        assert!(
            links
                .iter()
                .any(|l| l.target_page == "pages/C.md" && l.text.contains("Alias"))
        );
        assert!(
            links
                .iter()
                .any(|l| l.source_page == "pages/B.md" && l.target_page == "pages/A.md")
        );
        drop(archive);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn overview_edges_resolve_aliases_and_deduplicate_blocks_without_losing_direction() {
        let root = std::env::temp_dir().join(format!("leyline-overview-{}", uuid::Uuid::new_v4()));
        fs::create_dir_all(root.join("pages")).unwrap();
        fs::create_dir_all(root.join("journals")).unwrap();
        fs::write(root.join("pages/A.md"), b"- [[B]] [[B]] ((6987e31a-b962-425a-ad5d-35200975c732))\n- [[Bee]] [[A]] [[Missing]] [[Collision]]\n").unwrap();
        fs::write(
            root.join("pages/B.md"),
            b"alias:: Bee\n- Target\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n- [[A]]\n",
        )
        .unwrap();
        fs::write(root.join("pages/C.md"), b"- Isolated\n").unwrap();
        for name in ["D", "E"] {
            fs::write(
                root.join(format!("pages/{name}.md")),
                b"alias:: Collision\n- Ambiguous\n",
            )
            .unwrap();
        }
        fs::write(root.join("journals/2026_10_19.md"), b"- [[A]]\n").unwrap();
        let archive = Archive::from_directory(&root).unwrap();
        let expected = vec![
            GraphEdge {
                source_page: "journals/2026_10_19.md".into(),
                target_page: "pages/A.md".into(),
                source_blocks: 1,
            },
            GraphEdge {
                source_page: "pages/A.md".into(),
                target_page: "pages/B.md".into(),
                source_blocks: 2,
            },
            GraphEdge {
                source_page: "pages/B.md".into(),
                target_page: "pages/A.md".into(),
                source_blocks: 1,
            },
        ];
        assert_eq!(archive.graph_edges().unwrap(), expected);
        assert_eq!(archive.pages().unwrap().len(), 6); // Includes the isolated page.
        // Older archives lack page_names: ordinary title links still work,
        // but alias-only references correctly cease to resolve.
        archive.0.execute("DROP TABLE page_names", []).unwrap();
        let old = Archive(archive.0, false, true);
        let mut old_expected = expected;
        old_expected[1].source_blocks = 1;
        assert_eq!(old.graph_edges().unwrap(), old_expected);
        drop(old);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn edited_page_projection_refreshes_indexes_without_replacing_other_page_identities() {
        let root = std::env::temp_dir().join(format!("leyline-reindex-{}", uuid::Uuid::new_v4()));
        fs::create_dir_all(root.join("pages")).unwrap();
        fs::write(root.join("pages/A.md"), b"- old [[B]]\n").unwrap();
        fs::write(
            root.join("pages/B.md"),
            b"- target\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n",
        )
        .unwrap();
        fs::write(root.join("pages/C.md"), b"- third\n").unwrap();
        let mut archive = Archive::from_directory(&root).unwrap();
        let before = archive.page_blocks("pages/C.md").unwrap()[0].id.clone();
        archive
            .replace_page(
                "pages/A.md",
                b"alias:: Altered\n- new [[C]]\n".to_vec(),
                &["stable-A".into()],
            )
            .unwrap();
        assert_eq!(archive.page_blocks("pages/A.md").unwrap()[0].id, "stable-A");
        assert_eq!(archive.page_blocks("pages/C.md").unwrap()[0].id, before);
        assert!(archive.backlinks("page", "B").unwrap().is_empty());
        assert_eq!(archive.backlinks("page", "C").unwrap().len(), 1);
        assert_eq!(archive.search("new").unwrap().len(), 1);
        assert!(archive.search("old").unwrap().is_empty());
        assert_eq!(archive.resolve_page("Altered").unwrap().path, "pages/A.md");
        assert!(
            archive
                .replace_page(
                    "pages/A.md",
                    b"- collision\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n".to_vec(),
                    &["ignored".into()]
                )
                .is_err()
        );
        assert_eq!(
            archive.source("pages/A.md").unwrap(),
            "alias:: Altered\n- new [[C]]\n"
        );
        assert_eq!(archive.backlinks("page", "C").unwrap().len(), 1);
        // Index refresh is deliberately not a file writer.
        assert_eq!(fs::read(root.join("pages/A.md")).unwrap(), b"- old [[B]]\n");
        drop(archive);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn overview_edges_match_generated_directed_source_blocks() {
        use std::collections::BTreeMap;
        let seed = uuid::Uuid::new_v4().as_u128() as u64;
        let mut random = seed;
        let mut next = || {
            random ^= random << 13;
            random ^= random >> 7;
            random ^= random << 17;
            random
        };
        let root = std::env::temp_dir().join(format!("leyline-overview-random-{seed}"));
        fs::create_dir_all(root.join("pages")).unwrap();
        let mut expected = BTreeMap::new();
        for source in 0..30 {
            let mut content = String::new();
            for _ in 0..15 {
                let target = next() % 30;
                content += &format!("- [[P{target}]] [[P{target}]]\n");
                if source != target {
                    *expected
                        .entry((format!("pages/P{source}.md"), format!("pages/P{target}.md")))
                        .or_insert(0) += 1;
                }
            }
            fs::write(root.join(format!("pages/P{source}.md")), content).unwrap();
        }
        let archive = Archive::from_directory(&root).unwrap();
        let actual: BTreeMap<_, _> = archive
            .graph_edges()
            .unwrap()
            .into_iter()
            .map(|e| ((e.source_page, e.target_page), e.source_blocks))
            .collect();
        assert_eq!(actual, expected, "seed={seed}");
        drop(archive);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn duplicate_uuid_and_symlinks_are_rejected_before_database_creation() {
        let root =
            std::env::temp_dir().join(format!("leyline-archive-invalid-{}", uuid::Uuid::new_v4()));
        fs::create_dir_all(root.join("pages")).unwrap();
        let contents = "- id:: 6987e31a-b962-425a-ad5d-35200975c732";
        fs::write(root.join("pages/A.md"), contents).unwrap();
        fs::write(root.join("pages/B.md"), contents).unwrap();
        let db = root.join("archive.sqlite");
        assert!(Archive::import(&root, &db).is_err());
        assert!(!db.exists());
        fs::remove_file(root.join("pages/B.md")).unwrap();
        #[cfg(unix)]
        {
            std::os::unix::fs::symlink("A.md", root.join("pages/B.md")).unwrap();
            assert!(Archive::import(&root, &db).is_err());
        }
        assert!(valid_path("pages/../../private.md").is_err());
        assert!(valid_path("/tmp/file.md").is_err());
        fs::remove_dir_all(root).unwrap();
    }
}
