#!/usr/bin/env python3
"""
Turn a Qualcomm XBL platform configuration (`uefiplat.cfg`) into the
`gMemoryDescriptor[]` table that Mu-Silicium's MemoryMapLib wants.

Every Qualcomm phone carries this file inside its own XBL: the [MemoryMap]
section lists the RAM regions the firmware wants described to UEFI, and
[RegisterMap] lists the MMIO windows.  Our hotdogbPkg is built from the one in
this phone's xbl.img, so the map is the phone's own and not a close relative's.

    tools/cfg-to-memmap.py out/uefiplat.cfg > MemoryMapLib.c  (see --wrap)

The last row is the XNU payload window: the loader copies the kernel and the
system images there, so it has to stay out of the allocator.
"""
import argparse
import re
import sys

LINE = re.compile(
    r'^\s*(0x[0-9A-Fa-f]+)\s*,\s*(0x[0-9A-Fa-f]+)\s*,\s*"([^"]*)"\s*,\s*'
    r'([A-Za-z_]+)\s*,\s*([A-Za-z_]+)\s*,\s*([A-Za-z_]+)\s*,\s*([A-Za-z_]+)\s*,\s*([A-Za-z_]+)\s*$')


def table(text):
    rows = []
    section = None
    for raw in text.splitlines():
        line = raw.split('#', 1)[0].strip()
        if not line:
            continue
        if line.startswith('['):
            section = line.strip('[]').strip()
            continue
        if section not in ('MemoryMap', 'RegisterMap'):
            continue
        m = LINE.match(line)
        if m:
            rows.append(m.groups())
    return rows


def c_array(rows, payload):
    out = []
    for (base, size, name, build, res, attr, memtype, cache) in rows:
        out.append('  {"%s", 0x%08X, 0x%08X, %s, %s, %s, %s, %s},'
                   % (name, int(base, 16), int(size, 16), build, res, attr, memtype, cache))
    base, size = payload
    out.append('  {"XNU Payload", 0x%08X, 0x%08X, AddMem, SYS_MEM, SYS_MEM_CAP, Reserv, WRITE_BACK_XN},'
               % (base, size))
    return '\n'.join(out)


HEAD = '''#include <Library/MemoryMapLib.h>

/*
 * Generated from this phone's own XBL: the [MemoryMap] and [RegisterMap]
 * sections of the uefiplat.cfg inside xbl.img (tools/cfg-to-memmap.py).
 * Do not copy a sibling device's table: the DRAM splits differ per board.
 */
STATIC EFI_MEMORY_REGION_DESCRIPTOR gMemoryDescriptor[] = {
'''

TAIL = '''};

VOID
GetMemoryMap (
  OUT EFI_MEMORY_REGION_DESCRIPTOR **MemoryDescriptor,
  OUT UINT8 *MemoryDescriptorCount)
{
  *MemoryDescriptor = gMemoryDescriptor;
  *MemoryDescriptorCount = ARRAY_SIZE (gMemoryDescriptor);
}
'''


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('cfg', help='uefiplat.cfg pulled out of xbl.img')
    ap.add_argument('--payload', default='0xF0000000:0x04000000',
                    help='PAYLOAD_BASE:PAYLOAD_SIZE reserved for the XNU payload')
    ap.add_argument('--wrap', action='store_true', help='emit the whole MemoryMapLib.c')
    args = ap.parse_args()

    text = open(args.cfg, encoding='utf-8', errors='replace').read()
    rows = table(text)
    if not rows:
        sys.exit('no memory map rows in %s' % args.cfg)
    pb, ps = (int(x, 0) for x in args.payload.split(':'))
    body = c_array(rows, (pb, ps))
    print(HEAD + body + TAIL if args.wrap else body)


if __name__ == '__main__':
    main()
