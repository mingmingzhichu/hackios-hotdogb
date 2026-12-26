#!/usr/bin/env python3
"""Read a boot's interrupts where they are still readable: at its own log lines.

The question this answers: the virtual timer is armed and fires, and no interrupt is ever taken.
At every log line this keeps the core, the timer, the CPU interface and this processor's
redistributor.

The log-line hook is READ-ONLY now. It used to write CNTV_CTL / CNTV_TVAL (make the timer due,
then "nothing due for a while", 0x7fffffff) at every line -- which overwrote the deadline the
kernel had armed and left threads waiting on the next wakeup asleep for good: init's first sleep
could hang, and a boot could freeze some 40 s later, with the GIC snapshot at the last line
looking perfectly healthy (CNTV armed, nothing pending or active). The measurement was the
freeze. The GIC init fixes it brought (stale active/pending cleared, DSB and RWP waits) stay.

Group 0's registers must not be touched: with GICD_CTLR.DS == 0 they belong to the secure state,
and ICC_HPPIR0_EL1 / ICC_IGRPEN0_EL1 read from a non-secure EL1 are undefined instructions --
reading them killed three builds at their first log line.

usage: probe-gic-timer.py <tree with arch/arm64/kernel/gic_v3_irq.c and loader_return.c>
"""
import os
import sys

PROBE = '''/*
 * hakios: what a boot's interrupts and its timer were, for a loader to read after it hangs.
 *
 *  [0] "HAKIOSG1", the word this array is found by in the kernel's image
 *  [1] ICC_SRE_EL1, [2] ICC_CTLR_EL1, [3] ICC_PMR_EL1, [4] ICC_IGRPEN1_EL1   -- the CPU interface
 *  [5] GICR_ISENABLER0 | GICR_IGROUPR0 << 32, [6] MPIDR_EL1, [7] GICR_TYPER  -- this processor's
 *  [8] every interrupt taken by this driver, [9] ... of them, the virtual timer's (PPI 27)
 * [10] the last interrupt identifier taken
 * [11] CNTV_CTL_EL0 when the driver came up
 * [27] GICD_CTLR before the driver enabled group 1, [28] GICD_TYPER, [29] GICD_CTLR after
 * [30] the distributor's kernel address, [31] this processor's redistributor frame's
 *
 * at the last line of the log -- the last moment the core is known to run:
 * [12] DAIF, [13] ISR_EL1, [14] CNTV_CTL_EL0, [15] CNTV_TVAL_EL0, [26] CNTVCT_EL0
 * [16] ICC_RPR_EL1, [17] ICC_HPPIR1_EL1, [18] ICC_PMR_EL1, [19] ICC_CTLR_EL1
 * [20] GICD_CTLR, [21] GICR_WAKER, [22] GICR_ISPENDR0, [23] GICR_ISENABLER0, [24] GICR_ISACTIVER0,
 * [32] GICR_IGROUPR0, [33] GICR_IGRPMODR0, [25] PPI 27's and 28's priorities (a byte each)
 * [34] how many log lines the kernel wrote, [35] the first eight characters of the last one
 *
 * and at every such line (overwriting, so the last line's is what is read), the timer made due at
 * once -- the clock put 2000 counts away, then the core and the frame watched:
 * [36] CNTV_CTL_EL0 (ISTATUS says it came due), [37] ISR_EL1, [38] ICC_HPPIR1_EL1 right then,
 * [39] CNTV_CTL_EL0 reads it took, [40] ISR_EL1 OR-ed over the polls after, [41] ICC_HPPIR1_EL1
 * at its lowest over them, [56] GICR_ISPENDR0 and [57] GICR_ISACTIVER0 right then.
 *
 * [53] how many lines ran the test, [54] how many of them saw the timer come due, [55] how many
 * saw an IRQ pending to the core at all.
 *
 * The pair that settles it: [56] with bit 27 set and [37]/[38] empty is a frame that holds the
 * interrupt and never signals it; [56] without bit 27 -- while [36] says it came due -- is a
 * timer whose PPI never reaches this frame at all. [57] with bit 27 set is one that was taken and
 * never ended, which the controller will not raise again: the boot then gets exactly one timer
 * interrupt and no more, which is what the last build's [8]/[9] = 1, intid 27 showed.
 *
 * Once, at the first such line, two more are raised on purpose -- SGI 0 ([42]/[43]) and PPI 27 by
 * software ([44]/[45], with [46] the frame's own readback), [47] GICR_ISENABLER0 afterwards,
 * [48] ISR_EL1 once cleared, [49]/[50] the interrupts taken over all of it (this driver's, the
 * timer's), [51] GICR_ICFGR1 (PPI 27 level-or-edge), [52] CNTV_CTL_EL0 as it was before.
 */
uint64_t hakios_gic_probe[80] = { 0x48414b494f534731ull };

'''

