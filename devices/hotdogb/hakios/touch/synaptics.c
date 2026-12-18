/*
 * A Synaptics touch controller of the RMI4 family on I2C: the 2D sensor (function 12) of an S3706-class part, the
 * controller of the OnePlus 7T (hotdogb), as a source of touches for /dev/hakios-touch (sys/board/input.h). Where
 * the chip is, its address, its interrupt and reset, its supplies and the largest coordinates are the board's
 * touch-i2c { } (board/board.h), on a board that lists "touch-synaptics".
 *
 * NOT YET RUN ON A PHONE: written from the register use of OnePlus' Android 10 driver for this board
 * (drivers/input/touchscreen/oneplus_touchscreen/Synaptics/S3706/synaptics_drivers_s3706.c) and from Linux's
 * rmi4 over I2C transport (drivers/input/rmi4/rmi_i2c.c, rmi_f12.c). Begin with touchscreen=-1.
 *
 *   I2C        done by hand on the board's two pins (board/i2c_gpio.h), taken for each transaction and given back
 *              as found. RMI4 over I2C: the page is chosen by writing 0xff, and a transfer is a one-byte register
 *              address followed by its bytes, or a repeated start and the bytes read (rmi_i2c.c).
 *   function   the PDT scanned from 0x00e9 down in 6-byte entries for functions 01 (device control) and 12 (2D
 *              touch); the 2D data registers hold eight bytes an object: status, x (12 bits), y (12 bits), pressure,
 *              width x/y. Up to ten objects.
 *   power      the analog supply (vdd) asked of RPMh by name, the I/O rail (vio) switched by a GPIO if the board
 *              names one, then reset let go low -> high.
 *   interrupt  the chip's INT, low while it has something to say: looked at 125 times a second; a full report is
 *              read when it is low, a finger is down, or every tenth look whatever the line says.
 *
 * Nothing here is done unless a boot-arg asks for it:
 *
 *   touchscreen=1   the chip powered, reset and identified, its reports read and its touches posted
 *   touchscreen=-1  only looks: the pins as found, and the PDT read if the chip answers as it was left
 *   touch_flip=N    bit 0 mirrors left to right, bit 1 top to bottom
 *   synaptics_steps=N  stop the bring-up after step N and power off what was powered
 *
 * Firmware is not uploaded: the chip is expected to run the firmware it was left with, and a part in bootloader
 * mode (F01 data bit 6) is reported and left alone.
 */
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <sys/board/input.h>
#include <sys/systm.h>

#include "kernel.h"
#include "board.h"
#include "log.h"

static vm_offset_t tlmm, rsc, cmd_db;

static bool leaving, busy, on_bus;
static bool started;

HAKIOS_DEFINE_SAY(!__atomic_load_n(&leaving, __ATOMIC_SEQ_CST) && ml_get_interrupts_enabled())

#include "mmio.h"
#include "time.h"

#define wait_ms(ms)             hakios_wait_ms((ms), __atomic_load_n(&leaving, __ATOMIC_SEQ_CST))

#define POLL_MS                 8       /* the interrupt line is looked at 125 times a second */
#define IDLE_LOOKS              10      /* ... and the chip asked on every tenth look whatever the line says */
#define LIFT_US                 250000  /* nothing believable for so long: the fingers are lifted */
#define TROUBLE_LOOKS           125     /* so many looks in a row without a report: the chip is reset */
#define TROUBLE_RESETS          3       /* ... so many times, and the next time the polling ends */
#define TROUBLE_FORGOTTEN_US    (60 * 1000000ull)
#define SUPPLY_SETTLE_MS        10
#define RESET_LOW_MS            10
#define RESET_WAIT_MS           100
#define IDENTITY_TRIES          5
#define IDENTITY_GAP_MS         50
#define IO_MILLIVOLTS           1800
#define CONTACTS_MAX            10
#define OBJECT_BYTES            8
#define REPORT_BYTES            (CONTACTS_MAX * OBJECT_BYTES)
#define COORDINATE_MAX          0xfff

/* ---- pins (TLMM) ------------------------------------------------------------------------------------- */

#define TLMM_PHYS               (hakios_board()->pins.tlmm)
#define HAKIOS_TLMM             tlmm
#include "tlmm.h"

