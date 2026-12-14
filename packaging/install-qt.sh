#!/bin/sh
# Leyline Qt installer. Local state is moved intact by migrate-name.sh.
set -eu
data=${XDG_DATA_HOME:-$HOME/.local/share}
config=${XDG_CONFIG_HOME:-$HOME/.config}
if [ "${1:-}" = --version ]; then
    echo 'leyline-qt user installer 0.5.0'
    exit 0
fi
# Earlier versions took a host|guest word first; it is accepted and ignored so
# existing deploy scripts keep working.
case "${1:-}" in host|guest) shift ;; esac
binary=${1:?Usage: install-qt.sh BINARY (the verified release binary)}
packaging=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
for command in leyline-qt; do
    path="$HOME/.local/bin/$command"
    if [ -e "$path" ] && [ ! -L "$path" ]; then
        echo "Refusing to replace an unrelated $command executable" >&2
        exit 1
    fi
done
hash=$(sha256sum "$binary" | cut -d ' ' -f 1) # hash inventory H4
build=$(CDPATH= cd -- "$(dirname -- "$binary")" && pwd)
# Pictures are optional and change independently of the binary. Give each
# combination a separate release so changing packs cannot alter a rollback.
if [ -d "$build/sidebar-art" ]; then
    pictures=$(cd "$build" && export LC_ALL=C && sha256sum sidebar-art/*/*.png)
    hash=$(printf '%s\n%s\n' "$hash" "$pictures" | sha256sum | cut -d ' ' -f 1)
fi
version=$("$binary" --version | cut -d ' ' -f 2)
"$packaging/migrate-name.sh"
release="$HOME/.local/libexec/leyline/releases/qt-$version-$hash"
mkdir -p "$release" "$HOME/.local/bin" "$data/leyline" "$data/applications"
if [ ! -e "$release/leyline-qt" ]; then
    if [ -d "$build/sidebar-art" ]; then
        (cd "$build"
         for picture in sidebar-art/*/*.png; do
             install -D -m 644 "$picture" "$release/$picture"
         done)
    fi
    install -m 755 "$binary" "$release/leyline-qt"
fi
previous=''
for command in leyline-qt; do
    if [ -L "$HOME/.local/bin/$command" ]; then
        previous=$(readlink "$HOME/.local/bin/$command")
        break
    fi
done
case "$previous" in
    "$HOME/.local/libexec/wireleaf/"*) previous="$HOME/.local/libexec/leyline/${previous#"$HOME/.local/libexec/wireleaf/"}" ;;
esac
if [ -n "$previous" ] && [ "$previous" != "$release/leyline-qt" ]; then
    printf '%s\n' "$previous" > "$data/leyline/previous-qt-release"
fi
for command in leyline-qt; do
    ln -sfn "$release/leyline-qt" "$HOME/.local/bin/$command"
done
if [ -L "$HOME/.local/bin/wireleaf-qt" ]; then
    case "$(readlink "$HOME/.local/bin/wireleaf-qt")" in
        "$HOME/.local/libexec/wireleaf/releases/"*|"$HOME/.local/libexec/leyline/releases/"*) rm "$HOME/.local/bin/wireleaf-qt" ;;
    esac
fi
if grep -q '/.local/bin/leyline-qt' "$HOME/.local/bin/wireleaf-qt-review" 2>/dev/null; then
    rm "$HOME/.local/bin/wireleaf-qt-review"
fi
# Earlier versions installed a second launcher that opened one fixed graph. The
# graph chooser does that for any graph, so the launcher is retired where this
# installer wrote it: the script, its desktop entry and the role file it read.
for stale in "$HOME/.local/bin/leyline-qt-review" "$data/applications/leyline-qt-review.desktop"; do
    if grep -q '/.local/bin/leyline-qt' "$stale" 2>/dev/null; then rm "$stale"; fi
done
rm -f "$data/leyline/role"
# The icon the desktop entry names, in the sizes a launcher or panel asks for.
for sized in "$packaging"/../qt/assets/hicolor/*; do
    install -D -m 644 "$sized/apps/leyline.png" "$data/icons/hicolor/$(basename "$sized")/apps/leyline.png"
done
touch "$data/icons/hicolor" # a changed date is what tells icon caches to look again
# The one launcher. A bare start shows the graph chooser, then the graph picked there.
cat > "$data/applications/leyline.desktop" <<DESKTOP
[Desktop Entry]
Type=Application
Name=Leyline
Comment=Open or create a graph of notes
Exec=$HOME/.local/bin/leyline-qt
Icon=leyline
Terminal=false
Categories=Office;
DESKTOP
if grep -q '/.local/bin/leyline-qt-review' "$data/applications/wireleaf-qt-review.desktop" 2>/dev/null; then
    rm "$data/applications/wireleaf-qt-review.desktop"
fi
"$HOME/.local/bin/leyline-qt" --version

# Keep the releases directory to the ones that still matter (prune-releases.sh explains which).
"$packaging/prune-releases.sh"
