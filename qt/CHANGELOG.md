# leyline-qt: what each version added

Newest first. Versions up to 0.7.62 (2026-10-27) were written up release by release, in
the long form further down; the later ones are the short list that comes first. What the
shell does today is in `README.md` and the program's own Help.

## 0.7.63 to 0.8.31 (2026-10-27 to 2026-12-14)

- **0.8.31** The Windows downloads are smaller. They no longer carry
  Microsoft's runtime installer, whose DLLs were already beside the program,
  or the DirectX shader compiler, which Leyline never loaded. The program and
  the sidebar pictures are the same as in 0.8.30.

- **0.8.30** Full and Lite share all nineteen themes. Full includes the
  sidebar pictures. Add individual artwork packs to either edition from
  Options → Theme → Open themes folder, then press Reload themes. A missing
  picture leaves the palette available.

- **0.8.29** Scriptorium gains Cinder alongside Niche, Carved wall and Full
  shelf. It replaces Candlelight in the picker. Edited copies of Candlelight
  remain available as custom themes.

- **0.8.28** Three animated sidebar pictures. In Noir's Nebula, a blue ring
  ripples around a star. Light climbs the dust pillars in Candlelight's Cinder.
  Dusk offers Veil's violet clouds alongside Sunset. Choose a picture or None
  under Options → Theme.

- **0.8.27** Options fits five themes across. Text wash has its own row and
  keeps the animation running as you drag. Choose **Keep animating when
  unfocused** to let a sidebar on another monitor play while you work.
  Minimizing the window or hiding the sidebar still pauses playback.

- **0.8.26** Amber offers two sidebar pictures. In Plotter, a satellite orbits a
  wireframe globe. Field Station shows a portable computer with an amber display
  and a telephone handset. Choose None for plain Amber.

- **0.8.25** Aero and Aero Dark carry Zeal, a fantasy sky-island behind the sidebar
  — a sunlit floating kingdom by day on Aero, the same at night under a crescent moon
  on Aero Dark.

- **0.8.24** Night Sky now carries a Starfield behind the sidebar, its gold stars
  twinkling, in three densities (Deep, Calm, Lush); Dusk carries a Sunset reflected
  in a rippling lake. Both are animated and rest when Leyline is in the background.
  A theme without a style sheet gives its sidebar buttons a translucent face while a
  picture is behind the sidebar, so the picture carries through them, as the Aero
  themes' glass buttons do.

- **0.8.23** Leyline's themes are in your themes folder, beside your own, and you
  can edit them there: change a `theme.ini` or a picture and press Reload themes.
  Delete a theme's folder to get the original back. An update brings a theme you
  haven't touched up to date and leaves one you have changed alone. Dark, Light
  and Follow the desktop stay built in. Aero Dark has a fifth picture, Glass
  Depths, and Phosphor its first, Computer Terminal, with falling green characters.
- **0.8.22** Tidewater has a sidebar picture, Soundings, with a brass diving bell
  and a softly pulsing seafoam lamp. Choose it in the Theme tab.
- **0.8.21** A picture behind the sidebar can move. Scriptorium is a new theme: a
  stone wall by one candle, with three pictures (Niche, Carved wall, Full shelf)
  whose flame flickers while Leyline is the program in use and rests when it isn't.
  Animate on the Theme tab turns the motion off. A theme of your own can bring an
  animated PNG the same way; docs/themes.md says what makes one cheap.
- **0.8.20** Themes are folders now, and you can make your own without rebuilding:
  a `theme.ini` of colours, with pictures for behind the sidebar if you like, in
  your themes folder. The Theme tab has Copy this theme, Open themes folder and
  Reload themes, and says what's wrong with a theme it can't use. The shipped
  themes are the same kind of folder and look exactly as before.
- **0.8.19** Bubbles is a new picture: bubbles across the whole sidebar and twice as
  far down it. The old one's bubbles carried a window-shaped glint.
- **0.8.18** The selected row of the page list is see-through over sidebar art too.
- **0.8.17** Over sidebar art, the lit row (Journals, Recent and the rest) is
  see-through, so the picture shows through it.
