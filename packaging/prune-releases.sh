#!/bin/sh
# prune-releases.sh: keep ~/.local/libexec/leyline/releases/ to the releases that can still
# matter and remove the rest. Both installers call it last (asked 2026-11-04: 145 releases,
# 1.6 G, on a root at 96.5%). Two families share the directory: "qt-VERSION-HASH" (leyline-qt)
# and "VERSION-HASH" (the leyline CLI). Per family a release stays when it is any of:
#   current   the one ~/.local/bin/<command> points at
#   previous  the one that ran before the last install ($data/leyline/previous[-qt]-release)
#   recent    among the KEEP most recently installed (directory mtime), default 8: a busy day
#             lands five to ten releases, and a rollback target older than that is a rebuild
#   in use    its binary is the /proc/*/exe of a live process (an open Leyline window)
#   kept      its version is listed in $data/leyline/keep-versions (one version per line, "#"
#             comments): the Linux build matching the last Windows zip lives here, since the
#             a Windows user's bug reports name that version (asked 2026-11-04); add the version when a
#             zip ships. $data/leyline/pinned does the same by full release name.
# Usage: prune-releases.sh [--dry-run] [--list] [--keep N]
set -eu
data=${XDG_DATA_HOME:-$HOME/.local/share}
releases="$HOME/.local/libexec/leyline/releases"
keep=8
dry=
list=
if [ "${1:-}" = --version ]; then echo 'leyline prune-releases 0.1.0'; exit 0; fi
while [ $# -gt 0 ]; do
    case "$1" in
        --dry-run) dry=1 ;;
        --list) list=1 ;;
        --keep) keep=${2:?--keep needs a count}; shift ;;
        *) echo "Unknown argument: $1" >&2; exit 2 ;;
    esac
    shift
done
[ -d "$releases" ] || exit 0
log() { printf '%s %s\n' "$(date -Is)" "$*" >> "$releases/prune.log"; }

# Every reason a release stays, as "name reason" lines. A name may appear more than once.
reasons=$(
    set +e  # a false test inside these loops is an answer, not a failure
    for command in leyline-qt leyline; do
        target=$(readlink "$HOME/.local/bin/$command" 2>/dev/null || true)
        case "$target" in "$releases"/*) echo "$(basename "$(dirname "$target")") current" ;; esac
    done
    for file in previous-qt-release previous-release; do
        target=$(cat "$data/leyline/$file" 2>/dev/null || true)
        case "$target" in "$releases"/*) echo "$(basename "$(dirname "$target")") previous" ;; esac
    done
    for family in qt- ''; do
        ls -1t "$releases" 2>/dev/null | while read -r name; do
            [ -d "$releases/$name" ] || continue
            case "$family" in
                qt-) case "$name" in qt-*) echo "$name recent" ;; esac ;;
                '')  case "$name" in qt-*) ;; *) echo "$name recent" ;; esac ;;
            esac
        done | head -n "$keep"
    done
    for exe in /proc/[0-9]*/exe; do
        target=$(readlink "$exe" 2>/dev/null || true)
        case "$target" in "$releases"/*) echo "$(basename "$(dirname "$target")") in-use" ;; esac
    done
    if [ -f "$data/leyline/keep-versions" ]; then
        sed 's/#.*//' "$data/leyline/keep-versions" | tr -s ' \t' '\n' | grep -v '^$' | while read -r version; do
            for name in "$releases/qt-$version-"* "$releases/$version-"*; do
                [ -d "$name" ] && echo "$(basename "$name") kept-version"
            done
        done
    fi
    if [ -f "$data/leyline/pinned" ]; then
        sed 's/#.*//' "$data/leyline/pinned" | tr -s ' \t' '\n' | grep -v '^$' | while read -r name; do
            [ -d "$releases/$name" ] && echo "$name pinned"
        done
    fi
)
removed=0
for dir in "$releases"/*/; do
    [ -d "$dir" ] || continue
    name=$(basename "$dir")
    why=$(printf '%s\n' "$reasons" | awk -v n="$name" '$1 == n { printf "%s ", $2 }')
    if [ -n "$why" ]; then
        [ -n "$list" ] && echo "keep   $name  ($why)"
        continue
    fi
    if [ -n "$dry" ] || [ -n "$list" ]; then
        echo "remove $name"
    else
        rm -rf -- "${releases:?}/${name:?}"
        log "removed $name"
    fi
    removed=$((removed + 1))
done
[ -z "$dry" ] && [ -z "$list" ] && [ "$removed" -gt 0 ] && echo "Pruned $removed old release(s); $(ls -1 "$releases" | grep -c -- '-') remain." || true
