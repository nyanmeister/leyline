//! Lossless source spans for Logseq Markdown. Original bytes remain authoritative
//! for untouched files; parsed structure never serves as a no-op serializer.
use crate::{Result, invalid};
use serde::Serialize;
use std::collections::BTreeMap;

#[derive(Debug, Serialize)]
pub struct SourceBlock {
    /// True only until a malformed leading bullet is repaired on an edit.
    #[serde(skip)]
    pub(crate) bare: bool,
    pub start: usize,
    pub end: usize,
    pub depth: usize,
    pub text: String,
    pub properties: BTreeMap<String, String>,
    pub explicit_id: Option<String>,
    pub references: Vec<Reference>,
}

#[derive(Debug, Serialize, PartialEq, Eq)]
pub struct Reference {
    pub kind: String,
    pub target: String,
}

pub struct SourcePage {
    pub bytes: Vec<u8>,
    pub properties: BTreeMap<String, String>,
    pub blocks: Vec<SourceBlock>,
    pub preamble_end: usize,
    /// Dormant metadata-editor view; the default parser returns None and puts
    /// non-property leading text in blocks[0].
    pub pre_block: Option<String>,
    pub(crate) page_property_spans: Vec<std::ops::Range<usize>>,
    pub(crate) pre_block_spans: Vec<std::ops::Range<usize>>,
}

pub(crate) fn property(line: &str) -> Option<(String, String)> {
    let (key, value) = line.trim().split_once("::")?;
    if key.is_empty()
        || !key
            .chars()
            .all(|c| c.is_alphanumeric() || matches!(c, '-' | '_'))
    {
        return None;
    }
    Some((key.to_lowercase(), value.trim().to_owned()))
}

/// Logseq's page alias property accepts comma-separated names and page links.
/// A comma inside [[brackets]] belongs to that page name.
pub fn aliases(value: &str) -> Vec<String> {
    let mut result = Vec::new();
    for part in alias_parts(value) {
        push_alias(&mut result, part);
    }
    result
}

// Keep raw tokens available to header editing, including spelling and spacing.
pub(crate) fn alias_parts(value: &str) -> Vec<&str> {
    let mut result = Vec::new();
    let mut start = 0;
    let mut bracketed = false;
    let mut at = 0;
    while at < value.len() {
        let tail = &value[at..];
        if tail.starts_with("[[") {
            bracketed = true;
            at += 2;
        } else if bracketed && tail.starts_with("]]") {
            bracketed = false;
            at += 2;
        } else if !bracketed && tail.starts_with(',') {
            result.push(&value[start..at]);
            at += 1;
            start = at;
        } else {
            at += tail.chars().next().unwrap().len_utf8();
        }
    }
    result.push(&value[start..]);
    result
}

fn push_alias(result: &mut Vec<String>, part: &str) {
    let part = part.trim();
    let name = part
        .strip_prefix("[[")
        .and_then(|s| s.strip_suffix("]]"))
        .unwrap_or(part)
        .trim();
    if !name.is_empty() {
        result.push(name.to_owned());
    }
}

fn bullet(line: &str) -> Option<(usize, usize)> {
    let mut columns = 0;
    let mut at = 0;
    for byte in line.bytes() {
        match byte {
            b'\t' => columns += 2,
            b' ' => columns += 1,
            _ => break,
        }
        at += 1;
    }
    let rest = &line[at..];
    if rest == "-" {
        return Some((columns / 2, at + 1));
    }
    rest.starts_with("- ").then_some((columns / 2, at + 2))
}

