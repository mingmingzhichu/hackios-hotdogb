#!/usr/bin/env python3
"""Leave a boot's interrupt state where a watching loader can read it.

A boot of the real system image stops at the first thing that waits for the clock -- init's
"sleeping 200 ms" -- and never comes back: the kernel answers no more, and its heartbeat (a
delayed thread call, every ten seconds) does not move either. Everything that does not wait
works: a busy loop of gettimeofday runs its twelve seconds to the millisecond. So the question is
whether the timer's interrupt ever arrives -- and whether the GIC this driver configured is the CPU
interface the kernel really has (a hypervisor's guest can be given the memory-mapped one, where
ICC_*_EL1 reads as zero and every write goes nowhere).

Neither can be printed when the kernel is waiting: an early kprintf is lost in the 8 KB log the
loader keeps (the driver's own "gic: v3, ..." line at boot is already gone by the time init has
written its checks), and a kernel that waits forever writes nothing more. So the values are kept in
one exported array, marked with a magic word, filled in where they are known, and read afterwards
by the loader's "oem peek ADDRESS LENGTH" -- the kernel's image sits at a known physical address,
so the array is at a known one: its file offset in the built kernel plus the address the loader
loaded it at.

usage: probe-gic-timer.py <path to arch/arm64/kernel/gic_v3_irq.c>
"""
import sys

PROBE = '''/*
 * hakios: what a boot's interrupts were, for a loader to read after it hangs ("oem peek").
 *
 * [0] "HAKIOSG1", the word this array is found by in the kernel's image
 * [1] ICC_SRE_EL1, [2] ICC_CTLR_EL1, [3] ICC_PMR_EL1, [4] ICC_IGRPEN1_EL1   -- the CPU interface
 * [5] GICR_ISENABLER0 | GICR_IGROUPR0 << 32, [6] MPIDR_EL1, [7] GICR_TYPER  -- this processor's
 * [8] every interrupt taken by this driver, [9] ... of them, the virtual timer's (PPI 27)
 * [10] the last interrupt identifier taken, [11] CNTV_CTL_EL0 as it was when the driver came up
 *
 * A boot whose [9] stays 0 has a timer that never fires: either the interrupt is not delivered
 * (the CPU interface's numbers tell which side) or the timer is never armed. One whose [8] rises
 * and [9] does not has interrupts but no timer's.
 */
uint64_t hakios_gic_probe[12] = { 0x48414b494f534731ull };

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

HANDLER_NEW = PROBE + HANDLER

LOOP = '''		if (intid >= GIC_INTID_SPURIOUS_MIN && intid <= GIC_INTID_SPURIOUS_MAX_DUMMY) {
			break;
		}
'''

TIMER_OLD = '''			getCpuDatap()->cpu_decrementer = -1; /* Large */
			rtclock_intr(TRUE);
'''

TIMER_NEW = '''			getCpuDatap()->cpu_decrementer = -1; /* Large */
''' + TIMER + '''			rtclock_intr(TRUE);
'''

INSTALL = '''	ml_install_interrupt_handler(NULL, 0, NULL, gic_irq_handler, NULL);
'''

INSTALL_NEW = REGS + INSTALL


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    path = sys.argv[1]
    text = open(path, encoding='utf-8', newline='').read()
    if 'hakios_gic_probe' in text:
        print(f'{path}: already probed')
        return

    # the globals, right before the handler that keeps them
    if text.count(HANDLER) != 1:
        sys.exit(f'{path}: the interrupt handler is not the one this patch knows -- gic_v3_irq.c changed')
    text = text.replace(HANDLER, HANDLER_NEW)

    # every interrupt counted, and which one it was
    marker = '\t\tgic_active_iar[cpu] = iar | GIC_IAR_TAKEN;\n\n'
    if text.count(marker) != 1:
        sys.exit(f'{path}: no "gic_active_iar[cpu] = iar" line -- gic_v3_irq.c changed')
    text = text.replace(marker, marker + COUNTER)

    # the timer's own
    if text.count(TIMER_OLD) != 1:
        sys.exit(f'{path}: the virtual timer branch is not the one this patch knows')
    text = text.replace(TIMER_OLD, TIMER_NEW)

    # the CPU interface and redistributor, kept rather than printed (an early kprintf is lost)
    if text.count(INSTALL) != 1:
        sys.exit(f'{path}: ml_install_interrupt_handler() is not called once')
    text = text.replace(INSTALL, INSTALL_NEW)

    open(path, 'w', encoding='utf-8', newline='').write(text)
    print(f'{path}: interrupt counters and CPU interface values kept in hakios_gic_probe[12]')


main()
