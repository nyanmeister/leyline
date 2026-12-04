use leyline::{archive::Archive, file_editor::FileEditor, markdown::SourcePage};
use std::fs;

#[test]
fn bare_heading_is_a_real_first_block_and_repairs_only_after_edit() {
    let root = std::env::temp_dir().join(format!("leyline-first-repair-{}", uuid::Uuid::new_v4()));
    fs::create_dir_all(root.join("pages")).unwrap();
    let original = "## Vanya 🙂\n- first\n- last\n  id:: 2fb62b62-13c8-45f1-88bf-2f12d581c27e\n";
    let path = root.join("pages/A.md");
    fs::write(&path, original).unwrap();
    let archive = Archive::from_directory(&root).unwrap();
    let blocks = archive.page_blocks("pages/A.md").unwrap();
    assert_eq!(blocks[0].text, "## Vanya 🙂");
    assert_eq!(blocks[0].ordinal, 0);
    assert_eq!(blocks[0].depth, 0);
    assert!(!blocks[0].id.is_empty());
    assert_eq!(archive.pre_block("pages/A.md").unwrap(), None);
    drop(archive);
    let db = root.join("state.sqlite");
    let mut e = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
    assert!(!e.is_pre_block());
    assert_eq!(e.text().unwrap(), "## Vanya 🙂");
    let ids = e.front.block_identities().unwrap();
    assert_eq!(e.id().unwrap(), ids[0]);
    assert!(e.flush().unwrap());
    assert_eq!(fs::read(&path).unwrap(), original.as_bytes());
    e.splice(3, 5, "Changed").unwrap();
    assert!(e.flush().unwrap());
    assert_eq!(
        fs::read_to_string(&path).unwrap(),
        original.replacen("## Vanya", "- ## Changed", 1)
    );
    assert_eq!(e.front.block_identities().unwrap(), ids);
    assert_eq!(e.id().unwrap(), ids[0]);
    drop(e);
    fs::remove_dir_all(root).unwrap();
}

#[test]
fn properties_alone_have_no_injected_block() {
    let original = "\u{feff}title:: X\r\ntags:: one, two\r\nalias:: Other\r\n";
    let parsed = SourcePage::parse(original.as_bytes().to_vec()).unwrap();
    assert!(parsed.blocks.is_empty());
    assert!(parsed.pre_block.is_none());
    assert_eq!(parsed.properties["title"], "X");
    assert_eq!(parsed.properties["tags"], "one, two");
    assert_eq!(parsed.properties["alias"], "Other");
    assert_eq!(parsed.covered_bytes(), original.as_bytes());
}

fn fixture(original: &str) -> (std::path::PathBuf, std::path::PathBuf) {
    let root = std::env::temp_dir().join(format!("leyline-repair-{}", uuid::Uuid::new_v4()));
    fs::create_dir_all(root.join("pages")).unwrap();
    fs::write(root.join("pages/A.md"), original).unwrap();
    let db = root.join("state.sqlite");
    (root, db)
}

