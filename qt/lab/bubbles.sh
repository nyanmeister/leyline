#!/usr/bin/env bash
# Render both sidebar loops. Needs rustc, ImageMagick 7, pngquant and ffmpeg.
set -euo pipefail
if [[ ${1:-} == --version ]]; then
	printf '%s\n' 'leyline-bubbles builder 1.1.0'
	exit 0
fi
[[ $# == 1 ]] || { echo 'Usage: bubbles.sh OUTPUT-DIRECTORY' >&2; exit 2; }
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
mkdir -p "$1"
rustc --edition 2021 -O -D warnings "$here/bubbles.rs" -o "$work/bubbles"
for variant in day night; do
	# Sample four phases together so both pale rainbow arcs and deep shadows
	# have representatives, including the partial alpha at the sidebar foot.
	# These exact phases pin the quantized colours of the still and the loop.
	for frame in 0 76 150 226; do
		"$work/bubbles" "$variant" "$frame"
	done | magick -size 250x3000 -depth 8 rgba:- png:- |
		pngquant --speed 3 --nofs 256 - |
		magick png:- -unique-colors -depth 8 rgba:- > "$work/table"
	"$work/bubbles" "$variant" --palette "$work/table" |
		ffmpeg -n -loglevel error -f rawvideo -pixel_format pal8 -video_size 250x750 \
			-framerate 25 -i - -pred mixed -compression_level 7 -plays 0 -f apng "$1/$variant.png"
done
