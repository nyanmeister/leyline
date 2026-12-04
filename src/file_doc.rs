//! A source page is a causal text document. Markdown stays byte-for-byte intact
//! outside actual edits; it is never serialized from the reading projection.
use crate::{Result, invalid};
use automerge::{
    ActorId, AutoCommit, Cursor, CursorPosition, LoadOptions, ObjId, ObjType, ROOT, ReadDoc,
    TextEncoding, transaction::Transactable,
};

pub const MAX_PAGE: usize = 64 * 1024 * 1024;

pub struct FileDoc {
    pub doc: AutoCommit,
    pub graph: String,
    pub page: String,
}

impl FileDoc {
    pub fn new(graph: &str, page: &str, text: &str) -> Result<Self> {
        let mut doc = AutoCommit::new_with_encoding(TextEncoding::UnicodeCodePoint);
        doc.set_actor(ActorId::random());
        // Historical wire-format tag, shared with existing causal documents.
        doc.put(ROOT, "format", "wireleaf-file-v1")?;
        doc.put(ROOT, "graph", graph)?;
        doc.put(ROOT, "page", page)?;
        let object = doc.put_object(ROOT, "text", ObjType::Text)?;
        doc.splice_text(object, 0, 0, text)?;
        doc.commit();
        Ok(Self {
            doc,
            graph: graph.into(),
            page: page.into(),
        })
    }
    pub fn load(bytes: &[u8], graph: &str, page: &str) -> Result<Self> {
        let mut doc = AutoCommit::load_with_options(
            bytes,
            LoadOptions::new().text_encoding(TextEncoding::UnicodeCodePoint),
        )?;
        doc.set_actor(ActorId::random());
        let result = Self {
            doc,
            graph: graph.into(),
            page: page.into(),
        };
        result.check_identity()?;
        if result.text()?.len() > MAX_PAGE {
            return Err(invalid("Page exceeds 64 MiB"));
        }
        Ok(result)
    }
    fn check_identity(&self) -> Result<()> {
        for (key, expected) in [
            ("format", "wireleaf-file-v1"),
            ("graph", self.graph.as_str()),
            ("page", self.page.as_str()),
        ] {
            if self
                .doc
                .get(ROOT, key)?
                .and_then(|(v, _)| v.as_str().map(str::to_owned))
                .as_deref()
                != Some(expected)
            {
                return Err(invalid("File sync graph, page or format does not match"));
            }
        }
        Ok(())
    }
    pub fn object(&self) -> Result<ObjId> {
        self.doc
            .get(ROOT, "text")?
            .map(|(_, id)| id)
            .ok_or_else(|| invalid("Missing source text"))
    }
    pub fn text(&self) -> Result<String> {
        Ok(self.doc.text(self.object()?)?)
    }
    /// Optional causal intent, understood by relay/retry stores as well as the
    /// opening editor. Missing means ordinary first-block repair (old documents).
    /// Text remains in the existing CRDT object; this is not a second text value.
    pub(crate) fn preserves_pre_block(&self) -> Result<bool> {
        Ok(self
            .doc
            .get(ROOT, "raw-pre-block")?
            .is_some_and(|(value, _)| value.as_bool() == Some(true)))
    }
    pub(crate) fn mark_pre_block_edit(&mut self) -> Result<()> {
        if !self.preserves_pre_block()? {
            self.doc.put(ROOT, "raw-pre-block", true)?;
            self.doc.commit();
        }
        Ok(())
    }
    pub fn cursor(&self, at: usize) -> Result<Cursor> {
        let object = self.object()?;
        let end = self.doc.length(&object);
        if at > end {
            return Err(invalid("Cursor is outside the source text"));
        }
        let position = if at == end {
            CursorPosition::End
        } else {
            CursorPosition::Index(at)
        };
        Ok(self.doc.get_cursor(object, position, None)?)
    }
    /// The text as of `heads` (a prefix of this document's history).
    fn text_at(&self, heads: &[automerge::ChangeHash]) -> Result<String> {
        Ok(self.doc.text_at(self.object()?, heads)?)
    }
    pub(crate) fn page_at(
        &self,
        heads: Option<&[automerge::ChangeHash]>,
    ) -> Result<(String, Vec<String>)> {
        let text = match heads {
            Some(heads) => self.text_at(heads)?,
            None => self.text()?,
        };
        let ids = self.identities_of(&text, heads)?;
        Ok((text, ids))
    }
    pub fn block_identities(&self) -> Result<Vec<String>> {
        self.identities_of(&self.text()?, None)
    }
    /// Page-scoped editor identity, disjoint from UUIDs and `source:` block IDs.
    /// Length-prefixing the full path is injective; no hash collisions are possible.
    pub fn pre_block_id(&self) -> String {
        format!("pre-block:{}:{}", self.page.len(), self.page)
    }
    fn identities_of(
        &self,
        source: &str,
        heads: Option<&[automerge::ChangeHash]>,
    ) -> Result<Vec<String>> {
        let parsed = crate::markdown::SourcePage::parse(source.as_bytes().to_vec())?;
        self.identities_of_page(source, heads, parsed)
    }
    pub(crate) fn pre_block_bullet_identities(&self) -> Result<Vec<String>> {
        let source = self.text()?;
        let parsed = crate::markdown::SourcePage::parse_pre_block(source.as_bytes().to_vec())?;
        self.identities_of_page(&source, None, parsed)
    }
    fn identities_of_page(
        &self,
        source: &str,
        heads: Option<&[automerge::ChangeHash]>,
        parsed: crate::markdown::SourcePage,
    ) -> Result<Vec<String>> {
        let object = self.object()?;
        // Read the few repair aliases once, rather than doing a root-map lookup
        // and allocating a key for every ordinary block on a large page.
        let range = "first-bullet-origin:".to_owned().."first-bullet-origin;".to_owned();
        let entries = match heads {
            Some(heads) => self.doc.map_range_at(ROOT, range, heads),
            None => self.doc.map_range(ROOT, range),
        };
        let origins: std::collections::BTreeMap<_, _> = entries
            .filter_map(|item| {
                Some((
                    item.key.strip_prefix("first-bullet-origin:")?.to_owned(),
                    item.value.into_value().as_str()?.to_owned(),
                ))
            })
            .collect();
        // Historical get_cursor seeks from the beginning for every position.
        // Walk saved elements once instead; their IDs are the same cursor IDs.
        let mut historical = heads.map(|heads| self.doc.list_range_at(&object, .., heads));
        let mut next_element = 0;
        // Blocks arrive in source order: count characters incrementally instead
        // of from the start of the page for every block.
        let (mut chars, mut byte) = (0usize, 0usize);
        parsed
            .blocks
            .iter()
            .map(|b| {
                chars += source[byte..b.start].chars().count();
                byte = b.start;
                if let Some(id) = &b.explicit_id {
                    return Ok(id.clone());
                }
                let at = chars;
                let identity = if let Some(elements) = &mut historical {
                    let element = elements
                        .nth(at - next_element)
                        .ok_or_else(|| invalid("Saved block is outside its causal text"))?;
                    next_element = at + 1;
                    element.id().to_string()
                } else {
                    self.doc.get_cursor(&object, at, None)?.to_string()
                };
                let origin = origins
                    .get(&identity)
                    .map_or(identity.as_str(), String::as_str);
                Ok(format!(
                    "source:{}:{}:{}",
                    self.page.len(),
                    self.page,
                    origin
                ))
            })
            .collect()
    }
    fn cursor_origin(
        &self,
        cursor: &str,
        heads: Option<&[automerge::ChangeHash]>,
    ) -> Result<String> {
        let key = format!("first-bullet-origin:{cursor}");
        let origin = match heads {
            Some(heads) => self.doc.get_at(ROOT, &key, heads)?,
            None => self.doc.get(ROOT, &key)?,
        };
        Ok(origin
            .and_then(|(value, _)| value.as_str().map(str::to_owned))
            .unwrap_or_else(|| cursor.to_owned()))
    }
    pub(crate) fn source_identity(
        &self,
        cursor: &str,
        heads: Option<&[automerge::ChangeHash]>,
    ) -> Result<String> {
        Ok(format!(
            "source:{}:{}:{}",
            self.page.len(),
            self.page,
            self.cursor_origin(cursor, heads)?
        ))
    }