#[test]
fn vanya_malformed_continuation_and_bullet_identities_survive_a_later_block_edit() {
    let original = "\u{feff}title:: Vanya\r\nalias:: Other\r\n\r\n## Vanya 🙂 God-Killer\r\n-*meta: This is a player character.*\r\n- *meta: This is a player character.*\r\n- Chosen\r\n  id:: 2fb62b62-13c8-45f1-88bf-2f12d581c27e\r\n";
    let p = SourcePage::parse(original.as_bytes().to_vec()).unwrap();
    assert_eq!(
        p.blocks[0].text,
        "## Vanya 🙂 God-Killer\r\n-*meta: This is a player character.*"
    );
    assert_eq!(p.blocks[1].text, "*meta: This is a player character.*");
    assert!(p.pre_block.is_none());
    assert_eq!(p.properties["title"], "Vanya");
    let (root, db) = fixture(original);
    let mut e = FileEditor::open(&root, &db, "pages/A.md", 2, original, None).unwrap();
    let ids = e.front.block_identities().unwrap();
    // Existing bullet IDs are attached to their original causal characters,
    // independent of the new ordinal, and explicit UUIDs are unmodified.
    let first_bullet = original.find("- *meta:").unwrap();
    let old_cursor = e
        .front
        .cursor(original[..first_bullet].chars().count())
        .unwrap();
    assert_eq!(ids[1], format!("source:10:pages/A.md:{old_cursor}"));
    assert_eq!(ids[2], "2fb62b62-13c8-45f1-88bf-2f12d581c27e");
    assert!(e.flush().unwrap());
    assert_eq!(
        fs::read(root.join("pages/A.md")).unwrap(),
        original.as_bytes()
    );
    e.splice(6, 0, " one").unwrap();
    assert!(e.flush().unwrap());
    let expected =
        original
            .replacen("## Vanya", "- ## Vanya", 1)
            .replacen("- Chosen", "- Chosen one", 1);
    assert_eq!(
        fs::read_to_string(root.join("pages/A.md")).unwrap(),
        expected
    );
    assert_eq!(e.front.block_identities().unwrap(), ids);
    assert_eq!(
        SourcePage::parse(expected.into_bytes()).unwrap().blocks[0].text,
        p.blocks[0].text
    );
    drop(e);
    fs::remove_dir_all(root).unwrap();
}

