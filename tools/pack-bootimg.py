#!/usr/bin/env python3
"""Pack a SILICIUM_UEFI.fd into an Android boot image this phone's ABL accepts.

build_uefi.py writes Mu-<device>.img with header v1 and page size 2048. On the
OnePlus 7T that image never leaves fastboot: ABL parses it, finds no device tree
declared, and drops back to the bootloader. Header v2 with the DTB appended and a
4096-byte page is what boots here.

Kernel = gzip(BootShim.bin + SILICIUM_UEFI.fd + optional payload). The shim copies
the fd to its load address and then the payload (if any) to 0xF0000000, which is
why the fd has to sit right behind the shim and the payload behind the fd.

    tools/pack-bootimg.py --tree Mu-Silicium -o out/Mu-hotdogb.img
    tools/pack-bootimg.py --tree Mu-Silicium --payload loader.efi -o out/loader.img

Payload notes: a bare loader.efi is not a payload. Wrap it with HakiOS's
mkpayload.py first (arch/arm64/boot/mkpayload.py), then pass the .payload file.
"""
import argparse
import gzip
import hashlib
import os
import struct
import sys

PAGE = 4096

# Android boot convention for msm8998 and later: kernel 32 KB in, ramdisk at 16 MB,
# tags at 0x100, dtb at 31 MB. All relative to a 0x10000000 base.
BASE = 0x10000000
KERNEL_OFF = 0x8000
RAMDISK_OFF = 0x01000000
TAGS_OFF = 0x00000100
DTB_OFF = 0x01F00000

HEADER_V2_SIZE = 1660

# FD_BASE of the port's memory map: what the shim must be built for, and what board.dts declares.
FD_BASE = 0x9FC00000


def pad(data):
    return data + b"\0" * (-len(data) % PAGE)


def find_fd(tree, config):
    fv = os.path.join(tree, "Build/hotdogbPkg", "%s_CLANGPDB" % config, "FV/SILICIUM_UEFI.fd")
    if os.path.exists(fv):
        return fv
    hit = []
    for root, _dirs, files in os.walk(os.path.join(tree, "Build")):
        if "SILICIUM_UEFI.fd" in files:
            hit.append(os.path.join(root, "SILICIUM_UEFI.fd"))
    if not hit:
        sys.exit("pack-bootimg: no SILICIUM_UEFI.fd under %s/Build" % tree)
    return max(hit, key=os.path.getmtime)


