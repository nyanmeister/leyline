//! A GUI-side causal replica and a worker that owns disk/network operations.
//! Commands crossing the thread boundary carry causal state, never stale offsets.
use crate::{
    Result,
    file_doc::FileDoc,
    file_history::{self, Guard, History, Kind, Patch, Position},
    files::{CachedPage, FileStore, Projection},
    files_net, invalid,
    markdown::{Fences, SourcePage, indent_of},
};
use automerge::{Cursor, ReadDoc};
use std::{
    cell::RefCell,
    net::SocketAddr,
    path::Path,
    rc::Rc,
    sync::{
        Arc,
        atomic::{AtomicBool, Ordering},
        mpsc::{self, Receiver, Sender},
    },
    thread::{self, JoinHandle},
    time::{Duration, Instant},
};

enum Command {
    Publish(FileDoc),
    Flush(FileDoc, Sender<std::result::Result<Reply, String>>),
    Pause(bool),
    Stop,
}
struct Reply {
    // A loaded fork when retained; recovery/error paths can fall back to bytes.
    document: Option<FileDoc>,
    projection: Projection,
    status: String,
}
pub struct Update {
    pub changed: bool,
    pub text: String,
    pub status: String,
    pub source_changed: bool,
    pub caret: usize,
    pub selection: usize,
}
struct View {
    text: String,
    offsets: Vec<Option<usize>>,
    ordinal: usize,
    indent: String,
    eol: String,
    bare_bullet: bool,
    /// Raw code-point spans omitted from the editor, including the separator
    /// before an attribute line. Text edits must preserve these causal items.
    hidden: Vec<std::ops::Range<usize>>,
    /// The bullet line itself is a hidden attribute (`- id:: UUID`), so prose
    /// typed before it needs a line of its own.
    leading_attribute: bool,
}
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Outdent {
    #[default]
    Logical,
    AdoptSiblings,
}
pub struct FileEditor {
    pub front: FileDoc,
    anchor: Cursor,
    pre_block: bool,
    attributes_visible: bool,
    legacy: bool,
    repair_checked: bool,
    repairing: bool,
    tx: Sender<Command>,
    rx: Receiver<Reply>,
    worker: Option<JoinHandle<()>>,
    reconciling: Arc<AtomicBool>,
    pub acknowledged: Vec<u8>,
    /// Heads of `acknowledged` inside `front`, when known: the acknowledged
    /// text and identities can then be read from `front` without a load.
    acknowledged_heads: Vec<automerge::ChangeHash>,
    revision: i64,
    pub status: String,
    dirty: bool,
    pub history: Rc<RefCell<History>>,
    /// Where the last structural edit left each block it found: old ordinal
    /// to new ordinal, None for a removed block. Empty when nothing moved.
    survivors: Vec<Option<usize>>,
}

impl FileEditor {
    pub fn open(
        root: &Path,
        database: &Path,
        page: &str,
        ordinal: usize,
        expected: &str,
        peer: Option<SocketAddr>,
    ) -> Result<Self> {
        Self::open_target(root, database, page, Some(ordinal), expected, peer, false, None)
    }
    /// Open everything above the first bullet, including page properties and
    /// blank lines, in the same causal source document as a bullet editor.
    /// A page with no preamble opens an empty insertion region.
    pub fn open_pre_block(
        root: &Path,
        database: &Path,
        page: &str,
        expected: &str,
        peer: Option<SocketAddr>,
    ) -> Result<Self> {
        Self::open_target(root, database, page, None, expected, peer, true, None)
    }
    /// Structural operations address the displayed source by ordinal. Refuse
    /// to apply an ordinal to a retained draft the caller has never displayed.
    pub fn open_structural(
        root: &Path,
        database: &Path,
        page: &str,
        ordinal: usize,
        expected: &str,
        peer: Option<SocketAddr>,
        cache: &mut Option<CachedPage>,
    ) -> Result<Self> {
        Self::open_target(
            root, database, page, Some(ordinal), expected, peer, false, Some(cache),
        )
    }
    #[allow(clippy::too_many_arguments)]
    fn open_target(
        root: &Path,
        database: &Path,
        page: &str,
        ordinal: Option<usize>,
        expected: &str,
        peer: Option<SocketAddr>,
        legacy: bool,
        cache: Option<&mut Option<CachedPage>>,
    ) -> Result<Self> {
        if page.starts_with("whiteboards/") {
            return Err(invalid(
                "Whiteboards are laid out in Logseq; open a card's page to edit it",
            ));
        }
        let graph = if let Some(peer) = peer {
            Some(
                if let Some(identity) = crate::files::existing_graph_id(root)? {
                    identity
                } else {
                    files_net::request(peer, "", "", -1, None, "")?.0.graph
                },
            )
        } else {
            None
        };
        let token = if let Some(graph) = &graph {
            files_net::read_key(database, graph)?
        } else {
            String::new()
        };
        let mut store = FileStore::open(root, database, graph.as_deref())?;
        store.preserve_pre_block = legacy;
        if let Some(peer) = peer {
            if !store.has_page(page)? {
                let (_, state) = files_net::request(peer, &store.graph, page, -1, None, &token)?;
                store.adopt(page, &state)?;
            }
        }
        let structural = cache.is_some();
        store.loaded = cache.and_then(Option::take);
        let projection = store.sync(page, None)?;
        if store.read(page)? != expected {
            return Err(invalid(
                "Page changed since it was displayed; refresh before editing",
            ));
        }
        let front = match store.fork_loaded(page, projection.version) {
            Some(doc) => doc,
            None => FileDoc::load(&projection.state, &store.graph, page)?,
        };
        // After a successful save the baseline is this state: anchor on the
        // front itself instead of loading the same document a second time.
        let baseline = if projection.saved {
            None
        } else {
            Some(FileDoc::load(&store.baseline(page)?, &store.graph, page)?)
        };
        let shown = baseline.as_ref().unwrap_or(&front);
        let source = shown.text()?;
        if structural {
            let draft = if projection.saved { &source } else { &front.text()? };
            if draft != expected {
                return Err(invalid(
                    "Page has a retained draft; resolve it before editing its blocks",
                ));
            }
        }
        let parsed = if legacy {
            SourcePage::parse_pre_block(source.as_bytes().to_vec())?
        } else {
            SourcePage::parse(source.as_bytes().to_vec())?
        };
        let byte_at = if let Some(ordinal) = ordinal {
            parsed
                .blocks
                .get(ordinal)
                .ok_or_else(|| invalid("Block no longer exists"))?
                .start
        } else {
            parsed.raw_pre_block_span().end
        };
        let anchor = shown.cursor(source[..byte_at].chars().count())?;
        let (tx, commands) = mpsc::channel();
        let (updates, rx) = mpsc::channel();
        let path = page.to_owned();
        let acknowledged = store.baseline(page)?;
        let status = if projection.saved && !projection.warning.is_empty() {
            projection.warning.clone()
        } else if projection.saved {
            "Saved".to_owned()
        } else {
            projection.error.clone()
        };
        let acknowledged_heads = if projection.saved {
            projection.heads.clone()
        } else {
            Vec::new()
        };
        let reconciling = store.reconciling.clone();
        let worker =
            thread::spawn(move || worker(store, path, peer, token, commands, updates, projection));
        let editor = Self {
            front,
            anchor,
            pre_block: ordinal.is_none(),
            attributes_visible: false,
            legacy,
            repair_checked: false,
            repairing: false,
            tx,
            rx,
            worker: Some(worker),
            reconciling,
            acknowledged_heads,
            acknowledged,
            revision: -1,
            status,
            dirty: false,
            history: Rc::new(RefCell::new(History::default())),
            survivors: Vec::new(),
        };
        editor.view()?;
        Ok(editor)
    }
    fn parse(&self, bytes: Vec<u8>) -> Result<SourcePage> {
        if self.legacy || self.pre_block {
            SourcePage::parse_pre_block(bytes)
        } else {
            SourcePage::parse(bytes)
        }
    }
    fn parse_draft(&self, bytes: Vec<u8>) -> Result<SourcePage> {
        if self.legacy || self.pre_block {
            SourcePage::parse_pre_block_draft(bytes)
        } else {
            SourcePage::parse_draft(bytes)
        }
    }
    /// Repair in the same pending document as the user's first real edit.
    /// A refused/no-op operation discards the preparation; flushes inside the
    /// structural algorithms cannot publish the preparation on its own.
    fn edit_block<T>(
        &mut self,
        reconcile: bool,
        edit: impl FnOnce(&mut Self) -> Result<T>,
    ) -> Result<T> {
        if self.legacy || self.pre_block || self.repair_checked {
            return edit(self);
        }
        let mut parsed = SourcePage::parse_draft(self.front.text()?.into_bytes())?;
        self.repair_checked = true;
        if !parsed.blocks.first().is_some_and(|b| b.bare) {
            return edit(self);
        }
        if reconcile {
            // Keep the structural algorithms' existing flush barrier: merge
            // outside changes BEFORE preparing their first-bullet repair.
            if !self.flush()? {
                return Err(invalid(format!(
                    "Finish writing the current source before restructuring: {}",
                    self.status
                )));
            }
            parsed = SourcePage::parse_draft(self.front.text()?.into_bytes())?;
            self.repair_checked = true;
            if !parsed.blocks.first().is_some_and(|b| b.bare) {
                return edit(self);
            }
        }
        let source = self.front.text()?;
        let first_at = source[..parsed.blocks[0].start].chars().count();
        let first_target = self.anchor == self.front.cursor(first_at)?;
        let previous = self.front.fork();
        let anchor = self.anchor.clone();
        if let Err(error) = self.front.repair_first_block() {
            self.front = previous;
            self.repair_checked = false;
            return Err(error);
        }
        if first_target {
            let source = self.front.text()?;
            let repaired = SourcePage::parse_draft(source.as_bytes().to_vec())?;
            self.anchor = self
                .front
                .cursor(source[..repaired.blocks[0].start].chars().count())?;
        }
        self.repairing = true;
        let result = edit(self);
        if self.repairing && !self.dirty {
            self.front = previous;
            self.anchor = anchor;
            self.repair_checked = false;
        }
        self.repairing = false;
        result
    }
    #[cfg(test)]
    fn open_legacy(
        root: &Path,
        database: &Path,
        page: &str,
        ordinal: usize,
        expected: &str,
        peer: Option<SocketAddr>,
    ) -> Result<Self> {
        Self::open_target(root, database, page, Some(ordinal), expected, peer, true, None)
    }
    pub fn id(&self) -> Result<String> {
        if self.pre_block {
            return Ok(self.front.pre_block_id());
        }
        let view = self.view()?;
        let page = self.parse_draft(self.front.text()?.into_bytes())?;
        match &page.blocks[view.ordinal].explicit_id {
            Some(id) => Ok(id.clone()),
            None => self.front.source_identity(&self.anchor.to_string(), None),
        }
    }

    /// Publish a durable block identity. Identity is metadata, so assigning it
    /// never enters prose undo history and does not replace the causal anchor.
    /// Like set_collapsed, this queues the normal durable save; flush confirms it.
    pub fn ensure_id(&mut self) -> Result<String> {
        self.edit_block(false, |editor| editor.ensure_id_inner())
    }
    fn ensure_id_inner(&mut self) -> Result<String> {
        self.require_block()?;
        let view = self.view()?;
        let source = self.front.text()?;
        let parsed = self.parse(source.as_bytes().to_vec())?;
        let block = &parsed.blocks[view.ordinal];
        if let Some(id) = &block.explicit_id {
            return Ok(id.clone());
        }
        let id = uuid::Uuid::new_v4().to_string();
        let (start, end, text) = crate::block_ops::id_edit(&source, block, &id)?;
        let mut candidate = self.front.fork();
        candidate.splice(
            source[..start].chars().count(),
            source[start..end].chars().count(),
            &text,
        )?;
        let next = self.parse(candidate.text()?.into_bytes())?;
        let survivor = |i: usize| Some((i, parsed.blocks[i].depth));
        check_outline(
            &parsed,
            &next,
            &Expect {
                count: parsed.blocks.len(),
                survivor: &survivor,
                fresh: &[],
                loose: Some(view.ordinal),
            },
            "Adding an id",
        )?;
        if next.blocks[view.ordinal].explicit_id.as_deref() != Some(id.as_str()) {
            return Err(invalid("Adding an id would change the outline structure"));
        }
        self.front = candidate;
        self.history_boundary();
        self.dirty = true;
        self.status = "Saving…".into();
        self.save();
        Ok(id)
    }

    fn view(&self) -> Result<View> {
        self.view_at(&self.anchor)
    }
    /// The editor's view of the block anchored at `anchor`.
    fn view_at(&self, anchor: &Cursor) -> Result<View> {
        let source = self.front.text()?;
        if self.pre_block {
            return self.pre_block_view(&source);
        }
        let at = self
            .front
            .doc
            .get_cursor_position(self.front.object()?, anchor, None)?;
        if self
            .front
            .doc
            .get_cursor(self.front.object()?, at, None)?
            .to_string()
            != anchor.to_string()
        {
            return Err(invalid(
                "This block was removed externally; its draft remains in recovery history",
            ));
        }
        let parsed = self.parse_draft(source.as_bytes().to_vec())?;
        // The anchor's character index becomes a byte offset once; comparing
        // each block's byte start is O(blocks), not O(blocks x page length).
        let byte_at = source
            .char_indices()
            .nth(at)
            .map_or(source.len(), |(i, _)| i);
        let (ordinal, block) = parsed
            .blocks
            .iter()
            .enumerate()
            .find(|(_, b)| b.start == byte_at)
            .ok_or_else(|| invalid("Block structure changed; close editing to inspect the page"))?;
        if block.bare {
            return self.pre_block_view(&source);
        }
        let raw = &source[block.start..block.end];
        let indent = raw
            .chars()
            .take_while(|c| matches!(c, ' ' | '\t'))
            .collect::<String>();
        let rest = &raw[indent.len()..];
        let bare_bullet = rest == "-" || rest.starts_with("-\n") || rest.starts_with("-\r\n");
        let prefix = indent.len() + if rest.starts_with("- ") { 2 } else { 1 };
        let body = raw[prefix..].trim_end_matches(['\r', '\n']);
        let hidden_bytes = if self.attributes_visible {
            Vec::new()
        } else {
            hidden_id_spans(body)
        };
        let body_chars = source[..block.start + prefix].chars().count();
        let hidden: Vec<_> = hidden_bytes
            .iter()
            .map(|span| {
                body_chars + body[..span.start].chars().count()
                    ..body_chars + body[..span.end].chars().count()
            })
            .collect();
        let eol = if source.contains("\r\n") {
            "\r\n"
        } else {
            "\n"
        }
        .to_owned();
        let continuation = indent.clone() + "  ";
        let mut text = String::new();
        let mut offsets = vec![Some(source[..block.start + prefix].chars().count())];
        let mut raw_chars = offsets[0].unwrap();
        let mut at = 0;
        while at < body.len() {
            if let Some(span) = hidden_bytes.iter().find(|span| span.start == at) {
                raw_chars += body[span.clone()].chars().count();
                at = span.end;
                if span.start == 0 && at < body.len() {
                    // If the bullet's own first line is metadata, omit its
                    // following separator and map the first visible caret to
                    // the next line, rather than inventing an empty first row.
                    let separator = if body[at..].starts_with("\r\n") { 2 } else { 1 };
                    at += separator;
                    raw_chars += separator;
                    if body[at..].starts_with(&continuation) {
                        at += continuation.len();
                        raw_chars += continuation.chars().count();
                    }
                    *offsets.last_mut().unwrap() = Some(raw_chars);
                }
                continue;
            }
            let c = body[at..].chars().next().unwrap();
            at += c.len_utf8();
            raw_chars += 1;
            let c = if c == '\r' && body[at..].starts_with('\n') {
                at += 1;
                raw_chars += 1;
                '\n'
            } else {
                c
            };
            text.push(c);
            if c.len_utf16() == 2 {
                offsets.push(None);
            }
            offsets.push(Some(raw_chars));
            if c == '\n' && body[at..].starts_with(&continuation) {
                at += continuation.len();
                raw_chars += continuation.chars().count();
                *offsets.last_mut().unwrap() = Some(raw_chars);
            }
        }
        Ok(View {
            text,
            offsets,
            ordinal,
            indent,
            eol,
            bare_bullet,
            leading_attribute: hidden_bytes.first().is_some_and(|span| span.start == 0)
                && !body.starts_with(['\r', '\n']),
            hidden,
        })
    }
    pub fn text(&self) -> Result<String> {
        Ok(self.view()?.text)
    }
    /// Show identity and fold properties inline; hidden by default.
    pub fn set_attributes_visible(&mut self, visible: bool) {
        self.attributes_visible = visible;
    }
    /// May change after undo crosses to another editor target in page history.
    pub fn is_pre_block(&self) -> bool {
        self.pre_block
    }
    fn require_block(&self) -> Result<()> {
        if self.pre_block {
            return Err(invalid(
                "Structural operations on pre-block content are not supported",
            ));
        }
        Ok(())
    }
    fn pre_block_view(&self, source: &str) -> Result<View> {
        let parsed = SourcePage::parse_pre_block_draft(source.as_bytes().to_vec())?;
        let raw_span = parsed.raw_pre_block_span();
        let spans = if self.pre_block {
            std::slice::from_ref(&raw_span)
        } else {
            &parsed.pre_block_spans
        };
        let mut text = String::new();
        let mut offsets = Vec::new();
        let (mut byte, mut chars) = (0, 0);
        for span in spans {
            chars += source[byte..span.start].chars().count();
            // The normal bare-first-block view skips properties and maps each
            // boundary to the next content line. The explicit raw view has one
            // contiguous span, including properties and empty insertion slots.
            if !offsets.is_empty() {
                offsets.pop();
            }
            offsets.push(Some(chars));
            let raw = &source[span.clone()];
            let mut input = raw.chars().peekable();
            while let Some(mut c) = input.next() {
                chars += 1;
                if c == '\r' && input.peek() == Some(&'\n') {
                    input.next();
                    chars += 1;
                    c = '\n';
                }
                text.push(c);
                if c.len_utf16() == 2 {
                    offsets.push(None);
                }
                offsets.push(Some(chars));
            }
            byte = span.end;
        }
        if !self.pre_block && !self.legacy {
            // Match the normal bullet view before and after repair: exactly
            // two continuation spaces are layout, including across properties.
            let mut visible = String::new();
            let mut mapped = vec![offsets.first().copied().flatten()];
            let mut units = 0;
            for (line, raw) in text.split_inclusive('\n').enumerate() {
                let strip = if line > 0 && raw.starts_with("  ") {
                    2
                } else {
                    0
                };
                units += strip;
                *mapped.last_mut().unwrap() = offsets[units];
                for c in raw[strip..].chars() {
                    visible.push(c);
                    for _ in 0..c.len_utf16() {
                        units += 1;
                        mapped.push(offsets[units]);
                    }
                }
            }
            text = visible;
            offsets = mapped;
        }
        if offsets.is_empty() {
            let object = self.front.object()?;
            let at = if self.front.doc.length(&object) == 0 {
                0
            } else {
                self.front
                    .doc
                    .get_cursor_position(object, &self.anchor, None)?
            };
            let byte_at = source
                .char_indices()
                .nth(at)
                .map_or(source.len(), |(i, _)| i);
            if byte_at > parsed.preamble_end {
                return Err(invalid(
                    "Pre-block was restructured externally; inspect the page",
                ));
            }
            offsets.push(Some(at));
        }
        Ok(View {
            text,
            offsets,
            ordinal: 0,
            indent: String::new(),
            eol: if source.contains("\r\n") {
                "\r\n"
            } else {
                "\n"
            }
            .into(),
            bare_bullet: false,
            hidden: Vec::new(),
            leading_attribute: false,
        })
    }
    /// Store an origin-page fold as a causal metadata edit, with ordinary undo.
    pub fn set_collapsed(&mut self, collapsed: bool) -> Result<()> {
        self.edit_block(false, |editor| editor.set_collapsed_inner(collapsed))
    }
    fn set_collapsed_inner(&mut self, collapsed: bool) -> Result<()> {
        self.require_block()?;
        let view = self.view()?;
        let source = self.front.text()?;
        let parsed = self.parse(source.as_bytes().to_vec())?;
        let block = &parsed.blocks[view.ordinal];
        let Some((start, end, text)) = crate::block_ops::collapsed_edit(&source, block, collapsed)?
        else {
            return Ok(());
        };
        let at = source[..start].chars().count();
        let delete = source[start..end].chars().count();
        let before = self.position(view.offsets[0].unwrap())?;
        let mut candidate = self.front.fork();
        let patch = file_history::splice(&mut candidate, at, delete, &text)?;
        let next = self.parse(candidate.text()?.into_bytes())?;
        let survivor = |i: usize| Some((i, parsed.blocks[i].depth));
        check_outline(
            &parsed,
            &next,
            &Expect {
                count: parsed.blocks.len(),
                survivor: &survivor,
                fresh: &[],
                loose: Some(view.ordinal),
            },
            "Changing collapsed",
        )?;
        self.front = candidate;
        self.history
            .borrow_mut()
            .push(vec![patch], before.clone(), before, Kind::Separate, None);
        self.dirty = true;
        self.status = "Saving…".into();
        self.save();
        Ok(())
    }

    pub fn splice(&mut self, at: usize, delete: usize, text: &str) -> Result<()> {
        if delete == 0 && text.is_empty() {
            return Ok(());
        }
        self.edit_block(false, |editor| editor.splice_inner(at, delete, text))
    }
    fn splice_inner(&mut self, at: usize, delete: usize, text: &str) -> Result<()> {
        if delete == 0 && text.is_empty() {
            return Ok(());
        }
        let view = self.view()?;
        let start = view
            .offsets
            .get(at)
            .copied()
            .flatten()
            .ok_or_else(|| invalid("Edit splits a Unicode character"))?;
        let end = view
            .offsets
            .get(
                at.checked_add(delete)
                    .ok_or_else(|| invalid("Invalid edit range"))?,
            )
            .copied()
            .flatten()
            .ok_or_else(|| invalid("Edit splits a Unicode character"))?;
        let continuation = if self.pre_block {
            String::new()
        } else {
            view.indent.clone() + "  "
        };
        let (mut insert, identity_separator) = insertion(&view, start, text, &continuation);
        let before = self.position(start)?;
        let mut separator_chars = 0;
        let patches = if self.pre_block {
            let source = self.front.text()?;
            let old = self.parse_draft(source.into_bytes())?;
            let mut intended: Vec<_> = view.text.encode_utf16().collect();
            intended.splice(at..at + delete, text.replace("\r\n", "\n").encode_utf16());
            let mut intended = String::from_utf16(&intended)?;
            // Keep the first bullet on its own line when creating a region or
            // removing its final newline. This separator is part of editor_text.
            // It enters the same causal/history splice as the requested edit.
            if !old.blocks.is_empty() && !intended.is_empty() && !intended.ends_with('\n') {
                insert.push_str(&view.eol);
                intended.push('\n');
                separator_chars = view.eol.chars().count();
            }
            let mut candidate = self.front.fork();
            let patch =
                file_history::splice_pre_block(&mut candidate, start, end - start, &insert)?;
            let next = self.parse_draft(candidate.text()?.into_bytes())?;
            if old.blocks.len() != next.blocks.len()
                || old.bytes[old.raw_pre_block_span().end..]
                    != next.bytes[next.raw_pre_block_span().end..]
                || std::str::from_utf8(&next.bytes[next.raw_pre_block_span()])?
                    .replace("\r\n", "\n")
                    != intended
            {
                return Err(invalid("Pre-block text edit would change bullet structure"));
            }
            self.front = candidate;
            vec![patch]
        } else {
            splice_visible(&mut self.front, &view, start, end, &insert)?
        };
        let after =
            self.position(start + insert.chars().count() - separator_chars - identity_separator)?;
        let kind = if text.chars().count() == 1 && delete == 0 && !text.contains('\n') {
            Kind::Typing
        } else if text.is_empty() && delete <= 2 {
            Kind::Delete
        } else {
            Kind::Separate
        };
        // Use the requested text and the inverse's already captured deletions;
        // do not inspect UTF-16 offsets as character indices or reread the page.
        let ends_word = kind != Kind::Separate
            && (text.chars().any(char::is_whitespace)
                || patches.iter().any(|patch| patch.removes_whitespace()));
        let mut history = self.history.borrow_mut();
        history.push(patches, before, after, kind, None);
        if ends_word {
            history.word_boundary();
        }
        self.dirty = true;
        self.status = "Saving…".into();
        Ok(())
    }
    fn position(&self, raw: usize) -> Result<Position> {
        Ok(Position {
            block: if self.pre_block {
                self.front.pre_block_id()
            } else {
                self.anchor.to_string()
            },
            caret: self.front.cursor(raw)?.to_string(),
        })
    }
    fn range_guard(&self, parsed: &SourcePage, ordinal: usize, through: usize) -> Result<Guard> {
        let source = self.front.text()?;
        let first = &parsed.blocks[ordinal];
        let mut last = &parsed.blocks[through];
        for block in parsed.blocks.iter().skip(through + 1) {
            if block.depth <= first.depth {
                break;
            }
            last = block;
        }
        let at = source[..first.start].chars().count();
        Ok(Guard {
            first: self
                .front
                .doc
                .get_cursor(self.front.object()?, at, None)?
                .to_string(),
            last: self
                .front
                .doc
                .get_cursor(
                    self.front.object()?,
                    source[..last.start].chars().count(),
                    None,
                )?
                .to_string(),
            identities: file_history::identities(
                &self.front,
                at,
                source[..last.end].chars().count(),
            )?,
        })
    }
    /// Set this page's local undo policy: "pause" (default, 750 ms), "word"
    /// (whitespace boundaries, no timer), or "keystroke" (each splice).
    /// Unknown values select "pause". A change ends the current group without
    /// clearing undo/redo or changing the collaboration document.
    pub fn set_undo_grouping(&mut self, mode: &str) {
        self.history.borrow_mut().set_grouping(mode);
    }
    pub fn history_boundary(&self) {
        self.history.borrow_mut().boundary();
    }
    // ---- Structural edits ---------------------------------------------------
    //
    // Every structural edit has one shape: `begin` finishes the draft and reads
    // the page; the operation decides what the outline must look like afterwards
    // (an `Expect`) and splices the source on a fork (a `Change`); `commit`
    // keeps the fork only when the reparse matches the expectation, moves the
    // editor to its landing block and records one undo step guarded by the
    // affected blocks before and after. The operations below are therefore only
    // their own decisions: which lines move, where the editor lands, and what
    // must survive.

    /// Finish the draft and read the page for a structural edit named `verb`.
    fn begin(&mut self, verb: &str) -> Result<(View, String, SourcePage)> {
        self.require_block()?;
        if !self.flush()? {
            return Err(invalid(format!(
                "Finish writing this draft before {verb}: {}",
                self.status
            )));
        }
        let view = self.view()?;
        let source = self.front.text()?;
        let parsed = self.parse(source.as_bytes().to_vec())?;
        Ok((view, source, parsed))
    }
    /// A fork of the document to splice, with the undo step's starting caret
    /// (a raw character index) and the block range it guards before the edit.
    fn change(
        &mut self,
        parsed: &SourcePage,
        before: usize,
        guard: (usize, usize),
    ) -> Result<Change> {
        Ok(Change {
            before: self.position(before)?,
            prior: self.range_guard(parsed, guard.0, guard.1)?,
            candidate: self.front.fork(),
            patches: Vec::new(),
        })
    }
    /// Keep `change` if the page now parses as `expect` says. The editor moves
    /// to `land.ordinal` with its caret at `land.caret` (the content end when
    /// None) and the undo step is guarded by `land.guard`'s block range after
    /// the edit. Returns the caret.
    fn commit(
        &mut self,
        change: Change,
        before: &SourcePage,
        expect: Expect,
        land: Land,
        verb: &str,
    ) -> Result<usize> {
        let next_source = change.candidate.text()?;
        let next = self.parse(next_source.as_bytes().to_vec())?;
        check_outline(before, &next, &expect, verb)?;
        self.survivors = (0..before.blocks.len())
            .map(|i| (expect.survivor)(i).map(|(at, _)| at))
            .collect();
        let block = next
            .blocks
            .get(land.ordinal)
            .ok_or_else(|| invalid("The edited block no longer exists"))?;
        self.anchor = change
            .candidate
            .cursor(next_source[..block.start].chars().count())?;
        self.front = change.candidate;
        let view = self.view()?;
        let caret = land.caret.unwrap_or_else(|| content_end(&view.text));
        let raw = view
            .offsets
            .get(caret)
            .copied()
            .flatten()
            .ok_or_else(|| invalid("Invalid caret"))?;
        let after = self.position(raw)?;
        let guard = self.range_guard(&next, land.guard.0, land.guard.1)?;
        self.history.borrow_mut().push(
            change.patches,
            change.before,
            after,
            Kind::Separate,
            Some((change.prior, guard)),
        );
        self.dirty = true;
        self.status = "Saving…".into();
        self.save();
        Ok(caret)
    }
    /// Where the last structural edit left each block it found (old ordinal to
    /// new ordinal, None for a removed block), consumed once: empty when
    /// nothing moved, so ordinals still correspond.
    pub fn take_survivors(&mut self) -> Vec<Option<usize>> {
        std::mem::take(&mut self.survivors)
    }
    /// The ordinal of the block the shell names `id`.
    fn ordinal_of(&self, id: &str) -> Result<usize> {
        let ids = if self.legacy {
            self.front.pre_block_bullet_identities()?
        } else {
            self.front.block_identities()?
        };
        ids.iter()
            .position(|x| x == id)
            .ok_or_else(|| invalid("The neighboring block changed; refresh and retry"))
    }
    /// A run `ordinal..=last` of siblings at one level, `last` validated (the
    /// block itself when None), so the run can be moved or removed as one.
    fn sibling_run(parsed: &SourcePage, ordinal: usize, last: Option<usize>, verb: &str) -> Result<usize> {
        let last = last.unwrap_or(ordinal);
        let depth = parsed.blocks[ordinal].depth;
        if last < ordinal
            || last >= parsed.blocks.len()
            || parsed.blocks[last].depth != depth
            || (ordinal..=last).any(|i| parsed.blocks[i].depth < depth)
        {
            return Err(invalid(format!(
                "Select sibling blocks at one level to {verb} them together"
            )));
        }
        Ok(last)
    }

