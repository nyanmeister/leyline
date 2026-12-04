//! Graph-local lifecycle records travel with ordinary whole-file backups.
//! SQLite and causal drafts stay local; this is deliberately not a relay protocol.
use crate::{
    Result,
    archive::Archive,
    files::{FileStore, LIBRARY_LOCK_WAIT},
    invalid,
    portable::sync_directory,
};
use rusqlite::{OptionalExtension, params};
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::{
    collections::BTreeMap,
    fs::{self, File, OpenOptions},
    io::{Read, Write},
    path::{Path, PathBuf},
    time::{SystemTime, UNIX_EPOCH},
};

#[derive(Debug, PartialEq, Eq, Serialize)]
pub enum LifecycleOutcome {
    Removed {
        path: String,
    },
    Conflict {
        path: String,
        at: String,
        replica: String,
    },
    // Reserved for callers presenting an explicit restore; live records do no work.
    Restored {
        path: String,
    },
}

#[derive(Clone, Debug, Serialize, Deserialize)]
struct Record {
    path: String,
    state: String,
    at: String,
    replica: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    len: Option<u64>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    sha256: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    recycled: Option<String>,
    #[serde(flatten)]
    extra: BTreeMap<String, serde_json::Value>,
}

// Only flat source paths are lifecycle authority. Never follow a synced symlink.
fn flat_name(path: &str) -> Result<String> {
    let (dir, name) = path
        .split_once('/')
        .ok_or_else(|| invalid("Invalid lifecycle path"))?;
    if !matches!(dir, "pages" | "journals" | "assets")
        || name.is_empty()
        || name == "."
        || name == ".."
        || name.contains(['/', '\\'])
        || (dir != "assets" && !name.ends_with(".md"))
    {
        return Err(invalid("Lifecycle path is outside pages/journals/assets"));
    }
    Ok(format!("{dir}_{name}"))
}
fn directory(root: &Path, relative: &str, create: bool) -> Result<PathBuf> {
    let mut path = root.to_owned();
    for part in relative.split('/') {
        path.push(part);
        match fs::symlink_metadata(&path) {
            Ok(meta) if !meta.is_dir() || meta.file_type().is_symlink() => {
                return Err(invalid("Lifecycle directory must be a real directory"));
            }
            Ok(_) => {}
            Err(e) if e.kind() == std::io::ErrorKind::NotFound && create => {
                fs::create_dir(&path)?;
                sync_directory(path.parent().unwrap())?;
            }
            Err(e) => return Err(e.into()),
        }
    }
    Ok(path)
}
fn source(root: &Path, path: &str, create_parent: bool) -> Result<PathBuf> {
    flat_name(path)?;
    directory(root, path.split_once('/').unwrap().0, create_parent)?;
    Ok(root.join(path))
}
fn regular(path: &Path) -> Result<fs::Metadata> {
    let meta = fs::symlink_metadata(path)?;
    if !meta.is_file() || meta.file_type().is_symlink() {
        return Err(invalid("Lifecycle source must be a regular file"));
    }
    Ok(meta)
}
fn record_path(root: &Path, path: &str, create: bool) -> Result<PathBuf> {
    Ok(directory(root, "logseq/.leyline/lifecycle", create)?
        .join(format!("{}.json", flat_name(path)?)))
}
fn decode_record(path: &Path) -> Result<Option<Record>> {
    regular(path)?;
    let value: serde_json::Value = serde_json::from_reader(File::open(path)?)?;
    if !matches!(
        value.get("state").and_then(|v| v.as_str()),
        Some("deleted" | "live")
    ) {
        return Ok(None);
    }
    let record: Record = serde_json::from_value(value)?;
    if record.state == "deleted"
        && (record.len.is_none()
            || record.recycled.is_none()
            || !record.sha256.as_ref().is_some_and(|hash| {
                hash.len() == 64 && hash.bytes().all(|c| c.is_ascii_hexdigit())
            }))
    {
        return Err(invalid(
            "Deleted lifecycle record lacks length, hash or recycled path",
        ));
    }
    Ok(Some(record))
}
fn read_record(root: &Path, path: &str) -> Result<Option<Record>> {
    let result = (|| {
        let file = record_path(root, path, false)?;
        let Some(record) = decode_record(&file)? else {
            return Ok(None);
        };
        if record.path != path {
            return Err(invalid("Lifecycle record path disagrees with its name"));
        }
        Ok(Some(record))
    })();
    match result {
        Err(e)
            if e.downcast_ref::<std::io::Error>()
                .is_some_and(|e| e.kind() == std::io::ErrorKind::NotFound) =>
        {
            Ok(None)
        }
        other => other,
    }
}
fn write_record(root: &Path, record: &Record) -> Result<()> {
    let path = record_path(root, &record.path, true)?;
    let parent = path.parent().unwrap();
    let temporary = parent.join(format!(".leyline-lifecycle-{}", uuid::Uuid::new_v4()));
    let result = (|| -> Result<()> {
        let mut file = OpenOptions::new()
            .create_new(true)
            .write(true)
            .open(&temporary)?;
        file.write_all(&serde_json::to_vec(record)?)?;
        file.sync_all()?;
        fs::rename(&temporary, &path)?;
        sync_directory(parent)?;
        Ok(())
    })();
    let _ = fs::remove_file(temporary);
    result
}
fn now(store: &FileStore) -> Result<String> {
    Ok(store
        .db
        .query_row("SELECT strftime('%Y-%m-%dT%H:%M:%SZ','now')", [], |r| {
            r.get(0)
        })?)
}
fn seconds(store: &FileStore, at: &str) -> Result<i64> {
    let value: Option<i64> = store
        .db
        .query_row("SELECT unixepoch(?1)", [at], |r| r.get(0))?;
    value.ok_or_else(|| invalid("Invalid lifecycle timestamp"))
}
/// The machine name that signs a record. Read from the kernel or the system
/// file first: the `hostname` binary is a separate package (inetutils) and a
/// laptop without it failed every lifecycle call on 2026-11-06.
fn replica() -> Result<String> {
    let candidates: &[&str] = if cfg!(windows) {
        &[]
    } else {
        &["/proc/sys/kernel/hostname", "/etc/hostname"]
    };
    let mut name = candidates
        .iter()
        .filter_map(|p| fs::read_to_string(p).ok())
        .map(|s| s.trim().to_owned())
        .find(|s| !s.is_empty());
    if name.is_none() && cfg!(windows) {
        name = std::env::var("COMPUTERNAME")
            .ok()
            .map(|s| s.trim().to_owned())
            .filter(|s| !s.is_empty());
    }
    if name.is_none() {
        let output = std::process::Command::new("hostname")
            .output()
            .map_err(|e| invalid(format!("Cannot run hostname: {e}")))?;
        if !output.status.success() {
            return Err(invalid("Cannot read hostname"));
        }
        name = Some(String::from_utf8(output.stdout)?.trim().to_owned()).filter(|s| !s.is_empty());
    }
    name.ok_or_else(|| invalid("Empty hostname"))
}
fn digest(path: &Path) -> Result<String> {
    regular(path)?;
    let mut file = File::open(path)?;
    let mut hash = Sha256::new();
    let mut buffer = [0; 65536];
    loop {
        let count = file.read(&mut buffer)?;
        if count == 0 {
            break;
        }
        hash.update(&buffer[..count]);
    }
    Ok(format!("{:x}", hash.finalize()))
}
fn same_bytes(a: &Path, b: &Path) -> Result<bool> {
    if regular(a)?.len() != regular(b)?.len() {
        return Ok(false);
    }
    let mut a = File::open(a)?;
    let mut b = File::open(b)?;
    let mut left = [0; 65536];
    let mut right = [0; 65536];
    loop {
        // read_exact avoids treating legal short reads as unequal chunks.
        let count = a.read(&mut left)?;
        if count == 0 {
            return Ok(b.read(&mut right[..1])? == 0);
        }
        b.read_exact(&mut right[..count])?;
        if left[..count] != right[..count] {
            return Ok(false);
        }
    }
}
// Publish a complete recovery copy without replacing any earlier copy. The
// source stays in place until the deletion record is durable. No large buffers.
fn recycle_copy(root: &Path, path: &str) -> Result<String> {
    let original = source(root, path, false)?;
    regular(&original)?;
    let dir = directory(root, "logseq/.recycle", true)?;
    let name = flat_name(path)?;
    let temporary = dir.join(format!(".leyline-recycle-{}", uuid::Uuid::new_v4()));
    let result = (|| -> Result<String> {
        let mut copy = OpenOptions::new()
            .create_new(true)
            .write(true)
            .open(&temporary)?;
        std::io::copy(&mut File::open(&original)?, &mut copy)?;
        copy.sync_all()?;
        if !same_bytes(&original, &temporary)? {
            return Err(invalid("Source changed while moving to Trash; retry"));
        }
        let mut candidate = name.clone();
        let mut suffix = SystemTime::now().duration_since(UNIX_EPOCH)?.as_secs();
        loop {
            let target = dir.join(&candidate);
            match fs::hard_link(&temporary, &target) {
                Ok(()) => {
                    sync_directory(&dir)?;
                    break;
                }
                Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => {
                    if same_bytes(&temporary, &target)? {
                        break;
                    }
                    let flat = Path::new(&name);
                    candidate = match (flat.file_stem(), flat.extension()) {
                        (Some(stem), Some(ext)) => format!(
                            "{}.{suffix}.{}",
                            stem.to_string_lossy(),
                            ext.to_string_lossy()
                        ),
                        _ => format!("{name}.{suffix}"),
                    };
                    suffix += 1;
                }
                Err(e) => return Err(e.into()),
            }
        }
        Ok(format!("logseq/.recycle/{candidate}"))
    })();
    let cleanup = fs::remove_file(&temporary);
    let value = result?;
    cleanup?;
    sync_directory(&dir)?;
    Ok(value)
}
fn remove_source(root: &Path, path: &str, recycled: &str) -> Result<()> {
    let original = source(root, path, false)?;
    if !same_bytes(&original, &root.join(recycled))? {
        return Err(invalid("Source changed while moving to Trash; retry"));
    }
    fs::remove_file(&original)?;
    sync_directory(original.parent().unwrap())?;
    Ok(())
}
fn live(store: &FileStore, mut record: Record) -> Result<()> {
    record.state = "live".into();
    record.at = now(store)?;
    record.replica = replica()?;
    record.len = None;
    record.sha256 = None;
    record.recycled = None;
    write_record(&store.root, &record)
}
/// Called under the creation lock, only after complete initial bytes are published.
pub(crate) fn mark_created(store: &FileStore, path: &str) -> Result<()> {
    if let Some(record) = read_record(&store.root, path)?.filter(|r| r.state == "deleted") {
        live(store, record)?;
    }
    Ok(())
}

