//! Page names are metadata, not filesystem identities. Change only the header;
//! body character identities and links through the old name remain intact.
use crate::{
    Result,
    archive::Archive,
    file_doc::FileDoc,
    files::FileStore,
    invalid,
    markdown::{Fences, SourcePage, alias_parts, aliases, property},
};
use std::path::Path;

/// Characters Windows refuses in a file name; `/` is Leyline's hierarchy
/// separator (stored as `___`), so it is the one left out.
const RESERVED_CHARACTERS: &[char] = &['<', '>', ':', '"', '\\', '|', '?', '*'];
/// Device names Windows reserves whatever the extension (case-insensitive).
const RESERVED_NAMES: &[&str] = &[
    "CON", "PRN", "AUX", "NUL", "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8",
    "COM9", "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9",
];

/// What any page name must satisfy, including titles that already exist in a
/// graph from before the Windows rules (so they can still be renamed away).
pub fn validate_existing_name(name: &str) -> Result<()> {
    if name.trim().is_empty()
        || name != name.trim()
        || name.chars().any(char::is_control)
        || name.contains("[[")
        || name.contains("]]")
    {
        return Err(invalid(
            "Use a nonempty page name without control characters or page-link brackets",
        ));
    }
    Ok(())
}

/// A new page name must be a valid file stem on every platform Leyline runs
/// on. Decided 2026-10-20: titles follow the Windows rules rather than being
/// encoded, so a graph reads the same from Linux and Windows.
pub fn validate_name(name: &str) -> Result<()> {
    validate_existing_name(name)?;
    if name.contains(RESERVED_CHARACTERS) {
        return Err(invalid(
            "Page names cannot contain < > : \" \\ | ? * (Windows file names refuse them)",
        ));
    }
    if name.ends_with('.') {
        return Err(invalid(
            "Page names cannot end with a dot (Windows drops it)",
        ));
    }
    if name.contains("___") {
        return Err(invalid(
            "Page names cannot contain ___, which Logseq filenames use for /",
        ));
    }
    let stem = name.replace('/', "___");
    if RESERVED_NAMES.iter().any(|r| r.eq_ignore_ascii_case(&stem)) {
        return Err(invalid(format!(
            "{name} is a reserved file name on Windows"
        )));
    }
    Ok(())
}

// Byte ranges: line start (after any BOM), value start, line end, next line.
// Both rename and alias edits ignore fenced examples and refuse duplicates.
fn header_property(
    source: &str,
    end: usize,
    key: &str,
) -> Result<Option<(usize, usize, usize, usize)>> {
    let bom = usize::from(source.starts_with('\u{feff}')) * 3;
    let mut offset = bom;
    let mut fences = Fences::default();
    let mut found = None;
    for raw in source[bom..end].split_inclusive('\n') {
        let line = raw.trim_end_matches(['\r', '\n']);
        if !fences.code(line)
            && let Some((candidate, _)) = property(line)
            && candidate == key
        {
            if found.is_some() {
                return Err(invalid(
                    "Repeated title/alias properties need review before editing",
                ));
            }
            let separator = line.find("::").unwrap() + 2;
            found = Some((
                offset,
                offset + separator,
                offset + line.len(),
                offset + raw.len(),
            ));
        }
        offset += raw.len();
    }
    Ok(found)
}

