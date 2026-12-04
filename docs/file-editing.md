# Editing Logseq files (Leyline Qt 0.7.49)

Local paths use `leyline`; existing graph identities remain valid across the
rename. See [name history](name-history.md) before upgrading older replicas.

The Qt directory view now edits the actual Markdown files. Click ordinary block
text to edit it in place. Links and bullets keep their navigation/folding actions.
Markdown brackets and block properties are visible while editing. The editor
occupies exactly the block's reading row, tinted, so the rows around it do not
move; a block taller than the pane scrolls inside its editor. Changes save
after a short pause; Ctrl+S saves immediately. Click another block to finish the
current edit, or press Esc. Saving/Saved appears in the right margin; there are
no Add block or Done buttons. Narrow panes reserve a small horizontal status
gutter rather than adding a row below the text.

Selecting a visible caret leaves the page viewport steady. Clicking blocks,
splitting, indenting, undoing and moving between blocks reveal the actual caret
only when it is off-screen, using the nearest edge instead of recentering the
block. Tall blocks retain their own internal scrolling. The two panes reveal
their carets independently, and a newer manual scroll supersedes queued reveals.

Enter splits at the caret (replacing any selection). At the end of a nonempty
parent with children, it inserts an empty first child directly below the parent.
A mid-text split of a parent puts its head in a fresh sibling directly above;
the original block keeps the tail, UUID, properties and children. Other splits
move trailing text into a new sibling after the original's children. Shift+Enter
inserts a newline within the block.
Ctrl+Enter retains the earlier append-empty-sibling shortcut. Place the caret
before property lines to split; splitting within/across metadata is refused.
Use Shift+Enter inside fenced code if splitting would change other block structure.
IME confirmation and Compose-key sequences are text input, not split commands.
Navigation, tab changes, closing and Ctrl+Q flush local drafts first. A SQLite
write failure keeps the editor open for retry. Archives remain read-only.

On an empty block, Backspace removes it and moves to the end of the preceding
visible block. Delete removes it and moves to the start of the following block.
Delete at the last block does nothing; a page's sole empty block stays ready for
typing. Blocks with properties or children are preserved. These removals enter
the same per-page undo history. Backspace in a block editor never navigates pages.

Backspace at the start of a nonempty block joins it onto the end of the visible
block above, as Logseq does: the text is appended with no separator, the caret
lands at the seam, the joined block's children keep their indentation and so
become the block above's children, and its `id::`/`collapsed::` lines are dropped
(references to the joined block dangle; a known limit). Delete at the end of a
block pulls the block below up the same way. The engine refuses the join, with a
message, when both blocks have children. The "Backspace joins onto the block
above" option (on by default) turns this off for a page several people edit live;
then both keys only remove an empty neighbour.

The editor view omits a block's bookkeeping lines: `id::` with a valid UUID and
`collapsed::` with `true`/`false` stay in the file at their place, keystrokes at
the visible end land before them, and Enter there splits at the content end. The
"View block attributes in-line" option shows the raw block instead, and lists the
two keys with the block's other rendered properties.

Plain Up on a block's first displayed line enters the preceding visible block's
last displayed line; Down on its last line enters the following block's first
line. The caret keeps its horizontal screen position where possible, including
through wrapping, indentation and short blocks. A clamped position remembers its
original goal for later vertical movement; horizontal movement, mouse placement
or typing starts a new goal. Switching blocks saves like a click does. Shift/Ctrl
arrows and composition input retain their normal behavior.

Ctrl+Z undoes this window's changes in the current page, including across block
switches; both Ctrl+Shift+Z and Ctrl+Y redo them. Typing bursts
are grouped with a 750ms gap; paste, newline and split are separate actions.
Autosaving does not create undo boundaries. Incoming Leyline and external-file
edits do not enter this history. Switching blocks creates a boundary. Undo from
the page's reading surface reopens an editor and reveals the affected block.

History addresses CRDT character identities, removing only this action's inserted
characters. Restoring deleted characters creates new synchronized insertions;
characters independently deleted by another *already observed* change stay
deleted. A late offline deletion targeting old tombstones does not target freshly
restored characters. This is compensating text undo, not retraction of immutable
CRDT history or a page snapshot rewind. Structural undo/redo refuses known foreign
contributions in the affected blocks/subtrees, or a removed/restructured target.
Edits arriving after a structural undo still merge as raw Markdown operations;
there is no full semantic reconciliation of concurrent outline restructuring.

