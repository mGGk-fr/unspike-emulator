#!/bin/bash
# build_guest.sh - compile the ARM-side pieces the phase 0 runs need, inside the
# spike2-ref WSL distro, from the spike2-vpx rig copied to /opt/spike2-vpx:
#   - hwshim.so      (build.sh)
#   - glraster + eglshim as libGLESv2.so.2 / libEGL.so.1 (buildgl.sh)
# Run as the `pad` user:  wsl -d spike2-ref -u pad -e bash build_guest.sh
set -u
S=${PAD_RIG:-/opt/spike2-vpx/tools/spike2_emu}
cd ~
bash "$S/build.sh" 2>&1 | tail -5
bash "$S/buildgl.sh" 2>&1 | tail -12
ls -la ~/spike2root/lib/hwshim.so ~/spike2root/usr/lib/libGLESv2.so.2 ~/spike2root/usr/lib/libEGL.so.1
ls ~/spike2root/lib | grep -E '^(libc|ld-)'
