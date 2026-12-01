#!/bin/bash
# capture_env.sh - start the real watch.sh (hidden) and record what the game
# process actually gets: its environment, its mounts, its command line and the
# helper processes around it. Output in /home/pad/phase0/capture/.
# Run as root in spike2-ref.
set -u
OUT=/home/pad/phase0/capture
mkdir -p "$OUT"
cd /home/pad
PAD_HIDDEN=1 PAD_CARD=/home/pad/cards/godzilla_le-1_16_0_spike2.Release.8G.sdcard.raw \
PAD_CARD_CACHE=0 PAD_AUDIO=0 \
    setsid bash /opt/spike2-vpx/tools/spike2_emu/watch.sh 2 > "$OUT/watch.out" 2>&1 &
for i in $(seq 1 120); do
    pid=$(pgrep -x game | head -1); [ -n "$pid" ] && break; sleep 0.5
done
[ -n "$pid" ] || { echo "no game process"; exit 1; }
sleep 40
tr '\0' '\n' < /proc/$pid/environ | sort > "$OUT/game.environ"
tr '\0' ' ' < /proc/$pid/cmdline > "$OUT/game.cmdline"; echo >> "$OUT/game.cmdline"
cat /proc/$pid/mountinfo > "$OUT/game.mountinfo"
readlink /proc/$pid/root > "$OUT/game.root"
readlink /proc/$pid/cwd > "$OUT/game.cwd"
ls -la /proc/$pid/fd > "$OUT/game.fds" 2>&1
cat /proc/$pid/maps > "$OUT/game.maps"
ps -eo pid,ppid,pcpu,rss,comm,args --sort=-pcpu | head -40 > "$OUT/ps.txt"
echo "captured pid $pid"
wc -l "$OUT"/game.*