COUNTER = '''		hakios_gic_probe[8]++;                  /* hakios: every interrupt this driver takes */
		hakios_gic_probe[10] = intid;
		hakios_gic_probe[59] = __builtin_arm_rsr64("CNTVCT_EL0");   /* when, and at which line */
		hakios_gic_probe[60] = hakios_gic_probe[53];

'''

TIMER_OLD = '''			getCpuDatap()->cpu_decrementer = -1; /* Large */
'''

TIMER_NEW = '''			hakios_gic_probe[9]++;          /* hakios: the timer's, and what it was asked for */
			getCpuDatap()->cpu_decrementer = -1; /* Large */
'''

HANDLER = '''static void
gic_irq_handler(__unused void *target, __unused void *refCon, __unused void *nub, __unused int source)
{'''

# before the distributor is enabled: the redistributor as written, the distributor as found
DIST = '''	/* Distributor: affinity routing, Group 1 enabled (normally already so) */
'''

DIST_NEW = '''	{
		/* hakios: what this processor's redistributor was left with, and where things are */
		hakios_gic_probe[5] = (uint64_t)gic_read32(gicr + GICR_ISENABLER0) |
		    ((uint64_t)gic_read32(gicr + GICR_IGROUPR0) << 32);
		hakios_gic_probe[6] = __builtin_arm_rsr64("MPIDR_EL1");
		hakios_gic_probe[7] = *(volatile uint64_t *)(gicr + GICR_TYPER);
		hakios_gic_probe[27] = gic_read32(gicd_base + GICD_CTLR);
		hakios_gic_probe[28] = gic_read32(gicd_base + GICD_TYPER);
		hakios_gic_probe[30] = (uint64_t)gicd_base;
		hakios_gic_probe[31] = (uint64_t)gicr;
	}

''' + DIST

INSTALL = '''	ml_install_interrupt_handler(NULL, 0, NULL, gic_irq_handler, NULL);
'''

INSTALL_NEW = '''	/* hakios: the CPU interface as this driver left it, for "oem peek" after a hang */
	hakios_gic_probe[1] = __builtin_arm_rsr64("ICC_SRE_EL1");
	hakios_gic_probe[2] = __builtin_arm_rsr64("ICC_CTLR_EL1");
	hakios_gic_probe[3] = __builtin_arm_rsr64("ICC_PMR_EL1");
	hakios_gic_probe[4] = __builtin_arm_rsr64("ICC_IGRPEN1_EL1");
	hakios_gic_probe[11] = __builtin_arm_rsr64("CNTV_CTL_EL0");
	hakios_gic_probe[29] = gic_read32(gicd_base + GICD_CTLR);

''' + INSTALL

# the virtual timer's PPI: what this frame may still be holding active from before
VTIMER = '''	/* Virtual timer PPI (and those): Group 1 (IRQ), default priority, enabled */
'''

