#!/bin/bash
# make-zip.sh - pack UnSpike's program into a zip for distribution.
#
#   tools/make-zip.sh <build dir> <dist dir> <out dir>
#
#   <build dir>  holds the freshly built unspike.exe and unspike-launcher.exe
#   <dist dir>   the UnSpike folder: ANGLE's DLLs, runtime\guest, licenses (make full)
#   <out dir>    where UnSpike-<version>.zip goes
#
# Only the program goes in: the files are named one by one, never the whole
# dist folder, so the user's data there (roms\ with their card images, nvram\,
# config\, logs\, tmp\) can never end up in the zip. roms\ is shipped empty;
# the launcher makes the other folders at its first start. No Stern code or
# data: the card images stay on each user's machine.
set -euo pipefail
BUILD=$1; DIST=$2; OUT=$3
HERE=$(cd "$(dirname "$0")/.." && pwd)
VER=$(sed -n 's/^#define UNSPIKE_VERSION "\([^"]*\)".*/\1/p' "$HERE/engine/version.h")
[ -n "$VER" ] || { echo "no UNSPIKE_VERSION in engine/version.h" >&2; exit 1; }
NAME=UnSpike-$VER

for f in "$BUILD/unspike.exe" "$BUILD/unspike-launcher.exe" "$BUILD/unspike-vpx.dll" "$BUILD/unspike-dof.exe" "$BUILD/register-vpx.exe" \
         "$DIST/libEGL.dll" "$DIST/libGLESv2.dll" \
         "$DIST/runtime/guest/lib/hwshim.so" "$DIST/runtime/guest/gl/libGLESv2.so.2" "$DIST/licenses/ANGLE.txt" \
         "$DIST/licenses/spike2-vpx.txt" "$DIST/licenses/dynarmic.txt"; do
    [ -f "$f" ] || { echo "missing $f (run make full first)" >&2; exit 1; }
done

STAGE="$BUILD/zip-stage"
rm -rf "$STAGE"
mkdir -p "$STAGE/$NAME/roms" "$OUT"
S="$STAGE/$NAME"
cp "$BUILD/unspike.exe" "$BUILD/unspike-launcher.exe" "$BUILD/unspike-vpx.dll" "$BUILD/unspike-dof.exe" "$BUILD/register-vpx.exe" \
   "$DIST/libEGL.dll" "$DIST/libGLESv2.dll" "$S/"
if [ -f "$DIST/Qt6Core.dll" ]; then
    cp "$DIST/Qt6Core.dll" "$DIST/Qt6Gui.dll" "$DIST/Qt6Widgets.dll" "$S/"
    for d in platforms styles; do
        if [ -d "$DIST/$d" ]; then
            mkdir -p "$S/$d"
            cp -r "$DIST/$d/." "$S/$d/"
        fi
    done
fi
# the Azahar engine (launcher option), when make full put it in the folder
[ -f "$DIST/unspike-azahar.exe" ] && cp "$BUILD/unspike-azahar.exe" "$S/"
cp "$HERE/tools/dist-README.txt" "$S/README.txt"
mkdir -p "$S/runtime"
cp -r "$DIST/runtime/guest" "$S/runtime/"
cp -r "$DIST/licenses" "$S/"
# a note in the empty roms folder, so unzip tools keep it and users know what goes there
printf 'Put the images of your own SPIKE 2 SD cards here (.raw / .img, any file name).\r\n' > "$S/roms/PUT YOUR CARD IMAGES HERE.txt"

ZIP="$OUT/$NAME.zip"
rm -f "$ZIP"
ZIPW=$(cygpath -w "$(cd "$OUT" && pwd)/$NAME.zip")
# Windows' own tar (bsdtar) writes zip with -a; the archive has one top folder, UnSpike-<version>
( cd "$STAGE" && MSYS2_ARG_CONV_EXCL='*' /c/Windows/System32/tar.exe -a -c -f "$ZIPW" "$NAME" )
rm -rf "$STAGE"
echo "zip: $ZIP ($(du -h "$ZIP" | cut -f1))"
/c/Windows/System32/tar.exe -t -f "$ZIPW" | sed 's/^/  /'