    /// Follow the materialized prefix without changing the block's identity.
    /// A second editor may have repaired the source after this cursor opened.
    pub(crate) fn repaired_cursor(&self, anchor: &Cursor) -> Result<Option<Cursor>> {
        let origin = self.cursor_origin(&anchor.to_string(), None)?;
        let range = "first-bullet-origin:".to_owned().."first-bullet-origin;".to_owned();
        for item in self.doc.map_range(ROOT, range) {
            if item.value.into_value().as_str() != Some(origin.as_str()) {
                continue;
            }
            let Some(id) = item.key.strip_prefix("first-bullet-origin:") else {
                continue;
            };
            let cursor = Cursor::try_from(id)?;
            let object = self.object()?;
            let pos = self.doc.get_cursor_position(&object, &cursor, None)?;
            if self.doc.get_cursor(&object, pos, None)? == cursor {
                return Ok(Some(cursor));
            }
        }
        Ok(None)
    }

    /// Materialize a missing first bullet as causal edits, keeping the original
    /// first character's identity for block 0 and every existing bullet below it.
    /// Only pending edits call this; reads never project a repair.
    pub(crate) fn repair_first_block(&mut self) -> Result<bool> {
        let source = self.text()?;
        let parsed = crate::markdown::SourcePage::parse_draft(source.as_bytes().to_vec())?;
        let Some(first) = parsed.blocks.first().filter(|b| b.bare) else {
            return Ok(false);
        };
        let at = source[..first.start].chars().count();
        let cursor = self.cursor(at)?;
        // Repair this causal gap with the SAME change on independent replicas.
        // Include both neighbours' creators: a subsequently inserted property
        // header must precede the prefix, even if it shares the old insertion gap.
        let identity = cursor.to_string();
        let origin = self.cursor_origin(&identity, None)?;
        let left = if at == 0 {
            None
        } else {
            Some(self.cursor(at - 1)?.to_string())
        };
        let changes = self.doc.get_changes(&[]);
        let mut heads = Vec::new();
        for neighbour in std::iter::once(&identity).chain(left.iter()) {
            let (counter, actor) = neighbour
                .split_once('@')
                .ok_or_else(|| invalid("Missing first-block cursor"))?;
            let counter: u64 = counter.parse()?;
            let change = changes
                .iter()
                .find(|change| {
                    change.actor_id().to_hex_string() == actor
                        && change.start_op().get() <= counter
                        && counter <= change.max_op()
                })
                .ok_or_else(|| invalid("Missing first-block causal origin"))?;
            if !heads.contains(&change.hash()) {
                heads.push(change.hash());
            }
        }
        let object = self.object()?;
        let build = |mut repair: AutoCommit, actor: String| -> Result<AutoCommit> {
            repair.set_actor(ActorId::from(actor.as_bytes()));
            let pos = repair.get_cursor_position(&object, &cursor, None)?;
            repair.splice_text(&object, pos, 0, "- ")?;
            let prefix = repair.get_cursor(&object, pos, None)?.to_string();
            repair.put(
                ROOT,
                format!("first-bullet-origin:{prefix}"),
                origin.as_str(),
            )?;
            repair.commit();
            Ok(repair)
        };
        let actor = format!(
            "leyline-first-bullet:{}:{identity}",
            left.as_deref().unwrap_or("start")
        );
        let mut repair = build(self.doc.fork_at(&heads)?, actor.clone())?;
        let hash = repair
            .get_last_local_change()
            .ok_or_else(|| invalid("Missing first-block repair"))?
            .hash();
        if self.doc.get_change_by_hash(&hash).is_some() {
            // An outside writer deleted a previously repaired prefix. Replaying
            // that tombstoned insertion cannot restore it: start a new generation.
            let mut heads = self.doc.get_heads();
            heads.sort();
            let generation = heads
                .iter()
                .map(ToString::to_string)
                .collect::<Vec<_>>()
                .join(":");
            repair = build(self.doc.fork(), format!("{actor}:again:{generation}"))?;
        }
        self.doc.merge(&mut repair)?;
        // Relocating interleaved metadata is a source-level structural edit,
        // like existing header renames. Keep the heading and bullet characters.
        let moved: Vec<_> = parsed
            .page_property_spans
            .iter()
            .filter(|span| span.start >= first.start)
            .collect();
        if !moved.is_empty() {
            let mut header = String::new();
            for span in &moved {
                header.push_str(&source[(*span).clone()]);
                if !header.ends_with('\n') {
                    header.push_str(if source.contains("\r\n") {
                        "\r\n"
                    } else {
                        "\n"
                    });
                }
            }
            for span in moved.iter().rev() {
                let start = source[..span.start].chars().count() + 2;
                let count = source[(*span).clone()].chars().count();
                self.doc
                    .splice_text(&object, start, count.try_into()?, "")?;
            }
            self.doc.splice_text(&object, at, 0, &header)?;
        }
        self.doc.commit();
        debug_assert_eq!(self.text()?.as_bytes(), parsed.repaired_bytes());
        Ok(true)
    }
    pub fn save(&mut self) -> Vec<u8> {
        self.doc.save()
    }
    pub fn fork(&mut self) -> Self {
        let mut doc = self.doc.fork();
        doc.set_actor(ActorId::random());
        Self {
            doc,
            graph: self.graph.clone(),
            page: self.page.clone(),
        }
    }
    pub fn merge(&mut self, bytes: &[u8]) -> Result<bool> {
        let mut other = Self::load(bytes, &self.graph, &self.page)?;
        self.merge_doc(&mut other)
    }
    pub(crate) fn merge_doc(&mut self, other: &mut Self) -> Result<bool> {
        other.check_identity()?;
        if other.doc.length(other.object()?).saturating_mul(4) > MAX_PAGE
            && other.text()?.len() > MAX_PAGE
        {
            return Err(invalid("Page exceeds 64 MiB"));
        }
        if self.graph != other.graph || self.page != other.page {
            return Err(invalid("File sync graph or page does not match"));
        }
        if self.object()? != other.object()? {
            return Err(invalid(
                "Page replicas have different causal origins; both drafts are retained. Join a matching source copy before editing on a new machine.",
            ));
        }
        let before = self.doc.get_heads();
        // An editor's fork usually already contains this entire history. Use
        // its indexed document directly when both sides have no queued changes.
        if self.doc.get_missing_deps(&[]).is_empty()
            && other.doc.get_missing_deps(&before).is_empty()
        {
            if before == other.doc.get_heads() {
                return Ok(false);
            }
            let actor = self.doc.get_actor().clone();
            self.doc = other.doc.fork().with_actor(actor);
            return Ok(true);
        }
        self.doc.merge(&mut other.doc)?;
        Ok(before != self.doc.get_heads())
    }
    /// External file changes must be applied to the *last projected causal
    /// baseline*, then merged with pending Leyline edits by the caller.
    pub fn reconcile(&mut self, text: &str) -> Result<()> {
        self.reconcile_external(text).map(|_| ())
    }
    /// Whether importing these bytes removed source characters. Pure line-ending
    /// normalization is not a destructive edit. The existing bounded diff supplies
    /// this information without a second diff or character-identity inventory.
    pub(crate) fn reconcile_external(&mut self, text: &str) -> Result<bool> {
        if text.len() > MAX_PAGE {
            return Err(invalid("Page exceeds 64 MiB"));
        }
        let previous = self.text()?;
        let object = self.object()?;
        let mut removed = false;
        if previous.lines().eq(text.lines()) && previous.ends_with('\n') == text.ends_with('\n') {
            // update_text diffs graphemes: LF -> CRLF deletes the old
            // terminator. Concurrent typing before it can then land after
            // the replacement newline, absorbing the following bullet.
            // Keep the first element of each terminator in place; change its
            // one-character value and insert/remove the second character.
            let mut offset = 0;
            for (old, new) in previous
                .split_inclusive('\n')
                .zip(text.split_inclusive('\n'))
            {
                let was_crlf = old.ends_with("\r\n");
                let is_crlf = new.ends_with("\r\n");
                if was_crlf != is_crlf {
                    let at = offset + old.chars().count() - if was_crlf { 2 } else { 1 };
                    self.doc
                        .put(&object, at, if is_crlf { "\r" } else { "\n" })?;
                    self.doc.splice_text(
                        &object,
                        at + 1,
                        if is_crlf { 0 } else { 1 },
                        if is_crlf { "\n" } else { "" },
                    )?;
                }
                offset += new.chars().count();
            }
        } else {
            removed = self.reconcile_bounded(&object, &previous, text)?;
        }
        self.doc.commit();
        Ok(removed)
    }

