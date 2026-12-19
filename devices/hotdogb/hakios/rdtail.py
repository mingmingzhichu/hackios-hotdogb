#!/usr/bin/env python3
"""More RAM for Darwin: spill the end of the resident root image out of the kernel's window.

hotdogb's RAM is 8 GB, but the kernel's one contiguous window is 6.19 GB (0xF4000000..0x280000000;
the XNU payload holds 0xEF000000..0xF4000000 (80 MB) and the firmware's own allocations sit below it).
The 4.3 GB root image lives inside that window, so Darwin has only some 1.8 GB left.  xnu-uefi
0.8.0 (arch/arm64/boot/src/spill.c there) moves the image's tail into free RAM outside the
window, keeps 64 MB of the image in the window for the volume's superblocks, leaves 128 MB free
for the firmware, and tells the kernel where the pieces are with boot-arg
rdtail=ADDRESS:BYTES,...; the kernel's md0 then spans the in-window part and the pieces
(bsd/dev/memdev.c, from the darwin branch's 0007-vfs.patch).

usage: rdtail.py <hakios repo root> <assembled XNU tree>
"""
import os
import re
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))


def read(path):
    return open(path, encoding='utf-8', newline='').read()


def write(path, text):
    open(path, 'w', encoding='utf-8', newline='').write(text)


def sub1(text, old, new, what, path):
    n = text.count(old)
    if n != 1:
        sys.exit(f'{path}: {what}: expected 1 occurrence, found {n}')
    return text.replace(old, new, 1)


def loader(repo):
    boot = os.path.join(repo, 'arch/arm64/boot')

    # 1. spill.c itself
    shutil.copyfile(os.path.join(HERE, 'rdtail', 'spill.c'), os.path.join(boot, 'src', 'spill.c'))

    # 2. loader.c includes it before run.c
    path = os.path.join(boot, 'loader.c')
    t = read(path)
    if 'src/spill.c' not in t:
        m = re.search(r'(?m)^#include "src/run\.c".*$', t)
        if not m:
            sys.exit(f'{path}: no #include "src/run.c"')
        line = '#include "src/spill.c"            /* the end of the system\'s image in RAM the kernel has no use for */\n'
        t = t[:m.start()] + line + t[m.start():]
        write(path, t)
        print(f'{path}: includes src/spill.c')
    else:
        print(f'{path}: already includes src/spill.c')

    # 3. run.c: spill_out() before the image is described, spill_argument() into the boot args
    path = os.path.join(boot, 'src', 'run.c')
    t = read(path)
    if 'spill_out(' in t:
        print(f'{path}: already spills')
    else:
        t = sub1(t, '\t\tresident_rd_size = pi.resident_rd;\n',
                 '\t\tspilled = 0;\n\t\tresident_rd_size = pi.resident_rd;\n',
                 'resident_rd assignment', path)
        t = sub1(t, '\t\tmemcpy((void *)(phys_base + RESIDENT_RD_OFFSET), pi.resident, pi.resident_size);\n',
                 '\t\tspilled = 0;\n\t\tmemcpy((void *)(phys_base + RESIDENT_RD_OFFSET), pi.resident, pi.resident_size);\n',
                 'resident memcpy', path)
        t = sub1(t, '\t\tuint64_t res_size = (resident_rd_size + PAGE_SIZE_MAX - 1) & ~(PAGE_SIZE_MAX - 1);\n',
                 '\t\t/* (what of it stays in the kernel\'s RAM: spill.c) */\n'
                 '\t\tuint64_t res_size = (resident_rd_size - spill_out(kernel, pi.kernel_size) + PAGE_SIZE_MAX - 1) & ~(PAGE_SIZE_MAX - 1);\n',
                 'res_size computation', path)
        logo = '\t/* the boot logo on the screen: where the kernel\'s bar goes under it (osfmk/console/video_console.c) */\n'
        block = (
            '\tif (spilled != 0) {\n'
            '\t\tstatic char text[SPILL_PIECES * 24 + 16];\n'
            '\n'
            '\t\tspill_argument(text, sizeof(text));\n'
            '\t\tfor (const char *c = text; *c && n < BOOT_LINE_LENGTH - 1; c++) {\n'
            '\t\t\tba->commandLine[n++] = *c;\n'
            '\t\t}\n'
            '\t}\n'
        )
        t = sub1(t, logo, block + logo, 'boot logo anchor', path)
        write(path, t)
        print(f'{path}: spills the image tail out and passes rdtail=')

    # 4. commands.c: commands that read or write the image need it whole again in the window
    path = os.path.join(boot, 'src', 'commands.c')
    t = read(path)
    if 'spill_back()' in t:
        print(f'{path}: already spills back')
    else:
        t = sub1(t, '\thost_last_cmd = READ_SYSREG(CNTVCT_EL0);\n\n\t{\n',
                 '\thost_last_cmd = READ_SYSREG(CNTVCT_EL0);\n'
                 '\tif (!busy && (starts_with(cmd, "oem ramdisk") || starts_with(cmd, "oem dsu") || starts_with(cmd, "download:"))) {\n'
                 '\t\tspill_back();           /* (they read and write the image where it lies) */\n'
                 '\t}\n'
                 '\n\t{\n',
                 'fb_command anchor', path)
        write(path, t)
        print(f'{path}: calls spill_back() before image commands')


def kernel(xnu_src):
    path = os.path.join(xnu_src, 'bsd/dev/memdev.c')
    t = read(path)
    if 'md_tail_map' in t:
        print(f'{path}: already maps rdtail pieces')
        return
    patch = os.path.join(HERE, 'rdtail', 'memdev.patch')
    r = subprocess.run(['patch', '-p1', '-f', '-d', xnu_src, '-i', patch],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if r.returncode != 0:
        sys.exit(f'{path}: rdtail patch failed:\n{r.stdout}')
    for root, _dirs, files in os.walk(xnu_src):
        for f in files:
            if f.endswith('.rej'):
                sys.exit(f'{path}: rdtail patch left {os.path.join(root, f)}')
    t = read(path)
    if 'md_tail_map' not in t:
        sys.exit(f'{path}: rdtail patch did not add md_tail_map')
    print(f'{path}: rdtail= pieces mapped into md0')


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    loader(os.path.abspath(sys.argv[1]))
    kernel(os.path.abspath(sys.argv[2]))


main()