#define WIRED                   (&hakios_board()->touch_i2c)
#define PIN_SDA                 ((unsigned)WIRED->sda)
#define PIN_SCL                 ((unsigned)WIRED->scl)
#define PIN_INT                 ((unsigned)WIRED->interrupt)
#define PIN_RESET               ((unsigned)WIRED->reset)        /* low = in reset */
#define PIN_AVDD                ((unsigned)WIRED->analog_enable)        /* high = I/O rail on (if the board has one) */
#define HAS_AVDD                (WIRED->analog_enable >= 0)
#define ADDRESS                 (WIRED->address)

static void
show_pin(unsigned pin, const char *what)
{
	uint32_t cfg = rd(GPIO_CFG(pin)), io = rd(GPIO_IO(pin));

	say("synaptics: gpio%u (%s): function %u, pull %u, %u mA, %s, reads %u\n", pin, what, (cfg >> 2) & 15, cfg & 3,
	    (((cfg >> 6) & 7) + 1) * 2, (cfg & CFG_OUTPUT) ? (io & 2 ? "drives high" : "drives low") : "input", io & 1);
}

static void
show_pins(void)
{
	say("synaptics: the pins as they were found\n");
	show_pin(PIN_SDA, "I2C data");
	show_pin(PIN_SCL, "I2C clock");
	show_pin(PIN_INT, "interrupt");
	show_pin(PIN_RESET, "reset");
	if (HAS_AVDD) {
		show_pin(PIN_AVDD, "I/O rail switch");
	}
}

/* ---- supplies (RPMh) ---------------------------------------------------------------------------------- */

#define CMD_DB_PHYS             (hakios_board()->rpmh.cmd_db)
#define CMD_DB_SIZE             (hakios_board()->rpmh.cmd_db_size)
#define RSC_PHYS                (hakios_board()->rpmh.rsc)
#define RSC_SIZE                0x10000UL
#include "rpmh.h"
#undef sleep_us

#define VRM_VOLTAGE             0
#define VRM_ENABLE              4
#define VRM_MODE                8
#define VRM_MODE_LDO_HPM        7

#include "cmd_db.h"

static uint32_t
rpmh_address(const char *name)
{
	const struct cmd_db_header *db = (const struct cmd_db_header *)cmd_db;

	if (db == NULL || rsc == 0) {
		say("synaptics: RPMh or its command database is not mapped\n");
		return 0;
	}
	if (!hakios_cmd_db_valid(db)) {
		say("synaptics: no command database (magic %02x %02x %02x %02x)\n", db->magic[0], db->magic[1], db->magic[2],
		    db->magic[3]);
		return 0;
	}
	return hakios_cmd_db_address(db, CMD_DB_SIZE, name);
}

static bool
rpmh_write(const uint32_t *address, const uint32_t *data, unsigned count)
{
	bool locking = !__atomic_load_n(&leaving, __ATOMIC_SEQ_CST);
	const char *problem;

	if (locking) {
		hakios_rpmh_lock();
	}
	problem = hakios_rpmh_send_rsc(rsc, hakios_board()->rpmh.tcs_offset, address, data, count);
	if (locking) {
		hakios_rpmh_unlock();
	}
	if (problem != NULL) {
		say("synaptics: RPMh: %s\n", problem);
	}
	return problem == NULL;
}

static uint32_t io_supply_at, analog_supply_at;

static bool
supply_on(const char *name, uint32_t millivolts, uint32_t *asked)
{
	uint32_t base = rpmh_address(name);
	uint32_t address[3] = { base + VRM_VOLTAGE, base + VRM_ENABLE, base + VRM_MODE };
	uint32_t data[3] = { millivolts, 1, VRM_MODE_LDO_HPM };

	if (base == 0 || (base >> 16 & 0xf) != 4) {
		say("synaptics: no RPMh regulator %s (address 0x%x)\n", name, base);
		return false;
	}
	say("synaptics: regulator %s at 0x%x: %u mV\n", name, base, millivolts);
	*asked = base;
	return rpmh_write(address, data, 3);
}

