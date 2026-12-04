//! Engine integration regressions: disposable source files, actual SQLite and
//! FileEditor's real save worker. No GUI, timing lottery or external fixture.
use crate::{
    file_editor::FileEditor,
    files::{self, FileStore},
};
use std::{fs, path::PathBuf};

const PAGE: &str = "pages/A.md";
const ORIGINAL: &str = "- original\n";
struct Graph {
    root: PathBuf,
    db: PathBuf,
}
impl Graph {
    fn new() -> Self {
        let root =
            std::env::temp_dir().join(format!("leyline-durability-{}", uuid::Uuid::new_v4()));
        fs::create_dir_all(root.join("pages")).unwrap();
        fs::write(root.join(PAGE), ORIGINAL).unwrap();
        Self {
            db: root.join("files.sqlite"),
            root,
        }
    }
    fn path(&self) -> PathBuf {
        self.root.join(PAGE)
    }
    fn editor(&self) -> FileEditor {
        FileEditor::open(&self.root, &self.db, PAGE, 0, ORIGINAL, None).unwrap()
    }
    fn draft(&self) -> String {
        files::recover(&self.root, &self.db, PAGE).unwrap()
    }
    fn pending(&self) -> bool {
        files::recovery_summary(&self.root, &self.db).unwrap()[0].pending
    }
    fn snapshots(&self) -> Vec<i64> {
        files::recovery_snapshots(&self.root, &self.db, PAGE).unwrap()
    }
    fn export(&self, id: i64) -> String {
        files::recover_snapshot(&self.root, &self.db, PAGE, id).unwrap()
    }
    fn rename_over(&self, bytes: &str) {
        let replacement = self.root.join("replacement");
        fs::write(&replacement, bytes).unwrap();
        #[cfg(unix)]
        {
            use std::os::unix::fs::MetadataExt;
            assert_ne!(
                fs::metadata(&replacement).unwrap().ino(),
                fs::metadata(self.path()).unwrap().ino()
            );
        }
        fs::rename(replacement, self.path()).unwrap();
    }
}
impl Drop for Graph {
    fn drop(&mut self) {
        fs::remove_dir_all(&self.root).unwrap();
    }
}

#[test]
fn rename_over_with_in_flight_splices_merges_both_sentences() {
    let g = Graph::new();
    let mut editor = g.editor();
    editor.splice(8, 0, "ABC").unwrap();
    g.rename_over("- original\n- external\n");
    editor.splice(11, 0, "DEF").unwrap();
    assert!(editor.flush().unwrap());
    // Hand derived: insert ABC then DEF after the eight letters of original;
    // the outside writer only appends a separate block.
    assert_eq!(
        fs::read_to_string(g.path()).unwrap(),
        "- originalABCDEF\n- external\n"
    );
    assert_eq!(g.draft(), "- originalABCDEF\n- external\n");
    assert!(g.snapshots().is_empty());
}

#[test]
fn stale_rename_over_retains_the_complete_pre_merge_draft_and_warns() {
    let g = Graph::new();
    let mut editor = g.editor();
    // The outside writer reads original before ABC is saved, then publishes
    // that stale copy as a new inode while DEF is still in flight.
    let replacement = g.root.join("replacement");
    fs::write(&replacement, "- original\n- external\n").unwrap();
    editor.splice(8, 0, "ABC").unwrap();
    assert!(editor.flush().unwrap());
    fs::rename(replacement, g.path()).unwrap();
    editor.splice(11, 0, "DEF").unwrap();
    assert!(editor.flush().unwrap());
    let ids = g.snapshots();
    assert_eq!(
        ids.len(),
        1,
        "outside deletion must surface a protected recovery entry"
    );
    assert_eq!(
        files::recovery_summary(&g.root, &g.db).unwrap()[0].recovery_snapshot,
        Some(ids[0])
    );
    assert_eq!(g.export(ids[0]), "- originalABCDEF\n");
    assert!(
        editor
            .status
            .contains(&format!("Recovery snapshot {}", ids[0])),
        "{}",
        editor.status
    );
    // A second flush/poll must not clear the warning or duplicate the snapshot.
    assert!(editor.flush().unwrap());
    editor.poll().unwrap();
    assert!(
        editor.status.contains("Recovery snapshot"),
        "{}",
        editor.status
    );
    assert_eq!(g.snapshots(), ids);
    drop(editor);
    files::set_recovery_limit(&g.db, 1).unwrap();
    let mut store = FileStore::open(&g.root, &g.db, None).unwrap();
    assert!(
        store
            .sync(PAGE, None)
            .unwrap()
            .warning
            .contains("Recovery snapshot")
    );
    // Protected snapshots are not part of rolling pre-write backup pruning.
    let loaded = store.sync(PAGE, None).unwrap();
    let mut local = crate::file_doc::FileDoc::load(&loaded.state, &store.graph, PAGE).unwrap();
    for _ in 0..3 {
        local.splice(2, 0, "new ").unwrap();
        assert!(store.sync(PAGE, Some(&local.save())).unwrap().saved);
    }
    assert_eq!(
        files::recovery_summary(&g.root, &g.db).unwrap()[0].backups,
        1
    );
    assert_eq!(g.export(ids[0]), "- originalABCDEF\n");
    // Idle retries must not cause durable writes just to repeat the warning.
    let observer = rusqlite::Connection::open(&g.db).unwrap();
    let version = || {
        observer
            .query_row("PRAGMA data_version", [], |r| r.get::<_, i64>(0))
            .unwrap()
    };
    let before = version();
    for _ in 0..20 {
        assert!(
            store
                .sync(PAGE, None)
                .unwrap()
                .warning
                .contains("Recovery snapshot")
        );
    }
    assert_eq!(version(), before);
    assert_eq!(g.snapshots(), ids);
    assert!(files::recover_snapshot(&g.root, &g.db, "pages/Other.md", ids[0]).is_err());
    assert!(files::recover_snapshot(&g.root, &g.db, PAGE, ids[0] + 1).is_err());
}