- **0.8.16** Art behind the sidebar under Aero and Aero Dark: Ley lines, Bubbles,
  Aurora or Horizon, picked on the Theme tab, with a Text wash slider. Sidebar text
  over the art is outlined so it stays readable. The page on the New Page button is
  dark wherever the button is bright green.
- **0.8.15** Nine more themes: Luna and Noir (Windows XP by day and in black), Classic
  and Classic Night (Windows 2000's bevels), Phosphor and Amber (one-colour CRTs), Ink
  (true black), Nord and Gruvbox. The line under the sidebar shows the page and block
  counts and nothing else.
- **0.8.14** The empty `contents` page that Logseq adds to every graph is no longer
  listed, completed, searched or drawn on the map until something is written in it.
- **0.8.13** The page graph is a map in three layouts. Constellation is alive: drag a
  page and its links pull the rest along. Atlas gathers pages that link among
  themselves into named islands. Orbit rings a page's links around it. Pointing at a
  page lights its links; names appear as you zoom. It stays quick at thousands of pages.
- **0.8.12** Seven more themes beside Dark, Light and Follow the desktop: Night Sky,
  Atlas, Candlelight, Tidewater, Dusk, Aero and Aero Dark, picked from swatches on a
  Theme tab in Options. Links, highlights and warnings are readable on light themes.
- **0.8.11** The first public version: licence and notices, documents rewritten for
  someone who has never seen the project. The installer adds one launcher, the graph
  chooser, and retires the second one that opened a fixed graph.
- **0.8.10** A formula is drawn under the caret while it is typed. `$` over a selection
  wraps it. Right-click a formula for Copy TeX or Copy as image. The spell-checker
  leaves formulas alone.
- **0.8.9** `\$` is a plain dollar sign, and a `$$` opening a line may hold single
  dollars, both as in Logseq. The parser was compared with Logseq's own on 60,000
  generated blocks.
- **0.8.8** TeX math, typeset in the page with Logseq's delimiters.
- **0.8.6, 0.8.7** A fold shows at once and `collapsed::` is written behind it; a
  double-click on a bullet still toggles the fold.
- **0.8.5** Leyline has an icon.
- **0.8.4** Escape and a click in the page margin let go of the text.
- **0.8.3** Ctrl+B and Ctrl+I toggle bold and italic. Plain Up and Down step out of a
  block selection. A parent split mid-text keeps its children under the tail.
- **0.8.0 to 0.8.2** Engine, bridge and shell share a version line. The engine's
  structural edits share one scaffold; the retired lab engine is removed.
- **0.7.90** Logseq whiteboards are listed and opened as read-only pages of their cards.
- **0.7.89** Page deletion travels with the graph: Trash moves a page to the graph's
  recycle folder, and other machines apply it on open, on reload and on a 30 s watch.
- **0.7.88** The editor keeps `collapsed::` and `id::` out of sight ("View block
  attributes in-line" shows them). Backspace joins a block onto the one above.
- **0.7.84 to 0.7.87** Windows: spell-checking with a bundled dictionary, a folder that
  refuses writes is explained (Controlled folder access), new graphs default to a
  folder outside it, and `--probe DIR` reports what a folder allows.
- **0.7.83** Copy block reference and Copy block embed on a block's right-click.
- **0.7.82** A Keys tab in Options rebinds the window's shortcuts.
- **0.7.78 to 0.7.81** Ctrl+T, Ctrl+W, Ctrl+Shift+T for tabs. An interface scale option.
  A pasted image that is already in `assets/` under another name is linked, not copied.
- **0.7.76, 0.7.77** Pinned pages are the graph's `:favorites`, so pins follow the
  graph. Enter at the end of a folded parent lands a sibling below it.
- **0.7.74, 0.7.75** A pasted remote image URL is downloaded into `assets/`. Undo
  grouping (word, pause or keystroke) is an option.
- **0.7.68 to 0.7.73** A page's text before its first bullet can be edited, and a bare
  heading first line is repaired into a real first block. A per-page Advanced fold
  holds recovered text and page metadata. No typed text is lost under an unwritable
  or replaced source file.
- **0.7.65 to 0.7.67** Recent and Pinned replace the page list in place, with counts.
  A crash on quit after a theme switch is fixed.
- **0.7.63, 0.7.64** A pane follows edits made outside the program; a refused or failed
  save shows as an amber status line and a hazard sign by the title. Options has a
  theme switch that applies at once.

## 0.7.62 and earlier

Version 0.7.62 lets the spelling suggestions know **your keyboard** (asked 2026-10-27).
Hunspell puts a slip onto a neighbouring key first, but it reads the neighbours from the
dictionary's affix file and assumes QWERTY when that says nothing, as en_US does. Advanced
options → Spelling now has "Keyboard layout for spelling suggestions": Auto, QWERTY,
Norman, Colemak, Dvorak or Workman. Auto asks `setxkbmap -query` for the X11 variant when
the dictionary loads (QWERTY elsewhere). For any layout but QWERTY, Leyline writes a copy of
the system `.aff` with a `KEY` line for that layout's letter rows, taken from xkb's
`symbols/us`, to `~/.local/share/leyline/hunspell/<lang>-<layout>.aff` (rewritten only when
it would change) and loads it beside the system `.dic`. On Norman, "thele" now offers
"there" before "thee". A change applies at once, without a restart.

Version 0.7.61 adds a **spell-checker** to the block editor (asked 2026-10-23): hunspell
with the system dictionary for your locale (`/usr/share/hunspell/<lang>`, en_US as the
fallback) underlines words it does not know in red; a right-click on one lists the
closest spellings, then "Add … to dictionary", then the usual menu. A spelling replaces
the word as a paste would, one undo step. Learned words go to
`~/.local/share/leyline/spelling-<lang>.txt`, one a line, and are read back next run.
Page references, block references, tags, code spans, links and `key:: value` lines are
never checked, nor is anything with a digit in it, so `#Krow`, `[[Café]]` and `3rd` stay
clean. Advanced options has the switch (Spelling → Check spelling while editing, on by
default). Built where pkg-config finds no hunspell (the Windows zip), the editor
underlines nothing. `src/spelling.cpp` holds the scanner and the highlighter.

Version 0.7.60 (engine 0.7.22, bridge 0.7.16) brings **aliases** into view. Logseq's
`alias::` property has always worked here for links and backlinks; nothing showed it
(asked 2026-10-23: "Logseq has some redirection ability for articles … can we expose the
feature better?"). Now a page's aliases are **chips beside its title** (mockup C), and a
dashed **Add Alias +** (or a dashed + after the chips, mockup B) opens a field in its
place: Enter adds the alias through the engine's byte-preserving header writer, Esc
cancels, a refused name (another page's title or alias, a bad name) leaves the field up
with the reason in the status line. An alias chip's right-click removes it. Aliases
complete after `[[` and `#` as "Crow → Krow", and the sidebar filter finds a page by an
alias, listing it as "Krow  (Crow)". Rename has kept the old name as an alias since 0.4.0,
so renamed pages show their history here too.

Version 0.7.59 (0.7.58 refined by a sheet the same hour) puts **New Page** at the right of
the Pages row: a page-with-a-badge icon and the words (mockup D with the words, asked
2026-10-23 and 2026-10-27: "I usually just make a #Page and click it, but especially
starting out, it's best to have the button"). The click, or Ctrl+N, opens a name field above
the page list (mockup G, no dialog): Enter creates, Esc cancels, an empty field leaves with
the focus. Creation takes the path a click on a missing [[page]] takes: the empty-page view,
whose first block creates the file and opens for typing. The engine's page-name rules
apply, with the reason in the status line and the field left up for a fix; a name that is
already a page just opens it.

Version 0.7.57 makes the first run a **setup wizard** in the Windows 2000 frame
(mockup round 2026-10-27, option C, "installation wizard, 90s-2000s vibes"): Welcome,
Name and folder, Ready, Finish, with Back / Next / Finish across the bottom and a painted
banner down the left, the step list painted on it with the current step bold. Welcome
offers "Open a Logseq folder I already have" as the other radio, and says, in the era's
voice, that it is strongly recommended you close Logseq before continuing. Next on
Ready creates the folder and opens it; a refused name keeps the page with the reason;
past Ready, Back is gone, because the folder exists. New graph… from the chooser and
from the window runs the same wizard from Name and folder (`src/setup_wizard.cpp`, a
QWizard in ClassicStyle; the banner art is `assets/banner.png`, 2x of the 170x336
column, and `LEYLINE_SETUP_BANNER=file.png` tries another without a rebuild). The
plain New graph dialog is gone.

Version 0.7.56 opens with a **graph chooser** (mockup round 2026-10-27, option B):
a bare start lists the graphs this machine has opened, newest first, with path,
page and journal counts and the day last opened; the last graph is selected, so
Enter does what the automatic reopen used to. Open another folder… and New graph…
stay beside it. With no graph known the same window is the **setup wizard**: the
New graph form inline, with the rule that a folder's name is its graph's name and
the promise that there is no demo graph (asked after someone lost hours to
Logseq's). The library (`~/.local/share/leyline/library.sqlite`) gains a `graphs`
table, seeded once from the folders it already knew. A `leyline.desktop` entry
launches the bare start. As a bonus from option D, a click on the sidebar's graph
name turns the page list into the same graph list, filtered by the same box, for
switching graphs in place; the name's other role, the palette's offer line while
the box has text, is untouched. Built by an Opus 5.5 subagent under Fable's review.

Version 0.7.55 (engine 0.7.21, bridge 0.7.15) shows a page's **pre-block**: the
text before its first bullet (after any page properties), which Logseq renders as a
bullet-less first block and 0.7.54 did not render at all. It is a row of its own
kind, drawn from its markup at a top-level block's text column with no bullet, never
edited, selected or folded. The engine now treats the tab-indented bullets under such
a line as children of that implicit parent, so Shift+Tab brings them back to the
margin (asked 2026-10-27 about a page whose first line is a bare `## heading`; the
children "could not be outdented to the original level"). The find bar's close X is a
big red bevelled button in the XP manner that sinks in while pressed (mockup round
2026-10-27, option B: "we have free rein to have a little fun").

Version 0.7.54 (engine 0.7.20, bridge 0.7.14) works through the 2026-10-26 TODO
list. A task's ☐/☑ box is a control: a click toggles TODO and DONE (DOING, NOW,
LATER and WAITING finish; a checked box goes back to TODO), a right-click offers
every state; the keyword is replaced in the block's text as one undoable edit.
A bracket or emphasis mark typed over a selection wraps it, as Logseq does
(`[`, `(`, `` ` ``, `~`, `*`, `_`, `"`, `{`; the selection stays on the inner text,
so a second press makes `[[sel]]` or `~~sel~~`, and `[[` around a selection opens
the page popup). Since 0.8.3 Ctrl+B and Ctrl+I put `**` or `*` around the selection
(around the caret when nothing is selected) and take them off on a second press; a
plain Up or Down with blocks selected opens the block above the run at its end or the
block below it at its start, where it used to move the selection; and Enter in the
middle of a block that has children leaves the children under the text split off.
Pages without blocks come last in `[[`, `#[[` and `#` suggestions.
Advanced options gain **Outdent adopts later siblings** under Indentation
behaviour (Logseq's default outdenting, the asked-for "bypass indentation logic"
override; off by default; see [file editing](../docs/file-editing.md#advanced-editing-options)),
and a Shift+Tab at the top level or a Tab with nothing above is a silent no-op on a
selection too, as it already was in the editor. Recent lists a page once. The find
bar's close X turns red under the pointer; the snapshot count box is seven digits
wide so the wheel scrolls the dialog; the Settings dialog's column-width box, built
since 0.1 but never placed, is on the form. Engine, bridge and Qt built by Sol
(Codex, GPT-6) and two Opus 5.5 subagents under Fable's review, 2026-10-27.

Version 0.7.53 names a pasted image by its bytes, `<stem>_<sha256 hex>.<ext>`
(the Fediverse shape, asked 2026-10-26), so the same image pasted twice, or on
two machines, is one file; 0.7.52 had used Logseq's `<stem>_<unix ms>_<n>` and
made a file per paste.

Version 0.7.52 pastes images (asked 2026-10-26). Ctrl+V with an image on the
clipboard writes it into the graph's `assets/` folder (created when missing) and inserts
`![alt](../assets/<file>)` at the caret, or as a new block after a block
selection. PNG bytes are written exactly as copied, no decode and re-encode, so a
screenshot lands in about a millisecond; a copy from a browser is named after the
image and keeps its origin URL as the link's title (`![pic.jpg](../assets/pic_…png
"https://…")`, which the parser now accepts); image files copied in a file manager
are copied in under their own names. Logseq reads the same folder and links.

Version 0.7.51 adds **Promote orphaned blocks** to Advanced options, under a new
Indentation behaviour group with the Enter switch: on, a selection that reaches
into a subtree (Shift+Down from a parent onto its child) cuts, copies or deletes
exactly the highlighted rows, and the children left behind move up one level per
removed ancestor, into the parent's place; a parent selected on its own still
takes its whole subtree. Off (the default) keeps 0.7.50's sibling runs. Asked
2026-10-26, after the parent-and-child cut: "I was envisioning the promotion of
the orphaned child".

Version 0.7.50 makes a block selection the model it was described as: a run of
sibling blocks at one depth with their subtrees riding along, and the highlight
now covers those subtrees. A selection that reaches into a subtree (Shift+Down
from a parent lands on its child; a drag or Shift+click ends on one) is the run
at the shallowest depth between its ends, so a parent reached through its child
is the parent. Before, Ctrl+X on a parent and child filled the clipboard and
then the engine refused the removal as not siblings (asked 2026-10-26).

Version 0.7.49 completes the Advanced editing options: Enter on an empty final
child outdents by default (the switch can restore sibling insertion); the accent
switch also governs Unlinked references; snapshots kept per page are configurable
from 1 to 10000, default 200. Counts apply to existing workers on their next
successful save, and typed counts commit after entry is complete. Pending drafts
are separate. The dialog scrolls on small displays. See
[file editing](../docs/file-editing.md#advanced-editing-options).

Version 0.7.24 retries a save the file refused (a handle held open on Windows, a
read-only folder): the editor shows ⏳, the window's status line says which page is
waiting and why, and a 5-second retry writes the draft once the file is free, also
for drafts left from an earlier session.

Version 0.7.23 applies the Windows file-name rules to new and renamed page names
on every platform (engine 0.7.7, `page_ops::validate_name`): `< > : " \ | ? *`, a
trailing dot and the reserved device names are refused with the reason.

Version 0.7.21 makes Enter at the end of a parent with children insert an empty
first child directly below that parent. Other caret positions retain their
existing split behavior.

Version 0.7.20 sizes a wrapped block's editor before mapping a click to its
caret. Clicking a lower line no longer scrolls the editor internally and hides
the first line when the whole block fits.

Version 0.7.19 puts the edit status in the existing border beside the scrollbar:
✓ means saved, ⏳ means saving or waiting to sync, and ! marks an error. Hover
for the full status. The editor keeps the full text column width; the peer's
pause-sync checkbox also fits in the border.

Version 0.5.1 retains measured heights for unchanged row layouts on refresh,
including when the first edit adopts causal block IDs. Opening an editor near
the bottom of a page therefore keeps surrounding text in place.

Version 0.7.0 completes the Leyline path and application-identity rename.
Use the installers with editors closed to preserve local state; see
[name history](../docs/name-history.md).

Version 0.4.4 keeps the viewport steady for already-visible carets. Editing,
splitting, indentation, undo and block navigation reveal only an off-screen
caret, by the missing distance to the nearest viewport edge. Tall blocks and
the two panes keep independent scrolling; stale reveals yield to manual scroll.

Version 0.4.3 adds explicit **Add today's entry** in Journals, without automatic
daily file creation. Tab/Shift+Tab indent/outdent a block and its children with
collaborative undo. Code fences keep literal tabs; unsafe outdents with later
siblings are refused. See [file editing](../docs/file-editing.md) for details.

Version 0.4.2 makes rendered inline code copy its exact contents on left-click,
with hover guidance and brief confirmation (since 0.7.41 into the primary
selection as well, so a middle click pastes it into a terminal). Editing after following a block
reference now preserves the current view instead of returning to the old target.

Version 0.4.1 adds visual-line Up/Down navigation between adjacent visible blocks,
preserving horizontal caret position through wrapping, indentation and short
lines. It flushes the current edit before switching. Version 0.4.0 adds the Pages
context menu, alias-preserving rename, local recoverable Trash, unwritten-page
link views and undoable empty-block Backspace/Delete.

Version 0.3.0 adds Enter to split at the caret, Shift+Enter for a newline, and
page-scoped local undo/redo across block switches. Click another block to finish;
save status appears in the right margin, with no Add block/Done buttons.
Ctrl+S/autosave, Esc and the earlier Ctrl+Enter append shortcut remain. See
[file editing and multi-machine setup](../docs/file-editing.md). The read-only
descriptions below record earlier versions; archive views remain read-only.
Version 0.3.1 explicitly binds both Ctrl+Shift+Z and Ctrl+Y to redo in the block
editor and the page reading surface, independently of desktop shortcut defaults.

The GUI frontend of Leyline, decided 2026-10-06.
C++17 and Qt 6 Widgets on top of the Rust engine, which it reaches through the
`bridge/` crate (cxx). The shell holds no state the engine does not own.

Phase 1 (this version): reading. Pages, journals newest first, search, linked
references grouped by source page with breadcrumbs, folding, history, settings.
Editing, presence and the right sidebar follow in later phases.
Version 0.1.1 adds local `![alt](../assets/file)` image previews when `--assets`
points to a separately copied assets directory. Previews load only for visible
rows, scale to at most 640 × 420 pixels, and share a 32 MiB decoded-image cache.
Missing local images show their alt text. The source archive still contains
only Markdown, so keep the copied assets beside the snapshot for local previews.
Logseq's adjacent `{:height ..., :width ...}` hint is hidden in the rendered
view; source Markdown remains byte-for-byte unchanged.
Version 0.1.2 opens the original image with its default application on left
click. Right click offers Open image, Open containing folder, Copy image at its
original resolution, Copy file path, and Copy Logseq link. These actions use
the copied asset and leave the source graph untouched.
Version 0.1.3 downloads remote HTTP(S) image references as their rows become
visible, with at most four requests in flight. Valid originals are saved once
under `$XDG_DATA_HOME/leyline/remote-images/` (normally
`~/.local/share/leyline/remote-images/`) and reused offline. A SHA-256 digest
of the source URL names each file; the image format supplies its extension.
The normal 640 × 420 preview and image actions then use that saved original.
Downloads are limited to 32 MiB and 30 seconds; an unavailable or unsupported
image remains a clickable source link. Saved originals persist until removed
by the user, so a changed image at the same URL is not fetched again.
WebP requires Qt's imageformats plugin. Arch's `qt6-imageformats` supplies it;
the shell also looks in `$XDG_DATA_HOME/leyline/qt6-plugins/` for a user-local
plugin on machines where a system package cannot be installed.
Version 0.1.4 adds a one-hop page graph. Open a page and click **Page graph**
or press Ctrl+G. Incoming and outgoing links occupy separate columns; click a
page or connection to see the exact source blocks, then activate a block to
open it in the reader. Double-click a page to open and recenter its graph.
Journals are hidden by default and can be included with a checkbox. The graph
uses explicit indexed page and block references; unresolved names do not draw
connections. Refresh an older archive to gain the corrected bare-tag index.
Version 0.1.5 adds Ctrl+F find within the open page. Matches (case and accents
ignored since 0.7.43) are highlighted as typed, with the current match distinguished in blue. Enter/F3 moves forward,
Shift+Enter/Shift+F3 moves backward, and Escape closes find. Folded blocks are
temporarily shown during a nonempty find and return to their prior state on
close. **Ctrl+K** opens the search palette over the active pane: results arrive
as you type (every word a prefix, any order, case and accents ignored so cafe finds
café; quote a phrase to match it whole),
pages whose title matches first, then blocks with their page and a snippet;
Enter opens the selected one at its block, a middle click or Ctrl+Enter opens it
in a background tab with the palette still up, Esc or a click elsewhere closes,
and the page under it never left. A selected row is a lifted grey with an accent bar at its left, so link, label
and match keep their colours. A footer under the list shows the uncapped
count; clicking it or Shift+Enter opens every hit on the results page. The find
bar's **All pages** button carries its text into the palette. The sidebar's **Filter pages** box narrows the
page list; Enter there still shows the full results page.
Version 0.1.6 reads a Logseq graph directory directly with `--source DIR`, or
through **Open Logseq folder…** in the sidebar. It reads `pages/*.md` and
`journals/*.md` into an in-memory SQLite index and uses the graph's `assets/`
for previews. **Reload files** (Ctrl+R) reads disk changes again. The source
files are never opened for writing; this is a read-only snapshot of their state
at open or reload. The existing `--archive` mode remains available.
Version 0.1.7 extends Ctrl+F to the Journals view. A nonempty query searches
all journals, including older entries not yet loaded by scrolling, and shows
matches inside folded blocks. Enter/F3, Shift+Enter/Shift+F3, and Escape work
as they do on pages. Closing find restores fold state; the searched journal
entries remain loaded so the current scroll position can be kept.
Version 0.1.8 adds page tabs across the top and an optional right reading pane.
Middle-click a page, tag, block-reference or source-page link to open a background
tab; the page already being read remains in its original tab. Left-click a tab
to select the primary pane, middle-click to close it, and right-click to show it
on the right. Right-click the same secondary tab again to close that pane.
Blue marks the primary tab and green the secondary; drag the divider to resize.
Links inside a pane navigate that pane's tab. Each tab keeps its history and
folds; each pane has its own scroll position and find bar. Ctrl+F, F3, Alt+Left,
Alt+Right and Ctrl+G apply to the focused pane. A single tab may appear in both
panes; it then shares its page/history, with separate scrollbars. Tabs are local
to this window/session. Closing the last tab leaves the reader empty; open a
page from the sidebar or use Ctrl+J/Ctrl+K to continue. Reloading a source folder
refreshes tab targets, clears stale block identities/history and closes the
secondary pane. Reading remains read-only.
Version 0.1.9 places history arrows in each pane's existing left margin, without
adding a toolbar or moving the document. Only available directions are shown;
the diagonal divider appears only when both back and forward are possible.
Clicking an arrow activates that pane for subsequent keyboard navigation.
Plain Backspace goes back when the read-only page surface owns focus; search,
find and embedded editor widgets retain Backspace, even at an input boundary.
If editing is later implemented inside the same surface, its editing state must
handle Backspace before this reading fallback. Alt+Left/Right remain available.
A page-list toggle beside the tabs complements Ctrl+B and remains reachable
with the list hidden. Its state tracks responsive collapse; explicit choices
override automatic hiding.
Version 0.1.10 adds Shift+Backspace to move forward in the focused reading
pane, with the same text-field and embedded-editor protection as Backspace.
A graph opened with `--source` shows its `assets/` images. Ctrl+R reloads changes;
the files remain read-only.
Version 0.1.11 adds sidebar navigation for Journals, Page graph, Search, Recent
and Pinned above a separately collapsible Pages section. Graphs now occupy a
tab's reading pane and participate in its history. The sidebar opens the graph
in the primary pane; Ctrl+G targets the focused pane. Choose a center page,
double-click a linked page to recenter, or middle-click it for a background page
tab. Select a page/connection to inspect the original source blocks. Open page
replaces that graph view; Open on right preserves it and opens a secondary tab.
Drag empty graph space to pan; Ctrl+wheel or +/− zooms, and Fit shows the whole
local graph. Include journals when needed. Version 0.1.11 shows one-hop directed
connections; version 0.1.13 adds the whole-graph overview below. Each pane/tab history
keeps its graph selection, journal filter, zoom and position separately.
Recent lists the latest 50 distinct visited pages, graphs, searches and journal
views. The star beside Pinned saves or removes the current primary target;
saved rows support ordinary and middle-click navigation. Targets persist in
`$XDG_DATA_HOME/leyline/library.sqlite`, scoped to the canonical opened graph
or archive path. This stores view targets and pin/visit state, without copying
note contents. Pins reopen a target; transient graph viewport/filter state stays
with the current tab history. Reload discards old block targets as before.
Version 0.1.12 makes the Pages list middle-clickable: a background tab opens
without changing either reading pane. External links open their default
application on either left or middle click (HTTP/HTTPS use the default browser).
The inline reader now recognizes bare web URLs, `<https://…>` autolinks and
Logseq `{{video https://…}}` links, including the YouTube references in Music.
Code stays literal. Bare links exclude surrounding sentence punctuation;
explicit angle or Markdown links preserve their complete target. Parentheses
inside Markdown link targets are balanced. Original source files stay unchanged.
Version 0.1.13 makes **Page graph** in the sidebar open **All pages**, with no
required center. A searchable index sorts by connected-page count or name;
selecting a row or node highlights its connections without moving the map.
Unlinked pages are included, and Journals remains optional. Select an arrow for
its directed source-block evidence. Open page, Open on right and Explore local
graph act on the selection. Double-click a node/index row to open its page;
middle-click for a background tab. **Around page** retains the earlier local
graph, and Ctrl+G opens that local view from a page. Back/forward restores both
modes, their selection, viewport and per-pane index filter/sort/visibility/width.
**Page index** hides only the graph index; the tab-bar sidebar icon or Ctrl+B
hides the entire outer sidebar (page listing, navigation buttons and search).
Both can be hidden independently. Recent/Pinned can save the whole-graph target.
The overview queries resolved page pairs once, fetching source text on selection.
It uses a fixed, bounded layout, with no idle simulation; labels stay readable
and reveal with zoom, while hovering shows full names. Source edits appear on
Ctrl+R as before. Unresolved references and self-links are not overview edges.

## Version 0.7.45 (2026-10-22): references in windows, unlinked mentions

Linked references come from the engine in windows of 200 (`backlinks_page`, Sol's
engine 0.7.14); the section counts what is shown, `200+` while more exist, and a
**Show more** row asks for the next window. Every render re-reads from the start,
so an edit between two requests cannot skip or repeat a block. Below it, Logseq's
**Unlinked references**: the section heading is the control; it opens with the
plain mentions of the page's names (aliases too) outside links, code and URLs,
grouped by source page like backlinks, capped at 200 (`200+`). It is queried only
while open, since a common word is a wide FTS scan. Both settings belong to the
tab and start over on another page. The two multi-window editing tests skip on
the offscreen platform (they need a window manager; `qt/tests/native.sh` runs
them), so `ctest` reports what it checked.

## Version 0.7.47 (2026-10-22): one box for filtering and searching; Advanced options

The sidebar's Search button is gone. The filter box filters the page list as it
did; while it has text, the graph's name at the top of the sidebar gives way to
"Search all pages for “…”  Ctrl+K", and Enter, Ctrl+K or that line hand the text
to the Ctrl+K palette and clear the box (mockup B with two refinements, asked
2026-10-22). Under Reload files, **Advanced options…** opens four switches, each
with a sentence on what it does and one on what it costs: fetch remote images,
write folds into the page files, ignore accents when matching (search, Ctrl+F,
the page filter; unlinked references always do until the engine takes the
switch), and trace timings. They save on every change to the same ini file,
under `[advanced]`, and Restore defaults puts them back. Asked for but not here:
the number of pre-save snapshots the engine keeps (its constant, 200).
