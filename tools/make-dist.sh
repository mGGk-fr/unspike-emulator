#!/bin/bash
# make-dist.sh - assemble UnSpike's self-contained folder.
#
#   tools/make-dist.sh <build dir> <guest overlay> <angle dir> <dynarmic dir> <spike2-vpx dir> [out dir]
#
#   <build dir>      holds unspike.exe and unspike-launcher.exe (cmake build)
#   <guest overlay>  tools/build-guest.sh's output (lib/, gl/, sw/)
#   <angle dir>      holds ANGLE's libEGL.dll and libGLESv2.dll
#   <dynarmic dir>   the dynarmic checkout (its licence and its externals')
#   <spike2-vpx dir> the spike2-vpx checkout (its licence: the guest libraries)
#   [out dir]        default: dist/ at the top of the repo (git-ignored)
#
# DYNARMIC_AZAHAR in the environment (optional): Azahar's dynarmic checkout;
# unspike-azahar.exe and that licence are added to the folder.
#
# The folder holds no Stern code or data: roms\ is created empty, the user puts
# their own card images in it. d3dcompiler_47.dll is not shipped: Windows 10
# and 11 have it in System32, and ANGLE finds it there.
set -euo pipefail
BUILD=$1; OVL=$2; ANGLE=$3; DYN=$4; VPX=$5
HERE=$(cd "$(dirname "$0")/.." && pwd)
OUT=${6:-$HERE/dist}

for f in "$BUILD/unspike.exe" "$BUILD/unspike-launcher.exe" "$BUILD/unspike-vpx.dll" "$BUILD/unspike-dof.exe" "$BUILD/register-vpx.exe" \
         "$OVL/lib/hwshim.so" "$OVL/gl/libGLESv2.so.2" \
         "$OVL/gl/libEGL.so.1" "$ANGLE/libEGL.dll" "$ANGLE/libGLESv2.dll" "$VPX/LICENSE" "$DYN/LICENSE.txt"; do
    [ -f "$f" ] || { echo "missing $f" >&2; exit 1; }
done
# a dist folder may already hold the user's roms and NVRAM: only the program
# parts are replaced, roms\ nvram\ config\ logs\ are kept
mkdir -p "$OUT"
rm -rf "$OUT/runtime" "$OUT/compat" "$OUT/licenses" "$OUT/tmp"  # compat is built into the launcher now
mkdir -p "$OUT/runtime/guest" "$OUT/licenses" "$OUT/roms" "$OUT/nvram" "$OUT/config" "$OUT/logs" "$OUT/tmp"

cp "$BUILD/unspike.exe" "$BUILD/unspike-launcher.exe" "$BUILD/unspike-vpx.dll" "$BUILD/unspike-dof.exe" "$BUILD/register-vpx.exe" \
   "$ANGLE/libEGL.dll" "$ANGLE/libGLESv2.dll" "$OUT/"
# Qt 6 Widgets: the window needs Core, Gui, Widgets, the Windows platform plugin and the style plugin.
if [ -f "$BUILD/Qt6Core.dll" ]; then
    cp "$BUILD/Qt6Core.dll" "$BUILD/Qt6Gui.dll" "$BUILD/Qt6Widgets.dll" "$OUT/"
    for d in platforms styles; do
        if [ -d "$BUILD/$d" ]; then
            mkdir -p "$OUT/$d"
            cp -r "$BUILD/$d/." "$OUT/$d/"
        fi
    done
fi
rm -f "$OUT/Qt6Network.dll" "$OUT/Qt6Svg.dll" "$OUT/opengl32sw.dll"
rm -rf "$OUT/generic" "$OUT/iconengines" "$OUT/imageformats" "$OUT/networkinformation" "$OUT/tls"
AZ=${DYNARMIC_AZAHAR:-}
if [ -n "$AZ" ]; then
    [ -f "$BUILD/unspike-azahar.exe" ] || { echo "missing $BUILD/unspike-azahar.exe" >&2; exit 1; }
    cp "$BUILD/unspike-azahar.exe" "$OUT/"
else
    rm -f "$OUT/unspike-azahar.exe"  # an old one would run with an outdated engine
fi
cp -r "$OVL/lib" "$OVL/gl" "$OVL/sw" "$OUT/runtime/guest/"

L="$OUT/licenses"
cp "$VPX/LICENSE" "$L/spike2-vpx.txt"   # MIT (A. J. Bergh; D. Vanderburgh): runtime/guest
cp "$DYN/LICENSE.txt" "$L/dynarmic.txt"
for x in fmt mcl robin-map xbyak zycore zydis; do
    f=$(ls "$DYN/externals/$x"/LICENSE* "$DYN/externals/$x"/COPYRIGHT* 2>/dev/null | head -1 || true)
    [ -n "$f" ] && cp "$f" "$L/dynarmic-$x.txt"
done
if [ -n "$AZ" ]; then  # Azahar's fork: same licence, its own externals
    cp "$AZ/LICENSE.txt" "$L/dynarmic-azahar.txt"
    for x in fmt mcl robin-map xbyak zycore zydis; do
        f=$(ls "$AZ/externals/$x"/LICENSE* "$AZ/externals/$x"/COPYRIGHT* 2>/dev/null | head -1 || true)
        [ -n "$f" ] && cp "$f" "$L/dynarmic-azahar-$x.txt"
    done
fi
cp "$HERE/licenses/ANGLE.txt" "$L/ANGLE.txt"
cp "$HERE/licenses/ffmpeg.txt" "$L/ffmpeg.txt"  # LGPL 2.1+: the H.264 decoder linked into unspike.exe
[ -f "$HERE/LICENSE" ] && cp "$HERE/LICENSE" "$L/UnSpike.txt"
cp "$HERE/tools/dist-README.txt" "$OUT/README.txt"

echo "UnSpike folder: $OUT"
( cd "$OUT" && find . -maxdepth 3 -not -path "./roms/*" -not -path "./nvram/*" | sort )
