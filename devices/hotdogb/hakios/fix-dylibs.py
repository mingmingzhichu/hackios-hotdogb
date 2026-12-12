#!/usr/bin/env python3
"""Name the CPU subtype of inj26.sh's arm64 dylibs arm64e, where ld64.lld left it 0.

env.sh links our injection libraries for arm64 with -Wl,-fixup_chains and then has
pac_strip rename the header's CPU subtype to arm64e (0x80000002, the pointer
authentication ABI): arm64 code has no PAC instructions for pacstrip to rewrite, and
dyld refuses an arm64e process's plain-arm64 insert with "bad bind opcode 0x00"
(Documentation/darwin26-boot.md, "Our libraries without cctools"). inj26.sh's tail can
stop at its first refusal, so CI runs this over everything that landed in OBJ anyway.

usage: fix-dylibs.py FILE...
"""
import struct
import sys

for path in sys.argv[1:]:
    with open(path, 'r+b') as f:
        magic, cputype, cpusub = struct.unpack('<III', f.read(12))
        if magic == 0xfeedfacf and cputype == 0x0100000c and cpusub == 0:
            f.seek(8)
            f.write(struct.pack('<I', 0x80000002))
            print('  cpu subtype -> arm64e:', path)
        else:
            print('  left alone (%#x/%#x):' % (cputype, cpusub), path)