/// A continuation line's indentation, the block's own indent plus two spaces as
/// Logseq writes it, is file layout rather than text: the editor's view already
/// strips exactly that prefix, so the staged text does too (a nested block's
/// second line rendered a tab deep, reported 2026-10-21). Deeper or ragged
/// lines keep whatever remains; the file bytes are untouched.
fn without_continuation_indent(text: &str, indent: &str) -> String {
    let continuation = format!("{indent}  ");
    let mut out = String::with_capacity(text.len());
    let mut rest = text;
    while let Some(newline) = rest.find('\n') {
        out.push_str(&rest[..=newline]);
        rest = &rest[newline + 1..];
        if let Some(stripped) = rest.strip_prefix(&continuation) {
            rest = stripped;
        }
    }
    out.push_str(rest);
    out
}

pub(crate) fn fence(line: &str) -> Option<(char, usize)> {
    let line = line.trim_start();
    let first = line.chars().next()?;
    if !matches!(first, '`' | '~') {
        return None;
    }
    let length = line.chars().take_while(|&c| c == first).count();
    (length >= 3).then_some((first, length))
}

/// Fenced-code state across the lines of one text, fed every line in order.
/// `code` says whether a line is code rather than prose: a fence marker
/// (opening, closing, or a shorter marker inside a longer fence) or any line
/// while a fence is open. A fence closes only on a marker of its own kind at
/// least as long, with nothing else on the line.
#[derive(Default)]
pub(crate) struct Fences(Option<(char, usize)>);
impl Fences {
    pub(crate) fn code(&mut self, line: &str) -> bool {
        let Some((kind, length)) = fence(line) else {
            return self.0.is_some();
        };
        match self.0 {
            None => self.0 = Some((kind, length)),
            Some((open, count))
                if open == kind && length >= count && line.trim().chars().all(|c| c == kind) =>
            {
                self.0 = None
            }
            _ => {}
        }
        true
    }
    pub(crate) fn open(&self) -> bool {
        self.0.is_some()
    }
}

/// Whether line `line` (0-based) of an editor's text is code: a fence marker or
/// inside an open fence. The shell asks before treating Tab as an outline move.
pub fn in_fence(text: &str, line: usize) -> bool {
    let mut fences = Fences::default();
    text.split('\n')
        .take(line + 1)
        .map(|l| fences.code(l))
        .last()
        .unwrap_or(false)
}

/// Extract references outside fenced/inline code and escaped syntax. Targets are
/// normalized for the read index; raw spellings stay in original source bytes.
pub fn references(text: &str) -> Vec<Reference> {
    let mut out = Vec::new();
    let mut fences = Fences::default();
    for line in text.lines() {
        if fences.code(line) {
            continue;
        }
        let mut at = 0;
        let mut ticks = 0;
        while at < line.len() {
            let tail = &line[at..];
            let c = tail.chars().next().unwrap();
            if c == '\\' {
                at += 1;
                if at < line.len() {
                    at += line[at..].chars().next().unwrap().len_utf8();
                }
                continue;
            }
            if c == '`' {
                let count = tail.chars().take_while(|&c| c == '`').count();
                if ticks == 0 {
                    ticks = count;
                } else if ticks == count {
                    ticks = 0;
                }
                at += count;
                continue;
            }
            if ticks != 0 {
                at += c.len_utf8();
                continue;
            }
            let pair = if tail.starts_with("[[") {
                Some(("page", "]]"))
            } else if tail.starts_with("((") {
                Some(("block", "))"))
            } else {
                None
            };
            if let Some((kind, closing)) = pair
                && let Some(end) = tail[2..].find(closing)
            {
                let target = tail[2..2 + end].trim();
                if !target.is_empty() && (kind != "block" || uuid::Uuid::parse_str(target).is_ok())
                {
                    out.push(Reference {
                        kind: kind.into(),
                        target: target.to_lowercase(),
                    });
                }
                at += end + 4;
                continue;
            }
            if c == '#'
                && !tail.starts_with("#[[")
                && (at == 0
                    || line[..at]
                        .chars()
                        .next_back()
                        .is_some_and(|c| c.is_whitespace() || matches!(c, '(' | '[')))
            {
                let tag: String = tail[1..]
                    .chars()
                    .take_while(|c| c.is_alphanumeric() || matches!(c, '_' | '-' | '/'))
                    .collect();
                if !tag.is_empty() {
                    at += tag.len() + 1;
                    out.push(Reference {
                        kind: "page".into(),
                        target: tag.to_lowercase(),
                    });
                    continue;
                }
            }
            at += c.len_utf8();
        }
    }
    out.sort_by(|a, b| (&a.kind, &a.target).cmp(&(&b.kind, &b.target)));
    out.dedup();
    out
}

