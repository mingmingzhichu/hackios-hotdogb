#!/usr/bin/env python3
"""
Extract the DXE drivers from this phone's own xbl.img into a Mu-Silicium
`Binaries/<target>` tree.

The XBL is an ELF64 with one program header holding the UEFI firmware volume
(hotdogb: vaddr 0x9FC00000, filesz 0x240000).  That volume carries three files;
the third is an EFI_SECTION_GUID_DEFINED/FV_IMAGE whose GUID is
1D301FE9-BE79-4353-91C2-D23BC959AE0C - Qualcomm wraps the DXE firmware with
**gzip**, not EDK2's LZMA, so the usual LZMA_CUSTOM_DECOMPRESS tooling finds
nothing.  Decompress it and the whole DXE driver set appears: DxeCore, TzDxe,
SmemDxe, RpmhDxe, DALSys, ClockDxe, DisplayDxe, PmicDxe, ...

Each FFS file gives a driver in the layout Mu-Silicium's INF files expect:

    Binaries/<target>/QcomPkg/Drivers/TzDxe/ScmDxeLA/ScmDxeLA.{efi,inf,depex}
    Binaries/<target>/QcomPkg/Application/QcomChargerApp/QcomChargerApp/...

The module name is the build directory in the PDB path the linker left in the
PE image (the dll inside it may carry a shorter name, e.g. ScmDxe.dll lives in
ScmDxeLA/), so the tree matches what the vendor's own FDF built.  FREEFORM
files (panel XMLs, bitmaps, configs) go to Binaries/<target>/RawFiles/.

    tools/extract-hotdogb-uefi.py --xbl /path/xbl.img --out Mu-Silicium/Binaries/hotdogb
    tools/extract-hotdogb-uefi.py --xbl /path/xbl.img --list

Vendor firmware stays out of the repository: this writes into a local
Mu-Silicium tree, which .gitignore excludes.
"""
import argparse
import gzip
import hashlib
import json
import os
import re
import struct
import sys

GZIP_GUID = bytes.fromhex("e91f301d79be5343" "91c2d23bc959ae0c")
LZMA_GUIDS = {
    bytes.fromhex("98584eee14395942" "9d6edc7bd79403cf"): "lzma",
    bytes.fromhex("bde6a4d45213fb4b" "909aca72a6eae889"): "lzmaf86",
}
FILE_TYPES = {1: "RAW", 2: "FREEFORM", 3: "SEC", 4: "PEI_CORE", 5: "DXE_CORE",
              6: "PEIM", 7: "DXE_DRIVER", 8: "PEIM_DXE", 9: "APP", 0x0A: "SMM",
              0x0B: "FV_IMAGE", 0x0C: "SMM_DXE", 0x0D: "SMM_CORE", 0x0F: "MM_STANDALONE"}
# EFI_SECTION_*: 0x10 PE32, 0x12 TE, 0x19 RAW (not PE32 - that trips up most scripts)
SECTION_NAMES = {0x02: "GUIDED", 0x10: "PE32", 0x12: "TE", 0x13: "DEPEX",
                 0x14: "VERSION", 0x15: "UI", 0x16: "COMPAT", 0x17: "FV_IMAGE",
                 0x18: "SUBTYPE_GUID", 0x19: "RAW", 0x1B: "PEI_DEPEX", 0x1C: "SMM_DEPEX"}


def guid_str(raw):
    d1, d2, d3 = struct.unpack("<IHH", raw[:8])
    return "%08X-%04X-%04X-%02X%02X-%s" % (
        d1, d2, d3, raw[8], raw[9], "".join("%02X" % b for b in raw[10:16]))


def sections(buf):
    """Walk a section stream; yields (type, data)."""
    off = 0
    while off + 4 <= len(buf):
        size = buf[off] | buf[off + 1] << 8 | buf[off + 2] << 16
        stype = buf[off + 3]
        if size < 4 or off + size > len(buf):
            break
        yield stype, buf[off + 4:off + size]
        off += (size + 3) & ~3


