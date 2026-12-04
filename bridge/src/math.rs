//! TeX math typeset for the shell. RaTeX, a Rust port of KaTeX's parser and
//! layout, turns a formula into glyphs, rules and outlines measured in em of
//! the surrounding text; the shell paints them with the KaTeX fonts embedded
//! here. Nothing on this side knows pixels or the theme's colours.

use crate::ffi::{MathItem, MathItemKind, MathLayout, MathStep};
use ratex_layout::{LayoutOptions, layout, to_display_list, validate_layout};
use ratex_types::color::Color;
use ratex_types::display_item::DisplayItem;
use ratex_types::math_style::MathStyle;
use ratex_types::path_command::PathCommand;
use std::borrow::Cow;

/// The shell typesets while it paints, and RaTeX reads all of a formula before
/// its own limits refuse the result: half a second for a megabyte of `x+`.
/// Formulas in notes are a few hundred bytes.
const MAX_SOURCE: usize = 16 * 1024;

/// What RaTeX draws when the formula names no colour. Reported to the shell
/// as 0, "the colour of the text around it", so math follows the theme.
const INK: Color = Color::BLACK;

fn argb(color: Color) -> u32 {
    if color == INK {
        return 0;
    }
    let byte = |v: f32| (v.clamp(0.0, 1.0) * 255.0).round() as u32;
    byte(color.a) << 24 | byte(color.r) << 16 | byte(color.g) << 8 | byte(color.b)
}

fn item(kind: MathItemKind, color: Color, x: f64, y: f64) -> MathItem {
    MathItem {
        kind,
        color: argb(color),
        x: x as f32,
        y: y as f32,
        width: 0.0,
        height: 0.0,
        font: String::new(),
        code: 0,
        scale: 1.0,
        dashed: false,
        filled: true,
        steps: Vec::new(),
    }
}

fn typeset(tex: &str, display: bool) -> Result<MathLayout, String> {
    if tex.len() > MAX_SOURCE {
        return Err(format!(
            "the formula is longer than {} KB",
            MAX_SOURCE / 1024
        ));
    }
    let nodes = ratex_parser::parse(tex).map_err(|e| e.message)?;
    let options = LayoutOptions {
        style: if display {
            MathStyle::Display
        } else {
            MathStyle::Text
        },
        color: INK,
        ..LayoutOptions::default()
    };
    let tree = layout(&nodes, &options);
    validate_layout(&tree)?;
    let list = to_display_list(&tree);
    let items = list
        .items
        .into_iter()
        .map(|drawn| match drawn {
            DisplayItem::GlyphPath {
                x,
                y,
                scale,
                font,
                char_code,
                color,
            } => MathItem {
                font,
                code: char_code,
                scale: scale as f32,
                ..item(MathItemKind::Glyph, color, x, y)
            },
            // A line is given by its middle; the shell fills boxes from the top.
            DisplayItem::Line {
                x,
                y,
                width,
                thickness,
                color,
                dashed,
            } => MathItem {
                width: width as f32,
                height: thickness as f32,
                dashed,
                ..item(MathItemKind::Rule, color, x, y - thickness / 2.0)
            },
            DisplayItem::Rect {
                x,
                y,
                width,
                height,
                color,
            } => MathItem {
                width: width as f32,
                height: height as f32,
                ..item(MathItemKind::Rule, color, x, y)
            },
            DisplayItem::Path {
                x,
                y,
                commands,
                fill,
                color,
            } => MathItem {
                filled: fill,
                steps: commands.into_iter().map(step).collect(),
                ..item(MathItemKind::Path, color, x, y)
            },
        })
        .collect();
    Ok(MathLayout {
        error: String::new(),
        width: list.width as f32,
        height: list.height as f32,
        depth: list.depth as f32,
        items,
    })
}

fn step(command: PathCommand) -> MathStep {
    let at = |op: u8, c: [f64; 6]| MathStep {
        op,
        x1: c[0] as f32,
        y1: c[1] as f32,
        x2: c[2] as f32,
        y2: c[3] as f32,
        x: c[4] as f32,
        y: c[5] as f32,
    };
    match command {
        PathCommand::MoveTo { x, y } => at(b'M', [0.0, 0.0, 0.0, 0.0, x, y]),
        PathCommand::LineTo { x, y } => at(b'L', [0.0, 0.0, 0.0, 0.0, x, y]),
        PathCommand::QuadTo { x1, y1, x, y } => at(b'Q', [x1, y1, 0.0, 0.0, x, y]),
        PathCommand::CubicTo {
            x1,
            y1,
            x2,
            y2,
            x,
            y,
        } => at(b'C', [x1, y1, x2, y2, x, y]),
        PathCommand::Close => at(b'Z', [0.0; 6]),
    }
}