/// The bridge supplies its in-memory page index and opens the local file store
/// with its database path. Keep the index change inside the same library lock.
pub fn trash(store: &mut FileStore, index: &mut Archive, path: &str) -> Result<String> {
    flat_name(path)?;
    store.lock_library(LIBRARY_LOCK_WAIT)?;
    let result = (|| {
        if !path.starts_with("assets/") {
            let projection = store.sync_locked(path, None)?;
            if !projection.saved {
                return Err(invalid(projection.error));
            }
            store.read(path)?;
        }
        let original = source(&store.root, path, false)?;
        regular(&original)?;
        let recycled = recycle_copy(&store.root, path)?;
        let copy = store.root.join(&recycled);
        let len = regular(&copy)?.len();
        let sha256 = digest(&copy)?;
        let extra = read_record(&store.root, path)?
            .map(|r| r.extra)
            .unwrap_or_default();
        let record = Record {
            path: path.into(),
            state: "deleted".into(),
            at: now(store)?,
            replica: replica()?,
            len: Some(len),
            sha256: Some(sha256),
            recycled: Some(recycled.clone()),
            extra,
        };
        write_record(&store.root, &record)?;
        remove_source(&store.root, path, &recycled)?;
        if !path.starts_with("assets/") {
            index.remove_page(path)?;
        }
        Ok(recycled)
    })();
    let unlock = store.lock.unlock();
    let value = result?;
    unlock?;
    Ok(value)
}

