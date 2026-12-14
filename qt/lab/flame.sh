#!/bin/bash
# flame.sh: makes a painted candle flame move, as the frames of an animated PNG.
#
#   flame.sh STILL NAME TIPX TIPY BASEX BASEY [FRAMES] [MS]
#
# STILL is the cut 500-wide picture; (TIPX,TIPY) the flame's tip and (BASEX,BASEY) the
# top of the wick in it. Writes, in the current folder, NAME/p-NNN.png (what each frame
# lays over the still), NAME/manifest for `leyline-apngtool join`, and NAME.png, the
# animation. Needs ImageMagick 7, oxipng and leyline-apngtool (on PATH, or APNGTOOL=).
# Scriptorium's three (docs/themes.md) were made with:
#   flame.sh still-niche.png  niche  379 145 379 200
#   flame.sh still-carved.png carved 380 174 380 226
#   flame.sh still-shelf.png  shelf  396 135 396 186
#
# The flame is the painter's own: each frame bends it (the wick end held, the tip moved,
# the body following as a reed does) and brightens or dims it with its height. A taller
# flame also throws a little more light around itself: a warm see-through disc over the
# still. Every motion is a sum of whole cycles over the loop, so the last frame meets
# the first, and every one is zero at frame 0, so the still IS frame 0.
set -eu
still=$(realpath "$1") name=$2 tx=$3 ty=$4 bx=$5 by=$6 frames=${7:-36} ms=${8:-90}
tool=${APNGTOOL:-leyline-apngtool}
out=$PWD/$name
mkdir -p "$out"
cd "$out"
find . -maxdepth 1 -name 'p-*.png' -delete

radius=110        # how far the flame's extra light reaches
light=${LIGHT:-0.07}        # how solid that light is at the flame, at its strongest
colour='rgb(255,176,84)'
half=18           # the cell that holds the flame: this far either side of the wick,
above=12          # this far above the tip,
below=3           # and this far below the wick's top

read -r w h <<< "$(magick identify -format '%w %h' "$still")"
cx=$bx cy=$(( (ty + by) / 2 ))
x0=$(( cx - radius < 0 ? 0 : cx - radius )) y0=$(( cy - radius < 0 ? 0 : cy - radius ))
x1=$(( cx + radius > w ? w : cx + radius )) y1=$(( cy + radius > h ? h : cy + radius ))
pw=$(( x1 - x0 )) ph=$(( y1 - y0 ))
cellx=$(( bx - half )) celly=$(( ty - above ))
cw=$(( 2 * half )) ch=$(( by - ty + above + below ))
ox=$(( cellx - x0 )) oy=$(( celly - y0 ))   # the cell within the lit region
hb=$(( by - celly )) len=$(( by - ty ))     # the wick's top in the cell, and the flame's length

magick "$still" -alpha off -crop "${pw}x${ph}+${x0}+${y0}" +repage region.png
magick "$still" -alpha off -crop "${cw}x${ch}+${cellx}+${celly}" +repage cell.png
# The light's shape, white at the flame, gone at the radius.
magick -size $(( 2 * radius ))x$(( 2 * radius )) radial-gradient:white-black -evaluate Pow 1.6 \
	-crop "${pw}x${ph}+$(( x0 - cx + radius ))+$(( y0 - cy + radius ))" +repage falloff.png
# The cell is solid but for a soft edge on its top and sides, where it is only wall.
magick -size "${cw}x${ch}" xc:black -fill white -draw "rectangle 4,4 $(( cw - 5 )),$(( ch - 1 ))" -blur 0x1.6 feather.png

echo "$ms" > manifest
awk -v n="$frames" -v hb="$hb" -v len="$len" -v cw="$cw" -v ch="$ch" -v half="$half" 'BEGIN {
	pi = 3.14159265358979
	for (i = 1; i < n; i++) {
		t = 2 * pi * i / n
		dx = 2.1 * sin(t) + 1.4 * sin(3 * t) + 0.7 * sin(7 * t)   # the tip sways
		dy = 2.8 * sin(2 * t) + 1.8 * sin(5 * t)                  # and rises (negative) or sinks
		glow = -dy / 4.4; if (glow < 0) glow = 0
		points = ""
		for (k = 1; k <= 4; k++) {   # along the flame: the higher, the further it moves
			f = k / 4
			points = points sprintf(" %d,%.2f %.2f,%.2f", half, hb - f * len, half + dx * f ^ 1.5, hb - f * len + dy * f)
		}
		# held still: the wick end, the cell corners and the middle of its sides
		fixed = sprintf("%d,%d %d,%d  %d,%d %d,%d  %d,%d %d,%d  %d,%d %d,%d", half, hb, half, hb, half - 10, hb, half - 10, hb, half + 10, hb, half + 10, hb, half, hb + 2, half, hb + 2)
		fixed = fixed sprintf("  0,0 0,0  %d,0 %d,0  0,%d 0,%d  %d,%d %d,%d  0,%d 0,%d  %d,%d %d,%d", cw - 1, cw - 1, ch - 1, ch - 1, cw - 1, ch - 1, cw - 1, ch - 1, ch / 2, ch / 2, cw - 1, ch / 2, cw - 1, ch / 2)
		printf "%03d|%.4f|%.2f|%s %s\n", i, glow, 100 - 1.5 * dy, fixed, points
	}
}' | while IFS='|' read -r i glow bright points; do
	# the bent flame, set into the region around it, with the frame's light over both
	magick cell.png -virtual-pixel edge -distort Shepards "$points" -modulate "$bright" bent.png
	magick -size "${pw}x${ph}" "xc:$colour" \( falloff.png -evaluate Multiply "$(awk -v g="$glow" -v l="$light" 'BEGIN { print g * l }')" \) \
		-alpha off -compose CopyOpacity -composite PNG32:light.png
	magick region.png bent.png -geometry "+${ox}+${oy}" -composite light.png -composite lit.png
	# what the frame lays over the still: the light, see-through, and in it the cell, solid
	magick light.png \( lit.png -crop "${cw}x${ch}+${ox}+${oy}" +repage feather.png -alpha off -compose CopyOpacity -composite \) \
		-geometry "+${ox}+${oy}" -compose Over -composite -trim PNG32:"p-$i.png"
	read -r px py <<< "$(magick identify -format '%X %Y' "p-$i.png" | tr -d '+')"
	magick "p-$i.png" +repage PNG32:"p-$i.png"
	echo "p-$i.png $(( x0 + px )) $(( y0 + py )) $ms" >> manifest
done
rm -f region.png cell.png falloff.png feather.png bent.png light.png lit.png
"$tool" join "$out.png" "$still" manifest
# The same file, smaller. oxipng keeps every frame as it was (compared frame for frame
# when this was written), and strips what the picture does not need.
oxipng -o 4 --strip safe -q "$out.png"