#[cfg(unix)]
fn unavailable_window(kind: &str) {
    use std::os::unix::fs::{PermissionsExt, symlink};
    let g = Graph::new();
    let path = g.path();
    let parked = g.root.join("parked");
    let target = g.root.join("symlink-target");
    fs::write(&target, "- untouched\n").unwrap();
    let mut editor = g.editor();
    editor.splice(8, 0, "ABC").unwrap();
    if kind == "chmod" {
        fs::set_permissions(&path, fs::Permissions::from_mode(0o0)).unwrap();
        assert_eq!(
            fs::read(&path).unwrap_err().kind(),
            std::io::ErrorKind::PermissionDenied,
            "chmod regression requires an unprivileged test process"
        );
    } else {
        fs::rename(&path, &parked).unwrap();
        if kind == "directory" {
            fs::create_dir(&path).unwrap();
        } else {
            symlink(&target, &path).unwrap();
        }
    }
    assert!(!editor.flush().unwrap());
    assert!(editor.status.contains("Draft saved; source unavailable"));
    assert_eq!(g.draft(), "- originalABC\n");
    assert!(g.pending());
    editor.splice(11, 0, "DEF").unwrap();
    assert!(!editor.flush().unwrap());
    assert_eq!(g.draft(), "- originalABCDEF\n");
    // Repeated unavailable scans must not write/claim saved or erase a draft.
    let mut retry = FileStore::open(&g.root, &g.db, None).unwrap();
    for _ in 0..3 {
        assert!(!retry.sync(PAGE, None).unwrap().saved);
    }
    assert_eq!(fs::read_to_string(&target).unwrap(), "- untouched\n");
    if kind == "chmod" {
        fs::set_permissions(&path, fs::Permissions::from_mode(0o600)).unwrap();
    } else {
        if kind == "directory" {
            fs::remove_dir(&path).unwrap();
        } else {
            fs::remove_file(&path).unwrap();
        }
        fs::rename(parked, &path).unwrap();
    }
    // This is a scan without any fresh edit: the old bug falsely returned Saved
    // here, leaving both ABC and DEF absent. Exercise the actual worker too.
    assert!(editor.flush().unwrap());
    assert_eq!(fs::read_to_string(&path).unwrap(), "- originalABCDEF\n");
    editor.splice(14, 0, "GHI").unwrap();
    assert!(editor.flush().unwrap());
    assert_eq!(fs::read_to_string(&path).unwrap(), "- originalABCDEFGHI\n");
    assert_eq!(g.draft(), "- originalABCDEFGHI\n");
    assert!(!g.pending());
    assert_eq!(fs::read_to_string(target).unwrap(), "- untouched\n");
}
#[cfg(unix)]
#[test]
fn directory_window_retains_typing_and_retries_without_new_edits() {
    unavailable_window("directory");
}
#[cfg(unix)]
#[test]
fn symlink_window_retains_typing_without_touching_target() {
    unavailable_window("symlink");
}
#[cfg(unix)]
#[test]
fn chmod_000_window_retains_typing_and_retries_without_new_edits() {
    unavailable_window("chmod");
}

#[test]
fn reopened_store_retries_an_unavailable_draft_without_incoming_edits() {
    let g = Graph::new();
    let mut editor = g.editor();
    let parked = g.root.join("parked");
    fs::rename(g.path(), &parked).unwrap();
    editor.splice(8, 0, "ABC").unwrap();
    assert!(!editor.flush().unwrap());
    drop(editor);
    assert_eq!(g.draft(), "- originalABC\n");
    fs::rename(parked, g.path()).unwrap();
    let mut store = FileStore::open(&g.root, &g.db, None).unwrap();
    assert!(store.sync(PAGE, None).unwrap().saved);
    assert_eq!(fs::read_to_string(g.path()).unwrap(), "- originalABC\n");
    assert!(!g.pending());
}

