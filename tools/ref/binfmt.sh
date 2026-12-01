#!/bin/bash
# binfmt.sh - register qemu-arm-static for ARM ELF in the WSL kernel, the same
# way spike2-vpx's vpx_arm_exec.sh does (flag F: interpreter held open so it
# works inside the Stern chroot). Run as root in spike2-ref.
set -e
q=$(command -v qemu-arm-static)
f=/proc/sys/fs/binfmt_misc
[ -e $f/register ] || mount -t binfmt_misc binfmt_misc $f
for e in $f/*; do
    case $(basename "$e") in register|status) ;; *)
        grep -q 'magic 7f454c4601010100000000000000000002002800' "$e" 2>/dev/null &&
            echo "existing ARM handler: $(basename "$e") -> $(grep interpreter "$e")" ;;
    esac
done
magic='\x7fELF\x01\x01\x01\x00\x00\x00\x00\x00\x00\x00\x00\x00\x02\x00\x28\x00'
mask='\xff\xff\xff\xff\xff\xff\xff\x00\xff\xff\xff\xff\xff\xff\xff\xff\xfe\xff\xff\xff'
[ -e $f/spike2-ref-arm ] && echo -1 > $f/spike2-ref-arm
printf ':spike2-ref-arm:M::%s:%s:%s:F\n' "$magic" "$mask" "$q" > $f/register
cat $f/spike2-ref-arm
