# Leyline

<img src="qt/assets/leyline.png" width="112" align="right" alt="Leyline's icon: an open atlas with a route marked across it">

Leyline is a native outliner for [Logseq](https://logseq.com) graphs. It opens
the folder of Markdown files you already have, edits those files in place, and
leaves them readable by Logseq. There is no import, no export and no second
copy of your notes.

It is a desktop program in the old sense: Rust and Qt 6 Widgets, no browser
inside, a page that opens as fast as the window can paint it. Linux is the
first platform and Windows 10/11 the second.

![A page in Leyline: links, typeset math, tasks and the references to the page from elsewhere](docs/screenshot.png)

## What it does

- **Edits real Logseq files.** Blocks, indentation, folding, properties, page
  links, tags, block references and embeds, aliases, journals. Bytes you did
  not touch stay as they were: line endings, spacing, syntax it does not know.
- **Outliner keys as in Logseq.** Enter splits, Tab indents, Backspace joins,
  blocks select with Shift+arrows or a drag and move, cut and paste with their
  subtrees. Undo follows the page across blocks.
- **Finds things.** Ctrl+K searches every page and block as you type; Ctrl+F
  searches the page. Accents and case do not matter: `cafe` finds `café`.
  Linked references under every page, unlinked ones on request.
- **Completes names** after `[[` and `#`, aliases included.
- **Tabs, two panes, a graph view** of one page's neighbourhood or of the whole
  graph as a live map (drag pages about, see related pages gather into islands,
  or ring a page's links around it), Recent and Pinned pages (pins are the graph's own favourites, so
  Logseq sees them too).
- **TeX math** with Logseq's delimiters (`$x$`, `$$x$$`), typeset in the page
  without a browser or a TeX installation, drawn under the caret while you
  type it.
- **Images**: paste one and it lands in the graph's `assets/` the way Logseq
  lays it out.
- **Spell-checking** with Hunspell, with suggestions ranked for your keyboard
  layout.
- **Whiteboards** made in Logseq are shown as pages of their cards, read-only.
- **Does not lose typing.** Every edit is committed to a local SQLite database
  before the file is written; a file that cannot be written keeps its draft
  until it can. Earlier versions of a page can be recovered.
- **Several machines.** Two computers can edit one graph at the same time over
  an SSH forward; text typed on both converges.
- **Dark by default**, with twenty themes to pick from (flat ones, glossy
  Aero and Windows XP looks by day and by night, bevelled Windows 2000, two
  one-colour CRTs, Nord and Gruvbox), art behind the sidebar on the Aero
  pair and on Scriptorium, whose candle flickers while you write, rebindable keys and an interface scale. A theme is a small text file in a
  folder in your themes folder, so you can change any of them or make your own from the Theme tab of Options
  ([docs/themes.md](docs/themes.md)). Press `?` in the program for the keys.

What it does not do yet (queries, among other things) is in
[docs/roadmap.md](docs/roadmap.md).

## State of things

Leyline is in daily use on real graphs, and it is young.
It writes to your notes, so keep a backup the way you would with any new
program that does. Logseq and Leyline can be pointed at the same folder; an
edit made outside Leyline is picked up and merged, but two programs editing
one file in the same second is not a mode to rely on.

There is no demo graph and nothing is created until you ask. A new graph is a
folder with `pages/`, `journals/` and a minimal `logseq/config.edn`, which
Logseq opens too. Leyline writes little into a graph besides your pages: one
small file once it has edited, `logseq/leyline.id`; pins, into Logseq's own
favourites; trashed pages, into `logseq/.recycle`. Its recovery database and
settings stay outside the graph (`~/.local/share/leyline/` and
`~/.config/leyline/`, or the profile's application data on Windows).

## Get it

**Windows:** download `leyline-qt-win64-<version>.zip` from the
[Releases](https://github.com/nyanmeister/leyline/releases) page, unzip it into
a folder of its own and start `leyline-qt.exe`. Nothing is installed. The
program is not code-signed, so Windows shows its SmartScreen notice the first
time: More info, then Run anyway.

**Linux:** build it, below. There is no package yet.

## Build

Linux needs a C++17 compiler, Rust (stable, edition 2024), Qt 6 with Widgets,
CMake, Ninja and SQLite; Hunspell is optional and switches spell-checking on. On Arch:

```sh
sudo pacman -S --needed base-devel rust qt6-base cmake ninja sqlite hunspell hunspell-en_us
```

Then:

```sh
cmake -S qt -B qt/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build qt/build       # builds the Rust bridge with cargo, then the shell
qt/build/leyline-qt --version
qt/build/leyline-qt          # the graph chooser: open a Logseq folder or make a new graph
qt/build/leyline-qt --source '/path/to/a/Logseq graph'
```

Windows builds natively with the MSVC build tools, Qt 6 and rustup through the
same CMake project; [packaging/windows](packaging/windows/README.md) has the
scripts that build it and make the zip.

To install for your user on Linux, with a launcher and a rollback copy of the
previous version:

```sh
packaging/install-qt.sh qt/build/leyline-qt
```

The command-line tool is separate and optional. It recovers earlier versions
of a page, runs the relay for a second machine and makes read-only archives:

```sh
cargo build --locked --release
target/release/leyline --help
packaging/install-user.sh target/release/leyline
```

## Reading on

| | |
|---|---|
| [docs/file-editing.md](docs/file-editing.md) | every editing key and rule, recovery, and setting up a second machine |
| [qt/README.md](qt/README.md) | how the shell is put together, TeX math in detail, the test suites |
| [qt/CHANGELOG.md](qt/CHANGELOG.md) | what each version added |
| [docs/themes.md](docs/themes.md) | making a theme of your own, the theme file, art behind the sidebar |
| [docs/markdown-staging.md](docs/markdown-staging.md) | read-only SQLite archives of a graph |
| [packaging/windows/README.md](packaging/windows/README.md) | building on Windows and what the portable zip contains |
| [docs/testing.md](docs/testing.md) | engine tests, the parser fuzzer, benchmarks |
| [docs/whiteboards.md](docs/whiteboards.md) | how boards are read, and the canvas that is not built |
| [docs/roadmap.md](docs/roadmap.md) | what is missing, and the permissions problem for shared wikis |
| [docs/name-history.md](docs/name-history.md) | the project was first called Wireleaf; what still carries that name and why |
| [AGENTS.md](AGENTS.md) | working on the code: the rules that must hold, knobs, traps |

## Layout

- `src/` is the engine: the Markdown parser, the file editor, recovery, the
  relay, the archive. It knows nothing of any toolkit.
- `bridge/` is a small Rust crate (cxx) that gives the engine a C++ face and
  typesets math.
- `qt/` is the program you see.
- `packaging/` holds the Linux user installers and the Windows build scripts; `tools/` a growth survey for the
  recovery database.

## Licence

GPL-3.0-or-later; see [LICENSE](LICENSE). Fonts, the dictionary, the artwork
and what a build links are listed in [NOTICE.md](NOTICE.md), which also says
who wrote the code: AI coding assistants, directed and tested by the project's
owner.

Leyline is an independent project and is not affiliated with Logseq.