    /// Keep equal lines as causal anchors, then diff only the intervening text.
    /// A page gets at most 1M scalar comparisons, with at most 256K cells (1 MiB)
    /// in any one LCS table. Larger regions become a single causal splice. This
    /// bounds the *search*, not the linear cost of reading/writing the page or
    /// loading its history. Never replace the text object or discard tombstones.
    ///
    /// Bulk replacement loses character correspondence inside rewritten regions;
    /// unchanged ordered lines and common edges retain their element identities.
    /// Explicit id:: values remain Markdown identities even across a reorder.
    fn reconcile_bounded(&mut self, object: &ObjId, old: &str, new: &str) -> Result<bool> {
        use std::collections::{BTreeMap, VecDeque};
        let mut budget = 1_048_576usize;
        let (prefix, old, new) = changed_text(old, new);
        if old.chars().count().saturating_mul(new.chars().count()) <= 262_144
            || old.is_empty()
            || new.is_empty()
        {
            return self.reconcile_region(object, prefix, old, new, &mut budget);
        }
        fn lines(text: &str) -> Vec<(usize, &str)> {
            let mut offset = 0;
            text.split_inclusive('\n')
                .map(move |line| {
                    let start = offset;
                    offset += line.len();
                    (start, line)
                })
                .collect::<Vec<_>>()
        }
        let before = lines(old);
        let after = lines(new);
        // Pair occurrences rather than taking a Cartesian product of repeated
        // lines. The increasing subsequence selects noncrossing matches in
        // O(lines log lines); moving text cannot retain sequence element IDs.
        let mut occurrences: BTreeMap<&str, VecDeque<usize>> = BTreeMap::new();
        for (i, (_, line)) in before.iter().enumerate() {
            occurrences.entry(line).or_default().push_back(i);
        }
        let mut candidates = Vec::new();
        for (j, (_, line)) in after.iter().enumerate() {
            if let Some(i) = occurrences.get_mut(line).and_then(VecDeque::pop_front) {
                candidates.push((i, j));
            }
        }
        let mut tails: Vec<usize> = Vec::new();
        let mut previous = vec![None; candidates.len()];
        for (k, &(i, _)) in candidates.iter().enumerate() {
            let at = tails.partition_point(|&t| candidates[t].0 < i);
            previous[k] = at.checked_sub(1).map(|p| tails[p]);
            if at == tails.len() {
                tails.push(k);
            } else {
                tails[at] = k;
            }
        }
        let mut anchors = Vec::new();
        let mut last = tails.last().copied();
        while let Some(k) = last {
            anchors.push(candidates[k]);
            last = previous[k];
        }
        anchors.reverse();
        anchors.push((before.len(), after.len()));
        let (mut old_byte, mut new_byte, mut at) = (0, 0, prefix);
        let mut removed = false;
        for (i, j) in anchors {
            let old_end = before.get(i).map_or(old.len(), |v| v.0);
            let new_end = after.get(j).map_or(new.len(), |v| v.0);
            let replacement = &new[new_byte..new_end];
            removed |= self.reconcile_region(
                object,
                at,
                &old[old_byte..old_end],
                replacement,
                &mut budget,
            )?;
            at += replacement.chars().count();
            if let (Some((_, old_line)), Some((_, new_line))) = (before.get(i), after.get(j)) {
                at += new_line.chars().count();
                old_byte = old_end + old_line.len();
                new_byte = new_end + new_line.len();
            }
        }
        Ok(removed)
    }

