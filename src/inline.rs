//! Inline markup for rendering one block without a Markdown-to-HTML step.
//! The shell maps spans straight onto text formats. Property lines are split
//! off, headings and task markers are recognised, and page references lose
//! their brackets here because rendered references show none (asked
//! 2026-10-06); the raw text stays what the editor shows.

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Kind {
    Text,
    PageRef,
    Tag,
    BlockRef,
    Link,
    Image,
    Code,
    Break,
    CodeBlock,
    /// TeX math set in the line (`$x$`, `\(x\)`); `text` is the TeX source.
    Math,
    /// TeX math displayed on a line of its own (`$$x$$`, `\[x\]`, a
    /// `\begin{env}…\end{env}` paragraph); `text` is the TeX source.
    MathBlock,
}

pub const BOLD: u8 = 1;
pub const ITALIC: u8 = 2;
pub const STRIKE: u8 = 4;
pub const MARK: u8 = 8;

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Span {
    pub kind: Kind,
    pub text: String,
    pub target: String,
    pub style: u8,
    /// Where the span sits in the raw block text, in chars: `start..end` is the
    /// whole construct (`[[Page]]`, `[text](url)`), `inner` is where the
    /// rendered `text` begins verbatim inside it (a tag's `inner` is its name,
    /// after `#` or `#[[`); `inner == end` when nothing renders verbatim (an
    /// image, a block reference). Style markers (`==`, `**`) lie between spans.
    /// A click on rendered text maps back through these (asked 2026-10-21).
    pub start: usize,
    pub inner: usize,
    pub end: usize,
}

#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct Markup {
    pub heading: u8,
    pub task: String,
    pub collapsed: bool,
    pub properties: Vec<(String, String)>,
    pub spans: Vec<Span>,
    /// Char offset just past the last body line: the caret for a click beyond
    /// the rendered text, before any property lines that follow.
    pub body_end: usize,
}