static void
supply_off(const char *name, uint32_t *asked)
{
	uint32_t address = *asked + VRM_ENABLE, off = 0;

	if (*asked == 0) {
		return;
	}
	*asked = 0;
	say("synaptics: regulator %s: vote withdrawn\n", name);
	(void)rpmh_write(&address, &off, 1);
}

/* ---- I2C by hand -------------------------------------------------------------------------------------- */

#include "i2c_gpio.h"

static struct i2c_gpio i2c_bus;
static const char not_at_rest[] = "the I2C bus is not at rest", not_acknowledged[] = "nobody acknowledged";
static const char *failed = not_acknowledged;
static unsigned refusals_said;
static uint32_t bus_found_cfg[2], bus_found_io[2];
static bool bus_found;

static void
bus_record(void)
{
	if (__atomic_load_n(&bus_found, __ATOMIC_SEQ_CST)) {
		return;
	}
	bus_found_cfg[0] = rd(GPIO_CFG(i2c_bus.sda));
	bus_found_cfg[1] = rd(GPIO_CFG(i2c_bus.scl));
	bus_found_io[0] = rd(GPIO_IO(i2c_bus.sda));
	bus_found_io[1] = rd(GPIO_IO(i2c_bus.scl));
	__atomic_store_n(&bus_found, true, __ATOMIC_SEQ_CST);
}

static void
bus_give_back(void)
{
	for (unsigned i = 0; i < 2; i++) {
		i2c_bus.found_cfg[i] = bus_found_cfg[i];
		i2c_bus.found_io[i] = bus_found_io[i];
	}
	i2c_gpio_give_back(&i2c_bus);
	__atomic_store_n(&on_bus, false, __ATOMIC_SEQ_CST);
}

static bool
bus_take(void)
{
	bus_record();
	__atomic_store_n(&on_bus, true, __ATOMIC_SEQ_CST);
	if (i2c_gpio_take(&i2c_bus)) {
		return true;
	}
	bus_give_back();
	if (refusals_said++ < 4) {
		say("synaptics: the I2C bus is not at rest (gpio%u reads %u, gpio%u reads %u): not touched\n", PIN_SDA,
		    i2c_gpio_level(PIN_SDA), PIN_SCL, i2c_gpio_level(PIN_SCL));
	}
	failed = not_at_rest;
	return false;
}

static bool
regs_read(uint8_t reg, uint8_t *values, unsigned count)
{
	bool answered;

	if (!bus_take()) {
		return false;
	}
	answered = i2c_gpio_read_regs(&i2c_bus, ADDRESS, reg, values, count);
	bus_give_back();
	if (!answered) {
		failed = not_acknowledged;
	}
	return answered;
}

static bool
regs_write(uint8_t reg, const uint8_t *values, unsigned count)
{
	bool answered;

	if (!bus_take()) {
		return false;
	}
	answered = i2c_gpio_write_regs(&i2c_bus, ADDRESS, reg, values, count);
	bus_give_back();
	if (!answered) {
		failed = not_acknowledged;
	}
	return answered;
}

/* ---- RMI4: the function directory and the 2D sensor --------------------------------------------------- */

struct rmi_functions {
	uint8_t f01_query, f01_cmd, f01_ctrl, f01_data;
	uint8_t f12_query, f12_cmd, f12_ctrl, f12_data;
};

static struct rmi_functions rmi;

/* the PDT entries, 6 bytes each from 0x00e9 down: query, command, control, data bases, irq count, function number */
static bool
rmi_scan(struct rmi_functions *r)
{
	memset(r, 0, sizeof(*r));
	for (int pdt = 0x00e9; pdt >= 0x0005; pdt -= 6) {
		uint8_t d[6];

		if (!regs_read((uint8_t)pdt, d, sizeof(d))) {
			return false;
		}
		if (d[5] == 0x01) {
			r->f01_query = d[0];
			r->f01_cmd = d[1];
			r->f01_ctrl = d[2];
			r->f01_data = d[3];
		} else if (d[5] == 0x12) {
			r->f12_query = d[0];
			r->f12_cmd = d[1];
			r->f12_ctrl = d[2];
			r->f12_data = d[3];
		}
		if (r->f01_query != 0 && r->f12_query != 0) {
			return true;
		}
		if (d[5] == 0 && d[0] == 0 && d[1] == 0 && d[2] == 0 && d[3] == 0) {
			break;
		}
	}
	return r->f01_query != 0 && r->f12_query != 0;
}

