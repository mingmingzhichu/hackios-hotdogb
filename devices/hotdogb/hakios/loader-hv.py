#!/usr/bin/env python3
"""Say which exception level the loader runs at, and leave EL2 with no interrupts routed to it.

What the kernel's own probe cannot answer: the one boot that got a timer interrupt was early,
with IRQ clear; every later one, with the frame holding PPI 27 pending and enabled and the mask
and priority passing it, reads ISR_EL1 0 and ICC_HPPIR1 1023 -- not the physical interface's
answer, but the virtual one's. An EL1 that has HCR_EL2's IMO/FMO/AMO set sees no physical
interrupt at all: they are all taken at EL2, its ICC_* accesses read the virtual interface
(ICV_*), and GICD/GICR writes still go to the hardware -- a frame that shows the interrupt
pending for ever and a core that is never told. That, or a hypervisor owning EL2, fits every
reading so far.

So this prints CurrentEL before the hand-off and, if EL2 is this loader's own, what HCR_EL2 and
ICH_HCR_EL2 were and clears the routing (bits 5:3, AMO/IMO/FMO) and the virtual interface's
enable before the kernel runs. A loader at EL1 prints 1 and does nothing else: then EL2 belongs
to someone else, and no change here can help.

usage: loader-hv.py <tree with arch/arm64/boot/src/run.c>
"""
import os
import sys

ANCHOR = '''\tconsole_hold = 0;
\tprint("jumping to %x\\n", entry_va + slide);
'''

NEW = '''\tconsole_hold = 0;
\t/*
\t * hakios: which exception level this is, and whether the physical interrupts are routed away
\t * from the kernel's own. HCR_EL2's AMO, IMO and FMO (bits 5:3) send them to EL2; a non-secure
\t * EL1 that has them set never receives one, and its ICC_* accesses read the virtual interface
\t * (which nothing fills) while the physical frame still latches what the devices raise. This
\t * kernel's probe reads exactly that: PPI 27 pending and enabled in the frame, ISR_EL1 0,
\t * ICC_HPPIR1 1023, for every line of a boot. Cleared here, if EL2 is this loader's own.
\t */
\t{
\t\tuint64_t el = READ_SYSREG(CurrentEL) >> 2;

\t\tprint("hv: CurrentEL %d\\n", el);
\t\tif (el == 2) {
\t\t\tuint64_t hcr = READ_SYSREG(HCR_EL2);
\t\t\tuint64_t ich = READ_SYSREG(ICH_HCR_EL2);

\t\t\tprint("hv: HCR_EL2 %x ICH_HCR_EL2 %x\\n", hcr, ich);
\t\t\thcr &= ~(uint64_t)0x38;                 /* AMO, IMO, FMO */
\t\t\t__asm__ volatile ("msr hcr_el2, %0" :: "r" (hcr) : "memory");
\t\t\t__asm__ volatile ("msr ich_hcr_el2, %0" :: "r" ((uint64_t)0) : "memory");
\t\t\t__asm__ volatile ("isb");
\t\t\tprint("hv: HCR_EL2 now %x\\n", READ_SYSREG(HCR_EL2));
\t\t}
\t}
\tprint("jumping to %x\\n", entry_va + slide);
'''


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    path = os.path.join(sys.argv[1], 'arch/arm64/boot/src/run.c')
    text = open(path, encoding='utf-8', newline='').read()
    if 'hv: CurrentEL' in text:
        print(f'{path}: already says it')
        return
    if text.count(ANCHOR) != 1:
        sys.exit(f'{path}: the hand-off print is not there once ({text.count(ANCHOR)})')
    open(path, 'w', encoding='utf-8', newline='').write(text.replace(ANCHOR, NEW))
    print(f'{path}: the hand-off now says which exception level it is')


main()