fn named_copy(root: &Path, named: &str) -> Result<PathBuf> {
    let name = named
        .strip_prefix("logseq/.recycle/")
        .ok_or_else(|| invalid("Invalid recycled path"))?;
    if name.is_empty() || name.contains(['/', '\\']) || name == "." || name == ".." {
        return Err(invalid("Invalid recycled path"));
    }
    Ok(directory(root, "logseq/.recycle", false)?.join(name))
}
fn recycle_candidate(root: &Path, path: &str, named: Option<&str>) -> Result<PathBuf> {
    let dir = directory(root, "logseq/.recycle", false)?;
    if let Some(named) = named {
        let target = named_copy(root, named)?;
        match regular(&target) {
            Ok(_) => return Ok(target),
            Err(e)
                if e.downcast_ref::<std::io::Error>()
                    .is_some_and(|e| e.kind() == std::io::ErrorKind::NotFound) => {}
            Err(e) => return Err(e),
        }
    }
    let flat = flat_name(path)?;
    let flat_path = Path::new(&flat);
    let stem = flat_path.file_stem().unwrap().to_string_lossy();
    let extension = flat_path
        .extension()
        .map(|x| format!(".{}", x.to_string_lossy()))
        .unwrap_or_default();
    let mut candidates = Vec::new();
    for entry in fs::read_dir(dir)? {
        let entry = entry?;
        let name = entry.file_name().to_string_lossy().into_owned();
        let numbered = name
            .strip_prefix(&format!("{stem}."))
            .and_then(|rest| {
                if extension.is_empty() {
                    Some(rest)
                } else {
                    rest.strip_suffix(&extension)
                }
            })
            .is_some_and(|stamp| !stamp.is_empty() && stamp.bytes().all(|c| c.is_ascii_digit()));
        if name == flat || numbered {
            candidates.push((regular(&entry.path())?.modified()?, name, entry.path()));
        }
    }
    candidates.sort();
    candidates
        .pop()
        .map(|(_, _, path)| path)
        .ok_or_else(|| invalid("No recycled copy remains for this path"))
}
/// Explicit restoration never replaces an existing path. The shell re-indexes it.
pub fn restore(store: &FileStore, path: &str) -> Result<()> {
    flat_name(path)?;
    store.lock_library(LIBRARY_LOCK_WAIT)?;
    let result = (|| {
        let original = source(&store.root, path, true)?;
        match fs::symlink_metadata(&original) {
            Ok(_) => {
                return Err(invalid(
                    "Path already exists; restore refuses to overwrite it",
                ));
            }
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => {}
            Err(e) => return Err(e.into()),
        }
        let record = read_record(&store.root, path)?
            .filter(|r| r.state == "deleted")
            .ok_or_else(|| invalid("No deleted lifecycle record for this path"))?;
        let recycled = recycle_candidate(&store.root, path, record.recycled.as_deref())?;
        fs::hard_link(&recycled, &original)?;
        sync_directory(original.parent().unwrap())?;
        live(store, record)?;
        fs::remove_file(&recycled)?;
        sync_directory(recycled.parent().unwrap())?;
        Ok(())
    })();
    let unlock = store.lock.unlock();
    result?;
    unlock?;
    Ok(())
}
/// Keep a page the records say was deleted elsewhere but that has newer changes here
/// (the shell's "Keep this page"): the file stays where it is, a live record retires the
/// deletion on every machine, and the local conflict acknowledgement goes. Added by Fable
/// 2026-11-04 beside Sol's restore, which refuses an existing path by design.
pub fn keep(store: &FileStore, path: &str) -> Result<()> {
    flat_name(path)?;
    store.lock_library(LIBRARY_LOCK_WAIT)?;
    let result = (|| -> Result<()> {
        let original = source(&store.root, path, false)?;
        regular(&original)?;
        let record = read_record(&store.root, path)?
            .filter(|r| r.state == "deleted")
            .ok_or_else(|| invalid("No deleted lifecycle record for this path"))?;
        live(store, record)?;
        store.db.execute(
            "DELETE FROM file_lifecycle_conflicts WHERE root=?1 AND path=?2",
            params![store.key, path],
        )?;
        Ok(())
    })();
    let unlock = store.lock.unlock();
    result?;
    unlock?;
    Ok(())
}
fn records(root: &Path) -> Result<Vec<Record>> {
    let dir = match directory(root, "logseq/.leyline/lifecycle", false) {
        Ok(dir) => dir,
        Err(e)
            if e.downcast_ref::<std::io::Error>()
                .is_some_and(|e| e.kind() == std::io::ErrorKind::NotFound) =>
        {
            return Ok(Vec::new());
        }
        Err(e) => return Err(e),
    };
    let mut records = Vec::new();
    for entry in fs::read_dir(dir)? {
        let entry = entry?;
        if entry.path().extension().is_none_or(|e| e != "json") {
            continue;
        }
        let Some(record) = decode_record(&entry.path())? else {
            continue;
        };
        if entry.file_name() != format!("{}.json", flat_name(&record.path)?).as_str() {
            return Err(invalid("Lifecycle record path disagrees with its name"));
        }
        records.push(record);
    }
    records.sort_by(|a, b| a.path.cmp(&b.path));
    Ok(records)
}
/// Idempotent even across store reopen: conflict acknowledgements stay in the
/// local database and are invalidated by changes to either the record or bytes.
pub fn reconcile(store: &mut FileStore, index: &mut Archive) -> Result<Vec<LifecycleOutcome>> {
    store.lock_library(LIBRARY_LOCK_WAIT)?;
    let result = (|| -> Result<Vec<LifecycleOutcome>> {
        store.db.execute_batch("CREATE TABLE IF NOT EXISTS file_lifecycle_conflicts(root TEXT NOT NULL,path TEXT NOT NULL,record BLOB NOT NULL,sha256 TEXT NOT NULL,PRIMARY KEY(root,path))")?;
        let mut outcomes = Vec::new();
        for record in records(&store.root)? {
            let path = store.root.join(&record.path);
            if record.state == "live" || !path.try_exists()? {
                store.db.execute(
                    "DELETE FROM file_lifecycle_conflicts WHERE root=?1 AND path=?2",
                    params![store.key, record.path],
                )?;
                continue;
            }
            source(&store.root, &record.path, false)?;
            let meta = regular(&path)?;
            let hash = digest(&path)?;
            let at = seconds(store, &record.at)?;
            let mtime = meta
                .modified()?
                .duration_since(UNIX_EPOCH)
                .map(|x| x.as_secs() as i64)
                .unwrap_or(-1);
            if record.sha256.as_deref() == Some(&hash) || mtime <= at {
                let recycled = recycle_copy(&store.root, &record.path)?;
                // The decision applies to the version we hashed, not a newer
                // edit that arrived while publishing its recovery copy.
                let current = regular(&path)?;
                if crate::portable::identity(&meta) != crate::portable::identity(&current)
                    || meta.len() != current.len()
                {
                    return Err(invalid("Source changed while reconciling Trash; retry"));
                }
                remove_source(&store.root, &record.path, &recycled)?;
                if !record.path.starts_with("assets/") {
                    index.remove_page(&record.path)?;
                }
                store.db.execute(
                    "DELETE FROM file_lifecycle_conflicts WHERE root=?1 AND path=?2",
                    params![store.key, record.path],
                )?;
                outcomes.push(LifecycleOutcome::Removed { path: record.path });
            } else {
                let bytes = serde_json::to_vec(&record)?;
                let seen: Option<(Vec<u8>, String)> = store.db.query_row("SELECT record,sha256 FROM file_lifecycle_conflicts WHERE root=?1 AND path=?2", params![store.key, record.path], |r| Ok((r.get(0)?, r.get(1)?))).optional()?;
                if seen
                    .as_ref()
                    .is_some_and(|(old, digest)| old == &bytes && digest == &hash)
                {
                    continue;
                }
                store.db.execute("INSERT INTO file_lifecycle_conflicts(root,path,record,sha256) VALUES(?1,?2,?3,?4) ON CONFLICT(root,path) DO UPDATE SET record=excluded.record,sha256=excluded.sha256", params![store.key, record.path, bytes, hash])?;
                outcomes.push(LifecycleOutcome::Conflict {
                    path: record.path,
                    at: record.at,
                    replica: record.replica,
                });
            }
        }
        Ok(outcomes)
    })();
    let unlock = store.lock.unlock();
    let value = result?;
    unlock?;
    Ok(value)
}
/// Direct asset files only; source matching intentionally uses raw byte substrings.
pub fn unused_assets(store: &FileStore) -> Result<Vec<String>> {
    let dir = store.root.join("assets");
    if !dir.try_exists()? {
        return Ok(Vec::new());
    }
    directory(&store.root, "assets", false)?;
    let mut unused = Vec::new();
    for entry in fs::read_dir(dir)? {
        let entry = entry?;
        let meta = entry.file_type()?;
        if !meta.is_file() || meta.is_symlink() {
            continue;
        }
        let name = entry
            .file_name()
            .into_string()
            .map_err(|_| invalid("Asset filename is not Unicode"))?;
        unused.push(format!("assets/{name}"));
    }
    unused.sort();
    for folder in ["pages", "journals"] {
        if !store.root.join(folder).try_exists()? {
            continue;
        }
        let dir = directory(&store.root, folder, false)?;
        for entry in fs::read_dir(dir)? {
            let entry = entry?;
            if entry.path().extension().is_none_or(|e| e != "md") || !entry.file_type()?.is_file() {
                continue;
            }
            let bytes = fs::read(entry.path())?;
            unused.retain(|path| {
                !bytes
                    .windows(path.len())
                    .any(|window| window == path.as_bytes())
            });
        }
    }
    Ok(unused)
}
/// Deleted records whose named recovery copy is still available locally.
pub fn recycled(store: &FileStore) -> Result<Vec<(String, String)>> {
    let mut result = Vec::new();
    for record in records(&store.root)?
        .into_iter()
        .filter(|r| r.state == "deleted")
    {
        if let Some(named) = record.recycled {
            // Validate the path even for an untrusted record from a backup.
            let candidate = named_copy(&store.root, &named).and_then(|path| regular(&path));
            match candidate {
                Ok(_) => result.push((record.path, named)),
                Err(e)
                    if e.downcast_ref::<std::io::Error>()
                        .is_some_and(|e| e.kind() == std::io::ErrorKind::NotFound) => {}
                Err(e) => return Err(e),
            }
        }
    }
    Ok(result)
}

