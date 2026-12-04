#![cfg(unix)] // XDG paths, inodes, modes and pgrep: this migration is a Linux story
use leyline::files::{FileStore, graph_id, recovery_summary};
use std::{fs, path::Path, process::Command};

#[test]
fn new_and_historical_markers_preserve_identity() {
    let root = std::env::temp_dir().join(format!("leyline-markers-{}", uuid::Uuid::new_v4()));
    fs::create_dir_all(root.join("logseq")).unwrap();
    let historical = "e2cb0b42-5a2b-419a-9b69-281a6898f5f3";
    fs::write(root.join("logseq/wireleaf.id"), historical).unwrap();
    assert_eq!(graph_id(&root, Some(historical)).unwrap(), historical);
    assert!(!root.join("logseq/leyline.id").exists());
    fs::write(root.join("logseq/leyline.id"), historical).unwrap();
    assert_eq!(graph_id(&root, None).unwrap(), historical);
    fs::write(
        root.join("logseq/leyline.id"),
        uuid::Uuid::new_v4().to_string(),
    )
    .unwrap();
    assert!(
        graph_id(&root, None)
            .unwrap_err()
            .to_string()
            .contains("disagree")
    );
    fs::remove_file(root.join("logseq/wireleaf.id")).unwrap();
    fs::remove_file(root.join("logseq/leyline.id")).unwrap();
    let fresh = graph_id(&root, None).unwrap();
    assert_eq!(
        fs::read_to_string(root.join("logseq/leyline.id")).unwrap(),
        fresh
    );
    assert!(!root.join("logseq/wireleaf.id").exists());
    fs::remove_file(root.join("logseq/leyline.id")).unwrap();
    std::os::unix::fs::symlink("missing", root.join("logseq/leyline.id")).unwrap();
    assert!(
        graph_id(&root, None)
            .unwrap_err()
            .to_string()
            .contains("symlink")
    );
    fs::remove_dir_all(root).unwrap();
}

fn migrate(home: &Path) -> std::process::Output {
    Command::new("sh")
        .arg(concat!(
            env!("CARGO_MANIFEST_DIR"),
            "/packaging/migrate-name.sh"
        ))
        .env("HOME", home)
        .env("XDG_DATA_HOME", home.join("data"))
        .env("XDG_CONFIG_HOME", home.join("config"))
        .env("XDG_CACHE_HOME", home.join("cache"))
        .env("XDG_STATE_HOME", home.join("state"))
        .output()
        .unwrap()
}

