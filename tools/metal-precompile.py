#!/usr/bin/env python3
"""Compile the static default variants of a set of Metal libraries into an Arcturus stage-cache seed.

This is the host side of the compiled-stage cache (graphics/arcturus/src/compiler.cpp, kCacheBuild): the same
compiler that runs on the phone is built for the host (graphics/arcturus/tools/mk-mesa-host.sh, `make sweep MESA=1`)
and every function of every library given is compiled with it, writing its stage where the phone looks for the seed
(the image's /hakios/share/arcturus-engine-cache). Only what is static -- the default function-constant values, no
specialised known buffer -- is compiled; a stage that the phone asks for with those values is found by name (the file
name is a hash of the compiler's key, its layout and the function's bitcode and constants, and a stage of another
build is never taken: it simply compiles again).

  metal-precompile.py --sweep out/host-mesa/sweep --input DIR --output DIR [--jobs N]

INPUT holds .metallib files (recursively); OUTPUT gets the *.stage / *.kernel files. HAKIOS_METAL_FS_WAVE=64 is set
for the sweep as metal_fs64=1 sets it on the phone, so fragment stages land under the names the phone computes.
"""
import argparse
import os
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

CACHE_NAME = re.compile(r"^[0-9a-f]{8}-[0-9a-f]{16}[0-9a-f]{16}\.(stage|kernel)$")
MACHO_MAGIC_64 = b"\xcf\xfa\xed\xfe"
BITCODE_MAGIC = 0x0B17C0DE


def archive_members(blob):
    """Embedded MTLB libraries from the __TEXT,__metallib section of a Metal binary archive."""
    if len(blob) < 32 or blob[:4] != MACHO_MAGIC_64 or struct.unpack_from("<I", blob, 12)[0] != 13:
        return []
    count, size = struct.unpack_from("<II", blob, 16)
    position, end = 32, 32 + size
    if end > len(blob) or count > size // 8:
        return []
    members = []
    for _ in range(count):
        if position + 8 > end:
            return []
        kind, size = struct.unpack_from("<II", blob, position)
        if size < 8 or position + size > end:
            return []
        if kind == 0x19:
            if size < 72:
                return []
            sections = struct.unpack_from("<I", blob, position + 64)[0]
            if 72 + 80 * sections > size:
                return []
            for section in range(sections):
                at = position + 72 + 80 * section
                name, segment, _, length, offset = struct.unpack_from("<16s16sQQI", blob, at)
                if (name.rstrip(b"\0"), segment.rstrip(b"\0")) != (b"__metallib", b"__TEXT"):
                    continue
                limit = offset + length
                if limit > len(blob):
                    return []
                while (found := blob.find(b"MTLB", offset, limit)) >= 0:
                    if found + 88 > limit:
                        break
                    length = struct.unpack_from("<Q", blob, found + 16)[0]
                    if length < 88 or found + length > limit:
                        break
                    members.append(blob[found:found + length])
                    offset = found + length
        position += size
    return members


def runtime_modules(blob):
    """Count AIR modules when BLOB is an indexed Metal runtime support library; 0 otherwise (e.g. a MTLB or a Mach-O)."""
    if len(blob) < 24:
        return 0
    count = struct.unpack_from("<I", blob)[0]
    if count == 0 or count > len(blob) // 24:
        return 0
    offsets = []
    position = 4
    for _ in range(count):
        stop = blob.find(b"\0", position)
        if stop <= position or stop + 5 > len(blob):
            return 0
        offsets.append(struct.unpack_from("<I", blob, stop + 1)[0])
        position = stop + 5
    for offset, end in zip(offsets, offsets[1:] + [len(blob)]):
        if offset != position or end > len(blob) or end - position < 28:
            return 0
        length, magic, _, bitcode, bitcode_length = struct.unpack_from("<IIIII", blob, offset)
        if length != end - offset - 4 or magic != BITCODE_MAGIC or bitcode + bitcode_length > length:
            return 0
        if blob[offset + 4 + bitcode:offset + 8 + bitcode] != b"BC\xc0\xde":
            return 0
        position = end
    return count


def run_sweep(sweep, library, env, log, jobs):
    """Compile one .metallib; returns the sweep exit code."""
    run = subprocess.run([str(sweep), "-j", str(jobs), str(library)], env=env,
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
    log.write(run.stdout)
    if run.returncode != 0:
        log.write("\n[exit %d]\n" % run.returncode)
    return run.returncode


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--sweep", required=True, type=Path)
    ap.add_argument("--input", required=True, type=Path, help="directory of .metallib files (recursive)")
    ap.add_argument("--output", required=True, type=Path)
    ap.add_argument("--jobs", default="2")
    ap.add_argument("--log", type=Path)
    args = ap.parse_args()

    sweep = args.sweep.resolve()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=True)
    log = args.log.open("w") if args.log else open(os.devnull, "w")
    env = dict(os.environ)
    env["ARCTURUS_ENGINE_CACHE"] = str(out)
    env["HAKIOS_METAL_FS_WAVE"] = "64"
    env.pop("ARCTURUS_ENGINE_CACHE_SEED", None)

    files = sorted(p for p in args.input.rglob("*") if p.is_file() and p.suffix.lower() == ".metallib")
    print("metal-precompile: %d metallib files in %s" % (len(files), args.input), flush=True)
    if not files:
        print("metal-precompile: nothing to compile", file=sys.stderr)
        return 1

    failed = 0
    with tempfile.TemporaryDirectory(prefix="metal-seed-") as scratch:
        for index, path in enumerate(files, 1):
            blob = path.read_bytes()
            modules = runtime_modules(blob)
            if modules:
                print("  [%d/%d] %s: runtime support library (%d modules), skipped" % (index, len(files), path.name, modules),
                      flush=True)
                continue
            members = archive_members(blob)
            if members:
                targets = []
                for mi, member in enumerate(members):
                    target = Path(scratch) / ("m%d.metallib" % mi)
                    target.write_bytes(member)
                    targets.append(target)
                label = "%s (%d embedded)" % (path.name, len(members))
            else:
                targets = [path]
                label = path.name
            log.write("\n### %s\n" % path)
            rc = 0
            for target in targets:
                rc |= run_sweep(sweep, target, env, log, args.jobs)
            failed += rc != 0
            print("  [%d/%d] %s: %s" % (index, len(files), label, "failed" if rc else "done"), flush=True)

    entries = sorted(p for p in out.iterdir() if p.is_file() and CACHE_NAME.match(p.name))
    total = sum(p.stat().st_size for p in entries)
    generations = sorted({p.name.split("-", 1)[0] for p in entries})
    unusual = sorted(p.name for p in out.iterdir()
                     if p.is_file() and not CACHE_NAME.match(p.name) and not p.name.endswith(".tmp"))
    print("metal-precompile: %d cache entries, %d bytes, generation(s) %s" %
          (len(entries), total, ", ".join(generations) or "none"), flush=True)
    if unusual:
        print("metal-precompile: %d other files (ignored): %s" % (len(unusual), ", ".join(unusual[:5])), flush=True)
    if failed:
        print("metal-precompile: %d libraries failed to sweep" % failed, file=sys.stderr)
    log.close()
    (args.output / "seed-manifest.txt").write_text(
        "entries %d\nbytes %d\ngenerations %s\n" % (len(entries), total, " ".join(generations)), encoding="utf-8")
    return 0 if entries else 2


if __name__ == "__main__":
    sys.exit(main())
