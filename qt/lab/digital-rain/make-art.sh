#!/bin/bash
# make-art.sh: draws Phosphor's Computer Terminal (qt/themes/phosphor/computer-terminal.png),
# green characters falling behind the sidebar, as an animated PNG that loops without a seam.
#
#   make-art.sh OUTPUT.png
#
# render.rs lays the streams out and writes the frames; the characters come from Noto
# Sans CJK (LEYLINE_RAIN_FONT names another font file). Needs rustc, ImageMagick 7 and ffmpeg.
set -euo pipefail

if [[ ${1:-} == --version ]]; then
	printf '%s\n' 'leyline-digital-rain builder 1.0.0'
	exit 0
fi
[[ $# == 1 ]] || { printf '%s\n' 'Usage: make-art.sh OUTPUT.png' >&2; exit 2; }
out=$(realpath -m -- "$1")
src=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
font=${LEYLINE_RAIN_FONT:-/usr/share/fonts/noto-cjk/NotoSansCJK-Medium.ttc}
scratch=$(mktemp -d)
trap 'rm -rf -- "$scratch"' EXIT

rustc -C opt-level=3 -D warnings "$src/render.rs" -o "$scratch/render"
for glyph in ア カ キ ケ コ シ ス セ ソ タ チ ツ テ ト ナ ニ ネ ハ ヒ フ ホ ミ ム メ モ ヤ ユ ヨ ラ リ ロ ワ ヲ ン A E F H K N R X Z 0 1 2 3 4 5 6 7 8 9 : + =; do
	magick -size 20x20 xc:black -font "$font" -pointsize 16 -gravity center \
		-fill white -annotate +0+0 "$glyph" -depth 8 gray:-
done > "$scratch/glyphs.gray"

"$scratch/render" "$scratch/glyphs.gray" |
	ffmpeg -n -hide_banner -loglevel error -f rawvideo -pixel_format pal8 \
		-video_size 400x1152 -framerate 25/2 -i - \
		-pred mixed -compression_level 8 -plays 0 -f apng "$out"