#[cfg(test)]
mod tests {
    use super::*;
    const PAGE: &str = "pages/Foo.md";
    const HELLO: &[u8] = b"- Hello\n";
    struct Fixture(PathBuf);
    impl Fixture {
        fn new() -> Self {
            let root =
                std::env::temp_dir().join(format!("leyline-lifecycle-{}", uuid::Uuid::new_v4()));
            fs::create_dir_all(root.join("pages")).unwrap();
            fs::write(root.join(PAGE), HELLO).unwrap();
            Self(root)
        }
        fn store(&self) -> FileStore {
            FileStore::open(&self.0, &self.0.join("files.sqlite"), None).unwrap()
        }
        fn index(&self) -> Archive {
            Archive::from_directory(&self.0).unwrap()
        }
        fn record(&self, path: &str) -> Record {
            read_record(&self.0, path).unwrap().unwrap()
        }
        fn put(&self, path: &str, bytes: &[u8], seconds: i64) {
            fs::write(self.0.join(path), bytes).unwrap();
            File::options()
                .write(true)
                .open(self.0.join(path))
                .unwrap()
                .set_times(
                    fs::FileTimes::new()
                        .set_modified(UNIX_EPOCH + std::time::Duration::from_secs(seconds as u64)),
                )
                .unwrap();
        }
        fn copies(&self) -> Vec<String> {
            let mut names: Vec<_> = fs::read_dir(self.0.join("logseq/.recycle"))
                .unwrap()
                .map(|e| e.unwrap().file_name().into_string().unwrap())
                .collect();
            names.sort();
            names
        }
    }
    impl Drop for Fixture {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.0);
        }
    }

    #[test]
    fn t1_trash_records_exact_bytes_and_removes_index_only() {
        let f = Fixture::new();
        let mut store = f.store();
        let mut index = f.index();
        let moved = trash(&mut store, &mut index, PAGE).unwrap();
        assert_eq!(moved, "logseq/.recycle/pages_Foo.md");
        assert!(!f.0.join(PAGE).exists());
        assert_eq!(fs::read(f.0.join(&moved)).unwrap(), HELLO);
        let record = f.record(PAGE);
        assert_eq!(record.state, "deleted");
        assert_eq!(record.len, Some(8));
        assert_eq!(record.sha256, Some(format!("{:x}", Sha256::digest(HELLO))));
        assert_eq!(record.recycled.as_deref(), Some(moved.as_str()));
        assert!(record.at.ends_with('Z'));
        assert_eq!(record.at.len(), 20);
        assert_eq!(record.replica, replica().unwrap());
        assert!(index.pages().unwrap().is_empty());
        assert_eq!(
            crate::files::recover(&f.0, &f.0.join("files.sqlite"), PAGE)
                .unwrap()
                .as_bytes(),
            HELLO
        );
        assert_eq!(recycled(&store).unwrap(), vec![(PAGE.into(), moved)]);
    }
    #[test]
    fn t2_resurrected_copies_dedupe_and_both_removal_rules_apply() {
        let f = Fixture::new();
        let mut store = f.store();
        let mut index = f.index();
        trash(&mut store, &mut index, PAGE).unwrap();
        let at = seconds(&store, &f.record(PAGE).at).unwrap();
        // The hand-derived rsync case, then independent probes of each OR arm.
        for (bytes, mtime) in [
            (HELLO, at - 3600),
            (HELLO, at + 3600),
            (b"- stale\n".as_slice(), at),
        ] {
            f.put(PAGE, bytes, mtime);
            index
                .replace_page(PAGE, bytes.to_vec(), &["resurrected-block".into()])
                .unwrap();
            assert_eq!(
                reconcile(&mut store, &mut index).unwrap(),
                vec![LifecycleOutcome::Removed { path: PAGE.into() }]
            );
            assert!(!f.0.join(PAGE).exists());
            assert!(index.pages().unwrap().is_empty());
            assert!(reconcile(&mut store, &mut index).unwrap().is_empty());
            if bytes == HELLO {
                assert_eq!(f.copies(), vec!["pages_Foo.md"]);
            }
        }
    }
    #[test]
    fn t3_newer_different_bytes_conflict_once_even_after_reopen() {
        let f = Fixture::new();
        let mut store = f.store();
        let mut index = f.index();
        trash(&mut store, &mut index, PAGE).unwrap();
        let record = f.record(PAGE);
        let at = seconds(&store, &record.at).unwrap();
        f.put(PAGE, b"- Hello world\n", at + 3600);
        let expected = vec![LifecycleOutcome::Conflict {
            path: PAGE.into(),
            at: record.at,
            replica: record.replica,
        }];
        assert_eq!(reconcile(&mut store, &mut index).unwrap(), expected);
        assert_eq!(fs::read(f.0.join(PAGE)).unwrap(), b"- Hello world\n");
        assert_eq!(f.copies(), vec!["pages_Foo.md"]);
        assert!(reconcile(&mut store, &mut index).unwrap().is_empty());
        drop(store);
        let mut store = f.store();
        assert!(reconcile(&mut store, &mut index).unwrap().is_empty());
        f.put(PAGE, b"- another offline edit\n", at + 3600);
        assert_eq!(reconcile(&mut store, &mut index).unwrap(), expected);
    }
    #[test]
    fn t4_restore_is_exact_live_and_never_overwrites() {
        let f = Fixture::new();
        let mut store = f.store();
        let mut index = f.index();
        trash(&mut store, &mut index, PAGE).unwrap();
        let mut record = f.record(PAGE);
        record
            .extra
            .insert("future".into(), serde_json::json!({"v": 7}));
        write_record(&f.0, &record).unwrap();
        restore(&store, PAGE).unwrap();
        assert_eq!(fs::read(f.0.join(PAGE)).unwrap(), HELLO);
        let record = f.record(PAGE);
        assert_eq!(record.state, "live");
        assert!(record.sha256.is_none());
        assert!(record.recycled.is_none());
        assert_eq!(record.extra["future"], serde_json::json!({"v": 7}));
        assert!(reconcile(&mut store, &mut index).unwrap().is_empty());
        assert!(restore(&store, PAGE).is_err());
        assert!(recycled(&store).unwrap().is_empty());
    }
    #[test]
    fn t5_synced_live_record_has_no_deletion_authority() {
        let f = Fixture::new();
        let mut store = f.store();
        let mut index = f.index();
        trash(&mut store, &mut index, PAGE).unwrap();
        fs::write(f.0.join(PAGE), HELLO).unwrap();
        // Author the transport result directly, independently of restore/live().
        let json = serde_json::json!({"path": PAGE, "state": "live", "at": "2099-01-01T00:00:00Z", "replica": "other"});
        fs::write(
            record_path(&f.0, PAGE, false).unwrap(),
            serde_json::to_vec(&json).unwrap(),
        )
        .unwrap();
        assert!(reconcile(&mut store, &mut index).unwrap().is_empty());
        assert_eq!(fs::read(f.0.join(PAGE)).unwrap(), HELLO);
    }
    #[test]
    fn t6_creation_clears_tombstone_but_retained_draft_still_refuses() {
        let f = Fixture::new();
        let mut store = f.store();
        let mut index = f.index();
        trash(&mut store, &mut index, PAGE).unwrap();
        assert!(
            store
                .create_empty_page(PAGE)
                .unwrap_err()
                .to_string()
                .contains("retained draft")
        );
        // Another replica has the synced record but no local draft for this path.
        let mut fresh = FileStore::open(&f.0, &f.0.join("fresh.sqlite"), None).unwrap();
        assert_eq!(fresh.create_empty_page(PAGE).unwrap(), "- \n");
        assert_eq!(f.record(PAGE).state, "live");
        assert!(reconcile(&mut fresh, &mut index).unwrap().is_empty());
        assert_eq!(fs::read(f.0.join(PAGE)).unwrap(), b"- \n");
    }
    #[test]
    fn t7_collision_preserves_both_and_restore_falls_back_to_newest() {
        let f = Fixture::new();
        let mut store = f.store();
        let mut index = f.index();
        let dir = directory(&f.0, "logseq/.recycle", true).unwrap();
        fs::write(dir.join("pages_Foo.md"), b"- Old\n").unwrap();
        let moved = trash(&mut store, &mut index, PAGE).unwrap();
        assert_ne!(moved, "logseq/.recycle/pages_Foo.md");
        let stamp = moved
            .strip_prefix("logseq/.recycle/pages_Foo.")
            .unwrap()
            .strip_suffix(".md")
            .unwrap();
        assert!(stamp.parse::<u64>().is_ok());
        assert_eq!(fs::read(dir.join("pages_Foo.md")).unwrap(), b"- Old\n");
        assert_eq!(fs::read(f.0.join(&moved)).unwrap(), HELLO);
        assert_eq!(f.record(PAGE).recycled, Some(moved.clone()));
        // Record's named file went missing, but another (newer) copy survives.
        let candidate = dir.join("pages_Foo.9999999999.md");
        fs::rename(f.0.join(&moved), &candidate).unwrap();
        File::options()
            .write(true)
            .open(&candidate)
            .unwrap()
            .set_times(
                fs::FileTimes::new()
                    .set_modified(UNIX_EPOCH + std::time::Duration::from_secs(4_000_000_000)),
            )
            .unwrap();
        assert!(recycled(&store).unwrap().is_empty());
        restore(&store, PAGE).unwrap();
        assert_eq!(fs::read(f.0.join(PAGE)).unwrap(), HELLO);
        assert_eq!(fs::read(dir.join("pages_Foo.md")).unwrap(), b"- Old\n");
    }
    #[test]
    fn t8_assets_use_raw_references_and_the_same_lifecycle() {
        let f = Fixture::new();
        let mut store = f.store();
        let mut index = f.index();
        fs::create_dir(f.0.join("assets")).unwrap();
        fs::create_dir(f.0.join("journals")).unwrap();
        for name in ["a.png", "b.png", "c.png"] {
            fs::write(f.0.join("assets").join(name), name.as_bytes()).unwrap();
        }
        fs::write(f.0.join("pages/P.md"), b"- ![a](../assets/a.png)\n").unwrap();
        fs::write(f.0.join("journals/2026_11_04.md"), b"- assets/b.png\n").unwrap();
        let dir = directory(&f.0, "logseq/.recycle", true).unwrap();
        fs::write(dir.join("pages_unused.md"), b"- assets/c.png\n").unwrap();
        assert_eq!(unused_assets(&store).unwrap(), vec!["assets/c.png"]);
        assert_eq!(
            trash(&mut store, &mut index, "assets/c.png").unwrap(),
            "logseq/.recycle/assets_c.png"
        );
        assert_eq!(f.record("assets/c.png").state, "deleted");
        assert_eq!(fs::read(dir.join("assets_c.png")).unwrap(), b"c.png");
        fs::write(f.0.join("assets/c.png"), b"c.png").unwrap();
        assert_eq!(
            reconcile(&mut store, &mut index).unwrap(),
            vec![LifecycleOutcome::Removed {
                path: "assets/c.png".into()
            }]
        );
        assert_eq!(index.pages().unwrap().len(), 1);
        assert!(unused_assets(&store).unwrap().is_empty());
    }
    #[test]
    fn t9_crlf_unicode_and_spaces_round_trip_byte_for_byte() {
        let f = Fixture::new();
        let mut store = f.store();
        let path = "pages/Café Notes.md";
        let bytes = b"- Hello\r\n\t- child\r\n";
        fs::write(f.0.join(path), bytes).unwrap();
        let mut index = f.index();
        assert_eq!(
            trash(&mut store, &mut index, path).unwrap(),
            "logseq/.recycle/pages_Café Notes.md"
        );
        assert_eq!(
            fs::read(f.0.join("logseq/.recycle/pages_Café Notes.md")).unwrap(),
            bytes
        );
        restore(&store, path).unwrap();
        assert_eq!(fs::read(f.0.join(path)).unwrap(), bytes);
    }
    #[test]
    fn t10_absent_and_unknown_records_do_nothing_and_paths_are_confined() {
        let f = Fixture::new();
        let mut store = f.store();
        let mut index = f.index();
        let record = Record {
            path: "journals/never.md".into(),
            state: "deleted".into(),
            at: "2026-11-04T19:00:00Z".into(),
            replica: "remote".into(),
            len: Some(8),
            sha256: Some(format!("{:x}", Sha256::digest(HELLO))),
            recycled: Some("logseq/.recycle/journals_never.md".into()),
            extra: BTreeMap::new(),
        };
        write_record(&f.0, &record).unwrap();
        assert!(reconcile(&mut store, &mut index).unwrap().is_empty());
        assert!(!f.0.join("journals").exists());
        let mut record = record;
        record.path = PAGE.into();
        record.state = "future".into();
        write_record(&f.0, &record).unwrap();
        assert!(reconcile(&mut store, &mut index).unwrap().is_empty());
        assert_eq!(fs::read(f.0.join(PAGE)).unwrap(), HELLO);
        for path in [
            "../outside",
            "pages/../outside.md",
            "assets/../../outside",
            "pages/..\\outside.md",
        ] {
            assert!(trash(&mut store, &mut index, path).is_err());
            assert!(restore(&store, path).is_err());
        }
        #[cfg(unix)]
        {
            let dir = directory(&f.0, "logseq/.recycle", true).unwrap();
            fs::remove_dir(&dir).unwrap();
            let outside = f.0.join("outside");
            fs::create_dir(&outside).unwrap();
            std::os::unix::fs::symlink(&outside, &dir).unwrap();
            assert!(trash(&mut store, &mut index, PAGE).is_err());
            assert!(fs::read_dir(outside).unwrap().next().is_none());
            assert_eq!(fs::read(f.0.join(PAGE)).unwrap(), HELLO);
        }
    }
}
