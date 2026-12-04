# Roadmap

The target is Logseq-style block editing of existing Markdown graphs, links and
backlinks, journals and search, in a native program, with several machines
editing the same graph. What exists is in the [README](../README.md) and
[file editing](file-editing.md). This page is what does not exist yet.

## Not built

- **Queries.** `{{query}}` and advanced queries are shown as text. The plan is
  simple queries first, then a stated subset of advanced queries.
- **A policy for concurrent structural edits.** Two machines typing in the same
  block converge. Two machines moving or splitting the same blocks at the same
  time have no semantic rule yet; see "Multiple machines" in
  [file editing](file-editing.md).
- **Incremental sync.** A changed page travels whole (compressed). Fine for
  notes, wasteful for very large pages.
- **Presence.** Nothing shows where another machine's caret is.
- **The whiteboard canvas.** Boards are read as pages of their cards
  ([whiteboards](whiteboards.md)); positions are not drawn.
- **TeX extras.** A formula inside a link's label; graph-wide macros (a graph
  using them would not read the same in Logseq); equation numbers that run
  across a page.
- **Not assessed at all:** PDF annotation, flashcards, the plugin API. Leyline
  does not claim the whole Logseq ecosystem.

## Shared wikis and permissions

A longer-term use is a wiki shared between people with different rights: a
game master and players, say, where one article holds facts everyone may read
beside notes only the game master sees. Nothing of this is implemented; today's
relay is a trusted personal protocol with no per-page or per-block permissions.
The requirement is recorded here so the design is not painted into a corner.

What it needs:

- Authenticated users, groups or roles, view rights and separate edit rights.
  Device and CRDT actor ids are not user identities and carry no authority.
- Page-to-block inheritance, explicit overrides, ownership, private by default,
  and a rule for a block moved between parents with different rights.
- Revocation and offline access spelled out: plaintext already delivered to an
  authorized device cannot be recalled.

Authorization has to govern storage and synchronization, not only rendering. A
reader's replica must never receive block bodies, history, tombstones,
attachments, titles or metadata the policy keeps private, and search,
backlinks, queries, previews and exports must follow the same rules. Hiding
rows in the interface over one shared document cannot provide this. The
candidates are separate permission-scoped documents behind a relay that
enforces access to them, or an encrypted document design; concurrent edits
within each permitted scope must still converge.

The access-control and document-partition model is to be decided before any
multi-user synchronization is built, and tested with two people editing shared
content while the private material stays absent from the other's database,
network payloads, history and derived views: block moves, permission changes,
offline edits, deleted content and denied updates included.
