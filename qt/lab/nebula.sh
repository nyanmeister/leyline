#!/usr/bin/env bash
# Build all three sidebar animations. The editor needs only the resulting PNGs.
set -euo pipefail
if [[ ${1:-} == --version ]]; then
	printf '%s\n' 'leyline-nebula builder 1.0.0'
	exit 0
fi
[[ $# == 1 ]] || { echo 'Usage: nebula.sh NEW-OUTPUT-DIRECTORY' >&2; exit 2; }
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
mkdir -- "$1"
g++ -std=c++17 -O3 -fopenmp -Wall -Wextra "$here/nebula.cpp" -o "$work/nebula"
"$work/nebula" --version
export OMP_NUM_THREADS=${OMP_NUM_THREADS:-4}
for name in nebula cinder veil; do
	"$work/nebula" "$name" |
		ffmpeg -n -loglevel error -f rawvideo -pixel_format rgba -video_size 250x800 \
			-framerate 20 -i - -pred none -compression_level 6 -plays 0 -f apng "$1/$name.png"
done