def plausible_ffs(d, p, limit):
    """A 24-byte FFS header that makes sense at p, or None."""
    if p + 24 > limit or (p & 7):
        return None
    size = d[p + 20] | d[p + 21] << 8 | d[p + 22] << 16
    ftype, state = d[p + 18], d[p + 23]
    if ftype not in FILE_TYPES or ftype == 0:
        return None
    if size < 24 or p + size > limit:
        return None
    if d[p:p + 16] in (b"\xff" * 16, b"\x00" * 16):
        return None
    if not (state & 0x02 or state & 0x80):      # HEADER_VALID or DELETED
        return None
    return size, ftype


def scan_volume(d, base):
    """[(offset, size, type, state)] for every FFS file in the volume at base."""
    fvlen = struct.unpack("<Q", d[base + 0x20:base + 0x28])[0]
    hlen = struct.unpack("<H", d[base + 0x30:base + 0x32])[0]
    end = base + fvlen
    files, p = [], base + hlen
    while p < end - 24:
        got = plausible_ffs(d, p, end)
        if got is None:
            p = (p + 8) & ~7
            while p < end - 24 and plausible_ffs(d, p, end) is None:
                p += 8
            if p >= end - 24:
                break
            got = plausible_ffs(d, p, end)
        size, ftype = got
        files.append((p, size, ftype, d[p + 23]))
        p = (p + size + 7) & ~7
    return files, fvlen


def find_fv(d):
    i = d.find(b"_FVH")
    if i < 0:
        raise SystemExit("no firmware volume (no _FVH) in this blob")
    return i - 40


def unpack_guided(data):
    """EFI_SECTION_GUID_DEFINED -> decompressed bytes, or a (codec, payload) tuple."""
    if len(data) < 20:
        return None
    guid = data[:16]
    data_off, attrs = struct.unpack("<HH", data[16:20])
    if not (attrs & 0x01):          # PROCESSING_REQUIRED
        return None
    # DataOffset counts from the section header, which starts 4 bytes before `data`
    payload = data[max(data_off - 4, 20):]
    if guid == GZIP_GUID:
        return gzip.decompress(payload)
    if guid in LZMA_GUIDS:
        return (LZMA_GUIDS[guid], payload)
    return ("guid " + guid_str(guid), payload)