#[test]
fn first_block_supports_normal_split_indent_remove_and_undo() {
    use leyline::file_editor::Outdent;
    for (caret, expected) in [
        (0, "- \n- ## Heading\n- tail\n"),
        (3, "- ##\n- Heading\n- tail\n"),
        (10, "- ## Heading\n- \n- tail\n"),
    ] {
        let original = "## Heading\n- tail\n";
        let (root, db) = fixture(original);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
        let id = e.id().unwrap();
        // The first root has no preceding sibling; no-op Tab is not an edit.
        assert!(!e.indent_block(false, 0, Outdent::Logical).unwrap());
        assert_eq!(e.front.text().unwrap(), original);
        assert!(e.flush().unwrap());
        assert_eq!(
            fs::read(root.join("pages/A.md")).unwrap(),
            original.as_bytes()
        );
        e.split_block(caret, caret).unwrap();
        assert!(e.flush().unwrap());
        assert_eq!(e.front.text().unwrap(), expected);
        if caret == 0 {
            assert_eq!(e.id().unwrap(), id);
            assert!(e.indent_block(false, 0, Outdent::Logical).unwrap());
            assert!(e.flush().unwrap());
            assert_eq!(e.front.text().unwrap(), "- \n\t- ## Heading\n- tail\n");
            e.undo(false).unwrap();
        }
        e.undo(false).unwrap();
        assert!(e.flush().unwrap());
        assert_eq!(e.front.text().unwrap(), "- ## Heading\n- tail\n");
        assert_eq!(e.id().unwrap(), id);
        e.remove_run(None).unwrap();
        assert!(e.flush().unwrap());
        assert_eq!(e.front.text().unwrap(), "- tail\n");
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
}

#[test]
fn refused_first_edit_and_property_only_noops_do_not_write() {
    use leyline::files::FileStore;
    let original = "## 🙂 Heading\n- tail\n";
    let (root, db) = fixture(original);
    let mut e = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
    assert!(e.splice(4, 0, "bad surrogate").is_err());
    assert_eq!(e.front.text().unwrap(), original);
    e.splice(0, 0, "").unwrap();
    assert!(e.flush().unwrap());
    drop(e);
    assert_eq!(
        fs::read(root.join("pages/A.md")).unwrap(),
        original.as_bytes()
    );
    fs::remove_dir_all(root).unwrap();
    for original in [
        "title:: X\nalias:: Other\ntags:: Keep",
        "\u{feff}title:: X\r\ntags:: Keep\r\n\r\n",
        "title:: X\n- text\n",
    ] {
        let (root, db) = fixture(original);
        let mut store = FileStore::open(&root, &db, None).unwrap();
        assert!(store.sync("pages/A.md", None).unwrap().saved);
        assert!(store.sync("pages/A.md", None).unwrap().saved);
        assert_eq!(
            fs::read(root.join("pages/A.md")).unwrap(),
            original.as_bytes()
        );
        drop(store);
        fs::remove_dir_all(root).unwrap();
    }
}

#[test]
fn generated_preambles_repair_exactly_and_keep_properties_fences_and_ids() {
    let seed = std::env::var("LEYLINE_FUZZ_SEED")
        .map(|v| v.parse::<u64>().unwrap())
        .unwrap_or_else(|_| uuid::Uuid::new_v4().as_u128() as u64);
    eprintln!("first-block repair seed={seed}; replay with LEYLINE_FUZZ_SEED={seed}");
    let mut state = seed;
    for case in 0..128 {
        state = state.wrapping_add(0x9e3779b97f4a7c15);
        let bits = state ^ (state >> 29);
        let eol = if bits & 1 == 0 { "\n" } else { "\r\n" };
        let bom = if bits & 2 == 0 { "" } else { "\u{feff}" };
        let header = if bits & 4 == 0 {
            String::new()
        } else {
            format!("title:: Page {case}{eol}alias:: Other{eol}{eol}")
        };
        let heading = format!("## Heading β🙂 {case}{eol}");
        let malformed = if bits & 8 == 0 {
            String::new()
        } else {
            format!("-*meta: literal*{eol}")
        };
        let fence = if bits & 128 == 0 { "```" } else { "~~~~" };
        let unclosed = bits & 16 != 0 && bits & 256 != 0;
        let fenced = if bits & 16 == 0 {
            String::new()
        } else {
            let close = if unclosed {
                String::new()
            } else {
                format!("{fence}{eol}")
            };
            format!("{fence}md{eol}title:: literal{eol}- fenced{eol}{close}")
        };
        let interleaved = if bits & 32 == 0 {
            String::new()
        } else {
            format!("tags:: Keep{eol}")
        };
        let suffix = format!(
            "- first{eol}\t- child{eol}- last{}",
            if bits & 64 == 0 { eol } else { "" }
        );
        let original = format!("{bom}{header}{heading}{malformed}{fenced}{interleaved}{suffix}");
        let expected = if unclosed {
            format!("{bom}{header}- {heading}{malformed}{fenced}{interleaved}{suffix}")
        } else {
            format!("{bom}{header}{interleaved}- {heading}{malformed}{fenced}{suffix}")
        };
        let p = SourcePage::parse(original.as_bytes().to_vec()).unwrap();
        assert_eq!(
            p.covered_bytes(),
            original.as_bytes(),
            "seed={seed}, case={case}"
        );
        assert_eq!(p.blocks.len(), if unclosed { 1 } else { 4 });
        assert!(p.pre_block.is_none());
        let first_text = if unclosed {
            format!("{heading}{malformed}{fenced}{interleaved}{suffix}")
        } else {
            format!("{heading}{malformed}{fenced}")
        };
        assert_eq!(p.blocks[0].text, first_text.trim_end_matches(['\r', '\n']));
        let (root, db) = fixture(&original);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 0, &original, None).unwrap();
        let ids = e.front.block_identities().unwrap();
        assert!(e.flush().unwrap());
        assert_eq!(
            fs::read(root.join("pages/A.md")).unwrap(),
            original.as_bytes()
        );
        e.splice(3, 7, "Changed").unwrap();
        assert!(e.flush().unwrap());
        let expected = expected.replacen("Heading", "Changed", 1);
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            expected,
            "seed={seed}, case={case}, original={original:?}"
        );
        assert_eq!(e.front.block_identities().unwrap(), ids);
        let repaired = SourcePage::parse(expected.as_bytes().to_vec()).unwrap();
        assert_eq!(repaired.covered_bytes(), expected.as_bytes());
        assert_eq!(repaired.properties, p.properties);
        assert_eq!(repaired.blocks.len(), p.blocks.len());
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
}

