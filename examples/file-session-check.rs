//! Disposable two-machine integration probe; never run against personal notes.
use leyline::{Result, file_editor::FileEditor};
use std::{
    fs,
    path::PathBuf,
    thread,
    time::{Duration, Instant},
};

fn wait_text(editor: &mut FileEditor, expected: &str) -> Result<()> {
    let deadline = Instant::now() + Duration::from_secs(25);
    while Instant::now() < deadline {
        editor.poll()?;
        if editor.text()? == expected {
            editor.flush()?;
            return Ok(());
        }
        thread::sleep(Duration::from_millis(50));
    }
    Err(leyline::invalid(format!(
        "Expected {expected:?}, got {:?}",
        editor.text()?
    )))
}

fn main() -> Result<()> {
    let args: Vec<_> = std::env::args().collect();
    if args.iter().any(|arg| arg == "--version") {
        println!("leyline-file-session-check {}", env!("CARGO_PKG_VERSION"));
        return Ok(());
    }
    if args.len() != 5 {
        return Err(leyline::invalid(
            "Usage: file-session-check ROOT DB PEER|- prime|left|right|offline|undo-left|undo-right|fold-left|fold-right",
        ));
    }
    let root = PathBuf::from(&args[1]);
    let db = PathBuf::from(&args[2]);
    let peer = if args[3] == "-" {
        None
    } else {
        Some(args[3].parse()?)
    };
    let source = fs::read_to_string(root.join("pages/A.md"))?;
    let tail = source.split_once('\n').map_or("", |(_, tail)| tail);
    let mut editor = FileEditor::open(&root, &db, "pages/A.md", 0, &source, peer)?;
    match args[4].as_str() {
        "fold-left" | "fold-right" => {
            if args[4] == "fold-left" {
                thread::sleep(Duration::from_secs(2));
                editor.set_collapsed(true)?;
                editor.flush()?;
                wait_text(&mut editor, "REMOTE north south\ncollapsed:: false")?;
            } else {
                editor.pause(true);
                editor.splice(0, 0, "REMOTE ")?;
                editor.flush()?;
                thread::sleep(Duration::from_secs(4));
                editor.pause(false);
                wait_text(&mut editor, "REMOTE north south\ncollapsed:: true")?;
                editor.set_collapsed(false)?;
                editor.flush()?;
                let deadline = Instant::now() + Duration::from_secs(20);
                while !editor.poll()?.status.ends_with("· synced") {
                    if Instant::now() >= deadline {
                        return Err(leyline::invalid("Fold change not acknowledged by relay"));
                    }
                    thread::sleep(Duration::from_millis(50));
                }
            }
            assert_eq!(
                fs::read_to_string(root.join("pages/A.md"))?,
                format!("- REMOTE north south\n  collapsed:: false\n{tail}")
            );
            println!(
                "Source fold/unfold and paused peer text converged; full source and tail exact"
            );
            return Ok(());
        }
        "undo-left" => {
            thread::sleep(Duration::from_secs(2));
            editor.splice(0, 0, "LEFT ")?;
            editor.flush()?;
            wait_text(&mut editor, "READY LEFT north south RIGHT")?;
            editor.undo(false)?;
            editor.flush()?;
            wait_text(&mut editor, "SEEN READY north south RIGHT")?;
            editor.undo(true)?;
            editor.flush()?;
            wait_text(&mut editor, "LEFT north south")?;
            assert_eq!(
                fs::read_to_string(root.join("pages/A.md"))?,
                format!("- LEFT north south\n{tail}")
            );
            println!("Host undo/redo preserved peer edits; peer undo preserved host redo");
            return Ok(());
        }
        "undo-right" => {
            editor.pause(true);
            editor.splice(11, 0, " RIGHT")?;
            editor.flush()?;
            thread::sleep(Duration::from_secs(4));
            editor.pause(false);
            wait_text(&mut editor, "LEFT north south RIGHT")?;
            editor.splice(0, 0, "READY ")?;
            editor.flush()?;
            wait_text(&mut editor, "READY north south RIGHT")?;
            editor.splice(0, 0, "SEEN ")?;
            editor.flush()?;
            wait_text(&mut editor, "SEEN READY LEFT north south RIGHT")?;
            editor.undo(false)?;
            editor.flush()?;
            assert_eq!(editor.text()?, "READY LEFT north south RIGHT");
            editor.undo(false)?;
            editor.flush()?;
            assert_eq!(editor.text()?, "LEFT north south RIGHT");
            editor.undo(false)?;
            editor.flush()?;
            assert_eq!(editor.text()?, "LEFT north south");
            let deadline = Instant::now() + Duration::from_secs(20);
            while !editor.poll()?.status.ends_with("· synced") {
                if Instant::now() >= deadline {
                    return Err(leyline::invalid("Final undo was not acknowledged by relay"));
                }
                thread::sleep(Duration::from_millis(50));
            }
            println!(
                "Guest paused/offline edits, cross-host undo/redo and exact final source passed"
            );
            return Ok(());
        }
        "prime" => {
            editor.flush()?;
            println!("Joined shared causal page");
            return Ok(());
        }
        "left" => {
            thread::sleep(Duration::from_secs(2));
            editor.splice(0, 0, "LEFT ")?;
            editor.flush()?;
            let source = fs::read_to_string(root.join("pages/A.md"))?;
            fs::write(root.join("pages/A.md"), source.replace("south", "SOUTH"))?;
        }
        "right" => {
            editor.pause(true);
            editor.splice(11, 0, " RIGHT")?;
            editor.flush()?;
            thread::sleep(Duration::from_secs(4));
            editor.pause(false);
        }
        "offline" => {
            editor.splice(0, 0, "OFFLINE ")?;
            editor.flush()?;
            assert!(fs::read_to_string(root.join("pages/A.md"))?.starts_with("- OFFLINE "));
            println!("Reopened and saved while relay unavailable");
            return Ok(());
        }
        _ => return Err(leyline::invalid("Unknown probe mode")),
    }
    let deadline = Instant::now() + Duration::from_secs(15);
    while Instant::now() < deadline {
        editor.poll()?;
        if editor.text()? == "LEFT north SOUTH RIGHT" {
            editor.flush()?;
            assert_eq!(
                fs::read_to_string(root.join("pages/A.md"))?,
                format!("- LEFT north SOUTH RIGHT\n{tail}")
            );
            println!("Converged exactly: LEFT north SOUTH RIGHT");
            return Ok(());
        }
        thread::sleep(Duration::from_millis(50));
    }
    Err(leyline::invalid(format!(
        "Convergence timeout: {:?}",
        editor.text()?
    )))
}
