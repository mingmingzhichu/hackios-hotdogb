/*
 * The Nabu integrated WLAN path (WCN3990 over MPSS) uses PAS, SMP2P, GLINK and QRTR.
 * On Nabu, wifi=1 runs wcn3990_step=18, through WLFW and an SNOC control probe.
 *
 * The modem ("MPSS", Android's "modem") is a Hexagon of its own inside the SoC, exactly as the
 * Wi-Fi's and the audio's are (hakios_wifi.c, hakios_adsp.c): it stays in reset until somebody
 * loads its signed image -- modem.mdt and modem.b00 to modem.b29 from /vendor/firmware_mnt/image
 * of its Android, 85 MB, in the system image under /fw (MODEM=1 SYSTEM=1 userland/build.sh, from
 * fw-modem/) -- into the 246 MB reserved for it and asks TrustZone to authenticate and start it.
 * From there everything is conversation through the shared memory: SMP2P for "up", "given up",
 * "stopped"; GLINK for channels; QRTR on the channel "IPCRTR" for the modem's services, which
 * speak QMI (bsd/dev/board/qmi.c knows the protocol).
 *
 * The way is the modem's, which is the Wi-Fi DSP's: hakios_adsp.c's comments say why each
 * thing is done so; this file is that one with the modem's numbers (dt: qcom,mss@4080000,
 * qcom,smp2p-modem, qcom,glink/modem, reserved-memory mpss@8b800000):
 *   - processor 1 in the shared memory; its SMP2P items 435 (its) and 428 (ours); its last words
 *     in item 421; GLINK's three items in our partition with it
 *   - its doorbells are IPCC client 2 (MPSS): signal 0 GLINK, signal 2 SMP2P
 *   - TrustZone knows it as image 4; its memory is 0x8b800000, 246 MB, of which the image takes
 *     the first 85 (TrustZone is told of all of it: the modem uses the rest)
 *   - its rails are CX and MSS (cx.lvl and mss.lvl), asked for at level 384 while it boots
 *   - the always-on processor is told of it as "modem"
 *   - the channel is IPCRTR only; the modem's others (DS, DATA*, glink_ssr) are left unanswered
 *   - the ports of QRTR are the Wi-Fi driver's (sys/board/qrtr.h): what the NAS client needs
 * The modem and the Wi-Fi DSP may run at the same time: the mailbox to the always-on
 * processor and the lock for allocating in the shared memory are shared, each behind a lock.
 *
 * Boot-arg wcn3990_step=N performs steps 1 to N and stops; wifi=0 skips them.
 *
 *   1  reads   the shared memory: our partition with the modem, its items, whether it has run
 *   2  reads   the firmware on the root (or in the small image): is it whole, does it fit
 *   3  writes  the always-on processor's mailbox open, unless it is
 *   4  asks    TrustZone to take the image's header (image 4) and where the image will be; a
 *              modem that a kernel before this one left running is asked to stop and shut down first
 *   5  writes  the image into the modem's memory, and reads it back
 *   6  writes  our SMP2P item (428) into the shared memory, and our two marks of GLINK to zero
 *   7  asks    RPMh for the modem's rails, writes "modem: on" to the always-on processor, asks
 *              TrustZone to authenticate and start the modem, and watches for its first words
 *   8  reads   GLINK's queues
 *   9  writes  our side of GLINK: the versions, the channel "IPCRTR" opened both ways, our intents;
 *              from here a thread of ours listens to the modem
 *  10  talks   QRTR on that channel: hello both ways, and the services the modem tells of
 *
 * What is started is stopped: when the steps are over, and on a panic's way back to the loader.
 * More boot-args: modem_wait=S (step 7's watch, default 10), modem_listen=S (step 10, default 3),
 * modem_again=1.
 *
 * Nothing here writes a clock or changes a pin. One request goes to RPMh (the two rails), as
 * Linux's remoteproc makes it; the SIM is not touched, no call is made, no data session opened.
 */
#include <kern/clock.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <os/atomic_private.h>
#include <mach/mach_types.h>
#include <mach/vm_param.h>
#include <vm/memory_types.h>
#include <pexpert/device_tree.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/kauth.h>
#include <sys/stat.h>
#include <sys/random.h>
#include <sys/systm.h>
#include <sys/vnode.h>
#include <sys/vnode_internal.h>
#include <vm/vm_kern.h>
#include <vm/vm_kern_xnu.h>
#include <sys/board/input.h>
#include "board.h"
#include "display_power.h"
#include <sys/board/net.h>
#include <sys/board/sta.h>
#define HAKIOS_QMI_NO_KERNEL_CONNECT
#include <sys/board/qmi.h>
#include <sys/board/qrtr.h>
#include "qrtr_frame.h"
#include <sys/sysctl.h>

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern vm_offset_t ml_io_map_unmappable(vm_offset_t phys_addr, vm_size_t size, unsigned int flags);
extern void ml_io_unmap(vm_offset_t addr, vm_size_t sz);
extern uint64_t kvtophys(vm_offset_t va);
extern void loader_return(void);
extern kern_return_t thread_terminate(thread_t thread);
extern dev_t mdevlookup(int devid);
extern int mdevgetkernelrange(dev_t dev, vm_offset_t *base, uint64_t *size);
extern void FlushPoC_DcacheRegion(vm_offset_t va, size_t length);

/* What the Wi-Fi's DSP and this one both use (hakios_wifi.c). */
extern lck_mtx_t hakios_aop_mailbox_lock;
extern lck_mtx_t hakios_smem_alloc_lock;
extern lck_mtx_t hakios_rsc_lock;

static LCK_GRP_DECLARE(mpss_lock_group, "hakios-mpss");

/* the modem's file systems, served from here (rmtfs, below) */
static bool rmtfs_buffer_make(void);
static bool rmtfs_share(bool in);
static bool rmtfs_release(void);
static void rmtfs_discard(void);
static bool rmtfs_start(void);
static void rmtfs_stop(void);

#define STEPS                   10

#define WCN3990_FW_DIR          "/wcn3990-fw"
static const char *const wcn3990_fw_dirs[] = { WCN3990_FW_DIR, "/fw", "/hakios/fw", "/private/preboot/fw" };
static const char *wcn3990_fw_root;

static uint32_t last_step, pause_ms = 2200, listen_seconds = 3;
static uint32_t step;
static uint32_t new_from;
static char last_write[96] = "nothing written";
static bool leaving;

/*
 * Every line goes to the log the loader reads from another core as well (as in hakios_wifi.c);
 * with modem=1 only the few that say how it went (tell()), the rest to the kernel's own log.
 */
extern void loader_log_putc(char c);

static LCK_MTX_DECLARE(say_lock, &mpss_lock_group);
static bool quiet;

static void
say_line(const char *line, bool aloud)
{
	if (leaving) {
		for (const char *c = line; *c != 0; c++) {
			loader_log_putc(*c);
		}
		return;
	}
	lck_mtx_lock(&say_lock);
	if (!quiet || aloud) {
		for (const char *c = line; *c != 0; c++) {
			loader_log_putc(*c);
		}
	}
	printf("%s", line);
	lck_mtx_unlock(&say_lock);
}

static int say(const char *format, ...) __printflike(1, 2);
static int tell(const char *format, ...) __printflike(1, 2);

static int
say(const char *format, ...)
{
	char line[400];
	va_list list;
	int length;

	va_start(list, format);
	length = vsnprintf(line, sizeof(line), format, list);
	va_end(list);
	say_line(line, false);
	return length;
}

static int
tell(const char *format, ...)
{
	char line[400];
	va_list list;
	int length;

	va_start(list, format);
	length = vsnprintf(line, sizeof(line), format, list);
	va_end(list);
	say_line(line, true);
	return length;
}

int
wcn3990_wifi_tell(const char *format, ...)
{
	char line[400];
	va_list list;
	int length;

	va_start(list, format);
	length = vsnprintf(line, sizeof(line), format, list);
	va_end(list);
	say_line(line, true);
	return length;
}

bool wcn3990_wifi_radio_address(uint8_t *address);

bool
wcn3990_wifi_radio_address(uint8_t *address)
{
	char text[32] = "";
	uint8_t bytes[6];
	unsigned count = 0, digits = 0, value = 0;
	bool good;

	if (!PE_parse_boot_arg_str("wifi_mac", text, sizeof(text)) || text[0] == 0) {
		tell("WCN3990: no wifi_mac boot-arg provided\n");
		return false;
	}
	good = true;
	for (const char *c = text;; c++) {
		int digit = *c >= '0' && *c <= '9' ? *c - '0' : *c >= 'a' && *c <= 'f' ? *c - 'a' + 10 : *c >= 'A' && *c <= 'F' ?
		    *c - 'A' + 10 : -1;

		if (digit >= 0 && digits < 2) {
			value = value << 4 | (unsigned)digit;
			digits++;
		} else if ((*c == ':' || *c == 0) && digits != 0 && count < 6) {
			bytes[count++] = (uint8_t)value;
			digits = value = 0;
		} else {
			good = false;
		}
		if (*c == 0 || !good) {
			break;
		}
	}
	good = good && count == 6 && !(bytes[0] & 1) && (bytes[0] | bytes[1] | bytes[2] | bytes[3] | bytes[4] | bytes[5]) != 0;
	tell("WCN3990: wifi_mac given (%lu chars), %s\n",
	    (unsigned long)strlen(text), good ? "valid station address" : "invalid station address");
	if (good) {
		memcpy(address, bytes, sizeof(bytes));
	}
	return good;
}
#define printf say

#include "time.h"

/* Until every write to memory so far has been carried out. */
static void
settle(void)
{
	__asm__ volatile ("dsb sy" ::: "memory");
}

static bool
option(const char *name)
{
	uint32_t value = 0;

	return PE_parse_boot_argn(name, &value, sizeof(value)) && value != 0;
}

/* ---- register access (as in hakios_wifi.c) ------------------------------------------------------- */

static uint32_t __attribute__((noinline))
rd(vm_offset_t address)
{
	uint32_t value;

	__asm__ volatile ("ldr %w0, [%1]" : "=r" (value) : "r" (address) : "memory");
	return value;
}

static void __attribute__((noinline))
wr(vm_offset_t address, uint32_t value)
{
	__asm__ volatile ("str %w0, [%1]" : : "r" (value), "r" (address) : "memory");
}

struct block {
	const char *name;
	uint32_t phys, size;
	vm_offset_t base;
};

static void
need(struct block *b)
{
	if (b->base == 0) {
		b->base = ml_io_map(b->phys, b->size);
	}
}

/* Time for the loader to note what has just been said, where it is not yet known to be harmless. */
static void
hold(void)
{
	if (step >= new_from && pause_ms && !leaving) {
		sleep_ms(pause_ms);
	}
}

static void
announce(const char *what)
{
	printf("mpss: step %u: %s\n", step, what);
	hold();
}

static uint32_t
get(struct block *b, const char *name, uint32_t offset)
{
	uint32_t value;

	need(b);
	value = rd(b->base + offset);
	printf("mpss: %u: %s %s (%#x) = %#x\n", step, b->name, name, b->phys + offset, value);
	return value;
}

static void
put(struct block *b, const char *name, uint32_t offset, uint32_t value)
{
	need(b);
	printf("mpss: %u: about to write %s %s at %#x: %#x\n", step, b->name, name, b->phys + offset, value);
	snprintf(last_write, sizeof(last_write), "step %u wrote %#x to %s %s at %#x", step, value, b->name, name, b->phys + offset);
	wr(b->base + offset, value);
}

/* ---- the shared memory (hakios_wifi.c, step 1) --------------------------------------------------- */

#define SMEM_PHYS_DEFAULT       0x80900000u
static uint32_t smem_phys = SMEM_PHYS_DEFAULT;
#define SMEM_SIZE               0x00200000u
#define SMEM_US                 0
#define SMEM_MPSS               1
#define SMEM_GLOBAL             0xfffe
#define SMEM_CANARY             0xa5a5

struct smem_table_entry {
	uint32_t offset, size, flags;
	uint16_t host0, host1;
	uint32_t cacheline, reserved[7];
};
struct smem_table {
	uint8_t magic[4];
	uint32_t version, count, reserved[5];
};
struct smem_partition {
	uint8_t magic[4];
	uint16_t host0, host1;
	uint32_t size, free_uncached, free_cached, reserved[3];
};
struct smem_entry {
	uint16_t canary, item;
	uint32_t size;
	uint16_t padding_data, padding_header;
	uint32_t reserved;
};
struct smem_item {
	uint32_t item, offset, size;
};

/*
 * The DSP's items (dt: qcom,smem of qcom,smp2p-modem, <435 428>: the item the DSP writes first, then
 * ours -- the Wi-Fi's <617 616> are in the same order; taken the other way round, the DSP made
 * our item its own and never said "up" --, and qcom,smem-id of qcom,mss@4080000).
 */
#define ITEM_SMP2P_OURS         428
#define ITEM_SMP2P_THEIRS       435
#define ITEM_CRASH_REASON       421

static const volatile uint8_t *smem;

static bool
smem_peek(uint64_t offset, void *to, uint32_t size)
{
	if (smem == NULL) {
		smem = (const volatile uint8_t *)ml_io_map_unmappable(smem_phys, SMEM_SIZE, VM_WIMG_WCOMB);
	}
	if (smem == NULL || offset + size > SMEM_SIZE) {
		return false;
	}
	for (uint32_t i = 0; i < size; i++) {
		((uint8_t *)to)[i] = smem[offset + i];
	}
	return true;
}

static void
smem_poke(uint32_t offset, uint32_t value)
{
	wr((vm_offset_t)smem + offset, value);
}

static uint32_t
smem_word(uint32_t offset)
{
	return rd((vm_offset_t)smem + offset);
}

static uint32_t
smem_partition(uint16_t one, uint16_t other, uint32_t *cacheline, uint32_t *size)
{
	struct smem_table table;
	struct smem_table_entry entry;
	struct smem_partition header;

	if (!smem_peek(SMEM_SIZE - 0x1000, &table, sizeof(table)) || memcmp(table.magic, "$TOC", 4) != 0 || table.version != 1 ||
	    table.count > 64) {
		return 0;
	}
	for (uint32_t i = 0; i < table.count; i++) {
		if (!smem_peek(SMEM_SIZE - 0x1000 + sizeof(table) + i * sizeof(entry), &entry, sizeof(entry)) || entry.offset == 0 ||
		    entry.size == 0) {
			continue;
		}
		if (!((entry.host0 == one && entry.host1 == other) || (entry.host0 == other && entry.host1 == one))) {
			continue;
		}
		if ((uint64_t)entry.offset + entry.size > SMEM_SIZE - 0x1000 || !smem_peek(entry.offset, &header, sizeof(header)) ||
		    memcmp(header.magic, "$PRT", 4) != 0 || header.size != entry.size) {
			return 0;
		}
		*cacheline = entry.cacheline;
		*size = entry.size;
		return entry.offset;
	}
	return 0;
}

static unsigned
smem_items(uint32_t partition, uint32_t cacheline, int wanted, struct smem_item *found, unsigned max)
{
	struct smem_partition header;
	struct smem_entry entry;
	uint32_t at, step_back;
	unsigned count = 0;

	if (partition == 0 || !smem_peek(partition, &header, sizeof(header)) || header.free_uncached > header.size ||
	    header.free_cached > header.size) {
		return 0;
	}
	for (at = sizeof(header); at + sizeof(entry) <= header.free_uncached;) {
		if (!smem_peek(partition + at, &entry, sizeof(entry)) || entry.canary != SMEM_CANARY || entry.size > header.size) {
			break;
		}
		if (wanted < 0 || entry.item == wanted) {
			if (count < max) {
				found[count] = (struct smem_item){ entry.item, partition + at + sizeof(entry) + entry.padding_header,
				    entry.size - entry.padding_data };
			}
			count++;
			if (wanted >= 0) {
				return count;
			}
		}
		at += sizeof(entry) + entry.padding_header + entry.size;
	}
	if (cacheline == 0 || (cacheline & (cacheline - 1))) {
		return count;
	}
	step_back = ((uint32_t)sizeof(entry) + cacheline - 1) & ~(cacheline - 1);
	for (at = header.size - step_back; at > header.free_cached && at < header.size;) {
		if (!smem_peek(partition + at, &entry, sizeof(entry)) || entry.canary != SMEM_CANARY || entry.size > at) {
			break;
		}
		if (wanted < 0 || entry.item == wanted) {
			if (count < max) {
				found[count] = (struct smem_item){ entry.item, partition + at - entry.size,
				    entry.size - entry.padding_data };
			}
			count++;
			if (wanted >= 0) {
				return count;
			}
		}
		if (entry.size + step_back > at) {
			break;
		}
		at -= entry.size + step_back;
	}
	return count;
}

/* An item the DSP and we share: in the partition of the two, or else in the global one. Where it is; 0: nowhere. */
static uint32_t
smem_item(uint16_t item, uint32_t *size)
{
	static const uint16_t hosts[2][2] = { { SMEM_US, SMEM_MPSS }, { SMEM_GLOBAL, SMEM_GLOBAL } };
	struct smem_item found;

	for (unsigned h = 0; h < 2; h++) {
		uint32_t cacheline = 0, partition_size = 0;
		uint32_t partition = smem_partition(hosts[h][0], hosts[h][1], &cacheline, &partition_size);
		if (smem_items(partition, cacheline, item, &found, 1) != 0) {
			*size = found.size;
			return found.offset;
		}
	}
	return 0;
}

static void
show_partition(void)
{
	static struct smem_item found[256];
	struct smem_partition header;
	uint32_t cacheline = 0, size = 0, partition = smem_partition(SMEM_US, SMEM_MPSS, &cacheline, &size);
	unsigned count;
	char line[320];

	if (partition == 0 || !smem_peek(partition, &header, sizeof(header))) {
		printf("mpss: %u: there is no partition for us and the modem (0 and 1)\n", step);
		return;
	}
	count = smem_items(partition, cacheline, -1, found, 256);
	printf("mpss: %u: the partition for us and the modem (0 and 1): at %#x, %#x bytes, of which %#x free; %u items\n", step,
	    smem_phys + partition, size, header.free_cached - header.free_uncached, count);
	for (unsigned i = 0; i < count && i < 256;) {
		int at = 0;

		for (unsigned n = 0; n < 12 && i < count && i < 256; n++, i++) {
			at += snprintf(line + at, sizeof(line) - (size_t)at, " %u (%u)", found[i].item, found[i].size);
		}
		printf("mpss: %u:   items (bytes):%s\n", step, line);
	}
}

/* ---- SMP2P ---------------------------------------------------------------------------------------- */

struct smp2p {
	uint32_t magic;
	uint32_t version;
	uint16_t local, remote, total, valid;
	uint32_t flags;
	struct {
		char name[16];
		uint32_t value;
	} entry[16];
};
#define SMP2P_MAGIC             0x504d5324
#define SMP2P_VERSION           1
#define SMP2P_RESTART_ACKS      1u
#define SMP2P_RESTART_DONE      (1u << 0)
#define SMP2P_RESTART_ACK       (1u << 1)
#define SMP2P_AT_VERSION        4
#define SMP2P_AT_PROCESSORS     8
#define SMP2P_AT_COUNTS         12
#define SMP2P_AT_FLAGS          16
#define SMP2P_AT_NAME(i)        (20 + 20 * (i))
#define SMP2P_AT_VALUE(i)       (36 + 20 * (i))

/* The bits of the DSP's entry "slave-kernel" (dt: the interrupts of qcom,lpass@3700000). */
#define DSP_FATAL               (1u << 0)
#define DSP_READY               (1u << 1)
#define DSP_HANDOVER            (1u << 2)
#define DSP_STOP_ACK            (1u << 3)
#define DSP_SHUTDOWN_ACK        (1u << 7)

/* Our entry (dt: the child "master-kernel" of qcom,smp2p-adsp; "qcom,force-stop" of qcom,lpass@3700000). */
#define OUR_ENTRY_STOP          "master-kernel"
#define DSP_STOP                (1u << 0)

static bool
dsp_words(struct smp2p *words)
{
	static uint32_t at;
	uint32_t size = 0;

	if (at == 0) {
		at = smem_item(ITEM_SMP2P_THEIRS, &size);
		if (at == 0 || size < sizeof(*words)) {
			at = 0;
			return false;
		}
	}
	return smem_peek(at, words, sizeof(*words)) && words->magic == SMP2P_MAGIC;
}

static int
smp2p_entry(const struct smp2p *words, const char *name)
{
	for (unsigned i = 0; i < words->valid && i < 16; i++) {
		if (strncmp(words->entry[i].name, name, sizeof(words->entry[i].name)) == 0) {
			return (int)i;
		}
	}
	return -1;
}

static uint32_t
dsp_state(const struct smp2p *words)
{
	int entry = smp2p_entry(words, "slave-kernel");

	return entry < 0 ? 0 : words->entry[entry].value;
}

static void
show_words(const char *prefix, const struct smp2p *words)
{
	char line[320];
	int at = 0;

	line[0] = 0;
	for (unsigned i = 0; i < words->valid && i < 16 && at < (int)sizeof(line) - 40; i++) {
		at += snprintf(line + at, sizeof(line) - (size_t)at, " %.16s = %#x;", words->entry[i].name, words->entry[i].value);
	}
	printf("mpss: %u: %s: SMP2P version %u, features %#x, from processor %u to %u, flags %#x, %u of %u entries:%s\n", step, prefix,
	    words->version & 0xff, words->version >> 8, words->local, words->remote, words->flags, words->valid, words->total, line);
}

static void
log_crash_reason(const char *context)
{
	char text[257] = { 0 };
	uint32_t size = 0, at = smem_item(ITEM_CRASH_REASON, &size);
	uint32_t length = size < sizeof(text) - 1 ? size : sizeof(text) - 1;

	if (at == 0 || length == 0 || !smem_peek(at, text, length)) {
		tell("mpss: %s: SMEM item %u last words unavailable\n", context, ITEM_CRASH_REASON);
	} else if (text[0] == 0) {
		tell("mpss: %s: SMEM item %u last words empty (%u bytes)\n", context, ITEM_CRASH_REASON, size);
	} else {
		tell("mpss: %s: SMEM item %u last words (%u bytes): \"%s\"\n", context, ITEM_CRASH_REASON, size, text);
	}
}

static void
show_crash_reason(void)
{
	char context[32];

	snprintf(context, sizeof(context), "step %u", step);
	log_crash_reason(context);
}

/* ---- the doorbells, and the mailbox to the always-on processor (hakios_wifi.c, steps 2 and 7) ------ */

#define QMP_MAGIC               0x00
#define QMP_MAGIC_VALUE         0x4d41494c
#define QMP_VERSION             0x04
#define QMP_THEIR_LINK          0x0c
#define QMP_THEIR_LINK_ACK      0x10
#define QMP_THEIR_CHANNEL       0x14
#define QMP_THEIR_CHANNEL_ACK   0x18
#define QMP_OUR_LINK            0x24
#define QMP_OUR_LINK_ACK        0x28
#define QMP_OUR_CHANNEL         0x2c
#define QMP_OUR_CHANNEL_ACK     0x30
#define QMP_OUR_BOX_SIZE        0x34
#define QMP_OUR_BOX             0x38
#define QMP_UP                  0x0000ffffu
#define QMP_DOWN                0xffff0000u
#define QMP_MESSAGE             64

static struct block aoss = { "mailbox", 0x0c300000, 0x400 };

#define IPCC_RECEIVED           0x10
#define IPCC_CLEAR              0x1c
#define IPCC_NOBODY             0xffffffffu
#define IPCC_MPSS              2u              /* dt: mboxes of qcom,smp2p-modem and qcom,glink/modem */
#define IPCC_GLINK              0u
#define IPCC_SMP2P              2u

static struct block ipcc = { "ipcc", 0x00408000, 0x1000 };
static struct block apcs = { "APCS modem doorbell", 0, 4 };

static void
mpss_ring(uint32_t signal)
{
	/* Stock sm8150 GLINK mbox 12 and modem SMP2P syscon bit 14. */
	need(&apcs);
	wr(apcs.base, 1u << (signal == IPCC_GLINK ? 12 : 14));
}

static struct {
	uint32_t glink, smp2p, said;
	uint64_t since;
} doorbell;

/*
 * The modem's rings, counted and cleared. Another's ring (the Wi-Fi DSP's, the always-on
 * processor's) is left for whoever listens for it: IPCC names the same one until it is cleared,
 * so the look ends there.
 */
static void
doorbells(void)
{
	return; /* APCS is transmit-only; the worker polls SMEM. */
	for (unsigned i = 0; i < 8; i++) {
		uint32_t who = rd(ipcc.base + IPCC_RECEIVED);

		if (who == IPCC_NOBODY || who >> 16 != IPCC_MPSS) {
			return;
		}
		wr(ipcc.base + IPCC_CLEAR, who);
		doorbell.glink += (who & 0xffff) == IPCC_GLINK;
		doorbell.smp2p += (who & 0xffff) == IPCC_SMP2P;
		if (doorbell.said < 24) {
			uint64_t now = now_us() - doorbell.since;

			doorbell.said++;
			printf("mpss: doorbell: +%llu.%03llu ms: signal %u of the modem; heard and cleared\n", now / 1000, now % 1000,
			    who & 0xffff);
		}
	}
}

static uint32_t our_box;

static bool
mailbox_wait(uint32_t offset, uint32_t value, uint32_t ms)
{
	for (uint32_t i = 0; i < ms * 10; i++) {
		if (rd(aoss.base + offset) == value) {
			return true;
		}
		sleep_us(100);
	}
	return rd(aoss.base + offset) == value;
}

static void
ring_aop(void)
{
	need(&apcs);
	wr(apcs.base, 1);
}

