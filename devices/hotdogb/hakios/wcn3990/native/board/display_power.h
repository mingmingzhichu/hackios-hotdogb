#ifndef HAKIOS_DISPLAY_POWER_H
#define HAKIOS_DISPLAY_POWER_H

#include <kern/clock.h>
#include <stdbool.h>
#include <stdint.h>

/* hotdogb has no sleep/wake yet: the panel is always on from the driver's point of view. */
#define HAKIOS_WAKE_WIFI 0

static inline bool
hakios_display_dark(void)
{
	return false;
}

static inline void
hakios_display_sleep_ms(uint32_t ms)
{
	delay_for_interval(ms, NSEC_PER_MSEC);
}

static inline void
hakios_sleep_note_wake(uint32_t reason)
{
	(void)reason;
}

#endif
