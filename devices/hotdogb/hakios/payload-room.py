#!/usr/bin/env python3
"""Point the loader at hotdogb's 80 MB payload reservation (0xEF000000..0xF4000000).

The UEFI memory map (devices/hotdogb/uefi/files/.../MemoryMapLib.c), BootShim and
XnuLoader.h reserve 80 MB there instead of the upstream default 64 MB: the hotdogb
kernel is 21.5 MB and the firmware ramdisk md1 (fw/ with modem.mdt/b*, the RMTFS NV
snapshots...) is 47 MB, so the XNUP payload is 68.4 MB and both XnuLoader
(XNU_PAYLOAD_MAX_SIZE) and the loader (PAYLOAD_MAX_SIZE) refuse it.  The loader's
conventions.h carries the upstream 0xF0000000 / 64 MB defaults; rewrite them in the
assembled tree before the loader is built.

usage: payload-room.py <hakios repo root>
"""
import re
import sys


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    path = sys.argv[1] + '/arch/arm64/boot/src/conventions.h'
    with open(path, encoding='utf-8', newline='') as f:
        t = f.read()
    for name, value in (('PAYLOAD_BASE', '0xEF000000ULL'), ('PAYLOAD_MAX_SIZE', '0x05000000ULL')):
        t, n = re.subn(r'(?m)^(#define\s+%s\s+)0x[0-9A-Fa-f]+ULL' % name, r'\g<1>' + value, t)
        if n != 1:
            sys.exit(f'{path}: expected one #define {name}, found {n}')
    with open(path, 'w', encoding='utf-8', newline='') as f:
        f.write(t)
    print(f'{path}: PAYLOAD_BASE 0xEF000000, PAYLOAD_MAX_SIZE 0x05000000 (80 MB)')


main()
