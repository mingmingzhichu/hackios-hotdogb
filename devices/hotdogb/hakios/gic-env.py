#!/usr/bin/env python3
"""Ask the GIC, once, what it will let a non-secure kernel do -- and put every answer where a
hung boot can still be read from.

The probe has run out of questions the kernel can answer by reading: every line of a boot has
PPI 27 pending in this processor's own frame (GICR_ISPENDR0 0x10080000), enabled (ISENABLER0
bit 27), level (ICFGR1 0), priority 0xa0 against PMR 0xf0, running priority 0xff,
ICC_IGRPEN1 1 -- and ISR_EL1 0, ICC_HPPIR1 1023, no interrupt taken except one. An SGI pended
by software, with DAIF's IRQ clear, is not delivered either. A pending Group 1 interrupt that
passes the mask and the running priority is signalled by the architecture, so the group is not
Group 1 non-secure; and a non-secure write to GICR_IGROUPR0 is RAZ/WI while GICD_CTLR.DS is 0
-- there is a secure state, and the PPIs belong to it.

So this adds, at the end of gic_v3_irq_init(), a block that writes each answer to BOTH the
boot's log and hakios_gic_probe[80]. The log alone does not survive a hang: the last build
read CNTPCT_EL0 (an undefined instruction from EL1 when CNTHCTL_EL2.EL1PCTEN is clear) and the
run stopped with the log still at "board: hotdogb", 64 bytes short of anything the block had
printed. The array is what "oem peek" reads out of RAM afterwards, so it survives.

  [68] GICD_CTLR as read          [69] GICD_TYPER
  [70] GICR_TYPER                 [71] GICR_WAKER
  [72] GICR_IGROUPR0 before | after << 32     (a write that does not stick is the secure
  [73] GICR_IGRPMODR0 before | after << 32     state's register, not this kernel's)
  [74] ICC_CTLR_EL1 | ICC_SRE_EL1 << 32
  [75] ICC_PMR_EL1 | ICC_IGRPEN1_EL1 << 32
  [76] GICD_CTLR after setting DS (bit 6)      (unchanged DS says a secure state holds it)
  [77] how many reads the RWP wait took (200000 = it never settled)
  [78] CNTPCT_EL0                 [79] CNTP_CTL_EL0

Each step is bounded, and each writes its number before the next one starts, so a boot that
stops anywhere in here still says how far it got: [76] set with [78] zero is the timer read
being an undefined instruction, and [77] 200000 with [76] zero is a distributor that never
finished the write.

If DS can be set, the IGROUPR0 write after it puts every PPI and SGI in Group 1 for this
non-secure kernel, which is the fix and not only the measurement.

No escape sequence appears in the block at all: a literal newline got into a string literal
that way once already, so each kprintf ends with two spaces.

usage: gic-env.py <tree with arch/arm64/kernel/gic_v3_irq.c>
"""
import os
import sys

ANCHOR = '\t    (void *)gicd_base, cpu, (void *)gicr, GIC_INTID_VTIMER);'

BLOCK = '''
	/*
	 * hakios: what this GIC is, and what it will let a non-secure kernel do with it. Every
	 * number goes in the log and in hakios_gic_probe (see the probe in loader_return.c),
	 * because the log does not survive a stop inside this block and the array does.
	 */
	{
		extern uint64_t hakios_gic_probe[];
		uint32_t ctlr = gic_read32(gicd_base + GICD_CTLR);
		uint64_t typer = (uint64_t)gic_read32(gicr + GICR_TYPER) |
		    ((uint64_t)gic_read32(gicr + GICR_TYPER + 4) << 32);
		uint32_t grp_before, grp_after, mod_before, mod_after;
		uint64_t sre, icc, pmr, igrp, vct, pct, pctl;
		uint32_t after_ds;
		int spin;

		hakios_gic_probe[68] = ctlr;
		hakios_gic_probe[69] = gic_read32(gicd_base + 0x0004);      /* GICD_TYPER */
		hakios_gic_probe[70] = typer;
		hakios_gic_probe[71] = gic_read32(gicr + GICR_WAKER);
		kprintf("hakios gic-env: GICD_CTLR %x TYPER %x GICR_TYPER %llx WAKER %x  ",
		    ctlr, (uint32_t)hakios_gic_probe[69], typer, (uint32_t)hakios_gic_probe[71]);

		sre = __builtin_arm_rsr64("ICC_SRE_EL1");
		icc = __builtin_arm_rsr64("ICC_CTLR_EL1");
		pmr = __builtin_arm_rsr64("ICC_PMR_EL1");
		igrp = __builtin_arm_rsr64("ICC_IGRPEN1_EL1");
		vct = __builtin_arm_rsr64("CNTVCT_EL0");
		hakios_gic_probe[74] = icc | (sre << 32);
		hakios_gic_probe[75] = pmr | (igrp << 32);
		kprintf("hakios gic-env: ICC SRE %llx CTLR %llx PMR %llx IGRPEN1 %llx CNTVCT %llx  ",
		    sre, icc, pmr, igrp, vct);

		grp_before = gic_read32(gicr + GICR_IGROUPR0);
		gic_write32(gicr + GICR_IGROUPR0, 0xffffffffu);
		grp_after = gic_read32(gicr + GICR_IGROUPR0);
		mod_before = gic_read32(gicr + GICR_IGRPMODR0);
		gic_write32(gicr + GICR_IGRPMODR0, 0);
		mod_after = gic_read32(gicr + GICR_IGRPMODR0);
		hakios_gic_probe[72] = (uint64_t)grp_before | ((uint64_t)grp_after << 32);
		hakios_gic_probe[73] = (uint64_t)mod_before | ((uint64_t)mod_after << 32);
		kprintf("hakios gic-env: IGROUPR0 %x->%x IGRPMODR0 %x->%x (a non-secure write to "
		    "either is RAZ/WI while DS is 0)  ",
		    grp_before, grp_after, mod_before, mod_after);

		/* DS is bit 6: with a secure state it takes a non-secure write and reads back 0 */
		gic_write32(gicd_base + GICD_CTLR, gic_read32(gicd_base + GICD_CTLR) | (1u << 6));
		for (spin = 0; spin < 200000; spin++) {
			if ((gic_read32(gicd_base + GICD_CTLR) & GICD_CTLR_RWP) == 0) {
				break;
			}
		}
		after_ds = gic_read32(gicd_base + GICD_CTLR);
		hakios_gic_probe[76] = after_ds;
		hakios_gic_probe[77] = (uint64_t)spin;
		kprintf("hakios gic-env: after DS: GICD_CTLR %x RWP %d reads  ", after_ds, spin);

		pct = __builtin_arm_rsr64("CNTPCT_EL0");
		hakios_gic_probe[78] = pct;
		pctl = __builtin_arm_rsr64("CNTP_CTL_EL0");
		hakios_gic_probe[79] = pctl;
		kprintf("hakios gic-env: CNTPCT %llx CNTP_CTL %llx (virtual offset %llx)  ",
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