/* what the 2D function says its largest coordinates are (F12 control 0: four bytes, max_x, max_y little endian) */
static bool
rmi_read_max(uint16_t *max_x, uint16_t *max_y)
{
	uint8_t b[4];

	if (!regs_read(rmi.f12_ctrl, b, sizeof(b))) {
		return false;
	}
	*max_x = (uint16_t)(b[0] | (unsigned)b[1] << 8);
	*max_y = (uint16_t)(b[2] | (unsigned)b[3] << 8);
	return *max_x != 0 && *max_y != 0;
}

/* F01 control 0 normal operation (as OnePlus' driver writes it), F01 data 1 cleared, F01 control 1 = all events */
static bool
rmi_start(void)
{
	uint8_t page = 0, v = 0, irq = 0x7f;

	if (!regs_write(0xff, &page, 1)) {              /* page 0 */
		return false;
	}
	if (!rmi_scan(&rmi)) {
		say("synaptics: no F01/F12 function in the PDT at 0x%02x\n", ADDRESS);
		return false;
	}
	if (!regs_read(rmi.f01_ctrl, &v, 1)) {
		return false;
	}
	v = (uint8_t)((v & 0xf8) | 0x80);
	if (!regs_write(rmi.f01_ctrl, &v, 1)) {
		return false;
	}
	(void)regs_read((uint8_t)(rmi.f01_data + 1), &v, 1);    /* clear any pending interrupt bits */
	return regs_write((uint8_t)(rmi.f01_ctrl + 1), &irq, 1);
}

/* ---- touches ------------------------------------------------------------------------------------------ */

static uint32_t flip, trace;
static uint32_t panel_x, panel_y;
static unsigned contacts = CONTACTS_MAX;
static struct { bool down; uint32_t x, y; } contact[CONTACTS_MAX];
static struct { uint32_t looks, reports, bad, reads_failed, positions; } seen;

static unsigned
fingers_down(void)
{
	unsigned down = 0;

	for (unsigned id = 0; id < CONTACTS_MAX; id++) {
		down += contact[id].down;
	}
	return down;
}

struct syn_frame {
	uint32_t active;
	uint16_t x[CONTACTS_MAX], y[CONTACTS_MAX];
};

static bool
decode_report(const uint8_t *raw, struct syn_frame *f)
{
	f->active = 0;
	for (unsigned i = 0; i < contacts; i++) {
		const uint8_t *b = raw + i * OBJECT_BYTES;
		unsigned x, y;

		if (b[0] == 0) {
			continue;
		}
		if (b[0] == 0xff) {
			return false;
		}
		x = ((unsigned)(b[2] & 0x0f) << 8) | b[1];
		y = ((unsigned)(b[4] & 0x0f) << 8) | b[3];
		if (x > panel_x || y > panel_y) {
			return false;
		}
		f->active |= 1u << i;
		f->x[i] = (uint16_t)x;
		f->y[i] = (uint16_t)y;
	}
	return true;
}

static void
post_frame(const struct syn_frame *f)
{
	for (uint32_t id = 0; id < CONTACTS_MAX; id++) {
		uint32_t x, y;

		if (!(f->active & (1u << id))) {
			if (contact[id].down) {
				hakios_touch_post(HAKIOS_TOUCH_UP, id, contact[id].x, contact[id].y);
				contact[id].down = false;
			}
			continue;
		}
		x = (uint32_t)f->x[id] * 65535 / panel_x;
		y = (uint32_t)f->y[id] * 65535 / panel_y;
		if (flip & 1) {
			x = 65535 - x;
		}
		if (flip & 2) {
			y = 65535 - y;
		}
		if (!contact[id].down) {
			if (trace && seen.positions < 40) {
				say("synaptics: finger %u down at %u, %u (of %u x %u)\n", id, f->x[id], f->y[id], panel_x, panel_y);
			}
			hakios_touch_post(HAKIOS_TOUCH_DOWN, id, x, y);
		} else if (contact[id].x != x || contact[id].y != y) {
			hakios_touch_post(HAKIOS_TOUCH_MOVE, id, x, y);
		}
		contact[id].down = true;
		contact[id].x = x;
		contact[id].y = y;
		seen.positions++;
	}
}

