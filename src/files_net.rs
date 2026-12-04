//! File collaboration uses its own scoped protocol, never the disposable lab.
use crate::portable::OwnerOnly;
use crate::{
    Result,
    files::{FileStore, Projection},
    invalid,
};
use serde::{Deserialize, Serialize};
use std::{
    io::{Read, Write},
    net::{SocketAddr, TcpListener, TcpStream},
    path::Path,
    time::Duration,
};

const MAGIC: &[u8; 8] = b"WLFILE01";
pub const MAX_STATE: usize = 16 * 1024 * 1024;
#[derive(Default, Serialize, Deserialize)]
pub struct Header {
    pub graph: String,
    pub page: String,
    pub version: i64,
    pub saved: bool,
    pub error: String,
    pub token: String,
}

pub fn read_key(database: &Path, graph: &str) -> Result<String> {
    key(database, graph, false)
}
fn key(database: &Path, graph: &str, create: bool) -> Result<String> {
    uuid::Uuid::parse_str(graph)?;
    let directory = database
        .parent()
        .unwrap_or_else(|| Path::new("."))
        .join("keys");
    if create {
        std::fs::create_dir_all(&directory)?;
    }
    let path = directory.join(format!("{graph}.key"));
    if create && !path.exists() {
        match std::fs::OpenOptions::new()
            .create_new(true)
            .write(true)
            .owner_only()
            .open(&path)
        {
            Ok(mut file) => {
                file.write_all(
                    format!(
                        "{}{}",
                        uuid::Uuid::new_v4().simple(),
                        uuid::Uuid::new_v4().simple()
                    )
                    .as_bytes(),
                )?;
                file.sync_all()?;
            }
            Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => {}
            Err(e) => return Err(e.into()),
        }
    }
    let token = std::fs::read_to_string(path).map_err(|_| {
        invalid("File collaboration key is missing; copy its private key file to this machine")
    })?;
    if token.trim().len() != 64 {
        return Err(invalid("Invalid file collaboration key"));
    }
    Ok(token.trim().into())
}

