import sys

# ---------- 1) pack-bootimg.py: 校验 shim 的 UEFI 落址 ----------
p = 'tools/pack-bootimg.py'
s = open(p, encoding='utf-8', newline='').read()
N = '\r\n' if '\r\n' in s else '\n'

old = '''    if shim[56:60] != b"ARMd":   # BootImageHeader signature the shim is built with
        sys.exit("pack-bootimg: BootShim.bin has no ARMd header; rebuild it with "
                 "-DREQUIRES_KERNEL_HEADER=1")
'''

new = '''    # The shim is an arm64 image whose header says where it puts the UEFI (text_offset, image_size).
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
'''

old = old.replace('\n', N)
new = new.replace('\n', N)
if s.count(old) != 1:
    sys.exit('shim check block: %d' % s.count(old))
s = s.replace(old, new)

old2 = 'HEADER_V2_SIZE = 1660' + N
new2 = ('HEADER_V2_SIZE = 1660' + N + N +
        "# FD_BASE of the port's memory map: what the shim must be built for, and what board.dts declares." + N +
        'FD_BASE = 0x9FC00000' + N)
if s.count(old2) != 1:
    sys.exit('header const: %d' % s.count(old2))
s = s.replace(old2, new2)
open(p, 'w', encoding='utf-8', newline='').write(s)
print('pack-bootimg.py: shim 落址校验')

# ---------- 2) apply.sh: 编译带 header 的 BootShim ----------
q = 'devices/hotdogb/uefi/apply.sh'
a = open(q, encoding='utf-8', newline='').read()
M = '\r\n' if '\r\n' in a else '\n'

anchor = '# RAW.inc lists the FREEFORM files the FDF ships.' + M

block = '''# The BootShim the port starts from. Mu-Silicium ships one built for its own memory map and without a
# kernel header, and either is enough to keep this phone in fastboot: ABL reads the UEFI's load address
# and size out of that header, and they have to be this phone's. Built here so the numbers come from the
# device package instead of from a binary nobody can reproduce.
say "boot shim"
clang --target=aarch64-linux-gnu -c "$DEST/BootShim/BootShim.S" -o "$DEST/BootShim/BootShim.elf" \\
      -DFD_BASE=0x9FC00000 -DFD_SIZE=0x300000 -DPAYLOAD_BASE=0xF0000000 -DREQUIRES_KERNEL_HEADER=1
llvm-objcopy -O binary "$DEST/BootShim/BootShim.elf" "$DEST/BootShim/BootShim.bin"
python3 - "$DEST/BootShim/BootShim.bin" <<'PY'
import struct, sys
b = open(sys.argv[1], "rb").read()
if len(b) < 64 or b[56:60] != b"ARMd":
    raise SystemExit("apply: BootShim.bin is not an arm64 image with a header (%d bytes)" % len(b))
at, size = struct.unpack_from("<QQ", b, 8)
if (at, size) != (0x9FC00000, 0x300000):
    raise SystemExit("apply: BootShim.bin puts the UEFI at %#x, %#x bytes" % (at, size))
print("apply: BootShim.bin %d bytes, UEFI at %#x, %#x bytes" % (len(b), at, size))
PY

'''
block = block.replace('\n', M)

if a.count(anchor) != 1:
    sys.exit('apply anchor: %d' % a.count(anchor))
a = a.replace(anchor, block + anchor)
open(q, 'w', encoding='utf-8', newline='').write(a)
print('apply.sh: 编译并校验 BootShim')
