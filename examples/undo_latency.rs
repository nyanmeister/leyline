//! Read-only synthetic history benchmark: typed bursts versus a single paste.
//! Exercises the real inverse, verifies every byte after undo and redo.
use leyline::{
    file_doc::FileDoc,
    file_history::{self, History, Kind, Position},
};
use std::time::Instant;

fn main() -> leyline::Result<()> {
    let args: Vec<_> = std::env::args().collect();
    if args.get(1).map(String::as_str) == Some("--version") {
        println!(
            "leyline undo latency benchmark {}",
            env!("CARGO_PKG_VERSION")
        );
        return Ok(());
    }
    let mode = args.get(1).map(String::as_str).unwrap_or("typing");
    let count: usize = args.get(2).map(|x| x.parse()).transpose()?.unwrap_or(12);
    if !matches!(mode, "typing" | "paste") || count > 1_000_000 {
        return Err(leyline::invalid(
            "Usage: undo_latency [typing|paste] [CHARACTERS <= 1000000]",
        ));
    }
    let tail = format!("- Stable α🙂é {}\n", "text".repeat(100)).repeat(1500);
    let source = format!("- ac\n{tail}");
    let inserted = "x".repeat(count);
    let changed = format!("- a{inserted}c\n{tail}");
    let mut doc = FileDoc::new("benchmark", "pages/A.md", &source)?;
    let before = Position {
        block: doc.cursor(0)?.to_string(),
        caret: doc.cursor(3)?.to_string(),
    };
    let patches = if mode == "paste" {
        vec![file_history::splice(&mut doc, 3, 0, &inserted)?]
    } else {
        (0..count)
            .map(|i| file_history::splice(&mut doc, 3 + i, 0, "x"))
            .collect::<leyline::Result<Vec<_>>>()?
    };
    let after = Position {
        block: doc.cursor(0)?.to_string(),
        caret: doc.cursor(3 + count)?.to_string(),
    };
    let mut history = History::default();
    history.push(patches, before, after, Kind::Typing, None);
    assert_eq!(doc.text()?, changed);
    let start = Instant::now();
    history.apply(&mut doc, false)?;
    let undo = start.elapsed();
    assert_eq!(doc.text()?, source);
    let start = Instant::now();
    history.apply(&mut doc, true)?;
    let redo = start.elapsed();
    assert_eq!(doc.text()?, changed);
    println!(
        "mode={mode} chars={count} source_bytes={} undo_ms={:.3} redo_ms={:.3}",
        source.len(),
        undo.as_secs_f64() * 1000.,
        redo.as_secs_f64() * 1000.
    );
    Ok(())
}
