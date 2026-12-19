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
# The vendor firmware this board needs is not in that submodule: hotdogb is not one
# of Project-Silicium/Device-Binaries' 80-odd devices, so Binaries/hotdogb only
# exists once the device package's own copy of the phone's firmware is put there.
# That happens in a step of its own ("Vendor firmware"), after this script: with
# the directory missing there is nothing to list yet, and the job that copies it
# runs gen-raw-inc.py afterwards. So this is not an error here.
if [ -d "$DEST/Binaries/hotdogb/RawFiles" ]; then
  say "regenerating RAW.inc from Binaries/hotdogb/RawFiles"
  python3 "$ROOT/tools/gen-raw-inc.py" "$DEST"
else
  say "no Binaries/hotdogb/RawFiles yet: RAW.inc left as the overlay has it (run tools/gen-raw-inc.py once the vendor firmware is in place)"
fi
# The BootShim the port starts from. Mu-Silicium ships one built for its own memory map and without a
# kernel header, and either is enough to keep this phone in fastboot: ABL reads the UEFI's load address
# and size out of that header, and they have to be this phone's. Built here so the numbers come from the
# device package instead of from a binary nobody can reproduce.
say "boot shim"
clang --target=aarch64-linux-gnu -c "$DEST/BootShim/BootShim.S" -o "$DEST/BootShim/BootShim.elf" \
      -DFD_BASE=0x9FC00000 -DFD_SIZE=0x300000 -DPAYLOAD_BASE=0xEF000000 -DREQUIRES_KERNEL_HEADER=1
llvm-objcopy -O binary "$DEST/BootShim/BootShim.elf" "$DEST/BootShim/BootShim.bin"
python3 - "$DEST/BootShim/BootShim.bin" <<'PY'
import struct, sys
b = open(sys.argv[1], "rb").read()
if len(b) < 64 or b[56:60] != b"ARMd":
    raise SystemExit("apply: BootShim.bin is not an arm64 image with a header (%d bytes)" % len(b))
at, size = struct.unpack_from("<QQ", b, 8)
if (at, size) != (0x9FC00000, 0x300000):
    raise SystemExit("apply: BootShim.bin puts the UEFI at %#x, %#x bytes" % (at, size))
# build_uefi.py rebuilds this with `make`; the Makefile overlay defaults
# PAYLOAD_BASE, and without it the XNUP copy (movz w3, #0x4E58) is missing.
if b"\x03\xcb\x89\x52" not in b:
    raise SystemExit("apply: BootShim.bin has no XNUP payload copy (PAYLOAD_BASE unset)")
if b"\x05\xe0\xbd\xd2" not in b:
    raise SystemExit("apply: BootShim.bin does not copy the payload to 0xEF000000 (movz x5, #0xEF00, lsl #16)")
print("apply: BootShim.bin %d bytes, UEFI at %#x, %#x bytes" % (len(b), at, size))
PY

say "ready: $DEST (Mu-Silicium $MU_SHA)"
