#!/usr/bin/env python3
"""Make sure kern.bootargs masks rd=md0 -- the exact change of kernel/patches/0006.

usage: hide-rd.py <assembled kernel tree>

Darwin 26/27's launchd reads "rd=md0" out of the boot-args and takes the boot for the restore
environment: it then runs only the restore boot tasks (restore-datapartition wants
/usr/libexec/HorizonSetup, which iOS 27's rootfs does not ship -- it lives in the restore
ramdisk -- and a program that dies there is a userspace panic). The kernel has rooted on md0
long before user space asks, so the word is blanked in the copy handed out by
sysctl_sysctl_bootargs (bsd/kern/kern_sysctl.c).

Upstream's kernel/patches/0006-bsd-process.patch already inserts that loop, and assemble.sh
applies it to $XNU_SRC before this step runs. So normally there is nothing to do here: the
check is that the assembled tree really carries the mask. If a tree does not (an older patch
series), the same loop is inserted after sysctl_sysctl_bootargs' strlcpy -- never into
PE_boot_args() itself, which every kernel caller sees.
"""
import os
import re
import sys

MASK = 'strnstr(w, "rd=md"'


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    path = os.path.join(sys.argv[1], 'bsd/kern/kern_sysctl.c')
    text = open(path, encoding='utf-8', newline='').read()
    if MASK in text:
        print(f'{path}: rd=md0 already blanked (upstream patch 0006)')
        return
    start = text.find('sysctl_sysctl_bootargs')
    if start < 0:
        sys.exit(f'{path}: no sysctl_sysctl_bootargs')
    end = text.find('\n}', start)
    if end < 0:
        end = len(text)
    seg = text[start:end]
    m = re.search(r'(?m)^([ \t]*)strlcpy\(buf, PE_boot_args\(\), BOOT_LINE_LENGTH\);[ \t]*\r?\n', seg)
    if not m:
        sys.exit(f'{path}: sysctl_sysctl_bootargs changed since this patch was written '
                 f'(no strlcpy of PE_boot_args)')
    ind = m.group(1)
    step = ' ' * max(1, len(ind) // 2)
    loop = (
        f'{ind}/*\n'
        f'{ind} * hakios: the root is a RAM disk (rd=mdN), and Darwin 26\'s launchd takes "rd=md0"\n'
        f'{ind} * in the boot-args for the restore environment: the kernel has found its root\n'
        f'{ind} * already; user space is shown the line without that word (patch 0006).\n'
        f'{ind} */\n'
        f'{ind}for (char *w = buf; (w = strnstr(w, "rd=md", (size_t)(buf + sizeof(buf) - w))) != NULL;) {{\n'
        f'{ind}{step}if (w == buf || w[-1] == \' \') {{\n'
        f'{ind}{step}{step}while (*w != \'\\0\' && *w != \' \') {{\n'
        f'{ind}{step}{step}{step}*w++ = \' \';\n'
        f'{ind}{step}{step}}}\n'
        f'{ind}{step}}} else {{\n'
        f'{ind}{step}{step}w++;\n'
        f'{ind}{step}}}\n'
        f'{ind}}}\n'
    )
    seg2 = seg[:m.end()] + loop + seg[m.end():]
    text = text[:start] + seg2 + text[end:]
    open(path, 'w', encoding='utf-8', newline='').write(text)
    print(f'{path}: rd=md0 blanked in kern.bootargs')


main()
