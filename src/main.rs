//! The `leyline` command: file recovery and the file relay for the Qt shell's
//! graphs, and the Markdown staging archive. The lab CLI that drove the retired
//! collaboration prototype was removed on 2026-11-06.
use leyline::{Result, archive::Archive, invalid};
use std::{collections::BTreeMap, path::PathBuf};

fn usage() {
    println!(
        "Leyline: file recovery, file relay and Markdown staging for leyline-qt\n\nDirect-file editing and recovery (the Qt directory view):\n  file-relay --graph DIR [--db SQLITE] [--peer 127.0.0.1:19737]\n  file-status --graph DIR [--db SQLITE] [--page PAGE]\n  file-recover --graph DIR --page pages/NAME.md --output NEW_FILE [--db SQLITE] [--snapshot ID]\nEach machine keeps its own database (~/.local/share/leyline/files.sqlite). See\ndocs/file-editing.md for joining replicas; the relay binds localhost, use SSH\nforwarding between hosts.\n\nMarkdown staging (a read-only archive of a graph):\n  graph-import --graph DIR --archive NEW_SQLITE\n  graph-status|graph-pages --archive SQLITE\n  graph-blocks --archive SQLITE --page pages/NAME.md\n  graph-search --archive SQLITE --query FTS_EXPRESSION\n  graph-backlinks --archive SQLITE --page NAME (or --block UUID)\n  graph-export --archive SQLITE --output NEW_DIRECTORY\nStaging preserves original page/journal bytes. Assets/config are not archived.\nExisting databases and output directories are never replaced."
    );
}

fn main() {
    if let Err(error) = run() {
        eprintln!("leyline: {error}");
        std::process::exit(1);
    }
}
fn run() -> Result<()> {
    let args: Vec<_> = std::env::args().skip(1).collect();
    if args.iter().any(|a| a == "--version" || a == "-V") {
        println!("leyline {}", env!("CARGO_PKG_VERSION"));
        return Ok(());
    }
    if args.iter().any(|a| a == "--help" || a == "-h") {
        usage();
        return Ok(());
    }
    let mut command = String::new();
    let mut flags = BTreeMap::new();
    let mut index = 0;
    while index < args.len() {
        let arg = &args[index];
        if arg.starts_with("--") {
            if !matches!(
                arg.as_str(),
                "--db"
                    | "--peer"
                    | "--block"
                    | "--archive"
                    | "--graph"
                    | "--output"
                    | "--query"
                    | "--page"
                    | "--snapshot"
            ) {
                return Err(invalid(format!("Unknown option {arg}")));
            }
            let value = args
                .get(index + 1)
                .ok_or_else(|| invalid(format!("Missing value for {arg}")))?;
            flags.insert(arg.clone(), value.clone());
            index += 2;
        } else {
            if index != 0 {
                return Err(invalid("Command must come before options"));
            }
            command = arg.clone();
            index += 1;
        }
    }
    if command.is_empty() {
        usage();
        return Ok(());
    }
    let required = |key: &str| {
        flags
            .get(key)
            .ok_or_else(|| invalid(format!("Missing {key}")))
    };
    if command.starts_with("file-") {
        let root = PathBuf::from(required("--graph")?);
        let database = flags.get("--db").map(PathBuf::from).unwrap_or_else(|| {
            std::env::var_os("XDG_DATA_HOME")
                .map(PathBuf::from)
                .unwrap_or_else(|| {
                    PathBuf::from(std::env::var_os("HOME").unwrap_or_default())
                        .join(".local/share")
                })
                .join("leyline/files.sqlite")
        });
        match command.as_str() {
            "file-relay" => {
                let peer = flags
                    .get("--peer")
                    .map_or("127.0.0.1:19737", String::as_str)
                    .parse()?;
                return leyline::files_net::serve(&root, &database, peer);
            }
            "file-status" => {
                let status = if let Some(page) = flags.get("--page") {
                    serde_json::to_string_pretty(&leyline::files::recovery_snapshots(
                        &root, &database, page,
                    )?)?
                } else {
                    serde_json::to_string_pretty(&leyline::files::recovery_summary(
                        &root, &database,
                    )?)?
                };
                println!("{status}");
            }
            "file-recover" => {
                use leyline::portable::OwnerOnly;
                use std::io::Write;
                let page = required("--page")?;
                let output = flags.get("--output").ok_or_else(|| {
                    invalid("Missing --output (a new file; existing files are never replaced)")
                })?;
                let text = if let Some(id) = flags.get("--snapshot") {
                    leyline::files::recover_snapshot(&root, &database, page, id.parse()?)?
                } else {
                    leyline::files::recover(&root, &database, page)?
                };
                let mut file = std::fs::OpenOptions::new()
                    .write(true)
                    .create_new(true)
                    .owner_only()
                    .open(output)?;
                file.write_all(text.as_bytes())?;
                file.sync_all()?;
                println!("Recovered draft into new file");
            }
            _ => return Err(invalid("Unknown file command; see --help")),
        }
        return Ok(());
    }
    if command.starts_with("graph-") {
        let path = PathBuf::from(required("--archive")?);
        let archive = if command == "graph-import" {
            Archive::import(&PathBuf::from(required("--graph")?), &path)?
        } else {
            Archive::open(&path)?
        };
        let result = match command.as_str() {
            "graph-import" | "graph-status" => archive.summary()?,
            "graph-pages" => serde_json::to_value(archive.pages()?)?,
            "graph-blocks" => serde_json::to_value(archive.page_blocks(required("--page")?)?)?,
            "graph-search" => serde_json::to_value(archive.search(required("--query")?)?)?,
            "graph-backlinks" => {
                let (kind, target) = if let Some(id) = flags.get("--block") {
                    ("block", id)
                } else {
                    ("page", required("--page")?)
                };
                serde_json::to_value(archive.backlinks(kind, target)?)?
            }
            "graph-export" => {
                archive.export(&PathBuf::from(required("--output")?))?;
                serde_json::json!({"exported":true})
            }
            _ => return Err(invalid("Unknown graph command; see --help")),
        };
        println!("{}", serde_json::to_string_pretty(&result)?);
        return Ok(());
    }
    Err(invalid("Unknown command; see --help"))
}