#[test]
fn crlf_normalization_does_not_create_a_recovery_warning() {
    let g = Graph::new();
    let mut editor = g.editor();
    editor.splice(8, 0, "ABC").unwrap();
    g.rename_over("- original\r\n");
    assert!(editor.flush().unwrap());
    assert_eq!(fs::read_to_string(g.path()).unwrap(), "- originalABC\r\n");
    assert!(g.snapshots().is_empty());
    assert_eq!(editor.status, "Saved");
}

#[cfg(unix)]
#[test]
fn unwritable_parent_is_retried_when_only_directory_permissions_change() {
    use std::os::unix::fs::PermissionsExt;
    let g = Graph::new();
    let parent = g.root.join("pages");
    let mut editor = g.editor();
    fs::set_permissions(&parent, fs::Permissions::from_mode(0o500)).unwrap();
    editor.splice(8, 0, "ABC").unwrap();
    let blocked = editor.flush();
    // Restore before assertions so any failure can clean up the disposable graph.
    fs::set_permissions(&parent, fs::Permissions::from_mode(0o700)).unwrap();
    assert!(!blocked.unwrap());
    assert_eq!(g.draft(), "- originalABC\n");
    assert!(editor.flush().unwrap());
    assert_eq!(fs::read_to_string(g.path()).unwrap(), "- originalABC\n");
    // Test the None-incoming poll path as well as the editor flush path.
    let mut store = FileStore::open(&g.root, &g.db, None).unwrap();
    let initial = store.sync(PAGE, None).unwrap();
    let mut doc = crate::file_doc::FileDoc::load(&initial.state, &store.graph, PAGE).unwrap();
    doc.splice(13, 0, "DEF").unwrap();
    fs::set_permissions(&parent, fs::Permissions::from_mode(0o500)).unwrap();
    let blocked = store.sync(PAGE, Some(&doc.save()));
    let observer = rusqlite::Connection::open(&g.db).unwrap();
    let version = || {
        observer
            .query_row("PRAGMA data_version", [], |r| r.get::<_, i64>(0))
            .unwrap()
    };
    let before = version();
    let retries: Vec<_> = (0..20).map(|_| store.sync(PAGE, None)).collect();
    let after = version();
    fs::set_permissions(&parent, fs::Permissions::from_mode(0o700)).unwrap();
    for retry in retries {
        assert!(!retry.unwrap().saved);
    }
    assert_eq!(
        before, after,
        "unchanged failed retries must not commit or add backups"
    );
    assert!(!blocked.unwrap().saved);
    assert!(store.sync(PAGE, None).unwrap().saved);
    assert_eq!(fs::read_to_string(g.path()).unwrap(), "- originalABCDEF\n");
}

#[test]
fn pre_upgrade_recovery_inspection_does_not_require_a_schema_write() {
    let g = Graph::new();
    drop(FileStore::open(&g.root, &g.db, None).unwrap());
    let db = rusqlite::Connection::open(&g.db).unwrap();
    db.execute_batch("DROP TABLE file_retained").unwrap();
    assert!(files::recovery_summary(&g.root, &g.db).unwrap().is_empty());
    assert!(g.snapshots().is_empty());
    let exists: bool = db
        .query_row(
            "SELECT EXISTS(SELECT 1 FROM sqlite_master WHERE name='file_retained')",
            [],
            |r| r.get(0),
        )
        .unwrap();
    assert!(
        !exists,
        "read-only recovery inspection must not migrate storage"
    );
}

#[test]
fn correcting_an_outside_uuid_collision_keeps_the_pre_write_backup() {
    let g = Graph::new();
    let other = g.root.join("pages/B.md");
    let id = "6987e31a-b962-425a-ad5d-35200975c732";
    fs::write(&other, format!("- other\n  id:: {id}\n")).unwrap();
    let mut editor = g.editor();
    editor.splice(8, 0, &format!("\nid:: {id}")).unwrap();
    assert!(!editor.flush().unwrap());
    // This draft becomes valid without another splice to A. Its retry must
    // still have a pre-write copy of A, even though preparation is unchanged.
    fs::remove_file(other).unwrap();
    assert!(editor.flush().unwrap());
    let db = rusqlite::Connection::open(&g.db).unwrap();
    let backup: Vec<u8> = db
        .query_row(
            "SELECT bytes FROM file_recovery ORDER BY id DESC LIMIT 1",
            [],
            |r| r.get(0),
        )
        .unwrap();
    assert_eq!(backup, b"- original\n");
}
