#!/usr/bin/env python3
"""Leave a boot's interrupt and timer state where a watching loader can read it.

A boot of the real system image stops at the first thing that waits for the clock -- init's
"sleeping 200 ms" -- and never comes back: the kernel answers no more, and its heartbeat (a
delayed thread call, every ten seconds) does not move either. Everything that does not wait
works: a busy loop of gettimeofday runs its twelve seconds to the millisecond.

The first version of this probe answered half of it: with the counters in place, a boot that hung
showed 0 interrupts taken and 0 of them the timer's, while the CPU interface read back exactly as
this driver wrote it (ICC_SRE 1, ICC_IGRPEN1 1, ICC_PMR 0xf0, GICR_ISENABLER0 bit 27 set). So the
GIC is configured and silent: either the timer never asks for an interrupt (it is disabled, or
nothing arms it), or it does and the interrupt is not delivered.

Which of those needs the timer's registers read late -- at the moment the kernel stops answering,
which is the moment nobody can print anything. So they are read twice into the same array: once
when the driver comes up, and once after every line of the log (init's "sleeping 200 ms" is the
last one written before the wait) and at the first heartbeat. Like the counters, they sit in one
exported array with a magic word, for the loader's "oem peek" afterwards: the kernel's image is
loaded at a known physical address, so its file offset in the built kernel is its address there.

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
 * [12] CNTV_CTL_EL0, [13] CNTV_CVAL_EL0, [14] CNTV_TVAL_EL0, [15] CNTVCT_EL0  -- at the last line
 *      of the log and at the first heartbeat: the timer as the kernel's own core had it, a moment
 *      before it stopped answering
 *
 * A boot whose [9] stays 0 and whose [12] is 0 has a timer that is not even enabled; one whose
 * [12] is 1 and [13] is due has a timer that asks and is not heard.
 */
uint64_t hakios_gic_probe[16] = { 0x48414b494f534731ull };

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
		/* hakios: the timer as this core has it, kept for the loader's "oem peek" (see gic_v3_irq.c) */
		extern uint64_t hakios_gic_probe[];
		hakios_gic_probe[12] = __builtin_arm_rsr64("CNTV_CTL_EL0");
		hakios_gic_probe[13] = __builtin_arm_rsr64("CNTV_CVAL_EL0");
		hakios_gic_probe[14] = __builtin_arm_rsr64("CNTV_TVAL_EL0");
		hakios_gic_probe[15] = __builtin_arm_rsr64("CNTVCT_EL0");
	}

	daif = __builtin_arm_rsr64("DAIF");
'''

PET = '''	uint64_t deadline;

	hv_wdt_feed();
'''

PET_NEW = '''	uint64_t deadline;

	hv_wdt_feed();
	{
		/* hakios: the same four reads at the first heartbeat, when no line of the log may come */
		extern uint64_t hakios_gic_probe[];
		hakios_gic_probe[12] = __builtin_arm_rsr64("CNTV_CTL_EL0");
		hakios_gic_probe[13] = __builtin_arm_rsr64("CNTV_CVAL_EL0");
		hakios_gic_probe[14] = __builtin_arm_rsr64("CNTV_TVAL_EL0");
		hakios_gic_probe[15] = __builtin_arm_rsr64("CNTVCT_EL0");
	}
'''


def patch(path, pairs):
    text = open(path, encoding='utf-8', newline='').read()
    if 'hakios_gic_probe' in text and path.endswith('gic_v3_irq.c'):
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
    ])
    patch(lr, [
        (LOG, LOG_NEW, 'loader_log_line()\'s DAIF read'),
        (PET, PET_NEW, 'hv_wdt_pet()\'s first line'),
    ])
    print('probe-gic-timer: counters, CPU interface and timer registers are in hakios_gic_probe[16]')


main()
