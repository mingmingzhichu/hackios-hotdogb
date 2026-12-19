#!/usr/bin/env python3
"""The loader watching the kernel's heartbeat must read it from memory, not from its own cache.

The loader keeps one core on the kernel and watches loader_live.heartbeat.  The kernel raises it
every 10 s and cleans the line to RAM; the loader's core reads the same address through its own
cache.  The pointer it has is `const struct kernel_live *`, so the compiler is free to keep the
value in a register (and the core's cache would keep it anyway): the loop must invalidate the
line and read it through a volatile pointer.  Without that it keeps seeing the value it first
read and, 50 s later, takes a live kernel for a hung one: it dumps the log and stops watching,
so the log ends about a minute into the run ("THE KERNEL HUNG on core 400: no sign of life for
50 seconds").

The loop already invalidates the other values written from another core (other_cpu_done,
loader_ctx); the heartbeat was missing.  flush_dcache() is clean-and-invalidate (dc civac), the
same call note_kernel_progress() already makes for the kernel's crumb (which it reads volatile).

usage: loader-heartbeat.py <kernel repository root>
"""
import os
import sys

OLD = (
    '\t\tif (arrived && live != NULL) {\n'
    '\t\t\tif (live->heartbeat != last_beat) {\n'
    '\t\t\t\tlast_beat = live->heartbeat;\n'
    '\t\t\t\tlast_beat_at = READ_SYSREG(CNTVCT_EL0);\n'
)
NEW = (
    '\t\tif (arrived && live != NULL) {\n'
    '\t\t\t/*\n'
    '\t\t\t * The kernel writes its heartbeat from another core (and cleans the line to RAM):\n'
    '\t\t\t * drop this core\'s copy and read it volatile, or it reads the value it first saw for\n'
    '\t\t\t * ever and hangs a live kernel after 50 seconds.\n'
    '\t\t\t */\n'
    '\t\t\tflush_dcache((uint64_t)(uintptr_t)&live->heartbeat, (uint64_t)(uintptr_t)&live->heartbeat + 8);\n'
    '\t\t\tif (*(volatile uint64_t *)&live->heartbeat != last_beat) {\n'
    '\t\t\t\tlast_beat = *(volatile uint64_t *)&live->heartbeat;\n'
    '\t\t\t\tlast_beat_at = READ_SYSREG(CNTVCT_EL0);\n'
)


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    path = os.path.join(sys.argv[1], 'arch', 'arm64', 'boot', 'src', 'othercore_start.c')
    text = open(path, encoding='utf-8', newline='').read()
    if '*(volatile uint64_t *)&live->heartbeat' in text:
        print(f'{path}: heartbeat already read from memory')
        return
    n = text.count(OLD)
    if n != 1:
        sys.exit(f'{path}: expected the heartbeat test once, found {n} -- othercore_start.c changed upstream')
    open(path, 'w', encoding='utf-8', newline='').write(text.replace(OLD, NEW))
    print(f'{path}: heartbeat dropped from the watcher cache and read volatile before every look')


main()
