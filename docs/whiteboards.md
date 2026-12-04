# Whiteboards

Decided 2026-11-04 with the owner. Logseq whiteboards (`whiteboards/*.edn`, tldraw shapes) are
read by Leyline and shown as pages; Leyline never writes a `.edn`, so Logseq stays the board
editor and the layout in the file is untouched. The canvas view is the next design, below.

## What ships now (engine 0.7.33, Qt 0.7.90)

- The index reads every `whiteboards/*.edn` and makes a page of it: the board's title, a block per
  shape in reading order (portals as `{{embed [[Page]]}}` or `{{embed ((uuid))}}`, a collapsed
  portal as a plain link, text shapes and box labels as text), and a closing line counting the
  shapes with no page card (lines, images, media). Boards whose name is a UUID (Logseq's untitled
  and tutorial boards) are skipped; a board that does not parse is skipped, never fails the open.
- Reading order follows the layout: shapes sorted top to bottom, grouped into rows (a shape joins a
  row while its top is above the row's lowest bottom), each row left to right.
- Because the page is ordinary Markdown to the index, a board resolves as `[[Name]]`, shows in
  search and the graph, and every page it portals lists the board under Linked References.
- Cards edit their own pages in place, as embeds do. The board page itself is read-only: an edit
  attempt says "Whiteboards are laid out in Logseq; open a card's page to edit it". Rename, Trash
  and aliases are disabled for boards; the file is never written.

## Next design: the canvas with snapping (not built)

The owner wants the positions kept and shown, and to line cards up. Sketch, so the next instance
starts from a shape rather than a blank page:

- **View.** A `QGraphicsView` over a scene; each portal is a `QGraphicsProxyWidget` hosting the
  same card widget the outline renders for an embed, placed at `:point` with `:size`; text and box
  shapes as plain items; lines as paths with the recorded handles and arrow decorations; images
  from `:assets` (data URIs or files). Wheel zooms around the pointer, drag pans, and a toggle on the
  board page switches between the page form (what ships now) and the canvas.
- **Snapping.** While a card is dragged, its edges and centre lines are compared with every other
  shape's edges and centre lines; within 8 screen px the card jumps to align and a thin guide line
  is drawn across the two, horizontally or vertically (tldraw's own behaviour as remembered, unverified; and what the owner
  asked for: "so the items line up with each other horizontally or vertically"). Alt disables it.
  Equal-gap snapping (three cards evenly spaced) is a later nicety.
- **Writing the file.** Moving a card means writing the `.edn`. Do it as a round trip that keeps
  every key it does not understand: read the whole document into the EDN value tree, change only
  `:point` (and `:size` on resize) of the moved shape, bump that shape's `:nonce`, and the page map's
  `:nonce`, write through a temp file + rename. Logseq's file watcher picks it up. Until a real
  Logseq has been seen accepting such a file, keep the writer behind an Advanced switch.
- **Collaboration.** The file is whole-file synced by the rsync; two machines moving cards at once
  is last-writer-wins on the whole board. Treat a board like a page the lifecycle already
  understands (Trash to `.recycle` with a record) once the writer exists; before that, boards stay
  outside Trash.
- **Not planned.** Drawing tools, new portals from inside Leyline, freehand. Logseq does those.
