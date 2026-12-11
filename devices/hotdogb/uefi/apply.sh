#!/usr/bin/env bash
#
# Put this repo's device package on top of Mu-Silicium, at the commit the port
# was built and tested against.
#
# Usage:  devices/hotdogb/uefi/apply.sh [DEST]      (default: <repo>/Mu-Silicium)
#
# Why the commit is pinned: the overlay replaces whole files (hotdogb.dsc,
# MemoryMapLib.c, Sec.c, DebugImageInfo.c) that are written against one
# particular Mu-Silicium + Mu_Basecore pair. Moving the pin means re-checking
# those files, not just re-running the build.
#
# Env:    MU_REPO  MU_SHA  (override to try a newer upstream)
#
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
DEST=${1:-$ROOT/Mu-Silicium}

MU_REPO=${MU_REPO:-https://github.com/Project-Silicium/Mu-Silicium.git}
MU_SHA=${MU_SHA:-e51cd877e31c8fbb322032dc4cb6715e83d25ad3}

say() { printf 'apply: %s\n' "$*"; }

if [ ! -d "$DEST/.git" ]; then
  say "cloning $MU_REPO"
  mkdir -p "$DEST"
  git -C "$DEST" init -q
  git -C "$DEST" remote add origin "$MU_REPO"
fi

# Fetch just the pinned commit. If the server will not hand out an arbitrary
# sha, fall back to the branch tips and let checkout find it.
if ! git -C "$DEST" fetch --filter=blob:none --depth 1 --no-tags origin "$MU_SHA" 2>/dev/null; then
  say "shallow fetch of $MU_SHA refused, fetching branch tips"
  git -C "$DEST" fetch --filter=blob:none --no-tags origin '+refs/heads/*:refs/remotes/origin/*'
fi
git -C "$DEST" checkout -q "$MU_SHA"

# Binaries carries the vendor DXE drivers; Mu_Basecore has nested submodules of
# its own (MdePkg/Library/MipiSysTLib/mipisyst) that a non-recursive update
# silently leaves empty, and MdePkg.dec then fails on a missing include path.
say "submodules"
git -C "$DEST" submodule update --init --recursive --depth 1

# Device package over the tree. Files here win over upstream's.
say "overlay"
cp -a "$HERE/files/." "$DEST/"

# The device tree rides along as gzip+base64 (board/device-tree.dtb.b64): it is
# board bring-up data lifted from the phone's own boot.img, and a 100 KB binary in
# git would be one opaque blob. Decode it into place, skipping if a real .dtb is
# already there.
if [ -f "$HERE/board/device-tree.dtb.b64" ]; then
  say "decoding device tree"
  mkdir -p "$DEST/Resources/DTBs"
  python3 - "$HERE/board/device-tree.dtb.b64" "$DEST/Resources/DTBs/hotdogb.dtb" <<'PY'
import base64, gzip, os, sys
src, dst = sys.argv[1], sys.argv[2]
if os.path.exists(dst):
    print("apply: %s already present, leaving it" % dst)
    raise SystemExit(0)
lines = [l for l in open(src, encoding="ascii") if not l.startswith("#")]
blob = gzip.decompress(base64.b64decode("".join(lines)))
if blob[:4] != b"\xd0\x0d\xfe\xed":
    raise SystemExit("apply: %s is not a device tree" % src)
open(dst, "wb").write(blob)
print("apply: wrote %s (%d bytes, magic %s)" % (dst, len(blob), blob[:4].hex()))
PY
fi

# RAW.inc lists the FREEFORM files the FDF ships. Which ones exist is decided by
# the Binaries submodule, and upstream's firmware set is not the dump from this
# phone, so regenerate instead of trusting a hand-written list.
say "regenerating RAW.inc from Binaries/hotdogb/RawFiles"
python3 "$ROOT/tools/gen-raw-inc.py" "$DEST"

say "ready: $DEST (Mu-Silicium $MU_SHA)"