/* Linux's qmp_open(), as hakios_wifi.c does it; what is done already is found done. Under the mailbox's lock. */
static bool
mailbox_open(void)
{
	uint32_t box, size;

	need(&aoss);
	if (get(&aoss, "magic", QMP_MAGIC) != QMP_MAGIC_VALUE || get(&aoss, "version", QMP_VERSION) != 1) {
		printf("mpss: %u: not a mailbox this knows\n", step);
		return false;
	}
	box = get(&aoss, "our mailbox", QMP_OUR_BOX);
	size = get(&aoss, "our mailbox's size", QMP_OUR_BOX_SIZE);
	if (size < QMP_MESSAGE + 4 || box < 0x3c || box + size > aoss.size || (box & 3)) {
		printf("mpss: %u: our mailbox is not where a message fits\n", step);
		return false;
	}
	if (rd(aoss.base + QMP_OUR_LINK) == QMP_UP && rd(aoss.base + QMP_OUR_LINK_ACK) == QMP_UP &&
	    rd(aoss.base + QMP_OUR_CHANNEL) == QMP_UP && rd(aoss.base + QMP_THEIR_CHANNEL) == QMP_UP &&
	    rd(aoss.base + QMP_OUR_CHANNEL_ACK) == QMP_UP) {
		printf("mpss: %u: the mailbox is open already (the Wi-Fi's start, or a kernel before this one, opened it)\n", step);
		our_box = box;
		return true;
	}
	put(&aoss, "their link, seen by us", QMP_THEIR_LINK_ACK, rd(aoss.base + QMP_THEIR_LINK));
	put(&aoss, "our link", QMP_OUR_LINK, QMP_UP);
	ring_aop();
	if (!mailbox_wait(QMP_OUR_LINK_ACK, QMP_UP, 1000)) {
		printf("mpss: %u: THE ALWAYS-ON PROCESSOR DOES NOT ACKNOWLEDGE OUR LINK within a second; taken down again\n", step);
		put(&aoss, "our link", QMP_OUR_LINK, QMP_DOWN);
		ring_aop();
		return false;
	}
	put(&aoss, "our channel", QMP_OUR_CHANNEL, QMP_UP);
	ring_aop();
	if (!mailbox_wait(QMP_THEIR_CHANNEL, QMP_UP, 1000)) {
		printf("mpss: %u: THE ALWAYS-ON PROCESSOR DOES NOT OPEN ITS CHANNEL within a second; ours is taken down again\n", step);
		put(&aoss, "our channel", QMP_OUR_CHANNEL, QMP_DOWN);
		put(&aoss, "our link", QMP_OUR_LINK, QMP_DOWN);
		ring_aop();
		return false;
	}
	put(&aoss, "their channel, seen by us", QMP_THEIR_CHANNEL_ACK, QMP_UP);
	ring_aop();
	if (!mailbox_wait(QMP_OUR_CHANNEL_ACK, QMP_UP, 1000)) {
		printf("mpss: %u: THE ALWAYS-ON PROCESSOR DOES NOT ACKNOWLEDGE OUR CHANNEL within a second; taken down again\n", step);
		put(&aoss, "our channel", QMP_OUR_CHANNEL, QMP_DOWN);
		put(&aoss, "our link", QMP_OUR_LINK, QMP_DOWN);
		ring_aop();
		return false;
	}
	printf("mpss: %u: THE MAILBOX TO THE ALWAYS-ON PROCESSOR IS OPEN\n", step);
	our_box = box;
	return true;
}

/* A message to the always-on processor (Linux's qmp_send()), under the lock the Wi-Fi's start takes too. */
static bool
mailbox_send(const char *text)
{
	uint32_t words[QMP_MESSAGE / 4] = { 0 };
	bool sent = false;

	if (!leaving) {
		lck_mtx_lock(&hakios_aop_mailbox_lock);
	}
	if (our_box == 0 && (leaving || !mailbox_open())) {
		goto out;
	}
	strlcpy((char *)words, text, sizeof(words));
	printf("mpss: %u: about to tell the always-on processor \"%s\"\n", step, text);
	snprintf(last_write, sizeof(last_write), "step %u sent the always-on processor a message", step);
	if (rd(aoss.base + our_box) != 0) {
		printf("mpss: %u: our mailbox still holds a message of %u bytes: not sent\n", step, rd(aoss.base + our_box));
		goto out;
	}
	for (unsigned i = 0; i < QMP_MESSAGE / 4; i++) {
		wr(aoss.base + our_box + 4 + 4 * i, words[i]);
	}
	wr(aoss.base + our_box, QMP_MESSAGE);
	(void)rd(aoss.base + our_box);
	ring_aop();
	if (!mailbox_wait(our_box, 0, 1000)) {
		printf("mpss: %u: THE ALWAYS-ON PROCESSOR DOES NOT TAKE THE MESSAGE within a second; it is taken back\n", step);
		wr(aoss.base + our_box, 0);
		goto out;
	}
	printf("mpss: %u: the always-on processor has taken it\n", step);
	sent = true;
out:
	if (!leaving) {
		lck_mtx_unlock(&hakios_aop_mailbox_lock);
	}
	return sent;
}

/* ---- RPMh: the DSP's two rails, asked for while it boots ------------------------------------------------ */

/*
 * The modem's rails (RPMh cx.lvl and mss.lvl), which the boot loader leaves at retention (16), are
 * voted to level 384 while it boots, until it reports its own vote (bit 2, "proxy-unvote"), as for
 * the audio DSP.
 *
 * Requests go to RPMh through the application processor's sequencer (dt: rsc@18200000, DRV 2,
 * qcom,tcs-offset 0xd00; TCSs 0 and 1 are for active requests), as Linux's rpmh-rsc.c writes them:
 * message id, address and value into an idle TCS, enabled and marked wait-for-completion, TCS set
 * active and triggered, completion bit polled. A level rail is asked by position in the command
 * database's level list (cmd-db.c): the first at or above the wanted level.
 */
#define CMD_DB_PHYS_DEFAULT     0x80860000u
static uint32_t cmd_db_phys = CMD_DB_PHYS_DEFAULT;
#define CMD_DB_SIZE             0x20000UL

#include "cmd_db.h"
#include "rpmh.h"

static const struct cmd_db_header *cmd_db;

static struct block rsc = { "rsc", 0x18220000, 0x10000 };
#define RSC_TCS_BASE            0xd00
#define RSC_IRQ_STATUS          (RSC_TCS_BASE + 0x04)
#define RSC_IRQ_CLEAR           (RSC_TCS_BASE + 0x08)
#define RSC_TCS(n)              (RSC_TCS_BASE + 672 * (n))
#define TCS_WAIT_FOR_DONE       0x10
#define TCS_ENABLED             0x1c
#define TCS_COMMAND(c)          (0x30 + 20 * (c))
#define TCS_ACTIVE_MODE         (1u << 16)
#define TCS_TRIGGER             (1u << 24)
#define MSGID_WRITE_WAITED      (8u | 1u << 8 | 1u << 16)
#define RPMH_TCS                0

/* The level position RPMh takes for that rail and level; -1: not found. */
static int
rail_position(const char *name, uint32_t level, uint32_t *address)
{
	char id[8] = { 0 };

	if (cmd_db == NULL) {
		cmd_db = (const struct cmd_db_header *)ml_io_map_unmappable(cmd_db_phys, CMD_DB_SIZE, VM_WIMG_WCOMB);
	}
	if (cmd_db == NULL || !(cmd_db->magic[0] == 0xdb && cmd_db->magic[1] == 0x30 && cmd_db->magic[2] == 0x03 && cmd_db->magic[3] == 0x0c)) {
		printf("mpss: %u: the boot loader's command database is not there\n", step);
		return -1;
	}
	strlcpy(id, name, sizeof(id));
	for (unsigned s = 0; s < 8; s++) {
		const struct cmd_db_slave *slave = &cmd_db->slave[s];
		const struct cmd_db_entry *entry = (const struct cmd_db_entry *)(cmd_db->data + slave->header_offset);

		if (slave->id == 0 || slave->count > 512) {
			continue;
		}
		for (unsigned i = 0; i < slave->count; i++) {
			const uint8_t *data;
			char levels[160];
			int at;

			if (memcmp(entry[i].id, id, sizeof(id)) != 0) {
				continue;
			}
			if ((unsigned)slave->data_offset + entry[i].offset + entry[i].length > CMD_DB_SIZE - 0x1000) {
				return -1;
			}
			data = cmd_db->data + slave->data_offset + entry[i].offset;
			at = snprintf(levels, sizeof(levels), "%s at %#x, levels:", name, entry[i].address);
			for (unsigned l = 0; l < entry[i].length / 2u && l < 16; l++) {
				unsigned value = data[2 * l] | data[2 * l + 1] << 8;

				if (l > 0 && value == 0) {
					break;
				}
				at += snprintf(levels + at, sizeof(levels) - (size_t)at, " %u", value);
			}
			printf("mpss: %u: RPMh has %s\n", step, levels);
			for (unsigned l = 0; l < entry[i].length / 2u && l < 16; l++) {
				if ((uint32_t)(data[2 * l] | data[2 * l + 1] << 8) >= level) {
					*address = entry[i].address;
					return (int)l;
				}
			}
			return -1;
		}
	}
	printf("mpss: %u: RPMh has no \"%s\"\n", step, name);
	return -1;
}

static bool
nabu_proxy_power(void)
{
	const struct hakios_board *board = hakios_board();
	uint32_t address[3] = { 0 }, value[3];

	int cx = rail_position("cx.lvl", 385, &address[0]);
	int mss = rail_position("mss.lvl", 384, &address[1]);
	const char *error;

	address[2] = hakios_cmd_db_address(cmd_db, CMD_DB_SIZE, "xo.lvl");
	if (cx < 0 || mss < 0 || (address[0] >> 16) != 3 || (address[1] >> 16) != 3 ||
	    (address[2] >> 16) != 3) {
		tell("WCN3990: MSS proxy resources cx.lvl/mss.lvl/xo.lvl unavailable\n");
		return false;
	}
	value[0] = (uint32_t)cx;
	value[1] = (uint32_t)mss;
	value[2] = 3;
	need(&rsc);
	if (rsc.base == 0) {
		tell("WCN3990: cannot map the MSS RPMh sequencer\n");
		return false;
	}
	hakios_rpmh_lock();
	error = hakios_rpmh_send_rsc(rsc.base, board->rpmh.tcs_offset, address, value, 3);
	hakios_rpmh_unlock();
	tell("WCN3990: MSS CX/MSS/XO proxy votes: %s\n", error ?: "acked");
	return error == NULL;
}

/* The two rails at that level (Linux's proxy request), or given back (level 0). True: RPMh has said done. */
static bool
rails(uint32_t level)
{
	static const char *const names[2] = { "cx.lvl", "mss.lvl" };
	uint32_t addresses[2] = { 0, 0 }, values[2] = { 0, 0 }, done = 0;
	uint64_t began;

	/* The previous AP votes are unknown, as with the SM8150 ADSP. */
	return level == 0 || nabu_proxy_power();
	for (unsigned r = 0; r < 2; r++) {
		int position = level == 0 ? 0 : rail_position(names[r], level, &addresses[r]);

		if (level == 0) {
			rail_position(names[r], 0, &addresses[r]);
		}
		if (position < 0 || addresses[r] == 0) {
			printf("mpss: %u: no position for %s at level %u: the rails are not asked\n", step, names[r], level);
			return false;
		}
		values[r] = (uint32_t)position;
	}
	need(&rsc);
	lck_mtx_lock(&hakios_rsc_lock);

	if (rd(rsc.base + RSC_TCS(RPMH_TCS) + TCS_STATUS) == 0) {
		printf("mpss: %u: TCS %u of the sequencer is busy (status %#x, control %#x): the rails are not asked\n", step, RPMH_TCS,
		    rd(rsc.base + RSC_TCS(RPMH_TCS) + TCS_STATUS), rd(rsc.base + RSC_TCS(RPMH_TCS) + TCS_CONTROL));
		lck_mtx_unlock(&hakios_rsc_lock);
		return false;
	}
	printf("mpss: %u: about to ask RPMh, through TCS %u, for cx.lvl (%#x) = %u and mss.lvl (%#x) = %u (level %u%s)\n", step,
	    RPMH_TCS, addresses[0], values[0], addresses[1], values[1], level, level == 0 ? ": given back" : "");
	snprintf(last_write, sizeof(last_write), "step %u asked RPMh for the modem's rails at level %u", step, level);
	hold();
	wr(rsc.base + RSC_IRQ_CLEAR, 1u << RPMH_TCS);
	for (unsigned r = 0; r < 2; r++) {
		wr(rsc.base + RSC_TCS(RPMH_TCS) + TCS_COMMAND(r), MSGID_WRITE_WAITED);
		wr(rsc.base + RSC_TCS(RPMH_TCS) + TCS_COMMAND(r) + 4, addresses[r]);
		wr(rsc.base + RSC_TCS(RPMH_TCS) + TCS_COMMAND(r) + 8, values[r]);
	}
	wr(rsc.base + RSC_TCS(RPMH_TCS) + TCS_WAIT_FOR_DONE, 3);
	wr(rsc.base + RSC_TCS(RPMH_TCS) + TCS_ENABLED, 3);
	settle();
	wr(rsc.base + RSC_TCS(RPMH_TCS) + TCS_CONTROL, rd(rsc.base + RSC_TCS(RPMH_TCS) + TCS_CONTROL) & ~TCS_TRIGGER);
	wr(rsc.base + RSC_TCS(RPMH_TCS) + TCS_CONTROL, rd(rsc.base + RSC_TCS(RPMH_TCS) + TCS_CONTROL) | TCS_ACTIVE_MODE);
	wr(rsc.base + RSC_TCS(RPMH_TCS) + TCS_CONTROL, rd(rsc.base + RSC_TCS(RPMH_TCS) + TCS_CONTROL) | TCS_TRIGGER);
	began = now_us();
	while (now_us() - began < 100000) {
		done = rd(rsc.base + RSC_IRQ_STATUS) & (1u << RPMH_TCS);
		if (done) {
			break;
		}
		sleep_us(50);
	}
	printf("mpss: %u: RPMh %s after %llu us; the commands' status %#x %#x, the TCS's %#x\n", step, done ? "HAS DONE IT" :
	    "HAS NOT SAID DONE", now_us() - began, rd(rsc.base + RSC_TCS(RPMH_TCS) + TCS_COMMAND(0) + 12),
	    rd(rsc.base + RSC_TCS(RPMH_TCS) + TCS_COMMAND(1) + 12), rd(rsc.base + RSC_TCS(RPMH_TCS) + TCS_STATUS));
	wr(rsc.base + RSC_IRQ_CLEAR, 1u << RPMH_TCS);
	wr(rsc.base + RSC_TCS(RPMH_TCS) + TCS_CONTROL, rd(rsc.base + RSC_TCS(RPMH_TCS) + TCS_CONTROL) & ~(TCS_TRIGGER | TCS_ACTIVE_MODE));
	wr(rsc.base + RSC_TCS(RPMH_TCS) + TCS_ENABLED, 0);
	lck_mtx_unlock(&hakios_rsc_lock);
	return done != 0;
}


/* ---- step 1: the shared memory --------------------------------------------------------------------- */

static bool
step_survey(void)
{
	struct smp2p words;
	uint32_t size = 0;

	announce("read our partition with the modem in shared memory");
	show_partition();
	if (dsp_words(&words)) {
		show_words("the DSP's item (435) is there: it has run since the phone was started", &words);
	} else {
		printf("mpss: %u: the DSP's SMP2P item (435) is not there: it has not run since the phone was started\n", step);
	}
	printf("mpss: %u: our SMP2P item (428): %s; GLINK's descriptor (478): %s, our queue (479): %s, the DSP's (480): %s\n", step,
	    smem_item(ITEM_SMP2P_OURS, &size) ? "there" : "not there", smem_item(478, &size) ? "there" : "NOT THERE",
	    smem_item(479, &size) ? "there" : "NOT THERE", smem_item(480, &size) ? "there" : "not there (the DSP makes it)");
	show_crash_reason();
	return smem_partition(SMEM_US, SMEM_MPSS, &size, &size) != 0;
}

/* ---- step 2: the firmware -------------------------------------------------------------------------- */

#define MPSS_MEMORY_DEFAULT     0x8b800000u
static uint32_t mpss_memory = MPSS_MEMORY_DEFAULT;
static uint32_t mpss_memory_size = 0x0f600000u;
#define NABU_MPSS_MEMORY        0x8dc00000u   /* OnePlus 7T: pil_modem_mem (modem_region), 160 MiB */
#define NABU_MPSS_MEMORY_SIZE   0x0a000000u
#define PAS_MPSS_DEFAULT        4
static uint32_t pas_mpss = PAS_MPSS_DEFAULT;

/*
 * A firmware file from the selected vnode tree. Nabu's system image has the stock files together
 * under /wcn3990-fw/image. The legacy /fw layout has the signed modem segments one level up.
 */
static const uint8_t *
vnode_firmware_path(const char *path, uint64_t *size, int lookup_flags)
{
	vfs_context_t context = vfs_context_kernel();
	vnode_t vnode = NULLVP;
	struct vnode_attr attributes;
	uint8_t *data;
	int left = 0, error;

	if (vnode_lookup(path, lookup_flags, &vnode, context) != 0) {
		return NULL;
	}
	if (vnode_vtype(vnode) != VREG) {
		vnode_put(vnode);
		return NULL;
	}
	VATTR_INIT(&attributes);
	VATTR_WANTED(&attributes, va_data_size);
	if (vnode_getattr(vnode, &attributes, context) != 0 || attributes.va_data_size == 0 ||
	    attributes.va_data_size > mpss_memory_size) {
		vnode_put(vnode);
		return NULL;
	}
	data = kalloc_data(attributes.va_data_size, Z_WAITOK);
	if (data == NULL) {
		vnode_put(vnode);
		return NULL;
	}
	error = vn_rdwr(UIO_READ, vnode, (caddr_t)data, (int)attributes.va_data_size, 0, UIO_SYSSPACE, 0,
	    vfs_context_ucred(context), &left, vfs_context_proc(context));
	vnode_put(vnode);
	if (error != 0 || left != 0) {
		printf("mpss: %u: %s: read error %d, %d bytes left\n", step, path, error, left);
		kfree_data(data, attributes.va_data_size);
		return NULL;
	}
	*size = attributes.va_data_size;
	return data;
}

/*
 * A firmware file from the selected root: hotdogb keeps modem.mdt, modem.bXX, wlanmdsp.mbn and
 * bdwlan.bin flat under /fw; the /wcn3990-fw layout of other boards has them in image/.
 * Try both names under whatever directory was chosen.
 */
static const uint8_t *
vnode_firmware(const char *dir, const char *name, uint64_t *size, int lookup_flags)
{
	char path[256];
	const char *base = name;
	bool under_image = strncmp(name, "image/", 6) == 0;

	if (under_image) {
		base = name + 6;
	}
	if (rootvnode == NULLVP || dir == NULL) {
		return NULL;
	}
	if (under_image) {
		/* image/x first (the /wcn3990-fw layout), then flat x */
		if (snprintf(path, sizeof(path), "%s/%s", dir, name) < (int)sizeof(path)) {
			const uint8_t *data = vnode_firmware_path(path, size, lookup_flags);
			if (data != NULL) {
				return data;
			}
		}
		if (snprintf(path, sizeof(path), "%s/%s", dir, base) < (int)sizeof(path)) {
			return vnode_firmware_path(path, size, lookup_flags);
		}
		return NULL;
	}
	if (snprintf(path, sizeof(path), "%s/%s", dir, name) < (int)sizeof(path)) {
		const uint8_t *data = vnode_firmware_path(path, size, lookup_flags);
		if (data != NULL) {
			return data;
		}
	}
	if (snprintf(path, sizeof(path), "%s/image/%s", dir, name) < (int)sizeof(path)) {
		return vnode_firmware_path(path, size, lookup_flags);
	}
	return NULL;
}

static const uint8_t *
root_file(const char *name, uint64_t *size)
{
	return vnode_firmware(wcn3990_fw_root, name, size, 0);
}

static const uint8_t *
service_firmware(const char *name, uint64_t *size)
{
	const uint8_t *data = vnode_firmware(wcn3990_fw_root, name, size, VNODE_LOOKUP_NOFOLLOW_ANY);

	for (unsigned i = 0; data == NULL && i < sizeof(wcn3990_fw_dirs) / sizeof(wcn3990_fw_dirs[0]); i++) {
		if (wcn3990_fw_dirs[i] != wcn3990_fw_root) {
			data = vnode_firmware(wcn3990_fw_dirs[i], name, size, VNODE_LOOKUP_NOFOLLOW_ANY);
		}
	}
	return data;
}

static bool from_root;

/* A file of fw/ in the small image (MODEM=1 userland/build.sh puts fw-modem/ there), else of /fw on the root (above). */
extern const uint8_t *hakios_image_file(const char *dir, const char *name, uint64_t *size, int *disk_out);
/* All split segments must come from the same source as their signed header. */
static const uint8_t *
image_file(const char *name, uint64_t *size)
{
	const uint8_t *data = from_root ? root_file(name, size) : hakios_image_file("fw", name, size, NULL);

	if (data == NULL) {
		tell("WCN3990: missing %s in %s\n", name, wcn3990_fw_root);
	}
	return data;
}

const uint8_t *
wcn3990_wifi_file(const char *name, uint64_t *size)
{
	return hakios_image_file("fw", name, size, NULL);
}

#define MDT_HASH(flags)         (((flags) >> 24 & 7) == 2)
#define MAX_SEGMENTS            48

struct elf_segment {
	uint32_t type, offset, vaddr, paddr, file_size, memory_size, flags, align;
};

static struct {
	const uint8_t *header;
	uint64_t header_size;
	struct {
		uint32_t at;
		uint32_t file_size, memory_size;
		const uint8_t *file;
	} segment[MAX_SEGMENTS];
	unsigned segments;
	uint32_t size;
} image;

/* The image's files given back, if they were read into memory of ours. */
static void
image_forget(void)
{
	if (from_root && image.header != NULL) {
		void *data = (void *)(uintptr_t)image.header;

		kfree_data(data, image.header_size);
	}
	for (unsigned s = 0; from_root && s < image.segments; s++) {
		if (image.segment[s].file != NULL) {
			void *data = (void *)(uintptr_t)image.segment[s].file;

			kfree_data(data, image.segment[s].file_size);
		}
	}
	bzero(&image, sizeof(image));
	from_root = false;
}

static unsigned rmtfs_load(void);
static void servreg_load(void);

static bool
load_firmware(void)
{
	struct elf_segment segment;
	const uint8_t *header;
	uint64_t size = 0, files = 0;
	uint32_t count, hashes = 0, lowest = ~0u, highest = 0;

	announce("find the modem firmware and check it against its own header");
	image_forget();
	header = NULL;
	if (header == NULL) {
		uint64_t root_size = 0;
		const uint8_t *root = root_file("modem.mdt", &root_size);

		if (root != NULL) {
			header = root;
			size = root_size;
			from_root = true;
		}
	}
	if (header == NULL) {
		tell("mpss: %u: missing fw/modem.mdt\n", step);
		return false;
	}
	image.header = header;
	image.header_size = size;
	count = size >= 52 + 2 * 32 ? header[44] | header[45] << 8 : 0;
	if (count < 3 || memcmp(header, "\177ELF\1\1", 6) != 0 || count > MAX_SEGMENTS || 52 + 32 * count > size || size > PAGE_SIZE) {
		printf("mpss: %u: fw/modem.mdt is not such a header (%02x %02x %02x %02x, %u segments, %llu bytes)\n", step, size >= 1 ? header[0] : 0,
		    size >= 2 ? header[1] : 0, size >= 3 ? header[2] : 0, size >= 4 ? header[3] : 0, count, size);
		goto fail;
	}
	for (uint32_t i = 0; i < count; i++) {
		char name[16];

		memcpy(&segment, header + 52 + 32 * i, sizeof(segment));
		if (MDT_HASH(segment.flags)) {
			hashes = segment.file_size;
		}
		if (segment.type != 1 || MDT_HASH(segment.flags) || segment.memory_size == 0) {
			continue;
		}
		if (segment.paddr < mpss_memory || segment.file_size > segment.memory_size ||
		    (uint64_t)segment.paddr + segment.memory_size > (uint64_t)mpss_memory + mpss_memory_size) {
			printf("mpss: %u: segment %u (%#x, %#x bytes) is not within the DSP's memory\n", step, i, segment.paddr,
			    segment.memory_size);
			goto fail;
		}
		image.segment[image.segments].at = segment.paddr - mpss_memory;
		image.segment[image.segments].file_size = segment.file_size;
		image.segment[image.segments].memory_size = segment.memory_size;
		image.segment[image.segments].file = NULL;
		if (segment.file_size != 0) {
			uint64_t file_size = 0;

			snprintf(name, sizeof(name), "modem.b%02u", i);
			image.segment[image.segments].file = image_file(name, &file_size);
			if (image.segment[image.segments].file == NULL) {
				goto fail;
			}
			if (file_size != segment.file_size) {
				printf("mpss: %u: fw/%s has %llu bytes, the header says %u\n", step, name, file_size, segment.file_size);
				image.segment[image.segments++].file_size = (uint32_t)file_size;
				goto fail;
			}
			files += file_size;
		}
		lowest = segment.paddr < lowest ? segment.paddr : lowest;
		highest = segment.paddr + segment.memory_size > highest ? segment.paddr + segment.memory_size : highest;
		image.segments++;
	}
	if (image.segments == 0 || lowest != mpss_memory || 52 + 32 * count + (uint64_t)hashes != size) {
		printf("mpss: %u: not what TrustZone takes: %u segments to load, the lowest at %#x; the header file has %llu bytes, "
		    "the header %u and the hashes %u\n", step, image.segments, lowest, size, 52 + 32 * count, hashes);
		goto fail;
	}
	image.header = header;
	image.header_size = size;
	image.size = ((highest + 0xfff) & ~0xfffu) - mpss_memory;
	printf("mpss: %u: the image is whole (%s): a header of %llu bytes (%u of hashes), %u segments, %llu bytes of files, %#x "
	    "bytes of the DSP's %#x from %#x\n", step, wcn3990_fw_root, size, hashes,
	    image.segments, files, image.size, mpss_memory_size, mpss_memory);
	if (last_step >= 7) {
		announce("read the modem's four file systems into memory (RMTFS)");
		unsigned loaded = rmtfs_load();

		printf("rmtfs: %u of 4 EFS partitions loaded\n", loaded);
	}
	servreg_load();
	return true;
fail:
	image_forget();
	image.segments = 0;
	return false;
}

