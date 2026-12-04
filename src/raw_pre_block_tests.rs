//! Actual editor/SQLite/source boundaries for the Advanced raw preamble editor.
//! Expected source literals are hand-derived; no parser/serializer oracle.
use crate::{archive::Archive, file_editor::FileEditor, files};
use std::{fs, path::PathBuf};

const PAGE: &str = "pages/A.md";
struct Graph {
    root: PathBuf,
    db: PathBuf,
}
impl Graph {
    fn new(source: &str) -> Self {
        let root =
            std::env::temp_dir().join(format!("leyline-raw-pre-block-{}", uuid::Uuid::new_v4()));
        fs::create_dir_all(root.join("pages")).unwrap();
        fs::write(root.join(PAGE), source).unwrap();
        Self {
            db: root.join("files.sqlite"),
            root,
        }
    }
    fn path(&self) -> PathBuf {
        self.root.join(PAGE)
    }
    fn editor(&self, source: &str) -> FileEditor {
        FileEditor::open_pre_block(&self.root, &self.db, PAGE, source, None).unwrap()
    }
    fn source(&self) -> String {
        fs::read_to_string(self.path()).unwrap()
    }
    fn draft(&self) -> String {
        files::recover(&self.root, &self.db, PAGE).unwrap()
    }
    fn rename_over(&self, source: &str) {
        let replacement = self.root.join("replacement.md");
        fs::write(&replacement, source).unwrap();
        fs::rename(&replacement, self.path()).unwrap();
    }
}
impl Drop for Graph {
    fn drop(&mut self) {
        fs::remove_dir_all(&self.root).unwrap();
    }
}

#[test]
fn raw_pre_block_properties_only_preserves_bom_crlf_and_unicode_offsets() {
    let original = "\u{feff}title:: Ω🙂\r\ntags:: old\r\n\r\n- first\r\n\t- child";
    let g = Graph::new(original);
    let mut e = g.editor(original);
    assert_eq!(e.text().unwrap(), "title:: Ω🙂\ntags:: old\n\n");
    assert!(e.splice(10, 0, "bad").is_err()); // Between the emoji's UTF-16 surrogates.
    e.splice(8, 1, "雪").unwrap();
    e.splice(19, 3, "new").unwrap();
    assert!(e.flush().unwrap());
    let expected = "\u{feff}title:: 雪🙂\r\ntags:: new\r\n\r\n- first\r\n\t- child";
    assert_eq!(g.source(), expected);
    drop(e);
    assert_eq!(g.draft(), expected);
    let e = g.editor(expected);
    assert_eq!(e.text().unwrap(), "title:: 雪🙂\ntags:: new\n\n");
}

#[test]
fn raw_pre_block_heading_prose_and_interleaved_properties_are_one_region() {
    let original = "\n## A\n\nProse\ncustom:: keep\n- first\n";
    let g = Graph::new(original);
    let mut e = g.editor(original);
    assert_eq!(e.text().unwrap(), "\n## A\n\nProse\ncustom:: keep\n");
    e.splice(4, 1, "B").unwrap();
    // Replace across the old hidden-property boundary in one causal splice.
    // Prose + newline + custom:: keep + newline = 5 + 1 + 13 + 1.
    e.splice(7, 20, "New prose\ntags:: two").unwrap();
    assert!(e.flush().unwrap());
    let expected = "\n## B\n\nNew prose\ntags:: two\n- first\n";
    assert_eq!(g.source(), expected);
    e.undo(false).unwrap();
    assert!(e.flush().unwrap());
    assert_eq!(g.source(), "\n## B\n\nProse\ncustom:: keep\n- first\n");
}

