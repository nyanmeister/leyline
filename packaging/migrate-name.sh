#!/bin/sh
# One-time local path migration. Serialized graph/protocol identities stay intact.
set -eu
if [ "${1:-}" = --version ]; then
    echo 'leyline name migration 1.0.0'
    exit 0
fi
[ "$#" -eq 0 ] || { echo 'Usage: migrate-name.sh [--version]' >&2; exit 1; }
data=${XDG_DATA_HOME:-$HOME/.local/share}
config=${XDG_CONFIG_HOME:-$HOME/.config}
cache=${XDG_CACHE_HOME:-$HOME/.cache}
state=${XDG_STATE_HOME:-$HOME/.local/state}
libexec=$HOME/.local/libexec
needed=false
for base in "$data" "$config" "$cache" "$state" "$libexec"; do
    for name in wireleaf leyline; do
        [ ! -L "$base/$name" ] || { echo "Refusing symlink: $base/$name" >&2; exit 1; }
    done
    if [ -e "$base/wireleaf" ]; then
        [ ! -e "$base/leyline" ] || { echo "Both $base/wireleaf and $base/leyline exist; reconcile them before upgrading" >&2; exit 1; }
        needed=true
    fi
done
# Moving an open SQLite database can split its WAL/locking state. Require a quiet
# application, including CLI relays; do not terminate a user's editor for them.
command -v pgrep >/dev/null || { echo 'pgrep is needed to check for open editors' >&2; exit 1; }
if [ "$needed" = true ] && pgrep -u "$(id -u)" -x 'leyline|leyline-qt|wireleaf|wireleaf-qt' >/dev/null; then
    echo 'Close Leyline editors and relays before migrating their local databases' >&2
    exit 1
fi
for unit in wireleaf-lab-relay wireleaf-lab-tunnel; do
    if command -v systemctl >/dev/null && systemctl --user is-active --quiet "$unit.service" 2>/dev/null; then
        echo "Stop $unit.service before migrating" >&2; exit 1
    fi
    for link in "$config"/systemd/user/*.wants/"$unit.service"; do
        if [ -L "$link" ] || [ -e "$link" ]; then
            echo "Disable $unit.service before migrating; re-enable its leyline equivalent afterwards" >&2; exit 1
        fi
    done
done
settings="$config/wireleaf"
if [ ! -d "$settings" ]; then settings="$config/leyline"; fi
for name in wireleaf.conf wireleaf-qt.conf; do
    old="$settings/$name"
    new="$settings/$(printf '%s' "$name" | sed 's/wireleaf/leyline/')"
    if [ -e "$old" ] && [ -e "$new" ]; then echo "Both settings files exist: $old and $new" >&2; exit 1; fi
done
for base in "$data" "$config" "$cache" "$state" "$libexec"; do
    if [ -e "$base/wireleaf" ]; then
        mv -- "$base/wireleaf" "$base/leyline"
        printf 'Moved %s/wireleaf -> %s/leyline\n' "$base" "$base"
    fi
done
for name in wireleaf.conf wireleaf-qt.conf; do
    old="$config/leyline/$name"
    if [ -f "$old" ]; then mv -- "$old" "$config/leyline/$(printf '%s' "$name" | sed 's/wireleaf/leyline/')"; fi
done
for marker in previous-release previous-qt-release; do
    path="$data/leyline/$marker"
    if [ -f "$path" ]; then
        # These markers are one absolute executable path, not source or state.
        old=$(cat "$path")
        case "$old" in
            "$libexec/wireleaf/"*) printf '%s\n' "$libexec/leyline/${old#"$libexec/wireleaf/"}" > "$path" ;;
        esac
    fi
done
# The GTK archive browser is gone (2026-10-26): a review
# launcher that execs `browse` cannot work, so it is retired, not renamed.
for launcher in "$data"/applications/wireleaf-*.desktop "$data"/applications/leyline-*.desktop; do
    [ -f "$launcher" ] || continue
    if grep -Fq '/.local/bin/wireleaf browse' "$launcher" 2>/dev/null || grep -Fq '/.local/bin/leyline browse' "$launcher" 2>/dev/null; then
        rm -- "$launcher"
    fi
done
