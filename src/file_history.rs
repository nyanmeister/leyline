//! Window-local, page-scoped undo. Inverses address character identities, not
//! offsets or old snapshots; incoming operations never enter the undo stack.
use crate::{Result, file_doc::FileDoc, invalid};
use automerge::{ChangeHash, Cursor, ReadDoc};
use std::{
    collections::{HashMap, HashSet},
    time::{Duration, Instant},
};

#[derive(Clone)]
pub struct Position {
    pub block: String,
    pub caret: String,
}
#[derive(Clone)]
struct Removed {
    id: String,
    text: String,
}
#[derive(Clone)]
pub struct Patch {
    inserted: Vec<String>,
    removed: Vec<Removed>,
    gap: String,
    left: Option<String>,
    right: Option<String>,
    before: Vec<ChangeHash>,
    own: Vec<ChangeHash>,
}
impl Patch {
    pub(crate) fn removes_whitespace(&self) -> bool {
        self.removed
            .iter()
            .any(|r| r.text.chars().any(char::is_whitespace))
    }
}
#[derive(Clone)]
pub struct Guard {
    pub first: String,
    pub last: String,
    pub identities: Vec<String>,
}
#[derive(Clone, Copy, PartialEq)]
pub enum Kind {
    Typing,
    Delete,
    Separate,
}
#[derive(Clone, Copy, Default, PartialEq)]
enum Grouping {
    #[default]
    Pause,
    Word,
    Keystroke,
}
#[derive(Clone)]
struct Step {
    patches: Vec<Patch>,
    before: Position,
    after: Position,
    guard: Option<(Guard, Guard)>, // before/after source scopes for structural actions
    kind: Kind,
    last: Instant,
}
#[derive(Default)]
pub struct History {
    undo: Vec<Step>,
    redo: Vec<Step>,
    aliases: HashMap<String, String>,
    boundary: bool,
    grouping: Grouping,
}

