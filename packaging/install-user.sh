#!/bin/sh
# Leyline release installer. Run with editors closed when migrating old paths.
set -eu
data=${XDG_DATA_HOME:-$HOME/.local/share}
config=${XDG_CONFIG_HOME:-$HOME/.config}
if [ "${1:-}" = --version ]; then
    echo 'leyline user installer 0.4.0'
    exit 0
fi
# Earlier versions took a host|guest word first; it is accepted and ignored so
# existing deploy scripts keep working.
case "${1:-}" in host|guest) shift ;; esac
binary=${1:?Usage: install-user.sh BINARY (the verified release binary)}
packaging=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
for command in leyline; do
    path="$HOME/.local/bin/$command"
    if [ -e "$path" ] && [ ! -L "$path" ]; then
        echo "Refusing to replace an unrelated $command executable" >&2
        exit 1
    fi
done
hash=$(sha256sum "$binary" | cut -d ' ' -f 1) # hash inventory H1
version=$("$binary" --version | cut -d ' ' -f 2)
"$packaging/migrate-name.sh"
release="$HOME/.local/libexec/leyline/releases/$version-$hash"
mkdir -p "$release" "$HOME/.local/bin" "$data/leyline" "$data/applications"
if [ ! -e "$release/leyline" ]; then
    install -m 755 "$binary" "$release/leyline"
fi
previous=''
for command in leyline; do
    if [ -L "$HOME/.local/bin/$command" ]; then
        previous=$(readlink "$HOME/.local/bin/$command")
        break
    fi
done
case "$previous" in
    "$HOME/.local/libexec/wireleaf/"*) previous="$HOME/.local/libexec/leyline/${previous#"$HOME/.local/libexec/wireleaf/"}" ;;
esac
if [ -n "$previous" ] && [ "$previous" != "$release/leyline" ]; then
    printf '%s\n' "$previous" > "$data/leyline/previous-release"
fi
for command in leyline; do
    ln -sfn "$release/leyline" "$HOME/.local/bin/$command"
done
if [ -L "$HOME/.local/bin/wireleaf" ]; then
    case "$(readlink "$HOME/.local/bin/wireleaf")" in
        "$HOME/.local/libexec/wireleaf/releases/"*|"$HOME/.local/libexec/leyline/releases/"*) rm "$HOME/.local/bin/wireleaf" ;;
    esac
fi
if grep -q '/.local/bin/leyline' "$HOME/.local/bin/wireleaf-lab" 2>/dev/null; then
    rm "$HOME/.local/bin/wireleaf-lab"
fi
# The GTK lab GUI was removed on 2026-10-26: retire its
# launcher, desktop entry and user units where an earlier release installed them.
# Only files this installer wrote are touched; lab.sqlite and relay.sqlite stay.
reload=
for unit in leyline-lab-tunnel leyline-lab-relay wireleaf-lab-tunnel wireleaf-lab-relay; do
    path="$config/systemd/user/$unit.service"
    if grep -q '^Description=Leyline ' "$path" 2>/dev/null; then
        systemctl --user stop "$unit.service" 2>/dev/null || true
        systemctl --user disable "$unit.service" 2>/dev/null || true
        rm "$path"
        reload=1
    fi
done
[ -z "$reload" ] || systemctl --user daemon-reload
for path in "$HOME/.local/bin/leyline-lab" "$HOME/.local/bin/wireleaf-lab"; do
    if grep -q '/.local/bin/leyline" gui\|/.local/bin/wireleaf" gui' "$path" 2>/dev/null; then rm "$path"; fi
done
for path in "$data/applications/leyline-lab.desktop" "$data/applications/wireleaf-lab.desktop"; do
    if grep -q '^Exec=.*/.local/bin/\(leyline\|wireleaf\)-lab$' "$path" 2>/dev/null; then rm "$path"; fi
done
"$HOME/.local/bin/leyline" --version
sha256sum "$HOME/.local/bin/leyline" # hash inventory H2

# Keep the releases directory to the ones that still matter (prune-releases.sh explains which).
"$packaging/prune-releases.sh"