static bool wait_for_wcn3990_root(void);

static bool
step_firmware(void)
{
	if (load_firmware()) {
		return true;
	}
	wcn3990_fw_root = NULL;
	return wait_for_wcn3990_root() && load_firmware();
}

/* ---- step 3: the mailbox --------------------------------------------------------------------------- */

static bool
step_mailbox(void)
{
	bool open;

	announce("open the mailbox to the always-on processor, unless it is open: words of its message memory, and its doorbell");
	lck_mtx_lock(&hakios_aop_mailbox_lock);
	open = mailbox_open();
	lck_mtx_unlock(&hakios_aop_mailbox_lock);
	return open;
}

/* ---- TrustZone, and stopping the DSP --------------------------------------------------------------- */

#define SCM_64                  (1ull << 30)
#define SCM_SIP                 (2ull << 24)
#define SCM_CALL(service, command) ((uint64_t)(service) << 8 | (command))
#define SCM_PAS_INIT_IMAGE      SCM_CALL(2, 1)
#define SCM_PAS_MEM_SETUP       SCM_CALL(2, 2)
#define SCM_PAS_AUTH_AND_RESET  SCM_CALL(2, 5)
#define SCM_PAS_SHUTDOWN        SCM_CALL(2, 6)
#define SCM_ONE_VALUE           1
#define SCM_THREE_VALUES        3
#define SCM_VALUE_AND_BUFFER    (2 | 2 << 6)
#define SCM_INTERRUPTED         1

static LCK_MTX_DECLARE(dsp_lock, &mpss_lock_group);
static bool rails_asked;
static bool dsp_started;
/* Set before SCM, since even an ambiguous assignment failure must preserve DSP memory. */
static bool wcn3990_msa_attempted;
static bool stopped_by_its_word;
static uint32_t our_item;
static bool smp2p_agreed, smp2p_restart_acks, smp2p_restart_acked;

