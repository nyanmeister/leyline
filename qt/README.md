# leyline-qt — the Qt 6 Widgets shell

What the shell is made of, how to build and run it, and the parts of its behaviour
that need more than the program itself to explain. What each version added is in
`CHANGELOG.md`.

## Design

- `src/outline.*` — `OutlineView`, a virtualized `QAbstractScrollArea`: one
  `QTextDocument` per visible row, built lazily from the engine's spans, heights
  estimated until measured, documents dropped again when far from the viewport.
  A page costs its viewport, not its size.
- `src/rows.*` — row builders (page, journals, results) from engine data.
- `src/reader.*` — one visible pane's navigation, find, folding and graph actions.
  Tabs retain small `ReadingState` histories; only two viewers render documents,
  regardless of background tab count. Queued restores are guarded against stale
  navigation and run after splitter layout.
- `src/tabbar.*` — tab mouse controls and primary/secondary markers.
- `src/engine.*` — the C++ face of `bridge/src/lib.rs`.
- `src/graph_view.*` — shared graph widgets, history and local reference map.
- `src/graph_overview.cpp` — whole-graph scene, searchable index and source evidence.
- `src/graph_layout.*` — deterministic bounded layout; sampled repulsion for large graphs.
- `src/location.h` — typed locations and per-pane graph state shared by history.
- `src/history_controls.h` — margin arrows shared by outline and graph views.
- `src/library.*` — SQLite-backed Recent/Pinned targets, isolated by graph path.
- `src/settings.*` — reading font (default Source Sans 3, 12 pt) and column
  width, persisted with `QSettings` (`~/.config/leyline/leyline.conf`; `%APPDATA%\leyline\leyline.ini` on Windows),
  editable live with Ctrl+, .
- `fonts/` — Source Sans 3 (OFL), compiled into leyline-qt and loaded only when the
  system lacks the family (Windows); inline code uses the platform's fixed font.
- `src/tex_math.*` — TeX math as inline objects of a row's document. The engine's
  parser finds the formulas by Logseq's delimiters (below); the bridge
  (`bridge/src/math.rs`) typesets one with RaTeX, a Rust port of KaTeX's layout,
  into glyphs, rules and outlines in em; this file paints them with the KaTeX
  fonts embedded in the bridge (`fonts/LICENSE-KaTeX-fonts.txt`), in the colour
  of the surrounding text, so math follows the theme. No browser, no TeX
  installation, nothing fetched.
- `src/math_preview.*` — the formula at the editor's caret, drawn beside it
  while it is typed.
- `src/theme.*` — document colours derived from the application palette. On an
  LXQt desktop that is the user's palette; on a light desktop the program
  switches itself to a dark Fusion palette (house rule: dark by default).

Rendered page references show no brackets; the raw text keeps them for editing.

### TeX math

Math is written as in Logseq, and a graph reads the same in both programs:

| written | shown |
|---|---|
| `$E=mc^2$` or `\(E=mc^2\)` | in the line, standing on the text's baseline |
| `$$\int_0^1 x\,dx$$` or `\[ … \]` | displayed: centred on a line of its own |
| a line opening with `$$` or `\[`, closed on a later line | displayed, over several lines of source |
| a line opening with `\begin{align}` … `\end{align}` (any environment) | displayed |

A single `$` opens math only when no space follows it, and closes it only when
no space or opening bracket stands before it, so "it cost $5 and then $10" stays
prose. The rule is Logseq's; so is its blind spot, "$5-$10", and so is the way
out of it: `\$` is a dollar sign and opens nothing (`\$5-\$10`). Backticks win
over dollars.

RaTeX typesets what Logseq's KaTeX does, `\ce{…}` and `\pu{…}` chemistry
included: of 498 commands and environments tried on both, 476 are typeset by
both and 20 by neither (`multline`, `\DeclareMathOperator` and the like).

Where the two programs read a block differently, it is on purpose:

- Math inside `**bold**`, `*italic*`, `==highlight==` and `~~strike~~` is
  typeset. Logseq shows the dollars.
- A `|` inside a formula does not split a table cell. In Logseq it does.
- `\$` inside a formula is a dollar sign (`$\text{\$5}$`). Logseq ends the
  formula there, except in a `$$` that opens a line.
- `\[` opening a line may close on a later line. Logseq wants it on one line.
- A `\begin{env}` with no `\end{env}` stays text. Logseq takes the rest of the
  block as the environment and reports an error.
- Empty math (`$$$$`) stays text; Logseq draws nothing there.
- Not here yet: a formula inside a link's label, `[$x$](url)`, which Logseq
  typesets.

A formula is sized so that its x-height is the reading font's, whatever font is
configured. One wider than the column is drawn smaller instead of being cut off.
One that cannot be typeset shows its TeX in the warning colour, with the reason
on hover, and stays ordinary text to click into.