    fn reconcile_region(
        &mut self,
        object: &ObjId,
        at: usize,
        old: &str,
        new: &str,
        budget: &mut usize,
    ) -> Result<bool> {
        let (prefix, old, new) = changed_text(old, new);
        let mut at = at + prefix;
        let n = old.chars().count();
        let m = new.chars().count();
        let cells = (n + 1).saturating_mul(m + 1);
        if n == 0 || m == 0 || cells > 262_144 || cells > *budget {
            if n != 0 || m != 0 {
                self.doc.splice_text(object, at, n.try_into()?, new)?;
            }
            return Ok(n != 0);
        }
        *budget -= cells;
        let old: Vec<char> = old.chars().collect();
        let new: Vec<char> = new.chars().collect();
        let width = m + 1;
        let mut lcs = vec![0u32; cells];
        for i in (0..n).rev() {
            for j in (0..m).rev() {
                lcs[i * width + j] = if old[i] == new[j] {
                    1 + lcs[(i + 1) * width + j + 1]
                } else {
                    lcs[(i + 1) * width + j].max(lcs[i * width + j + 1])
                };
            }
        }
        let mut removed = false;
        let (mut i, mut j) = (0, 0);
        while i < n || j < m {
            if i < n && j < m && old[i] == new[j] {
                i += 1;
                j += 1;
                at += 1;
                continue;
            }
            let (start_i, start_j) = (i, j);
            while (i < n || j < m) && !(i < n && j < m && old[i] == new[j]) {
                if i < n && (j == m || lcs[(i + 1) * width + j] >= lcs[i * width + j + 1]) {
                    i += 1;
                } else {
                    j += 1;
                }
            }
            removed |= i != start_i;
            let inserted: String = new[start_j..j].iter().collect();
            self.doc
                .splice_text(object, at, (i - start_i).try_into()?, &inserted)?;
            at += j - start_j;
        }
        Ok(removed)
    }
    pub fn splice(&mut self, at: usize, delete: usize, text: &str) -> Result<()> {
        self.splice_bounded(at, delete, text, MAX_PAGE)
    }
    fn splice_bounded(&mut self, at: usize, delete: usize, text: &str, limit: usize) -> Result<()> {
        self.splice_with_intent(at, delete, text, limit, false)
    }
    pub(crate) fn splice_pre_block(&mut self, at: usize, delete: usize, text: &str) -> Result<()> {
        self.splice_with_intent(at, delete, text, MAX_PAGE, true)
    }
    fn splice_with_intent(
        &mut self,
        at: usize,
        delete: usize,
        text: &str,
        limit: usize,
        raw_pre_block: bool,
    ) -> Result<()> {
        let object = self.object()?;
        let length = self.doc.length(&object);
        if at > length || delete > length - at {
            return Err(invalid("Edit is outside source text"));
        }
        // Unicode scalars occupy at most four UTF-8 bytes. Below this bound
        // no page read is necessary; near the limit, check exact byte lengths.
        if (length - delete)
            .saturating_mul(4)
            .saturating_add(text.len())
            > limit
        {
            let old = self.text()?;
            let removed: usize = old.chars().skip(at).take(delete).map(char::len_utf8).sum();
            if old.len() - removed + text.len() > limit {
                return Err(invalid("Page exceeds 64 MiB"));
            }
        }
        self.doc.splice_text(object, at, delete.try_into()?, text)?;
        // Carry intent with the text's own change, without a register write per
        // key. An ordinary edit resumes the default missing-bullet repair.
        if self.preserves_pre_block()? != raw_pre_block {
            self.doc.put(ROOT, "raw-pre-block", raw_pre_block)?;
        }
        self.doc.commit();
        Ok(())
    }
}