    /// Remove an empty leaf into a visible neighbor from the same page. The UI
    /// supplies the visible target so collapsed subtrees do not steal focus.
    /// The block's children, if any, move up one level into its place (asked
    /// 2026-10-21). Returns the caret in the neighbour: its end going backwards.
    pub fn remove_empty(&mut self, backwards: bool, target: &str) -> Result<Option<usize>> {
        self.edit_block(true, |editor| editor.remove_empty_inner(backwards, target))
    }
    fn remove_empty_inner(&mut self, backwards: bool, target: &str) -> Result<Option<usize>> {
        let (view, source, parsed) = self.begin("removing its block")?;
        if !view.text.is_empty()
            || target.is_empty()
            || !parsed.blocks[view.ordinal].properties.is_empty()
        {
            return Ok(None);
        }
        let neighbor = self.ordinal_of(target)?;
        if (backwards && neighbor >= view.ordinal) || (!backwards && neighbor <= view.ordinal) {
            return Err(invalid(
                "The neighboring block changed order; refresh and retry",
            ));
        }
        let (first, caret) = (view.ordinal, (!backwards).then_some(0));
        self.remove_span(&view, &source, &parsed, first, first, Some(neighbor), caret)
            .map(Some)
    }
    /// Remove the run `ordinal..=last` of sibling blocks with their subtrees
    /// as one undo step (asked 2026-10-21: cut or delete whole parents at
    /// once, several at a time). The editor moves to the block after the run,
    /// else the one before it, at its start.
    pub fn remove_run(&mut self, last: Option<usize>) -> Result<usize> {
        self.edit_block(true, |editor| editor.remove_run_inner(last))
    }
    fn remove_run_inner(&mut self, last: Option<usize>) -> Result<usize> {
        let (view, source, parsed) = self.begin("removing blocks")?;
        let last = Self::sibling_run(&parsed, view.ordinal, last, "remove")?;
        let through = parsed.subtree_last(last);
        self.remove_span(&view, &source, &parsed, view.ordinal, through, None, Some(0))
    }
    /// Remove exactly the blocks `ordinal..=last`, whatever their depths, and
    /// promote the blocks that orphans (asked 2026-10-26, "Promote orphaned
    /// blocks": cutting a parent and its first child leaves the second child
    /// in the parent's place). The editor moves to the block now at this
    /// ordinal, else the one before it.
    pub fn remove_rows(&mut self, last: Option<usize>) -> Result<usize> {
        self.edit_block(true, |editor| editor.remove_rows_inner(last))
    }
    fn remove_rows_inner(&mut self, last: Option<usize>) -> Result<usize> {
        let (view, source, parsed) = self.begin("removing blocks")?;
        let last = last.unwrap_or(view.ordinal);
        if last < view.ordinal || last >= parsed.blocks.len() {
            return Err(invalid(
                "Select blocks in page order to remove them together",
            ));
        }
        self.remove_span(&view, &source, &parsed, view.ordinal, last, None, Some(0))
    }
    /// Remove the blocks `first..=last` (the editor's own block first). Every
    /// later block loses one indentation unit per removed ancestor, so an
    /// orphan lands where its nearest surviving ancestor puts it; a run taken
    /// with its subtrees orphans nothing. Removing every block leaves one empty
    /// bullet so the page stays editable. The editor moves to `land`, an
    /// ordinal before the edit, else to the block now at `first` or the one
    /// before it; `caret` is its caret there, the content end when None.
    #[allow(clippy::too_many_arguments)]
    fn remove_span(
        &mut self,
        view: &View,
        source: &str,
        parsed: &SourcePage,
        first: usize,
        last: usize,
        land: Option<usize>,
        caret: Option<usize>,
    ) -> Result<usize> {
        let blocks = &parsed.blocks;
        let lost = crate::markdown::missing_ancestors(blocks, |o| (first..=last).contains(&o));
        let through = (last + 1..blocks.len())
            .take_while(|&i| lost[i] > 0)
            .last()
            .unwrap_or(last);
        let removed = last - first + 1;
        let emptied = removed == blocks.len();
        let count = if emptied { 1 } else { blocks.len() - removed };
        let survivor = |i: usize| {
            (!(first..=last).contains(&i)).then(|| {
                let at = if i < first { i } else { i - removed };
                (at, blocks[i].depth - lost[i])
            })
        };
        let landing = match land {
            Some(old) => survivor(old)
                .map(|(at, _)| at)
                .ok_or_else(|| invalid("The neighboring block changed; refresh and retry"))?,
            None if emptied || last + 1 < blocks.len() => first.min(count - 1),
            None => first - 1,
        };
        let guard = land.unwrap_or(first);
        let mut change = self.change(
            parsed,
            view.offsets[0].unwrap(),
            (
                first.saturating_sub(1).min(guard),
                (through + 1).min(blocks.len() - 1).max(guard),
            ),
        )?;
        // Promotions first, later blocks first, so earlier offsets stay valid;
        // then the removed span, which precedes them all.
        for i in (last + 1..=through).rev() {
            let block = &blocks[i];
            let indent = indent_of(&source[block.start..]);
            let unit = crate::markdown::unit_chars(indent, block.depth);
            if unit == 0 || indent.chars().count() != unit * block.depth {
                return Err(invalid(
                    "Irregular indentation; normalize it before removing these blocks",
                ));
            }
            let strip: String = indent.chars().take(unit * lost[i]).collect();
            change.reindent(
                source,
                block.start..block.end,
                &strip,
                0,
                strip.chars().count(),
                "",
                "A line under these blocks is outside their indentation; source kept",
            )?;
        }
        let at = source[..blocks[first].start].chars().count();
        let end = source[..blocks[last].end].chars().count();
        let replacement = if emptied {
            format!("{}- {}", view.indent, view.eol)
        } else {
            String::new()
        };
        change.splice(at, end - at, &replacement)?;
        let fresh = if emptied { vec![(0, blocks[0].depth)] } else { Vec::new() };
        self.commit(
            change,
            parsed,
            Expect {
                count,
                survivor: &survivor,
                fresh: &fresh,
                loose: None,
            },
            Land {
                ordinal: landing,
                caret,
                guard: (
                    landing.min(first.saturating_sub(1)),
                    landing.max((first + through - last).min(count - 1)),
                ),
            },
            "Removing these blocks",
        )
    }
    /// Backspace at the start or Delete at the end of this block, against the
    /// visible neighbour `other` above (`backwards`) or below: an empty leaf
    /// there is removed and the editor stays put (None: keep the caret); any
    /// other neighbour is joined when `join` allows, else nothing happens.
    pub fn pull(&mut self, other: &str, backwards: bool, join: bool) -> Result<Option<usize>> {
        self.edit_block(true, |editor| editor.pull_inner(other, backwards, join))
    }
    fn pull_inner(&mut self, other: &str, backwards: bool, join: bool) -> Result<Option<usize>> {
        let (view, source, parsed) = self.begin("removing its neighbour")?;
        if other.is_empty() {
            return Ok(None);
        }
        let neighbor = self.ordinal_of(other)?;
        if (backwards && neighbor >= view.ordinal) || (!backwards && neighbor <= view.ordinal) {
            return Err(invalid(
                "The neighboring block changed order; refresh and retry",
            ));
        }
        let block = &parsed.blocks[neighbor];
        if block.text.trim().is_empty() && parsed.subtree_last(neighbor) == neighbor {
            let caret = backwards.then_some(0);
            let land = Some(view.ordinal);
            self.remove_span(&view, &source, &parsed, neighbor, neighbor, land, caret)?;
            return Ok(None);
        }
        if join {
            return self.join_inner(other, backwards);
        }
        Ok(None)
    }
    /// Join two visible blocks' text as Logseq's Backspace and Delete do: going
    /// `backwards` this block joins onto `other` above it, else `other` below
    /// joins onto this one. The keeper retains its properties; both blocks'
    /// children keep their indentation; the joined block's hidden identity is
    /// dropped (its references can dangle). Refused when both have children.
    /// Returns the caret at the seam in the keeper, where the editor lands.
    pub fn join(&mut self, other: &str, backwards: bool) -> Result<Option<usize>> {
        self.edit_block(true, |editor| editor.join_inner(other, backwards))
    }
    fn join_inner(&mut self, other: &str, backwards: bool) -> Result<Option<usize>> {
        let (view, source, parsed) = self.begin("joining its block")?;
        if other.is_empty() {
            return Ok(None);
        }
        let neighbor = self.ordinal_of(other)?;
        let (keeper, joiner) = if backwards {
            (neighbor, view.ordinal)
        } else {
            (view.ordinal, neighbor)
        };
        if joiner <= keeper {
            return Err(invalid(
                "The neighboring block changed order; refresh and retry",
            ));
        }
        let blocks = &parsed.blocks;
        let through = parsed.subtree_last(joiner);
        if through > joiner && parsed.subtree_last(keeper) > keeper {
            return Err(invalid("Both blocks have children; move them first"));
        }
        let keeper_view =
            self.view_at(&self.front.cursor(source[..blocks[keeper].start].chars().count())?)?;
        let joiner_view =
            self.view_at(&self.front.cursor(source[..blocks[joiner].start].chars().count())?)?;
        let content_units = content_end(&keeper_view.text);
        let caret = utf16_prefix(&keeper_view.text, content_units)
            .trim_end_matches(['\r', '\n'])
            .encode_utf16()
            .count();
        let start = keeper_view.offsets[caret].ok_or_else(|| invalid("Invalid content boundary"))?;
        let end = keeper_view.offsets[content_units]
            .ok_or_else(|| invalid("Invalid content boundary"))?;
        let continuation = keeper_view.indent.clone() + "  ";
        let (insert, _) = insertion(&keeper_view, start, &joiner_view.text, &continuation);
        // Drop the later block first, so keeper offsets still address the
        // original source. Its children are deliberately left byte-for-byte.
        let at = source[..blocks[joiner].start].chars().count();
        let end_own = source[..blocks[joiner].end].chars().count();
        let mut change = self.change(&parsed, view.offsets[0].unwrap(), (keeper, through))?;
        change.splice(at, end_own - at, "")?;
        change.splice_visible(&keeper_view, start, end, &insert)?;
        let survivor =
            |i: usize| (i != joiner).then(|| (if i < joiner { i } else { i - 1 }, blocks[i].depth));
        self.commit(
            change,
            &parsed,
            Expect {
                count: blocks.len() - 1,
                survivor: &survivor,
                fresh: &[],
                loose: Some(keeper),
            },
            Land {
                ordinal: keeper,
                caret: Some(caret),
                guard: (keeper, through - 1),
            },
            "Joining here",
        )
        .map(Some)
    }
    pub fn undo(&mut self, redo: bool) -> Result<Option<usize>> {
        // Incorporate durable/external changes before computing the inverse.
        self.flush()?;
        let target = self.history.borrow_mut().apply(&mut self.front, redo)?;
        let Some(target) = target else {
            return Ok(None);
        };
        self.pre_block = target.block == self.front.pre_block_id();
        if self.pre_block {
            self.front.mark_pre_block_edit()?;
        }
        let raw = self.history.borrow().position(&self.front, &target.caret)?;
        if !self.pre_block {
            self.anchor = self.history.borrow().block_cursor(&target.block)?;
        } else {
            let source = self.front.text()?;
            let parsed = self.parse_draft(source.as_bytes().to_vec())?;
            let slot = source[..parsed.raw_pre_block_span().end].chars().count();
            self.anchor = self.front.cursor(slot)?;
        }
        let view = self.view()?;
        let caret = view
            .offsets
            .iter()
            .position(|x| x.is_some_and(|x| x >= raw))
            .unwrap_or(view.offsets.len() - 1);
        self.dirty = true;
        self.status = "Saving…".into();
        self.save();
        Ok(Some(caret))
    }
    /// Change only leading whitespace, retaining the subtree's text identities.
    /// Logical outdenting refuses to reparent following siblings; AdoptSiblings
    /// leaves their source untouched so they become children of this block.
    pub fn indent_block(&mut self, outdent: bool, caret: usize, mode: Outdent) -> Result<bool> {
        self.indent_run(outdent, caret, None, mode)
    }
    /// Indent or outdent a run of sibling blocks as one unit: this block
    /// through `last` (an ordinal at this block's depth; blocks between may
    /// only be deeper), subtrees included. Asked 2026-10-21: a selected list
    /// used to need one outdent per block, from the bottom up.
    /// AdoptSiblings makes later siblings children of the run's final block.
    /// A move with nothing to do (Shift+Tab at the top level, Tab with nothing
    /// above) is a silent no-op: false.
    pub fn indent_run(
        &mut self,
        outdent: bool,
        caret: usize,
        last: Option<usize>,
        mode: Outdent,
    ) -> Result<bool> {
        self.edit_block(true, |editor| {
            editor.indent_run_inner(outdent, caret, last, mode)
        })
    }
    fn indent_run_inner(
        &mut self,
        outdent: bool,
        caret: usize,
        last: Option<usize>,
        mode: Outdent,
    ) -> Result<bool> {
        let (view, source, parsed) = self.begin("indenting")?;
        let last = Self::sibling_run(&parsed, view.ordinal, last, "move")?;
        let blocks = &parsed.blocks;
        let (ordinal, current) = (view.ordinal, &blocks[view.ordinal]);
        let through = parsed.subtree_last(last);
        let neighbor = (0..ordinal).rev().find(|&i| {
            if outdent {
                blocks[i].depth < current.depth
            } else {
                blocks[i].depth <= current.depth
            }
        });
        let (neighbor, parent_depth, parent_indent, guard_last) = match neighbor {
            Some(i) => (i, blocks[i].depth, indent_of(&source[blocks[i].start..]), last),
            // Leading depth-one bullets have an implicit parent in the preamble.
            // Guard all its children, including siblings adopted by the move.
            None if outdent && current.depth == 1 => {
                (0, 0, "", blocks.iter().take_while(|b| b.depth > 0).count() - 1)
            }
            None => return Ok(false),
        };
        let (keep, delete, insert) = if outdent {
            if current.depth != parent_depth + 1 || !view.indent.starts_with(parent_indent) {
                return Err(invalid(
                    "Irregular indentation; normalize it before outdenting",
                ));
            }
            if mode == Outdent::Logical
                && blocks.get(through + 1).is_some_and(|b| b.depth > parent_depth)
            {
                return Err(invalid(
                    "Outdent the later siblings first; this would otherwise make them children of this block",
                ));
            }
            let parent = parent_indent.chars().count();
            (parent, view.indent.chars().count() - parent, String::new())
        } else {
            if parent_depth != current.depth {
                return Ok(false);
            }
            // Follow an existing child prefix where possible; otherwise use a
            // Logseq tab, or two spaces in an already space-indented subtree.
            let unit = blocks
                .get(neighbor + 1)
                .filter(|b| b.depth == current.depth + 1)
                .and_then(|b| indent_of(&source[b.start..]).strip_prefix(parent_indent))
                .filter(|p| !p.is_empty())
                .map_or_else(
                    || {
                        if !view.indent.is_empty() && !view.indent.contains('\t') {
                            "  ".into()
                        } else {
                            "\t".into()
                        }
                    },
                    str::to_owned,
                );
            (view.indent.chars().count(), 0, unit)
        };
        let before = view
            .offsets
            .get(caret)
            .copied()
            .flatten()
            .ok_or_else(|| invalid("Invalid indentation caret"))?;
        let mut change = self.change(&parsed, before, (neighbor, guard_last))?;
        change.reindent(
            &source,
            current.start..blocks[through].end,
            &view.indent,
            keep,
            delete,
            &insert,
            "A continuation line is outside the block indentation; source kept",
        )?;
        let survivor = |i: usize| {
            let depth = blocks[i].depth;
            Some((
                i,
                match ((ordinal..=through).contains(&i), outdent) {
                    (false, _) => depth,
                    (true, true) => depth - 1,
                    (true, false) => depth + 1,
                },
            ))
        };
        self.commit(
            change,
            &parsed,
            Expect {
                count: blocks.len(),
                survivor: &survivor,
                fresh: &[],
                loose: None,
            },
            Land {
                ordinal,
                caret: Some(caret),
                guard: (neighbor, guard_last),
            },
            "Indenting",
        )?;
        Ok(true)
    }
    /// Insert `markdown` after this block's subtree as siblings at its depth
    /// (asked 2026-10-21: paste cut parents elsewhere in the page). Block
    /// Markdown keeps its own child indentation under this block's indent;
    /// plain text makes one block per non-empty line. An empty leaf without
    /// properties is replaced rather than followed. Returns the ordinals of
    /// the first and last top-level pasted blocks and whether the empty leaf
    /// was replaced; the editor moves to the first.
    pub fn insert_markdown(&mut self, markdown: &str) -> Result<(usize, usize, bool)> {
        self.edit_block(true, |editor| editor.insert_markdown_inner(markdown))
    }
    fn insert_markdown_inner(&mut self, markdown: &str) -> Result<(usize, usize, bool)> {
        let (view, source, parsed) = self.begin("pasting")?;
        let blocks = &parsed.blocks;
        let (ordinal, current) = (view.ordinal, &blocks[view.ordinal]);
        let through = parsed.subtree_last(ordinal);
        // Clipboard plain text still makes one block per line. Only actual
        // bullet syntax selects the existing Markdown-paste path.
        let pasted = SourcePage::parse_pre_block(markdown.as_bytes().to_vec())?;
        let text = if pasted.blocks.is_empty() {
            markdown
                .lines()
                .filter(|l| !l.trim().is_empty())
                .map(|l| format!("- {}\n", l.trim()))
                .collect::<String>()
        } else {
            markdown[pasted.blocks[0].start..].to_owned()
        };
        if text.trim().is_empty() {
            return Err(invalid("Nothing to paste"));
        }
        let mut body = String::new();
        for line in text.split_inclusive('\n') {
            let bare = line.trim_end_matches(['\r', '\n']);
            if !bare.trim().is_empty() {
                body.push_str(&view.indent);
                body.push_str(bare);
            }
            body.push_str(&view.eol);
        }
        let pasted = self.parse(body.as_bytes().to_vec())?.blocks;
        let inserted = pasted.len();
        let replace = view.text.is_empty() && current.properties.is_empty() && through == ordinal;
        let (at, delete) = if replace {
            let at = source[..current.start].chars().count();
            (at, source[..current.end].chars().count() - at)
        } else {
            let end = blocks[through].end;
            if end == source.len() && !source.ends_with('\n') {
                body.insert_str(0, &view.eol);
            }
            (source[..end].chars().count(), 0)
        };
        let first = if replace { ordinal } else { through + 1 };
        let last = first
            + pasted
                .iter()
                .rposition(|b| b.depth == current.depth)
                .unwrap_or(0);
        let mut change = self.change(&parsed, view.offsets[0].unwrap(), (ordinal, ordinal))?;
        change.splice(at, delete, &body)?;
        let survivor = |i: usize| {
            (!(replace && i == ordinal)).then(|| {
                let at = if i < first { i } else { i + inserted - usize::from(replace) };
                (at, blocks[i].depth)
            })
        };
        self.commit(
            change,
            &parsed,
            Expect {
                count: blocks.len() + inserted - usize::from(replace),
                survivor: &survivor,
                fresh: &[(first, current.depth)],
                loose: None,
            },
            Land {
                ordinal: first,
                caret: Some(0),
                guard: (first, last),
            },
            "Pasting here",
        )?;
        Ok((first, last, replace))
    }
    /// Split content at the caret. A parent's nonempty tail keeps the original
    /// block's metadata, identity and subtree while its head becomes a fresh
    /// sibling above. Enter at a parent's content end inserts its first child;
    /// other splits make a sibling after the original subtree. A caret at the
    /// very start inserts an empty sibling above.
    pub fn split_block(&mut self, caret: usize, selected: usize) -> Result<()> {
        self.split_block_with_options(caret, selected, false, false)
    }
    /// Enter can outdent an empty final child through the ordinary guarded operation.
    /// `folded` is the shell's effective fold state, including local overrides.
    /// At content end, a folded parent gets a sibling after its subtree.
    pub fn split_block_with_options(
        &mut self,
        caret: usize,
        selected: usize,
        outdent_empty: bool,
        folded: bool,
    ) -> Result<()> {
        self.edit_block(true, |editor| {
            editor.split_block_with_options_inner(caret, selected, outdent_empty, folded)
        })
    }
    fn split_block_with_options_inner(
        &mut self,
        caret: usize,
        selected: usize,
        outdent_empty: bool,
        folded: bool,
    ) -> Result<()> {
        let (view, source, parsed) = self.begin("splitting")?;
        let blocks = &parsed.blocks;
        let (ordinal, current) = (view.ordinal, &blocks[view.ordinal]);
        if outdent_empty
            && caret == selected
            && view.text.trim().is_empty()
            && current.depth > 0
            && blocks
                .iter()
                .skip(ordinal + 1)
                .find(|b| b.depth <= current.depth)
                .is_none_or(|b| b.depth < current.depth)
        {
            self.indent_block(true, caret, Outdent::Logical)?;
            return Ok(());
        }
        let (a, b) = (caret.min(selected), caret.max(selected));
        let start = view
            .offsets
            .get(a)
            .copied()
            .flatten()
            .ok_or_else(|| invalid("Invalid split caret"))?;
        let stop = view
            .offsets
            .get(b)
            .copied()
            .flatten()
            .ok_or_else(|| invalid("Invalid split selection"))?;
        // Property lines are attached metadata. Splitting within/across them
        // would ambiguously duplicate or move identity, so require a text caret.
        let content_units = content_end(&view.text);
        if b > content_units {
            return Err(invalid(
                "Place the caret in block text, before its properties, to split",
            ));
        }
        if a == 0 && b == 0 && content_units > 0 {
            // Enter at the start of a block's text: an empty sibling goes above
            // and the block keeps its text, metadata, subtree and editor.
            let mut change = self.change(&parsed, start, (ordinal, ordinal))?;
            change.insert_bullet(current.start, &view.indent, "", &view.eol)?;
            let survivor = |i: usize| Some((if i < ordinal { i } else { i + 1 }, blocks[i].depth));
            self.commit(
                change,
                &parsed,
                Expect {
                    count: blocks.len() + 1,
                    survivor: &survivor,
                    fresh: &[(ordinal, current.depth)],
                    loose: None,
                },
                Land {
                    ordinal: ordinal + 1,
                    caret: Some(0),
                    guard: (ordinal, ordinal + 1),
                },
                "Inserting a block here",
            )?;
            return Ok(());
        }
        let content_raw =
            view.offsets[content_units].ok_or_else(|| invalid("Invalid content boundary"))?;
        // Both sides of the cut are cleaned, as Logseq does on save: the block
        // being left loses trailing blanks and blank lines, and the new block
        // starts at its first non-blank character. Asked 2026-10-20 after a
        // split made a block whose text was "\n" (a two-line-tall empty editor):
        // whitespace the eye cannot see should not change what Enter does.
        let tail = source
            .chars()
            .enumerate()
            .skip(stop)
            .take(content_raw - stop)
            .filter(|(at, _)| !view.hidden.iter().any(|span| span.contains(at)))
            .map(|(_, c)| c)
            .collect::<String>()
            .trim_start()
            .to_owned();
        let head = utf16_prefix(&view.text, a);
        let cut = view.offsets[head.trim_end().encode_utf16().count()]
            .ok_or_else(|| invalid("Invalid content boundary"))?;
        if parsed.subtree_last(ordinal) > ordinal && !tail.is_empty() {
            // The original bullet is the block's causal identity: leave it on
            // the tail with its metadata and subtree, and make the head fresh.
            let content = utf16_prefix(&view.text, content_units);
            let selected_through = utf16_prefix(&view.text, b);
            let visible_tail = content[selected_through.len()..].trim_start();
            let tail_start = view.offsets[content_units - visible_tail.encode_utf16().count()]
                .ok_or_else(|| invalid("Invalid content boundary"))?;
            let mut change = self.change(&parsed, start, (ordinal, ordinal))?;
            let content_start =
                view.offsets[0].ok_or_else(|| invalid("Invalid content boundary"))?;
            change.splice_visible(&view, content_start, tail_start, "")?;
            let continuation = format!("{}{}  ", view.eol, view.indent);
            let head = head.trim_end().replace('\n', &continuation);
            change.insert_bullet(current.start, &view.indent, &head, &view.eol)?;
            let survivor = |i: usize| Some((if i < ordinal { i } else { i + 1 }, blocks[i].depth));
            self.commit(
                change,
                &parsed,
                Expect {
                    count: blocks.len() + 1,
                    survivor: &survivor,
                    fresh: &[(ordinal, current.depth)],
                    loose: None,
                },
                Land {
                    ordinal: ordinal + 1,
                    caret: Some(0),
                    guard: (ordinal, ordinal + 1),
                },
                "Splitting here (Shift+Enter breaks a line inside code)",
            )?;
            return Ok(());
        }
        let mut change = self.change(&parsed, start, (ordinal, ordinal))?;
        change.splice_visible(&view, cut, content_raw, "")?;
        let shortened = change.candidate.text()?;
        let next = self.parse(shortened.as_bytes().to_vec())?;
        let first = next
            .blocks
            .get(ordinal)
            .ok_or_else(|| invalid("Splitting here would change other Markdown block structure; use Shift+Enter within code"))?;
        let child = next.blocks.get(ordinal + 1).filter(|child| {
            !folded
                && a == b
                && b == content_units
                && content_units > 0
                && child.depth == first.depth + 1
        });
        let (end, indent, new) = match child {
            Some(child) => (child.start, indent_of(&shortened[child.start..]), ordinal + 1),
            None => {
                let last = next.subtree_last(ordinal);
                (next.blocks[last].end, view.indent.as_str(), last + 1)
            }
        };
        change.insert_bullet(end, indent, &tail, &view.eol)?;
        let survivor = |i: usize| Some((if i < new { i } else { i + 1 }, blocks[i].depth));
        self.commit(
            change,
            &parsed,
            Expect {
                count: blocks.len() + 1,
                survivor: &survivor,
                fresh: &[(new, current.depth + usize::from(child.is_some()))],
                loose: None,
            },
            Land {
                ordinal: new,
                caret: Some(0),
                guard: (ordinal, new),
            },
            "Splitting here (Shift+Enter breaks a line inside code)",
        )?;
        Ok(())
    }
    /// An empty sibling after this block's subtree, with the editor in it.
    pub fn add_block(&mut self) -> Result<()> {
        self.edit_block(true, |editor| editor.add_block_inner())
    }
    fn add_block_inner(&mut self) -> Result<()> {
        let (view, source, parsed) = self.begin("adding a block")?;
        let blocks = &parsed.blocks;
        let (ordinal, new) = (view.ordinal, parsed.subtree_last(view.ordinal) + 1);
        let end = blocks[new - 1].end;
        let mut change = self.change(&parsed, source[..end].chars().count(), (ordinal, ordinal))?;
        change.insert_bullet(end, &view.indent, "", &view.eol)?;
        let survivor = |i: usize| Some((if i < new { i } else { i + 1 }, blocks[i].depth));
        self.commit(
            change,
            &parsed,
            Expect {
                count: blocks.len() + 1,
                survivor: &survivor,
                fresh: &[(new, blocks[ordinal].depth)],
                loose: None,
            },
            Land {
                ordinal: new,
                caret: Some(0),
                guard: (ordinal, new),
            },
            "Adding a block here",
        )?;
        Ok(())
    }
    pub fn save(&mut self) {
        if self.dirty {
            self.repairing = false;
            let snapshot = self.front.fork();
            let _ = self.tx.send(Command::Publish(snapshot));
            self.dirty = false;
        }
    }
    pub fn flush(&mut self) -> Result<bool> {
        if self.repairing {
            return Ok(!self.acknowledged_heads.is_empty());
        }
        let (tx, rx) = mpsc::channel();
        let snapshot = self.front.fork();
        self.tx.send(Command::Flush(snapshot, tx))?;
        let deadline = Instant::now() + Duration::from_secs(4);
        let mut reply = loop {
            match rx.recv_timeout(
                Duration::from_secs(1).min(deadline.saturating_duration_since(Instant::now())),
            ) {
                Ok(reply) => break reply.map_err(invalid)?,
                Err(mpsc::RecvTimeoutError::Timeout)
                    if self.reconciling.load(Ordering::Acquire) =>
                {
                    // An unsaved progress reply must be an error: existing
                    // callers treat Ok(false) as a *durable* recoverable draft
                    // and may close/join the editor. Retain typing and the edit.
                    self.status = "Merging an outside change to this page…".into();
                    return Err(invalid(&self.status));
                }
                Err(mpsc::RecvTimeoutError::Timeout) if Instant::now() < deadline => {}
                Err(error) => return Err(error.into()),
            }
        };
        self.merge_reply(&mut reply)?;
        let projection = reply.projection;
        if projection.saved {
            self.acknowledged_heads = projection.heads.clone();
            self.acknowledged = projection.state;
            self.revision = projection.version;
        }
        self.status = if projection.saved && !projection.warning.is_empty() {
            projection.warning
        } else if projection.saved {
            "Saved".into()
        } else {
            projection.error
        };
        self.dirty = false;
        Ok(projection.saved)
    }
    /// Cache only the causal document represented by the last durable reply.
    pub fn cache_acknowledged(&mut self) -> Option<CachedPage> {
        if self.acknowledged_heads.is_empty()
            || self.front.doc.get_heads() != self.acknowledged_heads
        {
            return None;
        }
        Some(CachedPage {
            version: self.revision,
            state: self.acknowledged.clone(),
            doc: self.front.fork(),
        })
    }
    /// The last projected source and its identities, excluding unsaved local edits.
    pub fn acknowledged_page(&mut self) -> Result<(String, Vec<String>)> {
        if self.acknowledged_heads.is_empty() {
            let doc = FileDoc::load(&self.acknowledged, &self.front.graph, &self.front.page)?;
            Ok((doc.text()?, doc.block_identities()?))
        } else {
            let current = self.front.doc.get_heads() == self.acknowledged_heads;
            self.front.page_at(if current {
                None
            } else {
                Some(&self.acknowledged_heads)
            })
        }
    }
    fn merge_reply(&mut self, reply: &mut Reply) -> Result<()> {
        self.repair_checked = false;
        let changed = match &mut reply.document {
            Some(doc) => self.front.merge_doc(doc)?,
            None => self.front.merge(&reply.projection.state)?,
        };
        if changed && !self.pre_block && !self.legacy {
            if let Some(anchor) = self.front.repaired_cursor(&self.anchor)? {
                let at = self
                    .front
                    .doc
                    .get_cursor_position(self.front.object()?, &anchor, None)?;
                let source = self.front.text()?;
                let byte = source
                    .char_indices()
                    .nth(at)
                    .map_or(source.len(), |(i, _)| i);
                let parsed = SourcePage::parse_draft(source.into_bytes())?;
                if parsed.blocks.iter().any(|b| b.start == byte) {
                    self.anchor = anchor;
                }
            }
        }
        Ok(())
    }

