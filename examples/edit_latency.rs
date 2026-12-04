//! Engine benchmark based on Fable's 2026-10-19 profiling harness. Mirrors the
//! bridge's acknowledgement refresh and verifies exact source restoration.
//! Usage: edit_latency DISPOSABLE_GRAPH PAGE DB [ORDINAL]; marker required.
use leyline::archive::Archive;
use leyline::file_editor::FileEditor;
use std::path::Path;
use std::time::Instant;

fn ok<T, E: std::fmt::Display>(r: Result<T, E>) -> T {
    r.unwrap_or_else(|e| panic!("{e}"))
}

fn refresh(label: &str, ed: &mut FileEditor, archive: &mut Archive) {
    let t = Instant::now();
    let (text, ids) = ok(ed.acknowledged_page());
    let load = t.elapsed();
    let t = Instant::now();
    ok(archive.replace_page(&ed.front.page, text.into_bytes(), &ids));
    println!(
        "{label}: acknowledged text+identities {load:?}, replace_page {:?}",
        t.elapsed()
    );
}

fn main() {
    if std::env::args().nth(1).as_deref() == Some("--version") {
        println!(
            "leyline edit latency benchmark {}",
            env!("CARGO_PKG_VERSION")
        );
        return;
    }
    let args: Vec<String> = std::env::args().collect();
    if !(4..=5).contains(&args.len()) {
        eprintln!("Usage: edit_latency DISPOSABLE_GRAPH PAGE DB [BLOCK_ORDINAL]");
        std::process::exit(2);
    }
    let root = Path::new(&args[1]);
    assert!(
        root.join(".leyline-benchmark").is_file(),
        "Use a disposable graph with a .leyline-benchmark marker"
    );
    let page = &args[2];
    let original = std::fs::read(root.join(page)).unwrap();
    let db = Path::new(&args[3]);
    let ordinal: usize = args.get(4).map(|s| s.parse().unwrap()).unwrap_or(5);
    let t = Instant::now();
    let mut archive = ok(Archive::from_directory(root));
    println!("Archive::from_directory {:?}", t.elapsed());
    let t = Instant::now();
    let blocks = ok(archive.page_blocks(page));
    println!("page_blocks ({} blocks) {:?}", blocks.len(), t.elapsed());
    let t = Instant::now();
    let source = ok(archive.source(page));
    println!("source ({} bytes) {:?}", source.len(), t.elapsed());
    let t = Instant::now();
    let mut ed = ok(FileEditor::open(root, db, page, ordinal, &source, None));
    println!("FileEditor::open (first join) {:?}", t.elapsed());
    refresh("refresh after open", &mut ed, &mut archive);
    let t = Instant::now();
    ok(ed.splice(0, 0, "x"));
    println!("splice one char {:?}", t.elapsed());
    let t = Instant::now();
    ed.save();
    println!("save (enqueue) {:?}", t.elapsed());
    let t = Instant::now();
    let saved = ok(ed.flush());
    println!(
        "flush (wait for projection) saved={saved} {:?}",
        t.elapsed()
    );
    refresh("refresh after save", &mut ed, &mut archive);
    let t = Instant::now();
    let u = ok(ed.poll());
    println!(
        "poll changed={} source_changed={} {:?}",
        u.changed,
        u.source_changed,
        t.elapsed()
    );
    let t = Instant::now();
    ok(ed.undo(false));
    println!("undo {:?}", t.elapsed());
    let t = Instant::now();
    let saved = ok(ed.flush());
    println!("flush after undo saved={saved} {:?}", t.elapsed());
    refresh("refresh after undo", &mut ed, &mut archive);
    let t = Instant::now();
    drop(ed);
    println!("drop editor {:?}", t.elapsed());
    let t = Instant::now();
    let ed = ok(FileEditor::open(
        root,
        db,
        page,
        ordinal,
        &ok(archive.source(page)),
        None,
    ));
    println!("FileEditor::open (second, joined) {:?}", t.elapsed());
    drop(ed);
    assert_eq!(std::fs::read(root.join(page)).unwrap(), original);
}