fn send(stream: &mut impl Write, header: &Header, state: &[u8]) -> Result<()> {
    let header = serde_json::to_vec(header)?;
    if header.len() > 65536 || state.len() > MAX_STATE {
        return Err(invalid("File sync frame exceeds its size limit"));
    }
    stream.write_all(MAGIC)?;
    stream.write_all(&(header.len() as u32).to_be_bytes())?;
    stream.write_all(&(state.len() as u32).to_be_bytes())?;
    stream.write_all(&header)?;
    stream.write_all(state)?;
    stream.flush()?;
    Ok(())
}
fn receive(stream: &mut impl Read) -> Result<(Header, Vec<u8>)> {
    let mut magic = [0; 8];
    stream.read_exact(&mut magic)?;
    if &magic != MAGIC {
        return Err(invalid("File collaboration protocol does not match"));
    }
    let mut lengths = [0; 8];
    stream.read_exact(&mut lengths)?;
    let h = u32::from_be_bytes(lengths[..4].try_into()?) as usize;
    let n = u32::from_be_bytes(lengths[4..].try_into()?) as usize;
    if h == 0 || h > 65536 || n > MAX_STATE {
        return Err(invalid("Invalid file sync frame size"));
    }
    let mut header = vec![0; h];
    stream.read_exact(&mut header)?;
    let mut state = vec![0; n];
    stream.read_exact(&mut state)?;
    Ok((serde_json::from_slice(&header)?, state))
}
pub fn request(
    address: SocketAddr,
    graph: &str,
    page: &str,
    version: i64,
    state: Option<&[u8]>,
    token: &str,
) -> Result<(Header, Vec<u8>)> {
    if !address.ip().is_loopback() {
        return Err(invalid(
            "File sync uses localhost; use SSH forwarding between machines",
        ));
    }
    let mut stream = TcpStream::connect_timeout(&address, Duration::from_millis(600))?;
    stream.set_read_timeout(Some(Duration::from_secs(2)))?;
    stream.set_write_timeout(Some(Duration::from_secs(2)))?;
    send(
        &mut stream,
        &Header {
            graph: graph.into(),
            page: page.into(),
            version,
            token: token.into(),
            ..Header::default()
        },
        state.unwrap_or_default(),
    )?;
    let response = receive(&mut stream)?;
    if response.0.page != page || (!graph.is_empty() && response.0.graph != graph) {
        return Err(invalid("Reply belongs to another graph/page"));
    }
    if !response.0.error.is_empty() && response.1.is_empty() {
        return Err(invalid(response.0.error));
    }
    Ok(response)
}
fn handle(store: &mut FileStore, token: &str, stream: &mut TcpStream) -> Result<()> {
    stream.set_read_timeout(Some(Duration::from_secs(2)))?;
    stream.set_write_timeout(Some(Duration::from_secs(2)))?;
    let (request, state) = receive(stream)?;
    let mut header = Header {
        graph: store.graph.clone(),
        page: request.page.clone(),
        ..Header::default()
    };
    if request.page.is_empty() && request.graph.is_empty() && state.is_empty() {
        header.saved = true;
        return send(stream, &header, &[]);
    }
    if request.graph != store.graph {
        header.error = "Different graph identity".into();
        return send(stream, &header, &[]);
    }
    let difference = request
        .token
        .as_bytes()
        .iter()
        .zip(token.as_bytes())
        .fold(0u8, |a, (b, c)| a | (b ^ c));
    if request.token.len() != token.len() || difference != 0 {
        header.error = "File collaboration authentication failed".into();
        return send(stream, &header, &[]);
    }
    match store.sync(
        &request.page,
        if state.is_empty() { None } else { Some(&state) },
    ) {
        Ok(Projection {
            state,
            saved,
            error,
            version,
            ..
        }) => {
            header.saved = saved;
            header.error = error;
            header.version = version;
            send(
                stream,
                &header,
                if version == request.version {
                    &[]
                } else {
                    &state
                },
            )
        }
        Err(e) => {
            header.error = e.to_string();
            send(stream, &header, &[])
        }
    }
}
pub fn serve(root: &Path, database: &Path, address: SocketAddr) -> Result<()> {
    if !address.ip().is_loopback() {
        return Err(invalid("File collaboration relay must bind localhost"));
    }
    let mut store = FileStore::open(root, database, None)?;
    let token = key(database, &store.graph, true)?;
    let listener = TcpListener::bind(address)?;
    eprintln!("Leyline file collaboration listening on {address}");
    for stream in listener.incoming() {
        if let Err(e) = stream.and_then(|mut s| {
            handle(&mut store, &token, &mut s).map_err(|e| std::io::Error::other(e.to_string()))
        }) {
            eprintln!("File sync: {e}");
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn file_change_during_a_request_is_sent_on_the_next_exchange() {
        use std::{fs, thread, time::Instant};
        let root =
            std::env::temp_dir().join(format!("leyline-network-race-{}", uuid::Uuid::new_v4()));
        let a = root.join("a");
        let b = root.join("b");
        for p in [&a, &b] {
            fs::create_dir_all(p.join("pages")).unwrap();
            fs::write(p.join("pages/A.md"), "- north south\n").unwrap();
        }
        let mut server = FileStore::open(&a, &a.join("state.sqlite"), None).unwrap();
        let initial = server.sync("pages/A.md", None).unwrap().state;
        let token = key(&a.join("state.sqlite"), &server.graph, true).unwrap();
        let mut client = FileStore::open(&b, &b.join("state.sqlite"), Some(&server.graph)).unwrap();
        client.adopt("pages/A.md", &initial).unwrap();
        fs::create_dir_all(b.join("keys")).unwrap();
        fs::write(b.join("keys").join(format!("{}.key", server.graph)), &token).unwrap();
        drop(client);
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let address = listener.local_addr().unwrap();
        let client_source = b.join("pages/A.md");
        let worker = thread::spawn(move || {
            let (mut first, _) = listener.accept().unwrap();
            // The worker already captured the outgoing state before connecting.
            fs::write(client_source, "- north EXTERNAL south\n").unwrap();
            handle(&mut server, &token, &mut first).unwrap();
            let (mut second, _) = listener.accept().unwrap();
            handle(&mut server, &token, &mut second).unwrap();
            assert_eq!(
                server.read("pages/A.md").unwrap(),
                "- north EXTERNAL south\n"
            );
        });
        let mut editor = crate::file_editor::FileEditor::open(
            &b,
            &b.join("state.sqlite"),
            "pages/A.md",
            0,
            "- north south\n",
            Some(address),
        )
        .unwrap();
        let deadline = Instant::now() + Duration::from_secs(5);
        while Instant::now() < deadline && !worker.is_finished() {
            editor.poll().unwrap();
            thread::sleep(Duration::from_millis(25));
        }
        assert!(worker.is_finished(), "second exchange did not complete");
        worker.join().unwrap();
        drop(editor);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn framing_rejects_wrong_protocol_lengths_and_truncation() {
        assert!(receive(&mut &b"WRLEAF01"[..]).is_err());
        let mut frame = Vec::new();
        send(&mut frame, &Header::default(), b"causal bytes").unwrap();
        assert_eq!(receive(&mut &frame[..]).unwrap().1, b"causal bytes");
        frame.pop();
        assert!(receive(&mut &frame[..]).is_err());
        let mut oversized = MAGIC.to_vec();
        oversized.extend_from_slice(&1u32.to_be_bytes());
        oversized.extend_from_slice(&((MAX_STATE + 1) as u32).to_be_bytes());
        assert!(receive(&mut &oversized[..]).is_err());
    }
    #[test]
    fn two_independent_machine_stores_merge_over_a_real_tcp_boundary() {
        use crate::file_doc::FileDoc;
        use std::fs;
        let root = std::env::temp_dir().join(format!("leyline-network-{}", uuid::Uuid::new_v4()));
        let a = root.join("a");
        let b = root.join("b");
        for p in [&a, &b] {
            fs::create_dir_all(p.join("pages")).unwrap();
            fs::write(p.join("pages/A.md"), b"- north south\n").unwrap();
        }
        let mut server = FileStore::open(&a, &a.join("state.sqlite"), None).unwrap();
        let graph = server.graph.clone();
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let address = listener.local_addr().unwrap();
        let worker = std::thread::spawn(move || {
            for stream in listener.incoming().take(6) {
                handle(&mut server, "fixture-key", &mut stream.unwrap()).unwrap();
            }
        });
        let (hello, _) = request(address, "", "", -1, None, "").unwrap();
        assert_eq!(hello.graph, graph);
        assert!(request(address, &graph, "pages/A.md", -1, None, "wrong-key").is_err());
        let mut client = FileStore::open(&b, &b.join("state.sqlite"), Some(&graph)).unwrap();
        let (_, initial) = request(address, &graph, "pages/A.md", -1, None, "fixture-key").unwrap();
        client.adopt("pages/A.md", &initial).unwrap();
        let mut left = FileDoc::load(&initial, &graph, "pages/A.md").unwrap();
        let mut right = FileDoc::load(&initial, &graph, "pages/A.md").unwrap();
        left.splice(2, 0, "LEFT ").unwrap();
        right.splice(13, 0, " RIGHT").unwrap();
        request(
            address,
            &graph,
            "pages/A.md",
            -1,
            Some(&left.save()),
            "fixture-key",
        )
        .unwrap();
        client.sync("pages/A.md", Some(&right.save())).unwrap();
        let (header, state) = request(
            address,
            &graph,
            "pages/A.md",
            -1,
            Some(&right.save()),
            "fixture-key",
        )
        .unwrap();
        assert!(header.saved);
        client.sync("pages/A.md", Some(&state)).unwrap();
        assert_eq!(
            fs::read_to_string(a.join("pages/A.md")).unwrap(),
            "- LEFT north south RIGHT\n"
        );
        assert_eq!(
            client.read("pages/A.md").unwrap(),
            "- LEFT north south RIGHT\n"
        );
        let (_, unchanged) = request(
            address,
            &graph,
            "pages/A.md",
            header.version,
            None,
            "fixture-key",
        )
        .unwrap();
        assert!(unchanged.is_empty());
        worker.join().unwrap();
        drop(client);
        fs::remove_dir_all(root).unwrap();
    }
}
