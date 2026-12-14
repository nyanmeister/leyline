# Leyline notices

Leyline's own code and documentation (the engine under `src/`, the bridge under
`bridge/`, the Qt shell under `qt/`, the scripts under `packaging/` and `tools/`)
are licensed under the **GNU General Public License, version 3 or later**
(`GPL-3.0-or-later`). See [LICENSE](LICENSE). Copyright 2026 the Leyline
contributors. There is no warranty.

## Who wrote it

The code was written by AI coding assistants at the direction of the project's
owner, who decides what gets built and tests it in daily use. Commits carry the
assistant and model that wrote them: Claude (Anthropic) for the Qt shell and the
bridge, Codex (OpenAI) for the engine.

## Artwork

`qt/assets/banner.png` (the setup wizard's banner) and the application icon
(`qt/assets/leyline.png`, `leyline.ico` and the sizes under `qt/assets/hicolor/`)
were generated with OpenAI's image model at the owner's direction, picked by him
from several candidates, and prepared for use by Codex. They are distributed
with the program under the same licence as the code.

The sidebar pictures live in their theme folders. For Amber, Codex drew Plotter
and animated its satellite (`qt/lab/plotter.svg` and `qt/lab/plotter.sh`).
Field Station (`qt/themes/amber/field-station.png`) was generated with OpenAI's
image model to Codex's brief and prepared for the sidebar by Codex.

For Aero and Aero Dark, Bubbles, Aurora and Horizon
(`bubbles.png`, `aurora.png`, `horizon.png`) were generated with OpenAI's image
model at the owner's direction, then scaled and faded for the sidebar by Claude.
The optional Bubbles in Motion renderer (`qt/lab/bubbles.rs`) was written by
Codex. It draws the glass, reflections and light shafts procedurally.
Zeal (`qt/themes/aero/zeal.png`, a day scene, and `qt/themes/aero-dark/zeal.png`, a
night one) was generated with OpenAI's image model to Claude's brief, then cut and
faded for the sidebar by Claude.
Ley lines (`leylines.svg` and the PNG made from it) was drawn by Claude. The three
pictures of the Scriptorium theme (`qt/themes/scriptorium/`: `niche.png`,
`carved.png`, `shelf.png`) were generated with OpenAI's image model to Claude's
brief, then scaled and faded for the sidebar, and their candle flames set moving
(`qt/lab/flame.sh`), by Claude. Soundings (`qt/themes/tidewater/soundings.png`)
was generated with OpenAI's image model to Codex's brief, then prepared for the
sidebar and its diving bell's lamp set moving by Codex. Glass Depths
(`qt/themes/aero-dark/glass-depths.png`) was generated with OpenAI's image model
to Codex's brief and prepared for the sidebar by Codex. Computer Terminal
(`qt/themes/phosphor/computer-terminal.png`) is drawn by a program written by
Codex (`qt/lab/digital-rain/`), its characters taken from Noto Sans CJK. The three
Starfield pictures of the Night Sky theme (`qt/themes/night-sky/`: `deep.png`,
`calm.png`, `lush.png`) and the Sunset of the Dusk theme
(`qt/themes/dusk/sunset.png`) are drawn by programs written by Claude
(`qt/lab/starfield.py`, `qt/lab/sunset.py`), the stars' twinkle and the water's
shimmer set moving as animated PNGs; no image model was used. Codex wrote
`qt/lab/nebula.cpp` to draw the animated clouds and stars of Noir's Nebula,
Scriptorium's Cinder and Dusk's Veil. All are distributed under the same
licence as the code.

## Third-party material in this repository

| What | Where | Licence |
|---|---|---|
| Source Sans 3 (Adobe) | `qt/fonts/SourceSans3-*.otf` | SIL Open Font License 1.1, `qt/fonts/LICENSE-SourceSans3.md` |
| American English Hunspell dictionary (SCOWL) | `qt/dictionaries/en_US.*` | SCOWL's licence and the affix file's BSD licence, `qt/dictionaries/LICENSE-en_US.txt` |
| KaTeX fonts, embedded at build time through the `ratex-katex-fonts` crate | not in the tree | SIL Open Font License 1.1, `qt/fonts/LICENSE-KaTeX-fonts.txt` |
| The [Nord colour palette](https://github.com/nordtheme/nord) (Sven Greb) | `qt/themes/nord/theme.ini` | [MIT](https://github.com/nordtheme/nord/blob/develop/license) |
| The [Gruvbox colour palette](https://github.com/morhetz/gruvbox) (morhetz) | `qt/themes/gruvbox/theme.ini` | [MIT/X11](https://github.com/morhetz/gruvbox#license) |

These keep their own licences; this notice does not relicense them.

### Palette notices

Nord — Copyright (c) 2016-present Sven Greb <development@svengreb.de> (https://www.svengreb.de)

Gruvbox — [morhetz](https://github.com/morhetz/gruvbox/blob/master/colors/gruvbox.vim)

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.

## What a build links

- **Rust crates** named in `Cargo.lock` (Automerge, rusqlite, RaTeX, cxx and
  what they pull in). Every one is offered under MIT, Apache-2.0, Zlib, the
  Unlicense or a combination of them, all of which GPLv3 can include. List them
  with `cargo metadata --locked --format-version 1`.
- **Qt 6** (Widgets), dynamically linked, under LGPL-3.0.
- **SQLite**, public domain: the system library on Linux, the copy bundled with
  `libsqlite3-sys` on Windows.
- **Hunspell**, optional, under its MPL 1.1 / GPL 2.0 / LGPL 2.1 tri-licence.

A binary package must keep these notices and offer the corresponding source
that GPLv3 and the LGPL require. The Windows zip made by
`packaging/windows/build.ps1` does: it carries this file, the GPL, Qt's LGPL,
the licence files of the linked Rust crates and of Hunspell, and names the
source tag it was built from. Its Qt DLLs are the unmodified ones from the Qt
Project's own binaries, bundled by `windeployqt`; the Visual C++ runtime files
in it are Microsoft's, redistributed as Microsoft permits.

## Names

Logseq is the note-taking program whose Markdown graphs Leyline reads and
writes. Leyline is an independent project; it contains no Logseq code and is
not endorsed by the Logseq authors. The TeX delimiter rules follow the
behaviour of Logseq's parser so that a graph reads the same in both programs.