static void
release(void)
{
	const struct syn_frame nobody = { 0 };

	post_frame(&nobody);
}

static bool
read_report(uint8_t *raw)
{
	if (!regs_read(rmi.f12_data, raw, contacts * OBJECT_BYTES)) {
		return false;
	}
	/* reading F01 data acknowledges the report so the interrupt line goes high again */
	{
		uint8_t status[2];
		(void)regs_read(rmi.f01_data, status, sizeof(status));
	}
	return true;
}

/* ---- the chip: power, reset, identity ----------------------------------------------------------------- */

#define KEPT_PINS               3
static unsigned pin_number[KEPT_PINS];
static uint32_t pin_found_cfg[KEPT_PINS], pin_found_io[KEPT_PINS];
static unsigned pins_kept;
static bool powered;

static void
pins_record(void)
{
	pins_kept = 0;
	pin_number[pins_kept++] = PIN_RESET;
	pin_number[pins_kept++] = PIN_INT;
	if (HAS_AVDD) {
		pin_number[pins_kept++] = PIN_AVDD;
	}
	for (unsigned i = 0; i < pins_kept; i++) {
		pin_found_cfg[i] = rd(GPIO_CFG(pin_number[i]));
		pin_found_io[i] = rd(GPIO_IO(pin_number[i]));
	}
	__atomic_store_n(&powered, true, __ATOMIC_SEQ_CST);
}

static void
power_off(void)
{
	if (!__atomic_load_n(&powered, __ATOMIC_SEQ_CST)) {
		return;
	}
	gpio_output(PIN_RESET, false, PULL_NONE, 2);
	if (WIRED->analog_supply != NULL) {
		supply_off(WIRED->analog_supply, &analog_supply_at);
	}
	if (WIRED->io_supply != NULL) {
		supply_off(WIRED->io_supply, &io_supply_at);
	}
	for (unsigned i = 0; i < pins_kept; i++) {
		if (pin_number[i] != PIN_RESET) {
			wr(GPIO_IO(pin_number[i]), pin_found_io[i] & 2);
		}
		wr(GPIO_CFG(pin_number[i]), pin_found_cfg[i]);
	}
	__atomic_store_n(&powered, false, __ATOMIC_SEQ_CST);
	say("synaptics: powered off: in reset, what was switched on for it off again, the pins as found\n");
}

static void
reset_pulse(void)
{
	gpio_set(PIN_RESET, false);
	wait_ms(RESET_LOW_MS);
	gpio_set(PIN_RESET, true);
	wait_ms(RESET_WAIT_MS);
}

static bool
identify(unsigned tries)
{
	uint16_t max_x = 0, max_y = 0;
	uint8_t boot = 0;
	bool answered = false;

	for (unsigned attempt = 0; attempt < tries && !answered && !__atomic_load_n(&leaving, __ATOMIC_SEQ_CST); attempt++) {
		if (attempt != 0) {
			wait_ms(IDENTITY_GAP_MS);
		}
		answered = rmi_start() && rmi_read_max(&max_x, &max_y);
		if (!answered && !__atomic_load_n(&leaving, __ATOMIC_SEQ_CST)) {
			uint8_t page = 0;

			rmi_scan(&rmi);
			(void)regs_write(0xff, &page, 1);
		}
	}
	if (!answered) {
		if (failed == not_at_rest) {
			say("synaptics: nothing read at 0x%02x: %s\n", ADDRESS, failed);
		} else {
			say("synaptics: nobody answers at 0x%02x: not powered, held in reset, or not there\n", ADDRESS);
		}
		return false;
	}
	(void)regs_read(rmi.f01_data, &boot, 1);
	say("synaptics: F01 q%02x c%02x k%02x d%02x, F12 q%02x c%02x k%02x d%02x, max %u x %u, F01 state %02x%s\n",
	    rmi.f01_query, rmi.f01_cmd, rmi.f01_ctrl, rmi.f01_data, rmi.f12_query, rmi.f12_cmd, rmi.f12_ctrl, rmi.f12_data,
	    max_x, max_y, boot, (boot & 0x40) ? " (BOOTLOADER MODE)" : "");
	if (boot & 0x40) {
		return false;
	}
	if (max_x != panel_x || max_y != panel_y) {
		say("synaptics: the chip reports %u x %u, the board file says %u x %u\n", max_x, max_y, panel_x, panel_y);
	}
	return true;
}