VTIMER_NEW = '''	/*
	 * hakios: an interrupt this frame still holds active is one the controller will not raise
	 * again until it is ended, and one whose priority still sets the running priority of the
	 * interface -- a core that went down inside the timer's handler, or a boot loader that used
	 * the virtual timer itself. Nothing of this core's is legitimately active at cpu init, so it
	 * is ended here; a pending one goes too (rtclock sets the timer again).
	 */
	gic_write32(gicr + GICR_ICACTIVER0, mine);
	gic_write32(gicr + GICR_ICPENDR0, mine);
	{
		int spin = 10000;

		__builtin_arm_dsb(0xf);   /* DSB SY */
		while ((gic_read32(gicr + 0x0000) & GICD_CTLR_RWP) != 0 && --spin != 0) {
			/* wait for the frame */
		}
	}

''' + VTIMER

# The group is a 2-bit field (IGRPMODR0, IGROUPR0): 0/1 is Non-secure Group 1, and that is what
# the driver asks for.  With GICD_CTLR.DS == 0 both registers are RAZ/WI to Non-secure accesses,
# so a non-secure kernel cannot set or even read the group of a PPI at all -- the 0 the probe
# reads back says only that, not which group the interrupt is in.
GRPMOD_OLD = '''	/* Virtual timer PPI (and those): Group 1 (IRQ), default priority, enabled */
	gic_write32(gicr + GICR_IGROUPR0, gic_read32(gicr + GICR_IGROUPR0) | mine);
	gic_write32(gicr + GICR_IGRPMODR0, gic_read32(gicr + GICR_IGRPMODR0) & ~mine);
'''

GRPMOD_NEW = '''	/* Virtual timer PPI (and those): Group 1 (IRQ), default priority, enabled */
	gic_write32(gicr + GICR_IGROUPR0, gic_read32(gicr + GICR_IGROUPR0) | mine);
	gic_write32(gicr + GICR_IGRPMODR0, gic_read32(gicr + GICR_IGRPMODR0) & ~mine);
	__builtin_arm_dsb(0xf);   /* hakios: the group takes effect before the enable below */
'''

# A redistributor finishes a change of group or priority asynchronously: GICR_CTLR.RWP says so,
# and until it clears the enable that follows may be judged against the old priority.
ENABLE_OLD = '''	*(volatile uint8_t *)(gicr + GICR_IPRIORITYR(GIC_INTID_VTIMER)) = GIC_PRIORITY_DEFAULT;
	gic_write32(gicr + GICR_ISENABLER0, mine);
'''

ENABLE_NEW = '''	*(volatile uint8_t *)(gicr + GICR_IPRIORITYR(GIC_INTID_VTIMER)) = GIC_PRIORITY_DEFAULT;
	{
		int spin = 10000;

		/* hakios: let the priority take effect before the interrupt is enabled */
		__builtin_arm_dsb(0xf);   /* DSB SY */
		while ((gic_read32(gicr + 0x0000) & GICD_CTLR_RWP) != 0 && --spin != 0) {
			/* wait for the frame */
		}
	}
	gic_write32(gicr + GICR_ISENABLER0, mine);
'''

# the log's own writer: init's last line before it waits is the last moment the core still runs
LOG = '''	bool locked;

	daif = __builtin_arm_rsr64("DAIF");
'''