static int32_t
scm(const char *what, uint64_t function, uint64_t arguments, uint64_t first, uint64_t second, uint64_t third, uint64_t fourth,
    uint64_t *answer)
{
	uint64_t session = 0;

	function |= SCM_64 | SCM_SIP;
	printf("mpss: %u: about to ask TrustZone %s: smc %#llx, arguments %#llx, %#llx, %#llx\n", step, what, function, first,
	    second, third);
	snprintf(last_write, sizeof(last_write), "step %u asked TrustZone %#llx(%#llx, %#llx)", step, function, first, second);
	for (int i = 0; i < 100; i++) {
		register uint64_t x0 __asm__("x0") = i == 0 ? function : SCM_INTERRUPTED;
		register uint64_t x1 __asm__("x1") = arguments;
		register uint64_t x2 __asm__("x2") = first;
		register uint64_t x3 __asm__("x3") = second;
		register uint64_t x4 __asm__("x4") = third;
		register uint64_t x5 __asm__("x5") = fourth;
		register uint64_t x6 __asm__("x6") = session;
		register uint64_t x7 __asm__("x7") = 0;

		__asm__ volatile ("smc #0" : "+r" (x0), "+r" (x1), "+r" (x2), "+r" (x3), "+r" (x4), "+r" (x5), "+r" (x6),
		    "+r" (x7) : : "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
		session = x6;
		if (x0 != SCM_INTERRUPTED) {
			printf("mpss: %u: TrustZone returns %d, answer %#llx\n", step, (int32_t)x0, x1);
			*answer = x1;
			return (int32_t)x0;
		}
	}
	printf("mpss: %u: TrustZone keeps saying the call was interrupted\n", step);
	return -1;
}

static uint32_t
our_item_find(void)
{
	uint32_t size = 0, at = smem_item(ITEM_SMP2P_OURS, &size);

	return at != 0 && size >= sizeof(struct smp2p) ? at : 0;
}

/* What Linux does when the DSP rings for SMP2P: agree on the features once, and answer a restart. */
static void
dsp_listen(const struct smp2p *theirs)
{
	struct smp2p ours;

	if (our_item == 0 || !smem_peek(our_item, &ours, sizeof(ours)) || ours.magic != SMP2P_MAGIC) {
		return;
	}
	if (!smp2p_agreed) {
		uint32_t features = (ours.version >> 8) & (theirs->version >> 8);

		if ((theirs->version & 0xff) != (ours.version & 0xff)) {
			return;
		}
		if (features != ours.version >> 8) {
			smem_poke(our_item + SMP2P_AT_VERSION, features << 8 | (ours.version & 0xff));
		}
		smp2p_restart_acks = features & SMP2P_RESTART_ACKS;
		smp2p_agreed = true;
		printf("mpss: %u: the DSP and we agree on SMP2P: version %u, features %#x\n", step, ours.version & 0xff, features);
	}
	if (smp2p_restart_acks && ((theirs->flags & SMP2P_RESTART_DONE) != 0) != smp2p_restart_acked) {
		smp2p_restart_acked = !smp2p_restart_acked;
		printf("mpss: %u: the DSP's flags say it has restarted (%#x): answered in our flags (bit 1 = %u), and its SMP2P doorbell\n",
		    step, theirs->flags, smp2p_restart_acked);
		smem_poke(our_item + SMP2P_AT_FLAGS, (ours.flags & ~SMP2P_RESTART_ACK) | (smp2p_restart_acked ? SMP2P_RESTART_ACK : 0));
		settle();
		mpss_ring(IPCC_SMP2P);
	}
}

/* Linux's qcom_q6v5_request_stop(): our bit "stop", the DSP's "stop ack" waited for, our bit taken back. */
static bool
dsp_ask_to_stop(uint32_t bound_ms)
{
	struct smp2p ours, theirs;
	uint32_t at = our_item_find(), state, value_at;
	uint64_t asked, now;
	int entry = -1;

	if (at == 0 || !smem_peek(at, &ours, sizeof(ours)) || ours.magic != SMP2P_MAGIC || (ours.version & 0xff) != SMP2P_VERSION ||
	    (entry = smp2p_entry(&ours, OUR_ENTRY_STOP)) < 0) {
		printf("mpss: %u: the DSP is not asked to stop first: there is no SMP2P item of ours to ask it with\n", step);
		return false;
	}
	if (!dsp_words(&theirs) || smp2p_entry(&theirs, "slave-kernel") < 0) {
		printf("mpss: %u: the DSP is not asked to stop first: its item has no entry to answer in\n", step);
		return false;
	}
	state = dsp_state(&theirs);
	if (state & DSP_STOP_ACK) {
		printf("mpss: %u: the DSP is not asked to stop: its entry says %#x, that it has stopped when asked before\n", step, state);
		return true;
	}
	if (!(state & DSP_READY) || (state & DSP_FATAL)) {
		printf("mpss: %u: the DSP is not asked to stop first: its entry says %#x, not \"up\"\n", step, state);
		return false;
	}
	value_at = at + SMP2P_AT_VALUE((uint32_t)entry);
	printf("mpss: %u: about to ask the DSP to stop: bit 0 of our entry \"%s\" at %#x, and its SMP2P doorbell\n", step,
	    OUR_ENTRY_STOP, smem_phys + value_at);
	snprintf(last_write, sizeof(last_write), "step %u asked the modem to stop", step);
	smem_poke(value_at, ours.entry[entry].value | DSP_STOP);
	settle();
	mpss_ring(IPCC_SMP2P);
	asked = now = now_us();
	while (now - asked < bound_ms * 1000ull) {
		if (dsp_words(&theirs) && (dsp_state(&theirs) & (DSP_STOP_ACK | DSP_FATAL))) {
			break;
		}
		sleep_us(200);
		now = now_us();
	}
	state = dsp_words(&theirs) ? dsp_state(&theirs) : 0;
	printf("mpss: %u: %s after %llu.%03llu ms; its entry says %#x\n", step, state & DSP_STOP_ACK ?
	    "THE MODEM ACKNOWLEDGES THE STOP" : "THE MODEM DOES NOT ACKNOWLEDGE THE STOP", (now - asked) / 1000,
	    (now - asked) % 1000, state);
	smem_poke(value_at, ours.entry[entry].value & ~DSP_STOP);
	settle();
	mpss_ring(IPCC_SMP2P);
	return (state & DSP_STOP_ACK) != 0;
}

static void link_stop(void);
static void wcn3990_link_cleanup(void);
static bool wcn3990_ce_cleanup(void);
static bool wcn3990_ce_detach(void);

/* Asked to stop, then shut down by TrustZone, then the always-on processor told that the image is gone. */
static bool
dsp_shutdown(const char *why)
{
	uint64_t answer = ~0ull;
	int32_t result;

	printf("mpss: %u: %s: the modem is asked to stop, then TrustZone to shut it down\n", step, why);
	if (!leaving) {
		link_stop();
		wcn3990_link_cleanup();
	}
	stopped_by_its_word = dsp_ask_to_stop(leaving ? 2000 : 5000);
	result = scm("to shut the modem down", SCM_PAS_SHUTDOWN, SCM_ONE_VALUE, pas_mpss, 0, 0, 0, &answer);
	if (result != 0 || answer != 0) {
		printf("mpss: %u: TRUSTZONE DOES NOT SHUT THE MODEM DOWN: the call returns %d, its answer is %#llx\n", step, result,
		    answer);
		return false;
	}
	printf("mpss: %u: THE MODEM IS SHUT DOWN\n", step);
	bool restored = true;
	/* MSS PAS success does not confirm WLAN DMA has quiesced. */
	if (!wcn3990_msa_attempted) {
		if (leaving) {
			restored = wcn3990_ce_detach();
		} else {
			restored = wcn3990_ce_cleanup();
			restored = rmtfs_release() && restored;
		}
	}
	doorbells();
	dsp_started = false;
	mailbox_send("{class: image, res: load_state, name: modem, val: off}");
	if (rails_asked) {
		rails(0);
		rails_asked = false;
	}
	return restored;
}

/* ---- step 4: TrustZone takes the header ------------------------------------------------------------ */

static bool
step_header(void)
{
	struct smp2p words;
	vm_offset_t page = 0;
	uint32_t pas_size = image.size;
	uint64_t answer = ~0ull;
	int32_t result;

	if (image.segments == 0) {
		return false;
	}
	if (dsp_words(&words)) {
		show_words("the DSP has left words in the shared memory", &words);
		announce("ask TrustZone to shut down an modem that a kernel before this one may have left running");
		if (!dsp_shutdown("it may be running")) {
			return false;
		}
		if (!stopped_by_its_word && !option("modem_again")) {
			printf("mpss: %u: THE MODEM IS NOT STARTED AGAIN: it was shut down without having acknowledged a stop, and "
			    "with the Wi-Fi's DSP a start after that reset the phone (modem_again=1 to try all the same)\n", step);
			return false;
		}
	} else {
		printf("mpss: %u: the DSP has left nothing in the shared memory: it has not run since the phone was started\n", step);
	}

	announce("hand the image's header to TrustZone to check its signature (image 4), in a page of ours");
	if (kmem_alloc(kernel_map, &page, PAGE_SIZE, KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		printf("mpss: %u: no memory\n", step);
		return false;
	}
	memcpy((void *)page, image.header, image.header_size);
	for (vm_offset_t line = page; line < page + PAGE_SIZE; line += 64) {
		__asm__ volatile ("dc civac, %0" : : "r" (line) : "memory");
	}
	settle();
	result = scm("to take the modem's header", SCM_PAS_INIT_IMAGE, SCM_VALUE_AND_BUFFER, pas_mpss, kvtophys(page), 0, 0, &answer);
	kmem_free(kernel_map, page, PAGE_SIZE);
	if (result != 0 || answer != 0) {
		printf("mpss: %u: TRUSTZONE DOES NOT TAKE THE HEADER: the call returns %d, its answer is %#llx\n", step, result, answer);
		return false;
	}
	printf("mpss: %u: TRUSTZONE ACCEPTS THE MODEM'S SIGNATURE FROM THIS KERNEL\n", step);

	announce("tell TrustZone where the image will be: the whole of the modem's memory, as Linux does");
	result = scm("where the image will be", SCM_PAS_MEM_SETUP, SCM_THREE_VALUES, pas_mpss, mpss_memory, pas_size, 0, &answer);
	if (result != 0 || answer != 0) {
		printf("mpss: %u: TRUSTZONE DOES NOT TAKE THE PLACE: the call returns %d, its answer is %#llx\n", step, result, answer);
		return false;
	}
	printf("mpss: %u: TrustZone takes the place: %#x bytes at %#x (the image takes %#x of them)\n", step, pas_size, mpss_memory,
	    image.size);
	return true;
}

/* ---- step 5: the image, in the DSP's memory --------------------------------------------------------- */

static bool image_written;

static uint64_t
segment_word(unsigned s, uint32_t at)
{
	uint64_t word = 0;

	for (unsigned b = 0; b < 8 && at + b < image.segment[s].file_size; b++) {
		word |= (uint64_t)image.segment[s].file[at + b] << (8 * b);
	}
	return word;
}

/* A segment written at its place: words of eight where it begins on one, bytes where it does not or at its end. */
static void
segment_put(volatile uint8_t *dsp_memory, unsigned s)
{
	uint32_t at = image.segment[s].at, size = image.segment[s].memory_size, i = 0;

	if ((at & 7) == 0) {
		volatile uint64_t *to = (volatile uint64_t *)(dsp_memory + at);

		for (; i + 8 <= size; i += 8) {
			to[i / 8] = segment_word(s, i);
		}
	}
	for (; i < size; i++) {
		dsp_memory[at + i] = i < image.segment[s].file_size ? image.segment[s].file[i] : 0;
	}
}

/* ... and read back: how many words of eight (or bytes, where it is not written by words) differ. */
static uint64_t
segment_check(volatile uint8_t *dsp_memory, unsigned s)
{
	uint32_t at = image.segment[s].at, size = image.segment[s].memory_size, i = 0;
	uint64_t wrong = 0;

	if ((at & 7) == 0) {
		volatile uint64_t *from = (volatile uint64_t *)(dsp_memory + at);

		for (; i + 8 <= size; i += 8) {
			wrong += from[i / 8] != segment_word(s, i);
		}
	}
	for (; i < size; i++) {
		wrong += dsp_memory[at + i] != (i < image.segment[s].file_size ? image.segment[s].file[i] : 0);
	}
	return wrong;
}

static bool
step_image(void)
{
	volatile uint8_t *dsp_memory;
	uint64_t written = 0, cleared = 0, wrong = 0, began;

	if (image.segments == 0) {
		return false;
	}
	announce("write and verify the signed modem segments and their zero-filled tails");
	dsp_memory = (volatile uint8_t *)ml_io_map_unmappable(mpss_memory, image.size, VM_WIMG_WCOMB);
	if (dsp_memory == NULL) {
		printf("mpss: %u: the modem's memory cannot be mapped (%#x bytes)\n", step, image.size);
		return false;
	}
	snprintf(last_write, sizeof(last_write), "step %u wrote the image at %#x", step, mpss_memory);
	began = now_us();
	for (unsigned s = 0; s < image.segments; s++) {
		segment_put(dsp_memory, s);
		written += image.segment[s].file_size;
		cleared += image.segment[s].memory_size - image.segment[s].file_size;
	}
	settle();
	for (unsigned s = 0; s < image.segments; s++) {
		wrong += segment_check(dsp_memory, s);
	}
	printf("mpss: %u: %u segments, %llu bytes written and %llu cleared in %llu ms; read back, %llu words or bytes differ\n", step,
	    image.segments, written, cleared, (now_us() - began) / 1000, wrong);
	settle();
	ml_io_unmap((vm_offset_t)dsp_memory, image.size);
	image_written = wrong == 0;
	image_forget();
	return image_written;
}

/* ---- step 6: our SMP2P item ------------------------------------------------------------------------ */

static struct block smem_lock = { "shared memory's lock", 0x01f43000, 0x1000 };
#define LOCK_OWNER              0x000
#define LOCK_US                 1u

/* Our item made in the partition, as Linux's qcom_smem_alloc_private() makes one (hakios_wifi.c: our_item_make()). */
static bool
our_item_make(uint32_t partition, uint32_t item, uint32_t bytes)
{
	struct smem_partition header;
	struct smem_entry entry;
	const uint32_t item_size = (bytes + 7) & ~7u, need_bytes = sizeof(entry) + item_size;
	uint32_t owner = ~0u, at;
	bool made = false;

	lck_mtx_lock(&hakios_smem_alloc_lock);
	need(&smem_lock);
	printf("mpss: %u: about to take the lock (%#x), write an entry for item %u with %u bytes behind it at the partition's mark, "
	    "move the mark by %u, and release the lock\n", step, smem_lock.phys + LOCK_OWNER, item, item_size, need_bytes);
	snprintf(last_write, sizeof(last_write), "step %u took the shared memory's lock", step);
	for (uint32_t ms = 0; ms <= 1000; ms++) {
		wr(smem_lock.base + LOCK_OWNER, LOCK_US);
		owner = rd(smem_lock.base + LOCK_OWNER);
		if (owner == LOCK_US) {
			break;
		}
		sleep_ms(1);
	}
	if (owner != LOCK_US) {
		printf("mpss: %u: THE LOCK IS HELD BY PROCESSOR %u AND STAYS SO FOR A SECOND: nothing is written\n", step, owner);
		lck_mtx_unlock(&hakios_smem_alloc_lock);
		return false;
	}
	if (!smem_peek(partition, &header, sizeof(header)) || header.free_uncached > header.free_cached ||
	    header.free_cached > header.size) {
		printf("mpss: %u: the partition's marks make no sense: nothing is written\n", step);
		goto out;
	}
	for (at = sizeof(header); at < header.free_uncached;) {
		if (!smem_peek(partition + at, &entry, sizeof(entry)) || entry.canary != SMEM_CANARY || entry.item == item ||
		    entry.size > header.size) {
			break;
		}
		at += sizeof(entry) + entry.padding_header + entry.size;
	}
	if (at != header.free_uncached) {
		printf("mpss: %u: the partition's entries do not end at its mark (+%#x, the mark is +%#x), or the item has appeared: "
		    "nothing is written\n", step, at, header.free_uncached);
		goto out;
	}
	if (at + need_bytes > header.free_cached) {
		printf("mpss: %u: no room: %u bytes wanted, %u free: nothing is written\n", step, need_bytes, header.free_cached - at);
		goto out;
	}
	smem_poke(partition + at, SMEM_CANARY | item << 16);
	smem_poke(partition + at + 4, item_size);
	smem_poke(partition + at + 8, item_size - bytes);
	for (uint32_t z = 0; z < item_size; z += 4) {
		smem_poke(partition + at + (uint32_t)sizeof(entry) + z, 0);
	}
	smem_poke(partition + at + 12, 0);
	settle();
	smem_poke(partition + __offsetof(struct smem_partition, free_uncached), at + need_bytes);
	settle();
	made = true;
out:
	wr(smem_lock.base + LOCK_OWNER, 0);
	printf("mpss: %u: the lock is released (it reads %u)\n", step, rd(smem_lock.base + LOCK_OWNER));
	lck_mtx_unlock(&hakios_smem_alloc_lock);
	return made;
}

static void glink_reset(void);

static bool
step_our_item(void)
{
	struct smem_partition header;
	struct smp2p ours;
	uint32_t cacheline = 0, size = 0, partition, name[4] = { 0 };

	announce("look for an SMP2P item of ours (428) in our partition with the modem, make it if there is none, and fill it in");
	partition = smem_partition(SMEM_US, SMEM_MPSS, &cacheline, &size);
	if (partition == 0 || !smem_peek(partition, &header, sizeof(header))) {
		printf("mpss: %u: there is no such partition\n", step);
		return false;
	}
	our_item = our_item_find();
	if (our_item != 0) {
		printf("mpss: %u: item %u is there, at %#x: a kernel before this one made it, and it is used again\n", step,
		    ITEM_SMP2P_OURS, smem_phys + our_item);
	} else {
		if (!our_item_make(partition, ITEM_SMP2P_OURS, sizeof(struct smp2p))) {
			return false;
		}
		our_item = our_item_find();
		if (our_item == 0) {
			printf("mpss: %u: THE ITEM IS NOT FOUND where it was just made\n", step);
			return false;
		}
		printf("mpss: %u: item %u made, at %#x\n", step, ITEM_SMP2P_OURS, smem_phys + our_item);
	}

	snprintf(last_write, sizeof(last_write), "step %u filled in our SMP2P item", step);
	for (uint32_t at = 0; at < sizeof(ours); at += 4) {
		smem_poke(our_item + at, 0);
	}
	settle();
	smem_poke(our_item, SMP2P_MAGIC);
	smem_poke(our_item + SMP2P_AT_PROCESSORS, SMEM_US | SMEM_MPSS << 16);
	strlcpy((char *)name, OUR_ENTRY_STOP, sizeof(name));
	for (uint32_t word = 0; word < 4; word++) {
		smem_poke(our_item + SMP2P_AT_NAME(0) + 4 * word, name[word]);
	}
	/*
	 * A second entry, "ipa" (dt: qcom,smp2p-ipa-1-out of qcom,smp2p-modem): the IPA driver's answer to
	 * whether the IPA clock is on, as Linux's ipa_smp2p.c gives it (bit 0 answer valid, bit 1 clock
	 * on). Told so, the modem keeps away from the IPA (there is no IPA driver here). Off unless
	 * modem_ipa=1 (valid, off) or 3 (on); with the entry the run of 23 October hung. A boot argument
	 * again on hotdogb: the modem's IPA driver asserts when nothing answers.
	 */
	{
		uint32_t ipa = 0;

		PE_parse_boot_argn("modem_ipa", &ipa, sizeof(ipa));
		if (ipa != 0) {
			bzero(name, sizeof(name));
			strlcpy((char *)name, "ipa", sizeof(name));
			for (uint32_t word = 0; word < 4; word++) {
				smem_poke(our_item + SMP2P_AT_NAME(1) + 4 * word, name[word]);
			}
			smem_poke(our_item + SMP2P_AT_VALUE(1), ipa);
			printf("mpss: %u: our entry \"ipa\" = %#x\n", step, ipa);
		}
		smem_poke(our_item + SMP2P_AT_COUNTS, 16 | (ipa != 0 ? 2u : 1u) << 16);
	}
	smem_poke(our_item + SMP2P_AT_VERSION, SMP2P_RESTART_ACKS << 8);
	settle();
	smem_poke(our_item + SMP2P_AT_VERSION, SMP2P_RESTART_ACKS << 8 | SMP2P_VERSION);
	settle();
	smp2p_agreed = smp2p_restart_acks = smp2p_restart_acked = false;
	mpss_ring(IPCC_SMP2P);
	if (!smem_peek(our_item, &ours, sizeof(ours)) || ours.magic != SMP2P_MAGIC || smp2p_entry(&ours, OUR_ENTRY_STOP) < 0) {
		printf("mpss: %u: OUR ITEM DOES NOT READ BACK AS WRITTEN\n", step);
		return false;
	}
	show_words("our item reads back", &ours);
	/*
	 * The IPA's item: SMEM_IPA_FILTER_TABLE (497), 0x9000 bytes (dt: qcom,ipa-q6-smem-size of ipa_smmu_ap), which
	 * Android's IPA driver allocates in this partition at its probe (techpack/dataipa, ipa_smmu_ap_cb_probe():
	 * qcom_smem_alloc(SMEM_MODEM, SMEM_IPA_FILTER_TABLE, size)) and maps into the IPA's SMMU context as it is:
	 * the modem puts its filter tables there for the IPA to read. The modem looks for it when its IPA driver
	 * initializes; before the IPA ran here (22 October) an item of 0x2000 made the modem give up before any
	 * service, since it then went on to the unclocked IPA. Now that the IPA runs, made by default, zeroed
	 * (modem_ipa_item=0: not; our SMMU context maps all of DDR, so the item needs no mapping of its own).
	 */
	{
		uint32_t ipa_item = 497, ipa_size = 0;

		PE_parse_boot_argn("modem_ipa_item", &ipa_item, sizeof(ipa_item));
		if (ipa_item != 0) {
			if (smem_item(ipa_item, &ipa_size) != 0) {
				printf("mpss: %u: the IPA's item %u is there already (%u bytes)\n", step, ipa_item, ipa_size);
			} else if (our_item_make(partition, ipa_item, 0x9000)) {
				tell("mpss: %u: THE IPA'S ITEM %u MADE, 0x9000 bytes, zeroed (the modem's filter tables go there)\n", step, ipa_item);
			} else {
				printf("mpss: %u: the IPA's item %u could not be made\n", step, ipa_item);
			}
		}
	}
	glink_reset();
	return true;
}

/* ---- the IPA's firmware, loaded before the modem (Android's pil "ipa_fws") -------------------------- */

/*
 * The IPA (the SoC's packet engine, the modem's data path) has its own firmware, which Android has
 * TrustZone load before the modem starts (dt: qcom,ipa_fws, image 15, yupik_ipa_fws.mdt + .b*,
 * reserved memory ipa_fw@8b700000 and ipa_gsi@8b710000). A modem online without it dies in its LTE
 * downlink task ("EX:kernel:0x0:enl2_dl", a NULL pointer). Nothing else of the IPA is set up yet.
 * modem_ipa_fw=0 leaves it out.
 */
/*
 * Where the image goes. Android's pil loads it at the ipa_gsi reservation (dmesg: "yupik_ipa_fws:
 * loading from 0x8b710000 to 0x8b717000"; 0x8b710000, 0xa000, with gpu_micro_code at 0x8b71a000),
 * not at ipa_fw@8b700000 as the names suggest. Loaded at 0x8b700000, TrustZone started it and GSI
 * came up, but the microcontroller never reported "booted" and the modem never answered
 * INIT_DRIVER. modem_ipa_fw_at=ADDRESS chooses (0x8b700000 allows 0x1a000).
 */

/*
 * What the IPA says of itself, read with its clock on: its shared memory register (where the local
 * memory is), the microcontroller's area at the start of that memory (Linux's ipa_uc.c: command,
 * response -- 1 once it has booted --, event, error, hardware state, interface version) and GSI's
 * status (bit 0: the GSI firmware is enabled) and error log, for our execution environment.
 */

/*
 * What Android's IPA driver programs after the IPA firmware starts and before the modem boots
 * (techpack/dataipa ipa3_post_init(): ipa3_init_hw(), ipa3_set_resorce_groups_min_max_limits(),
 * ipa3_cfg_route()), from its IPA 4.11 source and the phone's live registers (debugfs gen_reg): QSB
 * master outstanding reads and writes, Qtime timers, GSI in-order bits of COMP_CFG, idle indication
 * for clock division, resource group limits (without them nothing is processed and the modem never
 * answers INIT_DRIVER), and the default route. No application processor pipes: there is no data
 * path on this side yet.
 */
#define IPA_SRC_RSRC_GRP_23(n)  (0x404 + 0x20 * (n))

/*
 * The IPA reaches memory through the apps SMMU (Linux dt: iommus 0x480 and 0x482 of apps_smmu),
 * where an unmatched stream faults, and the hypervisor grants no bypass (the S2CR stayed "fault").
 * So, as for the Wi-Fi radio (hakios_wifi.c radio_space_on(), which explains formats and
 * programming order), it gets its own context: the first free match register, the lowest free
 * context, our page tables. One table of 2 MB blocks maps the gigabyte of DDR from 0x80000000 onto
 * itself, uncached, and one block maps the SoC's internal memory at 0x146a8000 (Linux ipa_mem_data:
 * imem) as device memory. Undone when the IPA stops (modem_ipa_smmu_off=1: not set up at all).
 *
 * The hypervisor checks match register writes against the device tree's "iommus" stream and mask:
 * stream 0x480 with mask 0x2 (both streams) was refused (SMR read back 0), while the Wi-Fi's mask 1
 * matches its device tree and was granted. The IPA's streams have mask 0, so each gets its own
 * match register with mask 0, both pointing at one context.
 */
static struct block apps_smmu = { "apps smmu", 0x15000000, 0x2000 };
#define SMMU_SCR0               0x000
#define SMMU_IDR0               0x020
#define SMMU_IDR1               0x024
#define SMMU_SMR(n)             (0x800 + 4 * (n))
#define SMMU_S2CR(n)            (0xc00 + 4 * (n))
#define SMMU_SGFSR              0x048
#define SMMU_SGFSYNR1           0x054
#define SMMU_CBAR(n)            (4 * (n))
#define SMMU_CBAR_STAGE_1       (1u << 16 | 3u << 8 | 0xfu << 12)
#define SMMU_CBA2R(n)           (0x800 + 4 * (n))
#define SMMU_CBA2R_64_BIT       1
#define SMMU_CB_SCTLR           0x00
#define SMMU_CB_TCR2            0x10
#define SMMU_CB_TTBR0           0x20
#define SMMU_CB_TTBR1           0x28
#define SMMU_CB_TCR             0x30
#define SMMU_CB_MAIR0           0x38
#define SMMU_CB_MAIR1           0x3c
#define SMMU_CB_FSR             0x58
#define SMMU_CB_FAR             0x60
#define SMMU_CB_FSYNR0          0x68
#define SMMU_CB_TLBIASID        0x610
#define SMMU_CB_TLBSYNC         0x7f0
#define SMMU_CB_TLBSTATUS       0x7f4
#define SMMU_SCTLR_ON           (1u << 0 | 1u << 1 | 1u << 2 | 1u << 5 | 1u << 8 | 1u << 12)
#define SMMU_TCR_39_BITS        (25u | 1u << 8 | 1u << 10 | 3u << 12 | 1u << 23)
#define SMMU_TCR2               (1u | 1u << 4 | 7u << 15)
#define SMMU_MAIR0              0xf404ff44
#define SMMU_FSR_ALL            0xc00001fe
extern lck_mtx_t hakios_smmu_lock;

/* ---- step 7: the DSP, started ---------------------------------------------------------------------- */

/*
 * Android's kernel (this phone, dmesg): the IPA's firmware first, then modem.mdt and its segments
 * into 0x8b800000..0x9ae00000, "Power/Clock ready", and QRTR's "ready" after that. Here the modem
 * is watched for as the audio DSP is (hakios_adsp.c, step 7): its SMP2P item, its doorbells, its
 * "slave-kernel" word, and its last words in item 421 if it gives up.
 */
static bool
step_start(void)
{
	struct smp2p words, last;
	uint64_t answer = ~0ull, started, now, ready_at = 0, limit;
	uint32_t state = 0, changes = 0, wait_seconds = 10;
	int32_t result;
	bool have, spoke = false, handed_over = false;

	if (!image_written) {
		printf("mpss: %u: the image is not in place\n", step);
		return false;
	}
	PE_parse_boot_argn("modem_wait", &wait_seconds, sizeof(wait_seconds));
	bzero(&last, sizeof(last));
	have = dsp_words(&last);
	announce("listen for the modem's doorbells, ask RPMh for its rails, tell the always-on processor that its image is "
	    "loaded, and ask TrustZone to authenticate the image and let the DSP out of reset");
	bzero(&doorbell, sizeof(doorbell));
	lck_mtx_lock(&dsp_lock);
	if (!rmtfs_buffer_make() || !rmtfs_share(true)) {
		printf("rmtfs: modem shared buffer unavailable\n");
	}
	if (!rails(384)) {
		lck_mtx_unlock(&dsp_lock);
		return false;
	}
	rails_asked = true;
	if (!mailbox_send("{class: image, res: load_state, name: modem, val: on}")) {
		rails(0);
		rails_asked = false;
		lck_mtx_unlock(&dsp_lock);
		return false;
	}
	result = scm("to authenticate the modem's image and start it", SCM_PAS_AUTH_AND_RESET, SCM_ONE_VALUE, pas_mpss, 0, 0, 0,
	    &answer);
	doorbell.since = started = now_us();
	image_written = false;
	if (result != 0 || answer != 0) {
		printf("mpss: %u: TRUSTZONE DOES NOT START THE MODEM: the call returns %d, its answer is %#llx\n", step, result,
		    answer);
		mailbox_send("{class: image, res: load_state, name: modem, val: off}");
		rails(0);
		rails_asked = false;
		lck_mtx_unlock(&dsp_lock);
		return false;
	}
	dsp_started = true;
	lck_mtx_unlock(&dsp_lock);
	printf("mpss: %u: TRUSTZONE HAS AUTHENTICATED THE IMAGE AND LET THE MODEM OUT OF RESET; watching for %u s\n", step,
	    wait_seconds);
	limit = started + wait_seconds * 1000000ull;
	for (;;) {
		now = now_us();
		if (now >= limit || !dsp_started) {
			break;
		}
		doorbells();
		spoke = spoke || doorbell.glink + doorbell.smp2p != 0;
		if (dsp_words(&words) && (!have || memcmp(&words, &last, sizeof(words)) != 0)) {
			char when[64];

			snprintf(when, sizeof(when), "+%llu.%03llu ms: the DSP's item %s", (now - started) / 1000, (now - started) % 1000,
			    have ? "changes" : "APPEARS");
			if (changes++ < 40) {
				show_words(when, &words);
			}
			last = words;
			have = spoke = true;
			dsp_listen(&words);
			state = dsp_state(&words);
			if ((state & DSP_READY) && ready_at == 0) {
				ready_at = now;
				limit = now + 3000000ull;
				printf("mpss: %u: THE MODEM SAYS IT IS UP: \"slave-kernel\" says %#x, %llu.%03llu ms after TrustZone started "
				    "it\n", step, state, (now - started) / 1000, (now - started) % 1000);
			}
			if ((state & DSP_HANDOVER) && !handed_over) {
				handed_over = true;
				printf("mpss: %u: the DSP says it has asked for its own power (bit 2), %llu.%03llu ms after the start: ours is "
				    "%s\n", step, (now - started) / 1000, (now - started) % 1000,
				    "retained until reboot");
				lck_mtx_lock(&dsp_lock);
				if (rails_asked) {
					rails(0);
					rails_asked = false;
				}
				lck_mtx_unlock(&dsp_lock);
			}
			if (state & DSP_FATAL) {
				printf("mpss: %u: THE MODEM SAYS IT HAS GIVEN UP\n", step);
				show_crash_reason();
				break;
			}
		}
		sleep_us(200);
	}
	printf("mpss: %u: the watch is over after %llu ms; its doorbells heard: GLINK %u, SMP2P %u\n", step,
	    (now_us() - started) / 1000, doorbell.glink, doorbell.smp2p);
	show_partition();
	if (our_item != 0 && smem_peek(our_item, &words, sizeof(words))) {
		show_words("our item (428) now", &words);
	}
	{
		uint32_t cacheline = 0, size = 0, partition = smem_partition(SMEM_US, SMEM_MPSS, &cacheline, &size);
		struct smem_partition header;
		struct smem_entry entry;

		if (partition != 0 && smem_peek(partition, &header, sizeof(header))) {
			printf("mpss: %u: the partition's header: hosts %u and %u, size %#x, free from the bottom at +%#x, from the top at "
			    "+%#x; the table's line size %u\n", step, header.host0, header.host1, header.size, header.free_uncached,
			    header.free_cached, cacheline);
			for (uint32_t at = sizeof(header), n = 0; at + sizeof(entry) <= header.size && n < 8; n++) {
				smem_peek(partition + at, &entry, sizeof(entry));
				printf("mpss: %u:   +%#x: canary %#x item %u size %u padding %u/%u\n", step, at, entry.canary, entry.item,
				    entry.size, entry.padding_data, entry.padding_header);
				if (entry.canary != SMEM_CANARY) {
					break;
				}
				at += sizeof(entry) + entry.padding_header + entry.size;
			}
		}
	}
	if (state & DSP_FATAL) {
		return false;
	}
	if (ready_at == 0) {
		printf("mpss: %u: %s\n", step, spoke ? "THE MODEM RUNS BUT HAS NOT SAID \"UP\"" : "NOT A WORD FROM THE MODEM");
		show_crash_reason();
	}
	return ready_at != 0;
}

/* ---- GLINK (hakios_wifi.c; items 478 to 480 of our partition with the modem) ------------------- */

#define ITEM_GLINK_DESCRIPTOR   478
#define ITEM_GLINK_OUR_QUEUE    479
#define ITEM_GLINK_THEIR_QUEUE  480
#define GLINK_OUR_TAIL          0
#define GLINK_OUR_HEAD          4
#define GLINK_THEIR_TAIL        8
#define GLINK_THEIR_HEAD        12
#define GLINK_RESERVE           16

enum {
	GLINK_VERSION = 0, GLINK_VERSION_ACK = 1, GLINK_OPEN = 2, GLINK_CLOSE = 3, GLINK_OPEN_ACK = 4, GLINK_INTENT = 5,
	GLINK_DONE = 6, GLINK_INTENT_REQUEST = 7, GLINK_INTENT_REQUEST_ACK = 8, GLINK_DATA = 9, GLINK_CLOSE_ACK = 11,
	GLINK_DATA_MORE = 12, GLINK_READ_NOTIFY = 13, GLINK_DONE_REUSE = 14, GLINK_SIGNALS = 15,
};
#define GLINK_VERSION_1         1
#define GLINK_INTENT_REUSE      1u

struct glink_message {
	uint16_t command, param1;
	uint32_t param2;
};
struct glink_packet {
	struct glink_packet *next;
	uint32_t length;
	uint8_t data[];
};

/* The one channel we answer when the modem opens it: IPCRTR, which carries QRTR (dt: qcom,intents of qcom,modem_qrtr). */
enum { CHANNEL_QRTR, CHANNELS };

struct glink_channel {
	const char *name;
	uint32_t ours;
	struct {
		uint32_t size, count;
	} intents[3];
	uint32_t theirs;
	bool asked, acknowledged, open;
	bool request_answered, request_granted;
	struct {
		uint32_t id, size;
		bool there, in_use;
	} their_intents[64];
	struct {
		uint32_t size, fill;
		uint8_t *data;
	} our_intents[24];
	uint32_t our_intent_count;
	struct glink_packet *first, *last;
};

static LCK_MTX_DECLARE(glink_lock, &mpss_lock_group);
static struct {
	uint32_t descriptor, ours, ours_size, theirs, theirs_size;
	bool up, broken;
	uint32_t features;
	bool agreed;
	struct glink_channel channel[CHANNELS];
	uint32_t said, heard, trace;
	char others[4][33];
} glink = {
	.channel = {
		[CHANNEL_QRTR] = { .name = "IPCRTR", .ours = 1, .intents = { { 0x800, 5 }, { 0x2000, 3 }, { 0x4400, 2 } } },
	},
};

static struct glink_channel *
glink_theirs(uint32_t theirs)
{
	for (unsigned c = 0; c < CHANNELS; c++) {
		if (glink.channel[c].theirs != 0 && glink.channel[c].theirs == theirs) {
			return &glink.channel[c];
		}
	}
	return NULL;
}

static bool
glink_find_peer(void)
{
	glink.theirs_size = 0;
	glink.theirs = smem_item(ITEM_GLINK_THEIR_QUEUE, &glink.theirs_size);
	return glink.theirs != 0 && glink.theirs_size >= 1024 && !(glink.theirs_size & 7);
}

static bool
glink_find_host(void)
{
	uint32_t size = 0, partition_size = 0, cacheline = 0;

	uint32_t partition = smem_partition(SMEM_US, SMEM_MPSS, &cacheline, &partition_size);

	/* Match qcom_glink_smem.c: allocate AP descriptors and TX FIFO before VERSION. */
	if (partition == 0 ||
	    (smem_item(ITEM_GLINK_DESCRIPTOR, &size) == 0 && !our_item_make(partition, ITEM_GLINK_DESCRIPTOR, 32)) ||
	    (smem_item(ITEM_GLINK_OUR_QUEUE, &size) == 0 && !our_item_make(partition, ITEM_GLINK_OUR_QUEUE, 16 * 1024))) {
		return false;
	}

	glink.descriptor = smem_item(ITEM_GLINK_DESCRIPTOR, &size);
	if (glink.descriptor == 0 || size != 32) {
		return false;
	}
	glink.ours = smem_item(ITEM_GLINK_OUR_QUEUE, &glink.ours_size);
	return glink.ours != 0 && glink.ours_size >= 1024 && !(glink.ours_size & 7);
}

static void
glink_reset(void)
{
	uint32_t size = 0, descriptor = smem_item(ITEM_GLINK_DESCRIPTOR, &size);

	if (descriptor == 0 || size != 32) {
		printf("mpss: %u: GLINK's descriptor (item %u) is not there: nothing to reset\n", step, ITEM_GLINK_DESCRIPTOR);
		return;
	}
	printf("mpss: %u: GLINK's descriptor at %#x: our queue read to %#x and written to %#x, the DSP's read to %#x and written "
	    "to %#x\n", step, smem_phys + descriptor, smem_word(descriptor + GLINK_OUR_TAIL), smem_word(descriptor + GLINK_OUR_HEAD),
	    smem_word(descriptor + GLINK_THEIR_TAIL), smem_word(descriptor + GLINK_THEIR_HEAD));
	if (smem_word(descriptor + GLINK_OUR_HEAD) != 0 || smem_word(descriptor + GLINK_THEIR_TAIL) != 0) {
		printf("mpss: %u: about to write our two marks there (+4, +8): 0\n", step);
		smem_poke(descriptor + GLINK_OUR_HEAD, 0);
		smem_poke(descriptor + GLINK_THEIR_TAIL, 0);
		settle();
	}
}

static uint32_t
glink_waiting(void)
{
	uint32_t head = smem_word(glink.descriptor + GLINK_THEIR_HEAD), tail = smem_word(glink.descriptor + GLINK_THEIR_TAIL);

	if (head >= glink.theirs_size || tail >= glink.theirs_size) {
		return 0;
	}
	return head >= tail ? head - tail : glink.theirs_size - tail + head;
}

static void
glink_peek(void *to, uint32_t offset, uint32_t count)
{
	uint32_t at = (smem_word(glink.descriptor + GLINK_THEIR_TAIL) + offset) % glink.theirs_size;

	for (uint32_t i = 0; i < count; i++) {
		((uint8_t *)to)[i] = smem[glink.theirs + (at + i) % glink.theirs_size];
	}
}

static void
glink_advance(uint32_t count)
{
	smem_poke(glink.descriptor + GLINK_THEIR_TAIL, (smem_word(glink.descriptor + GLINK_THEIR_TAIL) + count) % glink.theirs_size);
}

static uint32_t
glink_room(void)
{
	uint32_t head = smem_word(glink.descriptor + GLINK_OUR_HEAD), tail = smem_word(glink.descriptor + GLINK_OUR_TAIL), room;

	if (head >= glink.ours_size || tail >= glink.ours_size) {
		return 0;
	}
	room = tail <= head ? glink.ours_size - head + tail : tail - head;
	return room < GLINK_RESERVE ? 0 : room - GLINK_RESERVE;
}

static bool
glink_put(const void *first, uint32_t first_length, const void *second, uint32_t second_length)
{
	volatile uint8_t *queue = (volatile uint8_t *)(uintptr_t)smem + glink.ours;
	uint32_t head = smem_word(glink.descriptor + GLINK_OUR_HEAD), length = first_length + second_length;
	uint32_t padded = (length + 7) & ~7u;

	if (!glink.up || glink_room() < padded) {
		return false;
	}
	for (uint32_t i = 0; i < padded; i++) {
		queue[(head + i) % glink.ours_size] = i < first_length ? ((const uint8_t *)first)[i] :
		    i < length ? ((const uint8_t *)second)[i - first_length] : 0;
	}
	settle();
	smem_poke(glink.descriptor + GLINK_OUR_HEAD, (head + padded) % glink.ours_size);
	settle();
	mpss_ring(IPCC_GLINK);
	glink.said++;
	return true;
}

static const char *
glink_name(unsigned command)
{
	static const char *const names[] = {
		"version", "version-ack", "open", "close", "open-ack", "intent", "done", "intent-request", "intent-request-ack",
		"data", "10", "close-ack", "data-more", "read-notify", "done-reuse", "signals"
	};

	return command < sizeof(names) / sizeof(names[0]) ? names[command] : "?";
}

static void
glink_say(unsigned command, uint32_t param1, uint32_t param2, const void *more, uint32_t more_length)
{
	struct glink_message message = { .command = (uint16_t)command, .param1 = (uint16_t)param1, .param2 = param2 };
	bool sent = glink_put(&message, sizeof(message), more, more_length);

	if (glink.trace > 0 || !sent) {
		glink.trace -= glink.trace > 0;
		printf("mpss: glink: > %s %u %#x%s\n", glink_name(command), param1, param2, sent ? "" : ": NO ROOM IN OUR QUEUE, not sent");
	}
}

static bool
glink_offer(struct glink_channel *channel, uint32_t size)
{
	uint32_t words[2] = { size, channel->our_intent_count + 1 }, i = channel->our_intent_count;

	if (i >= sizeof(channel->our_intents) / sizeof(channel->our_intents[0]) || size == 0 || size > 0x10000) {
		return false;
	}
	if (channel->our_intents[i].data == NULL || channel->our_intents[i].size != size) {
		channel->our_intents[i].data = kalloc_data(size, Z_WAITOK | Z_ZERO);
	}
	if (channel->our_intents[i].data == NULL) {
		return false;
	}
	channel->our_intents[i].size = size;
	channel->our_intents[i].fill = 0;
	channel->our_intent_count++;
	glink_say(GLINK_INTENT, channel->ours, 1, words, sizeof(words));
	return true;
}

/* Everything the DSP has put into its queue, taken out and acted on (Linux's qcom_glink_native_rx()). With glink_lock held. */
static void
glink_pump(void)
{
	struct glink_message message;
	struct glink_channel *channel;
	uint32_t words[4];
	char name[33];

	while (glink.up && !glink.broken) {
		uint32_t waiting = glink_waiting(), length = sizeof(message);

		if (waiting < sizeof(message)) {
			return;
		}
		glink_peek(&message, 0, sizeof(message));
		if (message.command == GLINK_OPEN) {
			length += message.param2;
		} else if (message.command == GLINK_INTENT) {
			length += 8 * message.param2;
		} else if (message.command == GLINK_DATA || message.command == GLINK_DATA_MORE) {
			if (waiting < 16) {
				return;
			}
			glink_peek(words, 8, 8);
			length = 16 + words[0];
		}
		length = (length + 7) & ~7u;
		if (length > glink.theirs_size - 8) {
			printf("mpss: glink: A MESSAGE OF %u BYTES (%s %u %#x): not believed, and nothing more is read\n", length,
			    glink_name(message.command), message.param1, message.param2);
			glink.broken = true;
			return;
		}
		if (waiting < length) {
			return;
		}
		glink.heard++;
		if (glink.trace > 0 && message.command != GLINK_DATA && message.command != GLINK_DATA_MORE &&
		    message.command != GLINK_INTENT && message.command != GLINK_DONE_REUSE) {
			glink.trace--;
			printf("mpss: glink: < %s %u %#x\n", glink_name(message.command), message.param1, message.param2);
		}
		switch (message.command) {
		case GLINK_VERSION:
			if (message.param1 == GLINK_VERSION_1) {
				glink.features &= message.param2;
			}
			glink_advance(length);
			glink_say(GLINK_VERSION_ACK, GLINK_VERSION_1, glink.features, NULL, 0);
			break;
		case GLINK_VERSION_ACK:
			glink_advance(length);
			if (message.param1 == GLINK_VERSION_1 && message.param2 == glink.features) {
				glink.agreed = true;
			} else if (message.param1 != 0) {
				glink.features &= message.param2;
				glink_say(GLINK_VERSION, GLINK_VERSION_1, glink.features, NULL, 0);
			}
			break;
		case GLINK_OPEN:
			bzero(name, sizeof(name));
			glink_peek(name, sizeof(message), message.param2 < sizeof(name) - 1 ? message.param2 : sizeof(name) - 1);
			glink_advance(length);
			channel = NULL;
			for (unsigned c = 0; c < CHANNELS; c++) {
				if (strcmp(name, glink.channel[c].name) == 0) {
					channel = &glink.channel[c];
				}
			}
			if (channel == NULL) {
				printf("mpss: glink: the DSP opens \"%s\" as its channel %u: left unanswered, nobody here speaks it\n", name,
				    message.param1);
				for (unsigned i = 0; i < 4; i++) {
					if (glink.others[i][0] == 0) {
						strlcpy(glink.others[i], name, sizeof(glink.others[i]));
						break;
					}
				}
				break;
			}
			printf("mpss: glink: the DSP opens \"%s\" as its channel %u: acknowledged, and opened from our side as channel %u\n",
			    name, message.param1, channel->ours);
			channel->theirs = message.param1;
			glink_say(GLINK_OPEN_ACK, channel->theirs, 0, NULL, 0);
			if (!channel->asked) {
				uint32_t size = (uint32_t)strlen(channel->name) + 1;

				bzero(name, sizeof(name));
				strlcpy(name, channel->name, sizeof(name));
				glink_say(GLINK_OPEN, channel->ours, size, name, (size + 7) & ~7u);
				channel->asked = true;
			}
			break;
		case GLINK_OPEN_ACK:
			glink_advance(length);
			for (unsigned c = 0; c < CHANNELS; c++) {
				if (message.param1 == glink.channel[c].ours) {
					glink.channel[c].acknowledged = true;
				}
			}
			break;
		case GLINK_INTENT:
			channel = glink_theirs(message.param1);
			for (uint32_t i = 0; channel != NULL && i < message.param2; i++) {
				glink_peek(words, 8 + 8 * i, 8);
				for (unsigned n = 0; n < sizeof(channel->their_intents) / sizeof(channel->their_intents[0]); n++) {
					if (!channel->their_intents[n].there || channel->their_intents[n].id == words[1]) {
						channel->their_intents[n].there = true;
						channel->their_intents[n].in_use = false;
						channel->their_intents[n].size = words[0];
						channel->their_intents[n].id = words[1];
						break;
					}
				}
			}
			glink_advance(length);
			break;
		case GLINK_DONE:
		case GLINK_DONE_REUSE:
			channel = glink_theirs(message.param1);
			for (unsigned n = 0; channel != NULL && n < sizeof(channel->their_intents) / sizeof(channel->their_intents[0]); n++) {
				if (channel->their_intents[n].there && channel->their_intents[n].id == message.param2) {
					channel->their_intents[n].in_use = false;
					channel->their_intents[n].there = message.command == GLINK_DONE_REUSE;
				}
			}
			glink_advance(length);
			break;
		case GLINK_INTENT_REQUEST:
			glink_advance(length);
			if ((channel = glink_theirs(message.param1)) != NULL) {
				bool granted = glink_offer(channel, message.param2);

				glink_say(GLINK_INTENT_REQUEST_ACK, channel->ours, granted, NULL, 0);
			}
			break;
		case GLINK_INTENT_REQUEST_ACK:
			glink_advance(length);
			for (unsigned c = 0; c < CHANNELS; c++) {
				if (message.param1 == glink.channel[c].theirs || message.param1 == glink.channel[c].ours) {
					glink.channel[c].request_answered = true;
					glink.channel[c].request_granted = message.param2 != 0;
				}
			}
			break;
		case GLINK_DATA:
		case GLINK_DATA_MORE: {
			uint32_t intent = message.param2 - 1;

			channel = glink_theirs(message.param1);
			if (channel == NULL || intent >= channel->our_intent_count ||
			    words[0] > channel->our_intents[intent].size - channel->our_intents[intent].fill) {
				printf("mpss: glink: < data of %u bytes on channel %u for intent %u: NOT OURS OR TOO MUCH, dropped\n", words[0],
				    message.param1, message.param2);
				glink_advance(length);
				break;
			}
			glink_peek(channel->our_intents[intent].data + channel->our_intents[intent].fill, 16, words[0]);
			channel->our_intents[intent].fill += words[0];
			glink_advance(length);
			if (words[1] == 0) {
				struct glink_packet *packet = kalloc_data(sizeof(*packet) + channel->our_intents[intent].fill, Z_WAITOK);

				if (packet != NULL) {
					packet->next = NULL;
					packet->length = channel->our_intents[intent].fill;
					memcpy(packet->data, channel->our_intents[intent].data, packet->length);
					if (channel->last != NULL) {
						channel->last->next = packet;
					} else {
						channel->first = packet;
					}
					channel->last = packet;
				}
				channel->our_intents[intent].fill = 0;
				glink_say(GLINK_DONE_REUSE, channel->ours, message.param2, NULL, 0);
			}
			break;
		}
		case GLINK_READ_NOTIFY:
			glink_advance(length);
			mpss_ring(IPCC_GLINK);
			break;
		case GLINK_CLOSE:
			glink_advance(length);
			glink_say(GLINK_CLOSE_ACK, message.param1, 0, NULL, 0);
			if ((channel = glink_theirs(message.param1)) != NULL) {
				printf("mpss: glink: THE DSP CLOSES \"%s\"\n", channel->name);
				channel->open = false;
				channel->theirs = 0;
			}
			break;
		case GLINK_CLOSE_ACK:
		case GLINK_SIGNALS:
			glink_advance(length);
			break;
		default:
			printf("mpss: glink: A MESSAGE THIS DOES NOT KNOW (%u, %u, %#x): nothing more is read\n", message.command,
			    message.param1, message.param2);
			glink.broken = true;
			return;
		}
		for (unsigned c = 0; c < CHANNELS; c++) {
			channel = &glink.channel[c];
			if (channel->theirs != 0 && channel->acknowledged && !channel->open) {
				channel->open = true;
				printf("mpss: glink: THE CHANNEL \"%s\" IS OPEN both ways (ours %u, the DSP's %u); telling the DSP our intents\n",
				    channel->name, channel->ours, channel->theirs);
				for (unsigned i = 0; i < 3; i++) {
					for (unsigned n = 0; n < channel->intents[i].count; n++) {
						glink_offer(channel, channel->intents[i].size);
					}
				}
			}
		}
	}
}

/* One whole message to the DSP on a channel; waits up to five seconds for an intent of the DSP's that it fits. */
static int
glink_send(struct glink_channel *channel, const void *data, uint32_t length)
{
	struct {
		struct glink_message message;
		uint32_t size, left;
	} header = { { GLINK_DATA, (uint16_t)channel->ours, 0 }, length, 0 };
	bool asked = false, fits;
	int found = -1;

	lck_mtx_lock(&glink_lock);
	if (glink.up && length + sizeof(header) + 8 > glink.ours_size - GLINK_RESERVE) {
		lck_mtx_unlock(&glink_lock);
		return EMSGSIZE;
	}
	for (unsigned waited = 0;; waited++) {
		glink_pump();
		if (!glink.up || !channel->open || glink.broken) {
			lck_mtx_unlock(&glink_lock);
			return ENOTCONN;
		}
		found = -1;
		fits = false;
		for (unsigned n = 0; n < sizeof(channel->their_intents) / sizeof(channel->their_intents[0]); n++) {
			if (!channel->their_intents[n].there || channel->their_intents[n].size < length) {
				continue;
			}
			fits = true;
			if (!channel->their_intents[n].in_use &&
			    (found < 0 || channel->their_intents[n].size < channel->their_intents[found].size)) {
				found = (int)n;
			}
		}
		if (found >= 0 && glink_room() >= ((length + sizeof(header) + 7) & ~7u)) {
			break;
		}
		if (!fits && !asked) {
			channel->request_answered = false;
			glink_say(GLINK_INTENT_REQUEST, channel->ours, length, NULL, 0);
			asked = true;
		}
		if (waited >= 5000 || (!fits && asked && channel->request_answered && !channel->request_granted)) {
			lck_mtx_unlock(&glink_lock);
			return found < 0 ? ENOBUFS : EAGAIN;
		}
		lck_mtx_unlock(&glink_lock);
		sleep_ms(1);
		lck_mtx_lock(&glink_lock);
	}
	channel->their_intents[found].in_use = true;
	header.message.param2 = channel->their_intents[found].id;
	glink_put(&header, sizeof(header), data, length);
	lck_mtx_unlock(&glink_lock);
	return 0;
}

/* ---- QRTR: the router's datagrams, and ports of ours (hakios_wifi.c) ------------------------------ */

/*
 * The channel carries Qualcomm IPC router datagrams, each with a header naming sender (node, port),
 * receiver and kind. The control port announces the modem's services ("new server": service,
 * instance, node, port) and their removal. We are node 1 (Linux's default, and this phone's
 * Android); the modem names itself in what it sends. The kernel interface is sys/board/qrtr.h: the
 * four calls at the end of this section, used by the QMI helpers (hakios_qmi.c).
 */
#define HAKIOS_QRTR_MAX        8192
#define QRTR_FIRST_PORT         0x4000u

struct hakios_qrtr_port {
	uint32_t number;
	hakios_qrtr_receive_t receive;
	hakios_qrtr_server_t server;
	void *context;
	struct {
		uint32_t service, instance;
		bool asked;
		bool fresh;
	} lookups[4];
};

static LCK_MTX_DECLARE(qrtr_lock, &mpss_lock_group);
static LCK_MTX_DECLARE(qrtr_calling, &mpss_lock_group);
static struct hakios_qrtr_port qrtr_ports[16];
static struct {
	uint32_t service, instance, node, port;
	bool there;
} qrtr_servers[64];
static uint32_t qrtr_peer;
static bool qrtr_peer_known;
static uint32_t qrtr_next_port = QRTR_FIRST_PORT, qrtr_in, qrtr_out, qrtr_hellos, qrtr_lookups;
static thread_t link_thread_is;

/* The local services published on HELLO and lookup. */
static struct {
	uint32_t service, instance, port;
} our_servers[4];
static uint32_t rmtfs_requests, rmtfs_reads, rmtfs_writes, rmtfs_sectors_read, rmtfs_sectors_written, rmtfs_refused;
static uint32_t tftp_requests, tftp_served, tftp_refused, servreg_requests;

/* One datagram out, of any type. */
static int
qrtr_out_packet(uint32_t type, uint32_t from_port, uint32_t to_node, uint32_t to_port, const void *data, uint32_t length)
{
	uint32_t padded = (length + 3) & ~3u;
	struct qrtr_header *packet;
	int error;

	if (length == 0 || length > HAKIOS_QRTR_MAX) {
		return EMSGSIZE;
	}
	packet = kalloc_data(sizeof(*packet) + padded, Z_WAITOK | Z_ZERO);
	if (packet == NULL) {
		return ENOMEM;
	}
	packet->version = 1;
	packet->type = type;
	packet->from_node = QRTR_US;
	packet->from_port = from_port;
	packet->size = length;
	packet->to_node = to_node;
	packet->to_port = to_port;
	memcpy(packet + 1, data, length);
	error = glink_send(&glink.channel[CHANNEL_QRTR], packet, (uint32_t)sizeof(*packet) + padded);
	kfree_data(packet, sizeof(*packet) + padded);
	qrtr_out += error == 0;
	return error;
}

static bool
qrtr_matches(uint32_t service, uint32_t instance, unsigned server)
{
	return qrtr_servers[server].there && qrtr_servers[server].service == service &&
	       (instance == 0 || qrtr_servers[server].instance == instance);
}

/* Everybody who looked a service up is told that it has come, or gone. From the link's thread. */
static void
qrtr_tell(uint32_t service, uint32_t instance, uint32_t node, uint32_t port, bool arrived)
{
	for (unsigned p = 0; p < sizeof(qrtr_ports) / sizeof(qrtr_ports[0]); p++) {
		for (unsigned l = 0; l < 4; l++) {
			hakios_qrtr_server_t server = NULL;
			void *context;

			lck_mtx_lock(&qrtr_lock);
			if (qrtr_ports[p].number != 0 && qrtr_ports[p].lookups[l].asked && !qrtr_ports[p].lookups[l].fresh &&
			    qrtr_ports[p].lookups[l].service == service &&
			    (qrtr_ports[p].lookups[l].instance == 0 || qrtr_ports[p].lookups[l].instance == instance)) {
				server = qrtr_ports[p].server;
			}
			context = qrtr_ports[p].context;
			lck_mtx_unlock(&qrtr_lock);
			if (server != NULL) {
				server(context, arrived, service, instance & 0xff, instance >> 8, node, port);
			}
		}
	}
}

static void qrtr_announce(uint32_t node, unsigned server, bool end);
static void qrtr_announce_all(uint32_t node);
static void tftp_poll(void);
static void tftp_reset(void);
static void wcn3990_pdr_poll(void);

/* The control port tracks announcements and serves lookups. */
static void
qrtr_control(const struct qrtr_header *header, const struct qrtr_control *control)
{
	struct qrtr_control hello = { .command = QRTR_HELLO };
	int found = -1, error;

	switch (control->command) {
	case QRTR_HELLO:
		if (qrtr_hellos != 0) {
			break;
		}
		error = qrtr_out_packet(QRTR_HELLO, QRTR_CONTROL, header->from_node, QRTR_CONTROL, &hello, sizeof(hello));
		printf("mpss: qrtr: HELLO FROM NODE %u; ours to it: %s\n", header->from_node, error == 0 ? "SENT" : "NOT SENT");
		if (error != 0) {
			break;
		}
		qrtr_hellos++;
		qrtr_peer = header->from_node;
		qrtr_peer_known = true;
		qrtr_announce_all(header->from_node);
		break;
	case QRTR_NEW_SERVER:
		if (control->words[0] == 0 || control->words[3] == 0) {
			break;
		}
		lck_mtx_lock(&qrtr_lock);
		for (unsigned i = 0; i < sizeof(qrtr_servers) / sizeof(qrtr_servers[0]); i++) {
			if (qrtr_servers[i].there && qrtr_servers[i].node == control->words[2] && qrtr_servers[i].port == control->words[3]) {
				found = (int)i;
				break;
			}
			if (!qrtr_servers[i].there && found < 0) {
				found = (int)i;
			}
		}
		if (found >= 0) {
			qrtr_servers[found].there = true;
			qrtr_servers[found].service = control->words[0];
			qrtr_servers[found].instance = control->words[1];
			qrtr_servers[found].node = control->words[2];
			qrtr_servers[found].port = control->words[3];
		}
		lck_mtx_unlock(&qrtr_lock);
		printf("mpss: qrtr: a service: %u (%#x), version %u, instance %u, at node %u port %u\n", control->words[0],
		    control->words[0], control->words[1] & 0xff, control->words[1] >> 8, control->words[2], control->words[3]);
		if (control->words[0] == 43 && control->words[1] == 0x1202) {
			printf("qrtr: modem SSCTL v2 available at %u:%u\n", control->words[2], control->words[3]);
		}
		qrtr_tell(control->words[0], control->words[1], control->words[2], control->words[3], true);
		break;
	case QRTR_DEL_CLIENT:
	case QRTR_DEL_SERVER:
	case QRTR_BYE: {
		bool bye = control->command == QRTR_BYE;
		unsigned word = control->command == QRTR_DEL_CLIENT ? 0 : 2;
		uint32_t node = bye ? header->from_node : control->words[word];

		for (unsigned i = 0; i < sizeof(qrtr_servers) / sizeof(qrtr_servers[0]); i++) {
			bool gone;

			lck_mtx_lock(&qrtr_lock);
			gone = qrtr_servers[i].there && qrtr_servers[i].node == node &&
			    (bye || qrtr_servers[i].port == control->words[word + 1]);
			qrtr_servers[i].there = qrtr_servers[i].there && !gone;
			lck_mtx_unlock(&qrtr_lock);
			if (gone) {
				printf("mpss: qrtr: service %u at node %u port %u has gone\n", qrtr_servers[i].service, qrtr_servers[i].node,
				    qrtr_servers[i].port);
				qrtr_tell(qrtr_servers[i].service, qrtr_servers[i].instance, qrtr_servers[i].node, qrtr_servers[i].port, false);
			}
		}
		break;
	}
	case QRTR_NEW_LOOKUP: {
		unsigned matches = 0;

		for (unsigned i = 0; i < sizeof(our_servers) / sizeof(our_servers[0]); i++) {
			if (our_servers[i].port != 0 && (control->words[0] == 0 || our_servers[i].service == control->words[0]) &&
			    (control->words[1] == 0 || our_servers[i].instance == control->words[1])) {
				qrtr_announce(header->from_node, i, false);
				matches++;
			}
		}
		qrtr_announce(header->from_node, 0, true);
		printf("mpss: qrtr: the modem looks for service %u (%#x), instance %u: %u of ours\n", control->words[0],
		    control->words[0], control->words[1], matches);
		break;
	}
	default:
		break;
	}
}

/* A message from the channel: one datagram. From the link's thread. */
static void
qrtr_input(const uint8_t *data, uint32_t length)
{
	struct qrtr_header header;
	hakios_qrtr_receive_t receive = NULL;
	void *context = NULL;
	uint32_t at;

	enum qrtr_frame_result decoded = qrtr_frame(data, length, &header, &at);

	if (decoded != QRTR_FRAME_OK) {
		printf("qrtr: invalid frame (%u bytes, decode status %u)\n", length, decoded);
		return;
	}
	qrtr_in++;
	if (header.type == QRTR_RESUME_TX) {
		return;
	}
	if (header.confirm) {
		struct qrtr_control resume = { .command = QRTR_RESUME_TX, .words = { header.to_node, header.to_port } };

		qrtr_out_packet(QRTR_RESUME_TX, header.to_port, header.from_node, header.from_port, &resume, sizeof(resume));
	}
	if (header.to_port == QRTR_CONTROL || header.type == QRTR_HELLO || header.type == QRTR_BYE ||
	    header.type == QRTR_NEW_SERVER || header.type == QRTR_DEL_SERVER || header.type == QRTR_DEL_CLIENT ||
	    header.type == QRTR_NEW_LOOKUP) {
		struct qrtr_control control = { 0 };

		if (header.size < sizeof(control.command)) {
			return;
		}
		memcpy(&control, data + at, MIN(header.size, sizeof(control)));
		size_t minimum = sizeof(control.command);

		switch (control.command) {
		case QRTR_NEW_SERVER:
		case QRTR_DEL_SERVER:
			minimum = sizeof(control);
			break;
		case QRTR_DEL_CLIENT:
		case QRTR_NEW_LOOKUP:
			minimum += 2 * sizeof(control.words[0]);
			break;
		}
		if (header.size < minimum) {
			printf("qrtr: short control %#x from node %u (%u bytes)\n", control.command, header.from_node, header.size);
			return;
		}
		qrtr_control(&header, &control);
		return;
	}
	lck_mtx_lock(&qrtr_lock);
	for (unsigned p = 0; p < sizeof(qrtr_ports) / sizeof(qrtr_ports[0]); p++) {
		if (qrtr_ports[p].number == header.to_port && header.type == QRTR_DATA) {
			receive = qrtr_ports[p].receive;
			context = qrtr_ports[p].context;
		}
	}
	lck_mtx_unlock(&qrtr_lock);
	if (receive != NULL) {
		receive(context, header.from_node, header.from_port, data + at, header.size);
	} else if (qrtr_in <= 64) {
		printf("mpss: qrtr: a datagram of %u bytes from node %u port %u to our port %u: nobody here listens there\n", header.size,
		    header.from_node, header.from_port, header.to_port);
	}
}

/* Lookups made since the last look are told of the services that were there before them. From the link's thread. */
static void
qrtr_fresh(void)
{
	for (unsigned p = 0; p < sizeof(qrtr_ports) / sizeof(qrtr_ports[0]); p++) {
		for (unsigned l = 0; l < 4; l++) {
			hakios_qrtr_server_t server;
			uint32_t service, instance;
			void *context;

			lck_mtx_lock(&qrtr_lock);
			if (qrtr_ports[p].number == 0 || !qrtr_ports[p].lookups[l].fresh) {
				lck_mtx_unlock(&qrtr_lock);
				continue;
			}
			qrtr_ports[p].lookups[l].fresh = false;
			server = qrtr_ports[p].server;
			service = qrtr_ports[p].lookups[l].service;
			instance = qrtr_ports[p].lookups[l].instance;
			context = qrtr_ports[p].context;
			lck_mtx_unlock(&qrtr_lock);
			for (unsigned i = 0; i < sizeof(qrtr_servers) / sizeof(qrtr_servers[0]) && server != NULL; i++) {
				if (qrtr_matches(service, instance, i)) {
					server(context, true, qrtr_servers[i].service, qrtr_servers[i].instance & 0xff,
					    qrtr_servers[i].instance >> 8, qrtr_servers[i].node, qrtr_servers[i].port);
				}
			}
		}
	}
}

static struct hakios_qrtr_port *
qrtr_open(hakios_qrtr_receive_t receive, hakios_qrtr_server_t server, void *context)
{
	struct hakios_qrtr_port *port = NULL;

	lck_mtx_lock(&qrtr_lock);
	for (unsigned p = 0; p < sizeof(qrtr_ports) / sizeof(qrtr_ports[0]) && port == NULL; p++) {
		if (qrtr_ports[p].number == 0) {
			port = &qrtr_ports[p];
			bzero(port, sizeof(*port));
			port->number = qrtr_next_port++;
			port->receive = receive;
			port->server = server;
			port->context = context;
		}
	}
	lck_mtx_unlock(&qrtr_lock);
	return port;
}

static int
qrtr_send(struct hakios_qrtr_port *port, uint32_t node, uint32_t to, const void *data, size_t length)
{
	if (port == NULL || port->number == 0 || length > HAKIOS_QRTR_MAX) {
		return EINVAL;
	}
	return qrtr_out_packet(QRTR_DATA, port->number, node, to, data, (uint32_t)length);
}

static int
qrtr_lookup(struct hakios_qrtr_port *port, uint32_t service, uint32_t version, uint32_t instance)
{
	int error = ENOSPC;

	lck_mtx_lock(&qrtr_lock);
	for (unsigned l = 0; l < 4 && error != 0 && port != NULL && port->number != 0; l++) {
		if (!port->lookups[l].asked) {
			port->lookups[l].service = service;
			port->lookups[l].instance = instance != 0 ? (version & 0xff) | instance << 8 : 0;
			port->lookups[l].asked = true;
			port->lookups[l].fresh = true;
			error = 0;
		}
	}
	lck_mtx_unlock(&qrtr_lock);
	return error;
}

static void
qrtr_close(struct hakios_qrtr_port *port)
{
	struct qrtr_control gone = { .command = QRTR_DEL_CLIENT, .words = { QRTR_US, port ? port->number : 0 } };
	bool outside = current_thread() != link_thread_is;

	if (port == NULL || port->number == 0) {
		return;
	}
	if (outside) {
		lck_mtx_lock(&qrtr_calling);
	}
	lck_mtx_lock(&qrtr_lock);
	port->number = 0;
	lck_mtx_unlock(&qrtr_lock);
	if (outside) {
		lck_mtx_unlock(&qrtr_calling);
	}
	if (qrtr_peer_known && glink.channel[CHANNEL_QRTR].open) {
		qrtr_out_packet(QRTR_DEL_CLIENT, gone.words[1], qrtr_peer, QRTR_CONTROL, &gone, sizeof(gone));
	}
}

static const struct hakios_qrtr_ops qrtr_ops = { .open = qrtr_open, .send = qrtr_send, .lookup = qrtr_lookup, .close = qrtr_close };

/* The modem's QRTR for the rest of the kernel: NULL until the link is up (sys/board/qrtr.h). */
const struct hakios_qrtr_ops *
hakios_mpss_qrtr(void)
{
	return glink.channel[CHANNEL_QRTR].open ? &qrtr_ops : NULL;
}

/* ---- the link's thread ----------------------------------------------------------------------------- */

static volatile bool link_wanted, link_runs;

/* Everything the modem says once it runs: its SMP2P item, its queue, and from that the datagrams, handed on from here. */
static void
link_thread(__unused void *parameter, __unused wait_result_t result)
{
	struct smp2p words, last;
	struct glink_packet *packet;
	bool gave_up = false, active = true;

	bzero(&last, sizeof(last));
	dsp_words(&last);
	while (link_wanted) {
		if (!active && hakios_display_dark()) {
			hakios_display_sleep_ms(1000);
		} else {
			sleep_us(1000);
		}
		active = false;
		doorbells();
		if (dsp_words(&words) && memcmp(&words, &last, sizeof(words)) != 0) {
			active = true;
			last = words;
			dsp_listen(&words);
			if ((dsp_state(&words) & DSP_FATAL) && !gave_up) {
				gave_up = true;
				printf("mpss: link: THE MODEM SAYS IT HAS GIVEN UP (\"slave-kernel\" = %#x)\n", dsp_state(&words));
				show_crash_reason();
			}
		}
		while (link_wanted) {
			struct glink_channel *channel = &glink.channel[CHANNEL_QRTR];
			uint32_t heard;

			lck_mtx_lock(&glink_lock);
			heard = glink.heard;
			glink_pump();
			if (glink.heard != heard) {
				active = true;
			}
			packet = channel->first;
			if (packet != NULL) {
				channel->first = packet->next;
				channel->last = channel->first == NULL ? NULL : channel->last;
			}
			lck_mtx_unlock(&glink_lock);
			if (packet == NULL) {
				break;
			}
			active = true;
			lck_mtx_lock(&qrtr_calling);
			qrtr_input(packet->data, packet->length);
			lck_mtx_unlock(&qrtr_calling);
			kfree_data(packet, sizeof(*packet) + packet->length);
		}
		if (!link_wanted) {
			break;
		}
		lck_mtx_lock(&qrtr_calling);
		qrtr_fresh();
		wcn3990_pdr_poll();
		tftp_poll();
		lck_mtx_unlock(&qrtr_calling);
	}
	tftp_reset();
	link_runs = false;
	thread_terminate(current_thread());
}

/* The link given up, before the modem is stopped: Linux too takes GLINK down first and tells the modem nothing of it. */
static void
link_stop(void)
{
	struct glink_packet *packet;

	if (link_runs) {
		link_wanted = false;
		for (unsigned ms = 0; ms < 2000 && link_runs; ms++) {
			sleep_ms(1);
		}
		printf("mpss: link: %s; GLINK said %u and heard %u messages, QRTR sent %u and received %u datagrams; its doorbells heard: "
		    "GLINK %u, SMP2P %u; rmtfs: %u requests, %u reads (%u sectors), %u writes (%u sectors), %u refused\n", link_runs ?
		    "THE THREAD DOES NOT END" : "down", glink.said, glink.heard, qrtr_out, qrtr_in, doorbell.glink, doorbell.smp2p,
		    rmtfs_requests, rmtfs_reads, rmtfs_sectors_read, rmtfs_writes, rmtfs_sectors_written, rmtfs_refused);
		printf("mpss: link: tftp: %u requests, %u served whole, %u refused; the registry: %u questions\n", tftp_requests, tftp_served,
		    tftp_refused, servreg_requests);
	}
	lck_mtx_lock(&glink_lock);
	glink.up = false;
	for (unsigned c = 0; c < CHANNELS; c++) {
		struct glink_channel *channel = &glink.channel[c];

		channel->open = false;
		while ((packet = channel->first) != NULL) {
			channel->first = packet->next;
			kfree_data(packet, sizeof(*packet) + packet->length);
		}
		channel->last = NULL;
	}
	lck_mtx_unlock(&glink_lock);
	lck_mtx_lock(&qrtr_lock);
	bzero(qrtr_servers, sizeof(qrtr_servers));
	qrtr_peer = 0;
	qrtr_peer_known = false;
	lck_mtx_unlock(&qrtr_lock);
}

/* ---- the modem's file systems: RMTFS, a service of ours on QRTR ----------------------------------- */

/*
 * The modem keeps its own files -- its settings, its calibration, what it has learnt of the
 * networks -- on four partitions of the phone's storage, which it cannot reach itself: the
 * application processor reads and writes them for it, through QMI service 14, "RMTFS" (Linux:
 * github.com/linux-msm/rmtfs, which this follows). Until that service is there the modem offers
 * nothing beyond SSCTL and its service registry (service 43 and 66: what the first run saw), and
 * waits. The modem opens a file by path (/boot/modem_fs1 and so on), asks for a buffer (2.5 MB
 * of memory both can reach: dt qcom,rmtfs_sharedmem@0; TrustZone is asked to let the modem into
 * it, as Linux's rmtfs_mem and Android's sharedmem do, and out again when it is shut down), and
 * then reads and writes sectors of 512 bytes through that buffer.
 *
 * Here the four partitions are read whole into memory of ours when the steps begin (the phone's
 * storage through the loader, hakios_ufs.c: ufs=2, which the ordinary run has), the modem is
 * served out of that, and what it writes goes into that memory and no further: the storage is
 * not written. The modem is content with that for a run; what it would have saved is lost when
 * the run ends, as the next run reads the partitions afresh.
 *
 * QRTR's name service is the application processor's job as well (Linux: net/qrtr/ns.c): the
 * modem is told of our service when it says hello and when it looks for one, with an empty
 * "new server" to end an answer to a lookup, as Linux ends it.
 */
#define RMTFS_SERVICE           14
#define RMTFS_VERSION           1
#define RMTFS_INSTANCE          0
#define RMTFS_SECTOR            512
#define RMTFS_NABU_SIZE         0x300000u       /* stock rmtfs_sharedmem: dynamic, with guards */
#define RMTFS_OPEN              1
#define RMTFS_CLOSE             2
#define RMTFS_RW_IOVEC          3
#define RMTFS_ALLOC_BUFF        4
#define RMTFS_GET_DEV_ERROR     5
#define QMI_REQUEST             0
#define QMI_RESPONSE            2
#define QMI_RESULT_FAILURE      1
#define QMI_ERR_INTERNAL        1
#define QMI_ERR_MALFORMED       2
#define SCM_MP_ASSIGN           SCM_CALL(0xc, 0x16)
#define SCM_ASSIGN_ARGUMENTS    0x1117
#define VMID_HLOS               3
#define VMID_MSS_MSA            15
#define VMID_NAV                0x2b
#define VM_PERM_RW              6

static struct {
	const char *path, *partition;
	uint8_t *data;
	uint64_t size;
	bool open;
} rmtfs_files[4] = {
	{ .path = "/boot/modem_fs1", .partition = "modemst1" },
	{ .path = "/boot/modem_fs2", .partition = "modemst2" },
	{ .path = "/boot/modem_fsc", .partition = "fsc" },
	{ .path = "/boot/modem_fsg", .partition = "fsg" },
};
static struct hakios_qrtr_port *rmtfs_port;
static vm_offset_t rmtfs_buffer;
static volatile uint8_t *rmtfs_window;
static uint64_t rmtfs_buffer_pa;
static uint32_t rmtfs_buffer_size;
static vm_offset_t rmtfs_nabu_allocation;
static bool rmtfs_shared;

static void
rmtfs_discard(void)
{
	for (unsigned f = 0; f < 4; f++) {
		if (rmtfs_files[f].data != NULL) {
			kfree_data(rmtfs_files[f].data, rmtfs_files[f].size);
			rmtfs_files[f].data = NULL;
		}
		rmtfs_files[f].size = 0;
		rmtfs_files[f].open = false;
	}
}

static unsigned
rmtfs_load(void)
{
	unsigned loaded = 0;
	int (*read_partition)(const char *, uint64_t, uint8_t *, uint64_t, uint64_t *) =
	    hakios_ufs_read_partition;

	rmtfs_discard();
	for (unsigned f = 0; f < 4; f++) {
		uint64_t size = 0;
		int error = read_partition(rmtfs_files[f].partition, 0, NULL, 0, &size);

		if (error != 0 || size == 0 || size > (64u << 20)) {
			printf("rmtfs: %s unavailable (error %d, size %llu)\n", rmtfs_files[f].partition, error, size);
			continue;
		}
		rmtfs_files[f].data = kalloc_data(size, Z_WAITOK);
		rmtfs_files[f].size = rmtfs_files[f].data == NULL ? 0 : size;
		if (rmtfs_files[f].data == NULL) {
			printf("mpss: %u: no memory for %s (%llu bytes)\n", step, rmtfs_files[f].partition, size);
			continue;
		}
		error = read_partition(rmtfs_files[f].partition, 0, rmtfs_files[f].data, size, NULL);
		if (error != 0) {
			printf("rmtfs: %s read error %d\n", rmtfs_files[f].partition, error);
			kfree_data(rmtfs_files[f].data, size);
			rmtfs_files[f].data = NULL;
			rmtfs_files[f].size = 0;
			continue;
		}
		printf("rmtfs: %s (%s) read into RAM (%llu bytes)\n", rmtfs_files[f].partition, rmtfs_files[f].path, size);
		loaded++;
	}
	return loaded;
}

/*
 * RMTFS IOVEC carries 32-bit physical addresses. Nabu's stock DT requests a
 * 3 MiB dynamic allocation with guard pages. Redwood uses its existing 2.5 MiB
 * window in the unused CDSP reservation.
 */

/*
 * A piece of the loader's lowdma reservation below 4 GiB (boot-arg lowdma=, lowdma_mb=): the
 * display's MiniIOSurface.cpp hands it out, because the VM's own free memory below 4 GiB is
 * never in one piece this big on hotdogb ("scanout: no piece 0 of 5904 KB below 4 GB").
 * Returns its physical address, 0 when none is left; *(descriptor) keeps it.
 */
extern uint64_t hakios_display_low_alloc(vm_size_t bytes, void **descriptor, uint8_t **kaddr);

static bool
rmtfs_buffer_make(void)
{
	kern_return_t kr = KERN_SUCCESS;
	static void *low_piece;         /* the lowdma piece, held for good */

	if (rmtfs_window != NULL) {
		return true;
	}
	rmtfs_buffer_size = RMTFS_NABU_SIZE;
	for (unsigned attempt = 0; attempt < 8; attempt++) {
		if (attempt != 0) {
			sleep_ms(50);
		}
		kr = kmem_alloc_contig(kernel_map, &rmtfs_nabu_allocation, rmtfs_buffer_size + 2 * PAGE_SIZE,
		    PAGE_MASK, UINT32_MAX >> PAGE_SHIFT, 0, KMA_KOBJECT | KMA_ZERO | KMA_DATA,
		    VM_KERN_MEMORY_IOKIT);
		if (kr == KERN_SUCCESS) {
			break;
		}
	}
	if (kr == KERN_SUCCESS) {
		vm_offset_t start = rmtfs_nabu_allocation + PAGE_SIZE;

		FlushPoC_DcacheRegion(start, rmtfs_buffer_size);
		rmtfs_buffer_pa = kvtophys(start);
	} else {
		uint64_t at = hakios_display_low_alloc(rmtfs_buffer_size, &low_piece, NULL);

		printf("rmtfs: %u bytes below 4 GiB not in the VM's reach (kmem_alloc_contig %d); the loader's lowdma gives %#llx\n",
		    rmtfs_buffer_size, kr, (unsigned long long)at);
		if (at == 0 || (at & PAGE_MASK) != 0 || at + rmtfs_buffer_size > 0x100000000ull) {
			return false;
		}
		rmtfs_buffer_pa = at;
	}
	rmtfs_window = (volatile uint8_t *)ml_io_map_unmappable((vm_offset_t)rmtfs_buffer_pa, rmtfs_buffer_size, VM_WIMG_WCOMB);
	if (rmtfs_window == NULL) {
		printf("rmtfs: shared buffer at %#llx cannot be mapped\n", rmtfs_buffer_pa);
		if (rmtfs_nabu_allocation != 0) {
			rmtfs_release();
		}
		return false;
	}
	rmtfs_buffer = (vm_offset_t)rmtfs_window;
	for (uint32_t i = 0; i < rmtfs_buffer_size; i += 8) {
		*(volatile uint64_t *)(rmtfs_window + i) = 0;
	}
	settle();
	printf("rmtfs: %u bytes at %#llx (%s)\n", rmtfs_buffer_size, rmtfs_buffer_pa,
	    rmtfs_nabu_allocation != 0 ? "guarded allocation for stock Nabu rmtfs" : "piece of the loader's lowdma below 4 GiB");
	return true;
}

/*
 * TrustZone asked to let the modem into the buffer (Linux's qcom_scm_assign_mem(): the memory, who
 * has it now, who is to have it and how), or, with `in` false, out of it again.
 */
static bool
rmtfs_share(bool in)
{
	struct {
		uint64_t address, size;
		uint64_t pad0[6];
		uint32_t sources[3];
		uint32_t pad1[13];
		struct {
			uint32_t vmid, permission;
			uint64_t context;
			uint32_t context_size, unused;
		} destinations[3];
		uint8_t pad2[40];
		uint64_t more[7];
	} *page;
	vm_offset_t memory = 0;
	uint64_t answer = ~0ull, pa;
	unsigned sources, destinations;
	int32_t result;

	if (rmtfs_buffer == 0 || rmtfs_shared == in) {
		return rmtfs_buffer != 0;
	}
	if (kmem_alloc(kernel_map, &memory, PAGE_SIZE, KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		return false;
	}
	page = (void *)memory;
	page->address = rmtfs_buffer_pa;
	page->size = rmtfs_buffer_size;
	if (in) {
		page->sources[0] = VMID_HLOS;
		sources = 1;
		page->destinations[0].vmid = VMID_HLOS;
		page->destinations[0].permission = VM_PERM_RW;
		page->destinations[1].vmid = VMID_MSS_MSA;
		page->destinations[1].permission = VM_PERM_RW;
		page->destinations[2].vmid = VMID_NAV;
		page->destinations[2].permission = VM_PERM_RW;
		destinations = 2;
	} else {
		page->sources[0] = VMID_HLOS;
		page->sources[1] = VMID_MSS_MSA;
		page->sources[2] = VMID_NAV;
		sources = 2;
		page->destinations[0].vmid = VMID_HLOS;
		page->destinations[0].permission = VM_PERM_RW;
		destinations = 1;
	}
	pa = kvtophys(memory);
	page->more[0] = sources * 4;
	page->more[1] = pa + 128;
	page->more[2] = destinations * sizeof(page->destinations[0]);
	page->more[3] = 0;
	for (vm_offset_t line = memory; line < memory + PAGE_SIZE; line += 64) {
		__asm__ volatile ("dc civac, %0" : : "r" (line) : "memory");
	}
	settle();
	announce(in ? "ask TrustZone to let the modem into our buffer for its files (the memory assigned to HLOS and MSS, both "
	    "read and write)" : "ask TrustZone to take the buffer back from the modem (assigned to HLOS alone)");
	result = scm(in ? "to share the buffer with the modem" : "to take the buffer back", SCM_MP_ASSIGN, SCM_ASSIGN_ARGUMENTS, pa, 16,
	    pa + 64, pa + 240, &answer);
	kmem_free(kernel_map, memory, PAGE_SIZE);
	if (result != 0 || answer != 0) {
		printf("mpss: %u: TRUSTZONE DOES NOT %s: the call returns %d, its answer is %#llx\n", step, in ? "SHARE THE BUFFER" :
		    "TAKE THE BUFFER BACK", result, answer);
		return false;
	}
	rmtfs_shared = in;
	printf("rmtfs: %s %#llx+%#x\n", in ? "shared" : "reclaimed", rmtfs_buffer_pa, rmtfs_buffer_size);
	if (in && option("modem_share_test")) {
		tell("mpss: %u: about to write a word into the shared buffer at %#llx, and read it back\n", step, rmtfs_buffer_pa + 0x200);
		*(volatile uint32_t *)(rmtfs_window + 0x200) = 0x52545346;
		settle();
		tell("mpss: %u: the shared buffer takes our write: it reads %#x\n", step, *(volatile uint32_t *)(rmtfs_window + 0x200));
	}
	return true;
}

static bool
rmtfs_release(void)
{
	if (link_runs || (rmtfs_shared && !rmtfs_share(false))) {
		return false;
	}
	if (rmtfs_nabu_allocation != 0 || rmtfs_window != NULL) {
		if (rmtfs_buffer != 0) {
			ml_io_unmap(rmtfs_buffer, rmtfs_buffer_size);
		}
		if (rmtfs_nabu_allocation != 0) {
			kmem_free(kernel_map, rmtfs_nabu_allocation, rmtfs_buffer_size + 2 * PAGE_SIZE);
		}
		rmtfs_nabu_allocation = rmtfs_buffer = 0;
		rmtfs_window = NULL;
		rmtfs_buffer_pa = 0;
	}
	return true;
}

/* A TLV of a QMI message: its value and length, or NULL. */
static const uint8_t *
qmi_tlv(const uint8_t *m, size_t length, uint8_t type, uint16_t *size)
{
	for (size_t at = 7; at + 3 <= length;) {
		uint16_t n = (uint16_t)(m[at + 1] | m[at + 2] << 8);

		if (at + 3 + n > length) {
			return NULL;
		}
		if (m[at] == type) {
			*size = n;
			return m + at + 3;
		}
		at += 3 + n;
	}
	return NULL;
}

static uint32_t
le32(const uint8_t *p)
{
	return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* The modem's request for its files: answered, the one TLV the answer carries besides the result made here. From the link's thread. */
static void
rmtfs_receive(__unused void *context, uint32_t node, uint32_t port, const void *data, size_t length)
{
	const uint8_t *m = data, *value;
	uint8_t answer[64], *tlv;
	uint16_t message, size = 0, result = 0, error = 0, extra = 0;
	unsigned file = 4;

	if (length < 7 || m[0] != QMI_REQUEST) {
		return;
	}
	message = (uint16_t)(m[3] | m[4] << 8);
	rmtfs_requests++;
	printf("rmtfs: request %#x txn %u from %u:%u (%zu bytes)\n", message, m[1] | m[2] << 8, node, port, length);
	bzero(answer, sizeof(answer));
	answer[0] = QMI_RESPONSE;
	answer[1] = m[1];
	answer[2] = m[2];
	answer[3] = m[3];
	answer[4] = m[4];
	tlv = answer + 7 + 7;
	if (length - 7 != (size_t)(m[5] | m[6] << 8)) {
		result = QMI_RESULT_FAILURE;
		error = QMI_ERR_MALFORMED;
		goto respond;
	}
	value = qmi_tlv(m, length, 1, &size);
	if (message != RMTFS_OPEN) {
		if (value != NULL && size == 4 && le32(value) >= 1 && le32(value) <= 4) {
			file = le32(value) - 1;
		}
		if (file == 4 || !rmtfs_files[file].open) {
			result = QMI_RESULT_FAILURE;
			error = QMI_ERR_INTERNAL;
			goto respond;
		}
	}
	switch (message) {
	case RMTFS_OPEN:

		value = qmi_tlv(m, length, 1, &size);
		for (unsigned f = 0; value != NULL && f < 4; f++) {
			if (size == strlen(rmtfs_files[f].path) && memcmp(value, rmtfs_files[f].path, size) == 0) {
				file = f;
			}
		}
		if (file == 4 || rmtfs_files[file].data == NULL) {
			printf("mpss: rmtfs: the modem opens \"%.*s\": NOT HERE\n", value != NULL ? (int)(size < 64 ? size : 64) : 0,
			    value != NULL ? (const char *)value : "");
			result = QMI_RESULT_FAILURE;
			error = QMI_ERR_INTERNAL;
			rmtfs_refused++;
			break;
		}
		rmtfs_files[file].open = true;
		printf("mpss: rmtfs: the modem opens %s (%s, %llu bytes): caller %u\n", rmtfs_files[file].path, rmtfs_files[file].partition,
		    rmtfs_files[file].size, file + 1);
		tlv[0] = 0x10;
		tlv[1] = 4;
		tlv[2] = 0;
		tlv[3] = (uint8_t)(file + 1);
		extra = 7;
		break;
	case RMTFS_CLOSE:
		value = qmi_tlv(m, length, 1, &size);
		file = value != NULL && size == 4 && le32(value) >= 1 && le32(value) <= 4 ? le32(value) - 1 : 4;
		if (file < 4) {
			rmtfs_files[file].open = false;
			printf("mpss: rmtfs: the modem closes %s\n", rmtfs_files[file].path);
		}
		break;
	case RMTFS_ALLOC_BUFF:
		value = qmi_tlv(m, length, 2, &size);
		if (value == NULL || size != 4 || le32(value) > rmtfs_buffer_size || rmtfs_buffer == 0 || !rmtfs_shared) {
			printf("mpss: rmtfs: the modem asks for a buffer of %u bytes: NOT GIVEN (ours is %u, %s)\n", value != NULL && size == 4 ?
			    le32(value) : 0, rmtfs_buffer_size, rmtfs_shared ? "shared" : "NOT SHARED");
			result = QMI_RESULT_FAILURE;
			error = QMI_ERR_INTERNAL;
			rmtfs_refused++;
			break;
		}
		tell("mpss: rmtfs: the modem asks for a buffer of %u bytes: given ours at %#llx\n", le32(value), rmtfs_buffer_pa);
		tlv[0] = 0x10;
		tlv[1] = 8;
		tlv[2] = 0;
		for (unsigned b = 0; b < 8; b++) {
			tlv[3 + b] = (uint8_t)(rmtfs_buffer_pa >> (8 * b));
		}
		extra = 11;
		break;
	case RMTFS_RW_IOVEC: {
		const uint8_t *direction = qmi_tlv(m, length, 2, &size), *entries;
		uint16_t direction_size = size, entries_size = 0;
		bool write;
		unsigned count;

		value = qmi_tlv(m, length, 1, &size);
		entries = qmi_tlv(m, length, 3, &entries_size);
		file = value != NULL && size == 4 && le32(value) >= 1 && le32(value) <= 4 ? le32(value) - 1 : 4;
		if (file == 4 || !rmtfs_files[file].open || direction == NULL || direction_size != 1 || entries == NULL || entries_size < 1 ||
		    entries_size != 1 + 12 * entries[0] || rmtfs_window == NULL || (!rmtfs_shared || direction[0] > 1)) {
			result = QMI_RESULT_FAILURE;
			error = QMI_ERR_MALFORMED;
			rmtfs_refused++;
			break;
		}
		write = direction[0] != 0;
		count = entries[0];
		{
			static bool first = true;
			uint32_t delay = 0;

			if (first && PE_parse_boot_argn("modem_rmtfs_delay", &delay, sizeof(delay)) && delay != 0) {
				tell("mpss: rmtfs: the modem's first request (%s %u pieces of %s, from sector %u, %u sectors, to %#x): waiting %u s "
				    "before it is served\n", write ? "write" : "read", count, rmtfs_files[file].partition, le32(entries + 1),
				    le32(entries + 9), le32(entries + 5), delay);
				for (uint32_t ms = 0; ms < delay * 1000; ms++) {
					sleep_ms(1);
				}
				tell("mpss: rmtfs: serving it now\n");
			}
			first = false;
		}
		if (option("modem_rmtfs_rw_off")) {
			printf("mpss: rmtfs: the modem %s %u pieces of %s: REFUSED (modem_rmtfs_rw_off)\n", write ? "writes" : "reads", count,
			    rmtfs_files[file].partition);
			result = QMI_RESULT_FAILURE;
			error = QMI_ERR_INTERNAL;
			rmtfs_refused++;
			break;
		}
		for (unsigned e = 0; e < count && result == 0; e++) {
			uint64_t sector = le32(entries + 1 + 12 * e), physical = le32(entries + 5 + 12 * e), sectors = le32(entries + 9 + 12 * e);
			uint64_t bytes = sectors * RMTFS_SECTOR;

			if (physical < rmtfs_buffer_pa || physical - rmtfs_buffer_pa + bytes > rmtfs_buffer_size ||
			    sector * RMTFS_SECTOR + bytes > rmtfs_files[file].size) {
				printf("mpss: rmtfs: %s %llu sectors from %llu of %s at %#llx: OUTSIDE THE FILE OR THE BUFFER\n", write ? "write" :
				    "read", sectors, sector, rmtfs_files[file].partition, physical);
				result = QMI_RESULT_FAILURE;
				error = QMI_ERR_MALFORMED;
				rmtfs_refused++;
				break;
			}
		}

		for (unsigned e = 0; e < count && result == 0; e++) {
			uint64_t sector = le32(entries + 1 + 12 * e), physical = le32(entries + 5 + 12 * e), sectors = le32(entries + 9 + 12 * e);
			uint64_t bytes = sectors * RMTFS_SECTOR;

			if (write) {
				for (uint64_t i = 0; i < bytes; i++) {
					rmtfs_files[file].data[sector * RMTFS_SECTOR + i] = rmtfs_window[physical - rmtfs_buffer_pa + i];
				}
				rmtfs_sectors_written += sectors;
			} else {
				for (uint64_t i = 0; i < bytes; i++) {
					rmtfs_window[physical - rmtfs_buffer_pa + i] = rmtfs_files[file].data[sector * RMTFS_SECTOR + i];
				}
				rmtfs_sectors_read += sectors;
			}
		}
		settle();
		if (option("modem_rmtfs_rw_fake")) {
			tell("mpss: rmtfs: the buffer is filled for the modem's %s of %s, and it is told NO (modem_rmtfs_rw_fake)\n",
			    write ? "write" : "read", rmtfs_files[file].partition);
			result = QMI_RESULT_FAILURE;
			error = QMI_ERR_INTERNAL;
			break;
		}
		if (result != 0) {
			break;
		}
		rmtfs_reads += !write;
		rmtfs_writes += write;
		if (rmtfs_reads + rmtfs_writes <= 12) {
			tell("mpss: rmtfs: the modem %s %u pieces of %s%s: served\n", write ? "writes" : "reads", count, rmtfs_files[file].partition,
			    write ? " (kept in memory, not on the storage)" : "");
		}
		break;
	}
	case RMTFS_GET_DEV_ERROR:
		tlv[0] = 0x10;
		tlv[1] = 1;
		tlv[2] = 0;
		tlv[3] = 0;
		extra = 4;
		break;
	default:
		printf("mpss: rmtfs: a request this does not know (%#x, %zu bytes)\n", message, length);
		result = QMI_RESULT_FAILURE;
		error = QMI_ERR_MALFORMED;
		break;
	}
respond:
	answer[5] = (uint8_t)(7 + extra);
	answer[6] = (uint8_t)((7 + extra) >> 8);
	answer[7] = 2;
	answer[8] = 4;
	answer[9] = 0;
	answer[10] = (uint8_t)result;
	answer[11] = (uint8_t)(result >> 8);
	answer[12] = (uint8_t)error;
	answer[13] = (uint8_t)(error >> 8);
	if (rmtfs_port != NULL) {
		int sent = qrtr_send(rmtfs_port, node, port, answer, 7 + 7 + extra);

		printf("rmtfs: reply %#x txn %u to %u:%u result %u error %u send %d\n",
		    message, m[1] | m[2] << 8, node, port, result, error, sent);
	}
}

#include "wcn3990_pdr.h"

/* Our service announced to a node (its control port): a "new server", or the empty one that ends an answer to a lookup. */
static void
qrtr_announce(uint32_t node, unsigned server, bool end)
{
	struct qrtr_control packet = { .command = QRTR_NEW_SERVER };

	if (!end) {
		packet.words[0] = our_servers[server].service;
		packet.words[1] = our_servers[server].instance;
		packet.words[2] = QRTR_US;
		packet.words[3] = our_servers[server].port;
	}
	int error = qrtr_out_packet(QRTR_NEW_SERVER, QRTR_CONTROL, node, QRTR_CONTROL, &packet, sizeof(packet));

	printf("qrtr: announce service %u version %u instance %u port %u to node %u send %d\n",
	    packet.words[0], packet.words[1] & 0xff, packet.words[1] >> 8, packet.words[3], node, error);
}

static void
qrtr_announce_all(uint32_t node)
{
	for (unsigned i = 0; i < sizeof(our_servers) / sizeof(our_servers[0]); i++) {
		if (our_servers[i].port != 0) {
			qrtr_announce(node, i, false);
		}
	}
}

static void tftp_receive(void *context, uint32_t node, uint32_t port, const void *data, size_t length);
static void servreg_receive(void *context, uint32_t node, uint32_t port, const void *data, size_t length);
static struct hakios_qrtr_port *tftp_port, *servreg_port;

/* The port, and the service on it; the partitions are read in step 2, the buffer shared in step 7. */
static bool
rmtfs_start(void)
{
	if (rmtfs_port == NULL) {
		rmtfs_port = qrtr_open(rmtfs_receive, NULL, NULL);
	}
	if (rmtfs_port == NULL) {
		return false;
	}
	our_servers[0].service = RMTFS_SERVICE;
	our_servers[0].instance = RMTFS_VERSION | RMTFS_INSTANCE << 8;
	our_servers[0].port = rmtfs_port != NULL ? rmtfs_port->number : 0;
	if (tftp_port == NULL) {
		tftp_port = qrtr_open(tftp_receive, NULL, NULL);
	}
	if (tftp_port != NULL) {
		our_servers[1].service = 4096;          /* TQFTP (below) */
		our_servers[1].instance = 1;
		our_servers[1].port = tftp_port->number;
	}
	if (servreg_port == NULL) {
		servreg_port = qrtr_open(servreg_receive, NULL, NULL);
	}
	if (servreg_port != NULL) {
		our_servers[2].service = 64;            /* the service registry's locator (below) */
		our_servers[2].instance = 257;
		our_servers[2].port = servreg_port->number;
	}
	wcn3990_pdr_port = qrtr_open(wcn3990_pdr_receive, wcn3990_pdr_server, NULL);
	if (wcn3990_pdr_port == NULL || qrtr_lookup(wcn3990_pdr_port, WCN3990_SERVREG_NOTIF, 1, 180) != 0) {
		printf("pdmap: cannot subscribe to the modem's notifier (instance 180)\n");
	}
	return tftp_port != NULL && servreg_port != NULL;
}

static void
rmtfs_stop(void)
{
	for (unsigned i = 0; i < sizeof(our_servers) / sizeof(our_servers[0]); i++) {
		our_servers[i].port = 0;
	}
	if (rmtfs_port != NULL) {
		qrtr_close(rmtfs_port);
		rmtfs_port = NULL;
	}
	if (tftp_port != NULL) {
		qrtr_close(tftp_port);
		tftp_port = NULL;
	}
	if (servreg_port != NULL) {
		qrtr_close(servreg_port);
		servreg_port = NULL;
	}
	if (wcn3990_pdr_port != NULL) {
		qrtr_close(wcn3990_pdr_port);
		wcn3990_pdr_port = NULL;
		wcn3990_pdr_peer = 0;
	}
	for (unsigned f = 0; f < 4; f++) {
		rmtfs_files[f].open = false;
	}
}

/* ---- TFTP over QRTR: read-only modem firmware and volatile /readwrite files ---- */

#define TFTP_RRQ                1
#define TFTP_WRQ                2
#define TFTP_DATA               3
#define TFTP_ACK                4
#define TFTP_ERROR              5
#define TFTP_OACK               6
#define TFTP_ENOENT             1
#define TFTP_EACCESS            2
#define TFTP_ENOSPACE           3
#define TFTP_EBADOP             4
#define TFTP_EOPTNEG            8
#define TFTP_END_OF_TRANSFER    9
#define TFTP_MAX_BLOCK          (HAKIOS_QRTR_MAX - 4)
#define TFTP_MAX_RSIZE          (100u << 20)
#define TFTP_SEND_BURST         16
#define TFTP_RAM_LIMIT          (4u << 20)
#define TFTP_FILENAME_MAX       153
#define TFTP_PATH_MAX           (TFTP_FILENAME_MAX + sizeof("/readonly/vendor/firmware_mnt/image/"))

/* Include pending writes and snapshots held by readers in the shared RAM budget. */
struct tftp_chunk {
	struct tftp_chunk *next;
	uint8_t data[4096 - sizeof(struct tftp_chunk *)];
};

struct tftp_blob {
	struct tftp_chunk *first, *last;
	uint32_t size;
	unsigned refs;
};

static size_t tftp_ram_used;
static struct tftp_file {
	struct tftp_blob *blob;
	char name[TFTP_PATH_MAX];
} tftp_files[8];

struct tftp_transfer {
	struct hakios_qrtr_port *port;
	uint32_t node, peer;
	const uint8_t *firmware;
	struct tftp_blob *ram;
	uint64_t size, seek, deadline;
	uint32_t blksize, wsize, rsize, timeout_ms;
	uint32_t sent, acked, final_block, received, next_block, window_end;
	uint8_t retries, oack_size, oack[160];
	bool writing, done;
	char name[TFTP_PATH_MAX];
};
static struct tftp_transfer tftp_transfers[4];

static void *
tftp_ram_alloc(size_t size)
{
	if (size > TFTP_RAM_LIMIT - tftp_ram_used) {
		return NULL;
	}
	void *data = kalloc_data(size, Z_WAITOK | Z_ZERO);

	if (data != NULL) {
		tftp_ram_used += size;
	}
	return data;
}

static void
tftp_blob_release(struct tftp_blob *blob)
{
	if (blob == NULL || --blob->refs != 0) {
		return;
	}
	struct tftp_chunk *chunk = blob->first;

	while (chunk != NULL) {
		struct tftp_chunk *next = chunk->next;

		kfree_data(chunk, sizeof(*chunk));
		tftp_ram_used -= sizeof(*chunk);
		chunk = next;
	}
	kfree_data(blob, sizeof(*blob));
	tftp_ram_used -= sizeof(*blob);
}

static bool
tftp_blob_append(struct tftp_blob *blob, const uint8_t *data, uint32_t size)
{
	while (size != 0) {
		uint32_t offset = blob->size % sizeof(blob->last->data);

		if (offset == 0) {
			struct tftp_chunk *chunk = tftp_ram_alloc(sizeof(*chunk));

			if (chunk == NULL) {
				return false;
			}
			if (blob->last != NULL) {
				blob->last->next = chunk;
			} else {
				blob->first = chunk;
			}
			blob->last = chunk;
		}
		uint32_t count = MIN(size, sizeof(blob->last->data) - offset);

		memcpy(blob->last->data + offset, data, count);
		blob->size += count;
		data += count;
		size -= count;
	}
	return true;
}

static void
tftp_blob_read(const struct tftp_blob *blob, uint32_t offset, uint8_t *data, uint32_t size)
{
	const struct tftp_chunk *chunk = blob->first;

	while (offset >= sizeof(chunk->data)) {
		chunk = chunk->next;
		offset -= sizeof(chunk->data);
	}
	while (size != 0) {
		uint32_t count = MIN(size, sizeof(chunk->data) - offset);

		memcpy(data, chunk->data + offset, count);
		data += count;
		size -= count;
		chunk = chunk->next;
		offset = 0;
	}
}

static struct tftp_file *
tftp_ram_file(const char *name, bool create)
{
	struct tftp_file *free_slot = NULL;

	for (unsigned i = 0; i < sizeof(tftp_files) / sizeof(tftp_files[0]); i++) {
		struct tftp_file *file = &tftp_files[i];

		if (file->blob != NULL && strcmp(file->name, name) == 0) {
			return file;
		}
		if (file->blob == NULL && free_slot == NULL) {
			free_slot = file;
		}
	}
	return create ? free_slot : NULL;
}

static void
tftp_error(struct hakios_qrtr_port *from, uint32_t node, uint32_t port, uint16_t code, const char *text)
{
	uint8_t packet[64];
	size_t n = MIN(strlen(text) + 1, sizeof(packet) - 4);

	packet[0] = 0;
	packet[1] = TFTP_ERROR;
	packet[2] = (uint8_t)(code >> 8);
	packet[3] = (uint8_t)code;
	memcpy(packet + 4, text, n);
	packet[4 + n - 1] = 0;
	int error = qrtr_send(from, node, port, packet, 4 + n);

	tftp_refused++;
	printf("tqftp: ERROR %u to %u:%u (%s) send %d\n", code, node, port, text, error);
}

static void
tftp_transfer_end(struct tftp_transfer *t)
{
	if (t->firmware != NULL) {
		uint8_t *data = __DECONST(uint8_t *, t->firmware);

		kfree_data(data, t->size);
	}
	tftp_blob_release(t->ram);
	if (t->port != NULL) {
		qrtr_close(t->port);
	}
	bzero(t, sizeof(*t));
}

static void
tftp_reset(void)
{
	for (unsigned i = 0; i < sizeof(tftp_transfers) / sizeof(tftp_transfers[0]); i++) {
		tftp_transfer_end(&tftp_transfers[i]);
	}
	for (unsigned i = 0; i < sizeof(tftp_files) / sizeof(tftp_files[0]); i++) {
		tftp_blob_release(tftp_files[i].blob);
	}
	bzero(tftp_files, sizeof(tftp_files));
}

static void
wcn3990_link_cleanup(void)
{
	if (!link_runs) {
		rmtfs_stop();
	}
}

static void
tftp_set_deadline(struct tftp_transfer *t)
{
	t->deadline = now_us() + t->timeout_ms * 1000ull;
}

/* TFTP block numbers start at one and wrap to zero on the wire. */
static void
tftp_send_window(struct tftp_transfer *t)
{
	uint8_t *packet = kalloc_data(t->blksize + 4, Z_WAITOK);
	uint64_t available = t->seek < t->size ? t->size - t->seek : 0;

	if (t->rsize != 0) {
		available = MIN(available, t->rsize);
	}
	if (packet == NULL) {
		t->next_block = 0;
		tftp_set_deadline(t);
		return;
	}

	for (unsigned w = 0; w < TFTP_SEND_BURST && t->next_block != 0; w++) {
		uint32_t block = t->next_block;
		uint64_t offset = (uint64_t)(block - 1) * t->blksize;
		uint32_t n = offset >= available ? 0 : (uint32_t)MIN(available - offset, t->blksize);

		packet[0] = 0;
		packet[1] = TFTP_DATA;
		packet[2] = (uint8_t)(block >> 8);
		packet[3] = (uint8_t)block;
		if (n != 0) {
			if (t->ram != NULL) {
				tftp_blob_read(t->ram, (uint32_t)(t->seek + offset), packet + 4, n);
			} else {
				memcpy(packet + 4, t->firmware + t->seek + offset, n);
			}
		}
		int error = qrtr_send(t->port, t->node, t->peer, packet, 4 + n);

		if (error != 0) {
			printf("tqftp: %s DATA block %u send %d\n", t->name, block, error);
			t->next_block = 0;
			break;
		}
		t->sent = MAX(t->sent, block);
		t->next_block = block < t->window_end ? block + 1 : 0;
		if (n < t->blksize) {
			t->final_block = block;
			t->next_block = 0;
			break;
		}
	}
	kfree_data(packet, t->blksize + 4);
	tftp_set_deadline(t);
}

static void
tftp_start_window(struct tftp_transfer *t)
{
	t->next_block = t->acked + 1;
	t->window_end = t->acked + t->wsize;
	tftp_send_window(t);
}

static void
tftp_offer(struct tftp_transfer *t)
{
	int error = qrtr_send(t->port, t->node, t->peer, t->oack, t->oack_size);

	tftp_set_deadline(t);
	printf("tqftp: %s OACK to %u:%u send %d\n", t->name, t->node, t->peer, error);
}

static void
tftp_send_ack(struct tftp_transfer *t, uint32_t block)
{
	uint8_t ack[4] = { 0, TFTP_ACK, (uint8_t)(block >> 8), (uint8_t)block };
	int error = qrtr_send(t->port, t->node, t->peer, ack, sizeof(ack));

	if (error != 0) {
		printf("tqftp: %s ACK %u send %d\n", t->name, block, error);
	}
}

static void
tftp_poll(void)
{
	for (unsigned i = 0; i < sizeof(tftp_transfers) / sizeof(tftp_transfers[0]); i++) {
		struct tftp_transfer *t = &tftp_transfers[i];

		if (t->port == NULL) {
			continue;
		}
		if (t->next_block != 0) {
			tftp_send_window(t);
			continue;
		}
		if (now_us() < t->deadline) {
			continue;
		}
		if (t->done) {
			tftp_transfer_end(t);
		} else if (++t->retries > 3) {
			printf("tqftp: %s timed out after ACK %u\n", t->name, t->acked);
			tftp_refused++;
			tftp_transfer_end(t);
		} else if (t->oack_size != 0) {
			tftp_offer(t);
		} else if (t->writing) {
			tftp_send_ack(t, t->acked);
			tftp_set_deadline(t);
		} else {
			tftp_start_window(t);
		}
	}
}

static void
tftp_write_data(struct tftp_transfer *t, uint16_t block, const uint8_t *data, uint32_t size)
{
	if (t->done) {
		if (block == (uint16_t)t->acked) {
			tftp_send_ack(t, t->acked);
		}
		return;
	}
	if (block != (uint16_t)(t->received + 1)) {
		if (t->oack_size != 0) {
			tftp_offer(t);
		} else {
			tftp_send_ack(t, t->acked);
		}
		return;
	}
	if (size > t->blksize) {
		tftp_error(t->port, t->node, t->peer, TFTP_EBADOP, "oversized DATA");
		tftp_transfer_end(t);
		return;
	}
	if (!tftp_blob_append(t->ram, data, size)) {
		tftp_error(t->port, t->node, t->peer, TFTP_ENOSPACE, "RAM store full");
		tftp_transfer_end(t);
		return;
	}
	t->oack_size = 0;
	t->retries = 0;
	t->received++;
	tftp_set_deadline(t);
	if (size < t->blksize) {
		struct tftp_file *file = tftp_ram_file(t->name, true);

		if (file == NULL) {
			tftp_error(t->port, t->node, t->peer, TFTP_ENOSPACE, "RAM store full");
			tftp_transfer_end(t);
			return;
		}
		tftp_blob_release(file->blob);
		file->blob = t->ram;
		t->ram = NULL;
		strlcpy(file->name, t->name, sizeof(file->name));
		printf("tqftp: WRQ %s completed (%u bytes in RAM)\n", t->name, file->blob->size);
		tftp_served++;

		t->done = true;
		t->deadline = now_us() + t->timeout_ms * 2000ull;
	}
	if (t->done || t->received - t->acked == t->wsize) {
		t->acked = t->received;
		tftp_send_ack(t, t->acked);
	}
}

static void
tftp_transfer_receive(void *context, uint32_t node, uint32_t port, const void *data, size_t length)
{
	struct tftp_transfer *t = context;
	const uint8_t *m = data;
	uint16_t opcode, block;

	if (node != t->node || port != t->peer || length < 4) {
		return;
	}
	opcode = (uint16_t)(m[0] << 8 | m[1]);
	block = (uint16_t)(m[2] << 8 | m[3]);
	if (t->writing && opcode == TFTP_DATA) {
		tftp_write_data(t, block, m + 4, (uint32_t)(length - 4));
		return;
	}
	if (opcode == TFTP_ERROR) {
		if (block == TFTP_END_OF_TRANSFER) {
			printf("tqftp: %s peer ended transfer (code 9)\n", t->name);
		} else {
			printf("tqftp: %s peer ERROR %u: %.*s\n", t->name, block, (int)(length - 4), m + 4);
		}
		tftp_transfer_end(t);
		return;
	}
	if (t->done) {
		return;
	}
	if (t->writing || opcode != TFTP_ACK) {
		tftp_error(t->port, node, port, TFTP_EBADOP, t->writing ? "expected DATA" : "expected ACK");
		tftp_transfer_end(t);
		return;
	}
	if (t->oack_size != 0 && block == 0) {
		t->oack_size = 0;
		t->retries = 0;
		tftp_start_window(t);
		return;
	}
	uint32_t ack = t->acked + (uint16_t)(block - t->acked);

	if (ack <= t->acked || ack > t->sent) {
		return;
	}
	t->acked = ack;
	t->retries = 0;
	if (ack == t->final_block) {
		printf("tqftp: RRQ %s completed at block %u\n", t->name, ack);
		tftp_served++;
		tftp_transfer_end(t);
	} else if (ack == t->sent && t->next_block == 0) {
		tftp_start_window(t);
	} else {
		tftp_set_deadline(t);
	}
}

static bool
tftp_valid_filename(const char *file)
{
	size_t n = strlen(file);

	return n != 0 && n <= TFTP_FILENAME_MAX && *file != '/' && file[n - 1] != '/' &&
	       strchr(file, '\\') == NULL && strnstr(file, "..", n) == NULL &&
	       strcmp(file, ".") != 0 && strncmp(file, "./", 2) != 0 &&
	       strnstr(file, "/./", n) == NULL && strnstr(file, "//", n) == NULL &&
	       (n < 2 || strcmp(file + n - 2, "/.") != 0);
}

static const char *
tftp_file_of(const char *path)
{
	static const char *const prefixes[] = { "/readonly/firmware/image/", "/readonly/vendor/firmware_mnt/image/",
		"/readonly/vendor/firmware/", "/readonly/firmware/", "/modem-part/image/" };

	for (unsigned i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); i++) {
		size_t n = strlen(prefixes[i]);

		if (strncmp(path, prefixes[i], n) == 0) {
			return tftp_valid_filename(path + n) ? path + n : NULL;
		}
	}
	return NULL;
}

struct tftp_options {
	uint32_t blksize, wsize, rsize, timeout_ms;
	int64_t tsize, seek;
};

static bool
tftp_parse_options(const char *p, const char *end, struct tftp_options *opts)
{
	while (p < end) {
		const char *key = p;
		const char *sep = memchr(p, 0, (size_t)(end - p));

		if (sep == NULL || sep == p || sep + 1 == end) {
			return false;
		}
		const char *value = sep + 1;
		const char *nul = memchr(value, 0, (size_t)(end - value));

		if (nul == NULL) {
			return false;
		}
		p = nul + 1;
		if (strcmp(key, "blksize") != 0 && strcmp(key, "wsize") != 0 && strcmp(key, "rsize") != 0 &&
		    strcmp(key, "timeoutms") != 0 && strcmp(key, "tsize") != 0 && strcmp(key, "seek") != 0) {
			continue;
		}
		uint64_t number = 0;

		if (value == nul) {
			return false;
		}
		for (; value < nul; value++) {
			unsigned digit = (unsigned)(*value - '0');

			if (digit > 9 || number > ((uint64_t)INT64_MAX - digit) / 10) {
				return false;
			}
			number = number * 10 + digit;
		}
		if (strcmp(key, "blksize") == 0) {
			if (number < 8 || number > 65464) {
				return false;
			}
			opts->blksize = (uint32_t)MIN(number, TFTP_MAX_BLOCK);
		} else if (strcmp(key, "wsize") == 0) {
			if (number == 0 || number > UINT16_MAX) {
				return false;
			}
			opts->wsize = (uint32_t)number;
		} else if (strcmp(key, "rsize") == 0) {
			if (number == 0 || number > TFTP_MAX_RSIZE) {
				return false;
			}
			opts->rsize = (uint32_t)number;
		} else if (strcmp(key, "timeoutms") == 0) {
			if (number == 0 || number > 255000) {
				return false;
			}
			opts->timeout_ms = (uint32_t)number;
		} else if (strcmp(key, "tsize") == 0) {
			opts->tsize = (int64_t)number;
		} else {
			opts->seek = (int64_t)number;
		}
	}
	return true;
}

static void
tftp_option_append(struct tftp_transfer *t, const char *key, uint64_t value)
{
	char *p = (char *)t->oack + t->oack_size;
	size_t left = sizeof(t->oack) - t->oack_size;
	int n = snprintf(p, left, "%s%c%llu", key, 0, value);

	t->oack_size += (uint8_t)(n + 1);
}

static void
tftp_send_oack(struct tftp_transfer *t, const struct tftp_options *opts)
{
	t->oack[0] = 0;
	t->oack[1] = TFTP_OACK;
	t->oack_size = 2;
	tftp_option_append(t, "blksize", opts->blksize);
	tftp_option_append(t, "timeoutms", opts->timeout_ms);
	if (opts->tsize >= 0) {
		tftp_option_append(t, "tsize", t->writing ? (uint64_t)opts->tsize : t->size);
	}
	tftp_option_append(t, "wsize", opts->wsize);
	if (opts->rsize != 0) {
		tftp_option_append(t, "rsize", opts->rsize);
	}
	if (opts->seek >= 0) {
		tftp_option_append(t, "seek", (uint64_t)opts->seek);
	}
	tftp_offer(t);
}

static struct tftp_transfer *
tftp_open_transfer(uint32_t node, uint32_t port, const char *name, bool writing, const struct tftp_options *opts)
{
	struct tftp_transfer *slot = NULL, *finished = NULL;

	for (unsigned i = 0; i < sizeof(tftp_transfers) / sizeof(tftp_transfers[0]); i++) {
		struct tftp_transfer *t = &tftp_transfers[i];

		if (t->port != NULL && t->node == node && t->peer == port) {
			tftp_transfer_end(t);
		}
		if (t->port == NULL && slot == NULL) {
			slot = t;
		}
		if (t->done && (finished == NULL || t->deadline < finished->deadline)) {
			finished = t;
		}
	}
	if (slot == NULL && finished != NULL) {
		tftp_transfer_end(finished);
		slot = finished;
	}
	if (slot == NULL) {
		return NULL;
	}
	slot->port = qrtr_open(tftp_transfer_receive, NULL, slot);
	if (slot->port == NULL) {
		return NULL;
	}
	slot->node = node;
	slot->peer = port;
	slot->writing = writing;
	slot->blksize = opts->blksize;
	slot->wsize = opts->wsize;
	slot->rsize = opts->rsize;
	slot->timeout_ms = opts->timeout_ms;
	slot->seek = opts->seek < 0 ? 0 : (uint64_t)opts->seek;
	strlcpy(slot->name, name, sizeof(slot->name));
	return slot;
}

/* QRTR listener and transfer callbacks run on the same link thread. */
static void
tftp_receive(__unused void *context, uint32_t node, uint32_t port, const void *data, size_t length)
{
	static const char rw_prefix[] = "/readwrite/";
	const uint8_t *m = data;
	const char *end = (const char *)m + length;
	struct tftp_options opts = { .blksize = 512, .wsize = 1, .timeout_ms = 1000, .tsize = -1, .seek = -1 };

	tftp_requests++;
	if (length < 4 || m[0] != 0 || (m[1] != TFTP_RRQ && m[1] != TFTP_WRQ)) {
		goto malformed;
	}
	bool writing = m[1] == TFTP_WRQ;
	const char *name = (const char *)m + 2;
	const char *sep = memchr(name, 0, (size_t)(end - name));
	size_t path_length = (size_t)((sep == NULL ? end : sep) - name);

	printf("tqftp: %s %.*s from %u:%u (%zu request bytes)\n", writing ? "WRQ" : "RRQ",
	    (int)MIN(path_length, TFTP_PATH_MAX), name, node, port, length);
	if (sep == NULL) {
		goto malformed;
	}

	const char *mode = sep + 1;
	const char *nul = memchr(mode, 0, (size_t)(end - mode));

	if (nul == NULL || strcasecmp(mode, "octet") != 0) {
		goto malformed;
	}
	bool options = nul + 1 < end;

	if (!tftp_parse_options(nul + 1, end, &opts)) {
		tftp_error(tftp_port, node, port, TFTP_EOPTNEG, "invalid options");
		return;
	}
	bool in_ram = strncmp(name, rw_prefix, sizeof(rw_prefix) - 1) == 0;
	const char *filename = in_ram ? name + sizeof(rw_prefix) - 1 : tftp_file_of(name);

	if ((writing && !in_ram) || (in_ram && !tftp_valid_filename(filename))) {
		tftp_error(tftp_port, node, port, TFTP_EACCESS, "invalid /readwrite path");
		return;
	}
	if (filename == NULL) {
		tftp_error(tftp_port, node, port, TFTP_ENOENT, "file not found");
		return;
	}
	struct tftp_transfer *t = tftp_open_transfer(node, port, name, writing, &opts);

	if (t == NULL) {
		tftp_error(tftp_port, node, port, TFTP_ENOSPACE, "no transfer port");
		return;
	}
	if (writing) {
		printf("tqftp: WRQ %s declared size %lld (bytes, -1 if absent)\n", name, opts.tsize);
		if (opts.tsize < TFTP_RAM_LIMIT && tftp_ram_file(name, true) != NULL) {
			t->ram = tftp_ram_alloc(sizeof(*t->ram));
		}
		if (t->ram == NULL) {
			tftp_error(t->port, node, port, TFTP_ENOSPACE, "RAM store full");
			tftp_transfer_end(t);
			return;
		}
		t->ram->refs = 1;
	} else if (in_ram) {
		struct tftp_file *file = tftp_ram_file(name, false);

		if (file != NULL) {
			t->ram = file->blob;
			t->ram->refs++;
			t->size = t->ram->size;
		}
	} else {
		char fwname[160];

		snprintf(fwname, sizeof(fwname), "image/%s", filename);
		t->firmware = service_firmware(fwname, &t->size);
	}
	if (!writing) {
		if (t->firmware == NULL && t->ram == NULL) {
			if (!in_ram) {
				tell("WCN3990: TQFTP firmware missing: %s\n", name);
			}
			tftp_error(t->port, node, port, TFTP_ENOENT, "file not found");
			tftp_transfer_end(t);
			return;
		}
		printf("tqftp: RRQ %s size %llu bytes (seek %llu, rsize %u)\n", name, t->size, t->seek, t->rsize);
	}
	if (options) {
		tftp_send_oack(t, &opts);
	} else if (writing) {
		tftp_send_ack(t, 0);
		tftp_set_deadline(t);
	} else {
		tftp_start_window(t);
	}
	return;

malformed:
	tftp_error(tftp_port, node, port, TFTP_EBADOP, "malformed request");
}

/* ---- the service registry's locator (pd-mapper) ---------------------------------------------------- */

/*
 * The modem's protection domains register their services with a registry whose locator (QMI
 * service 64) is the application processor's: asked for a service by name ("tms/servreg",
 * "gps/gps_service"), it answers with the domains that provide it ("msm/modem/root_pd") and their
 * QMI instance. Linux's pd-mapper reads the table from the *.jsn files beside the firmware; here
 * they are read from /fw/image (the phone's own), each one domain with its services.
 */
#define SERVREG_SERVICE         64
#define SERVREG_INSTANCE        257
#define SERVREG_GET_DOMAIN_LIST 0x21
#define SERVREG_PFR             0x24

static struct {
	char service[48];
	char domain[48];
	uint32_t instance;
} servreg_map[32];
static unsigned servreg_maps;

/* The text between the quotes after "key": in a JSON file of the registry's simple shape; NULL if there is none. */
static const char *
jsn_string(const char *from, const char *end, const char *key, char *out, size_t out_size)
{
	char quoted[48];
	const char *at;

	snprintf(quoted, sizeof(quoted), "\"%s\"", key);
	at = strnstr(from, quoted, (size_t)(end - from));
	if (at == NULL) {
		return NULL;
	}
	at += strlen(quoted);
	while (at < end && (*at == ':' || *at == ' ' || *at == '\t' || *at == '\n' || *at == '\r')) {
		at++;
	}
	if (at >= end) {
		return NULL;
	}
	if (*at == '"') {
		const char *close = at + 1;

		while (close < end && *close != '"') {
			close++;
		}
		if (close >= end) {
			return NULL;
		}
		snprintf(out, out_size, "%.*s", (int)(close - at - 1), at + 1);
		return close + 1;
	}

	{
		const char *close = at;

		while (close < end && ((*close >= '0' && *close <= '9') || *close == '-')) {
			close++;
		}
		snprintf(out, out_size, "%.*s", (int)(close - at), at);
		return close;
	}
}

static void
servreg_load(void)
{
	static const char *const files[] = {
		"modemr.jsn", "modemuw.jsn", "adspr.jsn", "adsps.jsn", "adspua.jsn", "battmgr.jsn", "cdspr.jsn", "wpssr.jsn",
		"slpir.jsn", "slpius.jsn",
	};

	servreg_maps = 0;
	for (unsigned f = 0; f < sizeof(files) / sizeof(files[0]); f++) {
		char name[64], soc[24], domain[24], subdomain[24], instance[16], provider[24], service[24], full[48];
		uint64_t size = 0;
		const uint8_t *data;
		const char *text, *end, *at;

		snprintf(name, sizeof(name), "image/%s", files[f]);
		data = service_firmware(name, &size);
		if (data == NULL) {
			continue;
		}
		text = (const char *)data;
		end = text + size;
		if (jsn_string(text, end, "soc", soc, sizeof(soc)) == NULL || jsn_string(text, end, "domain", domain, sizeof(domain)) == NULL ||
		    jsn_string(text, end, "subdomain", subdomain, sizeof(subdomain)) == NULL ||
		    jsn_string(text, end, "qmi_instance_id", instance, sizeof(instance)) == NULL) {
			uint8_t *gone = __DECONST(uint8_t *, data);

			printf("pdmap: fw/%s: not of the shape this reads\n", name);
			kfree_data(gone, size);
			continue;
		}
		snprintf(full, sizeof(full), "%s/%s/%s", soc, domain, subdomain);
		at = text;
		while (servreg_maps < sizeof(servreg_map) / sizeof(servreg_map[0]) &&
		    (at = jsn_string(at, end, "provider", provider, sizeof(provider))) != NULL &&
		    jsn_string(at, end, "service", service, sizeof(service)) != NULL) {
			snprintf(servreg_map[servreg_maps].service, sizeof(servreg_map[0].service), "%s/%s", provider, service);
			strlcpy(servreg_map[servreg_maps].domain, full, sizeof(servreg_map[0].domain));
			servreg_map[servreg_maps].instance = (uint32_t)strtoul(instance, NULL, 10);
			servreg_maps++;
		}
		{
			uint8_t *gone = __DECONST(uint8_t *, data);

			kfree_data(gone, size);
		}
	}
	printf("pdmap: %u services from up to %u registries\n", servreg_maps, (unsigned)(sizeof(files) / sizeof(files[0])));
	for (unsigned i = 0; i < servreg_maps; i++) {
		printf("pdmap: %s at %s, instance %u\n", servreg_map[i].service, servreg_map[i].domain, servreg_map[i].instance);
	}
}

/* A question to the locator, answered. From the link's thread. */
static void
servreg_receive(__unused void *context, uint32_t node, uint32_t port, const void *data, size_t length)
{
	const uint8_t *m = data, *value;
		uint8_t answer[512];
	uint16_t message, size = 0;
	unsigned at = 7 + 7, found = 0, emitted = 0;
	uint32_t offset = 0;
	char wanted[65] = "";

	if (length < 7 || m[0] != QMI_REQUEST) {
		return;
	}
	message = (uint16_t)(m[3] | m[4] << 8);
	servreg_requests++;
	bzero(answer, sizeof(answer));
	answer[0] = QMI_RESPONSE;
	answer[1] = m[1];
	answer[2] = m[2];
	answer[3] = m[3];
	answer[4] = m[4];
	answer[7] = 2;
	answer[8] = 4;
	printf("pdmap: request %#x txn %u from %u:%u\n", message, m[1] | m[2] << 8, node, port);
	if (length - 7 != (size_t)(m[5] | m[6] << 8)) {
		goto malformed;
	}
	if (message == SERVREG_GET_DOMAIN_LIST) {
		value = qmi_tlv(m, length, 1, &size);
		if (value == NULL || size == 0 || size >= sizeof(wanted) || memchr(value, 0, size) != NULL) {
			goto malformed;
		}
		memcpy(wanted, value, size);
		value = qmi_tlv(m, length, 0x10, &size);
		if (value != NULL) {
			if (size != 4) {
				goto malformed;
			}
			offset = le32(value);
		}
		for (unsigned i = 0; i < servreg_maps; i++) {
			found += strcmp(servreg_map[i].service, wanted) == 0;
		}

		answer[at++] = 0x10;
		answer[at++] = 2;
		answer[at++] = 0;
		answer[at++] = (uint8_t)found;
		answer[at++] = (uint8_t)(found >> 8);
		answer[at++] = 0x11;
		answer[at++] = 2;
		answer[at++] = 0;
		answer[at++] = 1;
		answer[at++] = 0;
		if (offset < found) {
			unsigned list = at, matches = 0;

			answer[at++] = 0x12;
			at += 3;
			for (unsigned i = 0; i < servreg_maps; i++) {
				if (strcmp(servreg_map[i].service, wanted) != 0 || matches++ < offset) {
					continue;
				}
				size_t bytes = strlen(servreg_map[i].domain);

				if (at + 10 + bytes > sizeof(answer)) {
					break;
				}
				emitted++;
				answer[at++] = (uint8_t)bytes;
				memcpy(answer + at, servreg_map[i].domain, bytes);
				at += (unsigned)bytes;
				for (unsigned b = 0; b < 4; b++) {
					answer[at++] = (uint8_t)(servreg_map[i].instance >> (8 * b));
				}
				answer[at++] = 0;
				at += 4;
			}
			answer[list + 1] = (uint8_t)(at - list - 3);
			answer[list + 2] = (uint8_t)((at - list - 3) >> 8);
			answer[list + 3] = (uint8_t)emitted;
		}
		printf("pdmap: %s offset %u, returning %u of %u domains\n", wanted, offset, emitted, found);
	} else if (message == SERVREG_PFR) {
		value = qmi_tlv(m, length, 1, &size);
		uint16_t reason_size = 0;
		const uint8_t *reason = qmi_tlv(m, length, 2, &reason_size);

		tell("pdmap: process failure report for \"%.*s\": %s%.*s\n", value ? (int)MIN(size, 64u) : 0,
		    value ? (const char *)value : "", reason != NULL && reason_size != 0 ? "" : "reason unavailable",
		    reason ? (int)MIN(reason_size, 256u) : 0, reason ? (const char *)reason : "");
		log_crash_reason("SERVREG process failure report");
	} else {
malformed:
		answer[10] = QMI_RESULT_FAILURE;
		answer[12] = QMI_ERR_MALFORMED;
	}
	answer[5] = (uint8_t)(at - 7);
	answer[6] = (uint8_t)((at - 7) >> 8);
	int sent = qrtr_send(servreg_port, node, port, answer, at);

	printf("pdmap: reply %#x txn %u result %u error %u send %d\n",
	    message, m[1] | m[2] << 8, answer[10], answer[12], sent);
}

/* ---- the IPA's QMI handshake with the modem (Linux's ipa_qmi.c) ------------------------------------- */

/* ---- step 8: GLINK's queues, looked at -------------------------------------------------------------- */

static bool
step_queues(void)
{
	struct glink_message message;
	uint32_t head, tail;

	announce("find GLINK's descriptor and the two queues, and read what the modem has put into its own");
	if (!glink_find_host() || (!glink_find_peer() && glink.theirs != 0)) {
		printf("mpss: %u: GLINK's items are not all there, or not of a shape this knows (descriptor %#x, ours %#x of %u bytes, "
		    "the DSP's %#x of %u)\n", step, glink.descriptor, glink.ours, glink.ours_size, glink.theirs, glink.theirs_size);
		return false;
	}
	if (glink.theirs == 0) {
		tell("WCN3990: GLINK AP TX FIFO ready (%u bytes); peer FIFO pending VERSION\n", glink.ours_size);
		return true;
	}
	head = smem_word(glink.descriptor + GLINK_THEIR_HEAD);
	tail = smem_word(glink.descriptor + GLINK_THEIR_TAIL);
	printf("mpss: %u: our queue: %u bytes at %#x, written to %#x, read by the DSP to %#x; the DSP's: %u bytes at %#x, written "
	    "to %#x, read by us to %#x\n", step, glink.ours_size, smem_phys + glink.ours, smem_word(glink.descriptor + GLINK_OUR_HEAD),
	    smem_word(glink.descriptor + GLINK_OUR_TAIL), glink.theirs_size, smem_phys + glink.theirs, head, tail);
	for (uint32_t at = 0, shown = 0; at + sizeof(message) <= head && head < glink.theirs_size && tail == 0 && shown < 8; shown++) {
		char name[33] = "";
		uint32_t length = sizeof(message);

		glink_peek(&message, at, sizeof(message));
		if (message.command == GLINK_OPEN) {
			if (message.param2 > head - at - sizeof(message)) {
				break;
			}
			glink_peek(name, at + 8, message.param2 < 32 ? message.param2 : 32);
			length += message.param2;
		}
		printf("mpss: %u:   in the DSP's queue at %#x: %s %u %#x %s\n", step, at, glink_name(message.command), message.param1,
		    message.param2, name);
		if (message.command != GLINK_VERSION && message.command != GLINK_OPEN) {
			break;
		}
		at += (length + 7) & ~7u;
	}
	return true;
}

/* ---- step 9: GLINK, spoken -------------------------------------------------------------------------- */

static bool
step_link(void)
{
	thread_t thread;
	uint64_t began;

	if (!dsp_started || glink.descriptor == 0) {
		return false;
	}
	announce("take up GLINK with the modem: our version, then whatever its messages call for; a thread of ours listens "
	    "from here on, every millisecond");
	snprintf(last_write, sizeof(last_write), "step %u took up GLINK", step);
	if (!rmtfs_start()) {
		printf("mpss: %u: could not open modem firmware services\n", step);
		return false;
	}
	lck_mtx_lock(&glink_lock);
	glink.features = GLINK_INTENT_REUSE;
	glink.agreed = glink.broken = false;
	glink.said = glink.heard = 0;
	for (unsigned c = 0; c < CHANNELS; c++) {
		struct glink_channel *channel = &glink.channel[c];

		channel->asked = channel->acknowledged = channel->open = false;
		channel->theirs = channel->our_intent_count = 0;
		bzero(channel->their_intents, sizeof(channel->their_intents));
	}
	bzero(glink.others, sizeof(glink.others));
	glink.trace = 60;
	glink.up = true;
	qrtr_hellos = qrtr_in = qrtr_out = qrtr_lookups = 0;
	doorbell.since = began = now_us();
	glink_say(GLINK_VERSION, GLINK_VERSION_1, glink.features, NULL, 0);
	lck_mtx_unlock(&glink_lock);
	if (glink.theirs == 0) {
		for (unsigned ms = 0; ms < 5000 && glink.theirs == 0; ms++) {
			if (glink_find_peer()) {
				break;
			}
			sleep_ms(1);
		}
		if (!glink_find_peer()) {
			tell("WCN3990: no usable modem TX FIFO after GLINK VERSION\n");
			return false;
		}
		tell("WCN3990: modem GLINK TX FIFO ready (%u bytes)\n", glink.theirs_size);
	}
	link_wanted = link_runs = true;
	if (kernel_thread_start(link_thread, NULL, &thread) != KERN_SUCCESS) {
		link_wanted = link_runs = false;
		printf("mpss: %u: no thread\n", step);
		return false;
	}
	link_thread_is = thread;
	thread_deallocate(thread);
	for (unsigned ms = 0; ms < 5000 && !glink.channel[CHANNEL_QRTR].open && !glink.broken; ms++) {
		sleep_ms(1);
	}
	sleep_ms(50);
	printf("mpss: %u: %llu ms after our version: versions %s (features %#x); the channel \"IPCRTR\" is %s; the modem also "
	    "opened \"%s\" \"%s\" \"%s\" \"%s\"\n", step, (now_us() - began) / 1000, glink.agreed ? "agreed" : "NOT AGREED", glink.features,
	    glink.channel[CHANNEL_QRTR].open ? "OPEN" : "NOT OPEN", glink.others[0], glink.others[1], glink.others[2], glink.others[3]);
	return glink.channel[CHANNEL_QRTR].open;
}

/* ---- step 10: QRTR ---------------------------------------------------------------------------------- */

static bool
step_qrtr(void)
{
	unsigned services = 0;

	if (!glink.channel[CHANNEL_QRTR].open) {
		return false;
	}
	PE_parse_boot_argn("modem_listen", &listen_seconds, sizeof(listen_seconds));
	announce("listen to QRTR on the channel: the DSP's hello (answered from the link's thread), and the services it tells of");
	for (unsigned ms = 0; ms < listen_seconds * 1000; ms++) {
		sleep_ms(1);
	}
	for (unsigned i = 0; i < sizeof(qrtr_servers) / sizeof(qrtr_servers[0]); i++) {
		services += qrtr_servers[i].there;
	}
	printf("mpss: %u: after %u s: %s; the DSP is node %u and has told of %u services; it looked for %u of ours; QRTR received %u "
	    "and sent %u datagrams\n", step, listen_seconds, qrtr_hellos ? "HELLO BOTH WAYS" : "NO HELLO FROM THE DSP", qrtr_peer,
	    services, qrtr_lookups, qrtr_in, qrtr_out);
	return qrtr_hellos != 0;
}

/* ---- the steps, and their end ----------------------------------------------------------------------- */

static bool
wcn3990_power(void)
{
	static const struct { const char *name; uint32_t mv; } supplies[] = {
		{ "ldoa1", 752 }, { "ldoa7", 1800 }, { "ldoc2", 1304 }, { "ldoc11", 3312 },
	};
	enum { VRM_ENABLE = 4, VRM_MODE = 8, PMIC5_LDO_HPM = 7, CXO_ACTIVE = 3 };
	uint32_t rails[sizeof(supplies) / sizeof(supplies[0])];
	uint32_t xo = hakios_cmd_db_address(cmd_db, CMD_DB_SIZE, "xo.lvl");
	uint32_t tcs = hakios_board()->rpmh.tcs_offset;
	const char *error;

	for (unsigned i = 0; i < sizeof(supplies) / sizeof(supplies[0]); i++) {
		rails[i] = hakios_cmd_db_address(cmd_db, CMD_DB_SIZE, supplies[i].name);
		if (((rails[i] >> 16) & 15) != CMD_DB_VRM) {
			tell("WCN3990: WLAN supply %s missing from RPMh VRM\n", supplies[i].name);
			return false;
		}
	}
	if ((xo >> 16) != CMD_DB_ARC) {
		tell("WCN3990: WLAN CXO resource xo.lvl missing from RPMh ARC\n");
		return false;
	}

	for (unsigned i = 0; i < sizeof(rails) / sizeof(rails[0]); i++) {
		const uint32_t address[] = { rails[i], rails[i] + VRM_MODE, rails[i] + VRM_ENABLE };

		const uint32_t value[] = { supplies[i].mv, PMIC5_LDO_HPM, 1 };

		hakios_rpmh_lock();
		error = hakios_rpmh_send_rsc(rsc.base, tcs, address, value, 3);
		hakios_rpmh_unlock();
		tell("WCN3990: WLAN RPMh %s (%#x) %u mV HPM enable: %s\n",
		    supplies[i].name, rails[i], supplies[i].mv, error ?: "acked");
		if (error != NULL) {
			return false;
		}
	}

	const uint32_t clock_value = CXO_ACTIVE;

	hakios_rpmh_lock();
	error = hakios_rpmh_send_rsc(rsc.base, tcs, &xo, &clock_value, 1);
	hakios_rpmh_unlock();
	tell("WCN3990: WLAN XO-only vote xo.lvl=%#x: %s\n", xo, error ?: "acked");
	if (error != NULL) {
		return false;
	}

	if (!mailbox_send("{class: clock, res: qdss, val: 1}")) {
		tell("WCN3990: AOSS QMP qdss clock vote: not taken\n");
		return false;
	}
	tell("WCN3990: AOSS QMP qdss clock vote: taken\n");
	sleep_ms(5);
	return true;
}

#include "wcn3990_wlfw.h"

static bool
wcn3990_assign(const struct wcn3990_region *region)
{
	enum { VMID_WLAN = 0x18, VMID_WLAN_CE = 0x19 };
	static const uint32_t wlan[] = { VMID_MSS_MSA, VMID_WLAN, VMID_WLAN_CE };
	struct {
		uint64_t address, size;
		_Alignas(64) uint32_t source[3];
		_Alignas(64) struct {
			uint32_t vmid, permission;
			uint64_t context;
			uint32_t context_size, reserved;
		} dest[3];
		_Alignas(64) uint64_t args[4];
	} *page;
	vm_offset_t memory = 0;
	uint64_t answer = ~0ull, pa;
	unsigned count = region->secure ? 2 : 3;
	int32_t result;

	if (kmem_alloc(kernel_map, &memory, PAGE_SIZE, KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		tell("WCN3990: cannot allocate SCM MSA arguments\n");
		return false;
	}
	page = (void *)memory;
	pa = kvtophys(memory);
	page->address = region->address;
	page->size = region->size;
	page->source[0] = VMID_HLOS;
	for (unsigned i = 0; i < count; i++) {
		page->dest[i].vmid = wlan[i];
		page->dest[i].permission = VM_PERM_RW;
	}
	page->args[0] = sizeof(page->source[0]);
	page->args[1] = pa + offsetof(typeof(*page), dest);
	page->args[2] = count * sizeof(page->dest[0]);
	FlushPoC_DcacheRegion(memory, sizeof(*page));
	settle();
	result = scm("assign WLAN MSA", SCM_MP_ASSIGN, SCM_ASSIGN_ARGUMENTS, pa, 16,
	    pa + offsetof(typeof(*page), source), pa + offsetof(typeof(*page), args), &answer);
	kmem_free(kernel_map, memory, PAGE_SIZE);
	tell("WCN3990: MSA assign %#llx+%#x secure=%u SCM=%d result=%#llx\n",
	    region->address, region->size, region->secure, result, answer);
	return result == 0 && answer == 0;
}

#include "wcn3990_snoc.h"
#include "wcn3990_station.h"

static bool (*const steps[STEPS])(void) = {
	step_survey, step_firmware, step_mailbox, step_header, step_image, step_our_item, step_start, step_queues, step_link,
	step_qrtr,
};

static bool
wcn3990_register(void)
{
	return wcn3990_discover(last_step >= 13);
}

static bool (*const wlan_steps[])(void) = {
	wcn3990_register, wcn3990_msa, wcn3990_start_firmware, wcn3990_wait_ready, wcn3990_radio_on, wcn3990_ce_receive,
	wcn3990_ce_htc, wcn3990_ce_wmi, wcn3990_htt_init, wcn3990_station_setup, wcn3990_boot_scan,
};
#define WCN3990_STEPS (10u + (uint32_t)(sizeof(wlan_steps) / sizeof(wlan_steps[0])))

static bool keep;                       /* the DSP and the link stay up while the system runs (modem_keep, modem=1) */

static bool
steps_over(uint32_t done)
{
	bool stopped = true;

	lck_mtx_lock(&dsp_lock);
	if (wcn3990_sta.published) {
		tell("WCN3990: keeping WLAN mission mode and MSS services for en0\n");
		lck_mtx_unlock(&dsp_lock);
		return true;
	}
	if (wcn3990_msa_attempted && done != last_step) {
		tell("WCN3990: keeping MSS services and DSP memory after incomplete WLAN bring-up\n");
		lck_mtx_unlock(&dsp_lock);
		return true;
	}
	if (dsp_started && wcn3990_mode_attempted) {
		bool off = wcn3990_set_mode(WCN3990_OFF);
		if (!off && wcn3990_msa_attempted) {
			tell("WCN3990: keeping MSS services and DSP memory after WLAN_MODE off failed\n");
			lck_mtx_unlock(&dsp_lock);
			return false;
		}
	}
	qmi_handle_release(&wcn3990_daemon_qmi);
	qmi_handle_release(&wcn3990_qmi);
	if (dsp_started && done == last_step && keep) {
		printf("mpss: THE MODEM STAYS ON while the system runs%s\n", link_runs ? ", and the link with it" : "");
	} else if (dsp_started) {
		stopped = dsp_shutdown("the steps are over");
	}
	lck_mtx_unlock(&dsp_lock);
	return stopped;
}

/* When the run ends in order: a DSP that runs is shut down, for the next kernel to start again. */
void
hakios_mpss_stop(void)
{
	rmtfs_stop();
	lck_mtx_lock(&dsp_lock);
	bool station = wcn3990_sta.published;
	if (station) {
		wcn3990_sta.published = false;
		os_atomic_store(&wcn3990_sta.phase, HAKIOS_STA_OFF, release);
		if (wcn3990_transport_live()) {
			wcn3990_set_mode(WCN3990_OFF);
		}
		qmi_handle_release(&wcn3990_daemon_qmi);
		qmi_handle_release(&wcn3990_qmi);
	}
	if (dsp_started) {
		unsigned services = 0;
		uint32_t node = qrtr_peer;
		bool down, linked = qrtr_peer_known;

		for (unsigned i = 0; i < sizeof(qrtr_servers) / sizeof(qrtr_servers[0]); i++) {
			services += qrtr_servers[i].there;
		}
		down = dsp_shutdown("the run is about to end");
		/* (said again at the end: a long run's log keeps its beginning and its end, and the middle may be gone) */
		tell("mpss: the modem is off: it had been up%s (node %u, %u services), it %s, and TrustZone %s\n",
		    linked ? " and linked" : ", NOT LINKED", node, services, stopped_by_its_word ? "stopped when asked" :
		    "DID NOT SAY IT HAD STOPPED", down ? "has shut it down" : "DID NOT SHUT IT DOWN");
	}
	lck_mtx_unlock(&dsp_lock);
	if (station) {
		hakios_sta_attach(NULL);
	}
}

/* The same on a panic's way back to the loader: one processor, interrupts off, no lock, no sleep. */
void
hakios_mpss_quiesce(void)
{
	if (!dsp_started) {
		return;
	}
	leaving = true;
	new_from = ~0u;
	dsp_shutdown("the kernel is on its way back to the loader");
}

static void
run_steps(void)
{
	uint32_t done = 0;

	for (step = 1; step <= last_step; step++) {
		bool (*run)(void) = step > 10 ? wlan_steps[step - 11] : steps[step - 1];

		tell("WCN3990: step %u begin\n", step);
		bool passed;
		if (step > 10) {
			lck_mtx_lock(&dsp_lock);
			passed = dsp_started && run();
			lck_mtx_unlock(&dsp_lock);
			if (passed && step == WCN3990_STEPS) {
				passed = wcn3990_station_publish();
			}
		} else {
			passed = run();
		}
		if (!passed) {
			tell("%s: step %u failed\n", "WCN3990", step);
			break;
		}
		tell("%s: step %u done\n", "WCN3990", step);
		done = step;
	}
	image_forget();
	step = done;
	new_from = WCN3990_STEPS + 1;
	bool stopped = steps_over(done);

	if (!wcn3990_msa_attempted && !dsp_started && !link_runs) {
		stopped = rmtfs_release() && stopped;
		rmtfs_discard();
	}
	tell("WCN3990: requested=%u completed=%u result=%s\n", last_step, done,
	    !stopped ? "SHUTDOWN-FAILED" : done == last_step ? "PASS" : "STOP");
	printf("mpss: over after step %u; %s\n", done, last_write);
}

/*
 * Wait for firmware on the root if no modem partition supplies it. The kernel first mounts
 * the loader's resident image and init may move the root to flash later. Two minutes at most.
 */
static bool
root_has_file(const char *path)
{
	vnode_t vnode = NULLVP;

	if (rootvnode == NULLVP || vnode_lookup(path, 0, &vnode, vfs_context_kernel()) != 0) {
		return false;
	}
	bool regular = vnode_vtype(vnode) == VREG;
	vnode_put(vnode);
	return regular;
}

static const char *
wcn3990_find_root(void)
{
	const bool needs_wlan = last_step >= 9;
	char path[128];

	for (unsigned i = 0; i < sizeof(wcn3990_fw_dirs) / sizeof(wcn3990_fw_dirs[0]); i++) {
		snprintf(path, sizeof(path), "%s/%smodem.mdt", wcn3990_fw_dirs[i], i == 0 ? "image/" : "");
		if (!root_has_file(path)) {
			continue;
		}
		snprintf(path, sizeof(path), "%s/wlanmdsp.mbn", wcn3990_fw_dirs[i]);
		if (!needs_wlan || root_has_file(path)) {
			return wcn3990_fw_dirs[i];
		}
		snprintf(path, sizeof(path), "%s/image/wlanmdsp.mbn", wcn3990_fw_dirs[i]);
		if (!needs_wlan || root_has_file(path)) {
			return wcn3990_fw_dirs[i];
		}
	}
	return NULL;
}

static bool
wait_for_wcn3990_root(void)
{
	uint32_t ufs = 0;

	PE_parse_boot_argn("ufs", &ufs, sizeof(ufs));
	tell("WCN3990: waiting up to 120 s for %s/image and /fw fallback\n", WCN3990_FW_DIR);
	for (unsigned waited = 0; waited < 600; waited++) {
		if (ufs != 2 || root_has_file("/hakios/sbin/init") || root_has_file("/sbin/launchd.darwin")) {
			wcn3990_fw_root = wcn3990_find_root();
			if (wcn3990_fw_root != NULL) {
				tell("WCN3990: using firmware from %s\n", wcn3990_fw_root);
				return true;
			}
		}
		sleep_ms(200);
	}
	return false;
}

static bool
wait_for_image(void)
{
	return wait_for_wcn3990_root();
}

/* modem_step=N: the steps once the root is there, then back to the loader if modem_return=1 says so. */
static void
steps_thread(__unused void *parameter, __unused wait_result_t result)
{
	bool found = last_step >= 2 ? wait_for_image() : true;

	if (!found) {
		tell("WCN3990: requested=%u completed=0 STOP: modem.mdt%s unavailable after 120 s\n",
		    last_step, last_step >= 9 ? " or image/wlanmdsp.mbn" : "");
	} else {
		run_steps();
	}
	thread_terminate(current_thread());
}

/* Called while the system starts (bsd/dev/board/input.c), after the Wi-Fi's start has been set going. */
void
hakios_mpss_init(void)
{
	uint32_t on = 0;
	thread_t thread;
	const struct hakios_board *board = hakios_board();
	bool wcn = board != NULL && hakios_board_has(HAKIOS_HAS_WIFI_WCN3990) &&
	    strcmp(board->soc, "sm8150") == 0;

	/* The native WCN3990 path starts with wifi=1 by default; an explicit step or wifi=0 overrides it. */
	if (wcn && !PE_parse_boot_argn("wcn3990_step", &last_step, sizeof(last_step)) &&
	    (!PE_parse_boot_argn("wifi", &on, sizeof(on)) || on == 1)) {
		last_step = WCN3990_STEPS;
		tell("WCN3990: starting WLAN (step %u)\n", last_step);
	}
	if (last_step != 0) {
		if (!wcn || board->ipc.apcs == 0 || board->ipc.smem_size != SMEM_SIZE ||
		    board->ipc.smem == 0 || board->ipc.smem_lock == 0 || board->ipc.aoss == 0 ||
		    board->rpmh.rsc == 0 || board->rpmh.cmd_db == 0 || board->rpmh.cmd_db_size != CMD_DB_SIZE ||
		    board->rpmh.tcs_offset == 0) {
			tell("WCN3990: requires the board's SM8150 APCS, SMEM and RPMh resources\n");
			return;
		}
		if (option("qca6390_step")) {
			tell("WCN3990: disable qca6390_step to run the integrated WLAN diagnostic\n");
			return;
		}
		mpss_memory = NABU_MPSS_MEMORY;
		mpss_memory_size = NABU_MPSS_MEMORY_SIZE;
		smem_phys = board->ipc.smem;
		smem_lock.phys = board->ipc.smem_lock;
		apcs.phys = board->ipc.apcs;
		aoss.phys = board->ipc.aoss;
		rsc.phys = board->rpmh.rsc;
		cmd_db_phys = board->rpmh.cmd_db;
		last_step = MIN(last_step, WCN3990_STEPS);
		pause_ms = 0;
		tell("WCN3990: MSS PAS %u reservation %#x+%#x, SMEM %#x, APCS %#x\n",
		    pas_mpss, mpss_memory, mpss_memory_size, smem_phys, apcs.phys);
		if (kernel_thread_start(steps_thread, NULL, &thread) != KERN_SUCCESS) {
			tell("WCN3990: cannot start the MSS worker\n");
			return;
		}
		thread_deallocate(thread);
		return;
	}
}


/* Minimal AP/hotspot plumbing: the station's AP mode registers its ops here (hotdogb has no hotspot yet). */
static const struct hakios_ap_ops *wcn3990_ap_ops_cur;

void
hakios_ap_attach(const struct hakios_ap_ops *ops)
{
	wcn3990_ap_ops_cur = ops;
}

int
hakios_ap_configure(const struct hakios_ap_config *cfg)
{
	const struct hakios_ap_ops *ops = wcn3990_ap_ops_cur;

	if (cfg == NULL) {
		return EINVAL;
	}
	if (ops == NULL) {
		return ENXIO;
	}
	if (cfg->enable) {
		return ops->start(cfg);
	}
	return ops->stop();
}

void
hakios_ap_get_status(struct hakios_ap_status *st)
{
	bzero(st, sizeof(*st));
	if (wcn3990_ap_ops_cur != NULL) {
		wcn3990_ap_ops_cur->status(st);
	}
}