/// Trim on Unicode scalar boundaries, the same units as FileDoc's text object.
fn changed_text<'a>(old: &'a str, new: &'a str) -> (usize, &'a str, &'a str) {
    let mut prefix_bytes = 0;
    let mut prefix_chars = 0;
    for (a, b) in old.chars().zip(new.chars()) {
        if a != b {
            break;
        }
        prefix_bytes += a.len_utf8();
        prefix_chars += 1;
    }
    let (old, new) = (&old[prefix_bytes..], &new[prefix_bytes..]);
    let suffix_bytes: usize = old
        .chars()
        .rev()
        .zip(new.chars().rev())
        .take_while(|(a, b)| a == b)
        .map(|(a, _)| a.len_utf8())
        .sum();
    (
        prefix_chars,
        &old[..old.len() - suffix_bytes],
        &new[..new.len() - suffix_bytes],
    )
}

/// Qt offsets count UTF-16 units, the merge engine counts Unicode scalars.
/// Reject a half-surrogate position instead of moving it to another character.
pub fn utf16_to_chars(text: &str, offset: usize) -> Result<usize> {
    let mut units = 0;
    for (chars, c) in text.chars().enumerate() {
        if units == offset {
            return Ok(chars);
        }
        units += c.len_utf16();
        if units > offset {
            return Err(invalid("Edit splits a Unicode character"));
        }
    }
    if units == offset {
        Ok(text.chars().count())
    } else {
        Err(invalid("Edit is outside source text"))
    }
}