#[test]
fn raw_pre_block_empty_and_bulletless_pages_can_create_or_edit_metadata() {
    for (original, at, delete, insert, expected) in [
        ("", 0, 0, "title:: New", "title:: New"),
        ("\u{feff}", 0, 0, "title:: New", "\u{feff}title:: New"),
        ("title:: Old", 8, 3, "New", "title:: New"),
        ("Just prose", 5, 5, "text", "Just text"),
    ] {
        let g = Graph::new(original);
        let mut e = g.editor(original);
        e.splice(at, delete, insert).unwrap();
        assert!(e.flush().unwrap());
        assert_eq!(g.source(), expected);
        assert_eq!(g.draft(), expected);
    }
}

#[test]
fn raw_pre_block_noop_or_create_then_erase_does_not_rewrite_source() {
    for original in [
        "",
        "- first\n",
        "\u{feff}- first\r\n",
        "\n\n- first",
        "title:: X\n- first\n",
    ] {
        let g = Graph::new(original);
        let before = fs::metadata(g.path()).unwrap();
        let mut e = g.editor(original);
        e.save();
        assert!(e.flush().unwrap());
        if e.text().unwrap().is_empty() {
            e.splice(0, 0, "title:: Temporary").unwrap();
            let length = e.text().unwrap().encode_utf16().count();
            e.splice(0, length, "").unwrap();
            assert_eq!(e.text().unwrap(), "");
            assert!(e.flush().unwrap());
        }
        drop(e);
        assert_eq!(g.source(), original);
        let after = fs::metadata(g.path()).unwrap();
        assert_eq!(before.modified().unwrap(), after.modified().unwrap());
        #[cfg(unix)]
        {
            use std::os::unix::fs::MetadataExt;
            assert_eq!(before.ino(), after.ino());
        }
        assert!(
            files::recovery_snapshots(&g.root, &g.db, PAGE)
                .unwrap()
                .is_empty()
        );
    }
}

#[test]
fn raw_pre_block_bullet_editor_keeps_its_identity_and_content() {
    let original = "- first 🙂\n\t- child\n- last\n";
    let g = Graph::new(original);
    let mut bullet = FileEditor::open(&g.root, &g.db, PAGE, 0, original, None).unwrap();
    let id = bullet.id().unwrap();
    let ids = bullet.front.block_identities().unwrap();
    let mut metadata = g.editor(original);
    metadata.splice(0, 0, "title:: A\n").unwrap();
    assert!(metadata.flush().unwrap());
    assert!(bullet.flush().unwrap());
    assert_eq!(bullet.id().unwrap(), id);
    assert_eq!(bullet.text().unwrap(), "first 🙂");
    assert_eq!(bullet.front.block_identities().unwrap(), ids);
    assert_eq!(metadata.acknowledged_page().unwrap().1, ids);
    assert_eq!(g.source(), "title:: A\n- first 🙂\n\t- child\n- last\n");
}

#[test]
fn raw_pre_block_creation_typing_is_one_undo_group_including_separator() {
    let original = "- first\n";
    let g = Graph::new(original);
    let mut e = g.editor(original);
    e.splice(0, 0, "A").unwrap();
    e.splice(1, 0, "B").unwrap();
    e.splice(2, 0, "C").unwrap();
    assert_eq!(e.text().unwrap(), "ABC\n");
    assert!(e.flush().unwrap());
    e.undo(false).unwrap();
    assert!(e.flush().unwrap());
    assert_eq!(g.source(), original);
    assert_eq!(e.text().unwrap(), "");
    e.undo(true).unwrap();
    assert!(e.flush().unwrap());
    assert_eq!(g.source(), "ABC\n- first\n");
}

