#!/usr/bin/env python3
"""Blank rd=md0 out of what kern.bootargs shows user space -- upstream's patch 0006, verbatim.

usage: hide-rd.py <assembled kernel tree>

Darwin 26/27's launchd reads "rd=md0" out of the boot-args and takes the boot for the restore
environment: it then runs only the restore boot tasks (restore-datapartition wants
/usr/libexec/HorizonSetup, which iOS 27's rootfs does not ship -- it lives in the restore
ramdisk -- and a program that dies there is a userspace panic). The kernel has rooted on md0
long before user space asks, so the word is blanked in the copy handed out.

This is the hunk of kernel/patches/0006-bsd-process.patch (bsd/kern/kern_sysctl.c,
sysctl_sysctl_bootargs). Our earlier version changed PE_boot_args() itself, which every
kernel caller sees; upstream touches only the sysctl copy.
"""
import os
import sys

OLD = "\tstrlcpy(buf, PE_boot_args(), BOOT_LINE_LENGTH);\n\terror = sysctl_io_string(req, buf, BOOT_LINE_LENGTH, 0, NULL);\n"
NEW = (
    "\tstrlcpy(buf, PE_boot_args(), BOOT_LINE_LENGTH);\n"
    "\t/*\n"
    "\t * hakios: launchd reads rd=md0 out of kern.bootargs and takes the boot for the restore\n"
    "\t * environment: the kernel rooted on md0 already, so user space is shown the line\n"
    "\t * without that word (kernel/patches/0006-bsd-process.patch).\n"
    "\t */\n"
    "\tfor (char *w = buf; (w = strnstr(w, \"rd=md\", (size_t)(buf + sizeof(buf) - w))) != NULL;) {\n"
    "\t\tif (w == buf || w[-1] == ' ') {\n"
    "\t\t\twhile (*w != '\\0' && *w != ' ') {\n"
    "\t\t\t\t*w++ = ' ';\n"
    "\t\t\t}\n"
    "\t\t} else {\n"
    "\t\t\tw++;\n"
    "\t\t}\n"
    "\t}\n"
    "\terror = sysctl_io_string(req, buf, BOOT_LINE_LENGTH, 0, NULL);\n"
)


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    path = os.path.join(sys.argv[1], 'bsd/kern/kern_sysctl.c')
    text = open(path, encoding='utf-8', newline='').read()
    if 'hakios: launchd reads rd=md0' in text:
        print(f'{path}: already hidden')
        return
    if text.count(OLD) != 1:
        sys.exit(f'{path}: sysctl_sysctl_bootargs changed since this patch was written '
                 f'({text.count(OLD)} matches)')
    open(path, 'w', encoding='utf-8', newline='').write(text.replace(OLD, NEW))
    print(f'{path}: rd=md0 blanked in kern.bootargs')


main()
