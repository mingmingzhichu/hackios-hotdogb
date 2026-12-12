#!/usr/bin/env python3
"""Read a boot's interrupts where they are still readable: at its own log lines.

The question this answers: the virtual timer is armed and fires, and no interrupt is ever taken.
At every log line this keeps the core, the timer, the CPU interface and this processor's
redistributor; at the line before the wait that stops the boot it also brings the timer due at
once and watches whether the controller raises it.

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
		 * hakios: the state at this line, overwritten at every line, so that "oem peek" reads
		 * what the last line the kernel wrote saw (see gic_v3_irq.c). This is the only place a
		 * boot is known to be alive with its GIC set up: the heartbeat is a STARTUP(EARLY_BOOT)
		 * call, before gic_v3_irq_init() has given this kernel an address for anything.
		 *
		 * Group 0's registers (ICC_HPPIR0_EL1, ICC_IGRPEN0_EL1) are not read here or anywhere
		 * else: with GICD_CTLR.DS == 0 they belong to the secure state, and a non-secure access
		 * to them is an undefined instruction -- reading them killed three builds at their
		 * first log line.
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
		if ((hakios_gic_probe[12] & 0x80) == 0) {     /* hakios: PSTATE.I clear, IRQ listened to */
			hakios_gic_probe[61]++;
			hakios_gic_probe[62] = hakios_gic_probe[53] + 1;
		}
		if (gicd != 0) {
			hakios_gic_probe[20] = *(volatile uint32_t *)(gicd + 0x0000);        /* GICD_CTLR */
		}
		if (gicr != 0) {
			hakios_gic_probe[21] = *(volatile uint32_t *)(gicr + 0x0014);        /* GICR_WAKER */
			hakios_gic_probe[22] = *(volatile uint32_t *)(gicr + 0x10200);       /* GICR_ISPENDR0 */
			hakios_gic_probe[23] = *(volatile uint32_t *)(gicr + 0x10100);       /* GICR_ISENABLER0 */
			hakios_gic_probe[24] = *(volatile uint32_t *)(gicr + 0x10380);       /* GICR_ISACTIVER0 */
			hakios_gic_probe[32] = *(volatile uint32_t *)(gicr + 0x10080);       /* GICR_IGROUPR0 */
			hakios_gic_probe[33] = *(volatile uint32_t *)(gicr + 0x10d00);       /* GICR_IGRPMODR0 */
			hakios_gic_probe[25] = *(volatile uint8_t *)(gicr + 0x10400 + 27) |
			    ((uint64_t)*(volatile uint8_t *)(gicr + 0x10400 + 28) << 8);    /* priorities */
		}
		hakios_gic_probe[34]++;
		/*
		 * The line itself, eight characters of it: loader_live is declared further down this
		 * file than this function, so which line it was is kept here instead -- the last line
		 * the kernel wrote is then read as text out of "oem peek".
		 */
		hakios_gic_probe[35] = 0;
		for (int i = 0; i < 8 && line[i] != 0; i++) {
			hakios_gic_probe[35] |= (uint64_t)(uint8_t)line[i] << (8 * i);
		}
	}

	/*
	 * hakios: this boot stops at a wait for the clock, and the line before it says so. Here the
	 * timer is brought due at once and the core watched for it, with the interrupt as the kernel
	 * has it (DAIF's IRQ clear, so one that arrives is taken and handled): [37]/[38] are the
	 * core and the interface a moment after it came due, [40]/[41] over the polls after,
	 * [43]/[44] what was taken meanwhile. The deadline is then put far away again, so the boot
	 * goes on as it would have.
	 */
	/*
	 * hakios: once, at the first line this kernel logs after its own GIC is in place, the timer
	 * is brought due at once and the core watched for it: [36] CNTV_CTL_EL0 when it came due
	 * (ISTATUS says so), [37] ISR_EL1 then, [38] ICC_HPPIR1_EL1 then, [39] how many reads of
	 * CNTV_CTL_EL0 it took, [40] ISR_EL1 OR-ed over the polls after, [41] ICC_HPPIR1_EL1 at its
	 * lowest over them, [42] at the end, [43]/[44] the interrupts taken meanwhile (this driver's,
	 * the timer's), [45] what CNTV_CTL_EL0 was before, [46] ISR_EL1 after the deadline was moved.
	 *
	 * An interrupt of a level-triggered PPI is pending to this core the moment the timer comes
	 * due -- ISR_EL1's bit 8 does not care what PSTATE masks, so this says which side fails with
	 * the core unable to take it: [40] bit 8 set with [41] 27 is a controller and an interface
	 * that are asking and a core that is not reaching its vector; [40] 0 with [41] 1023 is a
	 * controller that never raises the line at all.
	 *
	 * A previous build hung this on the "  sleeping <n> ms" line by matching its text, and it
	 * never ran: init's printf does not come through loader_log_line() at all -- only the
	 * kernel's own kprintf does (21 lines, the last of them an exception report).
	 */
	{
		extern uint64_t hakios_gic_probe[];

		if (hakios_gic_probe[31] != 0) {
			uint64_t gicr = hakios_gic_probe[31];
			uint64_t ctl0 = __builtin_arm_rsr64("CNTV_CTL_EL0");
			uint64_t ctl = 0, isr = 0, hpp, low = 0xffffffffu;
			int i;

			/*
			 * The timer brought due at once, at every line: whether the core is masked does not
			 * matter, a level-triggered interrupt is pending to the core the moment it is raised
			 * and ISR_EL1 says so whatever DAIF holds. What is recorded is the last line's.
			 */
			__builtin_arm_wsr64("CNTV_CTL_EL0", 1);          /* enabled, not masked */
			__builtin_arm_wsr64("CNTV_TVAL_EL0", 2000);
			__builtin_arm_isb(0xf);
			for (i = 0; i < 200000; i++) {
				ctl = __builtin_arm_rsr64("CNTV_CTL_EL0");
				if ((ctl & 4) != 0) {
					break;
				}
			}
			hakios_gic_probe[36] = ctl;
			hakios_gic_probe[37] = __builtin_arm_rsr64("ISR_EL1");
			hakios_gic_probe[38] = __builtin_arm_rsr64("ICC_HPPIR1_EL1");
			hakios_gic_probe[56] = *(volatile uint32_t *)(gicr + 0x10200);   /* GICR_ISPENDR0 */
			hakios_gic_probe[57] = *(volatile uint32_t *)(gicr + 0x10380);   /* GICR_ISACTIVER0 */
			hakios_gic_probe[39] = (uint64_t)i;
			for (i = 0; i < 4000; i++) {
				isr |= __builtin_arm_rsr64("ISR_EL1");
				hpp = __builtin_arm_rsr64("ICC_HPPIR1_EL1") & 0xffffff;
				if (hpp < low) {
					low = hpp;
				}
			}
			hakios_gic_probe[40] = isr;
			hakios_gic_probe[41] = low;
			hakios_gic_probe[53]++;
			if ((ctl & 4) != 0) {
				hakios_gic_probe[54]++;
			}
			if ((isr & 0x100) != 0) {
				hakios_gic_probe[55]++;
			}
			__builtin_arm_wsr64("CNTV_TVAL_EL0", 0x7fffffffu);   /* nothing due for a while */
			__builtin_arm_wsr64("CNTV_CTL_EL0", ctl0 & 1);
			__builtin_arm_isb(0xf);

			/*
			 * Once: an interrupt no timer can be blamed for (SGI 0), and PPI 27 pending by
			 * software -- the same number with no timer in the way. [46] is the frame's own
			 * readback of the write that asked for it.
			 */
			if (hakios_gic_probe[58] == 0) {
				hakios_gic_probe[58] = 1;
				*(volatile uint32_t *)(gicr + 0x10080) |= 1u;     /* GICR_IGROUPR0, bit 0 */
				*(volatile uint32_t *)(gicr + 0x10100) |= 1u;     /* GICR_ISENABLER0, bit 0 */
				__builtin_arm_dsb(0xf);
				*(volatile uint32_t *)(gicr + 0x10200) = 1u;      /* GICR_ISPENDR0, bit 0 */
				__builtin_arm_dsb(0xf);
				__builtin_arm_isb(0xf);
				hakios_gic_probe[42] = __builtin_arm_rsr64("ISR_EL1");
				hakios_gic_probe[43] = __builtin_arm_rsr64("ICC_HPPIR1_EL1");
				*(volatile uint32_t *)(gicr + 0x10280) = 1u;      /* GICR_ICPENDR0, bit 0 */

				*(volatile uint32_t *)(gicr + 0x10200) = 1u << 27;   /* GICR_ISPENDR0, bit 27 */
				__builtin_arm_dsb(0xf);
				__builtin_arm_isb(0xf);
				hakios_gic_probe[44] = __builtin_arm_rsr64("ISR_EL1");
				hakios_gic_probe[45] = __builtin_arm_rsr64("ICC_HPPIR1_EL1");
				hakios_gic_probe[46] = *(volatile uint32_t *)(gicr + 0x10200);
				*(volatile uint32_t *)(gicr + 0x10280) = 1u << 27;   /* GICR_ICPENDR0, bit 27 */
				__builtin_arm_dsb(0xf);
				__builtin_arm_isb(0xf);
				hakios_gic_probe[47] = *(volatile uint32_t *)(gicr + 0x10100);
				hakios_gic_probe[48] = __builtin_arm_rsr64("ISR_EL1");
				hakios_gic_probe[51] = *(volatile uint32_t *)(gicr + 0x0c04);   /* GICR_ICFGR1 */
			}
			hakios_gic_probe[49] = hakios_gic_probe[8];
			hakios_gic_probe[50] = hakios_gic_probe[9];
			/*
			 * Late in the boot, with the core listening, an interrupt no hardware line is
			 * involved in: SGI 0, made pending by writing this frame. If the core takes it
			 * ([65] above [64]), then the line from the controller to the core and the
			 * exception path both work late, and only the timer's own PPI never arrives.
			 */
			if ((hakios_gic_probe[12] & 0x80) == 0 && hakios_gic_probe[53] >= 20 && hakios_gic_probe[63] == 0) {
				int j;

				hakios_gic_probe[63] = 1;
				hakios_gic_probe[64] = hakios_gic_probe[8];
				*(volatile uint32_t *)(gicr + 0x10080) |= 1u;     /* GICR_IGROUPR0, bit 0 */
				*(volatile uint32_t *)(gicr + 0x10100) |= 1u;     /* GICR_ISENABLER0, bit 0 */
				__builtin_arm_dsb(0xf);
				*(volatile uint32_t *)(gicr + 0x10200) = 1u;      /* GICR_ISPENDR0, bit 0 */
				__builtin_arm_dsb(0xf);
				__builtin_arm_isb(0xf);
				for (j = 0; j < 200000 && hakios_gic_probe[8] == hakios_gic_probe[64]; j++) {
					/* wait for the core to take it */
				}
				hakios_gic_probe[65] = hakios_gic_probe[8];
				hakios_gic_probe[66] = __builtin_arm_rsr64("ISR_EL1");
				hakios_gic_probe[67] = (uint64_t)j;
			}
			hakios_gic_probe[52] = ctl0;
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
