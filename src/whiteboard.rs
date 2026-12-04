//! Read-only cards from Logseq whiteboards. Canvas geometry stays in Logseq.
use crate::{Result, invalid};
use std::borrow::Cow;

#[derive(Debug)]
pub struct Whiteboard {
    pub name: String,
    pub uuid: String,
    pub markdown: String,
    pub hidden: usize,
}

// Retain only fields used by the card projection, borrowing unescaped strings.
// In particular a multi-megabyte image :src never gets copied into this tree.
#[derive(Debug)]
enum Value<'a> {
    Map(Vec<(&'a str, Value<'a>)>),
    Seq(Vec<Value<'a>>),
    Str(Cow<'a, str>),
    Keyword(&'a str),
    Num(f64),
    Bool(bool),
    Nil,
}
impl Value<'_> {
    fn get(&self, key: &str) -> &Self {
        match self {
            Self::Map(entries) => entries
                .iter()
                .rev()
                .find(|(k, _)| *k == key)
                .map_or(&Self::Nil, |(_, v)| v),
            _ => &Self::Nil,
        }
    }
    fn text(&self) -> &str {
        match self {
            Self::Str(s) => s,
            _ => "",
        }
    }
    fn seq(&self) -> &[Self] {
        match self {
            Self::Seq(v) => v,
            _ => &[],
        }
    }
    fn number(&self) -> f64 {
        match self {
            Self::Num(n) if n.is_finite() => *n,
            _ => 0.0,
        }
    }
}
fn wanted(key: &str) -> bool {
    matches!(
        key,
        "blocks"
            | "pages"
            | "block/properties"
            | "logseq.tldraw.shape"
            | "block/original-name"
            | "block/uuid"
            | "type"
            | "blockType"
            | "pageId"
            | "collapsed"
            | "text"
            | "label"
            | "point"
            | "size"
    )
}
struct Reader<'a> {
    source: &'a str,
    at: usize,
}
impl<'a> Reader<'a> {
    fn byte(&self) -> Option<u8> {
        self.source.as_bytes().get(self.at).copied()
    }
    fn whitespace(&mut self) {
        loop {
            match self.byte() {
                Some(b) if b.is_ascii_whitespace() || b == b',' => self.at += 1,
                Some(b';') => {
                    while self.byte().is_some_and(|b| b != b'\n') {
                        self.at += 1;
                    }
                }
                _ => break,
            }
        }
    }
    fn space(&mut self, depth: usize) -> Result<()> {
        self.whitespace();
        while self.source[self.at..].starts_with("#_") {
            self.at += 2;
            self.value(depth + 1, false)?;
            self.whitespace();
        }
        Ok(())
    }
    fn token(&mut self) -> &'a str {
        let start = self.at;
        while self
            .byte()
            .is_some_and(|b| !b.is_ascii_whitespace() && !b",{}[]()\";".contains(&b))
        {
            self.at += 1;
        }
        &self.source[start..self.at]
    }
    fn string(&mut self, keep: bool) -> Result<Value<'a>> {
        self.at += 1;
        let start = self.at;
        let mut escaped = false;
        loop {
            match self.byte() {
                Some(b'"') => break,
                Some(b'\\') => {
                    escaped = true;
                    self.at += 1;
                    if self.byte().is_none() {
                        return Err(invalid("Unterminated EDN string"));
                    }
                    self.at += 1;
                }
                Some(_) => self.at += 1,
                None => return Err(invalid("Unterminated EDN string")),
            }
        }
        let raw = &self.source[start..self.at];
        self.at += 1;
        // Oversized values are ignored, including long base64 image data.
        if !keep || raw.len() > 64 * 1024 {
            return Ok(Value::Nil);
        }
        if !escaped {
            return Ok(Value::Str(Cow::Borrowed(raw)));
        }
        let mut decoded = String::with_capacity(raw.len());
        let mut chars = raw.chars();
        while let Some(c) = chars.next() {
            if c != '\\' {
                decoded.push(c);
                continue;
            }
            decoded.push(match chars.next() {
                Some('"') => '"',
                Some('\\') => '\\',
                Some('n') => '\n',
                Some('r') => '\r',
                Some('t') => '\t',
                Some('b') => '\u{8}',
                Some('f') => '\u{c}',
                Some('u') => {
                    let mut code = 0;
                    for _ in 0..4 {
                        let Some(digit) = chars.next().and_then(|c| c.to_digit(16)) else {
                            return Ok(Value::Nil);
                        };
                        code = code * 16 + digit;
                    }
                    let Some(c) = char::from_u32(code) else {
                        return Ok(Value::Nil);
                    };
                    c
                }
                _ => return Ok(Value::Nil),
            });
        }
        Ok(Value::Str(Cow::Owned(decoded)))
    }
    // Deep values are skipped iteratively rather than overflowing the call stack.
    fn skip_deep(&mut self) -> Result<Value<'a>> {
        let mut ends = Vec::new();
        loop {
            self.whitespace();
            match self.byte() {
                Some(b'"') => {
                    self.string(false)?;
                }
                Some(b @ (b'{' | b'[' | b'(')) => {
                    ends.push(match b {
                        b'{' => b'}',
                        b'[' => b']',
                        _ => b')',
                    });
                    self.at += 1;
                    continue;
                }
                Some(b @ (b'}' | b']' | b')')) => {
                    if ends.pop() != Some(b) {
                        return Err(invalid("Mismatched EDN delimiter"));
                    }
                    self.at += 1;
                }
                Some(b'#') => {
                    self.token();
                    continue;
                }
                Some(_) => {
                    if self.token().is_empty() {
                        return Err(invalid("Invalid EDN value"));
                    }
                }
                None => return Err(invalid("Incomplete EDN value")),
            }
            if ends.is_empty() {
                return Ok(Value::Nil);
            }
        }
    }
    fn value(&mut self, depth: usize, keep: bool) -> Result<Value<'a>> {
        if depth >= 128 {
            return self.skip_deep();
        }
        self.space(depth)?;
        match self.byte() {
            Some(b'"') => self.string(keep),
            Some(b'{') => {
                self.at += 1;
                let mut entries = Vec::new();
                loop {
                    self.space(depth)?;
                    if self.byte() == Some(b'}') {
                        self.at += 1;
                        break;
                    }
                    let key = self.value(depth + 1, keep)?;
                    let key = match key {
                        Value::Keyword(k) => k,
                        _ => "",
                    };
                    let value = self.value(depth + 1, keep && wanted(key))?;
                    if keep && wanted(key) {
                        entries.push((key, value));
                    }
                }
                Ok(Value::Map(entries))
            }
            Some(b @ (b'[' | b'(')) => {
                self.at += 1;
                let end = if b == b'[' { b']' } else { b')' };
                let mut values = Vec::new();
                loop {
                    self.space(depth)?;
                    if self.byte() == Some(end) {
                        self.at += 1;
                        break;
                    }
                    let value = self.value(depth + 1, keep)?;
                    if keep {
                        values.push(value);
                    }
                }
                Ok(Value::Seq(values))
            }
            Some(b'#') => {
                self.token(); // Tags (including #uuid) wrap the following value.
                self.value(depth + 1, keep)
            }
            Some(_) => {
                let token = self.token();
                if token.is_empty() {
                    return Err(invalid("Invalid EDN value"));
                }
                Ok(if !keep {
                    Value::Nil
                } else if let Some(key) = token.strip_prefix(':') {
                    Value::Keyword(key)
                } else {
                    match token {
                        "true" => Value::Bool(true),
                        "false" => Value::Bool(false),
                        _ => token.parse().map_or(Value::Nil, Value::Num),
                    }
                })
            }
            None => Err(invalid("Incomplete EDN value")),
        }
    }
}