/// A formula laid out, or why it could not be. Never panics into the shell:
/// the text comes from notes anyone may have written or synced in.
pub fn math_layout(tex: &str, display: bool) -> MathLayout {
    let result = std::panic::catch_unwind(|| typeset(tex, display))
        .unwrap_or_else(|_| Err("the typesetter failed on this formula".to_owned()));
    result.unwrap_or_else(|error| MathLayout {
        error,
        width: 0.0,
        height: 0.0,
        depth: 0.0,
        items: Vec::new(),
    })
}

/// The TrueType file of a font a glyph names ("Main-Regular", "Math-Italic");
/// empty for a name that is not a KaTeX font (RaTeX's "CJK-Regular" and the
/// like, which the shell draws with the text's own font).
pub fn math_font(name: &str) -> &'static [u8] {
    match ratex_katex_fonts::ttf_bytes(&format!("KaTeX_{name}.ttf")) {
        Some(Cow::Borrowed(bytes)) => bytes,
        _ => &[],
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn close(a: f32, b: f32) -> bool {
        (a - b).abs() < 0.001
    }

    #[test]
    fn a_letter_is_one_glyph_with_katex_metrics() {
        // KaTeX fontMetricsData, Math-Italic, U+0078: height 0.43056, width 0.57153.
        let m = math_layout("x", false);
        assert_eq!(m.error, "");
        assert_eq!(m.items.len(), 1);
        let g = &m.items[0];
        assert!(g.kind == MathItemKind::Glyph);
        assert_eq!((g.font.as_str(), g.code, g.color), ("Math-Italic", 0x78, 0));
        assert!(close(g.x, 0.0) && close(g.y, 0.43056) && close(g.scale, 1.0));
        assert!(close(m.width, 0.57153) && close(m.height, 0.43056) && close(m.depth, 0.0));
    }

    #[test]
    fn a_fraction_has_its_bar_and_grows_in_display_style() {
        let inline = math_layout(r"\frac{a}{b}", false);
        let display = math_layout(r"\frac{a}{b}", true);
        for m in [&inline, &display] {
            assert_eq!(m.error, "");
            let rules: Vec<_> = m
                .items
                .iter()
                .filter(|i| i.kind == MathItemKind::Rule)
                .collect();
            assert_eq!(rules.len(), 1);
            // KaTeX's default rule thickness is 0.04 em; the bar lies between
            // the numerator's baseline and the denominator's.
            assert!(close(rules[0].height, 0.04));
            let baselines: Vec<f32> = m
                .items
                .iter()
                .filter(|i| i.kind == MathItemKind::Glyph)
                .map(|i| i.y)
                .collect();
            assert_eq!(baselines.len(), 2);
            assert!(baselines[0] < rules[0].y && rules[0].y + rules[0].height < baselines[1]);
            assert!(m.depth > 0.0);
        }
        assert!(display.height > inline.height && display.depth > inline.depth);
    }

    #[test]
    fn a_named_colour_is_kept_and_the_default_is_the_text_colour() {
        let m = math_layout(r"x \color{red} y", false);
        let colours: Vec<u32> = m.items.iter().map(|i| i.color).collect();
        assert_eq!(colours, vec![0, 0xFFFF_0000]);
    }

    #[test]
    fn what_cannot_be_typeset_says_why() {
        for (tex, reason) in [
            (r"\frac{a}{", "end of input"),
            (r"\foo{x}", r"\foo"),
            (r"\input{/etc/passwd}", r"\input"),
        ] {
            let m = math_layout(tex, false);
            assert!(m.error.contains(reason), "{tex}: {:?}", m.error);
            assert!(m.items.is_empty());
        }
        let long = "x+".repeat(MAX_SOURCE);
        assert!(math_layout(&long, true).error.contains("longer than 16 KB"));
        // Bounded by RaTeX's own limits, well inside the length cap.
        let deep = format!("{}x{}", "{".repeat(4000), "}".repeat(4000));
        assert!(!math_layout(&deep, false).error.is_empty());
        assert!(!math_layout(r"\def\x{\x\x}\x", false).error.is_empty());
    }

    #[test]
    fn every_font_a_formula_names_is_embedded() {
        let tex = r"\mathbb{R} \mathcal{L} \mathfrak{g} \mathbf{E} \mathsf{s} \mathtt{t} \mathscr{S}
            \sum_{i=0}^{n} \int \sqrt{\frac{a}{b}} \left( \begin{pmatrix} a \\ b \\ c \\ d \end{pmatrix} \right)
            \boldsymbol{x} \textit{i} \textbf{b} \Bigg\{";
        let m = math_layout(tex, true);
        assert_eq!(m.error, "");
        let mut fonts: Vec<&str> = m
            .items
            .iter()
            .filter(|i| i.kind == MathItemKind::Glyph)
            .map(|i| i.font.as_str())
            .collect();
        fonts.sort();
        fonts.dedup();
        assert!(fonts.len() >= 10, "{fonts:?}");
        for font in fonts {
            // A TrueType file opens with the sfnt version 0x00010000.
            assert_eq!(math_font(font).get(..4), Some(&[0u8, 1, 0, 0][..]), "{font}");
        }
        assert!(math_font("CJK-Regular").is_empty());
    }
}
