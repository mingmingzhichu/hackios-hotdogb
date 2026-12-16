#!/usr/bin/env python3
"""Say which exception level the loader runs at, and leave EL2 with no interrupts routed to it.

What the kernel's own probe cannot answer: every line of a boot reads GICR_ISPENDR0 with PPI 27
pending in this processor's own frame, enabled, level, priority 0xa0 against a PMR of 0xf0, a
running priority of 0xff -- and ISR_EL1 0 with ICC_HPPIR1 1023. An SGI pended by software, in a
late line with DAIF's IRQ clear, waited its full polls and was never taken either. That is not the
physical CPU interface's answer but the virtual one's: an EL1 that has HCR_EL2's AMO/IMO/FMO set
receives no physical interrupt at all (they are all taken at EL2) and its ICC_* accesses read the
virtual interface (ICV_*), while GICD/GICR writes still reach the hardware -- a frame that shows an
interrupt pending for ever and a core that is never told.

So this prints CurrentEL before the hand-off and, when EL2 is this loader's own, what HCR_EL2 and
ICH_HCR_EL2 were, clears the routing (bits 5:3, AMO/IMO/FMO) and ICH_HCR_EL2.En, and prints
HCR_EL2 again. A loader at EL1 prints 1 and changes nothing: then EL2 belongs to someone else.

The loader's print() knows only %s, %x, %d (64-bit), %u (unsigned int) and %%: a %llx/%lld
consumes no argument, so the %s after it took the counter difference (0xffffffffffffffe8) for a
string address and the loader died with a UEFI data abort, resetting the phone into Android.

usage: loader-hv.py <tree with arch/arm64/boot/src/run.c>
"""
import os
import sys

BLOCK = '''\
/*
 * hakios: which exception level this is, and whether the physical interrupts are routed away
 * from the kernel's own. HCR_EL2's AMO, IMO and FMO (bits 5:3) send them to EL2; a non-secure
 * EL1 that has them set never receives one, and its ICC_* accesses read the virtual interface
 * (which nothing fills) while the physical frame still latches what the devices raise. This
 * kernel's probe reads exactly that: PPI 27 pending and enabled in the frame, ISR_EL1 0,
 * ICC_HPPIR1 1023, on every line of a boot. Cleared here, if EL2 is this loader's own.
 */
{
	uint64_t el = READ_SYSREG(CurrentEL) >> 2;
	uint64_t pct, vct, ctl;

	print("hv: CurrentEL %d\\n", el);
	print("hv: PFR0 %x (EL2/EL1/EL0 implemented, GIC field)\\n", READ_SYSREG(ID_AA64PFR0_EL1));
	print("hv: CNTVCT %x CNTV_CTL %x\\n", READ_SYSREG(CNTVCT_EL0), READ_SYSREG(CNTV_CTL_EL0));
	/*
	 * The physical timer's own counters and control, from EL1. A hypervisor that hands the
	 * guest only the virtual timer leaves CNTHCTL_EL2.EL1PCTEN clear, and the read below is
	 * then an undefined instruction: if this is the last line of the boot's log, the EL1
	 * physical timer is not this kernel's to use and the timer cannot be moved off the
	 * virtual one -- which is the one a hypervisor has to inject, and does not.
	 */
	pct = READ_SYSREG(CNTPCT_EL0);
	print("hv: CNTPCT %x\\n", pct);
	ctl = READ_SYSREG(CNTP_CTL_EL0);
	print("hv: CNTP_CTL %x (ISTATUS %d, IMASK %d, ENABLE %d)\\n",
	    ctl, (int)((ctl >> 2) & 1), (int)((ctl >> 1) & 1), (int)(ctl & 1));
	vct = READ_SYSREG(CNTVCT_EL0);
	/*
	 * CNTVOFF_EL2 is a hypervisor's alone: the virtual counter it lets EL1 read is the
	 * physical one minus that offset. Equal counters say the virtual timer is the physical
	 * one's shadow, no hypervisor between; a difference says one is there and has moved it,
	 * and the virtual timer's interrupt is then its to deliver -- PPI 27, pending for ever in
	 * the frame, never signalled, is exactly a delivery it never makes.
	 */
	print("hv: CNTVOFF delta %x counts (%s)\\n", pct - vct,
	    pct == vct ? "none: no hypervisor offsets the virtual counter" :
	    "a hypervisor offsets the virtual counter");
	if (el == 2) {
		uint64_t hcr = READ_SYSREG(HCR_EL2);
		uint64_t ich = READ_SYSREG(ICH_HCR_EL2);

		print("hv: HCR_EL2 %x ICH_HCR_EL2 %x\\n", hcr, ich);
		hcr &= ~(uint64_t)0x38;                 /* AMO, IMO, FMO */
		__asm__ volatile ("msr hcr_el2, %0" :: "r" (hcr) : "memory");
		__asm__ volatile ("msr ich_hcr_el2, %0" :: "r" ((uint64_t)0) : "memory");
		__asm__ volatile ("isb");
		print("hv: HCR_EL2 now %x\\n", READ_SYSREG(HCR_EL2));
	}
}
'''


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    path = os.path.join(sys.argv[1], 'arch/arm64/boot/src/run.c')
    text = open(path, encoding='utf-8', newline='').read()
    if 'hv: CurrentEL' in text:
        print(f'{path}: already says it')
        return
    # The line that says it is about to jump: found by that, whatever its whitespace or the width
    # of the print (the tree this runs on is not the one this script was written on).
    marker = 'print("jumping to'
    if text.count(marker) != 1:
        sys.exit(f'{path}: the hand-off print is not there once ({text.count(marker)})')
    at = text.find(marker)
    line_start = text.rfind('\n', 0, at) + 1
    line = text[line_start:at]
    indent = line[:len(line) - len(line.lstrip('\t'))]
    block = ''.join((indent + ln if ln.strip() else ln) + '\n'
                    for ln in BLOCK.rstrip('\n').split('\n'))
    open(path, 'w', encoding='utf-8', newline='').write(text[:line_start] + block + text[line_start:])
    print(f'{path}: the hand-off now says which exception level it is')


main()
