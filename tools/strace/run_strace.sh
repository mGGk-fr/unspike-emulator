#!/bin/bash
# run_strace.sh <tag> <seconds> - one reference run (run_ref.sh) with qemu-user's
# syscall trace on, for phase 0 task 2. Run as root in spike2-ref.
#
# The trace is per process: QEMU_STRACE=1 turns it on in every ARM process the
# binfmt handler starts (the game and anything it spawns), QEMU_LOG_FILENAME
# sends each one to its own file (%d = pid). While the run goes, the size of
# every trace file is sampled once a second into <tag>.offsets, so the analyser
# can split the trace into phases (boot, Tech Alerts, attract, game) using the
# times in <tag>.events.
#
# Extra phases can be driven by SCRIPT=<file>: a list of "<t> <command>" lines
# run at t seconds after launch (e.g. coin + start presses with swpoke.py).
set -u
TAG=${1:?tag}
SECS=${2:-240}
OUT=${OUT:-/home/pad/phase0}
ROOTFS=/home/pad/spike2root
TR=$ROOTFS/dump/strace-$TAG
HERE=$(cd "$(dirname "$0")" && pwd)
rm -rf "$TR"; mkdir -p "$TR"
: > "$OUT/$TAG.offsets"

(
    t0=$(date +%s.%N)
    while :; do
        t=$(awk -v a="$(date +%s.%N)" -v b="$t0" 'BEGIN{printf "%.1f", a-b}')
        for f in "$TR"/*; do [ -f "$f" ] && echo "$t $(basename "$f") $(stat -c %s "$f")"; done
        sleep 1
    done >> "$OUT/$TAG.offsets"
) &
SAMPLER=$!

if [ -n "${SCRIPT:-}" ]; then
    (
        t0=$(date +%s)
        while read -r at cmd; do
            case "$at" in ''|'#'*) continue ;; esac
            while [ $(( $(date +%s) - t0 )) -lt "$at" ]; do sleep 0.2; done
            echo "script $at $cmd" >> "$OUT/$TAG.script.log"
            bash -c "$cmd" >> "$OUT/$TAG.script.log" 2>&1
        done < "$SCRIPT"
    ) &
    SCRIPTER=$!
fi

PAD_EXTRA_ENV="QEMU_STRACE=1 QEMU_LOG_FILENAME=/dump/strace-$TAG/trace.%d ${PAD_EXTRA_ENV:-}" \
    bash "$HERE/../ref/run_ref.sh" "$TAG" "$SECS"

kill "$SAMPLER" ${SCRIPTER:-} 2>/dev/null
mv "$TR" "$OUT/strace-$TAG"
ls -la "$OUT/strace-$TAG" | head -20
du -sh "$OUT/strace-$TAG"