#[cfg(test)]
mod tests {
    #[test]
    fn bulk_rewrite_keeps_typing_in_an_explicit_block_after_a_rewritten_region() {
        let id = "6987e31a-b962-425a-ad5d-35200975c732";
        let source = format!(
            "- {}\n- old header\n  id:: {id}\n- keep\n- {}",
            "a".repeat(2048),
            "b".repeat(2048)
        );
        let outside = format!(
            "- {}\n- new header\n  id:: {id}\n- keep\n- {}",
            "z".repeat(2048),
            "y".repeat(2048)
        );
        let mut base = super::FileDoc::new("g", "pages/A.md", &source).unwrap();
        let mut typing = base.fork();
        let at = source.find("old header").unwrap() + "old header".len();
        typing
            .splice(source[..at].chars().count(), 0, "LOCAL")
            .unwrap();
        let mut external = base.fork();
        external.reconcile(&outside).unwrap();
        external.merge(&typing.save()).unwrap();
        let merged = external.text().unwrap();
        let parsed = crate::markdown::SourcePage::parse(merged.into_bytes()).unwrap();
        let block = parsed
            .blocks
            .iter()
            .find(|b| b.explicit_id.as_deref() == Some(id))
            .unwrap();
        assert!(block.text.contains("new header"));
        assert!(
            block.text.contains("LOCAL"),
            "typing left its explicitly identified block: {}",
            block.text
        );
    }

    #[test]
    fn bulk_rewrite_retains_ordered_line_ids_explicit_ids_and_offline_typing() {
        let id = "6987e31a-b962-425a-ad5d-35200975c732";
        let source = format!(
            "\u{feff}- {}\r\n- repeat\r\n- stable é🙂\r\n- repeat\r\n- explicit old\r\n  id:: {id}\r\n- {}",
            "a".repeat(4096),
            "b".repeat(4096)
        );
        let outside = format!(
            "\u{feff}- {}\r\n- repeat\r\n- stable é🙂\r\n- repeat\r\n- rewritten body\r\n  id:: {id}\r\n- {}",
            "z".repeat(4096),
            "y".repeat(4096)
        );
        let mut base = super::FileDoc::new("g", "pages/A.md", &source).unwrap();
        let ids = base.block_identities().unwrap();
        let mut typing = base.fork();
        let explicit = source.find("explicit old").unwrap() + "explicit old".len();
        typing
            .splice(source[..explicit].chars().count(), 0, "LOCAL_ID")
            .unwrap();
        let stable = source.find("é🙂").unwrap();
        typing
            .splice(source[..stable].chars().count(), 0, "LOCAL ")
            .unwrap();
        let mut external = base.fork();
        external.reconcile(&outside).unwrap();
        assert_eq!(external.text().unwrap(), outside);
        assert_eq!(&external.block_identities().unwrap()[1..5], &ids[1..5]);
        let expected = outside.replace("stable é🙂", "stable LOCAL é🙂");
        let updates = [typing.save(), external.save()];
        for order in [[0, 1, 0, 1], [1, 0, 1, 0]] {
            let mut receiver = base.fork();
            for i in order {
                receiver.merge(&updates[i]).unwrap();
            }
            let merged = receiver.text().unwrap();
            assert_eq!(merged.matches("LOCAL_ID").count(), 1);
            assert_eq!(merged.replace("LOCAL_ID", ""), expected);
            let parsed = crate::markdown::SourcePage::parse(merged.as_bytes().to_vec()).unwrap();
            assert!(parsed.blocks[4].text.contains("LOCAL_ID"));
            assert_eq!(&receiver.block_identities().unwrap()[1..5], &ids[1..5]);
            let reloaded = super::FileDoc::load(&receiver.save(), "g", "pages/A.md").unwrap();
            assert_eq!(reloaded.text().unwrap(), merged);
        }
    }