Undo history is local to the running graph/window, not a persistent user identity
shared across machines. Reloading the graph or quitting clears the stack. It keeps
at most 256 action groups, trims older groups beyond an estimated 8MiB, and clears
oversized history/identity aliases beyond an estimated 16MiB. These limits do not
discard document drafts or causal history. Block join and structural dragging remain unimplemented
in the Qt editor.
Active editors pick up external file edits automatically. Ctrl+R refreshes other
pages; if a displayed page changed before opening its editor, refresh and retry.

Large-page editing reuses a single loaded causal page per file store, checked
against its SQLite row version. The local editor and worker exchange document
forks; persisted recovery and network exchanges retain the existing byte format.
Saved page refreshes read text and block identities at the acknowledged causal
heads, excluding pending local edits. Replies for a state already displayed
update save status without rebuilding text or cursor maps. New remote changes
still use the existing selection-preservation path. No schema or protocol change.
When typing is ahead of the saved state, historical block identities are read
in one ordered pass rather than seeking through the page separately per block.

Tab makes the current block and its children a child of its preceding sibling.
Shift+Tab moves that subtree out one level. Both actions retain text, properties,
UUIDs, caret/selection and the existing line endings, and use collaborative undo.
Tab on the first sibling and Shift+Tab on a root block do nothing. Tabs inside
code fences remain code input; composition input and modified Tab shortcuts keep
their normal handling. A collapsed new parent opens to keep the editor visible.

Esc leaves the editor with its block selected on the reading surface. Shift+Up,
Shift+Down and Shift+click extend the selection over the page's direct rows (a
card's rows and other pages end it); Up and Down move it; Esc or a plain click
clears it. Inside an editor, Shift+Up on the first line (Shift+Down on the last)
first selects the whole block's text; pressed again it leaves the editor with
this block and its neighbour selected, as Logseq does. A left drag from one
block onto another selects the run between them, whether the press landed on
the reading surface (the editor it opened closes) or inside an open editor and
left its text above or below; the pointer above or below the page reaches the
first or last block. Tab and Shift+Tab move the selected run, first through last with their
subtrees, as one undo step. The run must be siblings at one level, and Shift+Tab
must reach the end of the parent's children, or the engine refuses rather than
reparenting the later siblings. Ctrl+C copies the run as Markdown re-based to the
margin, without `id::` lines. Ctrl+X cuts it (keeping `id::` lines, since the only
copy moves) and Delete or Backspace removes it, subtrees included, as one undo
step; the block that now sits where the run began is selected. Ctrl+V on a
selection pastes block Markdown after its last block as siblings at that level;
in an editor, Ctrl+V with block Markdown on the clipboard pastes after that block,
or into it when it is an empty leaf, and plain text pastes as text. Plain text on
a selection paste becomes one block per line. Backspace (or Delete) in an empty block that has
children removes the block and moves its children up one level into its place;
at the top of a page, where nothing precedes it, the caret lands in the first child.
Outdent by default refuses a block with later siblings under the same parent:
changing indentation alone would adopt those siblings as its children. Outdent
the later siblings first, or turn on **Outdent adopts later siblings** (below).
Reordering whole subtrees needs a separate causal move operation; concurrent
outline restructuring still has the limitations above. A move with nothing to do
(Shift+Tab at the top level, Tab on a block with nothing above it) is a silent
no-op in both the editor and a selection, as in Logseq (since 0.7.54).

A page whose first line is non-property text with no `- ` bullet (a bare `## heading`,
say) is a **malformed first bullet**, not a feature: Logseq writes every block with a
`- `, and a line missing it falls into Logseq's bullet-less "pre-block" region. Since
0.7.69 Leyline treats that line as a genuine **first block (block 0)** — a normal
bullet, split/indent and all — and **repairs** it on save: the first time the page is
written (by editing block 0 or any other block) the leading `- ` is added, so
`## Vanya` becomes `- ## Vanya`, matching every other page. Merely viewing a page never
repairs it; the write happens only on a real edit. Page **properties** (`title::`,
`tags::`, `alias::`) still parse as metadata and stay in the preamble, so a
properties-only page gets no fabricated block 0 and is byte-identical on a no-op. A
multi-line bare first block (a heading plus a malformed `-*meta*` continuation) keeps
its continuation bytes; only the first line gains the `- `. No bullet below it moves
its identity.