pub(crate) fn rename(doc: &mut FileDoc, old: &str, new: &str) -> Result<()> {
    validate_existing_name(old)?;
    validate_name(new)?;
    let source = doc.text()?;
    // Metadata can be interleaved with malformed leading text. Its lookup
    // needs the full historical header span, not the repaired block boundary.
    let parsed = SourcePage::parse_pre_block(source.as_bytes().to_vec())?;
    let filename = Path::new(&doc.page)
        .file_stem()
        .unwrap()
        .to_string_lossy()
        .replace("___", "/");
    let actual = parsed.properties.get("title").unwrap_or(&filename);
    if actual != old {
        return Err(invalid(
            "The page name changed externally; refresh before renaming",
        ));
    }
    if old == new {
        return Ok(());
    }
    let eol = if source.contains("\r\n") {
        "\r\n"
    } else {
        "\n"
    };
    let bom = usize::from(source.starts_with('\u{feff}')) * 3;
    let title = header_property(&source, parsed.preamble_end, "title")?;
    let alias = header_property(&source, parsed.preamble_end, "alias")?;
    let mut edits = Vec::new();
    let mut prefix = String::new();
    if let Some((_, start, end, _)) = title {
        edits.push((start, end, format!(" {new}")));
    } else {
        prefix.push_str(&format!("title:: {new}{eol}"));
    }
    let existing = parsed.properties.get("alias").map_or("", String::as_str);
    if !aliases(existing)
        .iter()
        .any(|name| name.to_lowercase() == old.to_lowercase())
    {
        let value = if existing.is_empty() {
            format!("[[{old}]]")
        } else {
            format!("{existing}, [[{old}]]")
        };
        if let Some((_, start, end, _)) = alias {
            edits.push((start, end, format!(" {value}")));
        } else {
            prefix.push_str(&format!("alias:: {value}{eol}"));
        }
    }
    if !prefix.is_empty() {
        edits.push((bom, bom, prefix));
    }
    edits.sort_by_key(|e| std::cmp::Reverse(e.0));
    for (start, end, text) in edits {
        doc.splice(
            source[..start].chars().count(),
            source[start..end].chars().count(),
            &text,
        )?;
    }
    SourcePage::parse(doc.text()?.into_bytes())?;
    Ok(())
}

/// Add an unclaimed name, save through the rename path, and refresh the index.
/// `archive` must be the caller's current snapshot of `root`, as for rename.
pub fn add_alias(
    archive: &mut Archive,
    root: &Path,
    database: &Path,
    path: &str,
    name: &str,
) -> Result<()> {
    validate_name(name)?;
    archive.page_aliases(path)?; // Validate existence/path before opening a store.
    if archive.find_page(name)?.is_some() {
        return Err(invalid("A page already uses that name or alias"));
    }
    save_alias(archive, root, database, path, name, false)
}

/// Remove a name (case-insensitively), dropping an empty alias property.
pub fn remove_alias(
    archive: &mut Archive,
    root: &Path,
    database: &Path,
    path: &str,
    name: &str,
) -> Result<()> {
    if !archive
        .page_aliases(path)?
        .iter()
        .any(|a| a.to_lowercase() == name.to_lowercase())
    {
        return Err(invalid("The page does not have that alias"));
    }
    save_alias(archive, root, database, path, name, true)
}

fn save_alias(
    archive: &mut Archive,
    root: &Path,
    database: &Path,
    path: &str,
    name: &str,
    remove: bool,
) -> Result<()> {
    let mut store = FileStore::open(root, database, None)?;
    let projection = store.edit_header(path, |doc| edit_alias(doc, name, remove))?;
    if !projection.saved {
        return Err(invalid(format!(
            "Alias edit retained as a local draft: {}",
            projection.error
        )));
    }
    let doc = FileDoc::load(&projection.state, &store.graph, path)?;
    archive.replace_page(path, doc.text()?.into_bytes(), &doc.block_identities()?)
}