static uint32_t steps = 5;

enum bring_up { READY, NO_CHIP, STEPS_MADE };

static enum bring_up
bring_up(void)
{
	show_pins();
	if (steps < 2) {
		return STEPS_MADE;
	}
	say("synaptics: step 2: the chip held in reset, its supplies switched on (I/O %s, analog %s%s)\n",
	    WIRED->io_supply != NULL ? WIRED->io_supply : "not ours to switch",
	    WIRED->analog_supply != NULL ? WIRED->analog_supply : HAS_AVDD ? "behind its pin" : "not ours to switch",
	    WIRED->analog_supply != NULL && HAS_AVDD ? " and its pin" : "");
	pins_record();
	gpio_output(PIN_RESET, false, PULL_NONE, 2);
	gpio_configure(PIN_INT, 0, PULL_UP, 2, false);
	wait_ms(1);
	if (WIRED->io_supply != NULL && !supply_on(WIRED->io_supply, IO_MILLIVOLTS, &io_supply_at)) {
		return NO_CHIP;
	}
	if (WIRED->analog_supply != NULL && !supply_on(WIRED->analog_supply, WIRED->analog_mv, &analog_supply_at)) {
		return NO_CHIP;
	}
	if (HAS_AVDD) {
		gpio_output(PIN_AVDD, true, PULL_NONE, 2);
	}
	wait_ms(SUPPLY_SETTLE_MS);
	if (steps < 3) {
		return STEPS_MADE;
	}
	say("synaptics: step 3: reset let go after %u ms, the chip given %u ms\n", RESET_LOW_MS, RESET_WAIT_MS);
	reset_pulse();
	if (steps < 4) {
		return STEPS_MADE;
	}
	say("synaptics: step 4: the PDT and the 2D sensor's registers on the I2C bus (gpio%u, gpio%u)\n", PIN_SDA, PIN_SCL);
	if (!identify(IDENTITY_TRIES)) {
		return NO_CHIP;
	}
	return steps < 5 ? STEPS_MADE : READY;
}

/* ---- thread ------------------------------------------------------------------------------------------- */

static bool looking_only;

static bool
begin(void)
{
	__atomic_store_n(&busy, true, __ATOMIC_SEQ_CST);
	if (__atomic_load_n(&leaving, __ATOMIC_SEQ_CST)) {
		__atomic_store_n(&busy, false, __ATOMIC_SEQ_CST);
		return false;
	}
	return true;
}

static void
done(void)
{
	__atomic_store_n(&busy, false, __ATOMIC_SEQ_CST);
}

static struct { unsigned failures, resets; uint64_t last_good_us, last_failure_us; } trouble;

static void
heard(uint64_t now)
{
	trouble.failures = 0;
	trouble.last_good_us = now;
	if (trouble.resets != 0 && now - trouble.last_failure_us >= TROUBLE_FORGOTTEN_US) {
		trouble.resets = 0;
	}
}

