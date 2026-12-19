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

4. Write the log back to RAM for the loader reading it live.

The loader reads loader_log, loader_log_len and the ring's position straight from RAM with its caches
off, while the kernel writes them through its cache: a live look ("oem log" during a run) saw stale
lengths and pieces of lines, and the last lines of a hung kernel stayed in the caches and were lost.
Every character written is cleaned to the point of coherency, and the length at the end of each line
(not after every character: the first version did the barriers with interrupts off per character and
also wrote the memory report a second time through loader_log_line; both are gone).

6. A 5 s canary thread of its own ("tl: canary N at US, MS ms since the last"): with the other
timer lines it shows when the kernel stopped running its threads and whether the heartbeat kept
going while the log did not.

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
    '/*\n'
    ' * hakios: a line every 5 s from a thread of its own, beside the heartbeat the loader watches:\n'
    ' * with the other threads\' timer lines it shows when the kernel stopped running its threads, and\n'
    ' * whether the loader\'s heartbeat kept going while this log did not.\n'
    ' */\n'
    'static void\n'
    'hv_hb_canary_thread(void *parameter, wait_result_t result)\n'
    '{\n'
    '\tuint64_t beats = 0, last = mach_absolute_time();\n'
    '\n'
    '\t(void)parameter;\n'
    '\t(void)result;\n'
    '\tfor (;;) {\n'
    '\t\tchar line[96];\n'
    '\t\tuint64_t now, ns, since;\n'
    '\n'
    '\t\tdelay_for_interval(5, NSEC_PER_SEC);\n'
    '\t\tnow = mach_absolute_time();\n'
    '\t\tabsolutetime_to_nanoseconds(now, &ns);\n'
    '\t\tabsolutetime_to_nanoseconds(now - last, &since);\n'
    '\t\tsnprintf(line, sizeof(line), "tl: canary %llu at %llu, %llu ms since the last\\n", ++beats, ns / 1000,\n'
    '\t\t    since / NSEC_PER_MSEC);\n'
    '\t\tloader_log_line(line);\n'
    '\t\tlast = now;\n'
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
    '\tif (kernel_thread_start(hv_hb_canary_thread, NULL, &thread) == KERN_SUCCESS) {\n'
    '\t\tthread_deallocate(thread);\n'
    '\t}\n'
    '}\n'
)

LOG_SYNC_OLD = 'void\nloader_log_putc(char c)\n'
LOG_SYNC_NEW = (
    '/*\n'
    ' * hakios: the loader core reads loader_log, loader_log_len and the ring\'s position straight from\n'
    ' * RAM with its caches off; the kernel writes them through its cache. Without writing each line\n'
    ' * back, and the length after it, a live look ("oem log" while the kernel runs) saw old lengths\n'
    ' * and pieces of lines, and a hung kernel\'s last lines stayed in the caches and were lost.\n'
    ' */\n'
    'static void\n'
    'loader_log_sync(void)\n'
    '{\n'
    '\t__asm__ volatile ("dsb sy" ::: "memory");\n'
    '\t__asm__ volatile ("dc cvac, %0" : : "r" ((uintptr_t)&loader_log_len) : "memory");\n'
    '\t__asm__ volatile ("dc cvac, %0" : : "r" ((uintptr_t)&loader_log_ring_at) : "memory");\n'
    '\t__asm__ volatile ("dc cvac, %0" : : "r" ((uintptr_t)&loader_log_wrapped) : "memory");\n'
    '\t__asm__ volatile ("dsb sy" ::: "memory");\n'
    '}\n'
    '\n'
    'void\nloader_log_putc(char c)\n'
)

PUTC_OLD = (
    '\tlocked = loader_log_lock_take();\n'
    '\tloader_log_put_locked(c);\n'
    '\tif (locked) {\n'
)
PUTC_NEW = (
    '\tlocked = loader_log_lock_take();\n'
    '\tloader_log_put_locked(c);\n'
    '\tif (c == \'\\n\') {\n'
    '\t\tloader_log_sync();\n'
    '\t}\n'
    '\tif (locked) {\n'
)

LINE_OLD = (
    '\tfor (; *line != 0; line++) {\n'
    '\t\tif (*line != \'\\r\') {\n'
    '\t\t\tloader_log_put_locked(*line);\n'
    '\t\t}\n'
    '\t}\n'
    '\tif (locked) {\n'
)
LINE_NEW = (
    '\tfor (; *line != 0; line++) {\n'
    '\t\tif (*line != \'\\r\') {\n'
    '\t\t\tloader_log_put_locked(*line);\n'
    '\t\t}\n'
    '\t}\n'
    '\tloader_log_sync();\n'
    '\tif (locked) {\n'
)