LOG_NEW = '''	bool locked;

	{
		/*
		 * hakios: read-only snapshot at this line, overwritten at every line (oem peek reads
		 * what the last line saw). Nothing here writes a register: an earlier version made
		 * the timer due and moved its deadline far away at every line, which wiped the
		 * deadline the kernel had armed and left threads that waited on it asleep for good.
		 */
		extern uint64_t hakios_gic_probe[];
		uint64_t gicd = hakios_gic_probe[30], gicr = hakios_gic_probe[31];

		hakios_gic_probe[12] = __builtin_arm_rsr64("DAIF");
		hakios_gic_probe[13] = __builtin_arm_rsr64("ISR_EL1");
		hakios_gic_probe[14] = __builtin_arm_rsr64("CNTV_CTL_EL0");
		hakios_gic_probe[15] = __builtin_arm_rsr64("CNTV_TVAL_EL0");
		hakios_gic_probe[16] = __builtin_arm_rsr64("ICC_RPR_EL1");
		hakios_gic_probe[17] = __builtin_arm_rsr64("ICC_HPPIR1_EL1");
		hakios_gic_probe[18] = __builtin_arm_rsr64("ICC_PMR_EL1");
		hakios_gic_probe[19] = __builtin_arm_rsr64("ICC_CTLR_EL1");
		hakios_gic_probe[26] = __builtin_arm_rsr64("CNTVCT_EL0");
		if (gicd != 0) {
			hakios_gic_probe[20] = *(volatile uint32_t *)(gicd + 0x0000);
		}
		if (gicr != 0) {
			hakios_gic_probe[21] = *(volatile uint32_t *)(gicr + 0x0014);
			hakios_gic_probe[22] = *(volatile uint32_t *)(gicr + 0x10200);
			hakios_gic_probe[23] = *(volatile uint32_t *)(gicr + 0x10100);
			hakios_gic_probe[24] = *(volatile uint32_t *)(gicr + 0x10380);
			hakios_gic_probe[32] = *(volatile uint32_t *)(gicr + 0x10080);
			hakios_gic_probe[33] = *(volatile uint32_t *)(gicr + 0x10d00);
			hakios_gic_probe[25] = *(volatile uint8_t *)(gicr + 0x10400 + 27) |
			    ((uint64_t)*(volatile uint8_t *)(gicr + 0x10400 + 28) << 8);
		}
		hakios_gic_probe[34]++;
		hakios_gic_probe[35] = 0;
		for (int i = 0; i < 8 && line[i] != 0; i++) {
			hakios_gic_probe[35] |= (uint64_t)(uint8_t)line[i] << (8 * i);
		}
	}

	daif = __builtin_arm_rsr64("DAIF");
'''


def patch(path, pairs, done):
    text = open(path, encoding='utf-8', newline='').read()
    if done in text:
        print(f'{path}: already probed')
        return
    for old, new, what in pairs:
        if text.count(old) != 1:
            sys.exit(f'{path}: expected {what} once, found {text.count(old)} -- the file changed upstream')
        text = text.replace(old, new)
    open(path, 'w', encoding='utf-8', newline='').write(text)
    print(f'{path}: probed')


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    tree = sys.argv[1]
    gic = os.path.join(tree, 'arch/arm64/kernel/gic_v3_irq.c')
    lr = os.path.join(tree, 'arch/arm64/kernel/loader_return.c')

    patch(gic, [
        (HANDLER, PROBE + HANDLER, 'the interrupt handler'),
        ('\t\tgic_active_iar[cpu] = iar | GIC_IAR_TAKEN;\n\n',
         '\t\tgic_active_iar[cpu] = iar | GIC_IAR_TAKEN;\n\n' + COUNTER, 'the acknowledgement line'),
        (TIMER_OLD, TIMER_NEW, 'the virtual timer branch'),
        (DIST, DIST_NEW, 'the distributor block'),
        (INSTALL, INSTALL_NEW, 'ml_install_interrupt_handler()'),
        (VTIMER, VTIMER_NEW, 'the virtual timer PPI'),
        (GRPMOD_OLD, GRPMOD_NEW, 'the group modifier write'),
        (ENABLE_OLD, ENABLE_NEW, 'the enable after the priority'),
    ], done='hakios_gic_probe[80]')
    patch(lr, [
        (LOG, LOG_NEW, "loader_log_line()'s DAIF read"),
    ], done='hakios_gic_probe[34]')
    print('probe-gic-timer: the GIC, the redistributor and the core are in hakios_gic_probe[80]')


main()