impl SourcePage {
    pub fn parse(bytes: Vec<u8>) -> Result<Self> {
        Self::parse_inner(bytes, true, false)
    }
    /// An active editor must be able to correct a temporarily incomplete UUID
    /// or property. Drafts use the same spans, but only strict parse may project.
    pub(crate) fn parse_draft(bytes: Vec<u8>) -> Result<Self> {
        Self::parse_inner(bytes, false, false)
    }
    /// Explicit raw preamble view for the dormant metadata editor and header
    /// utilities. The normal reading projection always uses parse().
    pub(crate) fn parse_pre_block(bytes: Vec<u8>) -> Result<Self> {
        Self::parse_inner(bytes, true, true)
    }
    pub(crate) fn parse_pre_block_draft(bytes: Vec<u8>) -> Result<Self> {
        Self::parse_inner(bytes, false, true)
    }
    /// Raw metadata-editor region, including properties and blank lines. A BOM
    /// belongs to the file, not the editable text. Works with either projection:
    /// the default parser's synthetic bare first block is part of this region.
    pub(crate) fn raw_pre_block_span(&self) -> std::ops::Range<usize> {
        let start = if self.bytes.starts_with("\u{feff}".as_bytes()) {
            3
        } else {
            0
        };
        let end = self
            .blocks
            .iter()
            .find(|b| !b.bare)
            .map_or(self.bytes.len(), |b| b.start);
        start..end
    }
    fn parse_inner(bytes: Vec<u8>, strict: bool, legacy: bool) -> Result<Self> {
        let source = std::str::from_utf8(&bytes)?;
        let mut starts = Vec::new();
        let mut fences = Fences::default();
        let mut offset = 0;
        for raw_line in source.split_inclusive('\n') {
            let raw = raw_line.trim_end_matches(['\r', '\n']);
            let (line, bom) = if offset == 0 {
                raw.strip_prefix('\u{feff}')
                    .map(|s| (s, 3))
                    .unwrap_or((raw, 0))
            } else {
                (raw, 0)
            };
            let block = if fences.open() { None } else { bullet(line) };
            let content = if let Some((depth, start)) = block {
                let indent = line.len() - line.trim_start_matches([' ', '\t']).len();
                starts.push((offset + bom, offset + bom + start, depth, &line[..indent]));
                &line[start..]
            } else {
                line
            };
            fences.code(content);
            offset += raw_line.len();
        }
        let mut preamble_end = starts.first().map(|s| s.0).unwrap_or(bytes.len());
        let mut properties = BTreeMap::new();
        let mut page_property_spans = Vec::new();
        let mut pre_block = String::new();
        let mut pre_block_spans: Vec<std::ops::Range<usize>> = Vec::new();
        let mut preamble_offset = source.len() - source.trim_start_matches('\u{feff}').len();
        let mut preamble_fences = Fences::default();
        for raw in source[..preamble_end]
            .trim_start_matches('\u{feff}')
            .split_inclusive('\n')
        {
            let span = preamble_offset..preamble_offset + raw.len();
            preamble_offset += raw.len();
            let mut keep_span = || {
                if let Some(last) = pre_block_spans.last_mut()
                    && last.end == span.start
                {
                    last.end = span.end;
                } else {
                    pre_block_spans.push(span.clone());
                }
            };
            let line = raw.trim_end_matches(['\r', '\n']);
            let code = preamble_fences.code(line);
            if !code && let Some((key, value)) = property(line) {
                properties.insert(key, value);
                page_property_spans.push(span);
            } else {
                pre_block.push_str(raw);
                keep_span();
            }
        }
        let mut skip = pre_block.len() - pre_block.trim_start_matches(['\r', '\n']).len();
        let pre_block = pre_block.trim_matches(['\r', '\n']);
        // An open editor must still see spaces after erasing/retyping its
        // content, even though a whitespace-only page has no reading row.
        let mut remaining = pre_block.len();
        let mut pre_block = (!pre_block.trim().is_empty()).then(|| pre_block.to_owned());
        pre_block_spans = pre_block_spans
            .into_iter()
            .filter_map(|span| {
                let skipped = skip.min(span.len());
                skip -= skipped;
                let start = span.start + skipped;
                let length = remaining.min(span.end - start);
                remaining -= length;
                (length > 0).then_some(start..start + length)
            })
            .collect();
        let mut blocks = Vec::new();
        for (index, &(start, content, depth, indent)) in starts.iter().enumerate() {
            let end = starts.get(index + 1).map(|s| s.0).unwrap_or(bytes.len());
            let text = without_continuation_indent(
                source[content..end].trim_end_matches(['\r', '\n']),
                indent,
            );
            let mut block_properties = BTreeMap::new();
            let mut fences = Fences::default();
            for line in text.lines() {
                if !fences.code(line)
                    && let Some((key, value)) = property(line)
                    && block_properties.insert(key.clone(), value).is_some()
                    && strict
                {
                    return Err(invalid(format!(
                        "Repeated block property {key}; import needs review"
                    )));
                }
            }
            let explicit_id = block_properties
                .get("id")
                .map(|s| uuid::Uuid::parse_str(s).map(|id| id.to_string()))
                .transpose();
            let explicit_id = if strict {
                explicit_id?
            } else {
                explicit_id.unwrap_or_default()
            };
            blocks.push(SourceBlock {
                bare: false,
                start,
                end,
                depth,
                references: references(&text),
                text,
                properties: block_properties,
                explicit_id,
            });
        }
        if !legacy && let Some(text) = pre_block.take() {
            let start = pre_block_spans[0].start;
            blocks.insert(
                0,
                SourceBlock {
                    bare: true,
                    start,
                    end: preamble_end,
                    depth: 0,
                    references: references(&text),
                    text: without_continuation_indent(&text, ""),
                    properties: BTreeMap::new(),
                    explicit_id: None,
                },
            );
            preamble_end = start;
        }
        Ok(Self {
            bytes,
            properties,
            blocks,
            preamble_end,
            pre_block,
            pre_block_spans,
            page_property_spans,
        })
    }

