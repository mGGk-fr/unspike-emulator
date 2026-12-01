#!/bin/bash
# wget-shim.sh - the subset of wget that debootstrap uses (`wget [opts] -O <file> <url>`),
# done with curl, for a build host that has curl and no wget.
out=""; url=""
while [ $# -gt 0 ]; do
    case "$1" in
        -O) out=$2; shift 2 ;;
        -O*) out=${1#-O}; shift ;;
        -*) shift ;;
        *) url=$1; shift ;;
    esac
done
[ -n "$url" ] || { echo "wget-shim: no URL" >&2; exit 2; }
if [ -n "$out" ] && [ "$out" != - ]; then
    exec curl -fsSL --retry 3 -o "$out" "$url"
fi
exec curl -fsSL --retry 3 "$url"