def module_from_pdb(code):
    """(module, relative_dir) from the PDB path in the PE image, or None."""
    for raw in re.findall(rb"[/\\][A-Za-z0-9_./\\-]*\.dll\b", code):
        p = raw.decode("ascii", "replace").replace("\\", "/")
        if "/AARCH64/" not in p or "/DEBUG/" not in p:
            continue
        parts = p.split("/AARCH64/")[-1].split("/")
        # QcomPkg/Drivers/TzDxe/ScmDxeLA/DEBUG/ScmDxe.dll -> ScmDxeLA in QcomPkg/Drivers/TzDxe
        if len(parts) < 4:
            continue
        return parts[-3], "/".join(parts[:-3])
    return None


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--xbl", default="out/hotdogb/firmware/xbl.img",
                    help="the phone's xbl.img")
    ap.add_argument("--out", default="Mu-Silicium/Binaries/hotdogb",
                    help="destination inside the Mu-Silicium tree")
    ap.add_argument("--list", action="store_true", help="only print what is inside")
    ap.add_argument("--expect-sha256", default=None,
                    help="fail unless xbl.img matches this digest (pin the firmware release)")
    args = ap.parse_args()

    raw = open(args.xbl, "rb").read()
    digest = hashlib.sha256(raw).hexdigest()
    if args.expect_sha256 and digest != args.expect_sha256:
        sys.exit("xbl.img sha256 %s does not match --expect-sha256" % digest)

    # 1. the UEFI volume inside the ELF, then the gzip-wrapped DXE volume inside that
    outer_files, _ = scan_volume(raw, find_fv(raw))
    dxe = None
    for off, size, ftype, _state in outer_files:
        for stype, data in sections(raw[off + 24:off + size]):
            if stype != 0x02:
                continue
            got = unpack_guided(data)
            if isinstance(got, bytes):
                dxe = got
            elif isinstance(got, tuple):
                sys.exit("the DXE volume is %s-compressed and this script only handles gzip"
                         % got[0])
        if dxe is not None:
            break
    if dxe is None:
        sys.exit("no gzip-compressed DXE volume inside the UEFI volume")

    # 2. drivers out of the DXE volume
    files, _fvlen = scan_volume(dxe, find_fv(dxe))
    records, rawfiles = [], []
    for off, size, ftype, _state in files:
        body = dxe[off + 24:off + size]
        name = exe = depex = blob = None
        for stype, data in sections(body):
            if stype == 0x15:
                name = data.decode("utf-16-le", "replace").rstrip("\x00")
            elif stype in (0x10, 0x12):
                exe = data
            elif stype in (0x13, 0x1B, 0x1C):
                depex = data
            elif stype in (0x18, 0x19):
                blob = data

        if exe is None:
            if ftype == 2 and name and blob is not None:
                rawfiles.append((name, len(blob)))
                if not args.list:
                    dest = os.path.join(args.out, "RawFiles", name.replace("\\", "/"))
                    os.makedirs(os.path.dirname(dest), exist_ok=True)
                    with open(dest, "wb") as fh:
                        fh.write(blob)
            elif name:
                print("skip  %-28s %s (no code)" % (name, FILE_TYPES.get(ftype, ftype)),
                      file=sys.stderr)
            continue

        found = module_from_pdb(exe)
        if found is None:
            print("skip  %-28s no PDB path in the PE" % (name or "?"), file=sys.stderr)
            continue
        module, relative = found
        guid = guid_str(dxe[off:off + 16])
        if args.list:
            print("%-10s %-28s %s/%s.inf" % (FILE_TYPES.get(ftype, hex(ftype)), module,
                                             relative, module))
        else:
            dest = os.path.join(args.out, relative)
            os.makedirs(dest, exist_ok=True)
            with open(os.path.join(dest, module + ".efi"), "wb") as fh:
                fh.write(exe)
            inf = ("[Defines]\n"
                   "  INF_VERSION = 0x0001001B\n"
                   "  BASE_NAME = %s\n"
                   "  FILE_GUID = %s\n"
                   "  MODULE_TYPE = %s\n"
                   "  VERSION_STRING = 1.0\n\n"
                   "[Binaries.AARCH64]\n" % (module, guid, FILE_TYPES.get(ftype, "DXE_DRIVER")))
            if depex is not None:
                with open(os.path.join(dest, module + ".depex"), "wb") as fh:
                    fh.write(depex)
                inf += "  DXE_DEPEX|%s.depex|*\n" % module
            inf += "  PE32|%s.efi|*\n" % module
            with open(os.path.join(dest, module + ".inf"), "w", newline="\n") as fh:
                fh.write(inf)
        records.append({"name": module, "type": FILE_TYPES.get(ftype, hex(ftype)),
                        "path": "%s/%s" % (relative, module), "file_guid": guid,
                        "sha256": hashlib.sha256(exe).hexdigest()})

    print("# %s: %d drivers, %d raw files, dxe volume %#x bytes, xbl sha256 %s"
          % (os.path.basename(args.xbl), len(records), len(rawfiles), len(dxe), digest),
          file=sys.stderr)
    if args.list:
        for name, n in rawfiles:
            print("raw        %-52s %d bytes" % (name, n))
        return
    manifest = {"xbl_sha256": digest, "dxe_volume_bytes": len(dxe),
                "modules": records, "raw_files": [n for n, _ in rawfiles]}
    os.makedirs(args.out, exist_ok=True)
    path = os.path.join(args.out, "manifest.json")
    with open(path, "w", newline="\n") as fh:
        json.dump(manifest, fh, indent=2)
        fh.write("\n")
    print("wrote %s" % path, file=sys.stderr)


if __name__ == "__main__":
    main()