    /// Independently reconstruct the source from the parsed coverage partition.
    /// The Markdown of blocks `first..=last` with the last one's subtree, as a
    /// clipboard wants it: re-based so the shallowest block starts at the
    /// margin, without `id::` lines (they name this page's blocks and would
    /// collide on paste). Asked 2026-10-21: copying several blocks at once.
    /// The Markdown of exactly the blocks `first..=last`, no subtree beyond
    /// `last`, for a selection that reaches into a subtree under the "Promote
    /// orphaned blocks" option (asked 2026-10-26). A block whose ancestors are
    /// not all in the range loses one level per missing ancestor, which is
    /// where the page puts it when `FileEditor::remove_rows` takes the others.
    pub fn markdown_rows(&self, first: usize, last: usize, keep_ids: bool) -> Result<String> {
        if self.blocks.first().is_some_and(|b| b.bare) {
            return Self::parse(self.repaired_bytes())?.markdown_rows(first, last, keep_ids);
        }
        let source = self.source_of(first, last)?;
        let missing = missing_ancestors(&self.blocks, |o| o < first);
        let rows = (first..=last).map(|i| {
            let block = &self.blocks[i];
            let indent = indent_of(&source[block.start..]);
            let strip = indent
                .chars()
                .take(unit_chars(indent, block.depth) * missing[i])
                .collect();
            (block.start..block.end, strip)
        });
        Ok(emit_rows(source, rows, keep_ids))
    }
    /// The Markdown of blocks `first..=last` with their subtrees, re-based to
    /// the shallowest block. `id::` lines go unless `keep_ids`: a copy must not
    /// duplicate ids on paste, while a cut moves the only copy.
    pub fn markdown_of(&self, first: usize, last: usize, keep_ids: bool) -> Result<String> {
        if self.blocks.first().is_some_and(|b| b.bare) {
            return Self::parse(self.repaired_bytes())?.markdown_of(first, last, keep_ids);
        }
        let source = self.source_of(first, last)?;
        let end = self.blocks[self.subtree_last(last)].end;
        let shallowest = self.blocks[first..=last]
            .iter()
            .min_by_key(|b| b.depth)
            .expect("a non-empty range");
        let base = indent_of(&source[shallowest.start..]).to_owned();
        let span = self.blocks[first].start..end;
        Ok(emit_rows(source, std::iter::once((span, base)), keep_ids))
    }
    /// The page text, once `first..=last` is a valid block range.
    fn source_of(&self, first: usize, last: usize) -> Result<&str> {
        if first > last || last >= self.blocks.len() {
            return Err(invalid("Invalid block range"));
        }
        std::str::from_utf8(&self.bytes).map_err(|_| invalid("Page is not UTF-8"))
    }
    /// The ordinal of the last block in `ordinal`'s subtree: itself when it
    /// has no children.
    pub fn subtree_last(&self, ordinal: usize) -> usize {
        let depth = self.blocks[ordinal].depth;
        (ordinal + 1..self.blocks.len())
            .take_while(|&i| self.blocks[i].depth > depth)
            .last()
            .unwrap_or(ordinal)
    }
    /// A save/clipboard representation. Coverage and reads keep the original bytes.
    pub(crate) fn repaired_bytes(&self) -> Vec<u8> {
        let Some(first) = self.blocks.first().filter(|b| b.bare) else {
            return self.bytes.clone();
        };
        let mut out = self.bytes[..first.start].to_vec();
        // Page properties interleaved with bare text still belong to the header.
        // Move only those lines, retaining their exact spelling and terminators.
        for span in &self.page_property_spans {
            if span.start >= first.start {
                out.extend_from_slice(&self.bytes[span.clone()]);
                if !out.ends_with(b"\n") {
                    out.extend_from_slice(if self.bytes.windows(2).any(|s| s == b"\r\n") {
                        b"\r\n"
                    } else {
                        b"\n"
                    });
                }
            }
        }
        out.extend_from_slice(b"- ");
        let mut at = first.start;
        for span in &self.page_property_spans {
            if span.start >= first.start {
                out.extend_from_slice(&self.bytes[at..span.start]);
                at = span.end;
            }
        }
        out.extend_from_slice(&self.bytes[at..]);
        out
    }
    pub fn covered_bytes(&self) -> Vec<u8> {
        let mut result = self.bytes[..self.preamble_end].to_vec();
        for block in &self.blocks {
            result.extend_from_slice(&self.bytes[block.start..block.end]);
        }
        result
    }
}