#[test]
fn raw_pre_block_poll_maps_selection_without_local_edits_or_history() {
    use std::{
        thread,
        time::{Duration, Instant},
    };
    let original = "title:: A🙂Z\n- first\n";
    let g = Graph::new(original);
    let mut e = g.editor(original);
    assert!(e.flush().unwrap());
    fs::write(g.path(), "title:: 外 A🙂Z\n- first\n").unwrap();
    let deadline = Instant::now() + Duration::from_secs(5);
    loop {
        let update = e.poll_selection(11, 12).unwrap();
        if update.changed {
            assert_eq!(update.text, "title:: 外 A🙂Z\n");
            assert_eq!((update.caret, update.selection), (13, 14));
            break;
        }
        assert!(Instant::now() < deadline, "no outside update");
        thread::sleep(Duration::from_millis(20));
    }
    let heads = e.front.doc.get_heads();
    for _ in 0..4 {
        let update = e.poll_selection(13, 14).unwrap();
        assert!(!update.changed);
        assert_eq!((update.caret, update.selection), (13, 14));
    }
    assert_eq!(e.front.doc.get_heads(), heads);
    assert!(e.undo(false).unwrap().is_none());
    assert_eq!(e.front.doc.get_heads(), heads);
}

#[test]
fn raw_pre_block_concurrent_creation_and_offline_bullet_edit_converge() {
    let original = "- first\n- second\n";
    let g = Graph::new(original);
    let mut a = g.editor(original);
    let mut b = g.editor(original);
    let ids = a.front.block_identities().unwrap();
    let mut offline = a.front.fork();
    a.splice(0, 0, "title:: A").unwrap();
    b.splice(0, 0, "tags:: b").unwrap();
    offline.splice(7, 0, " THIRD").unwrap();
    let a_state = a.front.save();
    let b_state = b.front.save();
    let c_state = offline.save();
    for state in [&c_state, &b_state, &c_state] {
        a.front.merge(state).unwrap();
    }
    for state in [&a_state, &c_state, &a_state] {
        b.front.merge(state).unwrap();
    }
    for state in [&b_state, &a_state, &b_state] {
        offline.merge(state).unwrap();
    }
    let expected = a.front.text().unwrap();
    // Concurrent insertion order is actor-dependent; whole insertion runs stay
    // intact. These are the two hand-derived legal byte sequences.
    assert!(
        expected == "title:: A\ntags:: b\n- first THIRD\n- second\n"
            || expected == "tags:: b\ntitle:: A\n- first THIRD\n- second\n",
        "{expected:?}"
    );
    assert_eq!(b.front.text().unwrap(), expected);
    assert_eq!(offline.text().unwrap(), expected);
    assert_eq!(a.front.block_identities().unwrap(), ids);
    assert!(a.flush().unwrap());
    assert!(b.flush().unwrap());
    assert_eq!(g.source(), expected);
    a.undo(false).unwrap();
    assert!(a.flush().unwrap());
    assert_eq!(g.source(), "tags:: b\n- first THIRD\n- second\n");
    assert_eq!(g.draft(), g.source());
}

#[test]
fn raw_pre_block_two_concurrent_property_editors_converge_and_undo_is_local() {
    let original = "title:: A\ntags:: b\n- first\n";
    let g = Graph::new(original);
    let mut a = g.editor(original);
    let mut b = g.editor(original);
    a.splice(8, 1, "Alpha").unwrap();
    b.splice(17, 1, "Beta").unwrap();
    let a_state = a.front.save();
    let b_state = b.front.save();
    for state in [&b_state, &a_state, &b_state] {
        a.front.merge(state).unwrap();
    }
    for state in [&a_state, &b_state, &a_state] {
        b.front.merge(state).unwrap();
    }
    let expected = "title:: Alpha\ntags:: Beta\n- first\n";
    assert_eq!(a.front.text().unwrap(), expected);
    assert_eq!(b.front.text().unwrap(), expected);
    assert!(a.flush().unwrap());
    assert!(b.flush().unwrap());
    assert_eq!(g.draft(), expected);
    a.undo(false).unwrap();
    assert!(a.flush().unwrap());
    assert_eq!(g.source(), "title:: A\ntags:: Beta\n- first\n");
}

