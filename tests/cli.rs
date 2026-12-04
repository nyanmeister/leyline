use std::{fs, process::Command};

#[test]
fn recovery_exports_a_private_new_file_and_never_overwrites_source() {
    use leyline::{file_doc::FileDoc, files::FileStore};
    let root = std::env::temp_dir().join(format!("leyline-cli-recover-{}", uuid::Uuid::new_v4()));
    fs::create_dir_all(root.join("pages")).unwrap();
    fs::write(root.join("pages/A.md"), "- Original\n").unwrap();
    let db = root.join("drafts.sqlite");
    let mut store = FileStore::open(&root, &db, None).unwrap();
    let mut doc = FileDoc::load(
        &store.sync("pages/A.md", None).unwrap().state,
        &store.graph,
        "pages/A.md",
    )
    .unwrap();
    doc.reconcile("- Draft\n  id:: invalid\n").unwrap();
    assert!(!store.sync("pages/A.md", Some(&doc.save())).unwrap().saved);
    drop(store);
    let run = |output: &std::path::Path| {
        Command::new(env!("CARGO_BIN_EXE_leyline"))
            .arg("file-recover")
            .arg("--graph")
            .arg(&root)
            .arg("--db")
            .arg(&db)
            .args(["--page", "pages/A.md", "--output"])
            .arg(output)
            .output()
            .unwrap()
    };
    let output = root.join("recovered.md");
    assert!(run(&output).status.success());
    assert_eq!(
        fs::read_to_string(&output).unwrap(),
        "- Draft\n  id:: invalid\n"
    );
    #[cfg(unix)] // owner-only modes exist on Unix; Windows inherits the directory ACL
    {
        use std::os::unix::fs::PermissionsExt;
        assert_eq!(
            fs::metadata(&output).unwrap().permissions().mode() & 0o777,
            0o600
        );
    }
    assert!(!run(&root.join("pages/A.md")).status.success());
    assert_eq!(
        fs::read_to_string(root.join("pages/A.md")).unwrap(),
        "- Original\n"
    );
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        assert_eq!(
            fs::metadata(&db).unwrap().permissions().mode() & 0o777,
            0o600
        );
    }
    fs::remove_dir_all(root).unwrap();
}

#[test]
fn unknown_commands_and_options_cannot_open_storage() {
    let root = std::env::temp_dir().join(format!("leyline-cli-test-{}", uuid::Uuid::new_v4()));
    fs::create_dir(&root).unwrap();
    let db = root.join("never-created.sqlite");
    for extra in [vec!["typo"], vec!["file-status", "--typo", "value"]] {
        let result = Command::new(env!("CARGO_BIN_EXE_leyline"))
            .args(extra)
            .arg("--db")
            .arg(&db)
            .output()
            .unwrap();
        assert!(!result.status.success());
        assert!(!db.exists());
        assert!(!root.join("never-created.sqlite.lock").exists());
        assert!(String::from_utf8_lossy(&result.stderr).contains("Unknown"));
    }
    fs::remove_dir(root).unwrap();
}

#[test]
fn actual_binary_version_is_independent_of_display_and_storage() {
    let result = Command::new(env!("CARGO_BIN_EXE_leyline"))
        .arg("--version")
        .env_remove("DISPLAY")
        .env_remove("WAYLAND_DISPLAY")
        .output()
        .unwrap();
    assert!(result.status.success());
    assert_eq!(
        String::from_utf8(result.stdout).unwrap().trim(),
        concat!("leyline ", env!("CARGO_PKG_VERSION"))
    );
}
