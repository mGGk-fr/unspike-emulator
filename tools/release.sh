#!/bin/bash
# release.sh - bump the version, tag, build the zip, and publish a GitHub release.
#
#   tools/release.sh <version> [options]
#
#   <version>     X.Y.Z (must match engine/version.h after the bump)
#
# Options:
#   --dry-run     print the plan, write the changelog, do not commit / tag / push / release
#   --no-push     tag and create the release assets locally; do not git push or gh release
#   --skip-build  reuse an existing release/UnSpike-<version>.zip (still tags / releases)
#   --notes-file  use this markdown file as the release body instead of the auto changelog
#
# What it does (normal run, from the repo root, in Git Bash):
#   1. Checks a clean tree (or only version.h dirty), gh and local.mk
#   2. Writes MAJOR / MINOR / PATCH and UNSPIKE_VERSION into engine/version.h
#   3. Commits that bump when it changed
#   4. Builds with `make full zip` → release/UnSpike-<version>.zip
#   5. Creates annotated tag v<version>
#   6. Pushes the branch and the tag
#   7. Opens a GitHub release with the zip and a changelog since the previous tag
#
# Requirements: Git Bash, gh (authenticated), GNU make, Visual Studio (see README),
# local.mk with BUILD, DYNARMIC, BOOST, LLVM, SYSROOT, VPX, ANGLE (or ANGLE via make full).
# Without DYNARMIC_AZAHAR (an azahar-emu/dynarmic checkout with
# patches/dynarmic-azahar/ applied, see README), the zip has no unspike-azahar.exe
# and the launcher's Azahar CPU engine option falls back to unspike.exe.
set -euo pipefail

HERE=$(cd "$(dirname "$0")/.." && pwd)
cd "$HERE"

DRY=0
PUSH=1
BUILD=1
NOTES_FILE=
VER=

usage() {
    sed -n '2,22p' "$0" | sed 's/^# \?//'
    exit 2
}

while [[ $# -gt 0 ]]; do
    case "$1" in
    --dry-run) DRY=1; shift ;;
    --no-push) PUSH=0; shift ;;
    --skip-build) BUILD=0; shift ;;
    --notes-file)
        [[ $# -ge 2 ]] || usage
        NOTES_FILE=$2
        shift 2
        ;;
    -h|--help) usage ;;
    -*)
        echo "unknown option: $1" >&2
        usage
        ;;
    *)
        [[ -z "$VER" ]] || usage
        VER=$1
        shift
        ;;
    esac
done