#[test]
fn independent_first_repairs_merge_once_and_keep_historical_identities() {
    let original = "## Heading\n- later\n";
    let (root, db) = fixture(original);
    let mut a = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
    let mut b = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
    let ids = a.front.block_identities().unwrap();
    // Different causal heads must not produce independently inserted prefixes.
    let later = original.find("later").unwrap() + 5;
    b.front
        .splice(original[..later].chars().count(), 0, " foreign")
        .unwrap();
    a.splice(10, 0, " A").unwrap();
    b.splice(10, 0, " B").unwrap();
    let snapshots = [a.front.fork().save(), b.front.fork().save()];
    let mut merged = a.front.fork();
    for state in snapshots.iter().rev().chain(snapshots.iter()) {
        merged.merge(state).unwrap();
    }
    let text = merged.text().unwrap();
    assert!(text.starts_with("- ## Heading"), "{text:?}");
    assert_eq!(text.matches("- ## Heading").count(), 1);
    assert_eq!(text.matches(" A").count(), 1);
    assert_eq!(text.matches(" B").count(), 1);
    assert_eq!(text.matches(" foreign").count(), 1);
    assert_eq!(merged.block_identities().unwrap(), ids);
    a.front.merge(&snapshots[1]).unwrap();
    b.front.merge(&snapshots[0]).unwrap();
    assert!(a.flush().unwrap());
    assert!(b.flush().unwrap());
    assert!(a.flush().unwrap());
    assert_eq!(a.front.text().unwrap(), b.front.text().unwrap());
    assert_eq!(a.acknowledged_page().unwrap().1, ids);
    // Read saved heads while typing ahead: the repair alias must be historical.
    a.splice(3, 0, "new ").unwrap();
    assert_eq!(a.acknowledged_page().unwrap().1, ids);
    drop(a);
    drop(b);
    fs::remove_dir_all(root).unwrap();
}

#[test]
fn continuation_layout_offsets_and_interleaved_metadata_are_consistent_before_and_after_repair() {
    for original in [
        "## Heading\n  second 🙂 line\n- tail\n",
        "## Heading\ntags:: Keep\n  second 🙂 line\n- tail\n",
    ] {
        let p = SourcePage::parse(original.as_bytes().to_vec()).unwrap();
        assert_eq!(p.blocks[0].text, "## Heading\nsecond 🙂 line");
        let (root, db) = fixture(original);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
        assert_eq!(e.text().unwrap(), "## Heading\nsecond 🙂 line");
        e.splice(11, 6, "Changed").unwrap();
        assert_eq!(e.text().unwrap(), "## Heading\nChanged 🙂 line");
        assert!(e.flush().unwrap());
        let header = if original.contains("tags::") {
            "tags:: Keep\n"
        } else {
            ""
        };
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            format!("{header}- ## Heading\n  Changed 🙂 line\n- tail\n")
        );
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
}

#[test]
fn default_store_projection_repairs_pending_edits_but_never_a_view_or_external_rewrite() {
    use leyline::{file_doc::FileDoc, files::FileStore};
    let original = "## Heading\n- later\n";
    let (root, db) = fixture(original);
    let path = root.join("pages/A.md");
    let mut store = FileStore::open(&root, &db, None).unwrap();
    assert!(store.sync("pages/A.md", None).unwrap().saved);
    assert_eq!(fs::read(&path).unwrap(), original.as_bytes());
    let outside = "## Heading external\n- later\n";
    fs::write(&path, outside).unwrap();
    let projection = store.sync("pages/A.md", None).unwrap();
    assert_eq!(fs::read(&path).unwrap(), outside.as_bytes());
    let mut doc = FileDoc::load(&projection.state, &store.graph, "pages/A.md").unwrap();
    let ids = doc.block_identities().unwrap();
    let at = doc.text().unwrap().find("later").unwrap() + 5;
    doc.splice(at, 0, " edited").unwrap();
    let projection = store.sync("pages/A.md", Some(&doc.save())).unwrap();
    assert!(projection.saved);
    assert_eq!(
        fs::read_to_string(&path).unwrap(),
        "- ## Heading external\n- later edited\n"
    );
    let repaired = FileDoc::load(&projection.state, &store.graph, "pages/A.md").unwrap();
    assert_eq!(repaired.block_identities().unwrap(), ids);
    drop(store);
    fs::remove_dir_all(root).unwrap();
}

