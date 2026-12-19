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

The loader watches the kernel's heartbeat from the first core reading the memory directly; the
kernel increments it on another core through its cache.  Without a clean of that line the loader
reads a stale value.

3. Feed the watchdog and raise the heartbeat from a kernel thread.

The delayed thread call that re-arms hv_wdt_pet never fires a second time on this kernel: the
first call (in hv_wdt_pet_init) raises the heartbeat once, after which it stays put.  The loader
takes the live kernel for a hung one 50 s after the hand-off, dumps its log and stops watching,
so the log ends about a minute into the run ("THE KERNEL HUNG on core 400: no sign of life for
50 seconds").  A kernel thread waiting 10 s on delay_for_interval() -- the timer the battery
thread already uses -- keeps both going; a beat from the thread call too, if it ever comes
back, is harmless.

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

INC_OLD = '#include <kern/thread_call.h>\n'
INC_NEW = '#include <kern/thread_call.h>\n#include <kern/thread.h>\n'

INIT_OLD = (
    '__startup_func\n'
    'static void\n'
    'hv_wdt_pet_init(void)\n'
    '{\n'
    '\tPE_parse_boot_argn("hv_wdt_pet", &hv_wdt_enabled, sizeof(hv_wdt_enabled));\n'
    '\thv_wdt_call = thread_call_allocate(hv_wdt_pet, NULL);\n'
    '\thv_wdt_pet(NULL, NULL);\n'
    '}\n'
)
INIT_NEW = (
    '/*\n'
    ' * hakios: the timer-driven thread call that used to re-arm hv_wdt_pet never fires a second\n'
    ' * time on this kernel (the first call, below, raises the heartbeat once); the watching loader\n'
    ' * then takes the live kernel for a hung one 50 s after the hand-off and freezes its log.\n'
    ' * A kernel thread waiting the same 10 s with delay_for_interval() keeps feeding the watchdog\n'
    ' * and raising the heartbeat; should the thread call fire too, each only adds a beat.\n'
    ' */\n'
    'static void\n'
    'hv_wdt_pet_thread(void *parameter, wait_result_t result)\n'
    '{\n'
    '\tloader_log_line("hakios: hv_wdt_pet: the 10 s heartbeat thread is running\\n");\n'
    '\tfor (;;) {\n'
    '\t\tdelay_for_interval(HV_WDT_PET_SECONDS, NSEC_PER_SEC);\n'
    '\t\thv_wdt_pet(NULL, NULL);\n'
    '\t}\n'
    '}\n'
    '\n'
    '__startup_func\n'
    'static void\n'
    'hv_wdt_pet_init(void)\n'
    '{\n'
    '\tthread_t thread;\n'
    '\n'
    '\tPE_parse_boot_argn("hv_wdt_pet", &hv_wdt_enabled, sizeof(hv_wdt_enabled));\n'
    '\thv_wdt_call = thread_call_allocate(hv_wdt_pet, NULL);\n'
    '\thv_wdt_pet(NULL, NULL);\n'
    '\tif (kernel_thread_start(hv_wdt_pet_thread, NULL, &thread) == KERN_SUCCESS) {\n'
    '\t\tthread_deallocate(thread);\n'
    '\t}\n'
    '}\n'
)


def replace_once(text, old, new, what, already):
    if already in text:
        return text, False
    n = text.count(old)
    if n != 1:
        sys.exit(f'{path}: expected {what} once, found {n} -- loader_return.c changed upstream')
    return text.replace(old, new), True


if len(sys.argv) != 2:
    sys.exit(__doc__)
path = sys.argv[1]
text = open(path, encoding='utf-8', newline='').read()

text, changed = replace_once(text, OLD, NEW, 'the bootcpu line', 'reason != 2 && PE_parse_boot_argn("bootcpu"')
if changed:
    print(f'{path}: checkpoint no longer parses boot arguments before BootArgs exists')

text, changed = replace_once(text, BEAT_OLD_1, BEAT_NEW_1, 'the sleep heartbeat', '\tdc cvac' if False else
                             '__asm__ volatile ("dc cvac, %0\\n\\tdsb sy" : : "r" ((uintptr_t)&loader_live.heartbeat)')
if changed:
    print(f'{path}: sleep heartbeat written back to RAM')

text, changed = replace_once(text, BEAT_OLD_2, BEAT_NEW_2, 'the timer heartbeat',
                             '\tif (loader_live.heartbeat % MEMORY_REPORT_BEATS == 0) {')
if changed:
    print(f'{path}: timer heartbeat written back to RAM')

text, changed = replace_once(text, INC_OLD, INC_NEW, 'the thread_call include', '#include <kern/thread.h>\n')
if changed:
    print(f'{path}: kern/thread.h included')

text, changed = replace_once(text, INIT_OLD, INIT_NEW, 'hv_wdt_pet_init', 'hv_wdt_pet_thread(void')
if changed:
    print(f'{path}: heartbeat and watchdog fed by a 10 s kernel thread')

open(path, 'w', encoding='utf-8', newline='').write(text)
