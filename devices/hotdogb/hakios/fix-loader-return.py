#!/usr/bin/env python3
"""Keep a checkpoint from dereferencing a null BootArgs.

loader_jump() parses "bootcpu" out of the boot arguments before it hands the core back to the
loader.  A checkpoint can fire before those exist -- cp30 is arm_init's very first statement,
where BootArgs is still NULL -- and PE_parse_boot_argn() then reads through it (esr=0x96000005,
far=0x6), the exception vector double-faults, and the phone sits silent on "jumping to ...".

A checkpoint is a bring-up stop: the core goes back to the loader, which is the one that decides
what happens to it.  So the bootcpu branch is skipped for reason 2 (checkpoint); the orderly
return (reason 0: panic, halt, timer) keeps it.

usage: fix-loader-return.py <path to arch/arm64/kernel/loader_return.c>
"""
import sys

OLD = '\tif (PE_parse_boot_argn("bootcpu", &own_core, sizeof(own_core))) {'
NEW = (
    '\t/*\n'
    '\t * Not for a checkpoint: one can fire before BootArgs is set (arm_init\'s first line), and\n'
    '\t * PE_parse_boot_argn() reads BootArgs -- a null dereference, at the one moment the loader is\n'
    '\t * waiting to be handed the core back. A checkpoint leaves the core to the loader anyway.\n'
    '\t */\n'
    '\tif (reason != 2 && PE_parse_boot_argn("bootcpu", &own_core, sizeof(own_core))) {'
)

def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    path = sys.argv[1]
    text = open(path, encoding='utf-8', newline='').read()
    if NEW in text:
        print(f'{path}: already fixed')
        return
    n = text.count(OLD)
    if n != 1:
        sys.exit(f'{path}: expected the bootcpu line once, found {n} -- loader_return.c changed upstream')
    open(path, 'w', encoding='utf-8', newline='').write(text.replace(OLD, NEW))
    print(f'{path}: checkpoint no longer parses boot arguments before BootArgs exists')

main()
