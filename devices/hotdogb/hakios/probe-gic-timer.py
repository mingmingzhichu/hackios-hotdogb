#!/usr/bin/env python3
"""Leave a boot's interrupt and timer state where a watching loader can read it.

A boot of the real system image stops at the first thing that waits for the clock -- init's
"sleeping 200 ms" -- and never comes back: the kernel answers no more, and its heartbeat (a
delayed thread call, every ten seconds) does not move either. Everything that does not wait
works: a busy loop of gettimeofday runs its twelve seconds to the millisecond.

What the probe has answered so far, over two runs:

  - the GIC is configured exactly as this driver wrote it (ICC_SRE 1, ICC_CTLR 0x8440,
    ICC_PMR 0xf0, ICC_IGRPEN1 1, GICR_ISENABLER0 bit 27 set, group 1), and
  - not one interrupt is taken in the whole boot (0, and 0 of them the timer's), while
  - the virtual timer is enabled and armed: CNTV_CTL_EL0 is 1 and CNTV_TVAL_EL0 counts down a
    deadline that was due a couple of milliseconds later.

So the timer asks and nobody answers it. That leaves the core's own mask (DAIF) and the
controller's line (ISR_EL1): an interrupt pending there while the core listens is one the
kernel's vectors are not taking; one not pending is one the GIC is not raising.

The values are kept in one exported array with a magic word, and read afterwards by the loader's
"oem peek": the kernel's image is loaded at a known physical address, so its file offset in the
built kernel is its address there. And because a hang cannot print what a working boot would
need, the first heartbeat -- a thread call at the end of the early boot, where a kernel's
interrupts are on -- records DAIF, and clears it if it is masked: the one place in a boot that
can find out whether the core was simply not listening, and try it.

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
 * [12] DAIF, [13] ISR_EL1, [14] CNTV_CTL_EL0, [15] CNTV_TVAL_EL0 -- at the last line of the log,
 *      which for this boot is init's "sleeping 200 ms": the core a moment before it stops answering
 * [16] DAIF, [17] ISR_EL1, [18] CNTV_CTL_EL0 -- at the first heartbeat, in a thread call, where a
 *      kernel's interrupts are on
 * [19] 1 if they were masked at that heartbeat and this build cleared them
 *
 * A boot whose [9] stays 0 with [14] 1 and [15] due has a timer that asks and is not heard.
 */
uint64_t hakios_gic_probe[20] = { 0x48414b494f534731ull };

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

REGS = '''	/* hakios: the CPU interface and this processor's redistributor, for "oem peek" after a hang */
	hakios_gic_probe[1] = __builtin_arm_rsr64("ICC_SRE_EL1");
	hakios_gic_probe[2] = __builtin_arm_rsr64("ICC_CTLR_EL1");
	hakios_gic_probe[3] = __builtin_arm_rsr64("ICC_PMR_EL1");
	hakios_gic_probe[4] = __builtin_arm_rsr64("ICC_IGRPEN1_EL1");
	hakios_gic_probe[5] = (uint64_t)gic_read32(gicr + GICR_ISENABLER0) |
	    ((uint64_t)gic_read32(gicr + GICR_IGROUPR0) << 32);
	hakios_gic_probe[6] = __builtin_arm_rsr64("MPIDR_EL1");
	hakios_gic_probe[7] = *(volatile uint64_t *)(gicr + GICR_TYPER);
	hakios_gic_probe[11] = __builtin_arm_rsr64("CNTV_CTL_EL0");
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

INSTALL = '''	ml_install_interrupt_handler(NULL, 0, NULL, gic_irq_handler, NULL);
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
		 * hakios: this is a thread call at the end of the early boot, where a kernel's interrupts
		 * are on. If they are not on here, the timer that has been asking (CNTV_CTL 1, a deadline a
		 * moment away, no interrupt ever taken) has been asking a core that does not listen -- so
		 * say so, and listen: this is the one place in a boot that can find that out and try it.
		 */
		extern uint64_t hakios_gic_probe[];
		uint64_t daif = __builtin_arm_rsr64("DAIF");

		hakios_gic_probe[16] = daif;
		hakios_gic_probe[17] = __builtin_arm_rsr64("ISR_EL1");
		hakios_gic_probe[18] = __builtin_arm_rsr64("CNTV_CTL_EL0");
		if ((daif & (DAIFSC_IRQF | DAIFSC_FIQF)) != 0) {
			__builtin_arm_wsr("DAIFClr", DAIFSC_IRQF | DAIFSC_FIQF);
			hakios_gic_probe[19] = 1;
		}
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
        (INSTALL, REGS + INSTALL, 'ml_install_interrupt_handler()'),
    ], done='hakios_gic_probe[20]')
    patch(lr, [
        (LOG, LOG_NEW, 'loader_log_line()\'s DAIF read'),
        (PET, PET_NEW, 'hv_wdt_pet()\'s first line'),
    ], done='hakios_gic_probe[19]')
    print('probe-gic-timer: counters, CPU interface and timer are in hakios_gic_probe[20]')


main()
