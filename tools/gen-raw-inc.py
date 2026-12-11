#!/usr/bin/env python3
"""Regenerate Platforms/OnePlus/hotdogbPkg/Include/RAW.inc from the firmware at hand.

The FDF ships every file under Binaries/hotdogb/RawFiles as a FREEFORM entry, and
the panel bitmaps are only shipped when USE_CUSTOM_DISPLAY_DRIVER is on. The list
has to match the files that actually exist, or EDK2 stops on a missing FDF file --
the upstream package shipped a list copied from another phone, referencing 16
files that are not here and ignoring 22 that are.

GUIDs are taken from the existing RAW.inc where the name matches, so a rerun does
not churn the diff; new names get a stable uuid5 of the device and file name.
"""
import argparse
import os
import re
import sys
import uuid

NS = uuid.UUID("6ba7b810-9dad-11d1-80b4-00c04fd430c8")  # DNS namespace, fixed forever
TAG = "hotdogb:"

ENTRY = """  FILE FREEFORM = {guid} {{
    SECTION UI = "{name}"
    SECTION RAW = Binaries/hotdogb/RawFiles/{name}
  }}
"""


def existing_guids(path):
    if not os.path.exists(path):
        return {}
    text = open(path, encoding="utf-8", errors="replace").read()
    pairs = re.findall(
        r'FILE FREEFORM = ([0-9A-Fa-f-]{36})\s*\{[^}]*?SECTION UI = "([^"]+)"', text, re.S
    )
    return {name: guid.upper() for guid, name in pairs}


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("tree", nargs="?", default="Mu-Silicium",
                    help="Mu-Silicium checkout (default: ./Mu-Silicium)")
    ap.add_argument("--raw-files", help="override Binaries/hotdogb/RawFiles")
    ap.add_argument("--dry-run", action="store_true")
    args = ap.parse_args()

    tree = os.path.abspath(args.tree)
    inc = os.path.join(tree, "Platforms/OnePlus/hotdogbPkg/Include/RAW.inc")
    raw = args.raw_files or os.path.join(tree, "Binaries/hotdogb/RawFiles")

    if not os.path.isdir(raw):
        sys.exit(
            "gen-raw-inc: %s is missing.\n"
            "The Binaries submodule did not come down (or upstream has no hotdogb "
            "firmware). Run: git -C %s submodule update --init --depth 1 Binaries"
            % (raw, tree)
        )

    have = sorted(
        n for n in os.listdir(raw)
        if os.path.isfile(os.path.join(raw, n))
        and not n.startswith(".")
        and not n.endswith((".orig", ".bak", ".rej"))
    )
    if not have:
        sys.exit("gen-raw-inc: %s is empty" % raw)

    guids = existing_guids(inc)
    reused = 0
    fresh = []

    def entry(name):
        nonlocal reused
        guid = guids.get(name)
        if guid:
            reused += 1
        else:
            guid = str(uuid.uuid5(NS, TAG + name)).upper()
            fresh.append(name)
        return ENTRY.format(guid=guid, name=name)

    panels = [n for n in have if n.startswith("Panel")]
    others = [n for n in have if not n.startswith("Panel")]

    out = ["!if $(USE_CUSTOM_DISPLAY_DRIVER) == 1\n"]
    out += [entry(n) for n in panels]
    out.append("!endif\n\n")
    out += [entry(n) for n in others]
    text = "".join(out)

    print("gen-raw-inc: %d panel files, %d other files, %d GUIDs reused, %d new"
          % (len(panels), len(others), reused, len(fresh)))
    for n in fresh:
        print("  new: %s" % n)

    if args.dry_run:
        return
    with open(inc, "w", newline="\n") as f:
        f.write(text)
    print("gen-raw-inc: wrote %s" % inc)


if __name__ == "__main__":
    main()