/// Elements of the text in `start..end` as (identity, character). `list_range`
/// walks the whole text whatever the range (55 ms on a 640k-character page);
/// indexed `get` is a few microseconds, so short ranges use it.
pub fn items(doc: &FileDoc, start: usize, end: usize) -> Result<Vec<(String, String)>> {
    let object = doc.object()?;
    if end.saturating_sub(start) > 2048 {
        return Ok(doc
            .doc
            .list_range(object, start..end)
            .map(|x| {
                (
                    x.id().to_string(),
                    x.value.into_value().as_str().unwrap_or_default().to_owned(),
                )
            })
            .collect());
    }
    (start..end)
        .filter_map(|i| doc.doc.get(&object, i).transpose())
        .map(|item| {
            let (value, id) = item?;
            Ok((
                id.to_string(),
                value.as_str().unwrap_or_default().to_owned(),
            ))
        })
        .collect()
}
pub fn identities(doc: &FileDoc, start: usize, end: usize) -> Result<Vec<String>> {
    Ok(items(doc, start, end)?
        .into_iter()
        .map(|(id, _)| id)
        .collect())
}
fn cursor(doc: &FileDoc, at: usize) -> Result<String> {
    Ok(doc.cursor(at)?.to_string())
}
/// Where a character identity sits now, or None once it is deleted. An indexed
/// cursor lookup takes microseconds; walking the text with `list_range` took
/// 230 ms per call on a 640k-character page, once per typed character on undo.
/// A deleted element's cursor resolves to a neighbour, so the element found at
/// that index must be the one asked for.
fn locate(doc: &FileDoc, id: &str) -> Result<Option<usize>> {
    let object = doc.object()?;
    // A bullet editor always leaves source punctuation; a bare-page editor
    // can erase the entire text. No tombstone is visible in an empty object.
    if doc.doc.length(&object) == 0 {
        return Ok(None);
    }
    let at = doc
        .doc
        .get_cursor_position(&object, &Cursor::try_from(id)?, None)?;
    Ok(doc
        .doc
        .get(&object, at)?
        .filter(|(_, found)| found.to_string() == id)
        .map(|_| at))
}
/// Capture the inverse of exactly this splice, committing its causal operation.
/// Only the changed range is retained, never a full page snapshot per keypress.
pub fn splice(doc: &mut FileDoc, at: usize, delete: usize, text: &str) -> Result<Patch> {
    splice_with_intent(doc, at, delete, text, false)
}
pub(crate) fn splice_pre_block(
    doc: &mut FileDoc,
    at: usize,
    delete: usize,
    text: &str,
) -> Result<Patch> {
    splice_with_intent(doc, at, delete, text, true)
}
fn splice_with_intent(
    doc: &mut FileDoc,
    at: usize,
    delete: usize,
    text: &str,
    raw: bool,
) -> Result<Patch> {
    let before = doc.doc.get_heads();
    let gap = cursor(doc, at)?;
    let left = if at > 0 {
        Some(cursor(doc, at - 1)?)
    } else {
        None
    };
    let right = if at + delete < doc.doc.length(doc.object()?) {
        Some(cursor(doc, at + delete)?)
    } else {
        None
    };
    let removed = items(doc, at, at + delete)?
        .into_iter()
        .map(|(id, text)| Removed { id, text })
        .collect();
    if raw {
        doc.splice_pre_block(at, delete, text)?;
    } else {
        doc.splice(at, delete, text)?;
    }
    Ok(Patch {
        inserted: identities(doc, at, at + text.chars().count())?,
        removed,
        gap,
        left,
        right,
        before,
        own: doc.doc.get_heads(),
    })
}
impl History {
    pub(crate) fn set_grouping(&mut self, mode: &str) {
        let grouping = match mode {
            "word" => Grouping::Word,
            "keystroke" => Grouping::Keystroke,
            _ => Grouping::Pause,
        };
        if self.grouping != grouping {
            self.grouping = grouping;
            self.boundary();
        }
    }
    pub(crate) fn word_boundary(&mut self) {
        if self.grouping == Grouping::Word {
            self.boundary();
        }
    }
    pub fn boundary(&mut self) {
        self.boundary = true;
    }
    fn resolve(&self, id: &str) -> String {
        let mut at = id;
        // Restored text receives fresh CRDT identities. Older undo steps still
        // refer to it through this alias chain (type, delete, undo, undo).
        while let Some(next) = self.aliases.get(at) {
            at = next;
        }
        at.to_owned()
    }
    pub fn position(&self, doc: &FileDoc, id: &str) -> Result<usize> {
        let id = self.resolve(id);
        let cursor = Cursor::try_from(id.as_str())?;
        let object = doc.object()?;
        // Automerge 0.12's deleted-element lookup asserts on an empty text.
        // Every valid caret/gap in that text resolves to its sole position.
        if doc.doc.length(&object) == 0 {
            return Ok(0);
        }
        Ok(doc.doc.get_cursor_position(object, &cursor, None)?)
    }
    pub fn block_cursor(&self, id: &str) -> Result<Cursor> {
        Ok(Cursor::try_from(self.resolve(id).as_str())?)
    }
    pub fn push(
        &mut self,
        patches: Vec<Patch>,
        before: Position,
        after: Position,
        kind: Kind,
        guard: Option<(Guard, Guard)>,
    ) {
        if patches.is_empty() {
            return;
        }
        let now = Instant::now();
        let merge = !self.boundary
            && self.grouping != Grouping::Keystroke
            && kind != Kind::Separate
            && self.undo.last().is_some_and(|last| {
                last.kind == kind
                    && last.guard.is_none()
                    && last.after.block == before.block
                    && (last.after.caret == before.caret
                        // Backspace removes left of the gap: its new caret
                        // names the same right neighbour as the previous edit.
                        || (self.grouping == Grouping::Word
                            && kind == Kind::Delete
                            && last.after.caret == after.caret))
                    && (self.grouping == Grouping::Word
                        || now.duration_since(last.last) < Duration::from_millis(750))
            });
        self.redo.clear();
        if merge {
            let last = self.undo.last_mut().unwrap();
            last.patches.extend(patches);
            last.after = after;
            last.last = now;
        } else {
            self.undo.push(Step {
                patches,
                before,
                after,
                guard,
                kind,
                last: now,
            });
        }
        self.boundary = false;
        // Bound session memory. Trimming whole oldest actions preserves units.
        if self.undo.len() > 256 {
            self.undo.remove(0);
        }
        self.limit();
    }
    fn limit(&mut self) {
        let size = |step: &Step| {
            step.patches
                .iter()
                .map(|p| {
                    p.inserted.iter().map(|s| s.len() + 32).sum::<usize>()
                        + p.removed
                            .iter()
                            .map(|r| r.id.len() + r.text.len() + 64)
                            .sum::<usize>()
                        + 256
                })
                .sum::<usize>()
                + step.guard.as_ref().map_or(0, |(a, b)| {
                    a.identities
                        .iter()
                        .chain(&b.identities)
                        .map(|s| s.len() + 32)
                        .sum()
                })
        };
        while self.undo.len() > 1 && self.undo.iter().map(size).sum::<usize>() > 8 * 1024 * 1024 {
            self.undo.remove(0);
        }
        // An oversized action remains editable/savable but is not retained.
        if self.undo.iter().chain(&self.redo).map(size).sum::<usize>()
            + self
                .aliases
                .iter()
                .map(|(a, b)| a.len() + b.len() + 64)
                .sum::<usize>()
            > 16 * 1024 * 1024
        {
            self.undo.clear();
            self.redo.clear();
            self.aliases.clear();
        }
    }
    fn check_guard(&self, doc: &FileDoc, guard: &Guard) -> Result<()> {
        let source = doc.text()?;
        let parsed = crate::markdown::SourcePage::parse(source.as_bytes().to_vec())?;
        let first = self.position(doc, &guard.first)?;
        let last = self.position(doc, &guard.last)?;
        if cursor(doc, first)? != self.resolve(&guard.first)
            || cursor(doc, last)? != self.resolve(&guard.last)
        {
            return Err(invalid(
                "Block structure changed; cannot undo this structural action safely",
            ));
        }
        let a = parsed
            .blocks
            .iter()
            .find(|b| source[..b.start].chars().count() == first);
        let b = parsed
            .blocks
            .iter()
            .find(|b| source[..b.start].chars().count() == last);
        let (a, b) = a.zip(b).ok_or_else(|| {
            invalid("Block structure changed; cannot undo this structural action safely")
        })?;
        let known: HashSet<_> = guard.identities.iter().map(|id| self.resolve(id)).collect();
        let mut end = b.end;
        for block in parsed.blocks.iter().filter(|block| block.start >= b.end) {
            if block.depth <= a.depth {
                break;
            }
            end = block.end;
        }
        let end = source[..end].chars().count();
        if identities(doc, source[..a.start].chars().count(), end)?
            .iter()
            .any(|id| !known.contains(id))
        {
            return Err(invalid(
                "Another edit contributes to these blocks; structural undo would rearrange it",
            ));
        }
        Ok(())
    }
    fn inverse(&mut self, doc: &mut FileDoc, patch: &Patch) -> Result<Vec<Patch>> {
        // Observed independent deletes stay deleted when one person undoes.
        // Restoring text is a new insertion: edits arriving later against old
        // tombstones do not target these new characters (see file-editing.md).
        let wanted: HashSet<_> = patch.removed.iter().map(|r| r.id.clone()).collect();
        let mut blocked = HashSet::new();
        if !wanted.is_empty() {
            let object = doc.object()?.to_string();
            for change in doc.doc.get_changes(&patch.before) {
                if patch.own.contains(&change.hash()) {
                    continue;
                }
                for op in change.decode().operations {
                    if !op.insert
                        && op.obj.to_string() == object
                        && let Some(id) = op.key.to_opid()
                    {
                        let id = id.to_string();
                        if wanted.contains(&id) {
                            blocked.insert(id);
                        }
                    }
                }
            }
        }
        let mut positions = patch
            .inserted
            .iter()
            .filter_map(|id| locate(doc, &self.resolve(id)).transpose())
            .collect::<Result<Vec<usize>>>()?;
        positions.sort_unstable();
        positions.dedup();
        let mut ranges: Vec<(usize, usize)> = Vec::new();
        for at in positions {
            if let Some((start, len)) = ranges.last_mut()
                && *start + *len == at
            {
                *len += 1;
            } else {
                ranges.push((at, 1));
            }
        }
        let mut result = Vec::new();
        for (start, len) in ranges.into_iter().rev() {
            result.push(splice(doc, start, len, "")?);
        }
        let restoring: Vec<_> = patch
            .removed
            .iter()
            .filter(|r| !blocked.contains(&r.id))
            .collect();
        if !restoring.is_empty() {
            let neighbour = |id: &Option<String>| -> Result<Option<usize>> {
                id.as_ref()
                    .map(|id| locate(doc, &self.resolve(id)))
                    .transpose()
                    .map(Option::flatten)
            };
            let at = if let Some(at) = neighbour(&patch.right)? {
                at
            } else if let Some(at) = neighbour(&patch.left)? {
                at + 1
            } else {
                self.position(doc, &patch.gap)?
            };
            let text: String = restoring.iter().map(|r| r.text.as_str()).collect();
            let inverse = splice(doc, at, 0, &text)?;
            for (old, new) in restoring.iter().zip(&inverse.inserted) {
                self.aliases.insert(old.id.clone(), new.clone());
            }
            result.push(inverse);
        }
        Ok(result)
    }
    pub fn apply(&mut self, doc: &mut FileDoc, redo: bool) -> Result<Option<Position>> {
        let Some(step) = (if redo {
            self.redo.last()
        } else {
            self.undo.last()
        })
        .cloned() else {
            return Ok(None);
        };
        if let Some(guard) = &step.guard {
            self.check_guard(doc, &guard.1)?;
        }
        // A failed structural validation leaves both document and history intact.
        let mut candidate = doc.fork();
        let old_aliases = self.aliases.clone();
        let result = (|| {
            let mut inverse = Vec::new();
            for patch in step.patches.iter().rev() {
                inverse.extend(self.inverse(&mut candidate, patch)?);
            }
            let source = candidate.text()?;
            let parsed = if step.guard.is_some() {
                crate::markdown::SourcePage::parse(source.as_bytes().to_vec())?
            } else {
                crate::markdown::SourcePage::parse_draft(source.as_bytes().to_vec())?
            };
            // A pre-block has a page-scoped identity, not a bullet character.
            // Its text inverses still address the same causal elements below.
            if step.before.block != candidate.pre_block_id() {
                let target_at = self.position(&candidate, &step.before.block)?;
                if cursor(&candidate, target_at)? != self.resolve(&step.before.block)
                    || !parsed
                        .blocks
                        .iter()
                        .any(|b| source[..b.start].chars().count() == target_at)
                {
                    return Err(invalid(
                        "The target block was removed or restructured; cannot undo safely",
                    ));
                }
            }
            let guard = step.guard.clone().map(|(before, after)| (after, before));
            Ok((inverse, guard))
        })();
        let (patches, guard) = match result {
            Ok(p) => p,
            Err(e) => {
                self.aliases = old_aliases;
                return Err(e);
            }
        };
        let target = step.before.clone();
        *doc = candidate;
        let inverse = Step {
            patches,
            before: step.after,
            after: step.before,
            guard,
            kind: Kind::Separate,
            last: Instant::now(),
        };
        if redo {
            self.redo.pop();
            self.undo.push(inverse);
        } else {
            self.undo.pop();
            self.redo.push(inverse);
        }
        self.boundary = true;
        self.limit();
        Ok(Some(target))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn short_and_long_identity_reads_match_full_iteration_after_concurrent_unicode_edits() {
        let mut doc = FileDoc::new("g", "pages/A.md", &"a🙂é中\u{301}".repeat(500)).unwrap();
        let mut other = doc.fork();
        doc.splice(2, 3, "左").unwrap();
        other.splice(10, 2, "RIGHT🙂").unwrap();
        doc.merge(&other.save()).unwrap();
        let all: Vec<_> = doc
            .doc
            .list_range(doc.object().unwrap(), ..)
            .map(|x| {
                (
                    x.id().to_string(),
                    x.value.into_value().as_str().unwrap().to_owned(),
                )
            })
            .collect();
        for (start, end) in [
            (0, 0),
            (0, 1),
            (3, 6),
            (0, 2048),
            (1, 2050),
            (all.len() - 1, all.len()),
            (all.len(), all.len()),
        ] {
            assert_eq!(items(&doc, start, end).unwrap(), all[start..end]);
        }
    }
    fn pos(doc: &FileDoc, at: usize) -> Position {
        Position {
            block: cursor(doc, 0).unwrap(),
            caret: cursor(doc, at).unwrap(),
        }
    }
    fn record(h: &mut History, doc: &mut FileDoc, at: usize, del: usize, text: &str) {
        let before = pos(doc, at);
        let p = splice(doc, at, del, text).unwrap();
        let after = pos(doc, at + text.chars().count());
        h.push(vec![p], before, after, Kind::Separate, None);
    }
    #[test]
    fn undo_preserves_foreign_insertions_inside_our_text_and_redo_preserves_them_too() {
        let mut a = FileDoc::new("g", "pages/A.md", "- \n").unwrap();
        let mut h = History::default();
        record(&mut h, &mut a, 2, 0, "red");
        let mut b = a.fork();
        b.splice(3, 0, "GOLD").unwrap();
        a.merge(&b.save()).unwrap();
        h.apply(&mut a, false).unwrap();
        assert_eq!(a.text().unwrap(), "- GOLD\n");
        h.apply(&mut a, true).unwrap();
        assert_eq!(a.text().unwrap(), "- rGOLDed\n");
        b.merge(&a.save()).unwrap();
        assert_eq!(b.text().unwrap(), a.text().unwrap());
    }
    #[test]
    fn undoing_an_insertion_another_editor_already_trimmed_removes_only_our_surviving_text() {
        // We type xyz after a; the other editor deletes our z before we undo. The
        // tombstoned z's cursor resolves to its right neighbour c, so a lookup
        // that trusts the position without checking the identity would delete c.
        let mut a = FileDoc::new("g", "pages/A.md", "- ac\n").unwrap();
        let mut h = History::default();
        record(&mut h, &mut a, 3, 0, "xyz");
        assert_eq!(a.text().unwrap(), "- axyzc\n");
        let mut b = a.fork();
        b.splice(5, 1, "").unwrap();
        a.merge(&b.save()).unwrap();
        assert_eq!(a.text().unwrap(), "- axyc\n");
        h.apply(&mut a, false).unwrap();
        assert_eq!(a.text().unwrap(), "- ac\n");
    }
    #[test]
    fn independent_same_character_deletes_do_not_resurrect_on_undo() {
        let mut a = FileDoc::new("g", "pages/A.md", "- abc\n").unwrap();
        let mut b = a.fork();
        let mut h = History::default();
        record(&mut h, &mut a, 3, 1, "");
        b.splice(3, 1, "").unwrap();
        a.merge(&b.save()).unwrap();
        h.apply(&mut a, false).unwrap();
        assert_eq!(a.text().unwrap(), "- ac\n");
        h.apply(&mut a, true).unwrap();
        assert_eq!(a.text().unwrap(), "- ac\n");
    }
    #[test]
    fn restoring_a_deleted_right_neighbor_keeps_the_older_deletion_in_place() {
        // Shrunk from the fresh Unicode generator: two single-character deletes
        // suffice. A cursor into the tombstoned b cannot see c's new identity.
        let mut doc = FileDoc::new("g", "pages/A.md", "- abc\n").unwrap();
        let mut h = History::default();
        record(&mut h, &mut doc, 3, 1, "");
        record(&mut h, &mut doc, 3, 1, "");
        h.apply(&mut doc, false).unwrap();
        assert_eq!(doc.text().unwrap(), "- ac\n");
        h.apply(&mut doc, false).unwrap();
        assert_eq!(doc.text().unwrap(), "- abc\n");
    }
    #[test]
    fn deletion_restoration_is_a_new_insertion_when_an_offline_delete_arrives_later() {
        let mut a = FileDoc::new("g", "pages/A.md", "- abc\n").unwrap();
        let mut offline = a.fork();
        let mut h = History::default();
        record(&mut h, &mut a, 3, 1, "");
        offline.splice(3, 1, "").unwrap();
        h.apply(&mut a, false).unwrap();
        // This undo predates knowledge of the independent deletion. Its newly
        // inserted b is a new edit; the offline delete addresses the old b.
        let reopened = a.save();
        let mut a = FileDoc::load(&reopened, "g", "pages/A.md").unwrap();
        a.merge(&offline.save()).unwrap();
        offline.merge(&a.save()).unwrap();
        assert_eq!(a.text().unwrap(), "- abc\n");
        assert_eq!(offline.text().unwrap(), a.text().unwrap());
        a.merge(&offline.save()).unwrap();
        assert_eq!(a.text().unwrap(), "- abc\n");
    }
    #[test]
    fn type_delete_undo_undo_redo_redo_tracks_restored_identities() {
        let mut a = FileDoc::new("g", "pages/A.md", "- Z\n").unwrap();
        let mut h = History::default();
        record(&mut h, &mut a, 2, 0, "é🦊");
        record(&mut h, &mut a, 2, 2, "");
        assert_eq!(a.text().unwrap(), "- Z\n");
        h.apply(&mut a, false).unwrap();
        assert_eq!(a.text().unwrap(), "- é🦊Z\n");
        h.apply(&mut a, false).unwrap();
        assert_eq!(a.text().unwrap(), "- Z\n");
        h.apply(&mut a, true).unwrap();
        assert_eq!(a.text().unwrap(), "- é🦊Z\n");
        h.apply(&mut a, true).unwrap();
        assert_eq!(a.text().unwrap(), "- Z\n");
    }
    #[test]
    fn fresh_unicode_edit_histories_match_an_independent_string_oracle() {
        let mut seed = uuid::Uuid::new_v4().as_u128() as u64;
        eprintln!("undo generator seed={seed}");
        let mut rand = |n: usize| {
            seed ^= seed << 13;
            seed ^= seed >> 7;
            seed ^= seed << 17;
            seed as usize % n
        };
        let alphabet = ['a', 'β', '🦊', 'e', '\u{301}', '中'];
        for _ in 0..32 {
            let mut doc = FileDoc::new("g", "pages/A.md", "- start\n").unwrap();
            let mut body: Vec<char> = "start".chars().collect();
            let mut states = vec![doc.text().unwrap()];
            let mut h = History::default();
            for _ in 0..24 {
                let at = rand(body.len() + 1);
                let delete = rand((body.len() - at).min(3) + 1);
                let insert: Vec<char> = (0..rand(4))
                    .map(|_| alphabet[rand(alphabet.len())])
                    .collect();
                if delete == 0 && insert.is_empty() {
                    continue;
                }
                record(
                    &mut h,
                    &mut doc,
                    at + 2,
                    delete,
                    &insert.iter().collect::<String>(),
                );
                body.splice(at..at + delete, insert);
                states.push(format!("- {}\n", body.iter().collect::<String>()));
                assert_eq!(doc.text().unwrap(), *states.last().unwrap());
            }
            for expected in states[..states.len() - 1].iter().rev() {
                h.apply(&mut doc, false).unwrap();
                assert_eq!(&doc.text().unwrap(), expected, "undo mismatch seed={seed}");
            }
            for expected in states.iter().skip(1) {
                h.apply(&mut doc, true).unwrap();
                assert_eq!(&doc.text().unwrap(), expected, "redo mismatch seed={seed}");
            }
        }
    }
}