#[test]
fn raw_pre_block_directory_window_retains_draft_and_retries_without_typing() {
    let original = "- first\n";
    let g = Graph::new(original);
    let mut e = g.editor(original);
    let held = g.root.join("held.md");
    fs::rename(g.path(), &held).unwrap();
    fs::create_dir(g.path()).unwrap();
    e.splice(0, 0, "title:: Durable\n## Raw").unwrap();
    assert!(!e.flush().unwrap());
    let expected = "title:: Durable\n## Raw\n- first\n";
    assert_eq!(g.draft(), expected);
    assert!(e.status.contains("Draft saved"), "{}", e.status);
    drop(e);
    fs::remove_dir(g.path()).unwrap();
    fs::rename(held, g.path()).unwrap();
    // A restarted ordinary retry store must honor persisted raw intent, too.
    let mut store = files::FileStore::open(&g.root, &g.db, None).unwrap();
    assert!(store.sync(PAGE, None).unwrap().saved);
    assert_eq!(g.source(), expected);
    drop(store);
    assert_eq!(g.draft(), expected);
    assert_eq!(
        g.editor(expected).text().unwrap(),
        "title:: Durable\n## Raw\n"
    );
}

#[test]
fn raw_pre_block_stale_rename_retains_snapshot_and_reports_removed_text() {
    let original = "title:: Old\n- first\n";
    let g = Graph::new(original);
    let mut e = g.editor(original);
    e.splice(8, 3, "New").unwrap();
    assert!(e.flush().unwrap());
    let expected = "title:: New\n- first\n";
    assert_eq!(g.source(), expected);
    g.rename_over(original);
    assert!(e.flush().unwrap());
    assert_eq!(g.source(), original);
    assert!(e.status.contains("Recovery snapshot"), "{}", e.status);
    let snapshots = files::recovery_snapshots(&g.root, &g.db, PAGE).unwrap();
    assert!(
        snapshots
            .iter()
            .any(|id| files::recover_snapshot(&g.root, &g.db, PAGE, *id).unwrap() == expected)
    );
}

#[test]
fn raw_pre_block_archive_accessor_is_explicit_and_preserves_raw_bytes() {
    for (source, raw) in [
        ("- first\n", ""),
        ("\u{feff}title:: A\r\n\r\n- first", "title:: A\r\n\r\n"),
        ("## A\nprose\n- first\n", "## A\nprose\n"),
    ] {
        let g = Graph::new(source);
        let archive = Archive::from_directory(&g.root).unwrap();
        assert_eq!(archive.raw_pre_block(PAGE).unwrap(), raw);
        assert_eq!(archive.pre_block(PAGE).unwrap(), None);
        assert!(archive.raw_pre_block("pages/missing.md").is_err());
        assert_eq!(g.source(), source);
    }
}

#[test]
fn raw_pre_block_default_store_preserves_raw_intent_but_normal_edits_still_repair() {
    let original = "- first\n";
    let g = Graph::new(original);
    let remote = Graph::new(original);
    let mut e = g.editor(original);
    let mut store = files::FileStore::open(&remote.root, &remote.db, Some(&e.front.graph)).unwrap();
    store.adopt(PAGE, &e.front.save()).unwrap();
    e.splice(0, 0, "## Raw heading").unwrap();
    let expected = "## Raw heading\n- first\n";
    let projection = store.sync(PAGE, Some(&e.front.save())).unwrap();
    assert!(projection.saved);
    assert_eq!(
        remote.source(),
        expected,
        "a relay or retrying store must retain explicit raw edits"
    );
    // A subsequent ordinary edit still repairs the missing first bullet. This
    // also exercises the non-GUI FileDoc -> FileStore path independently.
    let mut normal =
        crate::file_doc::FileDoc::load(&projection.state, &e.front.graph, PAGE).unwrap();
    normal.splice(7, 7, "Other").unwrap();
    assert!(store.sync(PAGE, Some(&normal.save())).unwrap().saved);
    assert_eq!(remote.source(), "- ## Raw Other\n- first\n");
}
