//! Minimal source edits for block metadata; never reserialize unrelated Markdown.
use crate::{
    Result, invalid,
    markdown::{Fences, SourceBlock, property},
};

pub(crate) fn collapsed_edit(
    source: &str,
    block: &SourceBlock,
    collapsed: bool,
) -> Result<Option<(usize, usize, String)>> {
    let raw = &source[block.start..block.end];
    let desired = if collapsed { "true" } else { "false" };
    let mut offset = block.start;
    let mut fences = Fences::default();
    for (i, raw_line) in raw.split_inclusive('\n').enumerate() {
        let line = raw_line.trim_end_matches(['\r', '\n']);
        let content = if i == 0 {
            line.trim_start()
                .strip_prefix("- ")
                .or_else(|| line.trim_start().strip_prefix('-'))
                .unwrap_or(line)
        } else {
            line
        };
        if !fences.code(content) && property(content).is_some_and(|(key, _)| key == "collapsed") {
            // Logseq never writes `collapsed:: false`; expanding drops the line
            // (2026-10-20: 1133 `collapsed:: true` and no `false` across the
            // owner's graphs). A property that is the block's own first line
            // keeps its value edited instead, so the block survives.
            if !collapsed && i > 0 {
                return Ok(Some((offset, offset + raw_line.len(), String::new())));
            }
            let separator = line.find("::").unwrap() + 2;
            let value = &line[separator..];
            if value.trim() == desired {
                return Ok(None);
            }
            let start = separator + value.len() - value.trim_start().len();
            let end = start.max(line.trim_end().len());
            return Ok(Some((offset + start, offset + end, desired.into())));
        }
        offset += raw_line.len();
    }
    if !collapsed {
        return Ok(None);
    }
    if fences.open() {
        return Err(invalid(
            "Close the code fence before adding a collapsed property",
        ));
    }
    Ok(Some(append_property(source, block, "collapsed", "true")))
}

pub(crate) fn id_edit(
    source: &str,
    block: &SourceBlock,
    id: &str,
) -> Result<(usize, usize, String)> {
    // An appended property must not become literal fenced-code content.
    let mut fences = Fences::default();
    block.text.lines().for_each(|line| {
        fences.code(line);
    });
    if fences.open() {
        return Err(invalid("Close the code fence before adding an id property"));
    }
    Ok(append_property(source, block, "id", id))
}

fn append_property(
    source: &str,
    block: &SourceBlock,
    key: &str,
    value: &str,
) -> (usize, usize, String) {
    let raw = &source[block.start..block.end];
    let indent: String = raw
        .chars()
        .take_while(|c| matches!(c, ' ' | '\t'))
        .collect();
    let eol = if source.contains("\r\n") {
        "\r\n"
    } else {
        "\n"
    };
    let text = if raw.ends_with('\n') {
        format!("{indent}  {key}:: {value}{eol}")
    } else {
        format!("{eol}{indent}  {key}:: {value}")
    };
    (block.end, block.end, text)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::markdown::SourcePage;
    #[test]
    fn generated_metadata_edits_leave_surrounding_bytes_exact() {
        let mut seed = uuid::Uuid::new_v4().as_u128() as u64;
        eprintln!("collapsed metadata seed={seed}");
        for _ in 0..256 {
            seed ^= seed << 13;
            seed ^= seed >> 7;
            seed ^= seed << 17;
            let indent = ["", "  ", "\t", "\t  "][(seed & 3) as usize];
            let eol = if seed & 4 == 0 { "\n" } else { "\r\n" };
            let bom = if seed & 8 == 0 { "" } else { "\u{feff}" };
            let pre = format!(
                "{bom}{indent}- α🙂 parent{eol}{indent}  unknown:: keep{eol}{indent}  ```{eol}{indent}  collapsed:: false{eol}{indent}  ```{eol}"
            );
            let child = format!("{indent}  - childé{eol}");
            let property = format!("{indent}  collapsed:: true{eol}");
            let mut source = format!("{pre}{child}");
            let page = SourcePage::parse(source.as_bytes().to_vec()).unwrap();
            let (a, b, text) = collapsed_edit(&source, &page.blocks[0], true)
                .unwrap()
                .unwrap();
            source.replace_range(a..b, &text);
            assert_eq!(source, format!("{pre}{property}{child}"));
            let page = SourcePage::parse(source.as_bytes().to_vec()).unwrap();
            let (a, b, text) = collapsed_edit(&source, &page.blocks[0], false)
                .unwrap()
                .unwrap();
            source.replace_range(a..b, &text);
            assert_eq!(
                source,
                format!("{pre}{child}"),
                "expanding removes the line"
            );
        }
    }
    #[test]
    fn expanding_removes_a_collapsed_line_wherever_it_sits() {
        for (source, expected) in [
            (
                "- Parent\n  collapsed:: true\n  - child\n",
                "- Parent\n  - child\n",
            ),
            (
                "- Parent\r\n  CoLlApSeD::  true  \r\n  - child\r\n",
                "- Parent\r\n  - child\r\n",
            ),
            (
                "- Parent\n  a:: 1\n  collapsed:: true",
                "- Parent\n  a:: 1\n",
            ),
            (
                "- Parent\n  collapsed:: false\n  - child\n",
                "- Parent\n  - child\n",
            ),
            // The property as the block's own line is edited, not removed.
            (
                "- collapsed:: true\n  - child\n",
                "- collapsed:: false\n  - child\n",
            ),
        ] {
            let page = SourcePage::parse(source.as_bytes().to_vec()).unwrap();
            let (a, b, text) = collapsed_edit(source, &page.blocks[0], false)
                .unwrap()
                .unwrap();
            let mut edited = source.to_string();
            edited.replace_range(a..b, &text);
            assert_eq!(edited, expected, "{source:?}");
        }
        let source = "- Parent\n  - child\n";
        let page = SourcePage::parse(source.as_bytes().to_vec()).unwrap();
        assert!(
            collapsed_edit(source, &page.blocks[0], false)
                .unwrap()
                .is_none()
        );
    }
}
