#!/usr/bin/env python3
"""Ask the GIC, once, what it will let a non-secure kernel do -- and light the four things
that decide whether an interrupt can ever be delivered to this one.

The probe has run out of questions the kernel can answer by reading: every line of a boot
has PPI 27 pending in this processor's own frame (GICR_ISPENDR0 0x10080000), enabled
(ISENABLER0 bit 27), level (ICFGR1 0), priority 0xa0 against PMR 0xf0, running priority
0xff, ICC_IGRPEN1 1 -- and ISR_EL1 0, ICC_HPPIR1 1023, no interrupt taken except one. An
SGI pended by software, with DAIF's IRQ clear, is not delivered either. A pending Group 1
interrupt that passes the mask and the running priority is signalled by the architecture,
so the group is not Group 1 non-secure; and a non-secure write to GICR_IGROUPR0 is RAZ/WI
while GICD_CTLR.DS is 0 -- there is a secure state, and the PPIs belong to it.

So this adds, at the end of gic_v3_irq_init(), one kprintf that is safe there (it is not
inside a log line) and that answers in a single line of the boot's log:

  * whether GICD_CTLR.DS can be set from here, and what it reads back as;
  * what GICR_IGROUPR0 and GICR_IGRPMODR0 read before and after this kernel writes them
    (a write that does not stick is a non-secure kernel looking at the secure state's);
  * the CPU interface's own idea of itself (ICC_SRE/CTLR/PMR/IGRPEN1) for the same moment;
  * GICR_TYPER and GICR_WAKER, so the frame is identified with this processor, not assumed;
  * CNTVCT, CNTPCT and CNTP_CTL last, because reading the physical timer from EL1 is an
    undefined instruction where CNTHCTL_EL2.EL1PCTEN is clear: if the log ends there, the
    EL1 physical timer is not this kernel's, and the timer has to stay on the virtual one,
    whose interrupt a hypervisor has to inject -- which is what the one interrupt this boot
    ever took looks like.

If DS can be set, the same build has already switched the GIC to a single security state,
and the IGROUPR0 write after it puts every PPI and SGI in Group 1: the fix, not just the
measurement. No escape sequence appears in the block at all -- each kprintf ends with two
spaces instead of a newline -- because a backslash in a patch script is a backslash too
many (a literal newline got into a string literal that way once already).

usage: gic-env.py <tree with arch/arm64/kernel/gic_v3_irq.c>
"""
import os
import sys

ANCHOR = '\t    (void *)gicd_base, cpu, (void *)gicr, GIC_INTID_VTIMER);'

BLOCK = '''
	/*
	 * hakios: what this GIC is, and what it will let a non-secure kernel do with it. Read
	 * once here, where kprintf is safe and the controller is this kernel's; the probe in
	 * loader_return.c has the per-line picture, this has the one answer it cannot give:
	 * whether GICD_CTLR.DS can be set (a single security state, in which the PPIs are this
	 * kernel's to group), and whether a write to GICR_IGROUPR0 sticks at all.
	 */
	{
		uint32_t ctlr_before = gic_read32(gicd_base + GICD_CTLR);
		uint32_t ctlr_after, grp_before, grp_after, mod_before, mod_after;
		uint64_t typer, sre, icc, pmr, igrp, vct, pct, pctl;

		/* DS is bit 6: with a secure state it ignores a non-secure write and reads back 0 */
		gic_write32(gicd_base + GICD_CTLR, ctlr_before | (1u << 6));
		while (gic_read32(gicd_base + GICD_CTLR) & GICD_CTLR_RWP) {
			/* (the write settles) */
		}
		ctlr_after = gic_read32(gicd_base + GICD_CTLR);
		typer = (uint64_t)gic_read32(gicr + GICR_TYPER) |
		    ((uint64_t)gic_read32(gicr + GICR_TYPER + 4) << 32);

		grp_before = gic_read32(gicr + GICR_IGROUPR0);
		gic_write32(gicr + GICR_IGROUPR0, 0xffffffffu);
		grp_after = gic_read32(gicr + GICR_IGROUPR0);
		mod_before = gic_read32(gicr + GICR_IGRPMODR0);
		gic_write32(gicr + GICR_IGRPMODR0, 0);
		mod_after = gic_read32(gicr + GICR_IGRPMODR0);

		sre = __builtin_arm_rsr64("ICC_SRE_EL1");
		icc = __builtin_arm_rsr64("ICC_CTLR_EL1");
		pmr = __builtin_arm_rsr64("ICC_PMR_EL1");
		igrp = __builtin_arm_rsr64("ICC_IGRPEN1_EL1");
		vct = __builtin_arm_rsr64("CNTVCT_EL0");
		kprintf("hakios gic-env: GICD_CTLR %x->%x (DS %d->%d) GICR_TYPER %llx WAKER %x "
		    "IGROUPR0 %x->%x IGRPMODR0 %x->%x ICC SRE %llx CTLR %llx PMR %llx IGRPEN1 %llx "
		    "CNTVCT %llx  ",
		    ctlr_before, ctlr_after, (int)((ctlr_before >> 6) & 1), (int)((ctlr_after >> 6) & 1),
		    typer, gic_read32(gicr + GICR_WAKER), grp_before, grp_after, mod_before, mod_after,
		    sre, icc, pmr, igrp, vct);
		/* last, because this is where a kernel without CNTHCTL_EL2's EL1PCTEN stops */
		pct = __builtin_arm_rsr64("CNTPCT_EL0");
		pctl = __builtin_arm_rsr64("CNTP_CTL_EL0");
		kprintf("hakios gic-env: CNTPCT %llx CNTP_CTL %llx (virtual counter offset %llx)  ",
		    pct, pctl, pct - vct);
	}
'''


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    path = os.path.join(sys.argv[1], 'arch/arm64/kernel/gic_v3_irq.c')
    text = open(path, encoding='utf-8', newline='').read()
    if 'hakios gic-env' in text:
        print(f'{path}: already there')
        return
    if text.count(ANCHOR) != 1:
        sys.exit(f'{path}: the init print is not there once ({text.count(ANCHOR)})')
    at = text.find(ANCHOR) + len(ANCHOR)
    line_end = text.find('\n', at)
    open(path, 'w', encoding='utf-8', newline='').write(text[:line_end + 1] + BLOCK + text[line_end + 1:])
    print(f'{path}: gic init now says what this GIC lets a non-secure kernel do')


main()