The older read-only pre-block (engine 0.7.21, `SourcePage::pre_block`) and the
editable-pre-block path (0.7.68, `FileEditor::open_pre_block`, keyed by page path) are
retained but **dormant**: `pre_block()` returns "" on the default path, so no
bullet-less row is shown. They are kept to back a future "edit a page's metadata /
pre-block directly" feature (an advanced action, off the default path).

## Advanced editing options

**Enter on an empty final child outdents** is on by default. Enter moves that
block and its children out one level through the same guarded operation as
Shift+Tab, as Logseq does. It neither creates a new block nor moves later siblings
under it. A nonempty block still splits normally; Shift+Enter remains a newline.
Turn the option off to create another sibling even from an empty final child.

**Outdent adopts later siblings** is off by default (engine `Outdent::AdoptSiblings`,
0.7.20). On, Shift+Tab on a block or selected run that has siblings below it under
the same parent moves the run out one level and leaves those siblings' lines as
they are, so they become children of the run's last block: Logseq's default
(non-logical) outdenting, asked for on 2026-10-26 as a "bypass indentation logic"
override for pages whose nesting has got out of hand. The adopted siblings keep
their own subtrees, continuation lines and properties byte for byte; one undo step
restores the file. Off, the outdent is refused with the reason, as before.

**Promote orphaned blocks** is off by default. On, a selection that reaches
into a subtree (Escape on a parent, Shift+Down onto its child; a drag or
Shift+click ending on one) is exactly the highlighted rows: Ctrl+X, Ctrl+C and
Delete take those rows, and every block left below loses one indentation level
per removed ancestor, so an orphan lands where its nearest surviving ancestor
puts it (`FileEditor::remove_rows`, `SourcePage::markdown_rows`). A parent
selected on its own still takes its whole subtree, with the option on or off.
Off, the selection is the run of siblings at the shallowest depth between its
ends with their subtrees, as Logseq does (0.7.50). Tab and Shift+Tab always move
the sibling run. One undo step either way. Asked 2026-10-26.

**Snapshots kept per page** controls local pre-write recovery copies (1–10000,
200 by default). The setting belongs to this machine's local files database;
existing editor workers pick it up at their next successful save. Lowering it
prunes older copies on that save. Pending drafts in the current page state are
separate and remain recoverable. Larger counts cost more disk space on big pages.
Changing the setting does not write graph files or synchronize SQLite databases.

**Ignore accents when matching** also governs Unlinked references. With it off,
matching remains case-insensitive and equivalent Unicode accent encodings agree,
but Cafe no longer counts as a mention of Café. The existing folded index still
narrows candidates; the final visible-word check enforces the selected policy.

## Folding

Toggling a block directly on its own page in an editable graph writes
`collapsed:: true` or `collapsed:: false` into that block's Markdown. This is a
small causal metadata edit through the normal save/undo path, preserving other
properties, text and child blocks. Failed projection leaves a recoverable draft
and an error, rather than claiming that the source was saved.

Embeds, linked references, search results, Journals and read-only archives keep
fold overrides in local `library.sqlite`, independently of the origin's flag.
Those overrides are stored durably and are shared by a window's panes and tabs.
There is an existing identity limitation: reopening a graph gives blocks without
persistent IDs new provisional IDs, so some saved view overrides cannot be
matched after a full restart. Origin-page Markdown flags remain durable.
The embedded root starts open by default. Original-page rows use the file
flag even if a historical SQLite override exists for that block. Temporary
ancestor expansion during editing/navigation stays in memory until toggled.

## Journals

Journals never creates a page automatically. When today's local date is missing,
the directory view offers **Add today's entry**. Clicking creates
`journals/YYYY_MM_DD.md` with one empty block and focuses it for typing. A page
created by another instance in the meantime is opened without replacing its
contents. The action's visibility updates on refresh and each minute, including
after midnight; those checks never write files. Archives stay read-only.

Creation publishes complete initial bytes without replacing an existing path.
If a removed page already has a retained local draft, restore it from Trash or
recover it first; creation refuses to silently reuse or discard that history.
Creation at a path with a deletion record writes a `live` record after publishing
the file, so the old deletion cannot remove it. Graph-folder sync carries both
files and lifecycle records; the content-only relay does not distribute new files.

## Pages and page links