#[test]
fn a_removed_repair_is_repaired_again_on_the_next_edit() {
    let original = "## Heading\n- tail\n";
    let (root, db) = fixture(original);
    let mut e = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
    let ids = e.front.block_identities().unwrap();
    e.splice(10, 0, " A").unwrap();
    assert!(e.flush().unwrap());
    drop(e);
    let outside = "## Heading A\n- tail\n";
    fs::write(root.join("pages/A.md"), outside).unwrap();
    let mut e = FileEditor::open(&root, &db, "pages/A.md", 0, outside, None).unwrap();
    assert_eq!(e.front.block_identities().unwrap(), ids);
    assert!(e.flush().unwrap());
    assert_eq!(
        fs::read(root.join("pages/A.md")).unwrap(),
        outside.as_bytes()
    );
    e.splice(12, 0, " B").unwrap();
    assert!(e.flush().unwrap());
    assert_eq!(
        fs::read_to_string(root.join("pages/A.md")).unwrap(),
        "- ## Heading A B\n- tail\n"
    );
    assert_eq!(e.front.block_identities().unwrap(), ids);
    drop(e);
    fs::remove_dir_all(root).unwrap();
}

#[test]
fn a_new_header_precedes_the_repair_even_when_it_shares_the_original_insertion_gap() {
    use leyline::files::FileStore;
    let original = "\u{feff}```text\r\nalias:: fake\r\n```\r\ncustom:: keep\r\n- body\r\n";
    let (root, db) = fixture(original);
    let mut store = FileStore::open(&root, &db, None).unwrap();
    assert!(store.rename_page("pages/A.md", "A", "New").unwrap().saved);
    assert_eq!(
        fs::read_to_string(root.join("pages/A.md")).unwrap(),
        "\u{feff}title:: New\r\nalias:: [[A]]\r\ncustom:: keep\r\n- ```text\r\nalias:: fake\r\n```\r\n- body\r\n"
    );
    drop(store);
    fs::remove_dir_all(root).unwrap();
}

#[test]
fn bare_only_pages_and_unterminated_metadata_preserve_content_and_line_endings() {
    for (original, expected) in [
        ("## Heading", "- ## Changed"),
        ("\u{feff}## Heading\r\n", "\u{feff}- ## Changed\r\n"),
        (
            "## Heading\r\ntags:: Keep",
            "tags:: Keep\r\n- ## Changed\r\n",
        ),
    ] {
        let (root, db) = fixture(original);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
        let id = e.id().unwrap();
        e.splice(3, 7, "Changed").unwrap();
        assert!(e.flush().unwrap());
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            expected
        );
        assert_eq!(e.id().unwrap(), id);
        drop(e);
        let e = FileEditor::open(&root, &db, "pages/A.md", 0, expected, None).unwrap();
        assert_eq!(e.id().unwrap(), id);
        assert_eq!(e.text().unwrap(), "## Changed");
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
}

#[test]
fn an_open_first_block_follows_another_editors_repair_without_losing_its_anchor() {
    for flush_first in [true, false] {
        let original = "## Heading\n- later\n";
        let (root, db) = fixture(original);
        let mut first = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
        let mut later = FileEditor::open(&root, &db, "pages/A.md", 1, original, None).unwrap();
        let id = first.id().unwrap();
        later.splice(5, 0, " edited").unwrap();
        assert!(later.flush().unwrap());
        if flush_first {
            assert!(first.flush().unwrap());
        }
        assert_eq!(first.text().unwrap(), "## Heading");
        assert_eq!(first.id().unwrap(), id);
        first.split_block(10, 10).unwrap();
        assert!(first.flush().unwrap());
        assert_eq!(
            first.front.text().unwrap(),
            "- ## Heading\n- \n- later edited\n"
        );
        first.undo(false).unwrap();
        assert!(first.flush().unwrap());
        assert_eq!(first.id().unwrap(), id);
        assert_eq!(first.text().unwrap(), "## Heading");
        drop(first);
        drop(later);
        fs::remove_dir_all(root).unwrap();
    }
}