/// The leading spaces and tabs of `text`.
pub(crate) fn indent_of(text: &str) -> &str {
    &text[..text.len() - text.trim_start_matches([' ', '\t']).len()]
}

/// The lines of each `(span, strip)` of `source` in turn, with `strip` (a
/// block's lost indentation) taken off the front of every line and `id::`
/// lines dropped unless `keep_ids`. Fenced code is copied as it is.
fn emit_rows(
    source: &str,
    spans: impl Iterator<Item = (std::ops::Range<usize>, String)>,
    keep_ids: bool,
) -> String {
    let mut out = String::new();
    let mut fences = Fences::default();
    for (span, strip) in spans {
        for raw_line in source[span].split_inclusive('\n') {
            let line = raw_line.trim_end_matches(['\r', '\n']).trim_start();
            let content = line
                .strip_prefix("- ")
                .or_else(|| line.strip_prefix('-'))
                .unwrap_or(line);
            if !fences.code(content)
                && !keep_ids
                && property(content).is_some_and(|(key, _)| key == "id")
            {
                continue;
            }
            out.push_str(raw_line.strip_prefix(strip.as_str()).unwrap_or(raw_line));
        }
    }
    if !out.ends_with('\n') {
        out.push('\n');
    }
    out
}

/// How many of each block's ancestors satisfy `lost` (by ordinal): the levels
/// it drops when those ancestors go. Shared by `markdown_rows` and the editor.
pub fn missing_ancestors(blocks: &[SourceBlock], lost: impl Fn(usize) -> bool) -> Vec<usize> {
    let mut stack: Vec<(usize, usize)> = Vec::new();
    let mut missing = vec![0usize; blocks.len()];
    for (i, b) in blocks.iter().enumerate() {
        while stack.last().is_some_and(|&(_, d)| d >= b.depth) {
            stack.pop();
        }
        missing[i] = stack.iter().filter(|&&(o, _)| lost(o)).count();
        stack.push((i, b.depth));
    }
    missing
}