Logseq whiteboards (`whiteboards/*.edn`) appear as read-only pages of cards in
reading order, with page/block portals, text and labeled boxes. Collapsed page
portals appear as links; unsupported shapes are counted at the end. UUID-named
and malformed boards are skipped. Search, page links and backlinks include the
cards. Leyline never writes their EDN layout: open a card's page to edit it;
arrange the canvas in Logseq.

Left-click rendered inline code (text between backticks) to copy its contents to
the clipboard, without the delimiters. Spaces and special characters are kept
exactly. Hover shows “Click to copy”; “Copied” briefly confirms the action. Fenced
code blocks and text inside the active raw editor keep their normal editing
behavior. Following a block reference initially reveals its target; once editing
begins, refreshes retain the current view instead of repeating that initial jump.

Links to unwritten pages, including `#[[Page name]]`, open a named empty view
with linked references. Merely visiting one creates no file or collaboration
identity. These views work in tabs, history, the right pane and pins. A conflicting
name/alias reports an error instead of being treated as an unwritten page.
In an editable directory graph, **Add first block** creates the page with one
empty block and places the caret in it. The action is available only for an
unwritten page; a read-only archive still offers the linked references view.
Names containing a literal `___` cannot be created from this view because Logseq
decodes that filename sequence as `/`.

**When the file cannot be written** (another program holds it open, which Windows
treats as a lock; a read-only folder), the draft is kept in the local database, the
editor's status shows ⏳ with "Draft saved; file not written", and the window's status
line says the save is waiting. The window retries every 5 seconds until the file takes
the draft, including drafts left over from an earlier session, and then says so.

