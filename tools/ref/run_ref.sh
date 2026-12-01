#!/bin/bash
# run_ref.sh <tag> <seconds> - one headless reference run of the game under
# qemu-user in spike2-ref, with the SOFTWARE rasteriser (glraster + eglshim) in
# the guest and no bridge, no video host, no audio player.
#
# Records, in $OUT/<tag>.*:
#   .log     the game's own log (run_game.sh stdout/stderr)
#   .events  t (s since launch) of: booted (>=3 gst factory_make), first
#            Tech Alerts press, attract ([led] light show running)
#   .cpu     one line per second: t, cumulative CPU seconds of the game
#            process (utime+stime of every thread), threads
# Run as root: wsl -d spike2-ref -u root -e bash run_ref.sh <tag> <secs>
set -u
TAG=${1:?tag}
SECS=${2:-180}
S=${PAD_RIG:-/opt/spike2-vpx/tools/spike2_emu}
# Two ways to give the game its title, chosen by the caller:
#   PAD_GAME_DIR=<dir>  the title directory from a kernel read-only mount of
#                       the card's games partition (mount_games.sh) - the mode
#                       used for the WSL-vs-VM comparison, identical on both
#   otherwise           PAD_CARD (spike2-vpx's own fuse2fs card mount)
if [ -n "${PAD_GAME_DIR:-}" ]; then
    unset PAD_CARD; export PAD_GAME_DIR
else
    export PAD_CARD=${PAD_CARD:-/home/pad/cards/godzilla_le-1_16_0_spike2.Release.8G.sdcard.raw}
fi
OUT=${OUT:-/home/pad/phase0}
mkdir -p "$OUT"
. "$S/padpath.sh"
# the Python helpers (swinit, swpoke via autoattract) resolve ~/spike2root on
# their own, which is /root/spike2root under root: pin them to the real rig
export PAD_ROOT="$ROOT"
cd "$PAD_HOME"
if pgrep -x game >/dev/null || pgrep -f 'bash [^ ]*spike2_emu/watch[.]sh' >/dev/null; then
    echo "a game or watch.sh is already running - refusing (it would skew the run and its teardown kills ours)" >&2
    exit 1
fi
LOG=$OUT/$TAG.log; EV=$OUT/$TAG.events; CPU=$OUT/$TAG.cpu
: > "$EV"; : > "$CPU"

# the machine at rest (coin door shut, trough full) without padglhost
# (-I drops the script's own directory from sys.path, so put the rig's back
# explicitly: its modules are the code we are running anyway)
python3 -I -c 'import sys, runpy; sys.path.insert(0, sys.argv[1]); runpy.run_path(sys.argv[1] + "/swinit.py", run_name="__main__")' "$S" 2>&1 | tail -2
[ -s "$ROOT/dump/padsw" ] || { echo "swinit wrote no $ROOT/dump/padsw" >&2; exit 1; }
# the LED block watch.sh pre-creates (padled.h, 16 KiB): without it the shim
# counts no lamp changes and the attract detector never fires
rm -f "$ROOT/dump/padled"; dd if=/dev/zero of="$ROOT/dump/padled" bs=16384 count=1 status=none
CLK=$(getconf CLK_TCK)

T0=$(date +%s.%N)
el() { awk -v a="$(date +%s.%N)" -v b="$T0" 'BEGIN{printf "%.2f", a-b}'; }
setsid env PAD_THREAD_ENTRY=1 PAD_AUDIO_UNGATE=1 PAD_CARD_PRECOPY=0 PAD_CARD_CACHE=0 \
    PAD_SW_SHM=/dump/padsw PAD_GL_W=1360 PAD_GL_H=768 PAD_VID=0 \
    PAD_GAME=godzilla_le PAD_LED_SHM=/dump/padled PAD_SWAP_VBLANKS=2 \
    PAD_NB_OBJS=${PAD_NB_OBJS:-0x007bceb0} PAD_NB_SILENT=${PAD_NB_SILENT:-2} PAD_NB_SILENT_FF=0 \
    PAD_VAL_AUD=${PAD_VAL_AUD:-0x7f86a0} PAD_VAL_MOD=${PAD_VAL_MOD:-0x7d6c1c} \
    ${PAD_EXTRA_ENV:-} bash "$S/run_game.sh" > "$LOG" 2>&1 &
GAMEPG=$!
AAPG=""

teardown() {
    [ -n "$AAPG" ] && kill -9 -"$AAPG" 2>/dev/null
    kill -9 -"$GAMEPG" 2>/dev/null
    pad_pkill -9 -x game; pad_pkill -9 -f arm-binfmt
}
trap 'teardown; exit 130' INT TERM

booted=""; attract=""
while awk -v a="$(el)" -v s="$SECS" 'BEGIN{exit !(a < s)}'; do
    pid=$(pgrep -x game | head -1)
    if [ -n "$pid" ] && [ -z "$AAPG" ]; then
        # autoattract.sh gives up if the game is not running yet
        setsid bash "$S/autoattract.sh" "$LOG" > "$OUT/$TAG.autoattract" 2>&1 &
        AAPG=$!; echo "game_pid $(el)" >> "$EV"
    fi
    if [ -n "$pid" ]; then
        tot=0; n=0
        for st in /proc/$pid/task/*/stat; do
            set -- $(sed 's/^.*) //' "$st" 2>/dev/null)
            [ $# -ge 13 ] && { tot=$((tot + ${12} + ${13})); n=$((n+1)); }
        done
        echo "$(el) $(awk -v t=$tot -v c=$CLK 'BEGIN{printf "%.2f", t/c}') $n" >> "$CPU"
    fi
    if [ -z "$booted" ] && [ "$(grep -ac 'gst\] factory_make' "$LOG")" -ge 3 ]; then
        booted=$(el); echo "booted $booted" >> "$EV"
    fi
    if [ -z "$attract" ] && grep -aq '\[led\] light show running' "$LOG"; then
        attract=$(el); echo "attract $attract" >> "$EV"
    fi
    sleep 1
done
teardown
sleep 1
grep -a 'press' "$OUT/$TAG.autoattract" | head -3 >> "$EV"
echo "--- $TAG"; cat "$EV"
echo "--- fps (last 5)"; grep -a '\[eglshim\].*frames in' "$LOG" | tail -5
echo "--- cpu (last)"; tail -1 "$CPU"
echo "leftover game: $(pgrep -xc game || true)"