    fn acknowledge(&mut self, reply: &Reply, pending: bool) -> bool {
        let changed = reply.projection.saved && reply.projection.version > self.revision;
        if changed {
            self.acknowledged_heads = reply.projection.heads.clone();
            self.acknowledged = reply.projection.state.clone();
            self.revision = reply.projection.version;
        }
        self.status = if reply.projection.saved && (self.dirty || pending) {
            "Saving…".into()
        } else {
            reply.status.clone()
        };
        changed
    }
    pub fn pause(&self, paused: bool) {
        let _ = self.tx.send(Command::Pause(paused));
    }
    pub fn poll(&mut self) -> Result<Update> {
        self.poll_selection(0, 0)
    }
    pub fn poll_selection(&mut self, caret: usize, selection: usize) -> Result<Update> {
        let replies: Vec<_> = self.rx.try_iter().collect();
        if replies.is_empty() {
            return Ok(Update {
                changed: false,
                // No body on an idle poll: avoid reparsing/copying the source
                // page ten times a second just to discover nothing changed.
                text: String::new(),
                status: self.status.clone(),
                source_changed: false,
                caret,
                selection,
            });
        }
        let heads = self.front.doc.get_heads();
        if replies.iter().all(|reply| {
            reply.projection.version < self.revision
                || (!reply.projection.heads.is_empty() && reply.projection.heads == heads)
        }) {
            // These are acknowledgements/status updates for the exact immutable
            // state already displayed. No text or caret identities have changed.
            let mut source_changed = false;
            for reply in replies {
                if reply.projection.version >= self.revision {
                    source_changed |= self.acknowledge(&reply, false);
                }
            }
            return Ok(Update {
                changed: false,
                text: String::new(),
                status: self.status.clone(),
                source_changed,
                caret,
                selection,
            });
        }
        let before = self.text()?;
        let view = self.view()?;
        let at = view
            .offsets
            .get(caret)
            .copied()
            .flatten()
            .ok_or_else(|| invalid("Invalid caret"))?;
        let selected = view
            .offsets
            .get(selection)
            .copied()
            .flatten()
            .ok_or_else(|| invalid("Invalid selection"))?;
        let original: Vec<_> = self
            .front
            .doc
            .list_range(self.front.object()?, ..)
            .map(|item| item.id())
            .collect();
        let mut source_changed = false;
        for mut reply in replies {
            if reply.projection.version < self.revision {
                continue;
            }
            self.merge_reply(&mut reply)?;
            let pending = if reply.projection.heads.is_empty() {
                let mut acknowledged =
                    FileDoc::load(&reply.projection.state, &self.front.graph, &self.front.page)?;
                self.front.doc.get_heads() != acknowledged.doc.get_heads()
            } else {
                self.front.doc.get_heads() != reply.projection.heads
            };
            source_changed |= self.acknowledge(&reply, pending);
        }
        let text = self.text()?;
        let visible: std::collections::BTreeMap<_, _> = self
            .front
            .doc
            .list_range(self.front.object()?, ..)
            .map(|item| (item.id(), item.index))
            .collect();
        let position = |at: usize| carry_caret(&original, &visible, at);
        let view = self.view()?;
        let display = |raw: usize| {
            view.offsets
                .iter()
                .position(|offset| offset.is_some_and(|offset| offset >= raw))
                .unwrap_or(view.offsets.len() - 1)
        };
        Ok(Update {
            changed: text != before,
            text,
            status: self.status.clone(),
            source_changed,
            caret: display(position(at)),
            selection: display(position(selected)),
        })
    }
}
impl Drop for FileEditor {
    fn drop(&mut self) {
        self.save();
        let _ = self.tx.send(Command::Stop);
        if let Some(worker) = self.worker.take() {
            let _ = worker.join();
        }
    }
}


/// A structural edit prepared on a fork of the document: its splices, the undo
/// step's starting caret and the block range guarded before the edit.
struct Change {
    candidate: FileDoc,
    patches: Vec<Patch>,
    before: Position,
    prior: Guard,
}
impl Change {
    fn splice(&mut self, at: usize, delete: usize, text: &str) -> Result<()> {
        self.patches
            .push(file_history::splice(&mut self.candidate, at, delete, text)?);
        Ok(())
    }
    fn splice_visible(&mut self, view: &View, start: usize, end: usize, insert: &str) -> Result<()> {
        self.patches
            .extend(splice_visible(&mut self.candidate, view, start, end, insert)?);
        Ok(())
    }
    /// A new `- tail` bullet at `indent` on its own line at byte `end` of the
    /// text: a separator comes first when the text there does not end a line.
    fn insert_bullet(&mut self, end: usize, indent: &str, tail: &str, eol: &str) -> Result<()> {
        let source = self.candidate.text()?;
        let separator = if end == 0 || source[..end].ends_with('\n') { "" } else { eol };
        let at = source[..end].chars().count();
        self.splice(at, 0, &format!("{separator}{indent}- {tail}{eol}"))
    }
    /// Change the indentation of every non-blank line of `span`, each of which
    /// must start with `prefix`: `delete` characters after the first `keep`
    /// become `insert`. Later lines first, so earlier offsets stay valid.
    #[allow(clippy::too_many_arguments)]
    fn reindent(
        &mut self,
        source: &str,
        span: std::ops::Range<usize>,
        prefix: &str,
        keep: usize,
        delete: usize,
        insert: &str,
        message: &str,
    ) -> Result<()> {
        let mut chars = source[..span.start].chars().count();
        let mut edits = Vec::new();
        for line in source[span].split_inclusive('\n') {
            if !line.trim().is_empty() {
                if !line.starts_with(prefix) {
                    return Err(invalid(message));
                }
                edits.push(chars + keep);
            }
            chars += line.chars().count();
        }
        for at in edits.into_iter().rev() {
            self.splice(at, delete, insert)?;
        }
        Ok(())
    }
}
/// The outline a structural edit must leave: `count` blocks; every old block
/// `i` with `survivor(i)` = Some((ordinal, depth)) found there with its
/// properties and id (except `loose`, whose metadata the edit touches); each
/// `fresh` (ordinal, depth) present.
struct Expect<'a> {
    count: usize,
    survivor: &'a dyn Fn(usize) -> Option<(usize, usize)>,
    fresh: &'a [(usize, usize)],
    loose: Option<usize>,
}
/// Where the editor goes after a structural edit: a block of the new outline,
/// its caret there (UTF-16 units; the content end when None) and the block
/// range the undo step guards afterwards.
struct Land {
    ordinal: usize,
    caret: Option<usize>,
    guard: (usize, usize),
}
fn check_outline(before: &SourcePage, after: &SourcePage, expect: &Expect, verb: &str) -> Result<()> {
    let intact = after.blocks.len() == expect.count
        && before.blocks.iter().enumerate().all(|(i, a)| {
            (expect.survivor)(i).is_none_or(|(at, depth)| {
                after.blocks.get(at).is_some_and(|b| {
                    b.depth == depth
                        && (expect.loose == Some(i)
                            || (a.properties == b.properties && a.explicit_id == b.explicit_id))
                })
            })
        })
        && expect
            .fresh
            .iter()
            .all(|&(at, depth)| after.blocks.get(at).is_some_and(|b| b.depth == depth));
    if intact {
        Ok(())
    } else {
        Err(invalid(format!(
            "{verb} would change other Markdown structure; source kept"
        )))
    }
}
/// `text` as it goes into `view`'s block at raw character `start`, and the
/// length of any trailing separator the caret stays before: newlines become
/// continuation lines, a bare `-` bullet gets its space, and prose typed into
/// a block that is only `- id:: UUID` keeps that property on its own line.
fn insertion(view: &View, start: usize, text: &str, continuation: &str) -> (String, usize) {
    let line = view.eol.clone() + continuation;
    let mut insert = text.replace("\r\n", "\n").replace('\n', &line);
    let mut separator = 0;
    if !insert.is_empty() {
        if view.bare_bullet {
            // Logseq also writes an empty block as just `-`. Its first edit
            // needs the separator, or `#` would produce `-#` and erase this
            // block from the parsed outline while the editor is still open.
            insert.insert(0, ' ');
        }
        if view.leading_attribute && view.hidden.first().is_some_and(|span| span.start == start) {
            separator = line.chars().count();
            insert.push_str(&line);
        }
    }
    (insert, separator)
}
/// Where a caret goes when the text under it changes: it stays after the
/// character it followed. If that character is gone, it lands before the next
/// character that survived, else after the last one before it that survived,
/// else at the end. `original` lists the character identities the caret was
/// taken against, `visible` maps the identities still present to their index.
fn carry_caret<I: Ord>(original: &[I], visible: &std::collections::BTreeMap<I, usize>, at: usize) -> usize {
    if at == 0 {
        return 0;
    }
    if let Some(at) = visible.get(&original[at - 1]) {
        return *at + 1;
    }
    if let Some(at) = original[at..].iter().find_map(|id| visible.get(id)) {
        return *at;
    }
    original[..at]
        .iter()
        .rev()
        .find_map(|id| visible.get(id))
        .map(|at| *at + 1)
        .unwrap_or(visible.len())
}
/// The first `units` UTF-16 code units of `text`, as the editor counts carets.
fn utf16_prefix(text: &str, units: usize) -> String {
    let mut seen = 0;
    text.chars()
        .take_while(|c| {
            seen += c.len_utf16();
            seen <= units
        })
        .collect()
}

/// Hide valid identity/fold metadata, never fenced examples or invalid drafts.
/// The preceding EOL belongs to the hidden line, so an attribute at EOF adds no
/// visible blank line and the end caret remains before the metadata.
fn hidden_id_spans(body: &str) -> Vec<std::ops::Range<usize>> {
    let mut spans: Vec<std::ops::Range<usize>> = Vec::new();
    let mut fences = Fences::default();
    let mut offset = 0;
    for raw in body.split_inclusive('\n') {
        let line = raw.trim_end_matches(['\r', '\n']);
        if !fences.code(line)
            && crate::markdown::property(line).is_some_and(|(key, value)| {
                (key == "id" && uuid::Uuid::parse_str(&value).is_ok())
                    || (key == "collapsed" && matches!(value.as_str(), "true" | "false"))
            })
        {
            let start = if body[..offset].ends_with("\r\n") {
                offset - 2
            } else if offset > 0 {
                offset - 1
            } else {
                0
            };
            let end = offset + line.len();
            if let Some(last) = spans.last_mut().filter(|last| last.end == start) {
                last.end = end;
            } else {
                spans.push(start..end);
            }
        }
        offset += raw.len();
    }
    spans
}

/// Delete visible runs back to front, leaving hidden metadata's causal items
/// intact. Preserve its following line separator too when a selection crosses
/// it, so the surviving id cannot fuse with another property or prose line.
fn splice_visible(
    doc: &mut FileDoc,
    view: &View,
    start: usize,
    end: usize,
    insert: &str,
) -> Result<Vec<file_history::Patch>> {
    if !view
        .hidden
        .iter()
        .any(|span| span.start < end && span.end > start)
    {
        return Ok(vec![file_history::splice(doc, start, end - start, insert)?]);
    }
    let mut patches = Vec::new();
    let mut ranges = Vec::new();
    let mut at = start;
    let mut source = None;
    for hidden in &view.hidden {
        if hidden.end <= start || hidden.start >= end {
            continue;
        }
        if at < hidden.start {
            ranges.push(at..hidden.start);
        }
        let text = match &source {
            Some(text) => text,
            None => source.insert(doc.text()?),
        };
        let separator: String = text.chars().skip(hidden.end).take(2).collect();
        let eol = if text.chars().nth(end).is_none_or(|c| c == '\r' || c == '\n') {
            0
        } else if separator.starts_with("\r\n") {
            2
        } else {
            usize::from(separator.starts_with('\n'))
        };
        at = end.min(hidden.end + eol);
    }
    if at < end {
        ranges.push(at..end);
    }
    // An oversized insertion must not leave preceding deletions applied
    // without undo history. Only cross-metadata replacements need this fork.
    let mut candidate = doc.fork();
    for range in ranges.into_iter().rev() {
        patches.push(file_history::splice(
            &mut candidate,
            range.start,
            range.len(),
            "",
        )?);
    }
    if !insert.is_empty() {
        patches.push(file_history::splice(&mut candidate, start, 0, insert)?);
    }
    *doc = candidate;
    Ok(patches)
}

// Metadata stays attached to its block; text navigation ends before properties.
fn content_end(text: &str) -> usize {
    let mut metadata = text.len();
    let mut fences = Fences::default();
    let mut offset = 0;
    for line in text.split_inclusive('\n') {
        if !fences.code(line) && crate::markdown::property(line).is_some() {
            metadata = metadata.min(offset);
        }
        offset += line.len();
    }
    text[..metadata]
        .encode_utf16()
        .count()
        .saturating_sub(usize::from(
            metadata < text.len() && text[..metadata].ends_with('\n'),
        ))
}

