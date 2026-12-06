#!/bin/bash
# build-guest.sh - build the ARM libraries UnSpike puts inside the guest, from
# spike2-vpx's sources (MIT, (c) A. J. Bergh; after D. Vanderburgh's
# pinball-asset-decryptor), with clang + lld from Windows: no GCC, no WSL.
#
#   tools/build-guest.sh <spike2-vpx>/tools/spike2_emu <llvm dir> <sysroot> <out dir>
#
# <sysroot>/lib must hold the card's libc.so.6, libdl.so.2 and libgcc_s.so.1:
# they are only linked against (the libraries need their sonames and symbols)
# and are not copied into the output. Output:
#   <out>/lib/hwshim.so                       the hardware shim (LD_PRELOAD)
#   <out>/gl/libGLESv2.so.2, libEGL.so.1      the GL bridge (--display)
#   <out>/sw/libGLESv2.so.2, libEGL.so.1      the software rasteriser (no screen)
set -euo pipefail
SRC=$1; LLVM=$2; SYS=$3; OUT=$4
HERE=$(cd "$(dirname "$0")/.." && pwd)
CC="$LLVM/bin/clang.exe"
[ -x "$CC" ] || CC="$LLVM/bin/clang"
for f in libc.so.6 libdl.so.2 libgcc_s.so.1; do
    [ -f "$SYS/lib/$f" ] || { echo "missing $SYS/lib/$f" >&2; exit 1; }
done
mkdir -p "$OUT/lib" "$OUT/gl" "$OUT/sw"
# patches/spike2-vpx-*/*.patch: spike2-vpx changes not in its main (see their
# README), applied to a copy of the sources; one the sources already contain
# is skipped
STAGE="$OUT/.src"
rm -rf "$STAGE"
mkdir -p "$STAGE"
cp "$SRC"/*.c "$SRC"/*.h "$STAGE"/
for p in "$HERE"/patches/spike2-vpx-*/*.patch; do
    [ -f "$p" ] || continue
    if patch -p3 -s -f -R --dry-run -d "$STAGE" < "$p" > /dev/null 2>&1; then
        echo "already in the sources: $p"
    else
        patch -p3 -s -f -d "$STAGE" < "$p" || { echo "cannot apply $p" >&2; exit 1; }
    fi
done
SRC=$STAGE
# -mthumb -mfpu=neon: the card's own code is Thumb-2 with NEON (i.MX6, ARMv7-A)
# -funwind-tables: the game's C++ exceptions unwind THROUGH the shim's hooks
# (a throw that meets a frame without .ARM.exidx ends in std::terminate);
# Debian's gcc for armhf emits the tables by default, clang does not
F=(--target=armv7a-linux-gnueabihf -mfloat-abi=hard -mfpu=neon -mthumb -std=gnu17 -funwind-tables
   -fno-stack-protector -shared -fPIC -O2 -nostdlib -fuse-ld=lld
   -Wno-incompatible-library-redeclaration -Werror=implicit-function-declaration
   -I"$HERE/guest/include" -I"$SRC")
L=(-L"$SYS/lib" -l:libc.so.6 -l:libgcc_s.so.1)   # libgcc_s: the __aeabi_*div helpers

"$CC" "${F[@]}" -Wl,-soname,hwshim.so -o "$OUT/lib/hwshim.so" \
    "$SRC/hwshim.c" "$SRC/alsastub.c" "$SRC/gststub.c" "$SRC/gstvid.c" -l:libdl.so.2 "${L[@]}"
for kind in gl sw; do
    gles="$SRC/glbridge.c"; [ $kind = sw ] && gles="$SRC/glraster.c"
    # glextra.c / eglextra.c (UnSpike's own): entry points that the card's
    # libraries import (libcairo) and spike2-vpx's sources lack
    "$CC" "${F[@]}" -Wl,-soname,libGLESv2.so.2 -o "$OUT/$kind/libGLESv2.so.2" "$gles" \
        "$HERE/guest/glextra.c" "${L[@]}"
    "$CC" "${F[@]}" -Wl,-soname,libEGL.so.1 -o "$OUT/$kind/libEGL.so.1" "$SRC/eglshim.c" "$HERE/guest/eglextra.c" \
        -L"$OUT/$kind" -l:libGLESv2.so.2 "${L[@]}"
done
ls -l "$OUT"/lib/* "$OUT"/gl/* "$OUT"/sw/*