The editor shows the source. While the caret is in a formula, the formula is
drawn in a small panel under the caret's line (`src/math_preview.*`), and when
the TeX stops making sense mid-edit the last form that did stays up, dimmed,
with the reason beneath it. A formula opened with `$$`, `\(` or `\[` shows as
soon as there is something in it; one opened with a single `$` waits for its
closing `$`, because a lone dollar in the middle of typing is usually a price.
Options, Math switches the panel off.

Also in the editor: `$` typed over a selection wraps it in dollars (twice for
`$$`), and the spell-checker leaves formulas and `\commands` alone. On the
page, a right-click on a formula offers **Copy TeX** and **Copy as image**; the
image is dark on white at three times the size, whatever the theme, since it is
meant for somewhere else.

## Build, run, install

```sh
cd qt
mkdir -p /tmp/cmake-builds/leyline
cmake -S . -B /tmp/cmake-builds/leyline -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build /tmp/cmake-builds/leyline
# Optional convenience link for the commands below, when build does not exist:
ln -s /tmp/cmake-builds/leyline build
build/leyline-qt --version
build/leyline-qt --source '/path/to/Logseq graph' --page 'pages/Some Page.md'
build/leyline-qt --archive /path/to/staged.sqlite --assets /path/to/copied-graph/assets --page 'pages/Some Page.md'
../packaging/install-qt.sh build/leyline-qt
```

CMake runs `cargo build --release --locked` for the bridge crate (warm cache,
shared `target/`) and links `target/release/libleyline_bridge.a` with the
system SQLite. The installer puts a versioned release under
`~/.local/libexec/leyline/releases/qt-<version>-<sha256>/`, links
`~/.local/bin/leyline-qt`, keeps the previous release path in
`~/.local/share/leyline/previous-qt-release`, and adds one launcher,
`leyline.desktop`, which is the bare start described next.

Started with no arguments (a double-click on the program), `leyline-qt` shows the graph
chooser with the graph it last had open selected; with no graph known yet it shows the
setup wizard instead. The chooser, the sidebar and the window's menu offer **Open
Logseq folder…** and **New graph…**. A new graph is a folder with `pages/`, `journals/`
and a minimal `logseq/config.edn` (Logseq's default journal formats spelled out), so
Logseq opens it too.

Options: at most one of `--archive SQLITE` or `--source DIR`; `--journals`, `--search TEXT`, `--graph` (whole graph; local when used with `--page`), `--font FAMILY --pt N` (this run only),
`--assets DIR`, `--size WxH`, `--no-sidebar`, `--screenshot out.png` (`--refs` scrolls to the
end first), `--bench pages/A.md,pages/B.md` (page-open timing: one first visit and five warm visits per page).
Keys: Ctrl+F find in page or journals, Ctrl+K search palette (every page and block), Ctrl+C/Ctrl+X/Delete/Ctrl+V on selected blocks (copy, cut, remove, paste with subtrees; select by Shift+arrows, Shift+click or a drag), Ctrl+R reload source files, Ctrl+J journals, Ctrl+G page graph, Ctrl+B sidebar (in an editor Ctrl+B and Ctrl+I are bold and italic, since 0.8.3), Ctrl+, settings,
Alt+Left/Right history, PageUp/PageDown/Home/End, ? (or the Help button on the tab row) this list over the page, Ctrl+Q quit. Enter in the
search box runs a phrase search; typing filters the page list. Clicking a
bullet folds or unfolds; the sidebar hides itself under 1000 px.

Testing without touching the live desktop: `Xvfb :99`, then
`DISPLAY=:99 build/leyline-qt --source DIR --screenshot x.png`.

The native navigation checks use Qt Test (in Arch's qt6-base):

```sh
ctest --test-dir qt/build --output-on-failure
```

CTest uses the offscreen plugin. Native keyboard and multi-window checks need a
window manager and real X11 input. Run both suites on their own Xvfb display:

```sh
qt/tests/native.sh qt/build
# Or just the Compose regression:
qt/tests/native.sh qt/build nativeComposeSequencesIncludingEnterAndTabAreTextInput
```

The runner requires Xvfb, openbox, xdpyinfo, setxkbmap, xdotool, xauth and mcookie.
It uses a private X11 authorization cookie and isolates
XDG runtime/config/data/cache/state and the keymap, then stops its own display
and window manager. It never sends input to the desktop display. Local X11
socket creation must be permitted (a restricted sandbox may block it).
`qt/tests/Compose` includes the locale rules plus the custom Compose–Return–a
and Compose–Tab–a rules, producing Å and Ω. The latter rule is essential: a
partial fixture passed é/Å but failed Ω in the independent GUI review.
`QT_IM_MODULE=compose`, `XCOMPOSEFILE` and `LEYLINE_COMPOSE_TEST=1` are set by
the runner before Qt starts. Neither a native test skipped for lack of a display
nor an offscreen focus failure establishes Compose behavior.
`LEYLINE_TEST_ARTIFACT_DIR` optionally captures fixture screenshots.

The shared file engine also fixes an external-edit cache race: an update arriving
between reconciliation and cache insertion is seen on the next poll. It can no
longer tag older contents with the newer file's stamp and hide that update.