    #[test]
    fn generated_outside_rewrites_preserve_exact_unicode_and_line_ending_bytes() {
        let mut seed = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap()
            .as_nanos() as u64
            | 1;
        eprintln!("outside rewrite seed {seed}");
        let mut random = || {
            seed ^= seed << 13;
            seed ^= seed >> 7;
            seed ^= seed << 17;
            seed as usize
        };
        let vocabulary = [
            "é🙂",
            "中𐐷",
            "e\u{301}",
            "repeat",
            "- nested",
            "id:: text",
            "",
            "one two",
        ];
        for case in 0..160 {
            let count = 4 + random() % 20;
            let mut lines = Vec::new();
            for _ in 0..count {
                let word = vocabulary[random() % vocabulary.len()];
                let repeat = if case % 10 == 0 { 100 } else { 1 };
                lines.push(format!(
                    "- {}{}",
                    word.repeat(repeat),
                    if random() % 2 == 0 { "\n" } else { "\r\n" }
                ));
            }
            let mut source = lines.concat();
            for _ in 0..3 {
                let at = random() % lines.len();
                match random() % 4 {
                    0 => {
                        lines.remove(at);
                    }
                    1 => {
                        lines[at] =
                            format!("- changed {}\n", vocabulary[random() % vocabulary.len()]);
                    }
                    2 => {
                        let end = lines.len() - 1;
                        lines.swap(at, end);
                    }
                    _ => {
                        lines.insert(at, lines[at].clone());
                    }
                }
            }
            let mut outside = lines.concat();
            if case % 2 == 0 {
                source.insert(0, '\u{feff}');
                outside.insert(0, '\u{feff}');
            }
            if case % 3 == 0 {
                source.pop();
                outside.pop();
            }
            let mut doc = super::FileDoc::new("g", "pages/A.md", &source).unwrap();
            let original = doc.save();
            doc.reconcile(&outside).unwrap();
            assert_eq!(
                doc.text().unwrap().as_bytes(),
                outside.as_bytes(),
                "case {case}"
            );
            let mut restored = super::FileDoc::load(&doc.save(), "g", "pages/A.md").unwrap();
            assert_eq!(restored.text().unwrap(), outside);
            restored.reconcile(&source).unwrap();
            assert_eq!(restored.text().unwrap(), source, "reverse case {case}");
            assert_eq!(
                super::FileDoc::load(&original, "g", "pages/A.md")
                    .unwrap()
                    .text()
                    .unwrap(),
                source
            );
        }
    }

    #[test]
    fn line_ending_conversion_and_offline_typing_converge_in_either_order() {
        for (original, outside, at, expected) in [
            (
                "- α🙂\n- b𐐷c\n- d\n",
                "- α🙂\r\n- b𐐷c\r\n- d\r\n",
                10,
                "- α🙂\r\n- b𐐷c!\r\n- d\r\n",
            ),
            (
                "- α🙂\r\n- b𐐷c\r\n- d\r\n",
                "- α🙂\n- b𐐷c\n- d\n",
                11,
                "- α🙂\n- b𐐷c!\n- d\n",
            ),
        ] {
            let mut base = super::FileDoc::new("g", "pages/A.md", original).unwrap();
            let mut typing = base.fork();
            let mut external = base.fork();
            typing.splice(at, 0, "!").unwrap();
            external.reconcile(outside).unwrap();
            assert_eq!(
                external.text().unwrap(),
                outside,
                "untouched body keeps outside bytes"
            );
            let updates = [typing.save(), external.save()];
            for order in [[0, 1, 0, 1], [1, 0, 1, 0]] {
                let mut receiver = base.fork();
                for i in order {
                    receiver.merge(&updates[i]).unwrap();
                }
                assert_eq!(receiver.text().unwrap(), expected);
                let reloaded = super::FileDoc::load(&receiver.save(), "g", "pages/A.md").unwrap();
                assert_eq!(reloaded.text().unwrap(), expected);
            }
        }
    }