pub fn synthesize(bytes: &[u8]) -> Result<Whiteboard> {
    let mut reader = Reader {
        source: std::str::from_utf8(bytes)?,
        at: 0,
    };
    let root = reader.value(0, true)?;
    reader.space(0)?;
    if reader.at != bytes.len()
        || !matches!(root, Value::Map(_))
        || !matches!(root.get("pages"), Value::Seq(v) if matches!(v.first(), Some(Value::Map(_))))
        || !matches!(root.get("blocks"), Value::Seq(_))
    {
        return Err(invalid("Not a Logseq whiteboard map"));
    }
    let page = &root.get("pages").seq()[0];
    let mut board = Whiteboard {
        name: page.get("block/original-name").text().to_owned(),
        uuid: page.get("block/uuid").text().to_owned(),
        markdown: String::new(),
        hidden: 0,
    };
    let mut shapes: Vec<_> = root
        .get("blocks")
        .seq()
        .iter()
        .map(|block| block.get("block/properties").get("logseq.tldraw.shape"))
        .filter(|shape| matches!(shape, Value::Map(_)))
        .collect();
    let coord =
        |shape: &Value<'_>, key, axis| shape.get(key).seq().get(axis).map_or(0.0, Value::number);
    shapes.sort_by(|a, b| {
        coord(a, "point", 1)
            .total_cmp(&coord(b, "point", 1))
            .then_with(|| coord(a, "point", 0).total_cmp(&coord(b, "point", 0)))
    });
    let mut start = 0;
    while start < shapes.len() {
        let mut end = start + 1;
        let mut bottom = coord(shapes[start], "point", 1) + coord(shapes[start], "size", 1);
        while end < shapes.len() && coord(shapes[end], "point", 1) < bottom {
            bottom = bottom.min(coord(shapes[end], "point", 1) + coord(shapes[end], "size", 1));
            end += 1;
        }
        shapes[start..end].sort_by(|a, b| coord(a, "point", 0).total_cmp(&coord(b, "point", 0)));
        for shape in &shapes[start..end] {
            let target = shape.get("pageId").text();
            let card = match shape.get("type").text() {
                "logseq-portal" if !target.is_empty() => match shape.get("blockType").text() {
                    "P" if matches!(shape.get("collapsed"), Value::Bool(true)) => {
                        Some(format!("[[{target}]]"))
                    }
                    "P" => Some(format!("{{{{embed [[{target}]]}}}}")),
                    "B" => Some(format!("{{{{embed (({target}))}}}}")),
                    _ => None,
                },
                "text" => Some(shape.get("text").text().to_owned()),
                "box" if !shape.get("label").text().trim().is_empty() => {
                    Some(shape.get("label").text().to_owned())
                }
                _ => None,
            };
            if let Some(card) = card {
                board.markdown.push_str("- ");
                board
                    .markdown
                    .push_str(&card.replace("\r\n", "\n").replace('\n', "\n  "));
                board.markdown.push('\n');
            } else {
                board.hidden += 1;
            }
        }
        start = end;
    }
    if board.hidden > 0 {
        board.markdown.push_str(&format!(
            "- {} shape(s) without a page card are not shown.\n",
            board.hidden
        ));
    }
    Ok(board)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::{archive::Archive, file_editor::FileEditor};
    use std::{
        fs,
        path::PathBuf,
        time::{Duration, Instant},
    };

    const ID: &str = "68e9b176-3244-4af8-af74-e03e3142be3d";
    fn board(name: &str, shapes: &[&str]) -> String {
        let blocks = shapes.iter().map(|shape| format!(
            "{{:block/properties {{:ls-type :whiteboard-shape :logseq.tldraw.shape {{{shape}}}}}}}"
        )).collect::<Vec<_>>().join("\n");
        format!(
            "{{:blocks ({blocks}) :pages ({{:block/original-name \"{name}\" :block/uuid #uuid \"{ID}\" :block/type \"whiteboard\"}})}}"
        )
    }
    fn markdown(shapes: &[&str]) -> String {
        synthesize(board("Board", shapes).as_bytes())
            .unwrap()
            .markdown
    }
    #[test]
    fn whiteboard_portal_p() {
        assert_eq!(
            markdown(&[r#":type "logseq-portal" :blockType "P" :pageId "Fang" :collapsed false"#]),
            "- {{embed [[Fang]]}}\n"
        );
    }
    #[test]
    fn whiteboard_portal_collapsed_p() {
        assert_eq!(
            markdown(&[r#":type "logseq-portal" :blockType "P" :pageId "Fots" :collapsed true"#]),
            "- [[Fots]]\n"
        );
    }
    #[test]
    fn whiteboard_portal_b() {
        assert_eq!(
            markdown(&[
                r#":type "logseq-portal" :blockType "B" :pageId "68e9b176-3244-4af8-af74-e03e3142be3d" :collapsed true"#
            ]),
            format!("- {{{{embed (({ID}))}}}}\n")
        );
    }
    #[test]
    fn whiteboard_text_escapes_and_newline() {
        assert_eq!(
            markdown(&[r#":type "text" :text "Café says \"hello\"\nnext \\ \u03bb\tend""#]),
            "- Café says \"hello\"\n  next \\ λ\tend\n"
        );
    }
    #[test]
    fn whiteboard_boxes() {
        assert_eq!(
            markdown(&[
                r#":type "box" :label "Party\nnotes""#,
                r#":type "box" :label """#
            ]),
            "- Party\n  notes\n- 1 shape(s) without a page card are not shown.\n"
        );
    }
    #[test]
    fn whiteboard_hidden_shapes() {
        let result = synthesize(
            board(
                "Board",
                &[
                    r#":type "line""#,
                    r#":type "image" :src "data:image/png;base64,AA==""#,
                    r#":type "youtube""#,
                    r#":type "iframe""#,
                    r#":type "highlighter""#,
                    r#":type "future""#,
                ],
            )
            .as_bytes(),
        )
        .unwrap();
        assert_eq!(result.hidden, 6);
        assert_eq!(
            result.markdown,
            "- 6 shape(s) without a page card are not shown.\n"
        );
    }
    #[test]
    fn whiteboard_revenge_reading_order() {
        // Reduced from the owner's Revenge.edn, listed in its original file order.
        assert_eq!(
            markdown(&[
                r#":type "logseq-portal" :blockType "P" :pageId "Divine Stone" :point [0 856] :size [400 142.60933942315648]"#,
                r#":type "logseq-portal" :blockType "P" :pageId "Fots" :point [480 64] :size [448 301.6093207868841]"#,
                r#":type "logseq-portal" :blockType "P" :pageId "Fang" :point [0 64] :size [448 722.6563454128309]"#,
            ]),
            "- {{embed [[Fang]]}}\n- {{embed [[Fots]]}}\n- {{embed [[Divine Stone]]}}\n"
        );
    }
    #[test]
    fn whiteboard_team_reading_order() {
        // The four y=32 portals from The Team, deliberately scrambled here.
        assert_eq!(
            markdown(&[
                r#":type "logseq-portal" :blockType "P" :pageId "Comet" :point [1024 32] :size [480 532.8281370527545]"#,
                r#":type "logseq-portal" :blockType "P" :pageId "Warren" :point [1536 32] :size [480 535.4374358421553]"#,
                r#":type "logseq-portal" :blockType "P" :pageId "Fervor" :point [512 32] :size [480 568.8280485985317]"#,
                r#":type "logseq-portal" :blockType "P" :pageId "Advocates of Chaos" :point [64 32] :size [400 244.21874074780135]"#,
            ]),
            "- {{embed [[Advocates of Chaos]]}}\n- {{embed [[Fervor]]}}\n- {{embed [[Comet]]}}\n- {{embed [[Warren]]}}\n"
        );
    }
    #[test]
    fn whiteboard_rows_use_lowest_bottom_and_strict_overlap() {
        // A ends at 100, B at 40. C at 40 starts a new row even though it overlaps A.
        assert_eq!(
            markdown(&[
                r#":type "text" :text "A" :point [100 0] :size [10 100]"#,
                r#":type "text" :text "B" :point [200 20] :size [10 20]"#,
                r#":type "text" :text "C" :point [0 40] :size [10 20]"#,
            ]),
            "- A\n- B\n- C\n"
        );
    }
    #[test]
    fn whiteboard_edn_tags_comments_and_discards() {
        let source = board("Tagged", &[r#":type "text" :text #custom "shown" :point [-1.5 2] :unused [nil true false symbol :keyword {:x (1 2)}]"#])
            .replace(":pages", "; comment\n#_ {:discarded [1 2]} :pages")
            .replace(":type \"text\"", ":type #_ \"discard\" \"text\"");
        let result = synthesize(source.as_bytes()).unwrap();
        assert_eq!(result.name, "Tagged");
        assert_eq!(result.uuid, ID);
        assert_eq!(result.markdown, "- shown\n");
    }
    #[test]
    fn whiteboard_crlf() {
        let source = board("CRLF", &[":type \"text\"\r\n:text \"one\r\ntwo\""]);
        assert_eq!(
            synthesize(source.replace("\n:pages", "\r\n:pages").as_bytes())
                .unwrap()
                .markdown,
            "- one\n  two\n"
        );
    }
    #[test]
    fn whiteboard_three_megabyte_image() {
        let shape = format!(":type \"image\" :src \"{}\"", "A".repeat(3 * 1024 * 1024));
        let source = board("Large", &[&shape, r#":type "text" :text "after image""#]);
        let start = Instant::now();
        let result = synthesize(source.as_bytes()).unwrap();
        assert!(
            start.elapsed() < Duration::from_secs(1),
            "3 MiB board took {:?}",
            start.elapsed()
        );
        assert_eq!(
            result.markdown,
            "- after image\n- 1 shape(s) without a page card are not shown.\n"
        );
    }
    #[test]
    fn whiteboard_oversized_and_deep_values_are_skipped() {
        let shape = format!(
            ":type \"box\" :label \"{}\" :unknown {}0{}",
            "x".repeat(65537),
            "[".repeat(512),
            "]".repeat(512)
        );
        assert_eq!(
            markdown(&[&shape, r#":type "text" :text "kept""#]),
            "- kept\n- 1 shape(s) without a page card are not shown.\n"
        );
    }
    #[test]
    fn whiteboard_malformed_edn_is_rejected() {
        for source in [
            "",
            "{}",
            "{:blocks () :pages ()}",
            "{:blocks () :pages (nil)}",
            "{:blocks (]}",
            "{:x \"unterminated}",
            "{:blocks () :pages ({})} trailing",
        ] {
            assert!(synthesize(source.as_bytes()).is_err(), "{source}");
        }
    }

    #[test]
    fn whiteboard_generated_shapes_keep_order_and_card_meaning() {
        let seed = uuid::Uuid::new_v4().as_u128() as u64 | 1;
        let mut state = seed;
        let mut next = || {
            state ^= state << 13;
            state ^= state >> 7;
            state ^= state << 17;
            state
        };
        for _ in 0..128 {
            let mut shapes = Vec::new();
            let mut expected = String::new();
            let mut hidden = 0;
            for row in 0..12 {
                let text = format!("card-{row}-λ");
                let (fields, card) = match next() % 6 {
                    0 => (
                        format!(
                            ":type \"logseq-portal\" :blockType \"P\" :pageId \"{text}\" :collapsed false"
                        ),
                        Some(format!("{{{{embed [[{text}]]}}}}")),
                    ),
                    1 => (
                        format!(
                            ":type \"logseq-portal\" :blockType \"P\" :pageId \"{text}\" :collapsed true"
                        ),
                        Some(format!("[[{text}]]")),
                    ),
                    2 => (
                        format!(":type \"logseq-portal\" :blockType \"B\" :pageId \"{ID}\""),
                        Some(format!("{{{{embed (({ID}))}}}}")),
                    ),
                    3 => (format!(":type \"text\" :text \"{text}\""), Some(text)),
                    4 => (format!(":type \"box\" :label \"{text}\""), Some(text)),
                    _ => (":type \"future\"".to_owned(), None),
                };
                // Nonoverlapping rows have an independently known order regardless of x.
                shapes.push(format!(
                    ":point [{} {}] :noise #tag [nil true (:unknown)] {fields} :size [40 10]",
                    next() % 500,
                    row * 100
                ));
                if let Some(card) = card {
                    expected.push_str(&format!("- {card}\n"));
                } else {
                    hidden += 1;
                }
            }
            if hidden > 0 {
                expected.push_str(&format!(
                    "- {hidden} shape(s) without a page card are not shown.\n"
                ));
            }
            for at in (1..shapes.len()).rev() {
                shapes.swap(at, next() as usize % (at + 1));
            }
            let refs: Vec<_> = shapes.iter().map(String::as_str).collect();
            assert_eq!(markdown(&refs), expected, "seed {seed}");
        }
    }

    struct Graph(PathBuf);
    impl Graph {
        fn new() -> Self {
            let root =
                std::env::temp_dir().join(format!("leyline-whiteboard-{}", uuid::Uuid::new_v4()));
            fs::create_dir_all(root.join("whiteboards")).unwrap();
            Self(root)
        }
        fn put(&self, name: &str, source: &str) {
            fs::write(self.0.join("whiteboards").join(name), source).unwrap();
        }
    }
    impl Drop for Graph {
        fn drop(&mut self) {
            fs::remove_dir_all(&self.0).unwrap();
        }
    }
    #[test]
    fn whiteboard_uuid_named_board_is_skipped() {
        let graph = Graph::new();
        graph.put("Tutorial.edn", &board(ID, &[]));
        graph.put("Keep.edn", &board("Keep", &[]));
        let archive = Archive::from_directory(&graph.0).unwrap();
        assert_eq!(
            archive
                .pages()
                .unwrap()
                .iter()
                .map(|p| p.title.as_str())
                .collect::<Vec<_>>(),
            ["Keep"]
        );
    }
    #[test]
    fn whiteboard_malformed_board_is_skipped() {
        let graph = Graph::new();
        graph.put("Bad.edn", "{:blocks (broken");
        graph.put("InvalidUtf8.edn", "");
        fs::write(graph.0.join("whiteboards/InvalidUtf8.edn"), [255]).unwrap();
        graph.put("Good.edn", &board("Good", &[]));
        let archive = Archive::from_directory(&graph.0).unwrap();
        assert_eq!(
            archive
                .pages()
                .unwrap()
                .iter()
                .map(|p| p.title.as_str())
                .collect::<Vec<_>>(),
            ["Good"]
        );
    }
    #[test]
    fn whiteboard_archive_indexes_cards_and_preserves_flag() {
        let graph = Graph::new();
        graph.put(
            "File.edn",
            &board(
                "Cards",
                &[r#":type "logseq-portal" :blockType "P" :pageId "Fang""#],
            ),
        );
        graph.put("Fallback.edn", &board("", &[]));
        fs::create_dir(graph.0.join("pages")).unwrap();
        fs::write(graph.0.join("pages/Fang.md"), "- [[Cards]]\n").unwrap();
        fs::create_dir(graph.0.join("journals")).unwrap();
        fs::write(graph.0.join("journals/2026_11_04.md"), "- day\n").unwrap();
        let db = graph.0.join("archive.sqlite");
        drop(Archive::import(&graph.0, &db).unwrap());
        let archive = Archive::open(&db).unwrap();
        let page = archive.resolve_page("Cards").unwrap();
        assert_eq!(page.path, "whiteboards/File.edn");
        assert!(page.whiteboard && !page.journal);
        assert_eq!(page.blocks, 1);
        assert_eq!(
            archive.source(&page.path).unwrap(),
            "- {{embed [[Fang]]}}\n"
        );
        assert_eq!(archive.search("Fang").unwrap()[0].page, page.path);
        assert_eq!(
            archive.backlinks("page", "Fang").unwrap()[0].page,
            page.path
        );
        assert_eq!(
            archive.backlinks("page", "Cards").unwrap()[0].page,
            "pages/Fang.md"
        );
        assert_eq!(
            archive.resolve_page("Fallback").unwrap().path,
            "whiteboards/Fallback.edn"
        );
        assert!(archive.page_aliases(&page.path).unwrap().is_empty());
        for p in archive.pages().unwrap() {
            assert_eq!(p.whiteboard, p.path.starts_with("whiteboards/"));
        }
        assert!(!archive.page("pages/Fang.md").unwrap().whiteboard);
        assert!(!archive.page("journals/2026_11_04.md").unwrap().whiteboard);
    }
    #[test]
    fn whiteboard_editing_and_index_writers_refuse() {
        let graph = Graph::new();
        let original = board("Cards", &[r#":type "text" :text "card""#]);
        graph.put("File.edn", &original);
        let path = "whiteboards/File.edn";
        let db = graph.0.join("no-editor.sqlite");
        let reason = "Whiteboards are laid out in Logseq; open a card's page to edit it";
        // Even a supplied peer must not be contacted before refusing.
        let peer = Some("127.0.0.1:1".parse().unwrap());
        assert_eq!(
            FileEditor::open(&graph.0, &db, path, 0, "", peer)
                .err()
                .unwrap()
                .to_string(),
            reason
        );
        assert_eq!(
            FileEditor::open_pre_block(&graph.0, &db, path, "", None)
                .err()
                .unwrap()
                .to_string(),
            reason
        );
        assert!(!db.exists());
        assert!(!graph.0.join("logseq").exists());
        let mut archive = Archive::from_directory(&graph.0).unwrap();
        assert!(
            archive
                .replace_page(path, b"- changed\n".to_vec(), &["id".into()])
                .is_err()
        );
        assert!(archive.remove_page(path).is_err());
        let export = graph.0.join("export");
        assert!(archive.export(&export).is_err());
        assert!(!export.exists());
        assert_eq!(fs::read_to_string(graph.0.join(path)).unwrap(), original);
    }
    #[cfg(unix)]
    #[test]
    fn whiteboard_symlinks_and_file_limits_match_markdown() {
        use std::os::unix::fs::symlink;
        let graph = Graph::new();
        let target = graph.0.join("elsewhere.edn");
        fs::write(&target, board("Elsewhere", &[])).unwrap();
        let path = graph.0.join("whiteboards/Link.edn");
        symlink(&target, &path).unwrap();
        assert!(Archive::from_directory(&graph.0).is_err());
        fs::remove_file(&path).unwrap();
        fs::File::create(&path)
            .unwrap()
            .set_len(64 * 1024 * 1024 + 1)
            .unwrap();
        assert!(Archive::from_directory(&graph.0).is_err());
        fs::remove_dir_all(graph.0.join("whiteboards")).unwrap();
        symlink(&graph.0, graph.0.join("whiteboards")).unwrap();
        assert!(Archive::from_directory(&graph.0).is_err());
    }
}