/// Characters per indentation level of a block whose leading whitespace is
/// `indent` at `depth`; 0 for a top-level block.
pub fn unit_chars(indent: &str, depth: usize) -> usize {
    if depth == 0 {
        0
    } else {
        indent.chars().count() / depth
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    // By hand: line 0 opens, 1 is inside, 2 closes (a marker is code), 3 is
    // prose again; a ~~~ fence is not closed by ```; a longer opener is not
    // closed by a shorter marker; a line past the end is not code.
    #[test]
    fn in_fence_follows_the_caret_line() {
        let text = "```\ncode\n```\nprose";
        assert_eq!((0..4).map(|l| in_fence(text, l)).collect::<Vec<_>>(), [true, true, true, false]);
        assert!(in_fence("~~~\n```\nstill", 2));
        assert!(in_fence("````\n```\nstill", 2));
        assert!(!in_fence("```\n```\nafter", 2));
        assert!(!in_fence("plain\ntext", 5));
    }
    #[test]
    fn markdown_rows_takes_exactly_the_rows_and_promotes_their_orphans() {
        // Ordinals: Parent 0, Cloth 1, Rope 2, Hemp 3, Twine 4, Candles 5, After 6.
        let p = SourcePage::parse(
            b"- Parent\n\t- Cloth\n\t- Rope\n\t\t- Hemp\n\t\t- Twine\n\t- Candles\n- After\n"
                .to_vec(),
        )
        .unwrap();
        assert_eq!(p.markdown_rows(2, 3, false).unwrap(), "- Rope\n\t- Hemp\n"); // not Twine
        assert_eq!(
            p.markdown_rows(0, 2, false).unwrap(),
            "- Parent\n\t- Cloth\n\t- Rope\n"
        );
        // Hemp and Twine lose Parent and Rope; Candles loses Parent.
        assert_eq!(
            p.markdown_rows(3, 5, false).unwrap(),
            "- Hemp\n- Twine\n- Candles\n"
        );
        assert_eq!(
            p.markdown_rows(5, 6, false).unwrap(),
            "- Candles\n- After\n"
        );
        assert!(p.markdown_rows(3, 2, false).is_err());
    }
    #[test]
    fn markdown_of_a_run_rebases_it_and_drops_id_lines() {
        // Ordinals: Parent 0, Cloth 1, Rope 2, Hemp 3, Candles 4, After 5.
        let bytes = "- Parent\n\t- Cloth\n\t- Rope\n\t  id:: 6987e31a-b962-425a-ad5d-35200975c732\n\t\t- Hemp\n\t- Candles\n- After\n"
            .as_bytes()
            .to_vec();
        let p = SourcePage::parse(bytes).unwrap();
        assert_eq!(
            p.markdown_of(1, 4, false).unwrap(),
            "- Cloth\n- Rope\n\t- Hemp\n- Candles\n"
        );
        assert_eq!(p.markdown_of(2, 2, false).unwrap(), "- Rope\n\t- Hemp\n");
        assert_eq!(
            p.markdown_of(0, 0, false).unwrap(),
            "- Parent\n\t- Cloth\n\t- Rope\n\t\t- Hemp\n\t- Candles\n"
        );
        assert!(p.markdown_of(3, 1, false).is_err());
        // A cut keeps the id line: the source goes away with it.
        assert_eq!(
            p.markdown_of(2, 2, true).unwrap(),
            "- Rope\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n\t- Hemp\n"
        );
    }
    #[test]
    fn continuation_indent_is_layout_not_text() {
        // Reported 2026-10-21: "High Harper (50 Renown)" + Shift+Enter in a nested
        // block rendered its second line a tab and two spaces deep.
        let bytes = "- Top\n  second of top\n\t- Child\n\t  second of child\n\t  \tcode-ish keeps its extra tab\n\t  id:: 6987e31a-b962-425a-ad5d-35200975c732\n- Ragged\nno indent at all\n    four spaces\r\n  crlf line\r\n"
            .as_bytes()
            .to_vec();
        let p = SourcePage::parse(bytes.clone()).unwrap();
        assert_eq!(p.covered_bytes(), bytes, "file bytes are not the text");
        let texts: Vec<&str> = p.blocks.iter().map(|b| b.text.as_str()).collect();
        assert_eq!(
            texts,
            [
                "Top\nsecond of top",
                "Child\nsecond of child\n\tcode-ish keeps its extra tab\nid:: 6987e31a-b962-425a-ad5d-35200975c732",
                // Four spaces under a top-level block: the two of the continuation go,
                // the two that make it deeper stay, as in the editor.
                "Ragged\nno indent at all\n  four spaces\r\ncrlf line",
            ]
        );
        assert_eq!(
            p.blocks[1].explicit_id.as_deref(),
            Some("6987e31a-b962-425a-ad5d-35200975c732")
        );
        // The same prefix the editor strips: `indent + "  "`, once per line.
        assert_eq!(
            without_continuation_indent("a\n  b\n    c", ""),
            "a\nb\n  c"
        );
        assert_eq!(
            without_continuation_indent("a\n\t  b\n  c", "\t"),
            "a\nb\n  c"
        );
    }
    #[test]
    fn coverage_preserves_bom_crlf_unknown_properties_unicode_and_no_final_newline() {
        let bytes = "\u{feff}title:: 名\r\nunknown:: keep\r\n- A猫\r\n  custom:: value\r\n\t- B🙂\r\n\t  id:: 6987e31a-b962-425a-ad5d-35200975c732\r\n-".as_bytes().to_vec();
        let p = SourcePage::parse(bytes.clone()).unwrap();
        assert_eq!(p.covered_bytes(), bytes);
        assert_eq!(p.properties["title"], "名");
        assert_eq!(p.blocks.len(), 3);
        assert_eq!(p.blocks[1].depth, 1);
        assert_eq!(
            p.blocks[1].explicit_id.as_deref(),
            Some("6987e31a-b962-425a-ad5d-35200975c732")
        );
        assert_eq!(p.blocks[0].properties["custom"], "value");
        assert!(p.blocks[2].text.is_empty());
    }
    #[test]
    fn fenced_bullets_properties_and_links_are_literal() {
        let p = SourcePage::parse(b"- ```md\n  - fake\n  id:: invalid\n  [[Hidden]]\n  ```\n\t- real #Tag [[Page]] `[[Ignored]]` \\[[Escaped]]\n- ~~~~\n  ```\n  - fake2\n  ~~~~\n- final".to_vec()).unwrap();
        assert_eq!(p.blocks.len(), 4);
        assert!(p.blocks[0].properties.is_empty());
        assert!(p.blocks[0].references.is_empty());
        assert_eq!(
            p.blocks[1].references,
            vec![
                Reference {
                    kind: "page".into(),
                    target: "page".into()
                },
                Reference {
                    kind: "page".into(),
                    target: "tag".into()
                }
            ]
        );
        assert!(p.blocks[2].references.is_empty());
        assert_eq!(p.blocks[3].text, "final");
    }
    #[test]
    fn empty_prose_only_embeds_and_bad_uuid() {
        for bytes in [b"".to_vec(), b"title:: Property only".to_vec()] {
            let p = SourcePage::parse(bytes.clone()).unwrap();
            assert!(p.blocks.is_empty());
            assert_eq!(p.covered_bytes(), bytes);
        }
        let p = SourcePage::parse(b"- {{embed ((6987e31a-b962-425a-ad5d-35200975c732))}} #[[The Wise]]\n- id:: not-a-uuid".to_vec());
        assert!(p.is_err());
        assert_eq!(
            references("{{embed ((6987e31a-b962-425a-ad5d-35200975c732))}} #[[The Wise]]").len(),
            2
        );
    }

    #[test]
    fn alias_names_keep_commas_inside_page_links() {
        assert_eq!(
            aliases(" The Wise, [[Wizards, Inc.]], , [[名 前]] "),
            ["The Wise", "Wizards, Inc.", "名 前"]
        );
    }
    #[test]
    fn bare_tags_stop_at_periods_but_bracketed_tags_keep_them() {
        assert_eq!(
            references("Visit #Millbrook. Then #[[Millbrook 2.0]] and #Version2.0."),
            vec![
                Reference {
                    kind: "page".into(),
                    target: "millbrook".into()
                },
                Reference {
                    kind: "page".into(),
                    target: "millbrook 2.0".into()
                },
                Reference {
                    kind: "page".into(),
                    target: "version2".into()
                },
            ]
        );
    }
    #[test]
    fn pre_block_excludes_properties_without_changing_bullet_ordinals_or_bytes() {
        for (source, expected) in [
            ("title:: X\n- first\n\t- child\n", None),
            (
                "\u{feff}title:: X\r\n\r\nBare paragraph β🙂\r\nsecond line\r\n\r\n- first\r\n\t- child",
                Some("Bare paragraph β🙂\r\nsecond line"),
            ),
            (
                "title:: X\nPlain prose without bullets\n",
                Some("Plain prose without bullets"),
            ),
            ("title:: X\n\t \n- first", None),
        ] {
            let page = SourcePage::parse_pre_block(source.as_bytes().to_vec()).unwrap();
            assert_eq!(page.pre_block.as_deref(), expected);
            assert_eq!(page.properties["title"], "X");
            assert_eq!(page.covered_bytes(), source.as_bytes());
            if let Some(first) = page.blocks.first() {
                assert_eq!(first.text, "first");
                assert_eq!(first.depth, 0);
            }
        }
    }
    #[test]
    fn code_examples_in_preamble_are_not_page_properties() {
        let page = SourcePage::parse_pre_block(
            b"```md\nalias:: Not An Alias\ntitle:: Wrong\n```\ntitle:: Right\nalias:: Actual\n- text"
                .to_vec(),
        )
        .unwrap();
        assert_eq!(page.properties["title"], "Right");
        assert_eq!(page.properties["alias"], "Actual");
        assert_eq!(
            page.pre_block.as_deref(),
            Some("```md\nalias:: Not An Alias\ntitle:: Wrong\n```")
        );
    }
}