    #[test]
    fn saved_projection_ids_survive_pending_deletion_with_unicode_and_explicit_ids() {
        let source = "\u{feff}title:: 名\r\n- é🙂\r\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\r\n- 中x\r\n- tail\r\n";
        let mut doc = super::FileDoc::new("g", "pages/A.md", source).unwrap();
        let bytes = doc.save();
        let heads = doc.doc.get_heads();
        let independently_loaded = super::FileDoc::load(&bytes, "g", "pages/A.md").unwrap();
        let expected = independently_loaded.block_identities().unwrap();
        let first = source.find("- é").unwrap();
        let second = source.find("- 中").unwrap();
        doc.splice(
            source[..first].chars().count(),
            source[first..second].chars().count(),
            "",
        )
        .unwrap();
        doc.splice(0, 0, "PREAMBLE\n").unwrap();
        assert_eq!(
            doc.page_at(Some(&heads)).unwrap(),
            (source.into(), expected)
        );
    }
    #[test]
    fn native_snapshots_keep_serialized_format_graph_and_page_checks() {
        use automerge::{ROOT, transaction::Transactable};
        let mut base = super::FileDoc::new("g", "pages/A.md", "- original\n").unwrap();
        for key in ["format", "graph", "page"] {
            let mut bad = base.fork();
            bad.doc.put(ROOT, key, "WRONG").unwrap();
            bad.doc.commit();
            assert!(super::FileDoc::load(&bad.save(), "g", "pages/A.md").is_err());
            assert!(base.merge_doc(&mut bad).is_err());
            assert_eq!(base.text().unwrap(), "- original\n");
        }
    }
    #[test]
    fn splice_checks_exact_utf8_bytes_near_the_limit_without_changing_text_on_error() {
        let mut doc = super::FileDoc::new("g", "pages/A.md", "A🙂").unwrap();
        // Five existing bytes + three inserted bytes fit exactly, despite the
        // conservative scalar bound being larger than eight.
        doc.splice_bounded(2, 0, "猫", 8).unwrap();
        assert_eq!(doc.text().unwrap(), "A🙂猫");
        assert!(doc.splice_bounded(0, 0, "x", 8).is_err());
        assert_eq!(doc.text().unwrap(), "A🙂猫");
        // Delete four bytes at a single scalar index, insert two: six remain.
        doc.splice_bounded(1, 1, "é", 6).unwrap();
        assert_eq!(doc.text().unwrap(), "Aé猫");
        assert!(doc.splice_bounded(4, 0, "", 6).is_err());
        assert!(doc.splice_bounded(2, 2, "", 6).is_err());
        assert_eq!(doc.text().unwrap(), "Aé猫");
    }
    #[test]
    fn independent_page_origins_are_rejected_without_replacing_text() {
        let mut a = super::FileDoc::new("graph", "pages/A.md", "- LEFT\n").unwrap();
        let mut b = super::FileDoc::new("graph", "pages/A.md", "- RIGHT\n").unwrap();
        assert!(a.merge(&b.save()).is_err());
        assert_eq!(a.text().unwrap(), "- LEFT\n");
        assert_eq!(b.text().unwrap(), "- RIGHT\n");
    }
    use super::*;
    #[test]
    fn offline_replicas_merge_same_block_and_external_file_from_common_baseline() {
        let mut base = FileDoc::new("graph", "pages/A.md", "- north south\n").unwrap();
        let mut left = base.fork();
        let mut right = base.fork();
        let mut external = base.fork();
        left.splice(2, 0, "LEFT ").unwrap();
        right.splice(13, 0, " RIGHT").unwrap();
        external.reconcile("- north SOUTH\n").unwrap();
        let l = left.save();
        let r = right.save();
        let e = external.save();
        for packet in [&r, &e, &r] {
            left.merge(packet).unwrap();
        }
        for packet in [&e, &l, &e] {
            right.merge(packet).unwrap();
        }
        assert_eq!(left.text().unwrap(), "- LEFT north SOUTH RIGHT\n");
        assert_eq!(left.text().unwrap(), right.text().unwrap());
    }
    #[test]
    fn fold_and_offline_changes_converge_even_with_a_queued_dependency() {
        let source = "- Parent\n  collapsed:: true\n  - Child\n";
        let mut base = FileDoc::new("graph", "pages/A.md", source).unwrap();
        let ids = base.block_identities().unwrap();
        let base_heads = base.doc.get_heads();
        let mut fold = base.fork();
        let mut offline = base.fork();
        let mut reordered = base.fork();

        fold.splice("- Parent\n".len(), "  collapsed:: true\n".len(), "")
            .unwrap();
        offline.splice(2, 0, "Offline ").unwrap();
        offline.splice(16, 0, "!").unwrap();
        let changes = offline.doc.get_changes(&base_heads);
        assert_eq!(changes.len(), 2);

        // Receive the second edit before its dependency, then a fold from a
        // different actor. The fold must keep the queued edit alive.
        reordered.doc.apply_changes([changes[1].clone()]).unwrap();
        assert_eq!(reordered.doc.get_missing_deps(&[]), vec![changes[0].hash()]);
        assert!(reordered.merge_doc(&mut fold).unwrap());
        assert!(!reordered.merge_doc(&mut fold).unwrap());
        reordered.doc.apply_changes([changes[0].clone()]).unwrap();
        assert!(offline.merge_doc(&mut fold).unwrap());

        let saved = reordered.save();
        let mut reopened = FileDoc::load(&saved, "graph", "pages/A.md").unwrap();
        assert_eq!(reopened.text().unwrap(), "- Offline Parent!\n  - Child\n");
        assert_eq!(reopened.block_identities().unwrap(), ids);
        assert_eq!(reopened.doc.get_heads(), offline.doc.get_heads());
        assert!(!reopened.merge_doc(&mut offline).unwrap());
    }
    #[test]
    fn unicode_splices_and_graph_partition_are_explicit() {
        assert_eq!(utf16_to_chars("A🙂猫e\u{301}", 3).unwrap(), 2);
        assert!(utf16_to_chars("A🙂猫", 2).is_err());
        let mut doc = FileDoc::new("one", "pages/日本語.md", "\u{feff}- 🙂猫\r\n").unwrap();
        let bytes = doc.save();
        assert!(FileDoc::load(&bytes, "two", "pages/日本語.md").is_err());
        assert!(FileDoc::load(&bytes, "one", "pages/Other.md").is_err());
        assert_eq!(
            FileDoc::load(&bytes, "one", "pages/日本語.md")
                .unwrap()
                .text()
                .unwrap(),
            "\u{feff}- 🙂猫\r\n"
        );
    }
}
