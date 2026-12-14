# Leyline: how to work here

A native outliner for Logseq Markdown graphs. Rust engine (`src/`), a Rust-to-C++
bridge (`bridge/`, cxx), a Qt 6 Widgets shell in C++17 (`qt/`). SQLite for the
local recovery database and the library. Read before changing an area:

| Area | Read |
|---|---|
| The editor writing real Logseq files: source preservation, causal origins, recovery, several machines | [docs/file-editing.md](docs/file-editing.md) |
| The shell's parts, TeX math, building and the Qt suites | [qt/README.md](qt/README.md) |
| The read-only SQLite archive of a graph (`leyline graph-*`) | [docs/markdown-staging.md](docs/markdown-staging.md) |
| Benchmarks, the parser fuzzer, fixtures | [docs/testing.md](docs/testing.md) |
| Whiteboards | [docs/whiteboards.md](docs/whiteboards.md) |
| Themes: the file format, a user's own, shipping one, style sheets, art behind the sidebar | [docs/themes.md](docs/themes.md) |
| Persisted `wireleaf` tags and identities (the project's first name) | [docs/name-history.md](docs/name-history.md) |
| What is planned, and the permissions design problem | [docs/roadmap.md](docs/roadmap.md) |

## The shape

- **The engine is toolkit-free.** Storage, parsing and editing know nothing of
  Qt. The bridge is the contract: the shell asks for what it needs there, the
  engine stays behind it.
- **Two owners.** Claude maintains the shell and the bridge, Codex the engine.
  Either reads everything. A change across the line goes with a note to the
  other, not as a silent edit. Refactoring that replaces enumerated cases with
  one mechanism may cross the line when it preserves behaviour and a test
  decides every deliberate difference.
- **Structural edits share one scaffold** (`file_editor.rs`: begin / Change /
  Expect / Land / commit) and the bridge one `Graph::structural`. A new
  operation states what moves, what must survive and where the editor lands.
- **The shell holds no state the engine does not own.** A page costs its
  viewport, not its size: rows are built lazily and dropped when far away.

## What must stay true

- Untouched bytes of a user's file stay untouched: line endings, BOM,
  whitespace, fences, properties, unknown syntax.
- Concurrent text edits, causal identity and tombstoned content survive. No
  last-writer-wins strings in place of collaboratively edited text.
- A draft is committed to SQLite before anything says "saved". A failed write
  keeps the draft for retry. Network retries never lose local edits.
- Never copy, share or rsync a running SQLite database. Each machine keeps its
  own; causal page text travels, databases do not.
- Editor offsets use the same Unicode encoding as the collaboration document
  (the bridge converts code points to UTF-16). Programmatic buffer updates
  generate no local edit operations. Remote snapshots do not overwrite local
  undo or selection.
- The relay binds localhost. Between hosts, use SSH forwarding.
- `--version` answers without hardware, services or a display.
- Persisted format tags and graph ids keep their `wireleaf` spelling. Changing
  them rejects existing files.
- Dark by default, light desktops included.
- Automated edits and migration tests run on disposable graphs, never on
  someone's notes.

## Build and test

```sh
cargo test --locked                      # engine; prints the fuzz seed
cmake -S qt -B /tmp/cmake-builds/leyline -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build /tmp/cmake-builds/leyline  # builds the bridge with cargo, then the shell
ctest --test-dir /tmp/cmake-builds/leyline --output-on-failure   # offscreen
qt/tests/native.sh /tmp/cmake-builds/leyline                     # keyboard, Compose, multi-window
```

Report passed and ignored together. The ignored engine tests are the boundary
ones (the freeze probes, the scaling measurement, the 20 Hz storm); run the one
whose boundary a change touches and say which.

## Knobs

| Knob | Does |
|---|---|
| `LEYLINE_FUZZ_SEED=<seed>` | replays a parser round-trip run (`cargo test --test parser_roundtrip`) |
| `LEYLINE_FREEZE_FIXTURE=<dir>` | the graph the engine's freeze probes copy; without it they use `/tmp/leyline-freeze/pristine` or skip |
| `LEYLINE_TEST_GRAPH=<dir>` | runs the graph-overview and folded-page checks on a graph of yours instead of the fixture |
| `LEYLINE_TEST_ARTIFACT_DIR=<dir>`, `LEYLINE_TEST_SHOT=<png>` | keep screenshots from the Qt suites |
| `LEYLINE_COMPOSE_TEST=1` with `QT_IM_MODULE=compose` and `XCOMPOSEFILE` | enables the two native Compose tests; `native.sh` sets all three |
| `LEYLINE_QT_TRACE=1` | stage timings on stderr (also a setting: trace timings) |
| `LEYLINE_SETUP_BANNER=<png>` | tries another setup-wizard banner without a rebuild |
| `LEYLINE_SIDEBAR_ART=<png>` | tries a picture behind the sidebar under any theme that has one |
| `LEYLINE_THEME_SEED=<seed>` | replays a theme-file round-trip run (`aThemeFileSurvivesBeingWrittenAndReadBack`) |
| `LEYLINE_APNG_SEED=<seed>` | replays a run of generated animated pictures (`anAnimationComposesAsAPlainReadingOfTheFormatAndNamesEveryPixelItChanges`) |
| `leyline-apngtool info\|join\|frames\|bench` (`qt/lab/`) | an animated sidebar picture's frames listed, assembled, unpacked or timed, through the shell's own player |
| `SOAK_PRISTINE`, `SOAK_RUNS`, `SOAK_DISPLAY`, `SOAK_REPEAT`, `SOAK_KEEP`, `LEYLINE_CLI` | the external-writer soak (`qt/tests/soak.sh`), a hunt that is not part of `ctest` |
| `leyline-qt --probe DIR` | reports what a folder lets the program do (save sequence, attributes, antivirus) |
| `leyline-qt --spelling` | reports the dictionary and keyboard layout in use |
| `leyline-qt --screenshot out.png`, `--size WxH`, `--bench A.md,B.md` | a picture or page-open timings without a person at the window |
| `leyline-lab` (`qt/lab/`) | one window, the same editor lettered A/B/C with rival behaviours; links no engine, rebuilds in seconds |
| `leyline-lab-graph --pages FILE --links FILE` | the page graph's map alone over a graph read from two text files, with a tenfold load test and frame timings |

## Before believing a check

- A command that runs the suites and then commits, pushes and installs does
  not read the suites. End the chain at the test run and read it.
- After restoring a file over a deliberate mutant, confirm its object
  recompiled (`touch` the file, or look at the `.o`'s time). Ninja once kept a
  mutant object after a `cp` restore and the fixed build failed its own test.
- `tests/name_migration.rs` refuses to migrate while any `leyline` or
  `leyline-qt` process runs. Close them, or read that failure as what it is.
- Four editing tests skip themselves offscreen: two need a native X11 display
  with Compose, two a second window. `qt/tests/native.sh` runs them. Offscreen
  `ctest` is the baseline; bare Xvfb without a window manager throws focus
  failures in both suites.
- A block without an `id::` gets a provisional id per engine open. "Survives a
  restart" needs a second `Engine`, not a second window on the same one.
- Measure idle before per-action: an editor open with no input, a few seconds
  of `/proc` ticks per thread. A flat number across different actions is a
  pegged core, not work.

## Traps

- **CMake through a symlink.** If `qt/build` links elsewhere, configure with
  the real directory. Through the link, moc emits broken relative includes.
- **`target` may be a symlink** to a scratch filesystem. CMake resolves
  `${LEYLINE_ROOT}/target` through it; `.gitignore` has `/target` without a
  trailing slash so the link stays ignored. A dangling link fails the build:
  recreate the directory.
- **`--session` never reaches the program.** QApplication consumes `-session`
  for X11 session management. The relaunch flag is `--restore`.
- **On a private display pass `--source DIR`.** A bare start opens the graph
  chooser.
- **`QSettings(org, app)` is always the native format**, the registry on
  Windows. Settings use `IniFormat` explicitly (`~/.config/leyline/leyline.ini`;
  `%APPDATA%\leyline\leyline.ini` on Windows).
  QSettings fixes its path when QApplication is constructed, so the suites
  isolate themselves in their own `main()` first.
- **`logseq --version` launches Logseq**, and may reopen the last real graph.
  A Logseq on a private display can still put its folder chooser on the real
  desktop through the portal. To ask what Logseq does with a block, run its
  parser (mldoc, from npm) under node instead.
- **qWarning goes to the journal** when stderr is not a terminal
  (`QT_LOGGING_TO_CONSOLE=1` brings it back).
- **The window's Escape shortcut beats child key handlers.** A child that wants
  Escape accepts `ShortcutOverride`.

## Releases

The shell's version is `project(... VERSION ...)` in `qt/CMakeLists.txt`; the
engine's and the bridge's are in their `Cargo.toml`. `leyline-qt --version`
prints all three. `packaging/install-qt.sh` and `install-user.sh` install a
versioned release under `~/.local/libexec/leyline/releases/`, keep the previous
one for rollback and prune the rest (`prune-releases.sh` says which stay).
The Windows zip is built on Windows by `packaging/windows/build.ps1 -Deploy`
([packaging/windows/README.md](packaging/windows/README.md)).

Requests are cited in comments as "asked <date>". The maintainers' deployment
notes, review evidence and benchmark reports are kept outside this repository.