fn worker(
    mut store: FileStore,
    page: String,
    peer: Option<SocketAddr>,
    token: String,
    commands: Receiver<Command>,
    updates: Sender<Reply>,
    mut current: Projection,
) {
    let mut incoming = None;
    let mut paused = false;
    let mut stopping = false;
    let mut scan = Instant::now();
    let mut network = Instant::now();
    let mut remote_version = -1;
    let mut sent = -1;
    let mut published = (-1, String::new());
    let mut transport = "connecting".to_owned();
    loop {
        let mut acknowledgements = Vec::new();
        match commands.recv_timeout(Duration::from_millis(80)) {
            Ok(Command::Publish(snapshot)) => {
                incoming = Some(snapshot);
                scan = Instant::now();
            }
            Ok(Command::Flush(snapshot, ack)) => {
                incoming = Some(snapshot);
                acknowledgements.push(ack);
                scan = Instant::now();
            }
            Ok(Command::Pause(value)) => {
                paused = value;
                network = Instant::now();
            }
            Ok(Command::Stop) => stopping = true,
            Err(mpsc::RecvTimeoutError::Disconnected) => stopping = true,
            Err(_) => {}
        }
        while let Ok(command) = commands.try_recv() {
            match command {
                Command::Publish(snapshot) => {
                    incoming = Some(snapshot);
                    scan = Instant::now();
                }
                Command::Flush(snapshot, ack) => {
                    incoming = Some(snapshot);
                    acknowledgements.push(ack);
                    scan = Instant::now();
                }
                Command::Pause(value) => paused = value,
                Command::Stop => stopping = true,
            }
        }
        if Instant::now() >= scan || stopping {
            let result = if stopping {
                store.try_sync_document(&page, incoming.as_mut())
            } else {
                store.sync_document(&page, incoming.as_mut())
            };
            scan = Instant::now() + Duration::from_millis(500);
            for ack in acknowledgements {
                let _ = ack.send(
                    result
                        .as_ref()
                        .map(|p| Reply {
                            document: store.fork_loaded(&page, p.version),
                            projection: p.clone(),
                            status: String::new(),
                        })
                        .map_err(|e| e.to_string()),
                );
            }
            match result {
                Ok(value) => {
                    current = value;
                    incoming = None;
                }
                Err(e) => {
                    current.saved = false;
                    current.error = e.to_string();
                }
            }
        }
        if let Some(peer) = peer {
            if !paused && !stopping && Instant::now() >= network {
                match files_net::request(
                    peer,
                    &store.graph,
                    &page,
                    remote_version,
                    if sent != current.version {
                        Some(&current.state)
                    } else {
                        None
                    },
                    &token,
                ) {
                    Ok((header, state)) => {
                        remote_version = header.version;
                        sent = current.version;
                        if !state.is_empty() {
                            match store.sync(&page, Some(&state)) {
                                Ok(value) => {
                                    current = value;
                                }
                                Err(e) => {
                                    current.saved = false;
                                    current.error = e.to_string();
                                }
                            }
                        }
                        transport = if header.saved {
                            "synced"
                        } else {
                            "remote draft pending"
                        }
                        .into();
                    }
                    Err(e) => transport = format!("offline · {e}"),
                }
                network = Instant::now() + Duration::from_secs(1);
            }
        }
        let status = if !current.saved {
            current.error.clone()
        } else if !current.warning.is_empty() {
            current.warning.clone()
        } else if peer.is_none() {
            "Saved".into()
        } else if paused {
            "Saved locally · sync paused".into()
        } else if transport == "synced" && sent != current.version {
            "Saved locally · sync pending".into()
        } else {
            format!("Saved locally · {transport}")
        };
        let signature = (current.version, status.clone());
        if signature != published {
            published = signature;
            let _ = updates.send(Reply {
                document: store.fork_loaded(&page, current.version),
                projection: current.clone(),
                status,
            });
        }
        if stopping {
            break;
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::fs;

    // Reproduction only: real graph copies, real worker, no GUI or live database.
    // Requires the owner's disposable fixture (or LEYLINE_FREEZE_FIXTURE).
    #[cfg(unix)]
    mod freeze_repro {
        use super::*;
        use std::{
            io::{BufRead, BufReader, Write},
            os::unix::fs::{MetadataExt, PermissionsExt, symlink},
            panic::{AssertUnwindSafe, catch_unwind, resume_unwind},
            path::PathBuf,
            process::{Child, Command as Process, Stdio},
        };

        // These wall-clock probes share the host's CPU budget. Acquire before
        // starting the watchdog, so parallel cargo test cannot starve their input.
        static SERIAL: std::sync::Mutex<()> = std::sync::Mutex::new(());

        enum Event {
            Polling(Instant),
            Answered,
            Done(thread::Result<()>),
        }
        #[derive(Default)]
        struct Polls {
            count: usize,
            changed: usize,
            unavailable: usize,
            max: Duration,
        }
        struct Probe {
            events: Sender<Event>,
            polls: Polls,
        }
        impl Probe {
            fn poll(&mut self, editor: &mut FileEditor) {
                let start = Instant::now();
                self.events.send(Event::Polling(start)).unwrap();
                let reply = editor.poll_selection(0, 0).unwrap();
                let elapsed = start.elapsed();
                self.events.send(Event::Answered).unwrap();
                self.polls.count += 1;
                self.polls.changed += usize::from(reply.source_changed);
                self.polls.unavailable += usize::from(reply.status.contains("source unavailable"));
                self.polls.max = self.polls.max.max(elapsed);
                assert!(elapsed < Duration::from_secs(2), "poll blocked {elapsed:?}");
            }
        }
        // A stuck poll fails at 2 s; setup, flush, Drop and writer joins are also
        // covered by an absolute 30 s deadline. Never join a stuck test body.
        fn bounded(body: impl FnOnce(&mut Probe) + Send + 'static) {
            let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
            let (tx, rx) = mpsc::channel();
            thread::spawn(move || {
                let mut probe = Probe {
                    events: tx.clone(),
                    polls: Polls::default(),
                };
                let result = catch_unwind(AssertUnwindSafe(|| body(&mut probe)));
                let _ = tx.send(Event::Done(result));
            });
            let deadline = Instant::now() + Duration::from_secs(30);
            let mut poll_deadline = deadline;
            loop {
                let remaining = deadline
                    .min(poll_deadline)
                    .saturating_duration_since(Instant::now());
                match rx.recv_timeout(remaining) {
                    Ok(Event::Polling(start)) => poll_deadline = start + Duration::from_secs(2),
                    Ok(Event::Answered) => poll_deadline = deadline,
                    Ok(Event::Done(Ok(()))) => return,
                    Ok(Event::Done(Err(panic))) => resume_unwind(panic),
                    Err(error) => {
                        panic!("freeze repro watchdog: {error}; poll limit 2 s, body limit 30 s")
                    }
                }
            }
        }

        #[test]
        fn external_line_ending_conversion_keeps_typing_on_its_line() {
            bounded(|_| {
                for (original, outside, expected) in [
                    (
                        "- before\n- target\n- after\n",
                        "- before\r\n- target\r\n- after\r\n",
                        "- before\r\n- targetXYZ\r\n- after\r\n",
                    ),
                    (
                        "- before\r\n- target\r\n- after\r\n",
                        "- before\n- target\n- after\n",
                        "- before\n- targetXYZ\n- after\n",
                    ),
                ] {
                    let (root, db) = setup(original);
                    let path = root.join("pages/A.md");
                    let mut editor =
                        FileEditor::open(&root, &db, "pages/A.md", 1, original, None).unwrap();
                    fs::write(&path, outside).unwrap();
                    // Wait for the real worker's external merge, without letting
                    // the front consume it yet: input can precede the next GUI poll.
                    let (tx, rx) = mpsc::channel();
                    let pending = std::mem::replace(&mut editor.rx, rx);
                    let deadline = Instant::now() + Duration::from_secs(3);
                    loop {
                        let reply = pending
                            .recv_timeout(deadline.saturating_duration_since(Instant::now()))
                            .unwrap();
                        let source = FileDoc::load(
                            &reply.projection.state,
                            &editor.front.graph,
                            "pages/A.md",
                        )
                        .unwrap()
                        .text()
                        .unwrap();
                        if source == outside {
                            tx.send(reply).unwrap();
                            break;
                        }
                    }
                    // Merely opening/reconciling must preserve the outside bytes.
                    assert_eq!(fs::read_to_string(&path).unwrap(), outside);
                    editor.history_boundary();
                    editor.splice(6, 0, "X").unwrap();
                    let update = editor.poll_selection(7, 7).unwrap();
                    editor.rx = pending;
                    let mut caret = update.caret;
                    for letter in ["Y", "Z"] {
                        editor.history_boundary();
                        editor.splice(caret, 0, letter).unwrap();
                        caret += 1;
                        caret = editor.poll_selection(caret, caret).unwrap().caret;
                    }
                    assert!(editor.flush().unwrap());
                    let saved = fs::read_to_string(&path).unwrap();
                    eprintln!("line ending conversion saved {saved:?}");
                    assert_eq!(
                        SourcePage::parse(saved.as_bytes().to_vec())
                            .unwrap()
                            .blocks
                            .len(),
                        3
                    );
                    assert_eq!(saved, expected);
                    assert_eq!(editor.text().unwrap(), "targetXYZ");
                    for _ in 0..3 {
                        editor.undo(false).unwrap();
                    }
                    assert!(editor.flush().unwrap());
                    assert_eq!(fs::read_to_string(&path).unwrap(), outside);
                    for _ in 0..3 {
                        editor.undo(true).unwrap();
                    }
                    assert!(editor.flush().unwrap());
                    assert_eq!(fs::read_to_string(&path).unwrap(), expected);
                    drop(editor);
                    fs::remove_dir_all(root).unwrap();
                }
            });
        }

        struct Fixture {
            scratch: PathBuf,
            root: PathBuf,
            db: PathBuf,
            page: String,
        }
        /// The pristine graph these probes copy. `LEYLINE_FREEZE_FIXTURE` names
        /// it explicitly and must exist; otherwise the owner's disposable copy
        /// is used when present, and a machine without it skips the probe with
        /// a note (the laptop's update script used to need `--skip freeze_repro`).
        fn fixture_source() -> Option<PathBuf> {
            if let Some(named) = std::env::var_os("LEYLINE_FREEZE_FIXTURE") {
                let named = PathBuf::from(named);
                assert!(named.is_dir(), "missing freeze fixture: {}", named.display());
                return Some(named);
            }
            let default = PathBuf::from("/tmp/leyline-freeze/pristine");
            if default.is_dir() {
                Some(default)
            } else {
                eprintln!(
                    "SKIPPED freeze probe: no fixture at {} (set LEYLINE_FREEZE_FIXTURE)",
                    default.display()
                );
                None
            }
        }
        impl Fixture {
            fn new(normalizer: bool) -> Option<Self> {
                let source = fixture_source()?;
                fn copy(source: &Path, target: &Path) {
                    fs::create_dir_all(target).unwrap();
                    for entry in fs::read_dir(source).unwrap() {
                        let entry = entry.unwrap();
                        let kind = entry.file_type().unwrap();
                        let to = target.join(entry.file_name());
                        if kind.is_dir() {
                            copy(&entry.path(), &to);
                        } else {
                            assert!(
                                kind.is_file(),
                                "fixture must contain only regular files/directories"
                            );
                            fs::copy(entry.path(), to).unwrap();
                        }
                    }
                }
                let scratch = std::env::temp_dir()
                    .join(format!("leyline-freeze-repro-{}", uuid::Uuid::new_v4()));
                let root = scratch.join("graph");
                copy(&source, &root);
                let largest = fs::read_dir(root.join("pages"))
                    .unwrap()
                    .map(|e| e.unwrap().path())
                    .filter(|p| p.extension().is_some_and(|e| e == "md"))
                    .max_by_key(|p| fs::metadata(p).unwrap().len())
                    .unwrap();
                let page = format!("pages/{}", largest.file_name().unwrap().to_str().unwrap());
                eprintln!(
                    "fixture {page}: {} bytes",
                    fs::metadata(&largest).unwrap().len()
                );
                if normalizer {
                    fs::OpenOptions::new()
                        .append(true)
                        .open(&largest)
                        .unwrap()
                        .write_all(b"\n- freeze-normalizer\n  collapsed:: false\n")
                        .unwrap();
                }
                let db = scratch.join("data/leyline/files.sqlite");
                Some(Self {
                    scratch,
                    root,
                    db,
                    page,
                })
            }
            fn path(&self) -> PathBuf {
                self.root.join(&self.page)
            }
            fn editor(&self) -> FileEditor {
                FileEditor::open(
                    &self.root,
                    &self.db,
                    &self.page,
                    0,
                    &fs::read_to_string(self.path()).unwrap(),
                    None,
                )
                .unwrap()
            }
        }
        impl Drop for Fixture {
            fn drop(&mut self) {
                fs::remove_dir_all(&self.scratch).unwrap();
            }
        }

        #[derive(Clone, Copy, Debug)]
        enum Pattern {
            Append,
            Truncate,
            Rename,
            Delete,
            Contention,
            Normalize,
            Storm,
            Directory,
            Symlink,
            Unreadable,
        }
        fn source_unavailable(pattern: Pattern) -> bool {
            matches!(
                pattern,
                Pattern::Delete | Pattern::Directory | Pattern::Symlink | Pattern::Unreadable
            )
        }
        #[derive(Default, Debug)]
        struct Writes {
            count: usize,
            inode_changes: usize,
            quiet_start: Option<usize>,
            quiet_end: Option<usize>,
        }
        fn writer(
            f: &Fixture,
            pattern: Pattern,
            duration: Duration,
            ready: Sender<()>,
            restore: Receiver<()>,
        ) -> JoinHandle<Writes> {
            let path = f.path();
            let root = f.root.clone();
            let db = f.db.clone();
            let page = f.page.clone();
            thread::spawn(move || {
                let mut stats = Writes::default();
                let start = Instant::now();
                if source_unavailable(pattern) {
                    let parked = path.with_extension("parked");
                    let permissions = fs::metadata(&path).unwrap().permissions();
                    let original = fs::read(&path).unwrap();
                    match pattern {
                        Pattern::Delete => fs::remove_file(&path).unwrap(),
                        Pattern::Directory => {
                            fs::rename(&path, &parked).unwrap();
                            fs::create_dir(&path).unwrap();
                        }
                        Pattern::Symlink => {
                            fs::rename(&path, &parked).unwrap();
                            symlink(&parked, &path).unwrap();
                        }
                        Pattern::Unreadable => {
                            fs::set_permissions(&path, fs::Permissions::from_mode(0o0)).unwrap();
                            assert_eq!(
                                fs::read(&path).unwrap_err().kind(),
                                std::io::ErrorKind::PermissionDenied,
                                "chmod probe needs an unprivileged test process"
                            );
                        }
                        _ => unreachable!(),
                    }
                    // Hold the outage through typing and durable acknowledgement;
                    // a fixed sleep can end before a large-page splice returns.
                    ready.send(()).unwrap();
                    let restored = restore.recv_timeout(Duration::from_secs(20));
                    match pattern {
                        Pattern::Delete => fs::write(&path, original).unwrap(),
                        Pattern::Directory => {
                            fs::remove_dir(&path).unwrap();
                            fs::rename(&parked, &path).unwrap();
                        }
                        Pattern::Symlink => {
                            fs::remove_file(&path).unwrap();
                            fs::rename(&parked, &path).unwrap();
                        }
                        Pattern::Unreadable => fs::set_permissions(&path, permissions).unwrap(),
                        _ => unreachable!(),
                    }
                    restored.unwrap();
                    stats.count = 1;
                    return stats;
                }
                let mut other = matches!(pattern, Pattern::Contention)
                    .then(|| FileStore::open(&root, &db, None).unwrap());
                let mut last = fs::read_to_string(&path).unwrap();
                let mut next = start;
                while start.elapsed() < duration {
                    if matches!(pattern, Pattern::Normalize) {
                        if start.elapsed() >= Duration::from_secs(8) && stats.quiet_start.is_none()
                        {
                            stats.quiet_start = Some(stats.count);
                        }
                        if start.elapsed() >= Duration::from_secs(9) && stats.quiet_end.is_none() {
                            stats.quiet_end = Some(stats.count);
                        }
                        let current = fs::read_to_string(&path).unwrap();
                        if current == last {
                            thread::sleep(Duration::from_millis(10));
                            continue;
                        }
                        thread::sleep(Duration::from_millis(200));
                        let current = fs::read_to_string(&path).unwrap();
                        let (from, to) =
                            if current.contains("- freeze-normalizer\n  collapsed:: true\n") {
                                (
                                    "- freeze-normalizer\n  collapsed:: true\n",
                                    "- freeze-normalizer\n  collapsed:: false\n",
                                )
                            } else {
                                (
                                    "- freeze-normalizer\n  collapsed:: false\n",
                                    "- freeze-normalizer\n  collapsed:: true\n",
                                )
                            };
                        assert!(current.contains(from), "normalizer block lost");
                        last = current.replacen(from, to, 1);
                        fs::write(&path, &last).unwrap();
                        stats.count += 1;
                        eprintln!(
                            "normalizer rewrite {} at {:?}",
                            stats.count,
                            start.elapsed()
                        );
                        if stats.count == 16 {
                            break;
                        } // A runaway is a finding, not an endless test.
                        continue;
                    }
                    if let Some(store) = &mut other {
                        assert!(store.sync_document(&page, None).unwrap().saved);
                    } else {
                        let inode = fs::metadata(&path).unwrap().ino();
                        if matches!(pattern, Pattern::Append) {
                            writeln!(
                                fs::OpenOptions::new().append(true).open(&path).unwrap(),
                                "\n- freeze-external-{}",
                                stats.count
                            )
                            .unwrap();
                        } else {
                            let mut text = fs::read_to_string(&path).unwrap();
                            text.push_str(&format!("\n- freeze-external-{}\n", stats.count));
                            match pattern {
                                Pattern::Truncate => {
                                    let mut file = fs::File::create(&path).unwrap();
                                    thread::sleep(Duration::from_millis(25));
                                    file.write_all(text.as_bytes()).unwrap();
                                }
                                Pattern::Rename => {
                                    let temp = path.with_extension("external-tmp");
                                    fs::write(&temp, text).unwrap();
                                    fs::rename(temp, &path).unwrap();
                                    assert_ne!(fs::metadata(&path).unwrap().ino(), inode);
                                    stats.inode_changes += 1;
                                }
                                Pattern::Storm => fs::write(&path, text).unwrap(),
                                _ => unreachable!(),
                            }
                        }
                    }
                    stats.count += 1;
                    next += Duration::from_millis(if matches!(pattern, Pattern::Storm) {
                        50
                    } else {
                        500
                    });
                    thread::sleep(next.saturating_duration_since(Instant::now()));
                }
                stats
            })
        }
        fn exercise(probe: &mut Probe, pattern: Pattern) {
            let Some(f) = Fixture::new(matches!(pattern, Pattern::Normalize)) else { return };
            let mut editor = f.editor();
            // Measure idle first, before attributing a slow poll to an edit.
            for _ in 0..3 {
                probe.poll(&mut editor);
                thread::sleep(Duration::from_millis(100));
            }
            eprintln!("{pattern:?} idle max poll {:?}", probe.polls.max);
            let duration = Duration::from_secs(match pattern {
                Pattern::Storm => 10,
                Pattern::Normalize => 10,
                // Inputs are due at 0.15, 1.15 and 2.15 s, and a poll may
                // legitimately take up to 2 s. Exercise outside edits for at
                // least 5 s; late inputs still run under the body watchdog.
                _ => 5,
            });
            let (ready, unavailable) = mpsc::channel();
            let (restore, restored) = mpsc::channel();
            let external = writer(&f, pattern, duration, ready, restored);
            if source_unavailable(pattern) {
                unavailable.recv_timeout(Duration::from_secs(2)).unwrap();
            }
            let start = Instant::now();
            let mut tokens = Vec::new();
            let mut next_type = Duration::from_millis(150);
            while start.elapsed() < duration || tokens.len() < 3 {
                if start.elapsed() >= next_type && tokens.len() < 3 {
                    let token = format!("FREEZE_TYPED_{} ", tokens.len());
                    editor.splice(0, 0, &token).unwrap();
                    editor.save();
                    tokens.push(token);
                    eprintln!(
                        "{pattern:?}: typed {} at {:?}",
                        tokens.len(),
                        start.elapsed()
                    );
                    next_type += Duration::from_secs(1);
                }
                probe.poll(&mut editor);
                thread::sleep(Duration::from_millis(100));
            }
            if source_unavailable(pattern) {
                let deadline = Instant::now() + Duration::from_secs(5);
                loop {
                    probe.poll(&mut editor);
                    let draft = crate::files::recover(&f.root, &f.db, &f.page).unwrap();
                    if probe.polls.unavailable > 0 && tokens.iter().all(|t| draft.contains(t)) {
                        break;
                    }
                    assert!(
                        Instant::now() < deadline,
                        "unavailable source draft not acknowledged"
                    );
                    thread::sleep(Duration::from_millis(100));
                }
                restore.send(()).unwrap();
            }
            let writes = external.join().unwrap();
            eprintln!(
                "{pattern:?}: writes {writes:?}, polls {}, changed {}, unavailable {}, max poll {:?}, elapsed {:?}",
                probe.polls.count,
                probe.polls.changed,
                probe.polls.unavailable,
                probe.polls.max,
                start.elapsed()
            );
            assert!(writes.count > 0, "external writer never ran");
            assert_eq!(tokens.len(), 3, "typing schedule did not run");
            // Stop external activity, then verify the live replica, actual file
            // and independently reloaded durable draft all retain typed text.
            let flush = Instant::now();
            if source_unavailable(pattern) {
                // A flush here would mask a broken background retry. No new
                // command or keystroke may be needed once the source returns.
                loop {
                    probe.poll(&mut editor);
                    let disk = fs::read_to_string(f.path()).unwrap();
                    if tokens.iter().all(|t| disk.contains(t)) {
                        break;
                    }
                    assert!(
                        flush.elapsed() < Duration::from_secs(5),
                        "restored source did not receive the durable draft without another save"
                    );
                    thread::sleep(Duration::from_millis(100));
                }
            } else {
                loop {
                    match editor.flush() {
                        Ok(saved) => {
                            assert!(saved, "{}", editor.status);
                            break;
                        }
                        Err(e) if e.to_string() == "Merging an outside change to this page…" => {}
                        Err(e) => panic!("flush failed: {e}"),
                    }
                    thread::sleep(Duration::from_millis(100));
                }
            }
            probe.poll(&mut editor);
            let flush_elapsed = flush.elapsed();
            let live = editor.front.text().unwrap();
            let drop_start = Instant::now();
            drop(editor);
            eprintln!(
                "{pattern:?}: flush+poll {:?}, drop {:?}",
                flush_elapsed,
                drop_start.elapsed()
            );
            let disk = fs::read_to_string(f.path()).unwrap();
            let recovered = crate::files::recover(&f.root, &f.db, &f.page).unwrap();
            if source_unavailable(pattern) {
                assert!(
                    probe.polls.unavailable > 0,
                    "worker did not observe the unavailable source"
                );
            } else if !matches!(pattern, Pattern::Contention) {
                let events: i64 = rusqlite::Connection::open(&f.db)
                    .unwrap()
                    .query_row(
                        "SELECT count(*) FROM file_events WHERE kind='external'",
                        [],
                        |r| r.get(0),
                    )
                    .unwrap();
                assert!(events > 0, "worker did not reconcile an external edit");
            }
            for token in tokens {
                assert!(
                    live.contains(&token),
                    "{pattern:?}: live replica lost {token}"
                );
                assert!(disk.contains(&token), "{pattern:?}: source lost {token}");
                assert!(
                    recovered.contains(&token),
                    "{pattern:?}: durable draft lost {token}"
                );
            }
            if matches!(pattern, Pattern::Normalize) {
                assert!(
                    writes.count < 16,
                    "normalizer rewrite cap reached: {writes:?}"
                );
                assert!(writes.quiet_start.is_some() && writes.quiet_end.is_some());
                assert_eq!(
                    writes.quiet_start, writes.quiet_end,
                    "normalizer still rewriting after typing stopped: {writes:?}"
                );
            }
        }

        #[test]
        fn append_in_place_2hz() {
            bounded(|p| exercise(p, Pattern::Append));
        }
        #[test]
        fn truncate_then_rewrite() {
            bounded(|p| exercise(p, Pattern::Truncate));
        }
        #[test]
        fn atomic_rename_over_new_inode() {
            bounded(|p| exercise(p, Pattern::Rename));
        }
        #[test]
        fn delete_then_recreate() {
            bounded(|p| exercise(p, Pattern::Delete));
        }
        #[test]
        fn second_store_same_database_flock_contention() {
            bounded(|p| exercise(p, Pattern::Contention));
        }
        #[test]
        fn normalizer_200ms_after_our_changes() {
            bounded(|p| exercise(p, Pattern::Normalize));
        }
        #[test]
        fn flush_reports_outside_merge_and_retains_typing_until_saved() {
            let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
            let source = format!("- {}\n- target\n", "a".repeat(105_000));
            let outside = format!("- {}\n- target\n", "z".repeat(105_000));
            let (root, db) = setup(&source);
            let mut editor = FileEditor::open(&root, &db, "pages/A.md", 1, &source, None).unwrap();
            editor.splice(6, 0, "LOCAL").unwrap();
            fs::write(root.join("pages/A.md"), &outside).unwrap();
            let start = Instant::now();
            let error = editor.flush().unwrap_err();
            let reply_time = start.elapsed();
            eprintln!("bulk merge progress response: {reply_time:?}");
            assert_eq!(error.to_string(), "Merging an outside change to this page…");
            assert_eq!(editor.status, "Merging an outside change to this page…");
            assert!(
                reply_time < Duration::from_millis(1500),
                "merge status took {reply_time:?}"
            );
            assert!(editor.front.text().unwrap().contains("targetLOCAL"));
            loop {
                match editor.flush() {
                    Ok(true) => break,
                    Err(e) if e.to_string() == "Merging an outside change to this page…" => {}
                    result => panic!("unexpected flush result: {result:?}"),
                }
                assert!(start.elapsed() < Duration::from_secs(60));
                thread::sleep(Duration::from_millis(100));
            }
            eprintln!("bulk merge durable after {:?}", start.elapsed());
            let expected = outside.replace("target", "targetLOCAL");
            assert_eq!(editor.front.text().unwrap(), expected);
            assert_eq!(
                fs::read_to_string(root.join("pages/A.md")).unwrap(),
                expected
            );
            drop(editor);
            assert_eq!(
                crate::files::recover(&root, &db, "pages/A.md").unwrap(),
                expected
            );
            fs::remove_dir_all(root).unwrap();
        }

        #[test]
        #[ignore = "manual scaling measurement: needs a disposable copy of a large real graph as the fixture and can take minutes with an unbounded diff; run with --ignored --nocapture"]
        fn bulk_outside_rewrite_scaling() {
            let fixture = std::env::var_os("LEYLINE_FREEZE_FIXTURE")
                .map(PathBuf::from)
                .unwrap_or_else(|| PathBuf::from("/tmp/leyline-freeze/pristine"));
            let original = fs::read_to_string(fixture.join("pages/Monsters.md")).unwrap();
            let mut times = Vec::new();
            for scale in [1, 2, 4] {
                let mut source = original.clone();
                for _ in 1..scale {
                    let mut copy = original.clone();
                    for block in SourcePage::parse(original.as_bytes().to_vec())
                        .unwrap()
                        .blocks
                    {
                        if let Some(id) = block.explicit_id {
                            copy = copy.replace(&id, &uuid::Uuid::new_v4().to_string());
                        }
                    }
                    source.push_str(&copy);
                }
                // Independent, valid Markdown of comparable size. Every line's
                // body changes, including long lines; no shared word vocabulary.
                let mut random = 0x9e3779b97f4a7c15u64;
                let mut outside = String::new();
                for line in source.split_inclusive('\n') {
                    outside.push_str("- ");
                    for _ in 0..line.trim_end_matches('\n').len().saturating_sub(2) {
                        random ^= random << 13;
                        random ^= random >> 7;
                        random ^= random << 17;
                        outside.push(char::from(b'A' + (random % 26) as u8));
                    }
                    if line.ends_with('\n') {
                        outside.push('\n');
                    }
                }
                let (root, db) = setup(&source);
                let open = Instant::now();
                let mut editor =
                    FileEditor::open(&root, &db, "pages/A.md", 0, &source, None).unwrap();
                let opened = open.elapsed();
                let mut causal = editor.front.fork();
                let reconcile = Instant::now();
                causal.reconcile(&outside).unwrap();
                let reconcile = reconcile.elapsed();
                assert_eq!(causal.text().unwrap(), outside);
                drop(causal);
                fs::write(root.join("pages/A.md"), &outside).unwrap();
                let start = Instant::now();
                let mut max_reply = Duration::ZERO;
                let mut progress = 0;
                loop {
                    let reply = Instant::now();
                    let result = editor.flush();
                    max_reply = max_reply.max(reply.elapsed());
                    match result {
                        Ok(true) => break,
                        Ok(false) => panic!("bulk rewrite not saved: {}", editor.status),
                        Err(error)
                            if error.to_string() == "Merging an outside change to this page…" =>
                        {
                            progress += 1;
                            thread::sleep(Duration::from_millis(100));
                        }
                        Err(error) => panic!("bulk rewrite: {error}"),
                    }
                }
                let elapsed = start.elapsed();
                eprintln!(
                    "bulk {scale}x: {} -> {} bytes; open {opened:?}; FileDoc::reconcile {reconcile:?}; worker reconcile+flush {elapsed:?}; max flush {max_reply:?}; progress replies {progress}",
                    source.len(),
                    outside.len()
                );
                assert_eq!(editor.front.text().unwrap(), outside);
                assert_eq!(
                    fs::read_to_string(root.join("pages/A.md")).unwrap(),
                    outside
                );
                times.push(max_reply);
                drop(editor);
                fs::remove_dir_all(root).unwrap();
            }
            assert!(
                times.iter().all(|t| *t < Duration::from_secs(4)),
                "bulk flush response exceeds its deadline: {times:?}"
            );
        }

        #[test]
        fn rewrites_20hz_for_10s() {
            bounded(|p| exercise(p, Pattern::Storm));
        }
        #[test]
        fn directory_then_restored() {
            bounded(|p| exercise(p, Pattern::Directory));
        }
        #[test]
        fn symlink_then_restored() {
            bounded(|p| exercise(p, Pattern::Symlink));
        }
        #[test]
        fn chmod_000_then_restored() {
            bounded(|p| exercise(p, Pattern::Unreadable));
        }

        struct Holder(Child);
        impl Holder {
            fn lock_for_five_seconds(db: &Path) -> Self {
                let mut lock = db.as_os_str().to_owned();
                lock.push(".lock");
                let mut holder = Self(
                    Process::new("flock")
                        .arg("-x")
                        .arg(lock)
                        .args(["sh", "-c", "printf 'locked\\n'; exec sleep 5"])
                        .stdout(Stdio::piped())
                        .spawn()
                        .unwrap(),
                );
                let mut ready = String::new();
                BufReader::new(holder.0.stdout.take().unwrap())
                    .read_line(&mut ready)
                    .unwrap();
                assert_eq!(ready, "locked\n");
                holder
            }
        }
        impl Drop for Holder {
            fn drop(&mut self) {
                let _ = self.0.kill();
                let _ = self.0.wait();
            }
        }
        #[test]
        fn open_returns_busy_within_1650ms_under_five_second_flock() {
            bounded(|_| {
                let (root, db) = setup("- target\n");
                drop(FileEditor::open(&root, &db, "pages/A.md", 0, "- target\n", None).unwrap());
                let mut holder = Holder::lock_for_five_seconds(&db);
                let start = Instant::now();
                let result = FileEditor::open(&root, &db, "pages/A.md", 0, "- target\n", None);
                let elapsed = start.elapsed();
                eprintln!("open under five-second flock: {elapsed:?}");
                let error = result.err().expect("open should report a busy library");
                assert_eq!(
                    error.to_string(),
                    "Another Leyline process is using the library; try again in a moment"
                );
                assert!(
                    elapsed < Duration::from_millis(1650),
                    "open blocked {elapsed:?}"
                );
                assert!(holder.0.wait().unwrap().success());
                fs::remove_dir_all(root).unwrap();
            });
        }
        #[test]
        fn busy_flush_retains_live_typing_until_retry() {
            bounded(|probe| {
                let (root, db) = setup("- target\n");
                let mut editor =
                    FileEditor::open(&root, &db, "pages/A.md", 0, "- target\n", None).unwrap();
                let mut holder = Holder::lock_for_five_seconds(&db);
                editor.splice(6, 0, "XYZ").unwrap();
                let start = Instant::now();
                let error = editor.flush().unwrap_err();
                let elapsed = start.elapsed();
                eprintln!("flush under five-second flock: {elapsed:?}: {error}");
                assert_eq!(
                    error.to_string(),
                    "Another Leyline process is using the library; try again in a moment"
                );
                assert!(
                    elapsed < Duration::from_millis(1650),
                    "flush blocked {elapsed:?}"
                );
                assert_eq!(editor.text().unwrap(), "targetXYZ");
                probe.poll(&mut editor);
                assert!(holder.0.wait().unwrap().success());
                assert!(editor.flush().unwrap());
                assert_eq!(
                    fs::read_to_string(root.join("pages/A.md")).unwrap(),
                    "- targetXYZ\n"
                );
                drop(editor);
                fs::remove_dir_all(root).unwrap();
            });
        }
        #[test]
        fn drop_join_behind_five_second_flock_exceeds_two_second_budget() {
            bounded(|probe| {
                let Some(f) = Fixture::new(false) else { return };
                let mut editor = f.editor();
                probe.poll(&mut editor);
                editor.splice(0, 0, "FREEZE_FLOCK_TYPED ").unwrap();
                // Normal GUI close requires a successful flush. Preserve that
                // contract while testing a blocked background scan during Drop.
                assert!(editor.flush().unwrap());
                let mut holder = Holder::lock_for_five_seconds(&f.db);
                for _ in 0..7 {
                    probe.poll(&mut editor);
                    thread::sleep(Duration::from_millis(100));
                }
                let start = Instant::now();
                drop(editor);
                let blocked = start.elapsed();
                eprintln!(
                    "flock held 5 s: Drop blocked {blocked:?}; max poll {:?}",
                    probe.polls.max
                );
                assert!(holder.0.wait().unwrap().success());
                assert!(
                    fs::read_to_string(f.path())
                        .unwrap()
                        .contains("FREEZE_FLOCK_TYPED ")
                );
                assert!(
                    crate::files::recover(&f.root, &f.db, &f.page)
                        .unwrap()
                        .contains("FREEZE_FLOCK_TYPED ")
                );
                // Caller/UI responsiveness budget, deliberately below the hold.
                assert!(
                    blocked < Duration::from_millis(1650),
                    "Drop/join blocked behind flock for {blocked:?} (budget 1650 ms)"
                );
            });
        }
    }
    // Expected bytes below are written by hand from the operation's rule, not
    // read back from the code (asked 2026-10-21: selection and empty parents).
    #[test]
    fn enter_on_an_empty_final_child_uses_safe_outdent_and_undo() {
        for (original, ordinal, enabled, expected) in [
            (
                "- Parent\n\t- child\n\t- \n- Next\n",
                2,
                true,
                "- Parent\n\t- child\n- \n- Next\n",
            ),
            (
                "\u{feff}- Parent\r\n  - Inner\r\n    - \r\n",
                2,
                true,
                "\u{feff}- Parent\r\n  - Inner\r\n  - \r\n",
            ),
            (
                "- Parent\n\t- \n\t\t- Grandchild\n- Next\n",
                1,
                true,
                "- Parent\n- \n\t- Grandchild\n- Next\n",
            ),
            ("- Parent\n\t- \n", 1, false, "- Parent\n\t- \n\t- \n"),
            (
                "- Parent\n\t- \n\t- later\n",
                1,
                true,
                "- Parent\n\t- \n\t- \n\t- later\n",
            ),
            ("- \n", 0, true, "- \n- \n"),
        ] {
            let (root, db) = setup(original);
            let mut editor =
                FileEditor::open(&root, &db, "pages/A.md", ordinal, original, None).unwrap();
            editor
                .split_block_with_options(0, 0, enabled, false)
                .unwrap();
            assert!(editor.flush().unwrap());
            assert_eq!(
                fs::read_to_string(root.join("pages/A.md")).unwrap(),
                expected
            );
            editor.undo(false).unwrap();
            assert!(editor.flush().unwrap());
            assert_eq!(
                fs::read_to_string(root.join("pages/A.md")).unwrap(),
                original
            );
            editor.undo(true).unwrap();
            assert!(editor.flush().unwrap());
            assert_eq!(
                fs::read_to_string(root.join("pages/A.md")).unwrap(),
                expected
            );
            drop(editor);
            fs::remove_dir_all(root).unwrap();
        }
    }
    #[test]
    fn an_external_change_merged_mid_edit_leaves_an_event_row() {
        let original = "- north south\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
        e.splice(0, 0, "x").unwrap();
        e.flush().unwrap();
        let outside = "- xnorth south\n- outside\n";
        fs::write(root.join("pages/A.md"), outside).unwrap();
        e.splice(1, 0, "y").unwrap();
        e.flush().unwrap();
        let conn = rusqlite::Connection::open(&db).unwrap();
        let rows: Vec<(String, String, Vec<u8>, Vec<u8>)> = conn
            .prepare("SELECT kind, page, bytes, previous FROM file_events")
            .unwrap()
            .query_map([], |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?, r.get(3)?)))
            .unwrap()
            .map(|row| row.unwrap())
            .collect();
        assert_eq!(rows.len(), 1, "one external merge, one event");
        assert_eq!(rows[0].0, "external");
        assert_eq!(rows[0].1, "pages/A.md");
        assert_eq!(rows[0].2, outside.as_bytes());
        assert_eq!(rows[0].3, b"- xnorth south\n");
        let merged = fs::read_to_string(root.join("pages/A.md")).unwrap();
        assert!(
            merged.contains("xy") && merged.contains("- outside\n"),
            "{merged:?}"
        );
        drop(e);
        drop(conn); // Windows refuses to remove a directory holding an open database
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn splitting_and_typing_while_saves_are_in_flight_never_duplicates_lines() {
        // Reported 2026-10-21: in a new block under "#[[Xanathar Guild]]", typing
        // "#[" sometimes stopped showing input and left an empty line, an empty
        // child and an empty sibling behind. Hypothesis: a save reply merged
        // back as if external. Split, type at once, poll through the replies.
        let original = "- #[[Xanathar Guild]]\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
        let mut expected = original.to_owned();
        for round in 0..40 {
            let end = e.text().unwrap().chars().count();
            e.split_block(end, end).unwrap();
            e.splice(0, 0, "#").unwrap();
            e.splice(1, 0, "[").unwrap();
            e.save();
            for _ in 0..(round % 4) {
                thread::sleep(Duration::from_millis(5));
                e.poll().unwrap();
            }
            e.splice(2, 0, "[").unwrap();
            e.save();
            expected.push_str("- #[[\n");
            e.flush().unwrap();
            e.poll().unwrap();
            let file = fs::read_to_string(root.join("pages/A.md")).unwrap();
            assert_eq!(file, expected, "round {round}");
            assert_eq!(e.text().unwrap(), "#[[", "round {round}");
        }
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn typing_into_a_bare_empty_bullet_keeps_a_parseable_block() {
        // A real journal had a bare `-` line. Typing `#` made `-#`, which is
        // no longer a bullet; the editor then stopped accepting later input.
        let original = "## Session 4\n-\n- Next\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 1, original, None).unwrap();
        let id = e.id().unwrap();
        e.splice(0, 0, "#").unwrap();
        assert_eq!(e.text().unwrap(), "#");
        e.splice(1, 0, "# Session 4:").unwrap();
        assert!(e.flush().unwrap());
        assert_eq!(e.id().unwrap(), id);
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            "- ## Session 4\n- ## Session 4:\n- Next\n"
        );
        e.undo(false).unwrap();
        assert!(e.flush().unwrap());
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            "- ## Session 4\n- #\n- Next\n"
        );
        e.undo(false).unwrap();
        assert!(e.flush().unwrap());
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            "- ## Session 4\n-\n- Next\n"
        );
        drop(e);
        fs::remove_dir_all(root).unwrap();

        let original = "- Parent\r\n\t-\r\n- Next\r\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 1, original, None).unwrap();
        e.splice(0, 0, "X").unwrap();
        assert!(e.flush().unwrap());
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            "- Parent\r\n\t- X\r\n- Next\r\n"
        );
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn removing_an_empty_parent_backwards_promotes_its_children() {
        let original = "- Above\n- \n\t- Cloth\n\t- Rope\n\t\t- Hemp\n- After\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 1, original, None).unwrap();
        let ids = e.front.block_identities().unwrap();
        assert_eq!(e.remove_empty(true, &ids[0]).unwrap(), Some(5));
        e.flush().unwrap();
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            "- Above\n- Cloth\n- Rope\n\t- Hemp\n- After\n"
        );
        assert_eq!(e.text().unwrap(), "Above");
        assert!(e.undo(false).unwrap().is_some());
        e.flush().unwrap();
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            original
        );
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn removing_an_empty_parent_at_the_top_moves_into_its_first_child() {
        let original = "- \n\t- Cloth\n\t- Rope\n- After\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
        let ids = e.front.block_identities().unwrap();
        assert_eq!(e.remove_empty(false, &ids[1]).unwrap(), Some(0));
        e.flush().unwrap();
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            "- Cloth\n- Rope\n- After\n"
        );
        assert_eq!(e.text().unwrap(), "Cloth");
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn preamble_children_logical_outdent_preserves_literal_bytes() {
        let original = "## GPU debugging, as authored by #Morgan:\n\t- \n\t- First\n\t  first continuation\n\t- Second\n\t  second continuation\n\t\t- Nested\n\t- Last\n\t  last continuation\n- ## Later\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open_legacy(&root, &db, "pages/A.md", 1, original, None).unwrap();
        assert!(e.indent_block(true, 0, Outdent::Logical).is_err());
        assert_eq!(e.front.text().unwrap().as_bytes(), original.as_bytes());
        drop(e);
        let mut e = FileEditor::open_legacy(&root, &db, "pages/A.md", 4, original, None).unwrap();
        assert!(e.indent_block(true, 0, Outdent::Logical).unwrap());
        assert!(e.flush().unwrap());
        assert_eq!(fs::read(root.join("pages/A.md")).unwrap(), b"## GPU debugging, as authored by #Morgan:\n\t- \n\t- First\n\t  first continuation\n\t- Second\n\t  second continuation\n\t\t- Nested\n- Last\n  last continuation\n- ## Later\n");
        assert_eq!(e.undo(false).unwrap(), Some(0));
        assert!(e.flush().unwrap());
        assert_eq!(
            fs::read(root.join("pages/A.md")).unwrap(),
            original.as_bytes()
        );
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn preamble_children_adopt_outdent_preserves_literal_bytes() {
        let original = "\u{feff}## GPU debugging, as authored by #Morgan:\r\n\t- \r\n\t- First\r\n\t  first continuation\r\n\t- Second\r\n\t  second continuation\r\n\t\t- Nested\r\n\t- Last\r\n\t  last continuation\r\n- ## Later";
        let expected = "\u{feff}## GPU debugging, as authored by #Morgan:\r\n- \r\n\t- First\r\n\t  first continuation\r\n\t- Second\r\n\t  second continuation\r\n\t\t- Nested\r\n\t- Last\r\n\t  last continuation\r\n- ## Later";
        let (root, db) = setup(original);
        let mut e = FileEditor::open_legacy(&root, &db, "pages/A.md", 0, original, None).unwrap();
        assert!(e.indent_block(true, 0, Outdent::AdoptSiblings).unwrap());
        assert!(e.flush().unwrap());
        assert_eq!(
            fs::read(root.join("pages/A.md")).unwrap(),
            expected.as_bytes()
        );
        assert_eq!(e.undo(false).unwrap(), Some(0));
        assert!(e.flush().unwrap());
        assert_eq!(
            fs::read(root.join("pages/A.md")).unwrap(),
            original.as_bytes()
        );
        assert_eq!(e.undo(true).unwrap(), Some(0));
        assert!(e.flush().unwrap());
        assert_eq!(
            fs::read(root.join("pages/A.md")).unwrap(),
            expected.as_bytes()
        );
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn preamble_bytes_survive_existing_editor_operations_and_undo_redo() {
        let preamble =
            "\u{feff}title:: X\r\n\r\nBare paragraph β🙂\r\n```md\r\ntitle:: literal\r\n```\r\n";
        let original = "\u{feff}title:: X\r\n\r\nBare paragraph β🙂\r\n```md\r\ntitle:: literal\r\n```\r\n- Parent\r\n\t- Before\r\n\t- \r\n\t\t- Child\r\n- Later\r\n";
        for operation in 0..10 {
            let (root, db) = setup(original);
            let mut e =
                FileEditor::open_legacy(&root, &db, "pages/A.md", 2, original, None).unwrap();
            match operation {
                0 => e.splice(0, 0, "Edited").unwrap(),
                1 => e.set_collapsed(true).unwrap(),
                2 => e.split_block(0, 0).unwrap(),
                3 => e.add_block().unwrap(),
                4 => assert!(e.indent_block(false, 0, Outdent::Logical).unwrap()),
                5 => assert!(e.indent_block(true, 0, Outdent::Logical).unwrap()),
                6 => {
                    e.remove_run(None).unwrap();
                }
                7 => {
                    e.remove_rows(None).unwrap();
                }
                8 => {
                    e.insert_markdown("- Pasted\n").unwrap();
                }
                9 => {
                    let ids = e.front.pre_block_bullet_identities().unwrap();
                    assert!(e.remove_empty(true, &ids[1]).unwrap().is_some());
                }
                _ => unreachable!(),
            }
            assert!(e.flush().unwrap());
            let edited = fs::read(root.join("pages/A.md")).unwrap();
            assert!(
                edited.starts_with(preamble.as_bytes()),
                "operation {operation}"
            );
            let parsed = SourcePage::parse_pre_block(edited.clone()).unwrap();
            assert_eq!(
                parsed.pre_block.as_deref(),
                Some("Bare paragraph β🙂\r\n```md\r\ntitle:: literal\r\n```")
            );
            assert_eq!(parsed.covered_bytes(), edited);
            assert!(e.undo(false).unwrap().is_some(), "operation {operation}");
            assert!(e.flush().unwrap());
            assert_eq!(
                fs::read(root.join("pages/A.md")).unwrap(),
                original.as_bytes(),
                "operation {operation}"
            );
            assert!(e.undo(true).unwrap().is_some(), "operation {operation}");
            assert!(e.flush().unwrap());
            assert_eq!(
                fs::read(root.join("pages/A.md")).unwrap(),
                edited,
                "operation {operation}"
            );
            drop(e);
            fs::remove_dir_all(root).unwrap();
        }
    }
    #[test]
    fn preamble_outdent_run_and_tab_keep_existing_sibling_rules() {
        for (outdent, mode, expected) in [
            (
                true,
                Outdent::Logical,
                "Bare heading\n\t- Before\n- Target\n- Last\n- Later\n",
            ),
            (
                true,
                Outdent::AdoptSiblings,
                "Bare heading\n\t- Before\n- Target\n- Last\n- Later\n",
            ),
            (
                false,
                Outdent::Logical,
                "Bare heading\n\t- Before\n\t\t- Target\n\t\t- Last\n- Later\n",
            ),
        ] {
            let original = "Bare heading\n\t- Before\n\t- Target\n\t- Last\n- Later\n";
            let (root, db) = setup(original);
            let mut e =
                FileEditor::open_legacy(&root, &db, "pages/A.md", 1, original, None).unwrap();
            assert!(e.indent_run(outdent, 0, Some(2), mode).unwrap());
            assert!(e.flush().unwrap());
            assert_eq!(
                fs::read(root.join("pages/A.md")).unwrap(),
                expected.as_bytes()
            );
            assert_eq!(e.undo(false).unwrap(), Some(0));
            assert!(e.flush().unwrap());
            assert_eq!(
                fs::read(root.join("pages/A.md")).unwrap(),
                original.as_bytes()
            );
            drop(e);
            fs::remove_dir_all(root).unwrap();
        }
    }
    #[test]
    fn preamble_adoption_undo_refuses_foreign_sibling_edits() {
        let original = "Bare heading\n\t- First\n\t- Later\n- Root\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open_legacy(&root, &db, "pages/A.md", 0, original, None).unwrap();
        assert!(e.indent_block(true, 0, Outdent::AdoptSiblings).unwrap());
        assert!(e.flush().unwrap());
        fs::write(
            root.join("pages/A.md"),
            "Bare heading\n- First\n\t- Later foreign\n- Root\n",
        )
        .unwrap();
        assert!(
            e.undo(false)
                .unwrap_err()
                .to_string()
                .contains("Another edit")
        );
        assert_eq!(
            e.front.text().unwrap(),
            "Bare heading\n- First\n\t- Later foreign\n- Root\n"
        );
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn a_run_of_siblings_outdents_and_indents_together() {
        let original = "- Parent\n\t- Cloth\n\t- Rope\n\t\t- Hemp\n\t- Candles\n- After\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 1, original, None).unwrap();
        // A run may not end on a deeper block (Hemp is Rope's child).
        assert!(e.indent_run(true, 0, Some(3), Outdent::Logical).is_err());
        assert!(e.indent_run(true, 0, Some(4), Outdent::Logical).unwrap());
        e.flush().unwrap();
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            "- Parent\n- Cloth\n- Rope\n\t- Hemp\n- Candles\n- After\n"
        );
        assert!(e.indent_run(false, 0, Some(4), Outdent::Logical).unwrap());
        e.flush().unwrap();
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            original
        );
        assert!(e.undo(false).unwrap().is_some());
        e.flush().unwrap();
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            "- Parent\n- Cloth\n- Rope\n\t- Hemp\n- Candles\n- After\n"
        );
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn a_run_of_parents_is_removed_with_its_subtrees_and_undo_restores_it() {
        // Ordinals: Parent 0, Cloth 1, Rope 2, Hemp 3, Candles 4, After 5.
        // Removing Cloth..Rope takes Hemp along; the editor lands on Candles.
        let original = "- Parent\n\t- Cloth\n\t- Rope\n\t\t- Hemp\n\t- Candles\n- After\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 1, original, None).unwrap();
        assert!(e.remove_run(Some(3)).is_err()); // Hemp is deeper than Cloth
        assert_eq!(e.remove_run(Some(2)).unwrap(), 0);
        e.flush().unwrap();
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            "- Parent\n\t- Candles\n- After\n"
        );
        assert_eq!(e.text().unwrap(), "Candles");
        assert!(e.undo(false).unwrap().is_some());
        e.flush().unwrap();
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            original
        );
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn exact_rows_remove_a_parent_and_its_first_child_and_promote_the_second() {
        // Asked 2026-10-26 ("Promote orphaned blocks"). Ordinals: Parent 0,
        // Cloth 1, Rope 2, Hemp 3, Twine 4, Candles 5, After 6. Rope..Hemp go;
        // Twine loses its one removed ancestor and sits where Rope was.
        let original =
            "- Parent\n\t- Cloth\n\t- Rope\n\t\t- Hemp\n\t\t- Twine\n\t- Candles\n- After\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 2, original, None).unwrap();
        assert!(e.remove_rows(Some(1)).is_err()); // backwards
        assert_eq!(e.remove_rows(Some(3)).unwrap(), 0);
        e.flush().unwrap();
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            "- Parent\n\t- Cloth\n\t- Twine\n\t- Candles\n- After\n"
        );
        assert_eq!(e.text().unwrap(), "Twine");
        assert!(e.undo(false).unwrap().is_some());
        e.flush().unwrap();
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            original
        );
        assert!(e.undo(true).unwrap().is_some());
        e.flush().unwrap();
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            "- Parent\n\t- Cloth\n\t- Twine\n\t- Candles\n- After\n"
        );
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn exact_rows_promote_through_every_removed_ancestor() {
        // Parent..Rope go: Hemp and Twine lose Parent and Rope (two levels),
        // Candles loses Parent (one); After is untouched.
        let original =
            "- Parent\n\t- Cloth\n\t- Rope\n\t\t- Hemp\n\t\t- Twine\n\t- Candles\n- After\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
        assert_eq!(e.remove_rows(Some(2)).unwrap(), 0);
        e.flush().unwrap();
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            "- Hemp\n- Twine\n- Candles\n- After\n"
        );
        assert_eq!(e.text().unwrap(), "Hemp");
        assert!(e.undo(false).unwrap().is_some());
        e.flush().unwrap();
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            original
        );
        drop(e);
        fs::remove_dir_all(root).unwrap();
        // Rows without orphans: Hemp..Candles leave Rope childless; the editor
        // lands on After. Removing the last rows lands on the block before.
        let (root, db) = setup(original);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 3, original, None).unwrap();
        assert_eq!(e.remove_rows(Some(5)).unwrap(), 0);
        e.flush().unwrap();
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            "- Parent\n\t- Cloth\n\t- Rope\n- After\n"
        );
        assert_eq!(e.text().unwrap(), "After");
        assert_eq!(e.remove_rows(None).unwrap(), 0);
        e.flush().unwrap();
        assert_eq!(e.text().unwrap(), "Rope");
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn removing_the_last_run_moves_to_the_block_before_and_emptying_leaves_a_bullet() {
        let original = "- Parent\n\t- Cloth\n- After\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 2, original, None).unwrap();
        assert_eq!(e.remove_run(None).unwrap(), 0);
        e.flush().unwrap();
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            "- Parent\n\t- Cloth\n"
        );
        assert_eq!(e.text().unwrap(), "Cloth");
        drop(e);
        fs::remove_dir_all(root).unwrap();
        let original = "- Only\n\t- Child\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
        assert_eq!(e.remove_run(None).unwrap(), 0);
        e.flush().unwrap();
        assert_eq!(fs::read_to_string(root.join("pages/A.md")).unwrap(), "- \n");
        assert_eq!(e.text().unwrap(), "");
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn markdown_pastes_after_the_subtree_at_the_same_level_and_undoes() {
        // Candles is ordinal 1 at depth 1: the paste lands under Parent after
        // it, Hemp one deeper, as ordinals 2..=3 (top level 2 and 3).
        let original = "- Parent\n\t- Candles\n- After\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 1, original, None).unwrap();
        assert_eq!(
            e.insert_markdown("- Cloth\n- Rope\n\t- Hemp\n").unwrap(),
            (2, 3, false)
        );
        e.flush().unwrap();
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            "- Parent\n\t- Candles\n\t- Cloth\n\t- Rope\n\t\t- Hemp\n- After\n"
        );
        assert_eq!(e.text().unwrap(), "Cloth");
        assert!(e.undo(false).unwrap().is_some());
        e.flush().unwrap();
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            original
        );
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn pasting_into_an_empty_leaf_replaces_it_and_plain_text_becomes_blocks() {
        let original = "- A\n- \n- C\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 1, original, None).unwrap();
        assert_eq!(e.insert_markdown("x\n\ny\n").unwrap(), (1, 2, true));
        e.flush().unwrap();
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            "- A\n- x\n- y\n- C\n"
        );
        assert!(e.insert_markdown("  \n").is_err());
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn pasting_after_the_last_block_of_a_page_without_a_final_newline() {
        let original = "- A\n- B";
        let (root, db) = setup(original);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 1, original, None).unwrap();
        assert_eq!(e.insert_markdown("- C").unwrap(), (2, 2, false));
        e.flush().unwrap();
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            "- A\n- B\n- C\n"
        );
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn large_acknowledged_page_preserves_historical_ids_while_typing_ahead() {
        let mut original = "- north south\n".to_owned();
        for i in 0..1800 {
            original.push_str(&format!(
                "- Filler {i}: 名🙂é {}\n",
                "unchanged text ".repeat(26)
            ));
        }
        let (root, db) = setup(&original);
        let mut editor = FileEditor::open(&root, &db, "pages/A.md", 0, &original, None).unwrap();
        let saved = FileDoc::load(&editor.acknowledged, &editor.front.graph, "pages/A.md").unwrap();
        let expected_ids = saved.block_identities().unwrap();
        editor.splice(0, 0, "x").unwrap();
        assert_eq!(
            editor.acknowledged_page().unwrap(),
            (original, expected_ids)
        );
        drop(editor);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn publish_without_flush_projects_the_draft() {
        let original = "- north south\n";
        let (root, db) = setup(original);
        let mut editor = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
        editor.splice(0, 0, "x").unwrap();
        editor.save();
        let deadline = Instant::now() + Duration::from_secs(3);
        while Instant::now() < deadline {
            editor.poll().unwrap();
            if fs::read_to_string(root.join("pages/A.md")).unwrap() == "- xnorth south\n" {
                drop(editor);
                fs::remove_dir_all(root).unwrap();
                return;
            }
            thread::sleep(Duration::from_millis(10));
        }
        panic!("Publish did not project the draft without an explicit flush");
    }
    #[test]
    fn same_state_reply_updates_acknowledgement_without_touching_selection_or_body() {
        let original = "- original\n";
        let (root, db) = setup(original);
        let mut editor = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
        editor.flush().unwrap();
        let projection = Projection {
            warning: String::new(),
            heads: editor.front.doc.get_heads(),
            state: editor.acknowledged.clone(),
            saved: true,
            error: String::new(),
            version: editor.revision + 1,
        };
        let (tx, rx) = mpsc::channel();
        editor.rx = rx;
        tx.send(Reply {
            document: Some(editor.front.fork()),
            projection,
            status: "Saved locally · sync paused".into(),
        })
        .unwrap();
        let update = editor.poll_selection(7, 2).unwrap();
        assert!(!update.changed);
        assert!(update.text.is_empty());
        assert!(update.source_changed);
        assert_eq!((update.caret, update.selection), (7, 2));
        assert_eq!(update.status, "Saved locally · sync paused");
        assert_eq!(editor.acknowledged_page().unwrap().0, original);
        drop(editor);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn acknowledged_page_uses_saved_heads_for_text_and_synthetic_identities() {
        let original = "- é🙂 first\n- second\n";
        let (root, db) = setup(original);
        let mut editor = FileEditor::open(&root, &db, "pages/A.md", 1, original, None).unwrap();
        let saved = FileDoc::load(&editor.acknowledged, &editor.front.graph, "pages/A.md").unwrap();
        let expected_ids = saved.block_identities().unwrap();
        // Change an earlier block as well as the edited block, so current
        // character positions cannot stand in for the saved projection.
        editor.front.splice(2, 0, "前").unwrap();
        editor.splice(0, 0, "LOCAL ").unwrap();
        assert_eq!(
            editor.acknowledged_page().unwrap(),
            (original.into(), expected_ids.clone())
        );
        assert!(editor.flush().unwrap());
        let (text, ids) = editor.acknowledged_page().unwrap();
        assert_eq!(text, "- 前é🙂 first\n- LOCAL second\n");
        let independently_loaded =
            FileDoc::load(&editor.acknowledged, &editor.front.graph, "pages/A.md").unwrap();
        assert_eq!(ids, independently_loaded.block_identities().unwrap());
        assert_eq!(ids, expected_ids);
        drop(editor);
        fs::remove_dir_all(root).unwrap();
    }
    fn setup(text: &str) -> (std::path::PathBuf, std::path::PathBuf) {
        let root = std::env::temp_dir().join(format!("leyline-editor-{}", uuid::Uuid::new_v4()));
        fs::create_dir_all(root.join("pages")).unwrap();
        fs::write(root.join("pages/A.md"), text).unwrap();
        (root.clone(), root.join("state.sqlite"))
    }
    // Only the outline check refuses these: every pre-check passes, and the
    // spliced text would swallow following bullets into an open code fence.
    // Expected by hand: a split after "```\nco" in "- ```\n  code\n  ```" moves
    // "de\n  ```" into a new bullet after "- After", which is then inside the
    // open fence (1 block, not 3); "- ```" pasted after Alpha makes Beta fence
    // content (2 blocks, not 3). The file keeps its bytes; nothing is undoable.
    // (A join cannot do this: a block's own text never leaves a fence open
    // with bullets after it, since the parser would have swallowed them.)
    #[test]
    fn structural_edits_refuse_when_the_reparse_disagrees() {
        let cases: [(&str, &str, Box<dyn Fn(&mut FileEditor) -> Result<()>>); 2] = [
            (
                "split",
                "- ```\n  code\n  ```\n- After\n",
                Box::new(|e| e.split_block(6, 6)),
            ),
            (
                "paste",
                "- Alpha\n- Beta\n",
                Box::new(|e| e.insert_markdown("- ```\n").map(|_| ())),
            ),
        ];
        for (case, original, edit) in cases {
            let (root, db) = setup(original);
            let mut e = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
            let error = edit(&mut e).unwrap_err().to_string();
            assert!(
                error.contains("would change other Markdown"),
                "{case}: {error}"
            );
            assert!(e.flush().unwrap(), "{case}");
            assert_eq!(
                fs::read(root.join("pages/A.md")).unwrap(),
                original.as_bytes(),
                "{case}"
            );
            assert_eq!(e.undo(false).unwrap(), None, "{case}");
            drop(e);
            fs::remove_dir_all(root).unwrap();
        }
    }
    // Delete at the end of Alpha pulls Beta up onto it with Beta's children kept
    // (bytes by hand); the editor stays on Alpha with the caret at the seam.
    // `pull` is the shell's one call for both keys: an empty leaf neighbour goes
    // and the caret is kept (None); a neighbour with text joins only when
    // allowed; an empty neighbour with children is not a leaf, so it joins or
    // nothing happens.
    #[test]
    fn join_forwards_and_pull_decide_from_the_source() {
        let original = "- Alpha\n- Beta\n\t- Kid\n- Gamma\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
        let id = e.id().unwrap();
        let below = e.front.block_identities().unwrap()[1].clone();
        assert_eq!(e.join(&below, false).unwrap(), Some(5));
        assert!(e.flush().unwrap());
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            "- AlphaBeta\n\t- Kid\n- Gamma\n"
        );
        assert_eq!(e.id().unwrap(), id);
        assert_eq!(e.text().unwrap(), "AlphaBeta");
        assert!(e.undo(false).unwrap().is_some());
        assert!(e.flush().unwrap());
        assert_eq!(fs::read_to_string(root.join("pages/A.md")).unwrap(), original);
        drop(e);
        fs::remove_dir_all(root).unwrap();

        let cases: [(&str, &str, usize, usize, bool, bool, &str, Option<usize>); 5] = [
            // original, case, editor ordinal, other, backwards, join, expected, caret
            ("- Before\n- \n- Target\n- After\n", "leaf above", 2, 1, true, false, "- Before\n- Target\n- After\n", None),
            ("- Before\n- Target\n- \n- After\n", "leaf below", 1, 2, false, false, "- Before\n- Target\n- After\n", None),
            ("- \n\t- Child\n- Target\n", "text above, no join", 2, 1, true, false, "- \n\t- Child\n- Target\n", None),
            ("- \n\t- Child\n- Target\n", "text above, join", 2, 1, true, true, "- \n\t- ChildTarget\n", Some(5)),
            ("- Alpha\n- Beta\n", "join below", 0, 1, false, true, "- AlphaBeta\n", Some(5)),
        ];
        for (original, case, ordinal, other, backwards, join, expected, caret) in cases {
            let (root, db) = setup(original);
            let mut e = FileEditor::open(&root, &db, "pages/A.md", ordinal, original, None).unwrap();
            let other = e.front.block_identities().unwrap()[other].clone();
            assert_eq!(e.pull(&other, backwards, join).unwrap(), caret, "{case}");
            assert!(e.flush().unwrap(), "{case}");
            assert_eq!(fs::read_to_string(root.join("pages/A.md")).unwrap(), expected, "{case}");
            drop(e);
            fs::remove_dir_all(root).unwrap();
        }
    }
    // Carried over from the retired lab's caret tests (model.rs, removed
    // 2026-11-06), stated against the live rule in carry_caret. By hand, on
    // "- abcdefghij\n" (visible char k is raw index 2 + k): a caret after char
    // k stays after it, so a remote "猫🙂" (two characters) inserted before it
    // shifts it by 2 and one inserted at or after it leaves it alone. A deleted
    // anchor: the caret lands after the last survivor before it (after "i"
    // once "j" goes); with every letter gone it lands before the next survivor,
    // the block's own newline, so at the content end, and after a remote
    // "remote" lands there it sits after that text. (First draft of this test
    // expected the end of the whole text; the newline survives, the rule is
    // right.) Two typists in the same gap keep their own insertion points.
    #[test]
    fn carry_caret_boundary_sweep_deleted_anchors_and_two_typists() {
        let ids = |doc: &FileDoc| -> Vec<_> {
            doc.doc.list_range(doc.object().unwrap(), ..).map(|i| i.id()).collect()
        };
        let visible = |doc: &FileDoc| -> std::collections::BTreeMap<_, usize> {
            doc.doc
                .list_range(doc.object().unwrap(), ..)
                .map(|i| (i.id(), i.index))
                .collect()
        };
        for p in [0usize, 5, 10] {
            for at in 0..=10usize {
                let mut a = FileDoc::new("g", "pages/A.md", "- abcdefghij\n").unwrap();
                let original = ids(&a);
                let mut b = a.fork();
                b.splice(2 + p, 0, "猫🙂").unwrap();
                a.merge_doc(&mut b).unwrap();
                let expected = 2 + at + if p < at { 2 } else { 0 };
                assert_eq!(carry_caret(&original, &visible(&a), 2 + at), expected, "p {p} at {at}");
            }
        }
        let mut a = FileDoc::new("g", "pages/A.md", "- abcdefghij\n").unwrap();
        let original = ids(&a);
        let mut b = a.fork();
        b.splice(2 + 9, 1, "").unwrap(); // j
        a.merge_doc(&mut b).unwrap();
        assert_eq!(carry_caret(&original, &visible(&a), 12), 11);
        b.splice(2, 9, "").unwrap(); // the rest
        a.merge_doc(&mut b).unwrap();
        assert_eq!(a.text().unwrap(), "- \n");
        assert_eq!(carry_caret(&original, &visible(&a), 12), 2);
        let emptied = ids(&a);
        b.splice(2, 0, "remote").unwrap();
        a.merge_doc(&mut b).unwrap();
        assert_eq!(a.text().unwrap(), "- remote\n");
        assert_eq!(carry_caret(&original, &visible(&a), 12), 8);
        assert_eq!(carry_caret(&emptied, &visible(&a), 2), 2);

        let mut a = FileDoc::new("g", "pages/A.md", "- \n").unwrap();
        let mut b = a.fork();
        let (mut pos_a, mut pos_b) = (2usize, 2usize);
        for _ in 0..20 {
            a.splice(pos_a, 0, "a").unwrap();
            b.splice(pos_b, 0, "b").unwrap();
            let (orig_a, orig_b) = (ids(&a), ids(&b));
            let (caret_a, caret_b) = (pos_a + 1, pos_b + 1);
            a.merge_doc(&mut b).unwrap();
            b.merge_doc(&mut a).unwrap();
            pos_a = carry_caret(&orig_a, &visible(&a), caret_a);
            pos_b = carry_caret(&orig_b, &visible(&b), caret_b);
        }
        let text = a.text().unwrap();
        assert_eq!(text, b.text().unwrap());
        assert!(text.contains(&"a".repeat(20)) && text.contains(&"b".repeat(20)), "{text}");
        assert_ne!(pos_a, pos_b);
    }
    // The same deleted-anchor case through two live editors and the worker:
    // b removes the character before a's caret, then everything, then types.
    #[test]
    fn poll_carries_the_caret_past_a_deleted_anchor_through_the_worker() {
        let (root, db) = setup("- abcdefghij\n");
        let mut a = FileEditor::open(&root, &db, "pages/A.md", 0, "- abcdefghij\n", None).unwrap();
        let mut b = FileEditor::open(&root, &db, "pages/A.md", 0, "- abcdefghij\n", None).unwrap();
        let mut expect = |a: &mut FileEditor, caret: usize, text: &str, landed: usize| {
            let deadline = Instant::now() + Duration::from_secs(5);
            loop {
                let update = a.poll_selection(caret, caret).unwrap();
                if update.changed {
                    assert_eq!(update.text, text);
                    assert_eq!((update.caret, update.selection), (landed, landed));
                    return;
                }
                assert!(Instant::now() < deadline, "no reply for {text:?}");
                thread::sleep(Duration::from_millis(20));
            }
        };
        b.splice(9, 1, "").unwrap();
        assert!(b.flush().unwrap());
        expect(&mut a, 10, "abcdefghi", 9);
        b.splice(0, 9, "").unwrap();
        assert!(b.flush().unwrap());
        expect(&mut a, 9, "", 0);
        b.splice(0, 0, "remote").unwrap();
        assert!(b.flush().unwrap());
        expect(&mut a, 0, "remote", 0);
        drop(a);
        drop(b);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn editor_ops_hidden_attributes_splice_and_undo() {
        for (original, visible, at, expected) in [
            (
                "- Parent\n  collapsed:: true\n\t- Child\n- After\n",
                "Parent",
                6,
                "- Parentx\n  collapsed:: true\n\t- Child\n- After\n",
            ),
            (
                "- T\n  collapsed:: true\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n",
                "T",
                1,
                "- Tx\n  collapsed:: true\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n",
            ),
            (
                "- T\n  collapsed:: false\n",
                "T",
                1,
                "- Tx\n  collapsed:: false\n",
            ),
            (
                "- T\n  collapsed:: maybe\n",
                "T\ncollapsed:: maybe",
                1,
                "- Tx\n  collapsed:: maybe\n",
            ),
            (
                "- ```\n  collapsed:: true\n  ```\n",
                "```\ncollapsed:: true\n```",
                3,
                "- ```x\n  collapsed:: true\n  ```\n",
            ),
        ] {
            let (root, db) = setup(original);
            let mut e = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
            assert_eq!(e.text().unwrap(), visible);
            e.splice(at, 0, "x").unwrap();
            assert!(e.flush().unwrap());
            assert_eq!(
                fs::read(root.join("pages/A.md")).unwrap(),
                expected.as_bytes()
            );
            assert!(e.undo(false).unwrap().is_some());
            assert!(e.flush().unwrap());
            assert_eq!(
                fs::read(root.join("pages/A.md")).unwrap(),
                original.as_bytes()
            );
            drop(e);
            fs::remove_dir_all(root).unwrap();
        }
    }
    #[test]
    fn editor_ops_attributes_visibility_and_split() {
        let original = "- Parent\n  collapsed:: true\n\t- Child\n- After\n";
        for (visible, folded, expected) in [
            (
                false,
                true,
                "- Parent\n  collapsed:: true\n\t- Child\n- \n- After\n",
            ),
            (
                false,
                false,
                "- Parent\n  collapsed:: true\n\t- \n\t- Child\n- After\n",
            ),
            (
                true,
                true,
                "- Parent\n  collapsed:: true\n\t- Child\n- \n- After\n",
            ),
        ] {
            let (root, db) = setup(original);
            let mut e = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
            e.set_attributes_visible(visible);
            assert_eq!(
                e.text().unwrap(),
                if visible {
                    "Parent\ncollapsed:: true"
                } else {
                    "Parent"
                }
            );
            if visible {
                assert!(
                    e.split_block_with_options(22, 22, false, folded)
                        .unwrap_err()
                        .to_string()
                        .contains("Place the caret in block text")
                );
                assert_eq!(e.front.text().unwrap(), original);
            }
            e.split_block_with_options(6, 6, false, folded).unwrap();
            assert!(e.flush().unwrap());
            assert_eq!(
                fs::read(root.join("pages/A.md")).unwrap(),
                expected.as_bytes()
            );
            drop(e);
            fs::remove_dir_all(root).unwrap();
        }

        let original = "- T\n  collapsed:: true\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
        e.set_attributes_visible(true);
        assert_eq!(
            e.text().unwrap(),
            "T\ncollapsed:: true\nid:: 6987e31a-b962-425a-ad5d-35200975c732"
        );
        e.set_attributes_visible(false);
        assert_eq!(e.text().unwrap(), "T");
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn editor_ops_hidden_attributes_blank_line_stays_a_property() {
        let original = "- Parent\n  collapsed:: true\n\t- Child\n- After\n";
        let expected = "- Parent\n  \n  collapsed:: true\n\t- Child\n- After\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
        assert_eq!(e.text().unwrap(), "Parent");
        e.splice(6, 0, "\n").unwrap();
        assert!(e.flush().unwrap());
        assert_eq!(
            fs::read(root.join("pages/A.md")).unwrap(),
            expected.as_bytes()
        );
        let page = SourcePage::parse(fs::read(root.join("pages/A.md")).unwrap()).unwrap();
        // Observation requested by the spec: a blank line before collapsed
        // does not stop our parser recognizing the property.
        assert_eq!(
            page.blocks[0]
                .properties
                .get("collapsed")
                .map(String::as_str),
            Some("true")
        );
        assert!(e.undo(false).unwrap().is_some());
        assert!(e.flush().unwrap());
        assert_eq!(
            fs::read(root.join("pages/A.md")).unwrap(),
            original.as_bytes()
        );
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn editor_ops_merge_expected_bytes_and_undo() {
        // Literal expectations from SOL-SPEC.md, including B12 (one undo of B2).
        for (case, original, ordinal, neighbor, expected, caret) in [
            ("B1", "- Alpha\n- Beta\n", 1, 0, "- AlphaBeta\n", 5),
            (
                "B2/B12",
                "- Alpha\n- Beta\n\t- Kid\n",
                1,
                0,
                "- AlphaBeta\n\t- Kid\n",
                5,
            ),
            (
                "B3",
                "- Alpha\n\t- A1\n- Beta\n\t- Kid\n",
                2,
                1,
                "- Alpha\n\t- A1Beta\n\t- Kid\n",
                2,
            ),
            ("B4", "- P\n\t- Beta\n\t- S\n", 1, 0, "- PBeta\n\t- S\n", 1),
            (
                "B7",
                "- Alpha\n  collapsed:: true\n\t- A1\n- Beta\n",
                2,
                0,
                "- AlphaBeta\n  collapsed:: true\n\t- A1\n",
                5,
            ),
            (
                "B8",
                "- Alpha\n- Beta\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n",
                1,
                0,
                "- AlphaBeta\n",
                5,
            ),
            (
                "B9",
                "- Alpha\n- Beta\n  more\n",
                1,
                0,
                "- AlphaBeta\n  more\n",
                5,
            ),
            (
                "B10",
                "- Alpha\n  source:: x\n- Beta\n",
                1,
                0,
                "- AlphaBeta\n  source:: x\n",
                5,
            ),
            ("B11", "- Alpha\r\n- Beta\r\n", 1, 0, "- AlphaBeta\r\n", 5),
            (
                "spaces",
                "- Alpha \n-  Beta \n",
                1,
                0,
                "- Alpha  Beta \n",
                6,
            ),
            ("UTF16", "- α🙂\n- 猫\n", 1, 0, "- α🙂猫\n", 3),
            (
                "content EOLs",
                "- Alpha\n  \n  \n  source:: x\n- Beta\n",
                1,
                0,
                "- AlphaBeta\n  source:: x\n",
                5,
            ),
            (
                "source properties",
                "- Alpha\n- Beta\n  collapsed:: false\n  source:: y\n",
                1,
                0,
                "- AlphaBeta\n  source:: y\n",
                5,
            ),
            (
                "nested CRLF",
                "- P\r\n\t- Alpha\r\n\t- Beta\r\n\t  more\r\n",
                2,
                1,
                "- P\r\n\t- AlphaBeta\r\n\t  more\r\n",
                5,
            ),
            ("bare bullet", "-\n- Beta\n", 1, 0, "- Beta\n", 0),
            (
                "property bullet",
                "- id:: 6987e31a-b962-425a-ad5d-35200975c732\n- Beta\n",
                1,
                0,
                "- Beta\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n",
                0,
            ),
        ] {
            let (root, db) = setup(original);
            let mut e =
                FileEditor::open(&root, &db, "pages/A.md", ordinal, original, None).unwrap();
            let target = e.front.block_identities().unwrap()[neighbor].clone();
            assert_eq!(e.join(&target, true).unwrap(), Some(caret), "{case}");
            assert_eq!(e.id().unwrap(), target, "{case}");
            assert!(e.flush().unwrap());
            assert_eq!(
                fs::read(root.join("pages/A.md")).unwrap(),
                expected.as_bytes(),
                "{case}"
            );
            assert_eq!(e.undo(false).unwrap(), Some(0), "{case}");
            assert!(e.flush().unwrap());
            assert_eq!(
                fs::read(root.join("pages/A.md")).unwrap(),
                original.as_bytes(),
                "{case}"
            );
            // Undo recreates deleted causal characters, so a UUID-less removed
            // block can acquire a new provisional identity; bytes must match.
            assert_eq!(
                e.undo(false).unwrap(),
                None,
                "{case}: only one history step"
            );
            assert_eq!(e.undo(true).unwrap(), Some(caret), "{case}");
            assert!(e.flush().unwrap());
            assert_eq!(
                fs::read(root.join("pages/A.md")).unwrap(),
                expected.as_bytes(),
                "{case}"
            );
            assert_eq!(e.id().unwrap(), target, "{case}");
            drop(e);
            fs::remove_dir_all(root).unwrap();
        }
    }
    #[test]
    fn editor_ops_merge_guards() {
        for (case, original, ordinal, neighbor) in [
            ("B5", "- P\n\t- Beta\n\t\t- Kid\n\t- S\n", 1, 0),
            (
                "B6",
                "- Alpha\n  collapsed:: true\n\t- A1\n- Beta\n\t- Kid\n",
                2,
                0,
            ),
        ] {
            let (root, db) = setup(original);
            let mut e =
                FileEditor::open(&root, &db, "pages/A.md", ordinal, original, None).unwrap();
            let id = e.id().unwrap();
            let target = e.front.block_identities().unwrap()[neighbor].clone();
            assert_eq!(
                e.join(&target, true).unwrap_err().to_string(),
                "Both blocks have children; move them first",
                "{case}"
            );
            assert_eq!(e.id().unwrap(), id, "{case}");
            assert!(e.flush().unwrap());
            assert_eq!(
                fs::read(root.join("pages/A.md")).unwrap(),
                original.as_bytes(),
                "{case}"
            );
            assert_eq!(e.undo(false).unwrap(), None, "{case}");
            drop(e);
            fs::remove_dir_all(root).unwrap();
        }
        // B13: a pre-block editor cannot perform structural block operations.
        let original = "title:: Keep\n- Alpha\n- Beta\n- After\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open_pre_block(&root, &db, "pages/A.md", original, None).unwrap();
        let target = e.front.pre_block_bullet_identities().unwrap()[0].clone();
        assert!(
            e.join(&target, true)
                .unwrap_err()
                .to_string()
                .contains("pre-block")
        );
        assert_eq!(
            fs::read(root.join("pages/A.md")).unwrap(),
            original.as_bytes()
        );
        drop(e);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 1, original, None).unwrap();
        let ids = e.front.block_identities().unwrap();
        for target in [&ids[1], &ids[2]] {
            assert_eq!(
                e.join(target, true).unwrap_err().to_string(),
                "The neighboring block changed order; refresh and retry"
            );
        }
        assert_eq!(
            e.join("missing", true).unwrap_err().to_string(),
            "The neighboring block changed; refresh and retry"
        );
        assert_eq!(e.join("", true).unwrap(), None);
        assert_eq!(e.id().unwrap(), ids[1]);
        assert_eq!(e.undo(false).unwrap(), None);
        assert!(e.flush().unwrap());
        assert_eq!(
            fs::read(root.join("pages/A.md")).unwrap(),
            original.as_bytes()
        );
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn editor_ops_merge_reconciles_and_guards_foreign_changes() {
        let original = "- Alpha\n- Beta\n\t- Kid\n- After\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 1, original, None).unwrap();
        let target = e.front.block_identities().unwrap()[0].clone();
        e.splice(4, 0, " OUR").unwrap();
        fs::write(
            root.join("pages/A.md"),
            "- Alpha THEIR\n- Beta\n\t- Kid\n- After\n",
        )
        .unwrap();
        assert_eq!(e.join(&target, true).unwrap(), Some(11));
        assert!(e.flush().unwrap());
        let merged = "- Alpha THEIRBeta OUR\n\t- Kid\n- After\n";
        assert_eq!(
            fs::read(root.join("pages/A.md")).unwrap(),
            merged.as_bytes()
        );
        assert_eq!(e.undo(false).unwrap(), Some(0));
        assert!(e.flush().unwrap());
        assert_eq!(
            fs::read(root.join("pages/A.md")).unwrap(),
            b"- Alpha THEIR\n- Beta OUR\n\t- Kid\n- After\n"
        );
        assert!(e.undo(false).unwrap().is_some());
        assert!(e.flush().unwrap());
        assert_eq!(
            fs::read(root.join("pages/A.md")).unwrap(),
            b"- Alpha THEIR\n- Beta\n\t- Kid\n- After\n"
        );
        assert!(e.undo(true).unwrap().is_some());
        assert!(e.undo(true).unwrap().is_some());
        assert!(e.flush().unwrap());
        assert_eq!(
            fs::read(root.join("pages/A.md")).unwrap(),
            merged.as_bytes()
        );
        let foreign = "- Alpha THEIRBeta OUR\n\t- THEIR Kid\n- After\n";
        fs::write(root.join("pages/A.md"), foreign).unwrap();
        assert!(
            e.undo(false)
                .unwrap_err()
                .to_string()
                .contains("Another edit")
        );
        assert_eq!(
            fs::read(root.join("pages/A.md")).unwrap(),
            foreign.as_bytes()
        );
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn ensure_id_preserves_source_layout_and_publishes_identity() {
        for (original, ordinal, expected) in [
            ("- Alpha\n", 0, "- Alpha\n  id:: {id}\n"),
            ("- Alpha\r\n", 0, "- Alpha\r\n  id:: {id}\r\n"),
            (
                "- Parent\n\t- Alpha\n",
                1,
                "- Parent\n\t- Alpha\n\t  id:: {id}\n",
            ),
            (
                "- Parent\n  - Alpha\n",
                1,
                "- Parent\n  - Alpha\n    id:: {id}\n",
            ),
            (
                "- Alpha\n  custom:: keep\n",
                0,
                "- Alpha\n  custom:: keep\n  id:: {id}\n",
            ),
            (
                "- Alpha\n  - Child\n- Next\n",
                0,
                "- Alpha\n  id:: {id}\n  - Child\n- Next\n",
            ),
            ("- Alpha", 0, "- Alpha\n  id:: {id}"),
            (
                "- Alpha\r\n  custom:: keep",
                0,
                "- Alpha\r\n  custom:: keep\r\n  id:: {id}",
            ),
        ] {
            let (root, db) = setup(original);
            let mut e =
                FileEditor::open(&root, &db, "pages/A.md", ordinal, original, None).unwrap();
            let anchor = e.anchor.to_string();
            assert!(e.id().unwrap().starts_with("source:"));
            let mut archive = crate::archive::Archive::from_directory(&root).unwrap();
            archive
                .replace_page(
                    "pages/A.md",
                    original.as_bytes().to_vec(),
                    &e.front.block_identities().unwrap(),
                )
                .unwrap();
            assert_eq!(
                archive.page_blocks("pages/A.md").unwrap()[ordinal].id,
                e.id().unwrap()
            );
            let view_before = e.text().unwrap();
            let id = e.ensure_id().unwrap();
            assert_eq!(uuid::Uuid::parse_str(&id).unwrap().get_version_num(), 4);
            assert_eq!(e.id().unwrap(), id);
            assert_eq!(e.anchor.to_string(), anchor);
            assert_eq!(e.text().unwrap(), view_before);
            assert_eq!(e.ensure_id().unwrap(), id);
            assert!(e.flush().unwrap());
            let expected = expected.replace("{id}", &id);
            assert_eq!(
                fs::read(root.join("pages/A.md")).unwrap(),
                expected.as_bytes()
            );
            assert_eq!(e.undo(false).unwrap(), None, "identity is not prose undo");
            assert_eq!(e.front.text().unwrap(), expected);
            let (saved, identities) = e.acknowledged_page().unwrap();
            archive
                .replace_page("pages/A.md", saved.into_bytes(), &identities)
                .unwrap();
            assert_eq!(archive.page_blocks("pages/A.md").unwrap()[ordinal].id, id);
            drop(archive);
            drop(e);
            fs::remove_dir_all(root).unwrap();
        }
    }

    #[test]
    fn ensure_id_existing_is_byte_identical_and_survives_prior_prose_undo() {
        let original =
            "- Alpha\r\n  ID::  6987E31A-B962-425A-AD5D-35200975C732  \r\n  custom:: keep\r\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
        let heads = e.front.doc.get_heads();
        assert_eq!(
            e.ensure_id().unwrap(),
            "6987e31a-b962-425a-ad5d-35200975c732"
        );
        assert_eq!(e.front.doc.get_heads(), heads);
        assert!(e.flush().unwrap());
        assert_eq!(
            fs::read(root.join("pages/A.md")).unwrap(),
            original.as_bytes()
        );
        assert_eq!(e.text().unwrap(), "Alpha\ncustom:: keep");
        drop(e);
        fs::remove_dir_all(root).unwrap();

        let (root, db) = setup("- Alpha\n");
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 0, "- Alpha\n", None).unwrap();
        e.splice(5, 0, "β🙂").unwrap();
        let id = e.ensure_id().unwrap();
        assert!(e.undo(false).unwrap().is_some());
        assert!(e.flush().unwrap());
        assert_eq!(e.front.text().unwrap(), format!("- Alpha\n  id:: {id}\n"));
        assert_eq!(e.id().unwrap(), id);
        assert!(e.undo(true).unwrap().is_some());
        assert!(e.flush().unwrap());
        assert_eq!(
            e.front.text().unwrap(),
            format!("- Alphaβ🙂\n  id:: {id}\n")
        );
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn hidden_id_splice_split_and_undo_preserve_exact_metadata() {
        for (original, spliced, split) in [
            (
                "- α🙂omega\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n",
                "- α🙂tail\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n",
                "- α🙂tail\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n- \n",
            ),
            (
                "- α🙂omega\r\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\r\n  custom:: keep\r\n\t- Child\r\n- Next",
                "- α🙂tail\r\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\r\n  custom:: keep\r\n\t- Child\r\n- Next",
                "- α🙂tail\r\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\r\n  custom:: keep\r\n\t- \r\n\t- Child\r\n- Next",
            ),
        ] {
            let (root, db) = setup(original);
            let mut e = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
            let id = e.id().unwrap();
            assert!(e.text().unwrap().starts_with("α🙂omega"));
            assert!(!e.text().unwrap().contains("id::"));
            assert_eq!(content_end(&e.text().unwrap()), 8);
            assert!(e.splice(2, 0, "surrogate").is_err());
            e.splice(3, 5, "tail").unwrap();
            assert!(e.flush().unwrap());
            assert_eq!(e.front.text().unwrap(), spliced);
            e.split_block(7, 7).unwrap();
            assert!(e.flush().unwrap());
            assert_eq!(e.front.text().unwrap(), split);
            assert!(e.undo(false).unwrap().is_some());
            assert_eq!(e.id().unwrap(), id);
            assert!(e.flush().unwrap());
            assert_eq!(e.front.text().unwrap(), spliced);
            assert!(e.undo(false).unwrap().is_some());
            assert!(e.flush().unwrap());
            assert_eq!(
                fs::read(root.join("pages/A.md")).unwrap(),
                original.as_bytes()
            );
            drop(e);
            fs::remove_dir_all(root).unwrap();
        }
    }

    #[test]
    fn hidden_ids_skip_only_uuid_properties_and_keep_empty_anchors() {
        assert!(hidden_id_spans("text\nid:: invalid").is_empty());
        assert!(hidden_id_spans("```\nid:: 6987e31a-b962-425a-ad5d-35200975c732\n```").is_empty());
        let original = "- \n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n- Next\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
        assert_eq!(e.text().unwrap(), "");
        let target = e.front.block_identities().unwrap()[1].clone();
        assert_eq!(e.remove_empty(false, &target).unwrap(), None);
        e.insert_markdown("- Pasted\n").unwrap();
        assert!(e.flush().unwrap());
        assert_eq!(
            e.front.text().unwrap(),
            "- \n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n- Pasted\n- Next\n"
        );
        assert!(e.undo(false).unwrap().is_some());
        assert!(e.flush().unwrap());
        assert_eq!(e.front.text().unwrap(), original);
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn hidden_id_crossing_splices_preserve_metadata_and_undo() {
        for (original, visible, at, delete, insert, expected) in [
            (
                "- Alpha\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n  custom:: keep\n",
                "Alpha\ncustom:: keep",
                0,
                19,
                "Beta",
                "- Beta\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n",
            ),
            (
                "- Alpha\r\n  ID::  6987E31A-B962-425A-AD5D-35200975C732  \r\n  custom:: keep\r\n",
                "Alpha\ncustom:: keep",
                6,
                13,
                "custom:: new",
                "- Alpha\r\n  ID::  6987E31A-B962-425A-AD5D-35200975C732  \r\n  custom:: new\r\n",
            ),
            (
                "- id:: 6987e31a-b962-425a-ad5d-35200975c732\n",
                "",
                0,
                0,
                "Beta",
                "- Beta\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n",
            ),
            (
                "- \n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n",
                "",
                0,
                0,
                "Beta",
                "- Beta\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n",
            ),
            (
                "- id:: 6987e31a-b962-425a-ad5d-35200975c732\r\n  Alpha\r\n",
                "Alpha",
                0,
                5,
                "Beta",
                "- id:: 6987e31a-b962-425a-ad5d-35200975c732\r\n  Beta\r\n",
            ),
        ] {
            let (root, db) = setup(original);
            let mut e = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
            let id = e.id().unwrap();
            assert_eq!(e.text().unwrap(), visible);
            e.splice(at, delete, insert).unwrap();
            assert!(e.flush().unwrap());
            assert_eq!(e.front.text().unwrap(), expected);
            assert_eq!(e.id().unwrap(), id);
            assert!(e.undo(false).unwrap().is_some());
            assert!(e.flush().unwrap());
            assert_eq!(e.front.text().unwrap(), original);
            assert!(e.undo(true).unwrap().is_some());
            assert!(e.flush().unwrap());
            assert_eq!(
                fs::read(root.join("pages/A.md")).unwrap(),
                expected.as_bytes()
            );
            drop(e);
            fs::remove_dir_all(root).unwrap();
        }
    }

    #[test]
    fn generated_hidden_id_views_keep_unicode_offsets_and_property_bytes() {
        let mut seed = uuid::Uuid::new_v4().as_u128() as u64;
        eprintln!("hidden id view seed={seed}");
        for _ in 0..32 {
            seed ^= seed << 13;
            seed ^= seed >> 7;
            seed ^= seed << 17;
            let indent = if seed & 1 == 0 { "\t" } else { "  " };
            let eol = if seed & 2 == 0 { "\r\n" } else { "\n" };
            let uuid = uuid::Uuid::new_v4().to_string();
            let property = format!("{indent}  ID::  {}  {eol}", uuid.to_uppercase());
            let other = format!("{indent}  custom:: keep{eol}");
            let metadata = if seed & 4 == 0 {
                property + &other
            } else {
                other + &property
            };
            let original = format!("- Parent{eol}{indent}- é🙂猫{eol}{metadata}");
            let (root, db) = setup(&original);
            let mut e = FileEditor::open(&root, &db, "pages/A.md", 1, &original, None).unwrap();
            assert_eq!(e.text().unwrap(), "é🙂猫\ncustom:: keep");
            assert_eq!(e.id().unwrap(), uuid);
            e.splice(3, 1, "魚").unwrap();
            assert!(e.flush().unwrap());
            let expected = format!("- Parent{eol}{indent}- é🙂魚{eol}{metadata}");
            assert_eq!(e.front.text().unwrap(), expected);
            assert!(e.undo(false).unwrap().is_some());
            assert!(e.flush().unwrap());
            assert_eq!(e.front.text().unwrap(), original);
            drop(e);
            fs::remove_dir_all(root).unwrap();
        }
    }

    #[test]
    fn ensure_id_rejects_fences_and_pre_blocks_without_writing() {
        let original = "- ```md\n  still open\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
        let heads = e.front.doc.get_heads();
        assert!(
            e.ensure_id()
                .unwrap_err()
                .to_string()
                .contains("code fence")
        );
        assert_eq!(e.front.doc.get_heads(), heads);
        drop(e);
        let mut e = FileEditor::open_pre_block(&root, &db, "pages/A.md", original, None).unwrap();
        assert!(e.ensure_id().is_err());
        assert_eq!(e.front.text().unwrap(), original);
        drop(e);
        assert_eq!(
            fs::read(root.join("pages/A.md")).unwrap(),
            original.as_bytes()
        );
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn ensured_id_and_offline_text_converge_under_duplicate_reordered_updates() {
        let original = "- Alpha🙂\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
        let mut left = e.front.fork();
        let mut right = e.front.fork();
        left.splice(2, 0, "LEFT ").unwrap();
        right.splice(8, 0, " RIGHT").unwrap();
        let id = e.ensure_id().unwrap();
        let mut reordered = e.front.fork();
        e.front.merge_doc(&mut left).unwrap();
        e.front.merge_doc(&mut right).unwrap();
        e.front.merge_doc(&mut left).unwrap();
        reordered.merge_doc(&mut right).unwrap();
        reordered.merge_doc(&mut left).unwrap();
        reordered.merge_doc(&mut right).unwrap();
        let expected = format!("- LEFT Alpha🙂 RIGHT\n  id:: {id}\n");
        assert_eq!(reordered.text().unwrap(), expected);
        assert_eq!(e.front.text().unwrap(), expected);
        assert_eq!(e.id().unwrap(), id);
        assert_eq!(e.text().unwrap(), "LEFT Alpha🙂 RIGHT");
        assert!(e.flush().unwrap());
        assert_eq!(
            fs::read(root.join("pages/A.md")).unwrap(),
            expected.as_bytes()
        );
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
    mod undo_grouping {
        use super::*;

        fn with_editor(original: &str, run: impl FnOnce(&mut FileEditor)) {
            let (root, db) = setup(original);
            let mut editor = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
            run(&mut editor);
            drop(editor);
            fs::remove_dir_all(root).unwrap();
        }

        fn type_cat(editor: &mut FileEditor, delay: Duration) {
            for (at, text) in ["c", "a", "t"].into_iter().enumerate() {
                if at > 0 {
                    thread::sleep(delay);
                }
                editor.splice(at, 0, text).unwrap();
            }
            assert_eq!(editor.text().unwrap(), "cat");
        }

        #[test]
        fn word_groups_fast_typing() {
            with_editor("- \n", |editor| {
                editor.set_undo_grouping("word");
                type_cat(editor, Duration::ZERO);
                assert!(editor.undo(false).unwrap().is_some());
                assert_eq!(editor.text().unwrap(), "");
                assert_eq!(editor.undo(false).unwrap(), None);
            });
        }

        #[test]
        fn word_recognizes_unicode_whitespace_after_a_surrogate_pair() {
            with_editor("\u{feff}- \r\n", |editor| {
                editor.set_undo_grouping("word");
                let mut at = 0;
                for text in ["é", "🙂", "\u{2003}", "中"] {
                    editor.splice(at, 0, text).unwrap();
                    at += text.encode_utf16().count();
                }
                assert_eq!(editor.text().unwrap(), "é🙂\u{2003}中");
                for expected in ["é🙂\u{2003}", ""] {
                    assert!(editor.undo(false).unwrap().is_some());
                    assert_eq!(editor.text().unwrap(), expected);
                }
                assert_eq!(editor.undo(false).unwrap(), None);
                assert_eq!(editor.front.text().unwrap(), "\u{feff}- \r\n");
            });
        }

        #[test]
        fn word_keeps_newlines_and_pastes_as_separate_actions() {
            with_editor("- \n", |editor| {
                editor.set_undo_grouping("word");
                type_cat(editor, Duration::ZERO);
                editor.splice(3, 0, "\n").unwrap();
                editor.splice(4, 0, "dog").unwrap();
                editor.splice(7, 0, "s").unwrap();
                assert_eq!(editor.text().unwrap(), "cat\ndogs");
                for expected in ["cat\ndog", "cat\n", "cat", ""] {
                    assert!(editor.undo(false).unwrap().is_some());
                    assert_eq!(editor.text().unwrap(), expected);
                }
                assert_eq!(editor.undo(false).unwrap(), None);
            });
        }

        #[test]
        fn word_respects_caret_moves_and_explicit_boundaries() {
            for boundary in [false, true] {
                with_editor("- \n", |editor| {
                    editor.set_undo_grouping("word");
                    type_cat(editor, Duration::ZERO);
                    if boundary {
                        editor.history_boundary();
                        editor.splice(3, 0, "s").unwrap();
                        assert_eq!(editor.text().unwrap(), "cats");
                    } else {
                        editor.splice(0, 0, "X").unwrap();
                        assert_eq!(editor.text().unwrap(), "Xcat");
                    }
                    for expected in ["cat", ""] {
                        assert!(editor.undo(false).unwrap().is_some());
                        assert_eq!(editor.text().unwrap(), expected);
                    }
                    assert_eq!(editor.undo(false).unwrap(), None);
                });
            }
        }

        #[test]
        fn word_keeps_typing_and_deletion_separate_and_tracks_restored_ids() {
            with_editor("- \n", |editor| {
                editor.set_undo_grouping("word");
                type_cat(editor, Duration::ZERO);
                editor.splice(2, 1, "").unwrap();
                assert_eq!(editor.text().unwrap(), "ca");
                for expected in ["cat", ""] {
                    assert!(editor.undo(false).unwrap().is_some());
                    assert_eq!(editor.text().unwrap(), expected);
                }
                for expected in ["cat", "ca"] {
                    assert!(editor.undo(true).unwrap().is_some());
                    assert_eq!(editor.text().unwrap(), expected);
                }
            });
        }

        #[test]
        fn pause_still_groups_across_spaces() {
            with_editor("- \n", |editor| {
                editor.set_undo_grouping("pause");
                for (at, text) in ["c", "a", "t", " ", "d", "o", "g"].into_iter().enumerate() {
                    editor.splice(at, 0, text).unwrap();
                }
                assert!(editor.undo(false).unwrap().is_some());
                assert_eq!(editor.text().unwrap(), "");
                assert_eq!(editor.undo(false).unwrap(), None);
            });
        }

        #[test]
        fn pause_and_unknown_modes_restore_the_pause_policy() {
            for mode in ["pause", "unknown"] {
                with_editor("- \n", |editor| {
                    editor.set_undo_grouping("word");
                    editor.set_undo_grouping(mode);
                    type_cat(editor, Duration::from_millis(900));
                    for expected in ["ca", "c", ""] {
                        assert!(editor.undo(false).unwrap().is_some());
                        assert_eq!(editor.text().unwrap(), expected);
                    }
                    assert_eq!(editor.undo(false).unwrap(), None);
                });
            }
        }

        #[test]
        fn keystroke_keeps_forward_deletes_separate() {
            with_editor("- cat\n", |editor| {
                editor.set_undo_grouping("keystroke");
                for _ in 0..3 {
                    editor.splice(0, 1, "").unwrap();
                }
                assert_eq!(editor.text().unwrap(), "");
                for expected in ["t", "at", "cat"] {
                    assert!(editor.undo(false).unwrap().is_some());
                    assert_eq!(editor.text().unwrap(), expected);
                }
                assert_eq!(editor.undo(false).unwrap(), None);
            });
        }

        #[test]
        fn mode_changes_preserve_document_and_history_but_end_the_current_group() {
            with_editor("- \n", |editor| {
                editor.set_undo_grouping("word");
                editor.splice(0, 0, "c").unwrap();
                editor.set_undo_grouping("word"); // Reapplying a setting is idempotent.
                editor.splice(1, 0, "a").unwrap();
                let heads = editor.front.doc.get_heads();
                editor.set_undo_grouping("pause");
                assert_eq!(editor.front.doc.get_heads(), heads);
                assert_eq!(editor.text().unwrap(), "ca");
                editor.splice(2, 0, "t").unwrap();
                for expected in ["ca", ""] {
                    assert!(editor.undo(false).unwrap().is_some());
                    assert_eq!(editor.text().unwrap(), expected);
                }
                let heads = editor.front.doc.get_heads();
                editor.set_undo_grouping("keystroke");
                assert_eq!(editor.front.doc.get_heads(), heads);
                for expected in ["ca", "cat"] {
                    assert!(editor.undo(true).unwrap().is_some());
                    assert_eq!(editor.text().unwrap(), expected);
                }
            });
        }

        #[test]
        fn keystroke_never_merges_three_characters() {
            with_editor("- \n", |editor| {
                editor.set_undo_grouping("keystroke");
                type_cat(editor, Duration::ZERO);
                for expected in ["ca", "c", ""] {
                    assert!(editor.undo(false).unwrap().is_some());
                    assert_eq!(editor.text().unwrap(), expected);
                }
                assert_eq!(editor.undo(false).unwrap(), None);
                for expected in ["c", "ca", "cat"] {
                    assert!(editor.undo(true).unwrap().is_some());
                    assert_eq!(editor.text().unwrap(), expected);
                }
            });
        }

        #[test]
        fn word_deletion_stops_at_deleted_whitespace_in_both_directions() {
            for (backwards, expected) in [(false, ["dog", "cat dog"]), (true, ["cat", "cat dog"])] {
                with_editor("- cat dog\n", |editor| {
                    editor.set_undo_grouping("word");
                    for step in 0..7 {
                        let at = if backwards { 6 - step } else { 0 };
                        editor.splice(at, 1, "").unwrap();
                    }
                    assert_eq!(editor.text().unwrap(), "");
                    for text in expected {
                        assert!(editor.undo(false).unwrap().is_some());
                        assert_eq!(editor.text().unwrap(), text);
                    }
                    assert_eq!(editor.undo(false).unwrap(), None);
                    assert!(editor.undo(true).unwrap().is_some());
                    assert_eq!(
                        editor.text().unwrap(),
                        if backwards { "cat" } else { "dog" }
                    );
                    assert!(editor.undo(true).unwrap().is_some());
                    assert_eq!(editor.text().unwrap(), "");
                });
            }
        }

        #[test]
        fn word_groups_backspaces_regardless_of_delay() {
            for delay in [Duration::ZERO, Duration::from_millis(900)] {
                with_editor("- cat\n", |editor| {
                    editor.set_undo_grouping("word");
                    for at in [2, 1, 0] {
                        if at < 2 {
                            thread::sleep(delay);
                        }
                        editor.splice(at, 1, "").unwrap();
                    }
                    assert_eq!(editor.text().unwrap(), "");
                    assert!(editor.undo(false).unwrap().is_some());
                    assert_eq!(editor.text().unwrap(), "cat");
                    assert_eq!(editor.undo(false).unwrap(), None);
                    assert!(editor.undo(true).unwrap().is_some());
                    assert_eq!(editor.text().unwrap(), "");
                });
            }
        }

        #[test]
        fn word_space_ends_the_group_before_the_next_word() {
            with_editor("- \n", |editor| {
                editor.set_undo_grouping("word");
                for (at, text) in ["c", "a", "t", " ", "d", "o", "g"].into_iter().enumerate() {
                    editor.splice(at, 0, text).unwrap();
                }
                assert_eq!(editor.text().unwrap(), "cat dog");
                for expected in ["cat ", ""] {
                    assert!(editor.undo(false).unwrap().is_some());
                    assert_eq!(editor.text().unwrap(), expected);
                }
                assert_eq!(editor.undo(false).unwrap(), None);
                for expected in ["cat ", "cat dog"] {
                    assert!(editor.undo(true).unwrap().is_some());
                    assert_eq!(editor.text().unwrap(), expected);
                }
            });
        }

        #[test]
        fn word_groups_typing_after_900ms() {
            with_editor("- \n", |editor| {
                editor.set_undo_grouping("word");
                type_cat(editor, Duration::from_millis(900));
                assert_eq!(editor.undo(false).unwrap(), Some(0));
                assert_eq!(editor.text().unwrap(), "");
                assert_eq!(editor.undo(false).unwrap(), None);
                assert!(editor.undo(true).unwrap().is_some());
                assert_eq!(editor.text().unwrap(), "cat");
            });
        }

        #[test]
        fn pause_default_groups_fast_typing() {
            with_editor("- \n", |editor| {
                type_cat(editor, Duration::ZERO);
                assert_eq!(editor.undo(false).unwrap(), Some(0));
                assert_eq!(editor.text().unwrap(), "");
                assert_eq!(editor.undo(false).unwrap(), None);
                assert!(editor.undo(true).unwrap().is_some());
                assert_eq!(editor.text().unwrap(), "cat");
            });
        }

        #[test]
        fn pause_default_separates_typing_after_900ms() {
            with_editor("- \n", |editor| {
                type_cat(editor, Duration::from_millis(900));
                for expected in ["ca", "c", ""] {
                    assert!(editor.undo(false).unwrap().is_some());
                    assert_eq!(editor.text().unwrap(), expected);
                }
                assert_eq!(editor.undo(false).unwrap(), None);
            });
        }
    }
    #[test]
    fn raw_pre_block_create_from_empty() {
        let original = "- first\n\t- child\n- last\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open_pre_block(&root, &db, "pages/A.md", original, None).unwrap();
        assert_eq!(e.text().unwrap(), "");
        let ids = e.front.block_identities().unwrap();
        e.splice(0, 0, "title:: New\ntags:: test").unwrap();
        assert!(e.flush().unwrap());
        let expected = "title:: New\ntags:: test\n- first\n\t- child\n- last\n";
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            expected
        );
        assert_eq!(e.front.block_identities().unwrap(), ids);
        drop(e);
        assert_eq!(
            crate::files::recover(&root, &db, "pages/A.md").unwrap(),
            expected
        );
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn pre_block_editor_changes_bare_heading_without_moving_bullets() {
        let original = "### \"#[[Goblin Arrows]]\"\n- \n\t- child\n- last\n  id:: 2fb62b62-13c8-45f1-88bf-2f12d581c27e\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open_pre_block(&root, &db, "pages/A.md", original, None).unwrap();
        let ids = e.front.pre_block_bullet_identities().unwrap();
        assert_eq!(e.id().unwrap(), "pre-block:10:pages/A.md");
        assert!(e.is_pre_block());
        e.splice(8, 6, "Kobold").unwrap();
        let expected = original.replacen("Goblin", "Kobold", 1);
        assert!(e.flush().unwrap());
        assert_eq!(
            fs::read(root.join("pages/A.md")).unwrap(),
            expected.as_bytes()
        );
        assert_eq!(e.front.pre_block_bullet_identities().unwrap(), ids);
        let parsed = SourcePage::parse_pre_block(expected.as_bytes().to_vec()).unwrap();
        assert_eq!(
            parsed
                .blocks
                .iter()
                .enumerate()
                .map(|(ordinal, b)| {
                    let editor =
                        FileEditor::open_legacy(&root, &db, "pages/A.md", ordinal, &expected, None)
                            .unwrap();
                    (b.depth, editor.text().unwrap())
                })
                .collect::<Vec<_>>(),
            [
                (0, "".to_string()),
                (1, "child".to_string()),
                (0, "last".to_string())
            ]
        );
        assert_eq!(parsed.covered_bytes(), expected.as_bytes());
        let sentinel = e.id().unwrap();
        e.undo(false).unwrap();
        assert!(e.flush().unwrap());
        assert_eq!(e.front.text().unwrap(), original);
        e.undo(true).unwrap();
        assert!(e.flush().unwrap());
        assert_eq!(e.front.text().unwrap(), expected);
        assert_eq!(e.id().unwrap(), sentinel);
        drop(e);
        let e = FileEditor::open_pre_block(&root, &db, "pages/A.md", &expected, None).unwrap();
        assert_eq!(e.id().unwrap(), sentinel);
        assert_eq!(e.front.pre_block_bullet_identities().unwrap(), ids);
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn pre_block_editor_vanya_preserves_malformed_meta_properties_and_fences() {
        let original = "\u{feff}title:: Vanya\r\nalias:: Keep\r\n\r\n## Vanya 🙂 God-Killer\r\n-*meta: This is a player character.*\r\n```md\r\ntitle:: literal\r\n- fenced bullet\r\n```\r\n\r\n- *meta: First bullet*\r\n\t- child";
        let (root, db) = setup(original);
        let mut e = FileEditor::open_pre_block(&root, &db, "pages/A.md", original, None).unwrap();
        assert_eq!(
            e.text().unwrap(),
            "title:: Vanya\nalias:: Keep\n\n## Vanya 🙂 God-Killer\n-*meta: This is a player character.*\n```md\ntitle:: literal\n- fenced bullet\n```\n\n"
        );
        let ids = e.front.pre_block_bullet_identities().unwrap();
        assert!(e.splice(38, 0, "bad").is_err(), "surrogate split must fail");
        e.splice(40, 3, "Dragon").unwrap();
        assert!(e.flush().unwrap());
        let expected = original.replace("God-Killer", "Dragon-Killer");
        assert_eq!(e.front.text().unwrap(), expected);
        assert_eq!(
            fs::read(root.join("pages/A.md")).unwrap(),
            expected.as_bytes()
        );
        assert_eq!(e.front.pre_block_bullet_identities().unwrap(), ids);
        assert_eq!(
            SourcePage::parse_pre_block(expected.as_bytes().to_vec())
                .unwrap()
                .covered_bytes(),
            expected.as_bytes()
        );
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn pre_block_editor_no_edit_is_byte_identical_including_properties() {
        for original in [
            "Heading\n- first\n",
            "\u{feff}Heading\r\n- first",
            "Heading",
            "title:: X\nHeading\n",
            "\u{feff}title:: X\r\nalias:: Other\r\n- first",
            "title:: X\n\n- first\n",
        ] {
            let (root, db) = setup(original);
            let parsed = SourcePage::parse_pre_block(original.as_bytes().to_vec()).unwrap();
            assert_eq!(parsed.covered_bytes(), original.as_bytes());
            let mut e =
                FileEditor::open_pre_block(&root, &db, "pages/A.md", original, None).unwrap();
            e.save();
            assert!(e.flush().unwrap());
            assert_eq!(
                fs::read(root.join("pages/A.md")).unwrap(),
                original.as_bytes()
            );
            drop(e);
            assert_eq!(
                fs::read(root.join("pages/A.md")).unwrap(),
                original.as_bytes()
            );
            fs::remove_dir_all(root).unwrap();
        }
    }
    #[test]
    fn pre_block_editor_refuses_bullet_structure_but_allows_property_edits() {
        let original = "Heading\ntitle:: Keep\nSecond\n- first\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open_pre_block(&root, &db, "pages/A.md", original, None).unwrap();
        assert_eq!(e.text().unwrap(), "Heading\ntitle:: Keep\nSecond\n");
        assert!(e.splice(0, 0, "- ").is_err());
        assert!(e.splice(0, 0, "```md\n").is_err());
        assert!(e.add_block().is_err());
        assert!(e.split_block(0, 0).is_err());
        assert!(e.indent_block(false, 0, Outdent::Logical).is_err());
        assert!(e.remove_empty(true, "anything").is_err());
        assert!(e.remove_run(None).is_err());
        assert!(e.remove_rows(None).is_err());
        assert!(e.insert_markdown("- pasted").is_err());
        assert!(e.set_collapsed(true).is_err());
        assert_eq!(e.front.text().unwrap(), original);
        assert!(e.undo(false).unwrap().is_none());
        e.splice(21, 6, "Changed").unwrap();
        assert!(e.flush().unwrap());
        assert_eq!(
            e.front.text().unwrap(),
            "Heading\ntitle:: Keep\nChanged\n- first\n"
        );
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn pre_block_editor_empty_draft_retyping_and_undo_keep_bare_slot() {
        for (original, expected) in [
            ("Heading", "New 🙂\nsecond"),
            // Erasing this whole region removes every CRLF in the file. New
            // lines then use LF, the existing no-line-ending default.
            (
                "\u{feff}title:: X\r\nHeading\r\n- first",
                "\u{feff}New 🙂\nsecond\n- first",
            ),
        ] {
            let (root, db) = setup(original);
            let mut e =
                FileEditor::open_pre_block(&root, &db, "pages/A.md", original, None).unwrap();
            let ids = e.front.pre_block_bullet_identities().unwrap();
            let old_text = e.text().unwrap();
            e.splice(0, old_text.encode_utf16().count(), "").unwrap();
            assert!(e.flush().unwrap());
            assert_eq!(e.text().unwrap(), "");
            e.history_boundary();
            e.splice(0, 0, "New 🙂\nsecond").unwrap();
            assert!(e.flush().unwrap());
            assert_eq!(e.front.text().unwrap(), expected);
            assert_eq!(e.front.pre_block_bullet_identities().unwrap(), ids);
            e.undo(false).unwrap();
            assert_eq!(e.text().unwrap(), "");
            e.undo(false).unwrap();
            assert_eq!(e.text().unwrap(), old_text);
            e.undo(true).unwrap();
            assert_eq!(e.text().unwrap(), "");
            e.undo(true).unwrap();
            assert_eq!(e.front.text().unwrap(), expected);
            drop(e);
            fs::remove_dir_all(root).unwrap();
        }
    }
    #[test]
    fn pre_block_editor_external_edits_merge_and_undo_keeps_foreign_text() {
        let original = "title:: Keep\nHeading\nOther line\n- first\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open_pre_block(&root, &db, "pages/A.md", original, None).unwrap();
        let ids = e.front.pre_block_bullet_identities().unwrap();
        e.splice(20, 0, " LOCAL").unwrap();
        fs::write(
            root.join("pages/A.md"),
            "title:: Outside\nHeading\nOther FOREIGN line\n- first REMOTE\n",
        )
        .unwrap();
        assert!(e.flush().unwrap());
        assert_eq!(
            e.front.text().unwrap(),
            "title:: Outside\nHeading LOCAL\nOther FOREIGN line\n- first REMOTE\n"
        );
        assert_eq!(e.front.pre_block_bullet_identities().unwrap(), ids);
        e.undo(false).unwrap();
        assert!(e.flush().unwrap());
        assert_eq!(
            e.front.text().unwrap(),
            "title:: Outside\nHeading\nOther FOREIGN line\n- first REMOTE\n"
        );
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn pre_block_editor_poll_tracks_unicode_selection_and_external_empty_page() {
        let original = "A🙂Z\r\n- first";
        let (root, db) = setup(original);
        let mut e = FileEditor::open_pre_block(&root, &db, "pages/A.md", original, None).unwrap();
        assert!(e.flush().unwrap());
        fs::write(root.join("pages/A.md"), "外 A🙂Z\r\n- first").unwrap();
        let deadline = Instant::now() + Duration::from_secs(5);
        loop {
            let update = e.poll_selection(3, 4).unwrap();
            if update.changed {
                assert_eq!(update.text, "外 A🙂Z\n");
                assert_eq!((update.caret, update.selection), (5, 6));
                break;
            }
            assert!(
                Instant::now() < deadline,
                "worker did not report external edit"
            );
            thread::sleep(Duration::from_millis(20));
        }
        // A text editor outside Leyline can erase every source character,
        // including the terminator used as the pre-block's empty-draft slot.
        fs::write(root.join("pages/A.md"), "").unwrap();
        assert!(e.flush().unwrap());
        assert_eq!(e.text().unwrap(), "");
        e.splice(0, 0, "New bare heading").unwrap();
        assert!(e.flush().unwrap());
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            "New bare heading"
        );
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn pre_block_editor_offline_duplicate_reordered_updates_converge() {
        let original = "Heading\nOther\n- first\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open_pre_block(&root, &db, "pages/A.md", original, None).unwrap();
        let ids = e.front.pre_block_bullet_identities().unwrap();
        let mut b = e.front.fork();
        let mut c = e.front.fork();
        e.splice(7, 0, " LOCAL").unwrap();
        b.splice(13, 0, " REMOTE").unwrap();
        c.splice(21, 0, " THIRD").unwrap();
        let a_state = e.front.save();
        let b_state = b.save();
        let c_state = c.save();
        for state in [&c_state, &b_state, &c_state] {
            e.front.merge(state).unwrap();
        }
        for state in [&a_state, &c_state, &a_state] {
            b.merge(state).unwrap();
        }
        for state in [&b_state, &a_state, &b_state] {
            c.merge(state).unwrap();
        }
        let expected = "Heading LOCAL\nOther REMOTE\n- first THIRD\n";
        assert_eq!(e.front.text().unwrap(), expected);
        assert_eq!(b.text().unwrap(), expected);
        assert_eq!(c.text().unwrap(), expected);
        assert_eq!(e.front.pre_block_bullet_identities().unwrap(), ids);
        assert!(e.flush().unwrap());
        e.undo(false).unwrap();
        assert!(e.flush().unwrap());
        assert_eq!(
            e.front.text().unwrap(),
            "Heading\nOther REMOTE\n- first THIRD\n"
        );
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn pre_block_editor_page_history_crosses_between_bare_content_and_bullets() {
        let original = "Heading\n- first\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open_pre_block(&root, &db, "pages/A.md", original, None).unwrap();
        let history = e.history.clone();
        e.splice(7, 0, " LOCAL").unwrap();
        assert!(e.flush().unwrap());
        drop(e);
        let mut e = FileEditor::open_legacy(
            &root,
            &db,
            "pages/A.md",
            0,
            "Heading LOCAL\n- first\n",
            None,
        )
        .unwrap();
        e.history = history;
        e.history_boundary();
        e.splice(5, 0, " BULLET").unwrap();
        assert!(e.flush().unwrap());
        e.undo(false).unwrap();
        assert!(!e.is_pre_block());
        e.undo(false).unwrap();
        assert!(e.is_pre_block());
        assert_eq!(e.id().unwrap(), "pre-block:10:pages/A.md");
        assert_eq!(e.text().unwrap(), "Heading\n");
        e.undo(true).unwrap();
        assert!(e.is_pre_block());
        e.undo(true).unwrap();
        assert!(!e.is_pre_block());
        assert!(e.flush().unwrap());
        assert_eq!(e.front.text().unwrap(), "Heading LOCAL\n- first BULLET\n");
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn pre_block_editor_generated_preambles_round_trip_and_edit_only_heading() {
        let seed = uuid::Uuid::new_v4().as_u128() as u64;
        eprintln!("pre-block generator seed: {seed}");
        let mut random = seed;
        for case in 0..96 {
            random ^= random << 13;
            random ^= random >> 7;
            random ^= random << 17;
            let eol = if random & 1 == 0 { "\n" } else { "\r\n" };
            let mut original = if random & 2 == 0 {
                "\u{feff}".to_owned()
            } else {
                String::new()
            };
            if random & 4 != 0 {
                original.push_str(&format!("title:: Page {case}{eol}alias:: Keep{eol}{eol}"));
            }
            original.push_str(&format!("### Heading β🙂 {case}{eol}"));
            if random & 8 != 0 {
                original.push_str(&format!("-*meta: malformed*{eol}"));
            }
            if random & 16 != 0 {
                original.push_str(&format!(
                    "```md{eol}title:: literal{eol}- fenced{eol}```{eol}"
                ));
            }
            if random & 32 != 0 {
                original.push_str(&format!("tags:: keep{eol}"));
            }
            original.push_str(&format!("- first{eol}\t- child{eol}- last"));
            if random & 64 != 0 {
                original.push_str(eol);
            }
            let (root, db) = setup(&original);
            let mut e =
                FileEditor::open_pre_block(&root, &db, "pages/A.md", &original, None).unwrap();
            let ids = e.front.pre_block_bullet_identities().unwrap();
            assert!(e.flush().unwrap());
            assert_eq!(
                fs::read(root.join("pages/A.md")).unwrap(),
                original.as_bytes(),
                "seed {seed}, case {case}"
            );
            // Locate the heading in the raw editor view, including the optional
            // preceding page properties. The expected bytes still come from the
            // independently constructed source fixture.
            let shown = e.text().unwrap();
            let at = shown[..shown.find("Heading").unwrap()]
                .encode_utf16()
                .count();
            e.splice(at, 7, "Changed").unwrap();
            let expected = original.replacen("Heading", "Changed", 1);
            assert!(e.flush().unwrap());
            assert_eq!(
                fs::read(root.join("pages/A.md")).unwrap(),
                expected.as_bytes(),
                "seed {seed}, case {case}"
            );
            assert_eq!(e.front.pre_block_bullet_identities().unwrap(), ids);
            assert_eq!(
                SourcePage::parse_pre_block(expected.as_bytes().to_vec())
                    .unwrap()
                    .covered_bytes(),
                expected.as_bytes()
            );
            drop(e);
            fs::remove_dir_all(root).unwrap();
        }
    }
    #[test]
    fn pre_block_editor_empty_history_from_bullet_keeps_insertion_slot_and_spaces() {
        let original = "Heading\n- first\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open_pre_block(&root, &db, "pages/A.md", original, None).unwrap();
        let history = e.history.clone();
        e.splice(0, 8, "").unwrap();
        e.history_boundary();
        e.splice(0, 0, "New").unwrap();
        assert!(e.flush().unwrap());
        drop(e);
        let mut e =
            FileEditor::open_legacy(&root, &db, "pages/A.md", 0, "New\n- first\n", None).unwrap();
        e.history = history;
        e.history_boundary();
        e.undo(false).unwrap();
        assert!(e.is_pre_block());
        assert_eq!(e.text().unwrap(), "");
        e.splice(0, 0, " ").unwrap();
        assert_eq!(e.text().unwrap(), " \n");
        e.splice(1, 0, "Next").unwrap();
        assert_eq!(e.text().unwrap(), " Next\n");
        assert!(e.flush().unwrap());
        assert_eq!(e.front.text().unwrap(), " Next\n- first\n");
        drop(e);
        // Properties and whitespace are editable raw content as well.
        fs::write(root.join("pages/A.md"), "title:: X\n \n- first\n").unwrap();
        let e =
            FileEditor::open_pre_block(&root, &db, "pages/A.md", "title:: X\n \n- first\n", None)
                .unwrap();
        assert_eq!(e.text().unwrap(), "title:: X\n \n");
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn collapsed_metadata_preserves_bytes_ids_undo_and_peer_edits() {
        let original = "\u{feff}- α🙂 root\r\n  id:: 2fb62b62-13c8-45f1-88bf-2f12d581c27e\r\n  other:: keep\r\n  ```text\r\n  collapsed:: false\r\n  ```\r\n\t- child\r\n- peer\r\n";
        let (root, db) = setup(original);
        let mut editor = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
        let ids = editor.front.block_identities().unwrap();
        let folded = original.replace("\t- child", "  collapsed:: true\r\n\t- child");
        editor.set_collapsed(true).unwrap();
        assert!(editor.flush().unwrap());
        assert_eq!(
            fs::read(root.join("pages/A.md")).unwrap(),
            folded.as_bytes()
        );
        assert_eq!(editor.front.block_identities().unwrap(), ids);
        editor.undo(false).unwrap();
        assert!(editor.flush().unwrap());
        assert_eq!(
            fs::read(root.join("pages/A.md")).unwrap(),
            original.as_bytes()
        );
        editor.undo(true).unwrap();
        assert!(editor.flush().unwrap());
        assert_eq!(editor.front.text().unwrap(), folded);
        let mut peer = FileEditor::open(&root, &db, "pages/A.md", 2, &folded, None).unwrap();
        peer.splice(0, 0, "REMOTE ").unwrap();
        editor.set_collapsed(false).unwrap();
        assert!(peer.flush().unwrap());
        assert!(editor.flush().unwrap());
        peer.poll().unwrap();
        assert!(peer.flush().unwrap());
        // Expanding removes the collapsed line; the peer's edit survives beside it.
        let expected = original.replace("- peer", "- REMOTE peer");
        assert_eq!(
            fs::read(root.join("pages/A.md")).unwrap(),
            expected.as_bytes()
        );
        assert_eq!(editor.front.block_identities().unwrap(), ids);
        drop(peer);
        drop(editor);
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn collapsed_value_edits_preserve_spacing_and_refuse_unfinished_fences() {
        for (original, expected) in [
            (
                "- Parent\n  CoLlApSeD::  false  \n  - child\n",
                "- Parent\n  CoLlApSeD::  true  \n  - child\n",
            ),
            ("- Parent", "- Parent\n  collapsed:: true"),
        ] {
            let (root, db) = setup(original);
            let mut editor = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
            editor.set_collapsed(true).unwrap();
            assert!(editor.flush().unwrap());
            assert_eq!(
                fs::read_to_string(root.join("pages/A.md")).unwrap(),
                expected
            );
            drop(editor);
            fs::remove_dir_all(root).unwrap();
        }
        let original = "- ```\n  collapsed:: false\n";
        let (root, db) = setup(original);
        let mut editor = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
        assert!(editor.set_collapsed(true).is_err());
        assert!(editor.flush().unwrap());
        assert_eq!(editor.front.text().unwrap(), original);
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            original
        );
        drop(editor);
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn acknowledged_source_never_rolls_back_after_a_flush() {
        let original = "- original\n";
        let (root, db) = setup(original);
        let mut editor = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
        editor.flush().unwrap();
        let old = Projection {
            warning: String::new(),
            heads: Vec::new(),
            state: editor.acknowledged.clone(),
            saved: true,
            error: String::new(),
            version: editor.revision,
        };
        editor.splice(0, 0, "NEW ").unwrap();
        editor.flush().unwrap();
        let (tx, rx) = mpsc::channel();
        editor.rx = rx;
        tx.send(Reply {
            document: None,
            projection: old,
            status: "Saved".into(),
        })
        .unwrap();
        let update = editor.poll_selection(0, 0).unwrap();
        assert!(!update.source_changed);
        assert_eq!(
            FileDoc::load(&editor.acknowledged, &editor.front.graph, "pages/A.md")
                .unwrap()
                .text()
                .unwrap(),
            "- NEW original\n"
        );
        drop(editor);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn collapsed_source_failure_keeps_a_recoverable_draft() {
        let original = "- Parent\n  - Child\n";
        let (root, db) = setup(original);
        let mut editor = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
        assert!(editor.flush().unwrap());
        fs::remove_file(root.join("pages/A.md")).unwrap();
        editor.set_collapsed(true).unwrap();
        assert!(!editor.flush().unwrap());
        assert!(!root.join("pages/A.md").exists());
        assert!(
            crate::files::recover(&root, &db, "pages/A.md")
                .unwrap()
                .contains("collapsed:: true")
        );
        drop(editor);
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn acknowledged_source_excludes_a_durable_but_unprojected_draft() {
        let original = "- original\n";
        let (root, db) = setup(original);
        let mut editor = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
        editor.flush().unwrap();
        fs::remove_file(root.join("pages/A.md")).unwrap();
        editor.splice(0, 0, "DRAFT ").unwrap();
        editor.flush().unwrap();
        assert_eq!(
            FileDoc::load(&editor.acknowledged, &editor.front.graph, "pages/A.md")
                .unwrap()
                .text()
                .unwrap(),
            original
        );
        assert_eq!(editor.acknowledged_page().unwrap().0, original);
        assert_eq!(
            crate::files::recover(&root, &db, "pages/A.md").unwrap(),
            "- DRAFT original\n"
        );
        assert!(editor.add_block().is_err());
        assert_eq!(editor.text().unwrap(), "DRAFT original");
        assert!(crate::files::recovery_summary(&root, &db).unwrap()[0].pending);
        assert!(!root.join("pages/A.md").exists());
        drop(editor);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn established_replica_reopens_and_saves_with_no_relay() {
        let original = "- original\n";
        let (root, db) = setup(original);
        let mut store = FileStore::open(&root, &db, None).unwrap();
        store.sync("pages/A.md", None).unwrap();
        fs::create_dir_all(root.join("keys")).unwrap();
        fs::write(
            root.join("keys").join(format!("{}.key", store.graph)),
            "a".repeat(64),
        )
        .unwrap();
        drop(store);
        let listener = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
        let address = listener.local_addr().unwrap();
        drop(listener);
        let mut editor =
            FileEditor::open(&root, &db, "pages/A.md", 0, original, Some(address)).unwrap();
        editor.splice(0, 0, "OFFLINE ").unwrap();
        editor.flush().unwrap();
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            "- OFFLINE original\n"
        );
        drop(editor);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn fresh_unicode_splices_preserve_the_surrounding_source() {
        let seed = uuid::Uuid::new_v4().as_u128() as u64;
        let mut random = seed;
        let alphabet = ['a', 'Z', '猫', '🙂', 'é', '\u{301}', ' ', 'λ'];
        for case in 0..32 {
            let mut next = || {
                random ^= random << 13;
                random ^= random >> 7;
                random ^= random << 17;
                random as usize
            };
            let mut body: String = (0..(4 + next() % 12))
                .map(|_| alphabet[next() % alphabet.len()])
                .collect();
            let eol = if next() % 2 == 0 { "\r\n" } else { "\n" };
            let prefix = format!("\u{feff}title:: Unchanged{eol}- ");
            let suffix = format!("{eol}  custom:: Keep{eol}\t- Child{eol}- End{eol}");
            let original = format!("{prefix}{body}{suffix}");
            let (root, db) = setup(&original);
            let mut editor =
                FileEditor::open(&root, &db, "pages/A.md", 0, &original, None).unwrap();
            for step in 0..8 {
                let count = body.chars().count();
                let at = next() % (count + 1);
                let removed = next() % (count - at + 1);
                let inserted: String = (0..(1 + next() % 4))
                    .map(|_| alphabet[next() % alphabet.len()])
                    .collect();
                let byte = body
                    .char_indices()
                    .nth(at)
                    .map(|(i, _)| i)
                    .unwrap_or(body.len());
                let end = body
                    .char_indices()
                    .nth(at + removed)
                    .map(|(i, _)| i)
                    .unwrap_or(body.len());
                let units = body[..byte].encode_utf16().count();
                let delete = body[byte..end].encode_utf16().count();
                editor.splice(units, delete, &inserted).unwrap();
                body.replace_range(byte..end, &inserted);
                assert_eq!(
                    editor.text().unwrap(),
                    format!("{body}\ncustom:: Keep"),
                    "seed {seed} case {case} step {step}"
                );
            }
            editor.flush().unwrap();
            assert_eq!(
                fs::read_to_string(root.join("pages/A.md")).unwrap(),
                format!("{prefix}{body}{suffix}"),
                "seed {seed} case {case}"
            );
            drop(editor);
            fs::remove_dir_all(root).unwrap();
        }
    }
    #[test]
    fn concurrent_editors_and_external_changes_keep_all_text() {
        let (root, db) = setup("- north south\n");
        let mut a = FileEditor::open(&root, &db, "pages/A.md", 0, "- north south\n", None).unwrap();
        let mut b = FileEditor::open(&root, &db, "pages/A.md", 0, "- north south\n", None).unwrap();
        a.splice(0, 0, "LEFT ").unwrap();
        b.splice(11, 0, " RIGHT").unwrap();
        a.flush().unwrap();
        b.flush().unwrap();
        let source = fs::read_to_string(root.join("pages/A.md")).unwrap();
        assert_eq!(source, "- LEFT north south RIGHT\n");
        fs::write(root.join("pages/A.md"), source.replace("north", "NORTH")).unwrap();
        let deadline = Instant::now() + Duration::from_secs(3);
        while Instant::now() < deadline {
            a.poll().unwrap();
            b.poll().unwrap();
            if a.text().unwrap() == "LEFT NORTH south RIGHT"
                && b.text().unwrap() == "LEFT NORTH south RIGHT"
            {
                break;
            }
            thread::sleep(Duration::from_millis(30));
        }
        assert_eq!(a.text().unwrap(), "LEFT NORTH south RIGHT");
        assert_eq!(a.text().unwrap(), b.text().unwrap());
        drop(a);
        drop(b);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn unicode_and_multiline_edits_preserve_source_prefix_metadata_and_children() {
        let original = "\u{feff}title:: Keep\r\nunknown:: untouched\r\n- A🙂猫\r\n  custom:: keep\r\n\t- Child\r\n- End";
        let (root, db) = setup(original);
        let mut editor = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
        assert_eq!(editor.text().unwrap(), "A🙂猫\ncustom:: keep");
        assert!(editor.splice(2, 0, "bad").is_err());
        editor.splice(3, 1, "名").unwrap();
        editor.splice(4, 0, "\nMore").unwrap();
        editor.flush().unwrap();
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            "\u{feff}title:: Keep\r\nunknown:: untouched\r\n- A🙂名\r\n  More\r\n  custom:: keep\r\n\t- Child\r\n- End"
        );
        drop(editor);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn an_invalid_draft_can_be_reopened_and_corrected() {
        let (root, db) = setup("- original\n");
        let mut editor =
            FileEditor::open(&root, &db, "pages/A.md", 0, "- original\n", None).unwrap();
        editor.splice(8, 0, "\nid:: invalid").unwrap();
        editor.flush().unwrap();
        drop(editor);
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            "- original\n"
        );
        let mut editor =
            FileEditor::open(&root, &db, "pages/A.md", 0, "- original\n", None).unwrap();
        assert_eq!(editor.text().unwrap(), "original\nid:: invalid");
        editor.splice(8, 13, "").unwrap();
        editor.flush().unwrap();
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            "- original\n"
        );
        drop(editor);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn flush_failure_keeps_the_live_edit_until_durable_retry() {
        let (root, db) = setup("- original\n");
        let mut editor =
            FileEditor::open(&root, &db, "pages/A.md", 0, "- original\n", None).unwrap();
        let control = rusqlite::Connection::open(&db).unwrap();
        control.execute_batch("CREATE TRIGGER reject_edit BEFORE UPDATE ON file_pages BEGIN SELECT RAISE(ABORT,'injected disk failure'); END;").unwrap();
        editor.splice(0, 0, "kept ").unwrap();
        assert!(editor.flush().is_err());
        assert_eq!(editor.text().unwrap(), "kept original");
        control.execute_batch("DROP TRIGGER reject_edit").unwrap();
        editor.flush().unwrap();
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            "- kept original\n"
        );
        drop(editor);
        drop(control);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn adding_a_sibling_preserves_parent_metadata_and_its_children() {
        let original = "- Parent\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n\t- Child\n- Next\n";
        let (root, db) = setup(original);
        let mut editor = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
        editor.add_block().unwrap();
        assert_eq!(editor.text().unwrap(), "");
        editor.splice(0, 0, "New sibling").unwrap();
        editor.flush().unwrap();
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            "- Parent\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n\t- Child\n- New sibling\n- Next\n"
        );
        drop(editor);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn enter_at_end_of_parent_with_children_inserts_first_child() {
        for (original, expected) in [
            (
                "- Top\n- ## For #[[The Wise]]:\n\t- Sister\n\t\t- Grandchild\n\t- Adherent\n- After\n",
                "- Top\n- ## For #[[The Wise]]:\n\t- \n\t- Sister\n\t\t- Grandchild\n\t- Adherent\n- After\n",
            ),
            (
                "- Top\r\n- Parent\r\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\r\n  - Child\r\n- After\r\n",
                "- Top\r\n- Parent\r\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\r\n  - \r\n  - Child\r\n- After\r\n",
            ),
        ] {
            let (root, db) = setup(original);
            let mut editor = FileEditor::open(&root, &db, "pages/A.md", 1, original, None).unwrap();
            let parent_id = editor.id().unwrap();
            let end = editor
                .text()
                .unwrap()
                .lines()
                .next()
                .unwrap()
                .encode_utf16()
                .count();
            editor.split_block(end, end).unwrap();
            assert!(editor.flush().unwrap());
            assert_eq!(
                fs::read_to_string(root.join("pages/A.md")).unwrap(),
                expected
            );
            assert_eq!(editor.text().unwrap(), "");
            assert_ne!(editor.id().unwrap(), parent_id);
            editor.undo(false).unwrap();
            assert!(editor.flush().unwrap());
            assert_eq!(
                fs::read_to_string(root.join("pages/A.md")).unwrap(),
                original
            );
            editor.undo(true).unwrap();
            assert!(editor.flush().unwrap());
            assert_eq!(
                fs::read_to_string(root.join("pages/A.md")).unwrap(),
                expected
            );
            if expected.contains("Sister") {
                let foreign = expected.replace("\t- Sister", "\t- FOREIGN Sister");
                fs::write(root.join("pages/A.md"), &foreign).unwrap();
                assert!(
                    editor
                        .undo(false)
                        .unwrap_err()
                        .to_string()
                        .contains("Another edit")
                );
                assert_eq!(
                    fs::read_to_string(root.join("pages/A.md")).unwrap(),
                    foreign
                );
            }
            drop(editor);
            fs::remove_dir_all(root).unwrap();
        }
    }
    #[test]
    fn enter_at_end_of_folded_parent_inserts_sibling_after_subtree() {
        // Hand-derived: the new row follows every descendant, at the parent's
        // indentation. File metadata does not override the caller's fold state.
        for (original, ordinal, expected) in [
            (
                "- Parent\n  collapsed:: true\n\t- Child\n\t\t- Grand\n- After\n",
                0,
                "- Parent\n  collapsed:: true\n\t- Child\n\t\t- Grand\n- \n- After\n",
            ),
            (
                "- Parent\r\n  collapsed:: true\r\n\t- Child\r\n\t\t- Grand\r\n- After\r\n",
                0,
                "- Parent\r\n  collapsed:: true\r\n\t- Child\r\n\t\t- Grand\r\n- \r\n- After\r\n",
            ),
            (
                "- Parent\n  collapsed:: true\n  - Child\n    - Grand\n- After\n",
                0,
                "- Parent\n  collapsed:: true\n  - Child\n    - Grand\n- \n- After\n",
            ),
            (
                "- Parent\n\t- Child\n\t\t- Grand\n- After\n",
                0,
                "- Parent\n\t- Child\n\t\t- Grand\n- \n- After\n",
            ),
            (
                "- Top\n  - Parent\n    collapsed:: true\n    - Child\n      - Grand\n  - After\n",
                1,
                "- Top\n  - Parent\n    collapsed:: true\n    - Child\n      - Grand\n  - \n  - After\n",
            ),
            (
                "- Parent\n  collapsed:: true\n\t- Child\n\t\t- Grand",
                0,
                "- Parent\n  collapsed:: true\n\t- Child\n\t\t- Grand\n- \n",
            ),
        ] {
            let (root, db) = setup(original);
            let mut editor =
                FileEditor::open(&root, &db, "pages/A.md", ordinal, original, None).unwrap();
            let parent_id = editor.id().unwrap();
            editor.split_block_with_options(6, 6, false, true).unwrap();
            assert!(editor.flush().unwrap());
            assert_eq!(
                fs::read(root.join("pages/A.md")).unwrap(),
                expected.as_bytes()
            );
            assert_eq!(editor.text().unwrap(), "");
            assert_ne!(editor.id().unwrap(), parent_id);
            assert_eq!(editor.view().unwrap().ordinal, ordinal + 3);
            assert_eq!(editor.undo(false).unwrap(), Some(6));
            assert!(editor.flush().unwrap());
            assert_eq!(
                fs::read(root.join("pages/A.md")).unwrap(),
                original.as_bytes()
            );
            assert_eq!(editor.id().unwrap(), parent_id);
            assert_eq!(editor.undo(true).unwrap(), Some(0));
            assert!(editor.flush().unwrap());
            assert_eq!(
                fs::read(root.join("pages/A.md")).unwrap(),
                expected.as_bytes()
            );
            assert_eq!(editor.text().unwrap(), "");

            // Undo must refuse to restructure independently edited descendants,
            // including the last grandchild rather than just the first child.
            let foreign = expected.replace("Grand", "FOREIGN Grand");
            fs::write(root.join("pages/A.md"), &foreign).unwrap();
            assert!(
                editor
                    .undo(false)
                    .unwrap_err()
                    .to_string()
                    .contains("Another edit")
            );
            assert_eq!(
                fs::read(root.join("pages/A.md")).unwrap(),
                foreign.as_bytes()
            );
            drop(editor);
            fs::remove_dir_all(root).unwrap();
        }
    }
    #[test]
    fn expanded_parent_split_undo_keeps_mixed_indent_collapsed_property() {
        for (original, parent, expected) in [
            (
                "- Parent\n  collapsed:: true\n\t- Child\n\t\t- Grand\n- After\n",
                "Parent",
                "- Parent\n  collapsed:: true\n\t- \n\t- Child\n\t\t- Grand\n- After\n",
            ),
            (
                "- Directive for Claude agents:\n  collapsed:: true\n\t- You may call Sol ...\n",
                "Directive for Claude agents:",
                "- Directive for Claude agents:\n  collapsed:: true\n\t- \n\t- You may call Sol ...\n",
            ),
        ] {
            let (root, db) = setup(original);
            let mut editor = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
            let end = parent.encode_utf16().count();
            let parent_id = editor.id().unwrap();
            let parent_view = parent;
            assert_eq!(editor.text().unwrap(), parent_view);
            assert_eq!(content_end(&editor.view().unwrap().text), end);
            editor
                .split_block_with_options(end, end, false, false)
                .unwrap();
            assert!(editor.flush().unwrap());
            assert_eq!(
                fs::read(root.join("pages/A.md")).unwrap(),
                expected.as_bytes()
            );
            assert_eq!(editor.text().unwrap(), "");
            assert_ne!(editor.id().unwrap(), parent_id);
            assert_eq!(editor.view().unwrap().ordinal, 1);
            assert_eq!(editor.undo(false).unwrap(), Some(end));
            assert!(editor.flush().unwrap());
            assert_eq!(
                fs::read(root.join("pages/A.md")).unwrap(),
                original.as_bytes()
            );
            assert_eq!(editor.id().unwrap(), parent_id);
            assert_eq!(editor.text().unwrap(), parent_view);
            assert_eq!(content_end(&editor.view().unwrap().text), end);
            editor.undo(true).unwrap();
            assert!(editor.flush().unwrap());
            assert_eq!(
                fs::read(root.join("pages/A.md")).unwrap(),
                expected.as_bytes()
            );
            drop(editor);
            fs::remove_dir_all(root).unwrap();
        }
    }
    #[test]
    fn mid_text_split_keeps_children_and_identity_with_the_tail() {
        let original = "- AB\n\t- c1\n\t- c2\n- Z\n";
        let expected = "- A\n- B\n\t- c1\n\t- c2\n- Z\n";
        let (root, db) = setup(original);
        let mut editor = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
        let original_id = editor.id().unwrap();

        editor.split_block(1, 1).unwrap();
        assert!(editor.flush().unwrap());
        assert_eq!(
            fs::read(root.join("pages/A.md")).unwrap(),
            expected.as_bytes()
        );
        assert_eq!(editor.text().unwrap(), "B");
        assert_eq!(editor.view().unwrap().ordinal, 1);
        assert_eq!(editor.id().unwrap(), original_id);

        assert_eq!(editor.undo(false).unwrap(), Some(1));
        assert!(editor.flush().unwrap());
        assert_eq!(
            fs::read(root.join("pages/A.md")).unwrap(),
            original.as_bytes()
        );
        assert_eq!(editor.id().unwrap(), original_id);

        assert_eq!(editor.undo(true).unwrap(), Some(0));
        assert!(editor.flush().unwrap());
        assert_eq!(
            fs::read(root.join("pages/A.md")).unwrap(),
            expected.as_bytes()
        );
        assert_eq!(editor.text().unwrap(), "B");
        assert_eq!(editor.view().unwrap().ordinal, 1);
        assert_eq!(editor.id().unwrap(), original_id);

        drop(editor);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn parent_split_examples_match_the_hand_worked_bytes() {
        let id = "65f1a2b3-0000-4000-8000-000000000001";
        for (original, ordinal, caret, selected, folded, expected, text, landed, keeps_id) in [
            (
                format!("- AB\n  collapsed:: true\n  id:: {id}\n\t- c1\n"),
                0,
                1,
                1,
                false,
                format!("- A\n- B\n  collapsed:: true\n  id:: {id}\n\t- c1\n"),
                "B",
                1,
                true,
            ),
            (
                "- p\r\n\t- one\r\n\t  twoAB\r\n\t  three\r\n\t\t- c\r\n".into(),
                1,
                7,
                7,
                false,
                "- p\r\n\t- one\r\n\t  two\r\n\t- AB\r\n\t  three\r\n\t\t- c\r\n".into(),
                "AB\nthree",
                2,
                true,
            ),
            (
                "- one\n  two\n\t- c\n".into(),
                0,
                3,
                3,
                false,
                "- one\n- two\n\t- c\n".into(),
                "two",
                1,
                true,
            ),
            (
                "- A  xx  B\n\t- c\n".into(),
                0,
                3,
                5,
                false,
                "- A\n- B\n\t- c\n".into(),
                "B",
                1,
                true,
            ),
            (
                "- AB\n\t- c1\n\t- c2\n- Z\n".into(),
                0,
                1,
                1,
                true,
                "- A\n- B\n\t- c1\n\t- c2\n- Z\n".into(),
                "B",
                1,
                true,
            ),
            (
                format!("- AB\n  id:: {id}\n- Z\n"),
                0,
                1,
                1,
                false,
                format!("- A\n  id:: {id}\n- B\n- Z\n"),
                "B",
                1,
                false,
            ),
        ] {
            let (root, db) = setup(&original);
            let mut editor =
                FileEditor::open(&root, &db, "pages/A.md", ordinal, &original, None).unwrap();
            let original_id = editor.id().unwrap();
            editor
                .split_block_with_options(caret, selected, false, folded)
                .unwrap();
            assert!(editor.flush().unwrap());
            assert_eq!(
                fs::read(root.join("pages/A.md")).unwrap(),
                expected.as_bytes(),
                "{original:?}"
            );
            assert_eq!(editor.text().unwrap(), text, "{original:?}");
            assert_eq!(editor.view().unwrap().ordinal, landed, "{original:?}");
            assert_eq!(
                editor.id().unwrap() == original_id,
                keeps_id,
                "{original:?}"
            );
            drop(editor);
            fs::remove_dir_all(root).unwrap();
        }
    }
    #[test]
    fn folded_split_preserves_other_enter_behaviors() {
        for (original, ordinal, caret, selected, outdent, expected) in [
            (
                "- Parent\n- After\n",
                0,
                6,
                6,
                false,
                "- Parent\n- \n- After\n",
            ),
            (
                "- Parent\n\t- Child\n- After\n",
                0,
                3,
                3,
                false,
                "- Par\n- ent\n\t- Child\n- After\n",
            ),
            (
                "- Parent\n\t- Child\n- After\n",
                0,
                3,
                6,
                false,
                "- Par\n\t- Child\n- \n- After\n",
            ),
            (
                "- Parent\n\t- Child\n- After\n",
                0,
                0,
                0,
                false,
                "- \n- Parent\n\t- Child\n- After\n",
            ),
            ("- Top\n\t- \n", 1, 0, 0, true, "- Top\n- \n"),
            ("- Top\n\t- \n", 1, 0, 0, false, "- Top\n\t- \n\t- \n"),
            ("- \n\t- Child\n", 0, 0, 0, false, "- \n\t- Child\n- \n"),
        ] {
            let (root, db) = setup(original);
            let mut editor =
                FileEditor::open(&root, &db, "pages/A.md", ordinal, original, None).unwrap();
            editor
                .split_block_with_options(caret, selected, outdent, true)
                .unwrap();
            assert!(editor.flush().unwrap());
            assert_eq!(
                fs::read(root.join("pages/A.md")).unwrap(),
                expected.as_bytes()
            );
            editor.undo(false).unwrap();
            assert!(editor.flush().unwrap());
            assert_eq!(
                fs::read(root.join("pages/A.md")).unwrap(),
                original.as_bytes()
            );
            drop(editor);
            fs::remove_dir_all(root).unwrap();
        }
    }
    #[test]
    fn split_and_undo_redo_keep_properties_children_crlf_and_selection() {
        let original = "\u{feff}title:: Test\r\n- alphaβ🦊omega\r\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\r\n  custom:: preserve\r\n\t- Child\r\n- Next\r\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
        let before_id = e.id().unwrap();
        e.split_block(5, 8).unwrap(); // select beta+fox (three UTF16 units)
        e.flush().unwrap();
        let expected = "\u{feff}title:: Test\r\n- alpha\r\n- omega\r\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\r\n  custom:: preserve\r\n\t- Child\r\n- Next\r\n";
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            expected
        );
        let new_id = e.id().unwrap();
        assert_eq!(new_id, before_id);
        assert_eq!(e.text().unwrap(), "omega\ncustom:: preserve");
        assert_eq!(e.undo(false).unwrap(), Some(5));
        assert_eq!(e.id().unwrap(), before_id);
        e.flush().unwrap();
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            original
        );
        assert_eq!(e.undo(true).unwrap(), Some(0));
        e.flush().unwrap();
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            expected
        );
        assert_eq!(e.text().unwrap(), "omega\ncustom:: preserve");
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn indentation_moves_subtree_whitespace_and_undo_keeps_text_identities() {
        let original = "\u{feff}title:: Test\r\n- Above\r\n\t- Earlier child\r\n- β🦊Target\r\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\r\n  custom:: keep\r\n  continuation\r\n\t- Child\r\n\t\t- Grandchild\r\n- After\r\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 2, original, None).unwrap();
        let before_id = e.id().unwrap();
        let text = e.text().unwrap();
        // Pin actual original CRDT identities for body characters, not just text.
        let start = original[..original.find("β🦊Target").unwrap()]
            .chars()
            .count();
        let body_ids = file_history::identities(&e.front, start, start + 8).unwrap();
        assert!(e.indent_block(false, 3, Outdent::Logical).unwrap());
        e.flush().unwrap();
        let expected = "\u{feff}title:: Test\r\n- Above\r\n\t- Earlier child\r\n\t- β🦊Target\r\n\t  id:: 6987e31a-b962-425a-ad5d-35200975c732\r\n\t  custom:: keep\r\n\t  continuation\r\n\t\t- Child\r\n\t\t\t- Grandchild\r\n- After\r\n";
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            expected
        );
        assert_eq!(e.text().unwrap(), text);
        assert_eq!(e.id().unwrap(), before_id);
        let after_start = expected[..expected.find("β🦊Target").unwrap()]
            .chars()
            .count();
        assert_eq!(
            file_history::identities(&e.front, after_start, after_start + 8).unwrap(),
            body_ids
        );
        assert_eq!(e.undo(false).unwrap(), Some(3));
        e.flush().unwrap();
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            original
        );
        assert_eq!(e.undo(true).unwrap(), Some(3));
        e.flush().unwrap();
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            expected
        );
        assert!(e.indent_block(true, 3, Outdent::Logical).unwrap());
        e.flush().unwrap();
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            original
        );
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn indentation_handles_uuidless_blocks_eligibility_and_prior_typing_undo() {
        let original = "- Above\n- Target\n\t- Child\n- After\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 1, original, None).unwrap();
        e.splice(0, 0, "X").unwrap();
        assert!(e.indent_block(false, 1, Outdent::Logical).unwrap());
        assert_eq!(e.text().unwrap(), "XTarget");
        assert_eq!(e.undo(false).unwrap(), Some(1));
        assert_eq!(e.undo(false).unwrap(), Some(0));
        assert_eq!(e.text().unwrap(), "Target");
        e.flush().unwrap();
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            original
        );
        drop(e);
        let mut first = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
        assert!(!first.indent_block(false, 0, Outdent::Logical).unwrap());
        assert!(!first.indent_block(true, 0, Outdent::Logical).unwrap());
        drop(first);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn outdent_refuses_to_reparent_later_siblings_and_undo_refuses_foreign_text() {
        let original = "- Parent\n\t- First\n\t- Last\n- After\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 1, original, None).unwrap();
        assert_eq!(
            e.indent_block(true, 0, Outdent::Logical)
                .unwrap_err()
                .to_string(),
            "Outdent the later siblings first; this would otherwise make them children of this block"
        );
        assert_eq!(e.front.text().unwrap(), original);
        drop(e);
        let mut last = FileEditor::open(&root, &db, "pages/A.md", 2, original, None).unwrap();
        assert!(last.indent_block(true, 0, Outdent::Logical).unwrap());
        last.flush().unwrap();
        let expected = "- Parent\n\t- First\n- Last\n- After\n";
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            expected
        );
        fs::write(
            root.join("pages/A.md"),
            expected.replace("Last", "Last foreign"),
        )
        .unwrap();
        assert!(
            last.undo(false)
                .unwrap_err()
                .to_string()
                .contains("Another edit")
        );
        assert!(last.front.text().unwrap().contains("Last foreign"));
        drop(last);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn adopt_outdent_preserves_sibling_subtrees_metadata_and_bytes_through_undo() {
        for (original, expected) in [
            (
                "- Parent\n\t- Before\n\t- Target β🦊\n\t\t- Own child\n\t- Later\n\t\t- Later child\n\t\t\t- Grandchild\n\t- Last\n\t\t- Last child\n- After\n",
                "- Parent\n\t- Before\n- Target β🦊\n\t- Own child\n\t- Later\n\t\t- Later child\n\t\t\t- Grandchild\n\t- Last\n\t\t- Last child\n- After\n",
            ),
            (
                "- Parent\n  - Before\n  - Target β🦊\n    id:: 6987e31a-b962-425a-ad5d-35200975c732\n    collapsed:: true\n    target continuation\n  - Later\n    collapsed:: true\n    id:: 30b696ff-80f5-447d-ac9a-42924fe13079\n    later continuation\n    - Child\n- After\n",
                "- Parent\n  - Before\n- Target β🦊\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n  collapsed:: true\n  target continuation\n  - Later\n    collapsed:: true\n    id:: 30b696ff-80f5-447d-ac9a-42924fe13079\n    later continuation\n    - Child\n- After\n",
            ),
            (
                "\u{feff}title:: Keep\r\n- Parent\r\n\t- Before\r\n\t- Target β🦊\r\n\t  continuation\r\n\t\t- Own child\r\n\t- Later\r\n\t  collapsed:: true\r\n\t  continuation\r\n\t\t- Child\r\n- After",
                "\u{feff}title:: Keep\r\n- Parent\r\n\t- Before\r\n- Target β🦊\r\n  continuation\r\n\t- Own child\r\n\t- Later\r\n\t  collapsed:: true\r\n\t  continuation\r\n\t\t- Child\r\n- After",
            ),
        ] {
            let (root, db) = setup(original);
            let mut e = FileEditor::open(&root, &db, "pages/A.md", 2, original, None).unwrap();
            let start = original[..original.find("Target β🦊").unwrap()]
                .chars()
                .count();
            let body_ids = file_history::identities(&e.front, start, start + 9).unwrap();
            assert!(e.indent_block(true, 3, Outdent::AdoptSiblings).unwrap());
            let start = expected[..expected.find("Target β🦊").unwrap()]
                .chars()
                .count();
            assert_eq!(
                file_history::identities(&e.front, start, start + 9).unwrap(),
                body_ids
            );
            e.flush().unwrap();
            assert_eq!(
                fs::read(root.join("pages/A.md")).unwrap(),
                expected.as_bytes()
            );
            assert_eq!(e.undo(false).unwrap(), Some(3));
            e.flush().unwrap();
            assert_eq!(
                fs::read(root.join("pages/A.md")).unwrap(),
                original.as_bytes()
            );
            assert_eq!(e.undo(false).unwrap(), None);
            assert_eq!(e.undo(true).unwrap(), Some(3));
            e.flush().unwrap();
            assert_eq!(
                fs::read(root.join("pages/A.md")).unwrap(),
                expected.as_bytes()
            );
            drop(e);
            fs::remove_dir_all(root).unwrap();
        }
    }
    #[test]
    fn adopt_outdent_run_attaches_later_siblings_to_the_final_selected_block() {
        let original = "- Parent\n\t- First\n\t\t- First child\n\t- Second\n\t\t- Second child\n\t- Later\n\t\t- Later child\n- After\n";
        let expected = "- Parent\n- First\n\t- First child\n- Second\n\t- Second child\n\t- Later\n\t\t- Later child\n- After\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 1, original, None).unwrap();
        assert!(
            e.indent_run(true, 0, Some(3), Outdent::AdoptSiblings)
                .unwrap()
        );
        e.flush().unwrap();
        assert_eq!(
            fs::read(root.join("pages/A.md")).unwrap(),
            expected.as_bytes()
        );
        assert_eq!(e.undo(false).unwrap(), Some(0));
        e.flush().unwrap();
        assert_eq!(
            fs::read(root.join("pages/A.md")).unwrap(),
            original.as_bytes()
        );
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn adopt_outdent_of_last_block_and_tab_match_logical_bytes() {
        assert_eq!(Outdent::default(), Outdent::Logical);
        for (original, outdent, expected) in [
            (
                "\u{feff}- Parent\r\n\t- Before\r\n\t- Last\r\n\t  collapsed:: true\r\n\t  continuation\r\n\t\t- Child\r\n- After\r\n",
                true,
                "\u{feff}- Parent\r\n\t- Before\r\n- Last\r\n  collapsed:: true\r\n  continuation\r\n\t- Child\r\n- After\r\n",
            ),
            (
                "- Parent\n\t- Before\n\t- Target\n\t\t- Child\n\t- Later\n- After\n",
                false,
                "- Parent\n\t- Before\n\t\t- Target\n\t\t\t- Child\n\t- Later\n- After\n",
            ),
        ] {
            for mode in [Outdent::Logical, Outdent::AdoptSiblings] {
                let (root, db) = setup(original);
                let mut e = FileEditor::open(&root, &db, "pages/A.md", 2, original, None).unwrap();
                assert!(e.indent_block(outdent, 0, mode).unwrap());
                e.flush().unwrap();
                assert_eq!(
                    fs::read(root.join("pages/A.md")).unwrap(),
                    expected.as_bytes()
                );
                drop(e);
                fs::remove_dir_all(root).unwrap();
            }
        }
    }
    #[test]
    fn adopt_outdent_keeps_irregular_indentation_refusals_atomic() {
        for (original, message) in [
            (
                "- Parent\n    - Target\n    - Later\n- After\n",
                "Irregular indentation; normalize it before outdenting",
            ),
            (
                "- Parent\n\t- Target\n  continuation\n\t- Later\n- After\n",
                "A continuation line is outside the block indentation; source kept",
            ),
        ] {
            let (root, db) = setup(original);
            let mut e = FileEditor::open(&root, &db, "pages/A.md", 1, original, None).unwrap();
            assert_eq!(
                e.indent_block(true, 0, Outdent::AdoptSiblings)
                    .unwrap_err()
                    .to_string(),
                message
            );
            assert_eq!(e.front.text().unwrap(), original);
            assert_eq!(
                fs::read(root.join("pages/A.md")).unwrap(),
                original.as_bytes()
            );
            drop(e);
            fs::remove_dir_all(root).unwrap();
        }
    }
    #[test]
    fn generated_indentation_roundtrips_tabs_spaces_unicode_and_fenced_continuations() {
        let seed = uuid::Uuid::new_v4().as_u128() as u64;
        eprintln!("indentation generator seed={seed}");
        let mut random = seed;
        for case in 0..32 {
            random ^= random << 13;
            random ^= random >> 7;
            random ^= random << 17;
            let unit = if random & 1 == 0 { "\t" } else { "  " };
            let eol = if random & 2 == 0 { "\n" } else { "\r\n" };
            let bom = if random & 4 == 0 { "" } else { "\u{feff}" };
            let label = format!("Target β🦊 {case} {}", random % 1009);
            let child = random & 8 != 0;
            let code = random & 16 != 0;
            // Independent fixtures spell the intended outline; no serializer or
            // implementation output is used to derive the expected source.
            let original = format!(
                "{bom}- Parent{eol}{unit}- Above{eol}{unit}- {label}{eol}{unit}  custom:: keep{eol}{}{unit}  tail{eol}{}- After{eol}",
                if code {
                    format!("{unit}  ```rust{eol}{unit}  println!(\"🙂\");{eol}{unit}  ```{eol}")
                } else {
                    String::new()
                },
                if child {
                    format!("{unit}{unit}- Child{eol}")
                } else {
                    String::new()
                }
            );
            let expected = format!(
                "{bom}- Parent{eol}{unit}- Above{eol}{unit}{unit}- {label}{eol}{unit}{unit}  custom:: keep{eol}{}{unit}{unit}  tail{eol}{}- After{eol}",
                if code {
                    format!(
                        "{unit}{unit}  ```rust{eol}{unit}{unit}  println!(\"🙂\");{eol}{unit}{unit}  ```{eol}"
                    )
                } else {
                    String::new()
                },
                if child {
                    format!("{unit}{unit}{unit}- Child{eol}")
                } else {
                    String::new()
                }
            );
            let (root, db) = setup(&original);
            let mut e = FileEditor::open(&root, &db, "pages/A.md", 2, &original, None).unwrap();
            let text = e.text().unwrap();
            assert!(
                e.indent_block(false, 0, Outdent::Logical).unwrap(),
                "seed={seed} case={case}"
            );
            e.flush().unwrap();
            assert_eq!(
                fs::read_to_string(root.join("pages/A.md")).unwrap(),
                expected,
                "seed={seed} case={case}"
            );
            assert_eq!(e.text().unwrap(), text);
            assert!(e.indent_block(true, 0, Outdent::Logical).unwrap());
            e.flush().unwrap();
            assert_eq!(
                fs::read_to_string(root.join("pages/A.md")).unwrap(),
                original,
                "seed={seed} case={case}"
            );
            drop(e);
            fs::remove_dir_all(root).unwrap();
        }
    }
    #[test]
    fn enter_at_the_start_inserts_an_empty_sibling_above_and_keeps_the_subtree() {
        // Expected files worked out by hand from Logseq's behaviour: the new
        // empty block sits above; text, id, children and the anchor stay put.
        for (original, ordinal, expected) in [
            (
                "- north south\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n\t- Child\n- Next\n",
                0,
                "- \n- north south\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n\t- Child\n- Next\n",
            ),
            (
                "\u{feff}- Parent\r\n\t- α🙂 child\r\n\t  k:: v\r\n\t\t- grand\r\n- Next\r\n",
                1,
                "\u{feff}- Parent\r\n\t- \r\n\t- α🙂 child\r\n\t  k:: v\r\n\t\t- grand\r\n- Next\r\n",
            ),
        ] {
            let (root, db) = setup(original);
            let mut e =
                FileEditor::open(&root, &db, "pages/A.md", ordinal, original, None).unwrap();
            let id = e.id().unwrap();
            let text = e.text().unwrap();
            e.split_block(0, 0).unwrap();
            assert!(e.flush().unwrap());
            assert_eq!(
                fs::read_to_string(root.join("pages/A.md")).unwrap(),
                expected
            );
            assert_eq!(
                e.text().unwrap(),
                text,
                "the editor stays on the moved block"
            );
            assert_eq!(e.id().unwrap(), id);
            e.undo(false).unwrap();
            assert!(e.flush().unwrap());
            assert_eq!(
                fs::read_to_string(root.join("pages/A.md")).unwrap(),
                original
            );
            assert_eq!(e.text().unwrap(), text);
            e.undo(true).unwrap();
            assert!(e.flush().unwrap());
            assert_eq!(
                fs::read_to_string(root.join("pages/A.md")).unwrap(),
                expected
            );
            drop(e);
            fs::remove_dir_all(root).unwrap();
        }
        // An empty block keeps the old behaviour: the new sibling goes below.
        let original = "- \n\t- Child\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
        e.split_block(0, 0).unwrap();
        assert!(e.flush().unwrap());
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            "- \n\t- Child\n- \n"
        );
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn split_drops_the_blank_lead_of_the_new_block() {
        // Hand-derived: Enter at the end of "line one" in a block whose text is
        // "line one\n" (a trailing continuation line) gives an empty sibling,
        // not one whose text is "\n". Enter before "  b" gives "b".
        for (original, caret, expected, text) in [
            (
                "- line one\n  \n- Next\n",
                8,
                "- line one\n- \n- Next\n",
                "",
            ),
            ("\t- a\n\t  b\n", 1, "\t- a\n\t- b\n", "b"),
            ("- a   b\n", 1, "- a\n- b\n", "b"),
            // The block being left is cleaned too (asked 2026-10-20): a caret
            // after the blanks, or after a trailing Shift+Enter line.
            ("- a   b\n", 4, "- a\n- b\n", "b"),
            (
                "- line one\n  \n- Next\n",
                9,
                "- line one\n- \n- Next\n",
                "",
            ),
            ("- a \t\n  \n  b\n  c:: d\n", 3, "- a\n  c:: d\n- b\n", "b"),
        ] {
            let (root, db) = setup(original);
            let mut e = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
            e.split_block(caret, caret).unwrap();
            assert!(e.flush().unwrap());
            assert_eq!(
                fs::read_to_string(root.join("pages/A.md")).unwrap(),
                expected,
                "{original:?}"
            );
            assert_eq!(e.text().unwrap(), text);
            e.undo(false).unwrap();
            assert!(e.flush().unwrap());
            assert_eq!(
                fs::read_to_string(root.join("pages/A.md")).unwrap(),
                original
            );
            drop(e);
            fs::remove_dir_all(root).unwrap();
        }
    }
    #[test]
    fn structural_undo_refuses_to_rearrange_foreign_contributions() {
        let original = "- north south\n- Next\n";
        let (root, db) = setup(original);
        let mut a = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
        a.split_block(6, 6).unwrap();
        a.flush().unwrap();
        let split = fs::read_to_string(root.join("pages/A.md")).unwrap();
        let mut b = FileEditor::open(&root, &db, "pages/A.md", 1, &split, None).unwrap();
        b.splice(0, 0, "FOREIGN ").unwrap();
        b.flush().unwrap();
        let expected = "- north\n- FOREIGN south\n- Next\n";
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            expected
        );
        assert!(
            a.undo(false)
                .unwrap_err()
                .to_string()
                .contains("Another edit")
        );
        assert_eq!(a.front.text().unwrap(), expected);
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            expected
        );
        drop(a);
        drop(b);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn history_survives_block_editor_recreation_but_excludes_other_editors() {
        let original = "- One\n- Two\n";
        let (root, db) = setup(original);
        let mut a = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
        let history = a.history.clone();
        a.splice(0, 0, "OUR ").unwrap();
        a.flush().unwrap();
        drop(a);
        let one = fs::read_to_string(root.join("pages/A.md")).unwrap();
        let mut b = FileEditor::open(&root, &db, "pages/A.md", 1, &one, None).unwrap();
        b.splice(0, 0, "THEIR ").unwrap();
        b.flush().unwrap();
        drop(b);
        let two = fs::read_to_string(root.join("pages/A.md")).unwrap();
        let mut a = FileEditor::open(&root, &db, "pages/A.md", 1, &two, None).unwrap();
        a.history = history;
        a.history_boundary();
        a.undo(false).unwrap();
        a.flush().unwrap();
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            "- One\n- THEIR Two\n"
        );
        assert_eq!(a.text().unwrap(), "One");
        a.undo(true).unwrap();
        a.flush().unwrap();
        assert_eq!(a.text().unwrap(), "OUR One");
        drop(a);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn undo_of_a_deleted_block_fails_without_mutating_the_source_or_history() {
        let original = "- Parent\n  - Child\n- Next\n";
        let (root, db) = setup(original);
        let mut a = FileEditor::open(&root, &db, "pages/A.md", 1, original, None).unwrap();
        let history = a.history.clone();
        a.splice(0, 0, "OUR ").unwrap();
        a.flush().unwrap();
        fs::write(root.join("pages/A.md"), "- Parent\n- Next\n").unwrap();
        assert!(
            a.undo(false)
                .unwrap_err()
                .to_string()
                .contains("target block")
        );
        assert_eq!(a.front.text().unwrap(), "- Parent\n- Next\n");
        assert!(Rc::ptr_eq(&a.history, &history));
        drop(a);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn empty_leaf_removal_selects_neighbor_and_undo_restores_exact_source() {
        for backwards in [true, false] {
            let original = "\u{feff}title:: Empty test\r\n- Above🦊\r\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\r\n- \r\n- Below\r\n";
            let (root, db) = setup(original);
            let mut e = FileEditor::open(&root, &db, "pages/A.md", 1, original, None).unwrap();
            let ids = e.front.block_identities().unwrap();
            let target = &ids[if backwards { 0 } else { 2 }];
            assert_eq!(
                e.remove_empty(backwards, target).unwrap(),
                Some(if backwards { 7 } else { 0 })
            );
            assert!(
                e.text()
                    .unwrap()
                    .starts_with(if backwards { "Above🦊" } else { "Below" })
            );
            e.flush().unwrap();
            let expected = original.replace("- \r\n", "");
            assert_eq!(
                fs::read_to_string(root.join("pages/A.md")).unwrap(),
                expected
            );
            assert_eq!(e.undo(false).unwrap(), Some(0));
            e.flush().unwrap();
            assert_eq!(e.text().unwrap(), "");
            assert_eq!(
                fs::read_to_string(root.join("pages/A.md")).unwrap(),
                original
            );
            e.undo(true).unwrap();
            e.flush().unwrap();
            assert_eq!(
                fs::read_to_string(root.join("pages/A.md")).unwrap(),
                expected
            );
            drop(e);
            fs::remove_dir_all(root).unwrap();
        }
    }
    #[test]
    fn last_delete_sole_block_and_blocks_with_properties_or_children_are_kept() {
        for original in [
            "- \n",
            "- Above\n- ",
            "- \n  custom:: keep\n- Below\n",
            "- \n  - Child\n- Below\n",
        ] {
            let (root, db) = setup(original);
            let ordinal = usize::from(original.starts_with("- Above"));
            let mut e =
                FileEditor::open(&root, &db, "pages/A.md", ordinal, original, None).unwrap();
            assert_eq!(e.remove_empty(false, "").unwrap(), None);
            assert_eq!(
                fs::read_to_string(root.join("pages/A.md")).unwrap(),
                original
            );
            if ordinal == 1 {
                let target = e.front.block_identities().unwrap()[0].clone();
                assert_eq!(e.remove_empty(true, &target).unwrap(), Some(5));
                e.flush().unwrap();
                assert_eq!(
                    fs::read_to_string(root.join("pages/A.md")).unwrap(),
                    "- Above\n"
                );
                e.undo(false).unwrap();
                e.flush().unwrap();
                assert_eq!(
                    fs::read_to_string(root.join("pages/A.md")).unwrap(),
                    original
                );
            } else if original.contains("Child") {
                // Since 2026-10-21 an empty parent is removed and its children
                // take its place (two-space indentation here); the caret moves
                // forwards into the target, Below.
                let target = e.front.block_identities().unwrap()[2].clone();
                assert_eq!(e.remove_empty(false, &target).unwrap(), Some(0));
                e.flush().unwrap();
                assert_eq!(
                    fs::read_to_string(root.join("pages/A.md")).unwrap(),
                    "- Child\n- Below\n"
                );
                assert_eq!(e.text().unwrap(), "Below");
            } else if original.contains("custom") {
                let target = e.front.block_identities().unwrap()[1].clone();
                assert_eq!(e.remove_empty(false, &target).unwrap(), None);
                assert_eq!(
                    fs::read_to_string(root.join("pages/A.md")).unwrap(),
                    original
                );
            }
            drop(e);
            fs::remove_dir_all(root).unwrap();
        }
    }
    #[test]
    fn typing_at_end_of_a_file_without_a_final_newline_is_undoable() {
        let original = "- end";
        let (root, db) = setup(original);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
        e.splice(3, 0, "🙂").unwrap();
        e.flush().unwrap();
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            "- end🙂"
        );
        assert_eq!(e.undo(false).unwrap(), Some(3));
        e.flush().unwrap();
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            original
        );
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn text_arriving_before_empty_removal_is_preserved() {
        let original = "- Above\n- \n- Below\n";
        let (root, db) = setup(original);
        let mut e = FileEditor::open(&root, &db, "pages/A.md", 1, original, None).unwrap();
        let target = e.front.block_identities().unwrap()[0].clone();
        let updated = "- Above\n- THEIR TEXT\n- Below\n";
        fs::write(root.join("pages/A.md"), updated).unwrap();
        assert_eq!(e.remove_empty(true, &target).unwrap(), None);
        assert_eq!(e.text().unwrap(), "THEIR TEXT");
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            updated
        );
        drop(e);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn foreign_children_block_structural_undo_but_unrelated_siblings_do_not_block_redo() {
        let original = "- north south\n- Next\n";
        let (root, db) = setup(original);
        let mut a = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
        a.split_block(6, 6).unwrap();
        a.flush().unwrap();
        fs::write(
            root.join("pages/A.md"),
            "- north\n- south\n  - FOREIGN CHILD\n- Next\n",
        )
        .unwrap();
        assert!(
            a.undo(false)
                .unwrap_err()
                .to_string()
                .contains("Another edit")
        );
        assert!(a.front.text().unwrap().contains("FOREIGN CHILD"));
        drop(a);
        fs::remove_dir_all(root).unwrap();

        let (root, db) = setup(original);
        let mut a = FileEditor::open(&root, &db, "pages/A.md", 0, original, None).unwrap();
        a.split_block(6, 6).unwrap();
        a.undo(false).unwrap();
        a.flush().unwrap();
        fs::write(root.join("pages/A.md"), "- north south\n- THEIR Next\n").unwrap();
        a.undo(true).unwrap();
        a.flush().unwrap();
        assert_eq!(
            fs::read_to_string(root.join("pages/A.md")).unwrap(),
            "- north\n- south\n- THEIR Next\n"
        );
        drop(a);
        fs::remove_dir_all(root).unwrap();
    }
}
