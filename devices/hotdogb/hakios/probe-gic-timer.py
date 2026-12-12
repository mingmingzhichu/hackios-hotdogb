#!/usr/bin/env python3
"""Leave a boot's interrupt and timer state where a watching loader can read it.

A boot of the real system image stops at the first thing that waits for the clock -- init's
"sleeping 200 ms" -- and never comes back: the kernel answers no more, and its heartbeat (a
delayed thread call, every ten seconds) does not move either. Everything that does not wait
works: a busy loop of gettimeofday runs its twelve seconds to the millisecond.

What two runs of the probe have answered:

  - the GIC is configured as this driver wrote it: ICC_SRE 1, ICC_CTLR 0x8440, ICC_PMR 0xf0,
    ICC_IGRPEN1 1, GICR_ISENABLER0 bit 27 set, group 1, and this processor's redistributor (its
    GICR_TYPER affinity 4 is the MPIDR's 0x400, so it is the right frame);
  - not one interrupt is taken in the whole boot (0, and 0 of them the timer's), while
  - the virtual timer is enabled and armed: CNTV_CTL_EL0 is 1 and its deadline is a couple of
    milliseconds away at the last line of the log; at the first heartbeat its ISTATUS bit is
    set, so the timer has fired and is asking for an interrupt:
  - DAIF reads 0x3c0 at both points -- IRQ, FIQ, SError and Debug all masked -- and ISR_EL1
    reads 0 while the timer's condition is met.

The last two together say the core is not listening. Whether the controller is even raising
the line cannot be seen from a masked core's ISR alone, so this build also asks the
distributor: GICD_CTLR (the group enable; a distributor in single-security-state needs a
different bit than the NS one this driver sets), GICR_WAKER (a redistributor asleep raises
nothing), GICR_ISPENDR0 (is the timer's PPI pending there at all) and ICC_HPPIR1_EL1 (the
highest priority pending interrupt of group 1, as the CPU interface sees it). Then it clears
IRQ/FIQ on this core and reads DAIF and ISR again: an ISR that turns 1 the moment the core
listens means the GIC had been asking all along and the mask was the whole of it.

The values are kept in one exported array with a magic word, and read afterwards by the
loader's "oem peek": the kernel's image is loaded at a known physical address, so its file
offset in the built kernel is its address there.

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
 * [12] DAIF, [13] ISR_EL1, [14] CNTV_CTL_EL0, [15] CNTV_TVAL_EL0 -- at the last line of the log
 *      ("sleeping 200 ms"): the core a moment before it stops answering
 * [16] DAIF, [17] ISR_EL1, [18] CNTV_CTL_EL0 -- at the first heartbeat, in a thread call
 * [19] GICD_CTLR, [20] GICR_WAKER, [21] GICR_ISPENDR0, [22] ICC_HPPIR1_EL1, [25] ICC_CTLR_EL1,
 *      [26] GICR_ISENABLER0 -- the same moment, from the controller's side
 * [23] DAIF, [24] ISR_EL1 -- unused since the attempt below replaced the partial clear
 * [27] GICD_CTLR before the driver enabled group 1, [28] GICD_TYPER
 * [29] GICD_CTLR after it
 * [30] the distributor's kernel address, [31] this processor's redistributor frame's
 * [32] GICR_ISACTIVER0 -- the interrupts the controller believes are still being handled
 * [33] CNTVCT_EL0 at that heartbeat
 * [34] ICC_PMR_EL1, [38] ICC_RPR_EL1, [39] ICC_HPPIR0_EL1, [40] ICC_IGRPEN0_EL1
 * [35] GICR_IGROUPR0, [36] GICR_IGRPMODR0, [37] PPI 27's and 28's priorities (byte each)
 * [41] ICC_IAR1_EL1: what the interface hands over when asked (1023: nothing)
 * [42] GICR_ISPENDR0 and [43] GICR_IGROUPR0 after the group/priority/enable rewrite
 * [44] ICC_HPPIR1_EL1 after PMR 0xff, [47] after IGRPMODR0's bit 27 (group 1 non-secure),
 *      [48] after the group/priority/enable rewrite; [45]/[46] are IGRPMODR0/IGROUPR0 read back
 * [49] DAIF, [50] ISR_EL1 after DAIFClr #7
 *
 * A boot with [8] 0 and [21] bit 27 set has the timer pending in its own redistributor and
 * enabled, so [22]/[44] (ICC_HPPIR1) and [41] (ICC_IAR1) say whether the CPU interface is
 * willing to hand it over, and [34]/[38]/[35]/[37] say which of its gates -- the priority mask,
 * a running priority, the group, the interrupt's priority -- is holding it back.
 */
uint64_t hakios_gic_probe[56] = { 0x48414b494f534731ull };

'''

COUNTER = '''		hakios_gic_probe[8]++;                  /* hakios: every interrupt this driver takes */
		hakios_gic_probe[10] = intid;

'''

TIMER = '''			hakios_gic_probe[9]++;          /* hakios: the timer's, and what it was asked for */
			if (hakios_gic_probe[9] <= 3) {
				kprintf("hakios: timer interrupt %llu: CNTV_CTL %llx, CNTV_CVAL %llx, now %llx\\n",
				    hakios_gic_probe[9], __builtin_arm_rsr64("CNTV_CTL_EL0"),
				    __builtin_arm_rsr64("CNTV_CVAL_EL0"), __builtin_arm_rsr64("CNTVCT_EL0"));
			}
'''

HANDLER = '''static void
gic_irq_handler(__unused void *target, __unused void *refCon, __unused void *nub, __unused int source)
{'''

TIMER_OLD = '''			getCpuDatap()->cpu_decrementer = -1; /* Large */
			rtclock_intr(TRUE);
'''

TIMER_NEW = '''			getCpuDatap()->cpu_decrementer = -1; /* Large */
''' + TIMER + '''			rtclock_intr(TRUE);
'''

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
	 * again until it is ended -- a core that went down inside the timer's handler, or a boot
	 * loader that used the virtual timer itself. Nothing of this core's is legitimately active at
	 * cpu init, so it is ended here; a pending one goes too (rtclock sets the timer again).
	 */
	gic_write32(gicr + GICR_ICACTIVER0, mine);
	gic_write32(gicr + GICR_ICPENDR0, mine);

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
# and until it clears the enable that follows may be judged against the old group.
ENABLE_OLD = '''	*(volatile uint8_t *)(gicr + GICR_IPRIORITYR(GIC_INTID_VTIMER)) = GIC_PRIORITY_DEFAULT;
	gic_write32(gicr + GICR_ISENABLER0, mine);
'''

ENABLE_NEW = '''	*(volatile uint8_t *)(gicr + GICR_IPRIORITYR(GIC_INTID_VTIMER)) = GIC_PRIORITY_DEFAULT;
	{
		int spin = 10000;

		/* hakios: let the group and the priority take effect before the interrupt is enabled */
		__builtin_arm_dsb(0xf);   /* DSB SY */
		while ((gic_read32(gicr + 0x0000) & GICD_CTLR_RWP) != 0 && --spin != 0) {
			/* wait for the redistributor */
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
		/* hakios: the core as it is at this line, kept for the loader's "oem peek" (see gic_v3_irq.c) */
		extern uint64_t hakios_gic_probe[];
		hakios_gic_probe[12] = __builtin_arm_rsr64("DAIF");
		hakios_gic_probe[13] = __builtin_arm_rsr64("ISR_EL1");
		hakios_gic_probe[14] = __builtin_arm_rsr64("CNTV_CTL_EL0");
		hakios_gic_probe[15] = __builtin_arm_rsr64("CNTV_TVAL_EL0");
	}

	daif = __builtin_arm_rsr64("DAIF");
'''

PET = '''	uint64_t deadline;

	hv_wdt_feed();
'''

PET_NEW = '''	uint64_t deadline;

	hv_wdt_feed();
	{
		/*
		 * hakios: the question from both sides, at the first heartbeat, and then two attempts to make
		 * the timer's interrupt arrive. The last run left the timer armed and fired (CNTV_CTL's
		 * ISTATUS), PPI 27 pending and enabled in this processor's redistributor, GICD_CTLR 0x12
		 * (group 1 NS, affinity routing), ICC_IGRPEN1 1 and PMR 0xf0 -- and yet ICC_HPPIR1 said 1023,
		 * "nothing pending", and no interrupt was ever taken. So what holds it back is one of the
		 * gates the CPU interface applies: the running priority, the priority mask, the interrupt's
		 * own priority, or its group. This records all of them, takes the interrupt if the interface
		 * is willing to hand it over (and ends it at once), then opens the two gates a kernel may
		 * open -- PMR, and the frame's group/priority/enable -- and looks again.
		 */
		extern uint64_t hakios_gic_probe[];
		uint64_t daif = __builtin_arm_rsr64("DAIF");
		uint64_t gicd = hakios_gic_probe[30], gicr = hakios_gic_probe[31];
		uint64_t iar;

		hakios_gic_probe[16] = daif;
		hakios_gic_probe[17] = __builtin_arm_rsr64("ISR_EL1");
		hakios_gic_probe[18] = __builtin_arm_rsr64("CNTV_CTL_EL0");
		hakios_gic_probe[22] = __builtin_arm_rsr64("ICC_HPPIR1_EL1");
		hakios_gic_probe[25] = __builtin_arm_rsr64("ICC_CTLR_EL1");
		hakios_gic_probe[34] = __builtin_arm_rsr64("ICC_PMR_EL1");
		hakios_gic_probe[38] = __builtin_arm_rsr64("ICC_RPR_EL1");
		hakios_gic_probe[39] = __builtin_arm_rsr64("ICC_HPPIR0_EL1");
		hakios_gic_probe[40] = __builtin_arm_rsr64("ICC_IGRPEN0_EL1");
		if (gicd != 0) {
			hakios_gic_probe[19] = *(volatile uint32_t *)(gicd + 0x0000);        /* GICD_CTLR */
		}
		if (gicr != 0) {
			hakios_gic_probe[20] = *(volatile uint32_t *)(gicr + 0x0014);        /* GICR_WAKER */
			hakios_gic_probe[21] = *(volatile uint32_t *)(gicr + 0x10200);       /* GICR_ISPENDR0 */
			hakios_gic_probe[26] = *(volatile uint32_t *)(gicr + 0x10100);       /* GICR_ISENABLER0 */
			hakios_gic_probe[32] = *(volatile uint32_t *)(gicr + 0x10380);       /* GICR_ISACTIVER0 */
			hakios_gic_probe[35] = *(volatile uint32_t *)(gicr + 0x10080);       /* GICR_IGROUPR0 */
			hakios_gic_probe[36] = *(volatile uint32_t *)(gicr + 0x10d00);       /* GICR_IGRPMODR0 */
			hakios_gic_probe[37] = *(volatile uint8_t *)(gicr + 0x10400 + 27) |
			    ((uint64_t)*(volatile uint8_t *)(gicr + 0x10400 + 28) << 8);    /* their priorities */
		}
		hakios_gic_probe[33] = __builtin_arm_rsr64("CNTVCT_EL0");
		kprintf("hakios probe: beat %llu DAIF %llx ISR %llx CTL %llx GICD_CTLR %x WAKER %x "
		    "PEND_0 %x ENA_0 %x ACTIVE_0 %x HPPIR1 %llx ICC_CTLR %llx now %llx\\n",
		    loader_live.heartbeat, hakios_gic_probe[16], hakios_gic_probe[17], hakios_gic_probe[18],
		    (uint32_t)hakios_gic_probe[19], (uint32_t)hakios_gic_probe[20], (uint32_t)hakios_gic_probe[21],
		    (uint32_t)hakios_gic_probe[26], (uint32_t)hakios_gic_probe[32],
		    hakios_gic_probe[22], hakios_gic_probe[25], hakios_gic_probe[33]);
		kprintf("hakios probe: PMR %llx RPR %llx HPPIR1 %llx HPPIR0 %llx IGRPEN0 %llx "
		    "GROUPR0 %x GRPMODR0 %x prio27/28 %llx\\n",
		    hakios_gic_probe[34], hakios_gic_probe[38], hakios_gic_probe[22], hakios_gic_probe[39],
		    hakios_gic_probe[40], (uint32_t)hakios_gic_probe[35], (uint32_t)hakios_gic_probe[36],
		    hakios_gic_probe[37]);

		/* is the interface willing to hand it over at all? (and end it at once if it is) */
		iar = __builtin_arm_rsr64("ICC_IAR1_EL1");
		hakios_gic_probe[41] = iar;
		if ((iar & 0xffffff) < 1020) {
			__builtin_arm_wsr64("ICC_EOIR1_EL1", iar);
			__builtin_arm_isb(0xf);   /* ISB SY */
		}

		/*
		 * Then one gate at a time, each followed by ICC_HPPIR1: the priority mask, then the group
		 * (IGRPMODR0's bit is what makes an interrupt Group 1 Non-secure -- IGROUPR0 1 with the
		 * modifier 0 is Group 1 *Secure*, which a non-secure kernel is never handed), then that
		 * group's bit in IGROUPR0, the priority, and the enable.
		 */
		__builtin_arm_wsr64("ICC_PMR_EL1", 0xff);
		__builtin_arm_isb(0xf);
		hakios_gic_probe[44] = __builtin_arm_rsr64("ICC_HPPIR1_EL1");

		if (gicr != 0) {
			*(volatile uint32_t *)(gicr + 0x10d00) |= (1u << 27);               /* group 1 NS */
			__builtin_arm_dsb(0xf);   /* DSB SY */
			hakios_gic_probe[45] = *(volatile uint32_t *)(gicr + 0x10d00);
			hakios_gic_probe[46] = *(volatile uint32_t *)(gicr + 0x10080);
			__builtin_arm_isb(0xf);
			hakios_gic_probe[47] = __builtin_arm_rsr64("ICC_HPPIR1_EL1");

			*(volatile uint32_t *)(gicr + 0x10080) |= (1u << 27);               /* group 1 */
			*(volatile uint8_t *)(gicr + 0x10400 + 27) = 0xa0;                  /* priority */
			*(volatile uint32_t *)(gicr + 0x10100) = (1u << 27);                 /* enabled */
			__builtin_arm_dsb(0xf);
			hakios_gic_probe[42] = *(volatile uint32_t *)(gicr + 0x10200);
			hakios_gic_probe[43] = *(volatile uint32_t *)(gicr + 0x10080);
			__builtin_arm_isb(0xf);
			hakios_gic_probe[48] = __builtin_arm_rsr64("ICC_HPPIR1_EL1");
		}
		kprintf("hakios probe: IAR1 %llx; HPPIR1 after PMR %llx, after group NS %llx (GRPMODR0 %x "
		    "GROUPR0 %x), after enable/prio %llx (PEND_0 %x GROUPR0 %x)\\n",
		    hakios_gic_probe[41], hakios_gic_probe[44], hakios_gic_probe[47],
		    (uint32_t)hakios_gic_probe[45], (uint32_t)hakios_gic_probe[46], hakios_gic_probe[48],
		    (uint32_t)hakios_gic_probe[42], (uint32_t)hakios_gic_probe[43]);

		__builtin_arm_wsr("DAIFClr", 7);        /* D, A and IRQ, as this kernel's own enabling does */
		__builtin_arm_isb(0xf);
		hakios_gic_probe[49] = __builtin_arm_rsr64("DAIF");
		hakios_gic_probe[50] = __builtin_arm_rsr64("ISR_EL1");
		kprintf("hakios probe: after DAIFClr #7: DAIF %llx ISR %llx, irqs taken %llu\n",
		    hakios_gic_probe[49], hakios_gic_probe[50], hakios_gic_probe[8]);
	}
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
    ], done='hakios_gic_probe[56]')
    patch(lr, [
        (LOG, LOG_NEW, 'loader_log_line()\'s DAIF read'),
        (PET, PET_NEW, 'hv_wdt_pet()\'s first line'),
    ], done='hakios_gic_probe[23]')
    print('probe-gic-timer: the GIC, the redistributor and the core are in hakios_gic_probe[56]')


main()