PUT_LOCKED_OLD = (
    'static void\n'
    'loader_log_put_locked(char c)\n'
    '{\n'
    '\tif (!loader_log_linear && !loader_keep_replaying) {\n'
    '\t\tloader_keep_char(c);\n'
    '\t}\n'
    '\tif (loader_log_linear || loader_log_len < LOADER_LOG_HEAD) {\n'
    '\t\tif (loader_log_len < LOADER_LOG_SIZE) {\n'
    '\t\t\tloader_log[loader_log_len++] = c;\n'
    '\t\t}\n'
    '\t} else {\n'
    '\t\tloader_log[LOADER_LOG_HEAD + loader_log_ring_at] = c;\n'
    '\t\tif (++loader_log_ring_at == LOADER_LOG_RING) {\n'
    '\t\t\tloader_log_ring_at = 0;\n'
    '\t\t\tloader_log_wrapped = true;\n'
    '\t\t}\n'
    '\t\tif (!loader_log_wrapped) {\n'
    '\t\t\tloader_log_len = LOADER_LOG_HEAD + loader_log_ring_at;\n'
    '\t\t}\n'
    '\t}\n'
    '}\n'
)
PUT_LOCKED_NEW = (
    'static void\n'
    'loader_log_put_locked(char c)\n'
    '{\n'
    '\tuintptr_t at = 0;\n'
    '\n'
    '\tif (!loader_log_linear && !loader_keep_replaying) {\n'
    '\t\tloader_keep_char(c);\n'
    '\t}\n'
    '\tif (loader_log_linear || loader_log_len < LOADER_LOG_HEAD) {\n'
    '\t\tif (loader_log_len < LOADER_LOG_SIZE) {\n'
    '\t\t\tat = (uintptr_t)&loader_log[loader_log_len];\n'
    '\t\t\tloader_log[loader_log_len++] = c;\n'
    '\t\t}\n'
    '\t} else {\n'
    '\t\tat = (uintptr_t)&loader_log[LOADER_LOG_HEAD + loader_log_ring_at];\n'
    '\t\tloader_log[LOADER_LOG_HEAD + loader_log_ring_at] = c;\n'
    '\t\tif (++loader_log_ring_at == LOADER_LOG_RING) {\n'
    '\t\t\tloader_log_ring_at = 0;\n'
    '\t\t\tloader_log_wrapped = true;\n'
    '\t\t}\n'
    '\t\tif (!loader_log_wrapped) {\n'
    '\t\t\tloader_log_len = LOADER_LOG_HEAD + loader_log_ring_at;\n'
    '\t\t}\n'
    '\t}\n'
    '\tif (at != 0) {\n'
    '\t\t/* (the loader reads the log from RAM with its caches off) */\n'
    '\t\t__asm__ volatile ("dc cvac, %0" : : "r" (at) : "memory");\n'
    '\t}\n'
    '}\n'
)

MEM_REPORT_OLD = (
    '\thakios_memory_line(line, sizeof(line));\n'
    '\tprintf("%s", line);\n'
    '\tmemory_volatile_surfaces("");\n'
)
MEM_REPORT_NEW = (
    '\thakios_memory_line(line, sizeof(line));\n'
    '\tloader_log_line(line);          /* (the kernel printf alone does not reach the loader log) */\n'
    '\tprintf("%s", line);\n'
    '\tmemory_volatile_surfaces("");\n'
)

MEM_SHORT_OLD = (
    '\thakios_memory_line(line, sizeof(line));\n'
    '\tprintf("memory short: %s", line);\n'
    '\tmemory_volatile_surfaces(" (memory short)");\n'
)
MEM_SHORT_NEW = (
    '\thakios_memory_line(line, sizeof(line));\n'
    '\tloader_log_line("memory short: ");\n'
    '\tloader_log_line(line);\n'
    '\tprintf("memory short: %s", line);\n'
    '\tmemory_volatile_surfaces(" (memory short)");\n'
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

text, changed = replace_once(text, LOG_SYNC_OLD, LOG_SYNC_NEW, 'loader_log_putc', 'loader_log_sync(void)')
if changed:
    print(f'{path}: loader log lines written back to RAM for the loader')

text, changed = replace_once(text, PUTC_OLD, PUTC_NEW, 'loader_log_putc body', "if (c == '\\n') {\n\t\tloader_log_sync();")
if changed:
    print(f'{path}: loader_log_putc writes the log length back at each line')

text, changed = replace_once(text, LINE_OLD, LINE_NEW, 'loader_log_line body',
                             'loader_log_put_locked(*line);\n\t\t}\n\t}\n\tloader_log_sync();')
if changed:
    print(f'{path}: loader_log_line writes the log length back')

text, changed = replace_once(text, PUT_LOCKED_OLD, PUT_LOCKED_NEW, 'loader_log_put_locked',
                             '(the loader reads the log from RAM with its caches off)')
if changed:
    print(f'{path}: each character of the log written back to RAM')

text, changed = replace_once(text, MEM_REPORT_OLD, MEM_REPORT_NEW, 'memory_report',
                             'the kernel printf alone does not reach the loader log')
if changed:
    print(f'{path}: memory report written to the loader log')

text, changed = replace_once(text, MEM_SHORT_OLD, MEM_SHORT_NEW, 'memory_short',
                             'loader_log_line("memory short: ");')
if changed:
    print(f'{path}: memory-short report written to the loader log')

open(path, 'w', encoding='utf-8', newline='').write(text)