static bool
poll_once(unsigned tick)
{
	uint8_t raw[REPORT_BYTES];
	struct syn_frame frame;
	bool pending = !gpio_get(PIN_INT), down = fingers_down() != 0;
	uint64_t now;
	bool got;

	if (!pending && !down && tick % IDLE_LOOKS != 0) {
		return true;
	}
	seen.looks++;
	got = read_report(raw);
	now = now_us();
	if (got && decode_report(raw, &frame)) {
		heard(now);
		seen.reports++;
		post_frame(&frame);
	} else {
		seen.bad++;
		seen.reads_failed += !got;
		trouble.last_failure_us = now;
		if (seen.bad <= 4) {
			if (got) {
				say("synaptics: a report that cannot be one: %02x %02x %02x %02x %02x %02x %02x %02x\n", raw[0], raw[1],
				    raw[2], raw[3], raw[4], raw[5], raw[6], raw[7]);
			} else {
				say("synaptics: a report not read: %s\n", failed);
			}
		}
		if (down && now - trouble.last_good_us >= LIFT_US) {
			say("synaptics: nothing believable for %u ms with a finger down: lifted\n",
			    (unsigned)((now - trouble.last_good_us) / 1000));
			release();
		}
		if (++trouble.failures >= TROUBLE_LOOKS) {
			release();
			say("synaptics: %u looks in a row without a report (%u reads failed in all); resets made for that before: %u of %u\n",
			    trouble.failures, seen.reads_failed, trouble.resets, TROUBLE_RESETS);
			if (trouble.resets++ >= TROUBLE_RESETS) {
				return false;
			}
			reset_pulse();
			if (!identify(IDENTITY_TRIES)) {
				return false;
			}
			trouble.failures = 0;
		}
	}
	if (tick % (60 * 1000 / POLL_MS) == 0) {
		say("synaptics: so far %u reports in %u looks (%u without one, %u reads failed), %u positions; the interrupt line reads %s\n",
		    seen.reports, seen.looks, seen.bad, seen.reads_failed, seen.positions, gpio_get(PIN_INT) ? "high" : "low");
	}
	return true;
}

static void
look(void)
{
	struct rmi_functions r;
	uint16_t max_x = 0, max_y = 0;

	say("synaptics: touchscreen=-1: looking only\n");
	show_pins();
	if (rmi_scan(&r)) {
		say("synaptics: the chip answers: F01 q%02x c%02x k%02x d%02x, F12 q%02x c%02x k%02x d%02x\n",
		    r.f01_query, r.f01_cmd, r.f01_ctrl, r.f01_data, r.f12_query, r.f12_cmd, r.f12_ctrl, r.f12_data);
		rmi = r;
		if (rmi_read_max(&max_x, &max_y)) {
			say("synaptics: F12 reports largest coordinates %u x %u\n", max_x, max_y);
		}
	} else {
		say("synaptics: no PDT read at 0x%02x: %s (the chip not powered, in reset, or not there)\n", ADDRESS, failed);
	}
	say("synaptics: touchscreen=-1: nothing powered, configured or written\n");
}

static void
synaptics_thread(__unused void *parameter, __unused wait_result_t result)
{
	bool supplied = WIRED->io_supply != NULL || WIRED->analog_supply != NULL;
	enum bring_up made;

	tlmm = ml_io_map(TLMM_PHYS, TLMM_SIZE);
	if (tlmm == 0) {
		say("synaptics: the pins could not be mapped\n");
		thread_terminate(current_thread());
		return;
	}
	if (looking_only) {
		if (begin()) {
			look();
			done();
		}
		thread_terminate(current_thread());
		return;
	}
	if (supplied) {
		rsc = ml_io_map(RSC_PHYS, RSC_SIZE);
		cmd_db = ml_io_map_wcomb(CMD_DB_PHYS, CMD_DB_SIZE);
	}
	if (!begin()) {
		thread_terminate(current_thread());
		return;
	}
	if (supplied && (rsc == 0 || cmd_db == 0)) {
		say("synaptics: RPMh or its command database could not be mapped\n");
		made = NO_CHIP;
	} else {
		made = bring_up();
	}
	if (made != READY) {
		if (made == STEPS_MADE) {
			say("synaptics: stopping here (synaptics_steps=%u)\n", steps);
		} else {
			say("synaptics: touch screen unavailable\n");
		}
		power_off();
		done();
		thread_terminate(current_thread());
		return;
	}
	done();
	say("synaptics: step 5: touch screen ready, %u x %u, %u fingers; the interrupt line (gpio%u) is looked at every %u ms\n",
	    panel_x, panel_y, contacts, PIN_INT, POLL_MS);
	trouble.last_good_us = now_us();
	for (unsigned tick = 1; begin(); tick++) {
		if (!poll_once(tick)) {
			release();
			say("synaptics: stopped: the chip does not come back\n");
			power_off();
			done();
			break;
		}
		done();
		wait_ms(POLL_MS);
	}
	thread_terminate(current_thread());
}