#[test]
fn local_move_preserves_causal_state_and_refuses_open_or_ambiguous_data() {
    use std::os::unix::fs::{MetadataExt, PermissionsExt};
    let home = std::env::temp_dir().join(format!("leyline-migration-{}", uuid::Uuid::new_v4()));
    let graph = home.join("graph");
    fs::create_dir_all(graph.join("pages")).unwrap();
    fs::create_dir_all(graph.join("logseq")).unwrap();
    fs::write(
        graph.join("logseq/wireleaf.id"),
        "e2cb0b42-5a2b-419a-9b69-281a6898f5f3",
    )
    .unwrap();
    fs::write(graph.join("pages/Page.md"), "- before\r\n").unwrap();
    let old = home.join("data/wireleaf");
    fs::create_dir_all(&old).unwrap();
    let saved = {
        let mut store = FileStore::open(&graph, &old.join("files.sqlite"), None).unwrap();
        store.sync("pages/Page.md", None).unwrap().state
    };
    let inode = fs::metadata(old.join("files.sqlite")).unwrap().ino();
    for base in ["config", "cache", "state", ".local/libexec"] {
        fs::create_dir_all(home.join(base).join("wireleaf")).unwrap();
    }
    fs::write(
        home.join("config/wireleaf/wireleaf.conf"),
        "[reading]\ncolumnWidth=777\n",
    )
    .unwrap();
    fs::write(old.join("secret.key"), "unchanged secret").unwrap();
    fs::set_permissions(old.join("secret.key"), fs::Permissions::from_mode(0o600)).unwrap();
    fs::write(
        old.join("previous-release"),
        format!(
            "{}/.local/libexec/wireleaf/releases/old/leyline\n",
            home.display()
        ),
    )
    .unwrap();
    fs::create_dir_all(home.join("data/applications")).unwrap();
    fs::write(
        home.join("data/applications/wireleaf-notes-review.desktop"),
        "Name=Wireleaf Review\nExec=/home/example/.local/bin/wireleaf browse --archive \"/notes/Wireleaf Review/graph.sqlite\"\n",
    ).unwrap();
    // Plausible interrupted/competing upgrade: reject before moving any root.
    fs::create_dir(home.join("cache/leyline")).unwrap();
    assert!(!migrate(&home).status.success());
    assert!(old.join("files.sqlite").exists());
    assert!(home.join("config/wireleaf/wireleaf.conf").exists());
    fs::remove_dir(home.join("cache/leyline")).unwrap();
    // Kernel comm uses the invoked filename. This exercises the real pgrep
    // boundary, not a stub that simply agrees with the migration's assumptions.
    let sleeper = home.join("leyline");
    std::os::unix::fs::symlink("/usr/bin/sleep", &sleeper).unwrap();
    let mut process = Command::new(&sleeper).arg("30").spawn().unwrap();
    let refused = migrate(&home);
    process.kill().unwrap();
    process.wait().unwrap();
    assert!(!refused.status.success());
    assert!(String::from_utf8_lossy(&refused.stderr).contains("Close Leyline"));
    assert!(old.join("files.sqlite").exists());
    let moved = migrate(&home);
    assert!(
        moved.status.success(),
        "{}",
        String::from_utf8_lossy(&moved.stderr)
    );
    let new = home.join("data/leyline");
    assert!(!old.exists());
    assert_eq!(fs::metadata(new.join("files.sqlite")).unwrap().ino(), inode);
    assert_eq!(
        fs::read(new.join("secret.key")).unwrap(),
        b"unchanged secret"
    );
    assert_eq!(
        fs::metadata(new.join("secret.key"))
            .unwrap()
            .permissions()
            .mode()
            & 0o777,
        0o600
    );
    assert_eq!(
        fs::read(home.join("config/leyline/leyline.conf")).unwrap(),
        b"[reading]\ncolumnWidth=777\n"
    );
    assert!(
        fs::read_to_string(new.join("previous-release"))
            .unwrap()
            .contains("/.local/libexec/leyline/")
    );
    assert!(migrate(&home).status.success()); // repeatable, no duplicate replica
    // The review launcher called the GTK archive browser, removed 2026-10-26:
    // the migration retires it instead of renaming it to a command that is gone.
    assert!(
        !home
            .join("data/applications/leyline-notes-review.desktop")
            .exists()
    );
    assert!(
        !home
            .join("data/applications/wireleaf-notes-review.desktop")
            .exists()
    );
    let mut store = FileStore::open(&graph, &new.join("files.sqlite"), None).unwrap();
    assert_eq!(store.sync("pages/Page.md", None).unwrap().state, saved);
    assert_eq!(store.read("pages/Page.md").unwrap(), "- before\r\n");
    assert_eq!(
        recovery_summary(&graph, &new.join("files.sqlite"))
            .unwrap()
            .len(),
        1
    );
    drop(store);
    let status = Command::new(env!("CARGO_BIN_EXE_leyline"))
        .args(["file-status", "--graph"])
        .arg(&graph)
        .env("HOME", &home)
        .env("XDG_DATA_HOME", home.join("data"))
        .output()
        .unwrap();
    assert!(
        status.status.success(),
        "{}",
        String::from_utf8_lossy(&status.stderr)
    );
    assert!(String::from_utf8_lossy(&status.stdout).contains("pages/Page.md"));
    fs::remove_dir_all(home).unwrap();
}
