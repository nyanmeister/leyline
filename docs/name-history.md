# Historical name and persistent compatibility

The project began as **Wireleaf**. It became **Leyline** on 2026-10-19; release
0.7.0 (2026-10-20) completes the source, folder, launcher and local-storage rename.
Everything current is `leyline`. This page matters only to an installation that
predates the rename, and to anyone who meets `wireleaf` in a persisted format
tag and wonders whether it can be changed (it cannot; see below).

## Upgrading a machine

Close all editors and relays, then use both user installers. Their shared
`packaging/migrate-name.sh` moves `wireleaf` to `leyline` under the XDG data,
configuration, cache and state roots, plus `~/.local/libexec`. This is an in-place
rename: SQLite databases, WAL/SHM/lock files, keys, recovery drafts, image caches,
release packages and file permissions travel together. Existing settings become
`leyline/leyline.conf`. Two existing directories are an error, never an implicit
merge. A partially completed move can be rerun.

The installers create only current command, desktop and service names, and remove
recognized old installed launchers/units. Old enabled lab units must first be
stopped and disabled; re-enable their `leyline-lab-*` replacements if wanted.
Installation does not start a relay. Re-pin renamed desktop launchers if needed.

Installing a standalone new binary without the migration is not an upgrade: it
would use a new data path. Keep local replica databases on their own machine;
never copy one to another machine as part of this rename.

## Persisted identities

New graphs use `logseq/leyline.id`. An existing `logseq/wireleaf.id` is read in
place: its UUID is preserved and no second marker is created. If both exist they
must agree. Copy the marker present in the graph when setting up another replica.
This lets previous clients and local recovery continue to address the same data.

The serialized format tags `wireleaf-file-v1`, `wireleaf-source-archive-v1` and
`wireleaf-lab-v1`, and the lab's `wireleaf-genesis-v1` actor plus original greeting,
remain historical compatibility bytes. Changing them would reject existing files
or create a different causal genesis. They are not active product names.

## Rollback

Keep the previous verified releases. With editors/relays closed, an older binary
can use the moved database explicitly via `--db` (and an existing historical graph
marker). For a complete rollback to pre-0.7 defaults, reverse the directory and
settings-filename moves, rewrite the release pointer prefix, restore the old
launchers/unit definitions from the previous source commit and repoint executable
symlinks. Never create a second local database to stand in for an existing replica.
Do not run older clients on a new `leyline.id` graph without supplying its existing
UUID under their historical marker name; otherwise they would create another ID.
