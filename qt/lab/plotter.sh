#!/usr/bin/env bash
# Render Plotter at twice the sidebar width. Needs librsvg, DejaVu Sans Mono and ffmpeg.
set -euo pipefail
if [[ ${1:-} == --version ]]; then
	printf '%s\n' 'leyline-plotter builder 1.0.0'
	exit 0
fi
[[ $# == 1 ]] || { echo 'Usage: plotter.sh OUTPUT.png' >&2; exit 2; }
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT

rsvg-convert -z 2 "$here/plotter.svg" -o "$work/screen.png"
rsvg-convert -o "$work/beacon.png" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" width="44" height="44">
	<radialGradient id="halo">
		<stop stop-color="#fff09b"/>
		<stop offset="1" stop-color="#ff8c00" stop-opacity="0"/>
	</radialGradient>
	<circle cx="22" cy="22" r="22" fill="url(#halo)"/>
	<circle cx="22" cy="22" r="13" stroke="#ffbb43" stroke-width="2" fill="none"/>
	<circle cx="22" cy="22" r="6.5" fill="#fff3af"/>
</svg>
SVG

# The orbit in plotter.svg is an 88 by 23 radius ellipse tilted 22 - 56 degrees.
# Frame zero doubles as the still. Stop one step short of repeating it at the seam.
angle='(PI/6+2*PI*(n-1)/160)'
tilt='(-34*PI/180)'
x="338+176*cos($angle)*cos($tilt)-46*sin($angle)*sin($tilt)"
y="290+176*cos($angle)*sin($tilt)+46*sin($angle)*cos($tilt)"
ffmpeg -n -loglevel error -loop 1 -framerate 25/2 -i "$work/screen.png" -i "$work/beacon.png" \
	-filter_complex "overlay=x='round($x-w/2)':y='round($y-h/2)':format=rgb,format=rgba" \
	-frames:v 160 -pred mixed -compression_level 8 -plays 0 -f apng "$1"