void
hakios_synaptics_init(void)
{
	const struct hakios_board *b = hakios_board();
	int32_t enabled = 0;
	thread_t thread;

	if (!PE_parse_boot_argn("touchscreen", &enabled, sizeof(enabled)) || !enabled) {
		return;
	}
	looking_only = enabled == -1;
	if (b == NULL || b->pins.tlmm == 0) {
		say("synaptics: disabled: the SoC file does not say where the pins are (pins { })\n");
		return;
	}
	if (WIRED->sda == WIRED->scl || WIRED->address == 0 || WIRED->interrupt == WIRED->reset) {
		say("synaptics: disabled: the board file does not say how the controller is wired (touch-i2c { })\n");
		return;
	}
	if ((WIRED->io_supply != NULL || WIRED->analog_supply != NULL) && (b->rpmh.cmd_db == 0 || b->rpmh.rsc == 0)) {
		say("synaptics: disabled: touch-i2c { } names a supply, and the SoC file does not say where RPMh is (rpmh { })\n");
		return;
	}
	if (WIRED->analog_supply != NULL && WIRED->analog_mv == 0) {
		say("synaptics: disabled: touch-i2c { } names an analog supply without its voltage (analog-millivolts)\n");
		return;
	}
	contacts = WIRED->contacts;
	panel_x = WIRED->max_x;
	panel_y = WIRED->max_y;
	if (contacts == 0 || contacts > CONTACTS_MAX || panel_x == 0 || panel_y == 0 || panel_x > COORDINATE_MAX ||
	    panel_y > COORDINATE_MAX) {
		say("synaptics: disabled: touch-i2c { } contacts %u and coordinates %u x %u: 1 to %u fingers and 1 to %u coordinates\n",
		    contacts, panel_x, panel_y, CONTACTS_MAX, COORDINATE_MAX);
		return;
	}
	i2c_bus.sda = PIN_SDA;
	i2c_bus.scl = PIN_SCL;
	PE_parse_boot_argn("touch_flip", &flip, sizeof(flip));
	PE_parse_boot_argn("synaptics_trace", &trace, sizeof(trace));
	PE_parse_boot_argn("synaptics_steps", &steps, sizeof(steps));
	if (steps == 0) {
		say("synaptics: synaptics_steps=0: nothing is done\n");
		return;
	}
	__atomic_store_n(&started, true, __ATOMIC_SEQ_CST);
	if (kernel_thread_start(synaptics_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	} else {
		__atomic_store_n(&started, false, __ATOMIC_SEQ_CST);
		say("synaptics: cannot start the touch screen's thread\n");
	}
}

void
hakios_synaptics_quiesce(void)
{
	unsigned clocks = 0;

	if (!__atomic_load_n(&started, __ATOMIC_SEQ_CST)) {
		return;
	}
	__atomic_store_n(&leaving, true, __ATOMIC_SEQ_CST);
	for (unsigned i = 0; i < 100 && __atomic_load_n(&busy, __ATOMIC_SEQ_CST); i++) {
		spin_us(1000);
	}
	if (tlmm == 0) {
		return;
	}
	if (__atomic_load_n(&on_bus, __ATOMIC_SEQ_CST)) {
		i2c_gpio_stop(&i2c_bus);
		bus_give_back();
		if (!i2c_gpio_level(PIN_SDA) || !i2c_gpio_level(PIN_SCL)) {
			bool came_back = i2c_gpio_unwedge(&i2c_bus, &clocks);

			bus_give_back();
			if (came_back) {
				say("synaptics: at the run's end: a transfer cut off: the bus came back after %u clocks\n", clocks);
			} else {
				say("synaptics: at the run's end: a transfer cut off: THE I2C BUS IS NOT AT REST (gpio%u reads %u, gpio%u reads %u)\n",
				    PIN_SDA, i2c_gpio_level(PIN_SDA), PIN_SCL, i2c_gpio_level(PIN_SCL));
			}
		} else {
			say("synaptics: at the run's end: a transfer cut off: ended, the bus at rest\n");
		}
	}
	if (__atomic_load_n(&powered, __ATOMIC_SEQ_CST)) {
		say("synaptics: at the run's end: %u reports in %u looks\n", seen.reports, seen.looks);
	}
	power_off();
}