fn property(line: &str) -> Option<(String, String)> {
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

const TASKS: [&str; 8] = [
    "TODO",
    "DOING",
    "NOW",
    "LATER",
    "DONE",
    "CANCELED",
    "CANCELLED",
    "WAITING",
];

struct Scanner {
    chars: Vec<char>,
    at: usize,
    base: usize, // char offset of this line in the raw block text
    style: u8,
    buffer: String,
    buffer_start: usize, // `at` when the buffer's first char was taken
    spans: Vec<Span>,
}

impl Scanner {
    fn flush(&mut self) {
        if !self.buffer.is_empty() {
            let text = std::mem::take(&mut self.buffer);
            let start = self.base + self.buffer_start;
            self.spans.push(Span {
                kind: Kind::Text,
                text,
                target: String::new(),
                style: self.style,
                start,
                inner: start,
                end: start + self.chars[self.buffer_start..self.at].len(),
            });
        }
    }
    /// A construct spanning `at..end` on this line whose text begins at `inner`.
    fn push(&mut self, kind: Kind, text: String, target: String, inner: usize, end: usize) {
        self.flush();
        self.spans.push(Span {
            kind,
            text,
            target,
            style: self.style,
            start: self.base + self.at,
            inner: self.base + inner,
            end: self.base + end,
        });
        self.at = end;
    }
    fn starts(&self, s: &str) -> bool {
        s.chars()
            .enumerate()
            .all(|(k, c)| self.chars.get(self.at + k) == Some(&c))
    }
    /// Index just past the next `closer` on the current line, from `from`.
    fn closer(&self, from: usize, closer: &str) -> Option<usize> {
        let c: Vec<char> = closer.chars().collect();
        let mut i = from;
        while i + c.len() <= self.chars.len() {
            if self.chars[i] == '\n' {
                return None;
            }
            if self.chars[i..i + c.len()] == c[..] {
                return Some(i + c.len());
            }
            i += 1;
        }
        None
    }
    fn slice(&self, from: usize, to: usize) -> String {
        self.chars[from..to].iter().collect()
    }
    fn prev_is_boundary(&self) -> bool {
        self.at == 0 || matches!(self.chars[self.at - 1], c if c.is_whitespace() || c == '(')
    }
    fn toggle(&mut self, delim: &str, flag: u8) -> bool {
        let len = delim.chars().count();
        if self.style & flag != 0 {
            self.flush();
            self.style &= !flag;
            self.at += len;
            return true;
        }
        if self.closer(self.at + len, delim).is_some() {
            self.flush();
            self.style |= flag;
            self.at += len;
            return true;
        }
        false
    }

    fn web_scheme(&self, from: usize) -> Option<usize> {
        ["https://", "http://"].into_iter().find_map(|scheme| {
            let end = from + scheme.len();
            self.chars
                .get(from..end)
                .filter(|prefix| {
                    prefix
                        .iter()
                        .copied()
                        .zip(scheme.chars())
                        .all(|(a, b)| a.eq_ignore_ascii_case(&b))
                })
                .map(|_| end)
        })
    }

    // Explicit delimiters preserve the whole target; bare links use the usual
    // sentence punctuation heuristic. Balanced parentheses remain part of URLs.
    fn bare_web_end(&self) -> Option<usize> {
        let host = self.web_scheme(self.at)?;
        if self.at > 0
            && !self.chars[self.at - 1].is_whitespace()
            && !"([{<\"'“‘:*~=".contains(self.chars[self.at - 1])
        {
            return None;
        }
        let mut end = host;
        let (mut parens, mut brackets) = (0usize, 0usize);
        while let Some(&ch) = self.chars.get(end) {
            if ch.is_whitespace() || "<>\"'`{}“”‘’*".contains(ch) {
                break;
            }
            if (self.style & MARK != 0 && self.chars.get(end..end + 2) == Some(&['=', '=']))
                || (self.style & STRIKE != 0 && self.chars.get(end..end + 2) == Some(&['~', '~']))
            {
                break;
            }
            match ch {
                '(' => parens += 1,
                '[' => brackets += 1,
                ')' if parens == 0 => break,
                ']' if brackets == 0 => break,
                ')' => parens -= 1,
                ']' => brackets -= 1,
                _ => (),
            }
            end += 1;
        }
        while end > host && ".,;:!?".contains(self.chars[end - 1]) {
            end -= 1;
        }
        (end > host && !"/?:#".contains(self.chars[host])).then_some(end)
    }

    fn explicit_web(&self, from: usize, to: usize) -> bool {
        self.web_scheme(from).is_some_and(|host| {
            host < to
                && !"/?:#".contains(self.chars[host])
                && self.chars[from..to]
                    .iter()
                    .all(|ch| !ch.is_whitespace() && !ch.is_control())
        })
    }
    /// A TeX fragment opening at `at`: (kind, content start, content end,
    /// construct end). The delimiters and their conditions are Logseq's, so a
    /// graph reads the same in both programs (mldoc `latex_fragment`): `$$…$$`
    /// with no `$` between; `$…$` with no `$` between, not opening on a space
    /// and not closing after a space or an opening bracket, which is what keeps
    /// "$5 and $10" prose; `\(…\)` and `\[…\]`. Two differences. Logseq
    /// accepts empty content and draws nothing; here it stays text, since an
    /// invisible construct could not be clicked to edit it. And a backslash
    /// takes the next character with it, as in TeX, so `$\text{\$5}$` is one
    /// formula; Logseq ends it at the escaped dollar and shows the pieces.
    fn math(&self) -> Option<(Kind, usize, usize, usize)> {
        let at = self.at;
        let dollar = |from: usize| {
            let mut i = from;
            while i < self.chars.len() {
                match self.chars[i] {
                    '\\' => i += 2,
                    '$' => return Some(i),
                    _ => i += 1,
                }
            }
            None
        };
        let (kind, from, to, end) = match (self.chars[at], *self.chars.get(at + 1)?) {
            ('$', '$') => {
                let to = dollar(at + 2)?;
                (self.chars.get(to + 1) == Some(&'$')).then_some(())?;
                (Kind::MathBlock, at + 2, to, to + 2)
            }
            ('$', ' ') => return None,
            ('$', _) => {
                let to = dollar(at + 1)?;
                if to > at + 2 && " ([{".contains(self.chars[to - 1]) {
                    return None;
                }
                (Kind::Math, at + 1, to, to + 1)
            }
            ('\\', '(') => {
                let end = self.closer(at + 2, "\\)")?;
                (Kind::Math, at + 2, end - 2, end)
            }
            ('\\', '[') => {
                let end = self.closer(at + 2, "\\]")?;
                (Kind::MathBlock, at + 2, end - 2, end)
            }
            _ => return None,
        };
        self.chars[from..to]
            .iter()
            .any(|c| !c.is_whitespace())
            .then_some((kind, from, to, end))
    }

    fn run(&mut self) {
        while self.at < self.chars.len() {
            let c = self.chars[self.at];
            if c == '`'
                && let Some(end) = self.closer(self.at + 1, "`")
            {
                let code = self.slice(self.at + 1, end - 1);
                self.push(Kind::Code, code, String::new(), self.at + 1, end);
                continue;
            }
            // `\$` is a dollar sign and opens nothing, as in Logseq: the way to
            // write "\$5-\$10". The backslash is markup and lies between spans.
            // `\\` is taken as a pair so its second half escapes nothing; both
            // show, unlike Logseq, which would also eat one from `\\server`.
            if c == '\\'
                && let Some(&next @ ('$' | '\\')) = self.chars.get(self.at + 1)
            {
                if next == '$' {
                    self.flush();
                    self.at += 1;
                }
                for _ in 0..if next == '$' { 1 } else { 2 } {
                    if self.buffer.is_empty() {
                        self.buffer_start = self.at;
                    }
                    self.buffer.push(self.chars[self.at]);
                    self.at += 1;
                }
                continue;
            }
            if matches!(c, '$' | '\\')
                && let Some((kind, from, to, end)) = self.math()
            {
                self.push(kind, self.slice(from, to), String::new(), from, end);
                continue;
            }
            if self.starts("![")
                && let Some((alt, src, end)) = self.link_parts(self.at + 1)
            {
                let end = self.image_attributes_end(end);
                self.push(Kind::Image, alt, src, end, end);
                continue;
            }
            if self.starts("#[[")
                && let Some(end) = self.closer(self.at + 3, "]]")
            {
                let name = self.slice(self.at + 3, end - 2);
                self.push(Kind::Tag, name.clone(), name, self.at + 3, end);
                continue;
            }
            if self.starts("[[")
                && let Some(end) = self.closer(self.at + 2, "]]")
            {
                let name = self.slice(self.at + 2, end - 2);
                self.push(Kind::PageRef, name.clone(), name, self.at + 2, end);
                continue;
            }
            if self.starts("((")
                && let Some(end) = self.closer(self.at + 2, "))")
            {
                let id = self.slice(self.at + 2, end - 2);
                if id.len() == 36 && id.chars().all(|c| c.is_ascii_hexdigit() || c == '-') {
                    self.push(Kind::BlockRef, String::new(), id, end, end);
                    continue;
                }
            }
            if c == '['
                && let Some((text, url, end)) = self.link_parts(self.at)
            {
                self.push(Kind::Link, text, url, self.at + 1, end);
                continue;
            }
            if self.starts("{{video")
                && self
                    .chars
                    .get(self.at + 7)
                    .is_some_and(|c| c.is_whitespace())
                && let Some(end) = self.closer(self.at + 8, "}}")
            {
                let mut from = self.at + 7;
                let mut to = end - 2;
                while from < to && self.chars[from].is_whitespace() {
                    from += 1;
                }
                while to > from && self.chars[to - 1].is_whitespace() {
                    to -= 1;
                }
                if self.explicit_web(from, to) {
                    let url = self.slice(from, to);
                    self.push(Kind::Link, url.clone(), url, from, end);
                    continue;
                }
            }
            if c == '<'
                && let Some(end) = self.closer(self.at + 1, ">")
                && self.explicit_web(self.at + 1, end - 1)
            {
                let url = self.slice(self.at + 1, end - 1);
                self.push(Kind::Link, url.clone(), url, self.at + 1, end);
                continue;
            }
            if matches!(c, 'h' | 'H')
                && let Some(end) = self.bare_web_end()
            {
                let url = self.slice(self.at, end);
                self.push(Kind::Link, url.clone(), url, self.at, end);
                continue;
            }
            if c == '#' && self.prev_is_boundary() {
                let mut end = self.at + 1;
                while end < self.chars.len() {
                    let d = self.chars[end];
                    if d.is_whitespace() || "#[]()<>,.;:!?\"".contains(d) {
                        break;
                    }
                    end += 1;
                }
                if end > self.at + 1 {
                    let name = self.slice(self.at + 1, end);
                    self.push(Kind::Tag, name.clone(), name, self.at + 1, end);
                    continue;
                }
            }
            if self.starts("**") && self.toggle("**", BOLD) {
                continue;
            }
            if self.starts("==") && self.toggle("==", MARK) {
                continue;
            }
            if self.starts("~~") && self.toggle("~~", STRIKE) {
                continue;
            }
            if c == '*' {
                let next_space = self
                    .chars
                    .get(self.at + 1)
                    .is_none_or(|d| d.is_whitespace());
                if (self.style & ITALIC != 0 || !next_space) && self.toggle("*", ITALIC) {
                    continue;
                }
            }
            if self.buffer.is_empty() {
                self.buffer_start = self.at;
            }
            self.buffer.push(c);
            self.at += 1;
        }
        self.flush();
    }
    /// `[text](target)` starting at `open`; returns (text, target, end).
    fn link_parts(&self, open: usize) -> Option<(String, String, usize)> {
        if self.chars.get(open) != Some(&'[') {
            return None;
        }
        let close = self.closer(open + 1, "](")?;
        let mut end = close;
        let mut depth = 1;
        while end < self.chars.len() && self.chars[end] != '\n' {
            match self.chars[end] {
                '(' => depth += 1,
                ')' => depth -= 1,
                _ => (),
            }
            end += 1;
            if depth == 0 {
                break;
            }
        }
        if depth != 0 {
            return None;
        }
        let text = self.slice(open + 1, close - 2);
        let target = self.slice(close, end - 1);
        // `![alt](target "title")`: a pasted browser image keeps its origin as
        // the title (2026-10-26). The target itself never has whitespace.
        let target = match target.split_once(char::is_whitespace) {
            None => target,
            Some((src, rest)) => {
                let title = rest.trim();
                if src.is_empty()
                    || title.len() < 2
                    || !title.starts_with('"')
                    || !title.ends_with('"')
                {
                    return None;
                }
                src.to_string()
            }
        };
        Some((text, target, end))
    }

    // Logseq places display size hints immediately after the Markdown image.
    // The preview has its own bounds; leave the original source untouched.
    fn image_attributes_end(&self, from: usize) -> usize {
        if self.chars.get(from) != Some(&'{') || self.chars.get(from + 1) != Some(&':') {
            return from;
        }
        let Some(end) = self.closer(from + 2, "}") else {
            return from;
        };
        let attributes = self.slice(from + 2, end - 1);
        let attributes = attributes.trim_start();
        if attributes.starts_with("height")
            || attributes.starts_with("width")
            || attributes.contains(":height")
            || attributes.contains(":width")
        {
            end
        } else {
            from
        }
    }
}

pub fn parse(raw: &str) -> Markup {
    let mut markup = Markup::default();
    // Body lines with their char offsets in `raw`; a line keeps no "\r".
    let mut body: Vec<(usize, &str)> = Vec::new();
    let mut offset = 0;
    for (i, line) in raw.split('\n').enumerate() {
        let start = offset;
        offset += line.chars().count() + 1;
        let line = line.strip_suffix('\r').unwrap_or(line);
        if let Some((key, value)) = property(line)
            && (i > 0 || body.is_empty())
        {
            if key == "collapsed" && value == "true" {
                markup.collapsed = true;
            }
            markup.properties.push((key, value));
            continue;
        }
        body.push((start, line));
    }
    while body.len() > 1 && body.last().is_some_and(|(_, line)| line.is_empty()) {
        body.pop();
    }
    if body.is_empty() {
        body.push((0, "")); // every line was a property
    }
    let (first_start, first) = body[0];
    let mut first = first;
    let mut skip = 0;
    if let Some(rest) = first.strip_prefix('#') {
        let level = 1 + rest.chars().take_while(|c| *c == '#').count();
        if level <= 6 && first[level..].starts_with(' ') {
            markup.heading = level as u8;
            first = &first[level + 1..];
            skip += level + 1;
        }
    }
    for task in TASKS {
        if let Some(rest) = first.strip_prefix(task)
            && (rest.starts_with(' ') || rest.is_empty())
        {
            markup.task = task.to_owned();
            let trimmed = rest.trim_start();
            skip += task.len() + rest.chars().count() - trimmed.chars().count();
            first = trimmed;
            break;
        }
    }
    body[0] = (first_start + skip, first);
    markup.body_end = body
        .last()
        .map(|(start, line)| start + line.chars().count())
        .unwrap_or(0);
    markup.spans = lines(raw, &body);
    markup
}

/// Display math that opens a line, as Logseq's block-level `$$` and
/// `\begin{env}` paragraphs do: it runs to the closer wherever that is, on
/// the same line or a later one, and unlike math inside a line its content
/// may hold a `$`. `\[` is treated alike. `open` is the line that starts
/// with the opener; returns where the TeX lies and where the construct
/// ends, in chars of `raw`: (content start, content end, end, the index of
/// the closing line). The content of an environment is the whole construct,
/// since its `\begin`/`\end` are part of the TeX.
fn math_paragraph(lines: &[(usize, &str)], open: usize) -> Option<(usize, usize, usize, usize)> {
    let (base, line) = lines[open];
    let text = line.trim_start();
    let start = base + line.chars().count() - text.chars().count();
    let (opener, closer, bare) = if text.starts_with("$$") {
        ("$$".to_owned(), "$$".to_owned(), true)
    } else if text.starts_with("\\[") {
        ("\\[".to_owned(), "\\]".to_owned(), true)
    } else {
        let name = text.strip_prefix("\\begin{")?.split_once('}')?.0;
        (
            format!("\\begin{{{name}}}"),
            format!("\\end{{{name}}}"),
            false,
        )
    };
    let opened = start + opener.chars().count();
    let found = |k: usize, from_byte: usize| {
        let (base, line) = lines[k];
        let at = from_byte + line[from_byte..].find(&closer)?;
        Some(base + line[..at].chars().count())
    };
    let (close, last) = match found(open, line.len() - text.len() + opener.len()) {
        Some(close) => (close, open),
        None => (open + 1..lines.len()).find_map(|k| Some((found(k, 0)?, k)))?,
    };
    let end = close + closer.chars().count();
    Some(if bare {
        (opened, close, end, last)
    } else {
        (start, end, end, last)
    })
}

/// Fenced code is taken line by line and a display-math paragraph whole;
/// everything else goes through the scanner. Each line comes with its char
/// offset in `raw`, the block text.
fn lines(raw: &str, lines: &[(usize, &str)]) -> Vec<Span> {
    let mut spans = Vec::new();
    let mut fenced = false;
    let mut first = true;
    let scan = |spans: &mut Vec<Span>, base: usize, line: &str| {
        let mut scanner = Scanner {
            chars: line.chars().collect(),
            at: 0,
            base,
            style: 0,
            buffer: String::new(),
            buffer_start: 0,
            spans: Vec::new(),
        };
        scanner.run();
        spans.append(&mut scanner.spans);
    };
    let mut i = 0;
    while i < lines.len() {
        let (base, line) = lines[i];
        i += 1;
        if line.trim_start().starts_with("```") {
            fenced = !fenced;
            continue;
        }
        if !first {
            // The break stands on the newline that ends the previous line.
            spans.push(Span {
                kind: Kind::Break,
                text: String::new(),
                target: String::new(),
                style: 0,
                start: base - 1,
                inner: base - 1,
                end: base,
            });
        }
        first = false;
        if fenced {
            spans.push(Span {
                kind: Kind::CodeBlock,
                text: line.to_owned(),
                target: String::new(),
                style: 0,
                start: base,
                inner: base,
                end: base + line.chars().count(),
            });
            continue;
        }
        if let Some((from, to, end, last)) = math_paragraph(lines, i - 1)
            && let text = raw.chars().skip(from).take(to - from).collect::<String>()
            && !text.trim().is_empty()
        {
            let indent = &line[..line.len() - line.trim_start().len()];
            scan(&mut spans, base, indent);
            spans.push(Span {
                kind: Kind::MathBlock,
                text,
                target: String::new(),
                style: 0,
                start: base + indent.chars().count(),
                inner: from,
                end,
            });
            // What follows the closer on its line is ordinary text again.
            let (last_base, last_line) = lines[last];
            let tail: String = last_line.chars().skip(end - last_base).collect();
            scan(&mut spans, end, &tail);
            i = last + 1;
            continue;
        }
        scan(&mut spans, base, line);
    }
    if lines.len() == 1 && lines[0].1.is_empty() {
        spans.clear();
    }
    spans
}

/// First line of a block with markup removed, for previews and breadcrumbs.
/// Block references become an ellipsis; the caller resolves them if it wants.
pub fn plain(raw: &str) -> String {
    let mut out = String::new();
    for span in parse(raw).spans {
        match span.kind {
            Kind::Break => break,
            Kind::Tag => {
                out.push('#');
                out.push_str(&span.text);
            }
            Kind::BlockRef => out.push('…'),
            _ => out.push_str(&span.text),
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Every span's offsets point at its own text in the raw block; spans are
    /// in order and never overlap. Tags name their text after the `#`.
    fn offsets_hold(raw: &str) {
        let chars: Vec<char> = raw.chars().collect();
        let m = parse(raw);
        let mut previous_end = 0;
        for s in &m.spans {
            assert!(s.start <= s.inner && s.inner <= s.end, "{raw:?}: {s:?}");
            assert!(previous_end <= s.start, "{raw:?}: {s:?} overlaps");
            previous_end = s.end;
            let text: Vec<char> = s.text.chars().collect();
            match s.kind {
                Kind::Break => assert_eq!(chars[s.start], '\n', "{raw:?}: {s:?}"),
                Kind::Image | Kind::BlockRef => assert_eq!(s.inner, s.end, "{raw:?}: {s:?}"),
                _ => assert_eq!(
                    chars[s.inner..s.inner + text.len()],
                    text[..],
                    "{raw:?}: {s:?} is not at its offset"
                ),
            }
        }
        assert!(m.body_end <= chars.len());
    }

    #[test]
    fn spans_carry_their_source_offsets() {
        // The reporter's block (2026-10-21): a click between "d" and "." of
        // "overboard." landed between "b" and "o" because the rendered text is
        // shorter than the source (`#[[`, `]]`, `==` hidden).
        let raw = "#[[Hyustus Staget]] notably doesn't drink alcohol. The two men with him \
                   are apprehensive about ordering after he asks for a non-alcoholic drink, \
                   and he catches onto this. ==\"You're not on-duty, lads. Just don't go overboard.\"==";
        let m = parse(raw);
        assert_eq!(
            (
                m.spans[0].kind,
                m.spans[0].start,
                m.spans[0].inner,
                m.spans[0].end
            ),
            (Kind::Tag, 0, 3, 19)
        );
        // Counted independently with Python's str.index on the same string.
        assert_eq!(
            (m.spans[1].kind, m.spans[1].start, m.spans[1].end),
            (Kind::Text, 19, 171)
        );
        let marked = &m.spans[2];
        assert_eq!(
            (marked.kind, marked.style, marked.start, marked.end),
            (Kind::Text, MARK, 173, 225)
        );
        assert_eq!(m.spans.len(), 3);
        assert_eq!(m.body_end, 227);
        offsets_hold(raw);

        // Heading and task markers are skipped, not rendered; style markers sit between spans.
        let m = parse("## TODO Buy ==milk== now");
        assert_eq!((m.heading, m.task.as_str()), (2, "TODO"));
        let got: Vec<(usize, usize, usize)> =
            m.spans.iter().map(|s| (s.start, s.inner, s.end)).collect();
        assert_eq!(got, [(8, 8, 12), (14, 14, 18), (20, 20, 24)]);
        assert_eq!(m.body_end, 24);

        // A property line between body lines: the break stands on the newline before "second".
        let m = parse("first\nid:: abc\nsecond");
        let got: Vec<(Kind, usize, usize)> =
            m.spans.iter().map(|s| (s.kind, s.start, s.end)).collect();
        assert_eq!(
            got,
            [
                (Kind::Text, 0, 5),
                (Kind::Break, 14, 15),
                (Kind::Text, 15, 21)
            ]
        );
        assert_eq!(m.body_end, 21);

        // CRLF: the "\r" is part of the line's extent but not of its text.
        let m = parse("a\r\nb");
        let got: Vec<(Kind, usize, usize)> =
            m.spans.iter().map(|s| (s.kind, s.start, s.end)).collect();
        assert_eq!(
            got,
            [(Kind::Text, 0, 1), (Kind::Break, 2, 3), (Kind::Text, 3, 4)]
        );
        assert_eq!(m.body_end, 4);

        // Offsets count chars, not bytes.
        let m = parse("🙂 [[Página]] é");
        assert_eq!(
            (m.spans[1].start, m.spans[1].inner, m.spans[1].end),
            (2, 4, 12)
        );
        assert_eq!((m.spans[2].start, m.spans[2].end), (12, 14));

        // Nothing but properties: no body at all.
        let m = parse("id:: x");
        assert!(m.spans.is_empty());
        assert_eq!(m.body_end, 0);

        for raw in [
            "run `ls **x**` now",
            "A [dovecote](https://en.wikipedia.org/wiki/Dovecote), just southeast.",
            "![map](../assets/map.png){:height 922, :width 704} after",
            "((6987e31a-b962-425a-ad5d-35200975c732)) ref",
            "see <https://example.org/a_b?q=音楽#track> and https://youtu.be/x.",
            "{{video https://www.youtube.com/watch?v=G9aBCktC2wc}}",
            "#tag #[[two words]] **bold** *it* ~~gone~~",
            "```\nfenced **not** bold\n```\ntail",
            "| a | b |\n|---|---|\n| [[c]] | d |",
            "DONE ",
            "",
            "\n\n",
        ] {
            offsets_hold(raw);
        }
    }

    #[test]
    fn music_web_links_are_links() {
        for (raw, target) in [
            (
                "https://youtu.be/GnQyVckGZYg",
                "https://youtu.be/GnQyVckGZYg",
            ),
            (
                "{{video https://www.youtube.com/watch?v=G9aBCktC2wc}}",
                "https://www.youtube.com/watch?v=G9aBCktC2wc",
            ),
            (
                "<https://example.org/a_b?q=音楽#track>",
                "https://example.org/a_b?q=音楽#track",
            ),
        ] {
            let markup = parse(raw);
            assert_eq!(markup.spans.len(), 1, "{raw}");
            assert_eq!(markup.spans[0].kind, Kind::Link, "{raw}");
            assert_eq!(markup.spans[0].target, target);
        }
    }

    #[test]
    fn web_links_respect_delimiters_and_surrounding_punctuation() {
        for (raw, target) in [
            (
                "See (https://example.org/a_(b)).",
                "https://example.org/a_(b)",
            ),
            (
                "‘https://example.org/音楽?q=a_b&n=1#track’",
                "https://example.org/音楽?q=a_b&n=1#track",
            ),
            (
                "https://example.org/watch?v=Qw_8-j_9nNE, next",
                "https://example.org/watch?v=Qw_8-j_9nNE",
            ),
            ("<https://example.org/path?!>", "https://example.org/path?!"),
            (
                "{{video  https://example.org/path?!  }}",
                "https://example.org/path?!",
            ),
            ("HTTP://example.org/music", "HTTP://example.org/music"),
            ("http://[::1]:8000/a", "http://[::1]:8000/a"),
            (
                "[Song](https://example.org/a_(b))",
                "https://example.org/a_(b)",
            ),
        ] {
            let links: Vec<_> = parse(raw)
                .spans
                .into_iter()
                .filter(|s| s.kind == Kind::Link)
                .collect();
            assert_eq!(links.len(), 1, "{raw}");
            assert_eq!(links[0].target, target, "{raw}");
        }
    }

    #[test]
    fn bare_links_keep_the_enclosing_style() {
        for (raw, style) in [
            ("**https://example.org/path**", BOLD),
            ("*https://example.org/path*", ITALIC),
            ("==https://example.org/path==", MARK),
            ("~~https://example.org/path~~", STRIKE),
        ] {
            let spans = parse(raw).spans;
            assert_eq!(spans.len(), 1, "{raw}");
            assert_eq!(spans[0].kind, Kind::Link);
            assert_eq!(spans[0].target, "https://example.org/path");
            assert_eq!(spans[0].style, style);
        }
    }

    #[test]
    fn code_and_malformed_schemes_are_not_activated() {
        for raw in [
            "`https://example.org/a`",
            "```\nhttps://example.org/a\n```",
            "https:/youtu.be/iurN_SdEwmo",
            "https://",
            "xhttps://example.org/a",
        ] {
            assert!(
                !parse(raw).spans.iter().any(|s| s.kind == Kind::Link),
                "{raw}"
            );
        }
    }

    #[test]
    fn structured_random_web_links_preserve_the_prepared_target() {
        use std::time::{SystemTime, UNIX_EPOCH};
        let seed = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .unwrap()
            .as_nanos() as u64;
        eprintln!("inline URL generation seed: {seed}");
        let mut random = seed;
        for case in 0..1000 {
            random = random.wrapping_mul(6364136223846793005).wrapping_add(1);
            let id = format!("{:x}_-{:x}", random, random.rotate_left(17));
            let target = format!(
                "https://example.org/音楽/album_({id})?v={id}&t={}#track",
                random % 3600
            );
            let raw = match random % 5 {
                0 => format!("前に {target}. after"),
                1 => format!("See ({target}), after"),
                2 => format!("<{target}>"),
                3 => format!("{{{{video {target}}}}}"),
                _ => format!("[Song]({target})"),
            };
            let links: Vec<_> = parse(&raw)
                .spans
                .into_iter()
                .filter(|s| s.kind == Kind::Link)
                .collect();
            assert_eq!(links.len(), 1, "seed={seed} case={case} raw={raw}");
            assert_eq!(links[0].target, target, "seed={seed} case={case}");
            assert!(
                !parse(&format!("`{target}`"))
                    .spans
                    .iter()
                    .any(|s| s.kind == Kind::Link)
            );
        }
    }

    fn kinds(raw: &str) -> Vec<(Kind, String, u8)> {
        parse(raw)
            .spans
            .into_iter()
            .map(|s| (s.kind, s.text, s.style))
            .collect()
    }

    #[test]
    fn references_and_tags() {
        let m = parse("An adherent of #Tyr has moved into town at #[[Lyza Bauer]]'s prompting.");
        assert_eq!(
            m.spans
                .iter()
                .map(|s| (s.kind, s.text.as_str()))
                .collect::<Vec<_>>(),
            vec![
                (Kind::Text, "An adherent of "),
                (Kind::Tag, "Tyr"),
                (Kind::Text, " has moved into town at "),
                (Kind::Tag, "Lyza Bauer"),
                (Kind::Text, "'s prompting."),
            ]
        );
        assert_eq!(
            parse("See [[Wave Echo Cave]].").spans[1].kind,
            Kind::PageRef
        );
        assert_eq!(parse("not#atag or C# here").spans.len(), 1);
    }

    #[test]
    fn styles_toggle_only_with_a_closer() {
        assert_eq!(
            kinds("**Sister Garaele** is dead."),
            vec![
                (Kind::Text, "Sister Garaele".into(), BOLD),
                (Kind::Text, " is dead.".into(), 0)
            ]
        );
        assert_eq!(
            kinds("2 * 3 = 6"),
            vec![(Kind::Text, "2 * 3 = 6".into(), 0)]
        );
        assert_eq!(kinds("a *b* c")[1], (Kind::Text, "b".into(), ITALIC));
        assert_eq!(
            kinds("==\"Quoted\"==")[0],
            (Kind::Text, "\"Quoted\"".into(), MARK)
        );
        assert_eq!(kinds("~~gone~~ kept")[0].2, STRIKE);
    }

    #[test]
    fn links_images_code_and_block_refs() {
        let m = parse("A [dovecote](https://en.wikipedia.org/wiki/Dovecote), just southeast.");
        assert_eq!(
            m.spans[1],
            Span {
                kind: Kind::Link,
                text: "dovecote".into(),
                target: "https://en.wikipedia.org/wiki/Dovecote".into(),
                style: 0,
                start: 2,
                inner: 3,
                end: 52,
            }
        );
        let m = parse(
            "![pic.jpg](../assets/pic_1770771863116_0.png \"https://example.org/art/pic.jpg\") tail",
        );
        assert_eq!(m.spans[0].kind, Kind::Image);
        assert_eq!(m.spans[0].target, "../assets/pic_1770771863116_0.png");
        assert_eq!(m.spans[1].text, " tail");
        assert_eq!(parse("![a](x y)").spans[0].kind, Kind::Text); // no title: not an image
        let m = parse("![image.png](../assets/image_1770771863116_0.png)");
        assert_eq!(m.spans[0].kind, Kind::Image);
        assert_eq!(m.spans[0].target, "../assets/image_1770771863116_0.png");
        let m = parse("![map](../assets/map.png){:height 922, :width 704}");
        assert_eq!(m.spans.len(), 1);
        assert_eq!(m.spans[0].kind, Kind::Image);
        assert_eq!(
            parse("![map](../assets/map.png){:height 300}").spans.len(),
            1
        );
        let m = parse("((6987e31a-b962-425a-ad5d-35200975c732))");
        assert_eq!(m.spans[0].kind, Kind::BlockRef);
        assert_eq!(m.spans[0].target, "6987e31a-b962-425a-ad5d-35200975c732");
        assert_eq!(parse("((not a uuid))").spans[0].kind, Kind::Text);
        assert_eq!(
            kinds("run `ls **x**` now")[1],
            (Kind::Code, "ls **x**".into(), 0)
        );
        assert_eq!(
            parse("[[Page]] [x](a b)").spans.last().unwrap().kind,
            Kind::Text
        );
    }

    #[test]
    fn headings_tasks_properties_and_breaks() {
        let m = parse("## For #[[The Wise]]:");
        assert_eq!(m.heading, 2);
        assert_eq!(m.spans[0].text, "For ");
        let m =
            parse("#[[Millbrook Miner's Exchange]]\n\t  id:: 698bba5b-9353-4acb-bc22-90f6dc43abdb");
        assert_eq!(
            m.properties,
            vec![(
                "id".to_string(),
                "698bba5b-9353-4acb-bc22-90f6dc43abdb".to_string()
            )]
        );
        assert_eq!(m.spans.len(), 1);
        assert_eq!(m.spans[0].text, "Millbrook Miner's Exchange");
        let m = parse("Image:\n\t  collapsed:: true");
        assert!(m.collapsed);
        let m = parse("TODO buy rope\nsecond line");
        assert_eq!(m.task, "TODO");
        assert_eq!(m.spans.iter().filter(|s| s.kind == Kind::Break).count(), 1);
        assert_eq!(parse("").spans.len(), 0);
        assert_eq!(parse("#Redbrands").heading, 0);
    }

    #[test]
    fn fenced_code_is_distinct_from_inline_code() {
        let m = parse("example\n```sh\nls **x**\n```\nafter");
        let code: Vec<_> = m
            .spans
            .iter()
            .filter(|s| s.kind == Kind::CodeBlock)
            .map(|s| s.text.as_str())
            .collect();
        assert_eq!(code, vec!["ls **x**"]);
        assert!(m.spans.iter().all(|s| s.kind != Kind::Code));
        let inline = parse("`ls **x**`");
        assert_eq!(inline.spans[0].kind, Kind::Code);
        assert_eq!(inline.spans[0].text, code[0]);
        assert_eq!(m.spans.last().unwrap().text, "after");
    }

    fn text(s: &str) -> (Kind, String, u8) {
        (Kind::Text, s.to_owned(), 0)
    }
    fn math(s: &str) -> (Kind, String, u8) {
        (Kind::Math, s.to_owned(), 0)
    }
    fn display(s: &str) -> (Kind, String, u8) {
        (Kind::MathBlock, s.to_owned(), 0)
    }

    #[test]
    fn tex_fragments_follow_logseq() {
        // The example in mldoc's own source, all four delimiter pairs.
        let raw =
            r"If $a^2=b$ and \( b=2 \), then either $$ a=+\sqrt{2} $$ or \[ a=-\sqrt{2} \].";
        offsets_hold(raw);
        assert_eq!(
            kinds(raw),
            vec![
                text("If "),
                math("a^2=b"),
                text(" and "),
                math(" b=2 "),
                text(", then either "),
                display(r" a=+\sqrt{2} "),
                text(" or "),
                display(r" a=-\sqrt{2} "),
                text("."),
            ]
        );
        // Code is read first; a style around math rides on its span.
        assert_eq!(
            kinds("`$a$` and $b$"),
            vec![(Kind::Code, "$a$".into(), 0), text(" and "), math("b")]
        );
        assert_eq!(kinds("**$x$**"), vec![(Kind::Math, "x".into(), BOLD)]);
        assert_eq!(
            kinds("```\n$x$\n```"),
            vec![(Kind::CodeBlock, "$x$".into(), 0)]
        );
        assert_eq!(plain("Energy $E=mc^2$ here"), "Energy E=mc^2 here");
        // A failed `$$` leaves its first dollar as text and tries again.
        assert_eq!(kinds("$$x$"), vec![text("$"), math("x")]);
        assert_eq!(kinds("$($"), vec![math("(")]);
    }

    /// Expectations here are what mldoc 1.5.9 (Logseq's parser) answered for
    /// the same text, except where marked.
    #[test]
    fn a_backslash_makes_a_dollar_a_dollar() {
        for raw in [r"\$5-\$10", r"a \$ b $x$", r"\\$x$", r"\$", r"x\\"] {
            offsets_hold(raw);
        }
        assert_eq!(kinds(r"\$5-\$10"), vec![text("$5-"), text("$10")]);
        assert_eq!(plain(r"\$5-\$10"), "$5-$10");
        assert_eq!(
            kinds(r"a \$ b $x$"),
            vec![text("a "), text("$ b "), math("x")]
        );
        // Logseq shows one backslash here; both stay (see Scanner::run).
        assert_eq!(kinds(r"\\$x$"), vec![text(r"\\"), math("x")]);
        // Ours alone: Logseq cuts these at the escaped dollar.
        assert_eq!(kinds(r"$\text{\$5}$"), vec![math(r"\text{\$5}")]);
        assert_eq!(
            kinds(r"x $$\text{\$5}$$"),
            vec![text("x "), display(r"\text{\$5}")]
        );
        assert_eq!(kinds(r"$\$$"), vec![math(r"\$")]);
        // Opening a line, `$$` runs to the next `$$` whatever lies between.
        assert_eq!(kinds("$$ a $ b $$"), vec![display(" a $ b ")]);
        assert_eq!(
            kinds("x\n  $$ a $ b $$ tail"),
            vec![
                text("x"),
                (Kind::Break, String::new(), 0),
                text("  "),
                display(" a $ b "),
                text(" tail"),
            ]
        );
        assert_eq!(
            kinds("$$a$$ and $$b$$"),
            vec![display("a"), text(" and "), display("b")]
        );
    }

    #[test]
    fn dollars_in_prose_stay_prose() {
        for raw in [
            "$5 and $10",
            "a Qingping (≈ $20; an ESP32 ≈ $5",
            "costs $5",
            "$ x$",
            "$x $",
            "$f($",
            "$a[$",
            "$a{$",
            "$$",
            "$$$$",
            "$$ $$",
            r"\(\)",
            r"\[ \]",
            r"C:\[temp",
        ] {
            offsets_hold(raw);
            assert_eq!(kinds(raw), vec![text(raw)], "{raw:?}");
        }
        // Logseq reads this one as math too; the rule is theirs, not improved on.
        assert_eq!(kinds("$5-$10"), vec![math("5-"), text("10")]);
    }

    #[test]
    fn display_math_paragraphs_span_lines() {
        let raw = "$$\n\\frac{a}{b}\n$$";
        offsets_hold(raw);
        let m = parse(raw);
        assert_eq!(kinds(raw), vec![display("\n\\frac{a}{b}\n")]);
        assert_eq!(
            (m.spans[0].start, m.spans[0].inner, m.spans[0].end),
            (0, 2, 17)
        );

        let raw = "Euler:\n  $$e^{i\\pi}\n  + 1 = 0$$ done";
        offsets_hold(raw);
        assert_eq!(
            kinds(raw),
            vec![
                text("Euler:"),
                (Kind::Break, String::new(), 0),
                text("  "),
                display("e^{i\\pi}\n  + 1 = 0"),
                text(" done"),
            ]
        );

        let raw = "\\[\r\nx\r\n\\]";
        offsets_hold(raw);
        assert_eq!(kinds(raw), vec![display("\r\nx\r\n")]);

        // An environment keeps its \begin and \end: they are the TeX.
        let raw = "\\begin{align}\na &= b\n\\end{align}";
        offsets_hold(raw);
        assert_eq!(kinds(raw), vec![display(raw)]);
        let raw = "\\begin{equation} x \\end{equation} tail";
        offsets_hold(raw);
        assert_eq!(
            kinds(raw),
            vec![
                display("\\begin{equation} x \\end{equation}"),
                text(" tail")
            ]
        );

        // After a task keyword the paragraph still opens the block's text.
        let raw = "TODO $$\nx\n$$";
        offsets_hold(raw);
        assert_eq!(kinds(raw), vec![display("\nx\n")]);

        // Never closed: ordinary lines.
        for raw in ["$$\nx", "\\begin{align}\nx", "\\[\nx\n$$"] {
            offsets_hold(raw);
            assert!(
                parse(raw).spans.iter().all(|s| s.kind != Kind::MathBlock),
                "{raw:?}"
            );
        }
        assert_eq!(
            kinds("$$\nx"),
            vec![text("$$"), (Kind::Break, String::new(), 0), text("x")]
        );
    }

    /// Lines assembled from known pieces come back as those pieces, whatever
    /// stands next to whatever.
    #[test]
    fn structured_random_math_lines_come_back_as_their_pieces() {
        use std::time::{SystemTime, UNIX_EPOCH};
        let seed = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .unwrap()
            .as_nanos() as u64;
        eprintln!("inline math generation seed: {seed}");
        let words = ["alpha", "β ", " 数", "a b", "(x) ", "5 ", "-"];
        let tex = [
            "x",
            "a^2=b",
            r"\frac{1}{2}",
            "x_i",
            "a < b",
            "数+β",
            "f(x)",
            "*a*",
        ];
        let mut random = seed;
        let mut next = |n: usize| {
            random = random.wrapping_mul(6364136223846793005).wrapping_add(1);
            (random >> 33) as usize % n
        };
        for case in 0..2000 {
            let mut raw = String::new();
            let mut expected: Vec<(Kind, String, u8)> = Vec::new();
            for _ in 0..1 + next(6) {
                let t = tex[next(tex.len())];
                match next(6) {
                    0 => {
                        raw += &format!("${t}$");
                        expected.push(math(t));
                    }
                    1 => {
                        raw += &format!(r"\({t}\)");
                        expected.push(math(t));
                    }
                    2 => {
                        raw += &format!("$${t}$$");
                        expected.push(display(t));
                    }
                    3 => {
                        raw += &format!(r"\[{t}\]");
                        expected.push(display(t));
                    }
                    4 => {
                        raw += &format!("`{t}`");
                        expected.push((Kind::Code, t.to_owned(), 0));
                    }
                    _ => {
                        let word = words[next(words.len())];
                        raw += word;
                        match expected.last_mut() {
                            Some((Kind::Text, text, _)) => text.push_str(word),
                            _ => expected.push(text(word)),
                        }
                    }
                }
            }
            assert_eq!(kinds(&raw), expected, "seed={seed} case={case} raw={raw:?}");
            offsets_hold(&raw);
        }
    }

    #[test]
    fn plain_previews() {
        assert_eq!(
            plain(
                "[Chrono Cross: Cleft of Dimension](https://smashcustommusic.net/song/8) - calm\n\t  id:: x"
            ),
            "Chrono Cross: Cleft of Dimension - calm"
        );
        assert_eq!(
            plain("**Grol** holds #[[Gundren Rockseeker]] hostage"),
            "Grol holds #Gundren Rockseeker hostage"
        );
        assert_eq!(
            plain("Music: ((6987e31a-b962-425a-ad5d-35200975c732))\nmore"),
            "Music: …"
        );
    }
}
