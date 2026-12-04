use leyline::markdown::{SourcePage, aliases, references};
use std::time::{SystemTime, UNIX_EPOCH};

#[test]
fn structured_markdown_roundtrips_with_a_fresh_seed() {
    let seed = std::env::var("LEYLINE_FUZZ_SEED")
        .map(|s| s.parse::<u64>().expect("LEYLINE_FUZZ_SEED must be a u64"))
        .unwrap_or_else(|_| {
            SystemTime::now()
                .duration_since(UNIX_EPOCH)
                .unwrap()
                .as_nanos() as u64
        });
    eprintln!("parser roundtrip seed={seed} (replay with LEYLINE_FUZZ_SEED={seed})");
    let mut state = seed;
    let mut next = || {
        state = state.wrapping_add(0x9e3779b97f4a7c15);
        let mut n = state;
        n = (n ^ (n >> 30)).wrapping_mul(0xbf58476d1ce4e5b9);
        n = (n ^ (n >> 27)).wrapping_mul(0x94d049bb133111eb);
        n ^ (n >> 31)
    };
    let fragments = [
        "- ",
        "-",
        "  ",
        "\t",
        "    ",
        "a",
        "名",
        "🙂",
        "é",
        "\u{301}",
        "::",
        "key:: v",
        "id:: 6987e31a-b962-425a-ad5d-35200975c732",
        "id:: not-a-uuid",
        "title:: X",
        "alias:: [[A, B]], c",
        "```",
        "~~~",
        "```md",
        "`",
        "[[P]]",
        "((x))",
        "#Tag",
        "#[[T 2.0]]",
        "\\[[e]]",
        "{{embed ((6987e31a-b962-425a-ad5d-35200975c732))}}",
        " ",
        "x",
        "custom:: ",
        "collapsed:: true",
        "- ```",
        "  - fake",
    ];
    let mut accepted = 0;
    for case in 0..10_000 {
        let mut input = String::new();
        if next() % 7 == 0 {
            input.push('\u{feff}');
        }
        for _ in 0..next() % 6 {
            for _ in 0..next() % 4 {
                input.push_str(fragments[next() as usize % fragments.len()]);
            }
            if next() % 5 == 0 {
                input.push('\r');
            }
            input.push('\n');
        }
        if next() % 3 == 0 {
            input.truncate(input.trim_end_matches(['\r', '\n']).len());
        }
        for line in input.lines() {
            let _ = references(line);
            let _ = aliases(line);
        }
        if let Ok(page) = SourcePage::parse(input.as_bytes().to_vec()) {
            accepted += 1;
            // Successful parsing must partition the original bytes exactly.
            assert_eq!(
                page.covered_bytes(),
                input.as_bytes(),
                "seed={seed} case={case} input={input:?}"
            );
        }
    }
    eprintln!("accepted={accepted}, rejected={}", 10_000 - accepted);
}
