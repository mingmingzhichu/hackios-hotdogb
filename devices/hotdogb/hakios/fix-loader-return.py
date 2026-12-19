#!/usr/bin/env python3
"""Patches to loader_return.c that the hotdogb port needs.

1. Keep a checkpoint from dereferencing a null BootArgs.

loader_jump() parses "bootcpu" out of the boot arguments before it hands the core back to the
loader.  A checkpoint can fire before those exist -- cp30 is arm_init's very first statement,
where BootArgs is still NULL -- and PE_parse_boot_argn() then reads through it (esr=0x96000005,
far=0x6), the exception vector double-faults, and the phone sits silent on "jumping to ...".

A checkpoint is a bring-up stop: the core goes back to the loader, which is the one that decides
what happens to it.  So the bootcpu branch is skipped for reason 2 (checkpoint); the orderly
return (reason 0: panic, halt, timer) keeps it.

2. Write the heartbeat back to RAM so the watching loader sees it.

The loader watches the kernel's heartbeat from the first core with its caches off, reading the
memory directly; the kernel increments it on the kernel's core through its cache.  Without a
clean of that line the loader keeps reading the old value, declares a live kernel hung
("THE KERNEL HUNG on core 400: no sign of life for 50 seconds"), dumps the log and stops
watching -- so the log loses everything after the first minute.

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

BEAT_OLD_1 = (
    '\tif (feed) {\n'
    '\t\thv_wdt_feed();\n'
    '\t\tloader_live.heartbeat++;\n'
    '\t}\n'
)
BEAT_NEW_1 = (
    '\tif (feed) {\n'
    '\t\thv_wdt_feed();\n'
    '\t\tloader_live.heartbeat++;\n'
    '\t\t/* (the loader watches from another core with its caches off: write the line back) */\n'
    '\t\t__asm__ volatile ("dc cvac, %0\\n\\tdsb sy" : : "r" ((uintptr_t)&loader_live.heartbeat) : "memory");\n'
    '\t}\n'
)

BEAT_OLD_2 = (
    '\thv_wdt_feed();\n'
    '\tif (++loader_live.heartbeat % MEMORY_REPORT_BEATS == 0) {\n'
)
BEAT_NEW_2 = (
    '\thv_wdt_feed();\n'
    '\tloader_live.heartbeat++;\n'
    '\t/*\n'
    '\t * The loader reads this from another core with its caches off, straight from RAM: without\n'
    '\t * writing the line back it keeps seeing the old count and takes a live kernel for a hung\n'
    '\t * one, drops its log and stops watching -- a false "THE KERNEL HUNG ... for 50 seconds".\n'
    '\t */\n'
    '\t__asm__ volatile ("dc cvac, %0\\n\\tdsb sy" : : "r" ((uintptr_t)&loader_live.heartbeat) : "memory");\n'
    '\tif (loader_live.heartbeat % MEMORY_REPORT_BEATS == 0) {\n'
)


def replace_once(text, old, new, what):
    if new in text:
        return text, False
    n = text.count(old)
    if n != 1:
        sys.exit(f'{path}: expected {what} once, found {n} -- loader_return.c changed upstream')
    return text.replace(old, new), True


if len(sys.argv) != 2:
    sys.exit(__doc__)
path = sys.argv[1]
text = open(path, encoding='utf-8', newline='').read()

text, changed = replace_once(text, OLD, NEW, 'the bootcpu line')
if changed:
    print(f'{path}: checkpoint no longer parses boot arguments before BootArgs exists')

text, changed = replace_once(text, BEAT_OLD_1, BEAT_NEW_1, 'the sleep heartbeat')
if changed:
    print(f'{path}: sleep heartbeat written back to RAM')

text, changed = replace_once(text, BEAT_OLD_2, BEAT_NEW_2, 'the timer heartbeat')
if changed:
    print(f'{path}: timer heartbeat written back to RAM')

open(path, 'w', encoding='utf-8', newline='').write(text)
