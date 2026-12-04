#!/usr/bin/env bash
# float.sh: run a lab window on the owner's desktop as a centred, focused i3
# floating window, and record its PID so the next round (or --close) can take
# it down by PID and nothing else.
#
#   float.sh [-t TITLE] [-s WxH] -- COMMAND [ARGS...]
#   float.sh --close
#
# Mirrors ~/.claude/skills/mockup/scripts/show.sh (feh sheets); same i3 dance,
# same reason: a new window under i3 is tiled and hides as a tab behind
# whatever is being watched.
set -euo pipefail

PIDFILE="${XDG_RUNTIME_DIR:-/tmp}/leyline-lab.pid"
export DISPLAY="${LAB_DISPLAY:-:0}" XAUTHORITY="${XAUTHORITY:-$HOME/.Xauthority}"

close_previous() {
    [[ -r "$PIDFILE" ]] || return 0
    local pid; pid=$(<"$PIDFILE")
    if [[ -n "$pid" ]] && [[ "$(ps -o comm= -p "$pid" 2>/dev/null)" == leyline-lab ]]; then
        kill "$pid" && echo "closed previous lab window (pid $pid)"
    fi
    rm -f "$PIDFILE"
}

if [[ "${1:-}" == "--close" ]]; then close_previous; exit 0; fi

title="Leyline lab"; size="1560x520"
while getopts 't:s:' opt; do
    case $opt in
        t) title=$OPTARG ;;
        s) size=$OPTARG ;;
        *) exit 2 ;;
    esac
done
shift $((OPTIND - 1))
[[ "${1:-}" == "--" ]] && shift
(( $# >= 1 )) || { echo "need a command after --" >&2; exit 2; }
ww=${size%x*}; wh=${size#*x}

mon=$(xrandr --listmonitors 2>/dev/null | awk '/\*/ {print $3; exit}')
if [[ $mon =~ ^([0-9]+)/[0-9]+x([0-9]+)/[0-9]+\+([0-9]+)\+([0-9]+)$ ]]; then
    mw=${BASH_REMATCH[1]}; mh=${BASH_REMATCH[2]}; mx=${BASH_REMATCH[3]}; my=${BASH_REMATCH[4]}
else
    mw=1920; mh=1080; mx=0; my=0
fi
(( ww > mw - 80 )) && ww=$(( mw - 80 )); (( wh > mh - 80 )) && wh=$(( mh - 80 ))
wx=$(( mx + (mw - ww) / 2 )); wy=$(( my + (mh - wh) / 2 ))

close_previous
setsid "$@" >/dev/null 2>&1 &
pid=$!
echo "$pid" > "$PIDFILE"
sleep 0.8
if ! kill -0 "$pid" 2>/dev/null; then
    echo "lab window did not stay up on $DISPLAY" >&2; rm -f "$PIDFILE"; exit 1
fi
i3_knows() { i3-msg -t get_tree 2>/dev/null | grep -q "\"window\": *$1[,}]"; }
map_state() { xwininfo -id "$1" 2>/dev/null | awk '/Map State/ {print $3}'; }
stacking=""
wid=$(timeout 5 xdotool search --sync --pid "$pid" --name "$title" 2>/dev/null | head -1 || true)
[[ -n "$wid" ]] || wid=$(timeout 3 xdotool search --sync --pid "$pid" 2>/dev/null | tail -1 || true)
if [[ -n "$wid" ]] && command -v i3-msg >/dev/null && i3-msg -t get_version >/dev/null 2>&1; then
    for _ in $(seq 30); do i3_knows "$wid" && break; sleep 0.1; done
    i3-msg "[id=$wid] floating enable, resize set ${ww} px ${wh} px, move position ${wx} px ${wy} px, focus" >/dev/null
    for _ in $(seq 10); do [[ "$(map_state "$wid")" == IsViewable ]] && break; sleep 0.1; done
    case "$(map_state "$wid")" in
        IsViewable) stacking=", floating and visible under i3" ;;
        *) stacking=", WARNING: window is not viewable (state $(map_state "$wid"))" ;;
    esac
fi
echo "lab pid $pid window ${wid:-?} on $DISPLAY at ${ww}x${wh}+${wx}+${wy}${stacking}"
