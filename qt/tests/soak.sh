#!/bin/bash
# Freeze soak runner (asked 2026-10-27): every pattern of leyline-soak, each in
# its own process, each twice, on a private Xvfb + openbox (never the live
# desktop). Results: one RESULT line per run in $runs/summary.txt, full logs in
# $runs/<pattern>-r<N>/.
#   soak.sh <build-dir> [seconds] [patterns...]
set -uo pipefail
if [[ ${1:-} == --version ]]; then echo 'leyline soak runner 1.0.0'; exit 0; fi
build=$(realpath -- "${1:?build directory}")
seconds=${2:-60}
shift 2 2>/dev/null || shift $#
patterns=("$@")
(( ${#patterns[@]} )) || patterns=(append rewrite rename-over delete-recreate rsync-over pingpong rapid typing
    close-under-write flock-holder cli-peer-shared cli-peer-separate not-a-file other-page)
runs=${SOAK_RUNS:-/tmp/leyline-freeze/runs}
display=${SOAK_DISPLAY:-:97}
repeat=${SOAK_REPEAT:-2}
export LEYLINE_CLI=${LEYLINE_CLI:-$(realpath -- "$(dirname -- "$0")/../../target/release/leyline")}
for tool in Xvfb openbox xdpyinfo xauth mcookie eu-stack flock rsync; do
    command -v "$tool" >/dev/null || { echo "Missing: $tool" >&2; exit 1; }
done
[[ -x $build/leyline-soak ]] || { echo "Build leyline-soak in $build first" >&2; exit 1; }
mkdir -p "$runs"
scratch=$(mktemp -d /tmp/leyline-soak.XXXXXX)
xvfb_pid='' wm_pid=''
cleanup() {
    [[ -n $wm_pid ]] && { kill "$wm_pid" 2>/dev/null; wait "$wm_pid" 2>/dev/null; }
    [[ -n $xvfb_pid ]] && { kill "$xvfb_pid" 2>/dev/null; wait "$xvfb_pid" 2>/dev/null; }
    rm -rf -- "$scratch"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
mkdir -m700 "$scratch/runtime"
export XDG_RUNTIME_DIR="$scratch/runtime" DISPLAY=$display XAUTHORITY="$scratch/authority"
unset DBUS_SESSION_BUS_ADDRESS
export QT_QPA_PLATFORM=xcb QT_QPA_PLATFORMTHEME=lxqt LC_ALL=C.UTF-8
touch "$XAUTHORITY"
xauth -f "$XAUTHORITY" add "$DISPLAY" . "$(mcookie)"
Xvfb "$DISPLAY" -auth "$XAUTHORITY" -screen 0 1600x1000x24 -nolisten tcp -noreset >"$scratch/xvfb.log" 2>&1 &
xvfb_pid=$!
for ((i=0; i<50; i++)); do xdpyinfo >/dev/null 2>&1 && break; /usr/bin/sleep .1; done
xdpyinfo >/dev/null 2>&1 || { cat "$scratch/xvfb.log" >&2; exit 1; }
openbox >"$scratch/openbox.log" 2>&1 &
wm_pid=$!
/usr/bin/sleep .3
echo "soak: DISPLAY=$DISPLAY Xvfb=$xvfb_pid openbox=$wm_pid seconds=$seconds runs=$runs" | tee -a "$runs/summary.txt"
for pattern in "${patterns[@]}"; do
    for ((r=1; r<=repeat; r++)); do
        dir="$runs/$pattern-r$r"
        rm -rf -- "$dir"; mkdir -p "$dir"
        started=$(date +%T)
        # A hard ceiling well past the pattern's own length: the harness watches
        # itself, this only catches a harness bug.
        timeout -s KILL $((seconds + 240)) "$build/leyline-soak" "$pattern" "$seconds" "$dir" \
            >"$dir/stdout.txt" 2>"$dir/stderr.txt"
        rc=$?
        line=$(grep -m1 '^RESULT' "$dir/stdout.txt" || echo "RESULT $pattern outcome=crash/no-result rc=$rc")
        echo "$started r$r rc=$rc $line" | tee -a "$runs/summary.txt"
        # The graph copy is 121 MB of RAM on tmpfs; keep it only as evidence.
        cp -- "$dir/graph/pages/Monsters.md" "$dir/graph/pages/Fireball!.md" "$dir/" 2>/dev/null
        (( rc == 0 )) && [[ -z ${SOAK_KEEP:-} ]] && rm -rf -- "$dir/graph" "$dir/peer/data"
    done
done
