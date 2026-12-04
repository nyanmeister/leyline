# Markdown staging: a read-only archive of a graph

`leyline graph-*` copies a graph's pages and journals, byte for byte, into one
immutable SQLite file with a link index and full-text search. It is a way to
inspect, search and carry a snapshot of a graph without touching the original.
`leyline-qt --archive FILE` reads such an archive; archives are never edited.
Everyday editing works on the Markdown files themselves and does not use this
([file editing](file-editing.md)).

```sh
leyline graph-import --graph /path/to/copied-graph --archive /path/to/new.sqlite
leyline graph-status --archive /path/to/new.sqlite
leyline graph-pages --archive /path/to/new.sqlite
leyline graph-blocks --archive /path/to/new.sqlite --page 'pages/Some Page.md'
leyline graph-backlinks --archive /path/to/new.sqlite --page 'Some Page'
leyline graph-search --archive /path/to/new.sqlite --query 'lantern'
leyline graph-export --archive /path/to/new.sqlite --output /path/to/new-directory
```

## What goes in

Only `pages/*.md` and `journals/*.md`, up to 64 MiB a file. Assets and
configuration stay outside the archive; references to them are kept as written.
Symlinked source files and directories are refused. Import refuses an existing
database and export refuses an existing directory, so nothing is ever replaced.

## What is preserved

Everything. CRLF and LF, byte-order marks, whitespace, code fences, properties,
syntax the parser does not know and file names come back from an export exactly
as they went in. The archive stores no digests of files or content.

Explicit block UUIDs survive unchanged. A block without one is given an
identity once, kept in that archive: importing the same files twice makes two
archives with different identities, not two replicas of one graph. Duplicate or
invalid UUIDs and repeated block properties are reported for review, never
silently replaced.

## What is indexed

Outline bullets, page links and tags, block references and embeds outside
fenced and inline code, and comma-separated `alias::` names (bracketed ones
included). Reference targets are compared in lower case. A bare `#tag` ends at
a period; a period belongs to a tag only inside `#[[brackets]]`. A page name
claimed by several pages is reported as ambiguous. Prose before a page's first
bullet is kept as source but is not an outline block in the archive's index.

Search is SQLite FTS5: `--query` takes an FTS5 expression. Search and backlinks
return at most 200 results with 500-character previews.

A fast way to ask how the parser reads something: import a one-page graph and
look at `graph-blocks --page pages/A.md | cat -A`.