**No typed text is silently lost when the path briefly isn't a writable file** (engine
0.7.26). If the page path becomes a directory, a symlink or chmod-000, or is deleted, the
text typed during that window is kept in the durable draft and **re-applied when a normal
file returns, with no further keystroke needed** — the "unchanged source" save shortcut now
also checks the draft still matches the last acknowledged state, so a restored file is never
falsely reported saved while the draft is only in recovery. Symlinks are still not written
through. Separately, when an outside writer **destructively replaces** the file (e.g. a
stale copy renamed over a just-saved edit) so that reconciliation would drop characters you
typed, the whole pre-merge draft is retained as a recovery snapshot and the status says
`Saved; outside change removed text. Recovery snapshot N retained`; it is not auto-reinserted
(the engine can't tell a deliberate rewrite from an accident), but nothing is lost. List and
export snapshots with `leyline file-status` / `leyline file-recover --snapshot N --output …`.
Pure LF/CRLF normalization is exempt and raises no warning.

**Page names follow the Windows file-name rules on every platform** (decided
2026-10-20, so a graph reads the same from Linux and Windows): no `< > : " \ | ? *`,
no trailing dot, and none of the reserved device names (`CON`, `PRN`, `AUX`, `NUL`,
`COM1`-`COM9`, `LPT1`-`LPT9`). Creating or renaming to such a name is refused with the
reason; `/` stays the hierarchy separator. A page whose existing title already breaks
a rule can still be renamed away from it.

Right-click a page in the Pages list to open a new tab or right pane, rename it,
move it to Trash, pin/unpin it, copy `[[its page reference]]`, open its page graph,
or show its containing folder in the file manager. Rename and Trash finish both
visible editors first. Archives keep their nonmutating actions.

Rename changes `title::` while retaining the backing filename, body character
identities and an `alias::` for the previous name. Existing links continue to
resolve. Names already used by another page/alias are refused. Page renames are
separate from block undo; undoing earlier body edits keeps the new title.

Trash moves pages, journals and assets to Logseq's recoverable `logseq/.recycle/`
and writes per-path JSON records under `logseq/.leyline/lifecycle/`; ordinary
graph-folder sync carries deletion intent to other machines. Reconciliation removes
a returning copy when its hash matches or its mtime is no later than the deletion;
different, newer bytes remain as a conflict for the user. Restore refuses an existing
path and writes `live`; the shell refreshes its index. Incoming links and local SQLite
drafts remain recoverable. Unused assets are direct `assets/` files whose names appear
in no raw page/journal source. This timestamp-based model depends on machine clocks
and whole-file sync ordering; the content-only relay does not carry lifecycle records.

The shell applies the records when a graph opens, on Reload (Ctrl+R) and every 30 s
while it runs, so a page deleted on another machine leaves the lists within a minute
of its sync arriving, and a copy a sync brought back goes to the recycle folder again
with a status line. A copy with newer changes stays: the status line counts it, the
page shows an amber line naming the deleting machine and time, and its menu offers
**Keep this page (deleted elsewhere)**, which writes the `live` record so every machine
keeps it; Move to Trash is the other answer. **Recycle folder and unused assets…** in
the page menu lists what Trash moved, with Restore, and the `assets/` files no page
mentions, with a move to the recycle folder per ticked file. Trash still refuses a page
whose draft is not yet written.

## Files, drafts and recovery

Leyline preserves raw source outside actual edits, including BOM, line endings,
unknown properties, UUIDs and children. It writes a same-directory temporary file,
syncs it, verifies the previous bytes, renames it and syncs the directory.
The read/search index is rebuilt only for the affected page. UUID-less blocks
use causal character identities without adding `id::` properties to the source.

The first edit creates `logseq/leyline.id` in a new graph. An existing historical
marker is read in place without resetting its UUID; copy whichever marker the
graph has. Keep it with graph copies.
Each machine owns its own `~/.local/share/leyline/files.sqlite` (or
`$XDG_DATA_HOME/leyline/files.sqlite`), with WAL/FULL durability. **Never sync a
running SQLite database.** Causal source text travels between machines; SQLite
does not. Closed editors retain their drafts and history. Up to 20 source backups
per page supplement causal history; there is no history compaction yet.

Malformed properties and unavailable/unwritable files leave a durable local draft
and an explicit status instead of replacing the source with invalid Markdown.
Reopen the block to correct the draft, or export it into a new file:

```sh
leyline file-status --graph '/path/to/graph'
leyline file-recover --graph '/path/to/graph' --page pages/NAME.md \
  --output '/path/to/new-recovered.md'
```

Recovery reads SQLite without changing it. It exports the latest causal draft,
not a selected historical version, and refuses existing output files.
Use `--db PATH` when the replica uses a different database. The root path and
graph UUID partition local state; after moving a graph, retain the old path when
recovering its old drafts.

External Logseq/text-editor changes are reconciled against the last projected
causal baseline and merged with pending Leyline edits. A noncooperating writer
can still race the final verification/rename window: ordinary filesystem APIs
provide no compare-and-swap on file content. Keep existing graph backups. Deleted
source files are not silently recreated; their drafts remain recoverable.

The unchanged-page cache only retains a projection when the source stamp is
unchanged across reconciliation. An external write arriving between the read
and cache insertion therefore gets reconciled on the next poll, rather than
leaving the editor indefinitely tied to older contents.

## Multiple machines

Choose one machine as the relay/source host. Start its separate file relay:

```sh
leyline file-relay --graph '/path/to/graph' --peer 127.0.0.1:19737
```

Use the same local `files.sqlite` as its Qt instances. This protocol is separate
(the retired lab's relay used 19736). It accepts only localhost addresses and
requires a random per-graph key. SSH provides encrypted transport. This is a
trusted personal graph protocol, without per-page or per-block permissions.

Before editing a page on another machine, copy the graph including
its identity marker (see above), and copy the host's
`~/.local/share/leyline/keys/<graph UUID>.key` privately to the corresponding
directory there (mode 0600). **Do not copy the host database.** Establish an SSH
forward, for example from the remote machine:

```sh
ssh -N -T -o ExitOnForwardFailure=yes \
  -L 127.0.0.1:19737:127.0.0.1:19737 user@SOURCE_HOST
leyline-qt --source '/path/to/copied/graph' --file-peer 127.0.0.1:19737
```

The initial page join requires matching source bytes and adopts the host's causal
origin. Refresh a stale initial copy from the host before joining. Do not edit
independent copies first and then connect them: different causal origins are
rejected while each side retains its local draft. Once a page has joined, it can
reopen and save offline, then reconnect. Pause sync is available per editor.
One-time joins may wait for bounded network requests; normal typing, autosaving,
polling and reconnects use a worker thread. Closing may wait for local durability.

Synchronization currently sends compressed whole-page causal state when its
revision changes (16 MiB transport cap; source pages have a 64 MiB parser cap).
Unchanged polls carry no document body. Concurrent text converges; source-level
concurrent structural changes do not yet have a semantic move/split policy.

An archive opened on a second machine stays read-only until explicitly replaced
with a source-directory replica. Relay/tunnel startup is explicit. The GTK lab's
user units are retired: `install-user.sh` stops and removes them (2026-10-26).
