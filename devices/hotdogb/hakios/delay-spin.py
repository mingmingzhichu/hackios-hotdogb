#!/usr/bin/env python3
"""Delay in a spin loop on mach_absolute_time() instead of WFE (hotdogb's hypervisor).

usage: delay-spin.py <assembled kernel tree>

osfmk/arm/rtclock.c's machine_delay_until() waits for a deadline in a
    do { __builtin_arm_wfe(); now = mach_absolute_time(); } while (now < deadline);
loop. On this phone the kernel runs as a guest under the vendor's EL2
hypervisor, and a WFE there only comes back when that core happens to take an
event (an IPI or an unmasked interrupt): the thread's short delay turns into
seconds. Every delay_for_interval() short enough for the spin path, or made
with preemption raised or interrupts off, goes through this function -- the
touch driver's 1 ms supply settle and its 8 ms poll both stalled there, and the
Synaptics poll thread never finished a single 60 s summary in nine minutes.

So spin on the counter itself (the loop has no event requirement when
interrupts are off) and leave WFE to the idle code (wfe_mode=0 keeps that off
too). This script is idempotent: a tree that already has the busy loop is left
alone.
"""
import os
import re
import sys


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    path = os.path.join(sys.argv[1], 'osfmk/arm/rtclock.c')
    text = open(path, encoding='utf-8', newline='').read()
    m = re.search(r'machine_delay_until\s*\([^)]*\)\s*\{', text)
    if not m:
        sys.exit(f'{path}: machine_delay_until not found')
    start = m.start()
    end = text.find('\n}', start)
    if end < 0:
        sys.exit(f'{path}: machine_delay_until has no closing brace')
    seg = text[start:end]
    if '__builtin_arm_wfe' not in seg:
        print(f'{path}: machine_delay_until already spins on the counter')
        return
    if 'hakios: no WFE' in seg:
        print(f'{path}: machine_delay_until already marked as spinning')
        return
    seg2 = re.sub(
        r'([ \t]*)__builtin_arm_wfe\(\);[^\n]*(?:\r?\n)',
        r'\1/* hakios: no WFE under the vendor hypervisor: spin on the counter (delay-spin.py) */\n',
        seg, count=1)
    if seg2 == seg:
        sys.exit(f'{path}: could not remove the WFE line from machine_delay_until')
    text = text[:start] + seg2 + text[end:]
    open(path, 'w', encoding='utf-8', newline='').write(text)
    print(f'{path}: machine_delay_until now spins on mach_absolute_time()')


main()