[[ -n "$VER" ]] || usage
if [[ ! "$VER" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]; then
    echo "version must be X.Y.Z (got: $VER)" >&2
    exit 1
fi

IFS=. read -r MAJ MIN PAT <<<"$VER"
TAG="v$VER"
ZIP="release/UnSpike-$VER.zip"
VERSION_H=engine/version.h
BRANCH=$(git branch --show-current)
PREV_TAG=$(git describe --tags --abbrev=0 2>/dev/null || true)
# if HEAD is already on PREV_TAG and we are re-releasing the same version, compare further back
if [[ -n "$PREV_TAG" && "$PREV_TAG" == "$TAG" ]]; then
    PREV_TAG=$(git describe --tags --abbrev=0 "$TAG^" 2>/dev/null || true)
fi

need() { command -v "$1" >/dev/null || { echo "missing command: $1" >&2; exit 1; }; }
need git
need make
need sed
if [[ $PUSH -eq 1 && $DRY -eq 0 ]]; then
    need gh
    gh auth status >/dev/null
fi
[[ -f local.mk ]] || { echo "local.mk is missing (BUILD, DYNARMIC, BOOST, …)" >&2; exit 1; }

# --- working tree ----------------------------------------------------------------
dirty=$(git status --porcelain | grep -vE "^( M|M |MM) $VERSION_H$" || true)
# allow a dirty version.h we are about to rewrite; nothing else
if [[ -n "$dirty" ]]; then
    echo "working tree is not clean (only $VERSION_H may change before a release):" >&2
    echo "$dirty" >&2
    exit 1
fi
if git rev-parse "$TAG" >/dev/null 2>&1 && [[ $DRY -eq 0 ]]; then
    echo "tag $TAG already exists" >&2
    exit 1
fi
if [[ -z "$BRANCH" ]]; then
    echo "detached HEAD: check out a branch first" >&2
    exit 1
fi

# --- version.h -------------------------------------------------------------------
CUR=$(sed -n 's/^#define UNSPIKE_VERSION "\([^"]*\)".*/\1/p' "$VERSION_H")
[[ -n "$CUR" ]] || { echo "no UNSPIKE_VERSION in $VERSION_H" >&2; exit 1; }

write_version() {
    cat >"$VERSION_H" <<EOF
// version.h - UnSpike's version and author, shared by unspike.exe (the screen
// window's title, --version), unspike-launcher.exe (window title, About),
// unspike-vpx.dll (PE VERSIONINFO) and register-vpx.exe.
#pragma once

#define UNSPIKE_VERSION_MAJOR $MAJ
#define UNSPIKE_VERSION_MINOR $MIN
#define UNSPIKE_VERSION_PATCH $PAT

#define UNSPIKE_VERSION "$VER"
#define UNSPIKE_AUTHOR "mGGk"
#define UNSPIKE_COPYRIGHT "Copyright (c) mGGk"

#define UNSPIKE_W_(s) L##s
#define UNSPIKE_W(s) UNSPIKE_W_(s)
// "UnSpike $VER by mGGk", narrow and wide
#define UNSPIKE_NAME "UnSpike " UNSPIKE_VERSION " by " UNSPIKE_AUTHOR
#define UNSPIKE_WNAME UNSPIKE_W(UNSPIKE_NAME)
EOF
}

# --- changelog -------------------------------------------------------------------
# Commits after the previous tag (or the whole history), newest first, no merges.
changelog_md() {
    local range
    if [[ -n "$PREV_TAG" ]]; then
        range="$PREV_TAG..HEAD"
    else
        range="HEAD"
    fi
    echo "## UnSpike $VER"
    echo
    if [[ -n "$PREV_TAG" ]]; then
        echo "Changes since \`$PREV_TAG\`:"
    else
        echo "Initial release notes (all commits so far):"
    fi
    echo
    local lines
    lines=$(git log $range --pretty=format:'- %s (%h)' --no-merges)
    if [[ -z "$lines" ]]; then
        echo "- (no new commits)"
    else
        # drop a trailing "Bump version to …" line if we just added one
        printf '%s\n' "$lines" | sed "/^- Bump version to $VER /d"
    fi
    echo
    if [[ -n "$PREV_TAG" ]]; then
        local remote
        remote=$(git remote get-url origin 2>/dev/null | sed -e 's#git@github.com:#https://github.com/#' -e 's#\.git$##')
        if [[ "$remote" == https://github.com/* ]]; then
            echo "**Full changelog:** $remote/compare/$PREV_TAG...$TAG"
            echo
        fi
    fi
    echo "See [docs/installation.md](https://github.com/mGGk-fr/unspike-emulator/blob/main/docs/installation.md) for install steps."
}

NOTES_TMP=$(mktemp)
trap 'rm -f "$NOTES_TMP"' EXIT
if [[ -n "$NOTES_FILE" ]]; then
    [[ -f "$NOTES_FILE" ]] || { echo "notes file not found: $NOTES_FILE" >&2; exit 1; }
    cp "$NOTES_FILE" "$NOTES_TMP"
else
    # draft notes before the version commit so the bump is not listed yet; after
    # the bump commit we regenerate once more before gh release
    changelog_md >"$NOTES_TMP"
fi

echo "Release plan"
echo "  version:  $CUR -> $VER  (tag $TAG)"
echo "  branch:   $BRANCH"
echo "  previous: ${PREV_TAG:-'(none)'}"
echo "  zip:      $ZIP"
echo "  dry-run:  $DRY   push: $PUSH   build: $BUILD"
echo "----- changelog -----"
cat "$NOTES_TMP"
echo "---------------------"

if [[ $DRY -eq 1 ]]; then
    write_version
    echo "dry-run: wrote $VERSION_H; restore with: git checkout -- $VERSION_H"
    echo "dry-run: no commit, tag, build, push or GitHub release"
    exit 0
fi

# --- bump + commit ---------------------------------------------------------------
write_version
if [[ "$CUR" != "$VER" ]] || ! git diff --quiet -- "$VERSION_H"; then
    git add "$VERSION_H"
    MSG_FILE=$(mktemp)
    printf 'Bump version to %s\n' "$VER" >"$MSG_FILE"
    git commit -F "$MSG_FILE" -- "$VERSION_H"
    rm -f "$MSG_FILE"
fi
# refresh changelog so the bump commit is omitted by sed, and HEAD includes it
if [[ -z "$NOTES_FILE" ]]; then
    changelog_md >"$NOTES_TMP"
fi

# --- build -----------------------------------------------------------------------
if [[ $BUILD -eq 1 ]]; then
    echo "building (make full zip)…"
    make full zip
else
    echo "skipping build (--skip-build)"
fi
[[ -f "$ZIP" ]] || { echo "missing $ZIP (run without --skip-build, or make full zip)" >&2; exit 1; }

# --- tag -------------------------------------------------------------------------
git tag -a "$TAG" -m "UnSpike $VER"
echo "tagged $TAG"

# --- push + GitHub release -------------------------------------------------------
if [[ $PUSH -eq 1 ]]; then
    echo "pushing $BRANCH and $TAG…"
    git push -u origin "HEAD:$BRANCH"
    git push origin "$TAG"
    echo "creating GitHub release…"
    gh release create "$TAG" "$ZIP" \
        --title "UnSpike $VER" \
        --notes-file "$NOTES_TMP"
    echo "done: $(gh release view "$TAG" --json url -q .url)"
else
    echo "skipped push and gh release (--no-push)"
    echo "zip ready at $ZIP; tag $TAG is local only"
fi