def build(kernel, dtb, path, cmdline=b"", name=b"hotdogb"):
    ramdisk = b"" if not cmdline else b"\0"  # ABL wants a non-empty ramdisk slot
    if len(ramdisk) == 0:
        ramdisk = b""  # ABL tolerates an empty one at 4096/header v2 here
    sha = hashlib.sha1()
    for part in (kernel, ramdisk, b""):
        sha.update(part)
        sha.update(struct.pack("<I", len(part)))
    sha.update(struct.pack("<I", 0))              # header v1 field, still hashed
    sha.update(struct.pack("<I", len(dtb)))       # v2 hashes in dtb_size

    header = struct.pack(
        "<8s10I16s512s32s",
        b"ANDROID!",
        len(kernel), BASE + KERNEL_OFF,
        len(ramdisk), BASE + RAMDISK_OFF,
        0, 0, BASE + TAGS_OFF,
        PAGE, 2, 0,
        name, cmdline, sha.digest(),
    )
    header += b"\0" * 1024                         # extra_cmdline
    header += struct.pack("<IQI", 0, 0, HEADER_V2_SIZE)   # v1: recovery_dtbo + header_size
    header += struct.pack("<IQ", len(dtb), BASE + DTB_OFF)  # v2: dtb_size + dtb_addr

    blob = pad(header) + pad(kernel) + pad(ramdisk) + pad(dtb)
    # The output's directory is the writer's to make: the platform workflow asks for
    # out/Mu-hotdogb-DEBUG.img in a workspace where nothing has made out/ yet.
    parent = os.path.dirname(os.path.abspath(path))
    if parent and not os.path.isdir(parent):
        os.makedirs(parent)
    with open(path, "wb") as f:
        f.write(blob)
    return len(blob)


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--tree", default="Mu-Silicium", help="Mu-Silicium checkout")
    ap.add_argument("--fd", help="SILICIUM_UEFI.fd (default: the newest one under Build)")
    ap.add_argument("--shim", help="BootShim.bin (default: the port's firmware/hotdogb/uefi/BootShim.bin, "
                                    "falling back to <tree>/BootShim/BootShim.bin)")
    ap.add_argument("--dtb", help="device tree (default: the package's Resources/DTBs/hotdogb.dtb)")
    ap.add_argument("--payload", help="XNUP payload from HakiOS mkpayload.py (optional)")
    ap.add_argument("--config", default="DEBUG", choices=["DEBUG", "RELEASE"])
    ap.add_argument("-o", "--out", required=True)
    args = ap.parse_args()

    tree = os.path.abspath(args.tree)
    fd_path = args.fd or find_fd(tree, args.config)
    # Mu's own BootShim.bin is built without -DPAYLOAD_BASE: it copies no payload to
    # 0xF0000000, so StartPayloadLoader reads magic 0 and returns (the phone resets after
    # 30s). The port's shim is built by devices/hotdogb/uefi/apply.sh into the HakiOS
    # checkout's firmware/hotdogb/uefi/; prefer it (it lives beside the Mu tree or is
    # given by --shim).
    here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    candidates = [os.path.join(here, "firmware", "hotdogb", "uefi", "BootShim.bin"),
                  os.path.join(os.path.dirname(tree), "hackios-hotdogb", "firmware",
                               "hotdogb", "uefi", "BootShim.bin"),
                  os.path.join(os.path.dirname(tree), ".hk-xnu", "firmware", "hotdogb",
                               "uefi", "BootShim.bin")]
    shim_path = args.shim or next((c for c in candidates if os.path.exists(c)),
                                  os.path.join(tree, "BootShim/BootShim.bin"))
    dtb_path = args.dtb or os.path.join(tree, "Resources/DTBs/hotdogb.dtb")

    for label, path in (("fd", fd_path), ("shim", shim_path), ("dtb", dtb_path)):
        if not os.path.exists(path):
            sys.exit("pack-bootimg: %s not found: %s" % (label, path))

    fd = open(fd_path, "rb").read()
    shim = open(shim_path, "rb").read()
    dtb = open(dtb_path, "rb").read()
    payload = open(args.payload, "rb").read() if args.payload else b""

    # The shim is an arm64 image whose header says where it puts the UEFI (text_offset, image_size).
    # Mu-Silicium ships BootShim.bin built for its own memory map and without a kernel header at all, so
    # a plain checkout has 112 bytes of code and no header. Starting from that puts the fd at the wrong
    # address or nowhere: the phone takes the image and drops back to fastboot.
    if len(shim) < 64 or shim[56:60] != b"ARMd":
        sys.exit("pack-bootimg: BootShim.bin has no ARMd header (it is %d bytes); "
                 "devices/hotdogb/uefi/apply.sh builds the one this port needs" % len(shim))
    at, size = struct.unpack_from("<QQ", shim, 8)
    if (at, size) != (FD_BASE, len(fd)):
        sys.exit("pack-bootimg: the shim puts the UEFI at %#x, %#x bytes; this image carries %#x, %d. "
                 "Rebuild BootShim.S with -DFD_BASE=%#x -DFD_SIZE=%#x -DPAYLOAD_BASE=0xF0000000 "
                 "-DREQUIRES_KERNEL_HEADER=1" % (at, size, FD_BASE, len(fd), FD_BASE, len(fd)))
    if args.payload and len(shim) < 160:
        sys.exit("pack-bootimg: this shim is %d bytes and carries no payload copy code "
                 "(Mu's BootShim.bin is built without -DPAYLOAD_BASE); the payload would never "
                 "reach 0xF0000000. Use the shim from devices/hotdogb/uefi/apply.sh."
                 % len(shim))

    kernel = gzip.compress(shim + fd + payload, 9)
    total = build(kernel, dtb, args.out)

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    print("pack-bootimg: %s" % args.out)
    print("  shim %d + fd %d + payload %d -> kernel %d (gzip)"
          % (len(shim), len(fd), len(payload), len(kernel)))
    print("  dtb %d at 0x%08x, page %d, header v2, total %d"
          % (len(dtb), BASE + DTB_OFF, PAGE, total))


if __name__ == "__main__":
    main()