fn edit_alias(doc: &mut FileDoc, name: &str, remove: bool) -> Result<()> {
    if !remove {
        validate_name(name)?;
    }
    let source = doc.text()?;
    // Metadata can be interleaved with malformed leading text. Its lookup
    // needs the full historical header span, not the repaired block boundary.
    let parsed = SourcePage::parse_pre_block(source.as_bytes().to_vec())?;
    let title = header_property(&source, parsed.preamble_end, "title")?;
    let alias = header_property(&source, parsed.preamble_end, "alias")?;
    let existing = parsed.properties.get("alias").map_or("", String::as_str);
    let matches = |candidate: &str| candidate.to_lowercase() == name.to_lowercase();
    let present = aliases(existing).iter().any(|a| matches(a));
    if remove && !present {
        return Err(invalid("The page does not have that alias"));
    }
    if !remove {
        let filename = Path::new(&doc.page)
            .file_stem()
            .unwrap()
            .to_string_lossy()
            .replace("___", "/");
        if present || matches(parsed.properties.get("title").unwrap_or(&filename)) {
            return Err(invalid("The page already uses that name or alias"));
        }
    }
    let eol = if source.contains("\r\n") {
        "\r\n"
    } else {
        "\n"
    };
    let (start, end, replacement) =
        if let Some((line_start, value_start, line_end, raw_end)) = alias {
            let raw = &source[value_start..line_end];
            let start = value_start + raw.len() - raw.trim_start().len();
            let end = value_start + raw.trim_end().len();
            if remove {
                let remaining: Vec<_> = alias_parts(existing)
                    .into_iter()
                    .filter(|part| !aliases(part).iter().any(|a| matches(a)))
                    .collect();
                let value = remaining.join(",");
                if aliases(&value).is_empty() {
                    (line_start, raw_end, String::new())
                } else {
                    (start, end, value.trim().to_owned())
                }
            } else if existing.is_empty() {
                // A blank value may have only whitespace, so start can exceed end.
                (
                    line_end,
                    line_end,
                    format!("{}[[{name}]]", if raw.is_empty() { " " } else { "" }),
                )
            } else {
                (end, end, format!(", [[{name}]]"))
            }
        } else {
            let at = title.map_or(usize::from(source.starts_with('\u{feff}')) * 3, |r| r.3);
            let separator = if at > 0 && !source[..at].ends_with(['\n', '\u{feff}']) {
                eol
            } else {
                ""
            };
            (at, at, format!("{separator}alias:: [[{name}]]{eol}"))
        };
    doc.splice(
        source[..start].chars().count(),
        source[start..end].chars().count(),
        &replacement,
    )?;
    SourcePage::parse(doc.text()?.into_bytes())?;
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::fs;

    fn alias_graph(source: &str) -> (std::path::PathBuf, std::path::PathBuf, Archive) {
        let root =
            std::env::temp_dir().join(format!("leyline-alias-edit-{}", uuid::Uuid::new_v4()));
        fs::create_dir_all(root.join("pages")).unwrap();
        fs::write(root.join("pages/A.md"), source).unwrap();
        let archive = Archive::from_directory(&root).unwrap();
        let db = root.join("files.sqlite");
        (root, db, archive)
    }

    #[test]
    fn alias_edits_preserve_exact_header_body_and_resolve_immediately() {
        for (original, added) in [
            (
                "\u{feff}title:: Council\r\ncustom:: keep  \r\n- north 🙂\r\n  - child\r\n",
                "\u{feff}title:: Council\r\nalias:: [[X]]\r\ncustom:: keep  \r\n- north 🙂\r\n  - child\r\n",
            ),
            (
                "\u{feff}```text\r\nalias:: fake\r\ntitle:: fake\r\n```\r\ncustom:: keep\r\n- body\r\n",
                "\u{feff}alias:: [[X]]\r\ncustom:: keep\r\n- ```text\r\nalias:: fake\r\ntitle:: fake\r\n```\r\n- body\r\n",
            ),
            ("title:: Council", "title:: Council\nalias:: [[X]]\n"),
            ("- body", "alias:: [[X]]\n- body"),
        ] {
            let (root, db, mut archive) = alias_graph(original);
            let mut store = FileStore::open(&root, &db, None).unwrap();
            let initial = store.sync("pages/A.md", None).unwrap();
            let initial_doc = FileDoc::load(&initial.state, &store.graph, "pages/A.md").unwrap();
            let ids = initial_doc.block_identities().unwrap();
            add_alias(&mut archive, &root, &db, "pages/A.md", "X").unwrap();
            assert_eq!(fs::read_to_string(root.join("pages/A.md")).unwrap(), added);
            assert_eq!(archive.source("pages/A.md").unwrap(), added);
            assert_eq!(archive.find_page("x").unwrap().unwrap().path, "pages/A.md");
            assert_eq!(archive.page_aliases("pages/A.md").unwrap(), ["X"]);
            assert_eq!(
                archive
                    .page_blocks("pages/A.md")
                    .unwrap()
                    .iter()
                    .map(|b| b.id.clone())
                    .collect::<Vec<_>>(),
                ids
            );
            remove_alias(&mut archive, &root, &db, "pages/A.md", "x").unwrap();
            // The header-only input gains a necessary line ending on insertion.
            let removed = if original == "title:: Council" {
                "title:: Council\n"
            } else if original.starts_with("\u{feff}```") {
                "\u{feff}custom:: keep\r\n- ```text\r\nalias:: fake\r\ntitle:: fake\r\n```\r\n- body\r\n"
            } else {
                original
            };
            assert_eq!(
                fs::read_to_string(root.join("pages/A.md")).unwrap(),
                removed
            );
            assert_eq!(archive.source("pages/A.md").unwrap(), removed);
            assert!(archive.find_page("X").unwrap().is_none());
            assert_eq!(
                archive
                    .page_blocks("pages/A.md")
                    .unwrap()
                    .iter()
                    .map(|b| b.id.clone())
                    .collect::<Vec<_>>(),
                ids
            );
            drop(store);
            fs::remove_dir_all(root).unwrap();
        }
    }

    #[test]
    fn alias_values_append_and_remove_without_rewriting_other_names() {
        for (original, added, removed) in [
            (
                "Title:: Council\nalias:: [[The Wise]], council  \n- body\n",
                "Title:: Council\nalias:: [[The Wise]], council, [[X]]  \n- body\n",
                "Title:: Council\nalias:: [[The Wise]], council  \n- body\n",
            ),
            (
                "title:: Council\nalias::\n- body\n",
                "title:: Council\nalias:: [[X]]\n- body\n",
                "title:: Council\n- body\n",
            ),
            (
                "alias::  \r\n- body\r\n",
                "alias::  [[X]]\r\n- body\r\n",
                "- body\r\n",
            ),
        ] {
            let (root, db, mut archive) = alias_graph(original);
            add_alias(&mut archive, &root, &db, "pages/A.md", "X").unwrap();
            assert_eq!(fs::read_to_string(root.join("pages/A.md")).unwrap(), added);
            remove_alias(&mut archive, &root, &db, "pages/A.md", "X").unwrap();
            assert_eq!(
                fs::read_to_string(root.join("pages/A.md")).unwrap(),
                removed
            );
            fs::remove_dir_all(root).unwrap();
        }
        for (name, expected) in [
            (
                "THE WISE",
                "Alias::  [[Other, 猫]], council  \r\n- body\r\n",
            ),
            ("Other, 猫", "Alias::  The Wise, council  \r\n- body\r\n"),
            (
                "council",
                "Alias::  The Wise, [[Other, 猫]]  \r\n- body\r\n",
            ),
        ] {
            let (root, db, mut archive) =
                alias_graph("Alias::  The Wise, [[Other, 猫]], council  \r\n- body\r\n");
            remove_alias(&mut archive, &root, &db, "pages/A.md", name).unwrap();
            assert_eq!(
                fs::read_to_string(root.join("pages/A.md")).unwrap(),
                expected
            );
            assert!(archive.find_page(name).unwrap().is_none());
            fs::remove_dir_all(root).unwrap();
        }
    }

    #[test]
    fn alias_collisions_and_invalid_requests_write_nothing() {
        let original = "title:: Council\nalias:: [[The Wise]]\n- body\n";
        let (root, db, _) = alias_graph(original);
        fs::write(
            root.join("pages/B.md"),
            "title:: Other Page\nalias:: Other Alias, ambiguous\n- B\n",
        )
        .unwrap();
        fs::write(root.join("pages/C.md"), "alias:: ambiguous\n- C\n").unwrap();
        let mut archive = Archive::from_directory(&root).unwrap();
        let before = archive.page_names().unwrap();
        for name in [
            "Council",
            "council",
            "the wise",
            "OTHER PAGE",
            "other alias",
            "ambiguous",
            "bad?",
            "[[X]]",
            "CON",
            " X",
        ] {
            assert!(
                add_alias(&mut archive, &root, &db, "pages/A.md", name).is_err(),
                "{name}"
            );
            assert_eq!(
                fs::read_to_string(root.join("pages/A.md")).unwrap(),
                original
            );
            assert_eq!(archive.page_names().unwrap(), before);
        }
        for path in ["pages/missing.md", "../A.md", "pages/../A.md"] {
            assert!(add_alias(&mut archive, &root, &db, path, "X").is_err());
            assert!(remove_alias(&mut archive, &root, &db, path, "The Wise").is_err());
        }
        assert!(remove_alias(&mut archive, &root, &db, "pages/A.md", "missing").is_err());
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            original
        );
        assert!(!db.exists());
        assert!(!root.join("logseq").exists());
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn alias_change_merges_pending_editor_text_and_stays_out_of_body_undo() {
        use crate::file_editor::FileEditor;
        let original = "title:: Council\r\n- north 🙂\r\n  - child\r\n";
        let (root, db, mut archive) = alias_graph(original);
        let mut editor = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
        let ids = editor.front.block_identities().unwrap();
        editor.splice(0, 0, "local ").unwrap();
        add_alias(&mut archive, &root, &db, "pages/A.md", "X").unwrap();
        assert!(editor.flush().unwrap());
        assert_eq!(
            editor.front.text().unwrap(),
            "title:: Council\r\nalias:: [[X]]\r\n- local north 🙂\r\n  - child\r\n"
        );
        assert_eq!(editor.front.block_identities().unwrap(), ids);
        editor.undo(false).unwrap();
        assert!(editor.flush().unwrap());
        assert_eq!(
            editor.front.text().unwrap(),
            "title:: Council\r\nalias:: [[X]]\r\n- north 🙂\r\n  - child\r\n"
        );
        remove_alias(&mut archive, &root, &db, "pages/A.md", "X").unwrap();
        assert!(editor.flush().unwrap());
        assert_eq!(editor.front.text().unwrap(), original);
        assert_eq!(editor.front.block_identities().unwrap(), ids);
        drop(editor);
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn alias_edits_reconcile_external_headers_and_ignore_fenced_properties() {
        let (root, db, mut archive) = alias_graph("- body\n");
        fs::write(
            root.join("pages/A.md"),
            "```\nalias:: fake\n```\ntitle:: External\nalias:: Present\n- external body\n",
        )
        .unwrap();
        add_alias(&mut archive, &root, &db, "pages/A.md", "X").unwrap();
        assert_eq!(
            archive.source("pages/A.md").unwrap(),
            "title:: External\nalias:: Present, [[X]]\n- ```\nalias:: fake\n```\n- external body\n"
        );
        // A stale archive must not allow an already-present source name.
        fs::write(
            root.join("pages/A.md"),
            "title:: Council\nalias:: Present, [[X]], New\n- external body\n",
        )
        .unwrap();
        let before = fs::read(root.join("pages/A.md")).unwrap();
        assert!(add_alias(&mut archive, &root, &db, "pages/A.md", "New").is_err());
        assert_eq!(fs::read(root.join("pages/A.md")).unwrap(), before);
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn generated_alias_headers_preserve_bytes_and_merge_offline_body_edits() {
        let seed = uuid::Uuid::new_v4().as_u128() as u64;
        let mut random = seed;
        for case in 0..64 {
            random ^= random << 13;
            random ^= random >> 7;
            random ^= random << 17;
            let bom = if random & 1 == 0 { "" } else { "\u{feff}" };
            let eol = if random & 2 == 0 { "\n" } else { "\r\n" };
            let title = if random & 4 == 0 {
                String::new()
            } else {
                format!("Title:: Council{eol}")
            };
            let value = if random & 8 == 0 {
                "[[Other, 猫]], λ"
            } else {
                "Other"
            };
            let prefix = format!("{bom}{title}Alias::  {value}  {eol}custom:: keep  {eol}");
            let source = format!("{prefix}- body 🙂{case}{eol}  - child");
            let mut doc = FileDoc::new("graph", "pages/A.md", &source).unwrap();
            let ids = doc.block_identities().unwrap();
            let mut remote = doc.fork();
            remote
                .splice(
                    source[..source.find("body").unwrap()].chars().count(),
                    0,
                    "offline ",
                )
                .unwrap();
            let remote_state = remote.save();
            edit_alias(&mut doc, "New, 名", false).unwrap();
            let added = format!(
                "{bom}{title}Alias::  {value}, [[New, 名]]  {eol}custom:: keep  {eol}- body 🙂{case}{eol}  - child"
            );
            assert_eq!(doc.text().unwrap(), added, "seed={seed},case={case}");
            let intermediate = doc.save();
            edit_alias(&mut doc, "new, 名", true).unwrap();
            assert_eq!(doc.text().unwrap(), source, "seed={seed},case={case}");
            let final_state = doc.save();
            // Deliver final before intermediate, then duplicate both updates.
            remote.merge(&final_state).unwrap();
            remote.merge(&intermediate).unwrap();
            remote.merge(&final_state).unwrap();
            doc.merge(&remote_state).unwrap();
            doc.merge(&remote_state).unwrap();
            let expected = format!("{prefix}- offline body 🙂{case}{eol}  - child");
            assert_eq!(doc.text().unwrap(), expected, "seed={seed},case={case}");
            assert_eq!(remote.text().unwrap(), expected, "seed={seed},case={case}");
            assert_eq!(doc.block_identities().unwrap(), ids);
            assert_eq!(remote.block_identities().unwrap(), ids);
        }
        for source in [
            "title:: A\ntitle:: A\n- body",
            "alias:: X\nalias:: Y\n- body",
        ] {
            let mut doc = FileDoc::new("graph", "pages/A.md", source).unwrap();
            assert!(edit_alias(&mut doc, "New", false).is_err());
            assert_eq!(doc.text().unwrap(), source);
        }
    }
    #[test]
    fn page_names_follow_windows_file_name_rules() {
        // Hand-derived from Microsoft's "Naming Files, Paths, and Namespaces".
        for ok in [
            "Alpha",
            "Bookshelf/Paranoid Mage",
            "Cataclysm - Dark Days Ahead",
            "C++ notes",
            "naïve café",
            "日本語",
            "v1.2",
            "CONSOLE",
            "com10",
            "a_b__c",
            "Rock & Roll!",
        ] {
            assert!(validate_name(ok).is_ok(), "{ok:?} should be accepted");
        }
        for (bad, reason) in [
            ("Cataclysm: Dark Days Ahead", "cannot contain"),
            ("what?", "cannot contain"),
            ("a*b", "cannot contain"),
            ("a|b", "cannot contain"),
            ("a<b", "cannot contain"),
            ("a>b", "cannot contain"),
            ("say \"hi\"", "cannot contain"),
            ("a\\b", "cannot contain"),
            ("Draft.", "end with a dot"),
            (".", "end with a dot"),
            ("..", "end with a dot"),
            ("CON", "reserved"),
            ("con", "reserved"),
            ("Com1", "reserved"),
            ("lpt9", "reserved"),
            ("NUL", "reserved"),
            ("a___b", "___"),
            ("", "nonempty"),
            (" ", "nonempty"),
            ("Draft ", "nonempty"),
            ("x\u{7}y", "nonempty"),
            ("[[a]]", "nonempty"),
        ] {
            let error = validate_name(bad).expect_err(&format!("{bad:?} should be refused"));
            assert!(
                error.to_string().contains(reason),
                "{bad:?}: {error} should mention {reason:?}"
            );
        }
        // A title from before the rules can still be renamed away from.
        assert!(validate_existing_name("Wizards, Inc.").is_ok());
    }
    #[test]
    fn rename_preserves_body_ids_bom_crlf_and_aliases() {
        let original = "\u{feff}title:: Wizards, Inc.\r\nalias:: [[The Wise]], council\r\ncustom:: untouched  \r\n- north 🙂\r\n  id:: 00000000-0000-0000-0000-000000000001\r\n  - child\r\n- south\r\n";
        let mut doc = FileDoc::new("graph", "pages/Old.md", original).unwrap();
        let ids = doc.block_identities().unwrap();
        let mut remote = doc.fork();
        let position = original[..original.find("south").unwrap()].chars().count();
        remote.splice(position, 0, "distant ").unwrap();
        rename(&mut doc, "Wizards, Inc.", "Council").unwrap();
        assert_eq!(
            doc.text().unwrap(),
            original
                .replacen("title:: Wizards, Inc.", "title:: Council", 1)
                .replacen(
                    "alias:: [[The Wise]], council",
                    "alias:: [[The Wise]], council, [[Wizards, Inc.]]",
                    1
                )
        );
        assert_eq!(doc.block_identities().unwrap(), ids);
        doc.merge(&remote.save()).unwrap();
        let expected = "\u{feff}title:: Council\r\nalias:: [[The Wise]], council, [[Wizards, Inc.]]\r\ncustom:: untouched  \r\n- north 🙂\r\n  id:: 00000000-0000-0000-0000-000000000001\r\n  - child\r\n- distant south\r\n";
        assert_eq!(doc.text().unwrap(), expected);
        assert_eq!(doc.block_identities().unwrap(), ids);
        remote.merge(&doc.save()).unwrap();
        assert_eq!(remote.text().unwrap(), expected);
    }
    #[test]
    fn rename_headers_keep_fenced_examples_and_handle_missing_metadata() {
        let original = "\u{feff}```text\ntitle:: fake\nalias:: fake\n```\ncustom:: keep\n- body";
        let mut doc = FileDoc::new("graph", "pages/A.md", original).unwrap();
        rename(&mut doc, "A", "New").unwrap();
        assert_eq!(
            doc.text().unwrap(),
            "\u{feff}title:: New\nalias:: [[A]]\n```text\ntitle:: fake\nalias:: fake\n```\ncustom:: keep\n- body"
        );
        let mut doc =
            FileDoc::new("graph", "pages/A.md", "title:: A\nalias:: a, other\n- body").unwrap();
        rename(&mut doc, "A", "New").unwrap();
        assert_eq!(doc.text().unwrap(), "title:: New\nalias:: a, other\n- body");
        for source in [
            "title:: A\ntitle:: A\n- body",
            "alias:: X\nalias:: Y\n- body",
            "title:: Other\n- body",
        ] {
            let mut doc = FileDoc::new("graph", "pages/A.md", source).unwrap();
            assert!(rename(&mut doc, "A", "New").is_err());
            assert_eq!(doc.text().unwrap(), source);
        }
    }
    #[test]
    fn generated_headers_preserve_untouched_bytes_and_exact_alias_meaning() {
        let seed = uuid::Uuid::new_v4().as_u128() as u64;
        let mut random = seed;
        for case in 0..96 {
            random ^= random << 13;
            random ^= random >> 7;
            random ^= random << 17;
            let bom = if random & 1 == 0 { "" } else { "\u{feff}" };
            let eol = if random & 2 == 0 { "\n" } else { "\r\n" };
            let title = if random & 4 == 0 {
                String::new()
            } else {
                format!("Title:: Old, 猫{eol}")
            };
            let alias = if random & 8 == 0 {
                String::new()
            } else {
                format!("alias:: [[Other, 🙂]], λ{eol}")
            };
            let body = format!("- body {case} 🙂{eol}  - child{eol}- tail");
            let source = format!("{bom}{title}{alias}custom:: keep {case}{eol}{body}");
            let mut doc = FileDoc::new("graph", "pages/Old, 猫.md", &source).unwrap();
            let before = doc.block_identities().unwrap();
            rename(&mut doc, "Old, 猫", "New λ").unwrap();
            let text = doc.text().unwrap();
            let parsed = SourcePage::parse(text.as_bytes().to_vec()).unwrap();
            assert_eq!(
                parsed.properties["title"], "New λ",
                "seed={seed},case={case}"
            );
            let mut expected = if alias.is_empty() {
                vec![]
            } else {
                vec!["Other, 🙂", "λ"]
            };
            expected.push("Old, 猫");
            assert_eq!(
                aliases(&parsed.properties["alias"]),
                expected,
                "seed={seed},case={case}"
            );
            assert!(text.ends_with(&format!("custom:: keep {case}{eol}{body}")));
            assert_eq!(text.starts_with('\u{feff}'), !bom.is_empty());
            assert_eq!(doc.block_identities().unwrap(), before);
        }
    }
}
