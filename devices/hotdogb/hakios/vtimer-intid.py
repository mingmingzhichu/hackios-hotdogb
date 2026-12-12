#!/usr/bin/env python3
"""Take the virtual timer's interrupt on both numbers this hardware may raise it on.

This port's GIC driver enables PPI 27, the architected INTID for the EL1 virtual timer. The
phones' own device trees do not use that numbering: ios-guacamole (OnePlus 7 Pro, the same
SM8150) and ios-sweet (SM7150) both define

    #define VTIMER_INTID 19   /* GIC_PPI 3 numbering, as on SM7150 */
    #define PTIMER_INTID 18

i.e. the timer is the third PPI, INTID 16 + 3 = 19, and their XNU patch 0017 reads it out of
the device tree's "virtual-timer-intid" and isenables exactly that bit. A kernel that arms
CNTV and enables bit 27 in its redistributor waits for an interrupt on a line this hardware
may never raise: the timer comes due (CNTV_CTL's ISTATUS), nothing is pending on 27 except
what this port's own probe pends there, and the CPU interface is right to report nothing.

So this enables and handles both: 19 and 27. No build has to guess which numbering this
unit's bootloader passes; whichever line the timer raises is one this kernel owns, at the
same priority, in the same group.

usage: vtimer-intid.py <tree with arch/arm64/kernel/gic_v3_irq.c>
"""
import os
import sys

NL = chr(10)
TIMER = 'GICR_IPRIORITYR(GIC_INTID_VTIMER))'
TIMER_ALT = 'GICR_IPRIORITYR(GIC_INTID_VTIMER_ALT))'

DEF_MARK = '#define GIC_INTID_VTIMER '
ALT_DEFS = (
    "#define GIC_INTID_VTIMER_ALT    19          /* the number these phones' trees use: PPI 3 */" + NL +
    '#define GIC_INTID_VTIMER_MASK   ((1u << GIC_INTID_VTIMER) | (1u << GIC_INTID_VTIMER_ALT))' + NL
)

SUBS = [
    ('uint32_t mine = 1u << GIC_INTID_VTIMER;',
     'uint32_t mine = GIC_INTID_VTIMER_MASK;'),
    ('if (intid == GIC_INTID_VTIMER) {',
     'if (intid == GIC_INTID_VTIMER || intid == GIC_INTID_VTIMER_ALT) {'),
]


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    path = os.path.join(sys.argv[1], 'arch/arm64/kernel/gic_v3_irq.c')
    text = open(path, encoding='utf-8', newline='').read()
    if 'GIC_INTID_VTIMER_ALT' in text:
        print(f'{path}: already takes both numbers')
        return

    if text.count(DEF_MARK) != 1:
        sys.exit(f'{path}: the timer INTID define is not there once ({text.count(DEF_MARK)})')
    at = text.index(DEF_MARK)
    line_end = text.index(NL, at) + 1
    text = text[:line_end] + ALT_DEFS + text[line_end:]

    for old, new in SUBS:
        if text.count(old) != 1:
            sys.exit(f'{path}: {old!r} appears {text.count(old)} times, expected 1')
        text = text.replace(old, new)

    # Every write of the timer's priority gets the second number beside it: the sleep path
    # lowers it and the init path sets it back, and missing one would leave a line this kernel
    # owns and never listens to. The copy wants no particular indent, so it is given four
    # spaces and no tab escapes (a backslash in this file is a backslash in the patch).
    wrote = 0
    for prio in ('GIC_PRIORITY_DEFAULT', 'GIC_PRIORITY_SLEEP_TIMER'):
        old = f'(gicr + {TIMER} = {prio};'
        if old not in text:
            continue
        new = old + NL + '    *(volatile uint8_t *)' + '(gicr + ' + TIMER_ALT + f' = {prio};'
        wrote += text.count(old)
        text = text.replace(old, new)
    if wrote < 2:
        sys.exit(f'{path}: only {wrote} priority writes of the timer found, expected 2 or more')

    open(path, 'w', encoding='utf-8', newline='').write(text)
    print(f'{path}: the virtual timer is taken on PPI 27 and on PPI 3 (INTID 19)')


main()
