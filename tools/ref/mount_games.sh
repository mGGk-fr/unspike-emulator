#!/bin/bash
# mount_games.sh <card image or block device> [mountpoint]
# Mount the SPIKE 2 card's games partition READ-ONLY with the kernel's ext4
# (loop device with an offset - works on an image file in WSL and on the
# virtio disk /dev/vdb in the QEMU guest). The offset comes from the MBR, so
# nothing about the card is hard-coded here. Run as root. Prints the mountpoint.
set -eu
SRC=${1:?card image or block device}
MNT=${2:-/mnt/gzgames}
mountpoint -q "$MNT" && { echo "$MNT"; exit 0; }
# partition 3 of the MBR = the games partition on SPIKE 2 cards (parts.py agrees)
start=$(od -An -t u4 -j $((446 + 2*16 + 8)) -N 4 "$SRC" | tr -d ' ')
[ "${start:-0}" -gt 0 ] || { echo "no partition 3 in $SRC" >&2; exit 1; }
mkdir -p "$MNT"
loop=$(losetup -f --show -r -o $((start * 512)) "$SRC")
mount -t ext4 -o ro,noload "$loop" "$MNT"
echo "$MNT"
