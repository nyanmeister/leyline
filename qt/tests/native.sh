#!/bin/bash
# Native input tests always own their display, keymap and runtime directories.
set -euo pipefail
if [[ ${1:-} == --version ]]; then
    echo 'leyline native Qt test runner 1.0.0'
    exit 0
fi
tests=$(cd -- "$(dirname -- "$0")" && pwd)
build=$(realpath -- "${1:-$tests/../build}")
if (( $# )); then shift; fi
for tool in Xvfb openbox xdpyinfo setxkbmap xdotool xauth mcookie; do
    command -v "$tool" >/dev/null || { echo "Missing test dependency: $tool" >&2; exit 1; }
done
[[ -x $build/leyline-editing-tests && -x $build/leyline-qt-tests ]] || {
    echo "Build both Qt test binaries in $build first" >&2; exit 1;
}
scratch=$(mktemp -d /tmp/leyline-native.XXXXXX)
xvfb_pid=''
wm_pid=''
cleanup() {
    if [[ -n $wm_pid ]]; then
        kill "$wm_pid" 2>/dev/null || true
        wait "$wm_pid" 2>/dev/null || true
    fi
    if [[ -n $xvfb_pid ]]; then
        kill "$xvfb_pid" 2>/dev/null || true
        wait "$xvfb_pid" 2>/dev/null || true
    fi
    rm -rf -- "$scratch"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
mkdir -m700 "$scratch/runtime"
mkdir "$scratch/config" "$scratch/data" "$scratch/cache" "$scratch/state"
export XDG_RUNTIME_DIR="$scratch/runtime" XDG_CONFIG_HOME="$scratch/config"
export XDG_DATA_HOME="$scratch/data" XDG_CACHE_HOME="$scratch/cache" XDG_STATE_HOME="$scratch/state"
unset DBUS_SESSION_BUS_ADDRESS
export QT_QPA_PLATFORM=xcb QT_IM_MODULE=compose LEYLINE_COMPOSE_TEST=1
export LC_ALL=C.UTF-8 XCOMPOSEFILE="$tests/Compose"
# A fixed free display avoids Xvfb's unbounded displayfd search if sockets are denied.
display_number=90
while [[ -e /tmp/.X${display_number}-lock || -S /tmp/.X11-unix/X${display_number} ]]; do
    ((display_number+=1))
done
export DISPLAY=:$display_number
export XAUTHORITY="$scratch/authority"
touch "$XAUTHORITY"
xauth -f "$XAUTHORITY" add "$DISPLAY" . "$(mcookie)"
Xvfb "$DISPLAY" -auth "$XAUTHORITY" -screen 0 1600x1000x24 -nolisten tcp -noreset >"$scratch/xvfb.log" 2>&1 &
xvfb_pid=$!
ready=false
for ((i=0; i<50; i++)); do
    kill -0 "$xvfb_pid" 2>/dev/null || break
    if xdpyinfo >/dev/null 2>&1; then ready=true; break; fi
    sleep .1
done
if [[ $ready != true ]]; then
    head -30 "$scratch/xvfb.log" >&2
    echo 'Could not start private Xvfb; check permission to create local X11 sockets.' >&2
    exit 1
fi
setxkbmap -layout us -option '' -option compose:ralt
openbox >"$scratch/openbox.log" 2>&1 &
wm_pid=$!
sleep .3
kill -0 "$wm_pid"
printf 'Native Qt tests: DISPLAY=%s Xvfb=%s openbox=%s\n' "$DISPLAY" "$xvfb_pid" "$wm_pid"
if (( $# )); then
    "$build/leyline-editing-tests" -nocrashhandler "$@"
else
    status=0
    "$build/leyline-editing-tests" -nocrashhandler || status=1
    "$build/leyline-qt-tests" -nocrashhandler || status=1
    exit "$status"
fi
