/* Nabu ICNSS SNOC bring-up. Included by mpss.c after the WLFW client. */
#include "wcn3990_htc.h"
#include "wcn3990_wmi.h"

#define WCN3990_SHADOW_PHYS     0x18830000u
#define WCN3990_SHADOW_SIZE     0x4000u
#define WCN3990_SHADOW_SRC      0x2000u
#define WCN3990_CE_PHYS         0x18a40000u
#define WCN3990_CE_STRIDE       0x1000u
#define WCN3990_CE_MAP_SIZE     0x10000u
#define WCN3990_SID             0x640u
#define WCN3990_SID_MASK        1u
#define WCN3990_IOVA            0xa0000000u
#define WCN3990_GRANULE         0x1000u
#define WCN3990_ARENA_SIZE      0x200000u
#define WCN3990_RX_ENTRIES      64u
#define WCN3990_RX_SIZE         2048u
#define WCN3990_RRI             0xc00u
#define WCN3990_RX_DATA         0x1000u
#define WCN3990_TX_RING         0x800u
#define WCN3990_TX_DATA         0x41000u
#define WCN3990_HTC_TX_STRIDE   512u
#define WCN3990_TX_STRIDE       1280u
#define WCN3990_HTT_TX_RING     0x4d000u
#define WCN3990_HTT_TX_DATA     0x4e000u
#define WCN3990_HTT_TX_ENTRIES  256u
#define WCN3990_HTT_TX_STRIDE   128u
#define WCN3990_HTT_RING        0x56000u
#define WCN3990_HTT_INDEX       0x57000u
#define WCN3990_HTT_BUFFERS     0x58000u
#define WCN3990_HTT_ENTRIES     512u
#define WCN3990_HTT_FILL        (WCN3990_HTT_ENTRIES / 2 - 1)
#define WCN3990_RX_BATCH        8u
#define WCN3990_WMI_MEMORY      0xd8000u
#define WCN3990_TXLOG_RING      0x1b8000u
#define WCN3990_TXLOG_DATA      0x1b9000u
#define WCN3990_TXLOG_PIPE      11u
#define WCN3990_DATA_TX_SLOTS   32u
#define WCN3990_DATA_TX_STRIDE  2048u
#define WCN3990_DATA_DMA        0x1dc000u
#define WCN3990_HTT_FRAG_BANK   0x1ec000u
#define WCN3990_MGMT_DMA        (WCN3990_ARENA_SIZE - WCN3990_GRANULE)
#define WCN3990_PTE_RW          (3ull | 1ull << 6 | 3ull << 8 | 1ull << 10 | 1ull << 11 | 3ull << 53)
#define WCN3990_PA_MASK         0x0000000ffffff000ull

#define CE_SRC_BASE_LO          0x00
#define CE_SRC_BASE_HI          0x04
#define CE_SRC_SIZE             0x08
#define CE_SRC_WR               0x3c
#define CE_SRC_RD               0x44
#define CE_SRC_WATERMARK        0x4c
#define CE_SRC_SWAP             (1u << 17)
#define CE_SRC_MAX_MASK         0xffffu
#define CE_DST_BASE_LO          0x0c
#define CE_DST_BASE_HI          0x10
#define CE_DST_SIZE             0x14
#define CE_CTRL                 0x18
#define CE_HOST_IE              0x2c
#define CE_MISC_IE              0x34
#define CE_MISC_IS              0x38
#define CE_DST_WR               0x40
#define CE_DST_RD               0x48
#define CE_DST_WATERMARK        0x50
#define CE_RRI_LO               0xc004
#define CE_RRI_HI               0xc008
#define CE_DST_SWAP             (1u << 18)
#define CE_WRITE_RRI            (1u << 19)
#define CE_ERROR_MASK           0x3e0u

struct wcn3990_ce_desc {
	uint64_t address;
	uint16_t length, flags;
	uint32_t hash;
};
_Static_assert(sizeof(struct wcn3990_ce_desc) == 16, "WCN3990 CE descriptor ABI");
_Static_assert(WCN3990_RX_DATA + 2 * WCN3990_RX_ENTRIES * WCN3990_RX_SIZE <= WCN3990_TX_DATA &&
    WCN3990_TX_DATA + 16 * WCN3990_HTC_TX_STRIDE + 32 * WCN3990_TX_STRIDE <= WCN3990_HTT_TX_RING &&
    WCN3990_HTT_TX_RING + WCN3990_HTT_TX_ENTRIES * sizeof(struct wcn3990_ce_desc) <= WCN3990_HTT_TX_DATA &&
    WCN3990_HTT_TX_DATA + WCN3990_HTT_TX_ENTRIES * WCN3990_HTT_TX_STRIDE <= WCN3990_HTT_RING &&
    WCN3990_HTT_RING + WCN3990_HTT_ENTRIES * sizeof(uint64_t) <= WCN3990_HTT_INDEX &&
    WCN3990_HTT_INDEX + WCN3990_GRANULE <= WCN3990_HTT_BUFFERS &&
    WCN3990_HTT_BUFFERS + WCN3990_HTT_FILL * WCN3990_RX_SIZE <= WCN3990_WMI_MEMORY &&
    WCN3990_WMI_MEMORY < WCN3990_TXLOG_RING &&
    WCN3990_TXLOG_RING + WCN3990_RX_ENTRIES * sizeof(struct wcn3990_ce_desc) <= WCN3990_TXLOG_DATA &&
    WCN3990_TXLOG_DATA + WCN3990_RX_ENTRIES * WCN3990_RX_SIZE <= WCN3990_DATA_DMA &&
    WCN3990_DATA_DMA + WCN3990_DATA_TX_SLOTS * WCN3990_DATA_TX_STRIDE <= WCN3990_HTT_FRAG_BANK &&
    WCN3990_WMI_INIT_MAX <= WCN3990_TX_STRIDE && WCN3990_ARENA_SIZE <= 512 * WCN3990_GRANULE,
    "WCN3990 CE buffer layout");

static const uint32_t wcn3990_context_regs[] = {
	SMMU_CB_SCTLR, SMMU_CB_TCR2, SMMU_CB_TCR, SMMU_CB_TTBR0, SMMU_CB_TTBR0 + 4,
	SMMU_CB_TTBR1, SMMU_CB_TTBR1 + 4, SMMU_CB_MAIR0, SMMU_CB_MAIR1,
};
static struct {
	vm_offset_t memory, tables, ce, shadow, gr1, cb;
	uint32_t match, context, old_smr, old_s2cr, old_cbar, old_cba2r;
	uint32_t old_context[sizeof(wcn3990_context_regs) / sizeof(wcn3990_context_regs[0])];
	unsigned first[2], posted[2], tx_index[3], htt_rx_index, htt_rx_events, data_tx_completed;
	uint8_t wmi_endpoint, htt_endpoint, txlog_endpoint, max_endpoints, wmi_credits, wmi_seq, htt_seq;
	uint8_t ready_mac[6];
	uint16_t credit_size, wmi_max_message, low_5g, high_5g;
	uint32_t eeprom_rd, rf_chains, data_tx_busy;
	bool bound, mgmt_by_ref, peer_assoc_conf, sync_delete, has_5g;
	bool htt_rx_ready, htt_rx_fault, txlog_requested, txlog_ready, txlog_used;
	unsigned txlog_first, txlog_posted, txlog_frames, txlog_records;
} wcn3990_dma;

/* With the SMMU lock held, or from the single-core panic path after PAS shutdown. */
static bool
wcn3990_ce_detach(void)
{
	if (wcn3990_dma.bound) {
		vm_offset_t smmu = apps_smmu.base;
		vm_offset_t cb = wcn3990_dma.cb;
		uint32_t match = wcn3990_dma.match, context = wcn3990_dma.context;

		wr(smmu + SMMU_SMR(match), wcn3990_dma.old_smr);
		wr(smmu + SMMU_S2CR(match), wcn3990_dma.old_s2cr);
		settle();
		if (rd(smmu + SMMU_SMR(match)) != wcn3990_dma.old_smr ||
		    rd(smmu + SMMU_S2CR(match)) != wcn3990_dma.old_s2cr) {
			tell("WCN3990: SMMU detach readback failed; retaining DMA memory\n");
			return false;
		}
		wr(cb + SMMU_CB_SCTLR, 0);
		wr(wcn3990_dma.gr1 + SMMU_CBAR(context), wcn3990_dma.old_cbar);
		wr(wcn3990_dma.gr1 + SMMU_CBA2R(context), wcn3990_dma.old_cba2r);
		for (unsigned i = 1; i < sizeof(wcn3990_context_regs) / sizeof(wcn3990_context_regs[0]); i++) {
			wr(cb + wcn3990_context_regs[i], wcn3990_dma.old_context[i]);
		}
		wr(cb + SMMU_CB_SCTLR, wcn3990_dma.old_context[0]);
		settle();
		wcn3990_dma.bound = false;
		tell("WCN3990: SNOC stream detached from the CE arena\n");
	}
	return true;
}

static void
wcn3990_ce_quiesce_pipes(void)
{
	if (wcn3990_dma.ce == 0 || !dsp_started) {
		return;
	}
	static const unsigned rx_pipes[] = { 1, 2, WCN3990_TXLOG_PIPE };
	static const unsigned tx_pipes[] = { 0, 3, 4 };
	for (unsigned i = 0; i < sizeof(rx_pipes) / sizeof(rx_pipes[0]); i++) {
		vm_offset_t reg = wcn3990_dma.ce + rx_pipes[i] * WCN3990_CE_STRIDE;
		wr(reg + CE_HOST_IE, 0);
		wr(reg + CE_MISC_IE, 0);
		wr(reg + CE_DST_SIZE, 0);
		wr(reg + CE_DST_WR, rd(reg + CE_DST_RD));
		wr(reg + CE_MISC_IS, CE_ERROR_MASK);
	}
	for (unsigned i = 0; i < sizeof(tx_pipes) / sizeof(tx_pipes[0]); i++) {
		vm_offset_t reg = wcn3990_dma.ce + tx_pipes[i] * WCN3990_CE_STRIDE;
		wr(reg + CE_HOST_IE, 0);
		wr(reg + CE_MISC_IE, 0);
		wr(reg + CE_SRC_SIZE, 0);
		wr(reg + CE_SRC_WR, rd(reg + CE_SRC_RD));
		wr(reg + CE_MISC_IS, CE_ERROR_MASK);
	}
	settle();
}

static bool
wcn3990_ce_cleanup(void)
{
	wcn3990_ce_quiesce_pipes();
	lck_mtx_lock(&hakios_smmu_lock);
	bool detached = wcn3990_ce_detach();
	lck_mtx_unlock(&hakios_smmu_lock);
	if (!detached) {
		return false;
	}
	if (wcn3990_dma.cb) {
		ml_io_unmap(wcn3990_dma.cb, WCN3990_GRANULE);
	}
	if (wcn3990_dma.gr1) {
		ml_io_unmap(wcn3990_dma.gr1, WCN3990_GRANULE);
	}
	if (wcn3990_dma.shadow) {
		ml_io_unmap(wcn3990_dma.shadow, WCN3990_SHADOW_SIZE);
	}
	if (wcn3990_dma.ce) {
		ml_io_unmap(wcn3990_dma.ce, WCN3990_CE_MAP_SIZE);
	}
	if (wcn3990_dma.tables) {
		kmem_free(kernel_map, wcn3990_dma.tables, round_page(3 * WCN3990_GRANULE));
	}
	if (wcn3990_dma.memory) {
		kmem_free(kernel_map, wcn3990_dma.memory, WCN3990_ARENA_SIZE);
	}
	bzero(&wcn3990_dma, sizeof(wcn3990_dma));
	return true;
}

/* Map the CE buffers and the bounded WMI host-memory arena for the WCN3990 stream. */
static bool
wcn3990_dma_tables(void)
{
	if (kmem_alloc(kernel_map, &wcn3990_dma.memory, WCN3990_ARENA_SIZE,
	    KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS ||
	    kmem_alloc(kernel_map, &wcn3990_dma.tables, round_page(3 * WCN3990_GRANULE),
	    KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		return false;
	}

	uint64_t *root = (void *)wcn3990_dma.tables;
	uint64_t *middle = root + WCN3990_GRANULE / sizeof(*root);
	uint64_t *leaf = middle + WCN3990_GRANULE / sizeof(*middle);
	uint64_t root_pa = kvtophys((vm_offset_t)root);
	uint64_t middle_pa = kvtophys((vm_offset_t)middle);
	uint64_t leaf_pa = kvtophys((vm_offset_t)leaf);
	if (!root_pa || !middle_pa || !leaf_pa || ((root_pa | middle_pa | leaf_pa) & ~WCN3990_PA_MASK) != 0) {
		return false;
	}
	root[WCN3990_IOVA >> 30] = middle_pa | 3;
	middle[(WCN3990_IOVA >> 21) & 511] = leaf_pa | 3;
	for (unsigned offset = 0; offset < WCN3990_ARENA_SIZE; offset += WCN3990_GRANULE) {
		uint64_t pa = kvtophys(wcn3990_dma.memory + offset);

		if (pa == 0 || (pa & ~WCN3990_PA_MASK) != 0) {
			return false;
		}
		leaf[offset / WCN3990_GRANULE] = pa | WCN3990_PTE_RW;
	}
	FlushPoC_DcacheRegion(wcn3990_dma.tables, 3 * WCN3990_GRANULE);
	settle();
	return true;
}

/* With the apps SMMU lock held, reserve an unused match and an inactive bank. */
static bool
wcn3990_dma_bind(void)
{
	bool used[256] = { false };
	uint32_t match = UINT32_MAX, context;
	const uint32_t stream = (1u << 31) | (WCN3990_SID_MASK << 16) | WCN3990_SID;
	vm_offset_t smmu, cb;

	need(&apps_smmu);
	smmu = apps_smmu.base;
	if (smmu == 0 || (rd(smmu + SMMU_SCR0) & 9) != 0) {
		return false;
	}
	uint32_t id0 = rd(smmu + SMMU_IDR0), id1 = rd(smmu + SMMU_IDR1);
	uint32_t page = (id1 >> 31) ? 0x10000 : 0x1000;
	uint32_t pages = 2u << ((id1 >> 28) & 7);
	if ((id0 & (1u << 27)) == 0 || 2 * page * pages != 0x100000 || (id1 & 0xff) > pages) {
		return false;
	}
	for (unsigned n = 0; n < (id0 & 0xff); n++) {
		uint32_t smr = rd(smmu + SMMU_SMR(n));

		if (smr >> 31) {
			uint32_t mask = ((smr >> 16) & 0x7fff) | WCN3990_SID_MASK;

			if (((smr ^ WCN3990_SID) & ~mask & 0x7fff) == 0) {
				tell("WCN3990: SMMU match %u already covers SID %#x\n", n, WCN3990_SID);
				return false;
			}
			used[rd(smmu + SMMU_S2CR(n)) & 0xff] = true;
		} else if (match == UINT32_MAX) {
			match = n;
		}
	}
	if (match == UINT32_MAX) {
		return false;
	}
	wcn3990_dma.gr1 = ml_io_map(apps_smmu.phys + page, WCN3990_GRANULE);
	if (wcn3990_dma.gr1 == 0) {
		return false;
	}
	for (context = (id1 >> 16) & 0xff; context < (id1 & 0xff); context++) {
		if (used[context]) {
			continue;
		}
		cb = ml_io_map(apps_smmu.phys + (pages + context) * page, WCN3990_GRANULE);
		if (cb == 0) {
			return false;
		}
		if ((rd(cb + SMMU_CB_SCTLR) & 1) == 0) {
			wcn3990_dma.cb = cb;
			break;
		}
		ml_io_unmap(cb, WCN3990_GRANULE);
	}
	if (!wcn3990_dma.cb) {
		return false;
	}

	wcn3990_dma.match = match;
	wcn3990_dma.context = context;
	wcn3990_dma.old_smr = rd(smmu + SMMU_SMR(match));
	wcn3990_dma.old_s2cr = rd(smmu + SMMU_S2CR(match));
	wcn3990_dma.old_cbar = rd(wcn3990_dma.gr1 + SMMU_CBAR(context));
	wcn3990_dma.old_cba2r = rd(wcn3990_dma.gr1 + SMMU_CBA2R(context));
	for (unsigned i = 0; i < sizeof(wcn3990_context_regs) / sizeof(wcn3990_context_regs[0]); i++) {
		wcn3990_dma.old_context[i] = rd(cb + wcn3990_context_regs[i]);
	}
	wcn3990_dma.bound = true;
	uint64_t ttbr = kvtophys(wcn3990_dma.tables) | (uint64_t)context << 48;
	wr(wcn3990_dma.gr1 + SMMU_CBAR(context), SMMU_CBAR_STAGE_1);
	wr(wcn3990_dma.gr1 + SMMU_CBA2R(context), SMMU_CBA2R_64_BIT);
	wr(cb + SMMU_CB_TCR2, SMMU_TCR2);
	wr(cb + SMMU_CB_TCR, SMMU_TCR_39_BITS);
	wr(cb + SMMU_CB_TTBR0, (uint32_t)ttbr);
	wr(cb + SMMU_CB_TTBR0 + 4, (uint32_t)(ttbr >> 32));
	wr(cb + SMMU_CB_MAIR0, SMMU_MAIR0);
	wr(cb + SMMU_CB_FSR, SMMU_FSR_ALL);
	wr(cb + SMMU_CB_TLBIASID, context);
	wr(cb + SMMU_CB_TLBSYNC, 1);
	for (unsigned ms = 0; rd(cb + SMMU_CB_TLBSTATUS) & 1; ms++) {
		if (ms == 100) {
			return false;
		}
		sleep_ms(1);
	}
	wr(cb + SMMU_CB_SCTLR, SMMU_SCTLR_ON);
	wr(smmu + SMMU_S2CR(match), context);
	wr(smmu + SMMU_SMR(match), stream);
	settle();
	if (rd(smmu + SMMU_SMR(match)) != stream || (rd(smmu + SMMU_S2CR(match)) & 0x300ff) != context ||
	    (rd(cb + SMMU_CB_SCTLR) & 1) == 0 || rd(cb + SMMU_CB_TTBR0) != (uint32_t)ttbr ||
	    rd(cb + SMMU_CB_TTBR0 + 4) != (uint32_t)(ttbr >> 32)) {
		return false;
	}
	tell("WCN3990: SNOC SID %#x mask %#x context %u IOVA %#x+%#x\n",
	    WCN3990_SID, WCN3990_SID_MASK, context, WCN3990_IOVA, WCN3990_ARENA_SIZE);
	return true;
}

static bool
wcn3990_ce_prepare(void)
{
	if (hakios_board()->smmu.apps != apps_smmu.phys || !wcn3990_dma_tables()) {
		tell("WCN3990: cannot prepare the CE DMA arena\n");
		return false;
	}
	lck_mtx_lock(&hakios_smmu_lock);
	bool bound = wcn3990_dma_bind();
	lck_mtx_unlock(&hakios_smmu_lock);
	if (!bound) {
		tell("WCN3990: cannot bind the CE stream to the apps SMMU\n");
	}
	return bound;
}

/* Poll the initial HTC message on the two firmware-to-host control pipes. */
static bool
wcn3990_ce_post_receive(void)
{
	struct wcn3990_ce_desc *ring[2];
	vm_offset_t ce;

	if (!wcn3990_ce_prepare()) {
		return false;
	}
	ce = ml_io_map(WCN3990_CE_PHYS, WCN3990_CE_MAP_SIZE);
	if (ce == 0) {
		tell("WCN3990: cannot map SNOC CE registers at %#x\n", WCN3990_CE_PHYS);
		return false;
	}
	wcn3990_dma.ce = ce;
	wcn3990_dma.shadow = ml_io_map(WCN3990_SHADOW_PHYS, WCN3990_SHADOW_SIZE);
	if (wcn3990_dma.shadow == 0) {
		tell("WCN3990: cannot map CE shadow doorbells at %#x\n", WCN3990_SHADOW_PHYS);
		return false;
	}
	tell("WCN3990: SNOC CE register block at %#x, polling CE1 and CE2\n", WCN3990_CE_PHYS);
	for (unsigned i = 0; i < 2; i++) {
		vm_offset_t reg = ce + (i + 1) * WCN3990_CE_STRIDE;
		uint32_t offset = i * WCN3990_RX_ENTRIES * sizeof(*ring[i]);
		uint32_t read = rd(reg + CE_DST_RD), write = rd(reg + CE_DST_WR);

		if (read >= WCN3990_RX_ENTRIES || write != read || rd(reg + CE_DST_SIZE) != 0) {
			tell("WCN3990: CE%u is already configured or unavailable (rd=%#x wr=%#x)\n", i + 1, read, write);
			return false;
		}
		wcn3990_dma.first[i] = read;
		wcn3990_dma.posted[i] = (read + WCN3990_RX_ENTRIES - 1) % WCN3990_RX_ENTRIES;

		if (last_step > 18) {
			wcn3990_dma.posted[i] &= ~(WCN3990_RX_BATCH - 1);
		}
		ring[i] = (void *)(wcn3990_dma.memory + offset);
		for (unsigned slot = 0; slot < WCN3990_RX_ENTRIES; slot++) {
			ring[i][slot].address = WCN3990_IOVA + WCN3990_RX_DATA + (i * WCN3990_RX_ENTRIES + slot) * WCN3990_RX_SIZE;
		}
	}
	FlushPoC_DcacheRegion(wcn3990_dma.memory, WCN3990_ARENA_SIZE);
	settle();
	wr(ce + CE_RRI_LO, WCN3990_IOVA + WCN3990_RRI);
	wr(ce + CE_RRI_HI, 0);
	settle();
	if (rd(ce + CE_RRI_LO) != WCN3990_IOVA + WCN3990_RRI || (rd(ce + CE_RRI_HI) & 0x1f) != 0) {
		tell("WCN3990: CE read-index writeback address did not take\n");
		return false;
	}
	for (unsigned i = 0; i < 2; i++) {
		vm_offset_t reg = ce + (i + 1) * WCN3990_CE_STRIDE;
		uint32_t base = WCN3990_IOVA + i * WCN3990_RX_ENTRIES * sizeof(*ring[i]);

		wr(reg + CE_HOST_IE, 0);
		wr(reg + CE_MISC_IE, 0);
		wr(reg + CE_MISC_IS, CE_ERROR_MASK);
		wr(reg + CE_DST_BASE_LO, base);
		wr(reg + CE_DST_BASE_HI, 0);
		wr(reg + CE_DST_SIZE, WCN3990_RX_ENTRIES);
		wr(reg + CE_CTRL, (rd(reg + CE_CTRL) & ~CE_DST_SWAP) | CE_WRITE_RRI);
		wr(reg + CE_DST_WATERMARK, WCN3990_RX_ENTRIES);
		settle();
		if (rd(reg + CE_DST_BASE_LO) != base || rd(reg + CE_DST_SIZE) != WCN3990_RX_ENTRIES) {
			tell("WCN3990: CE%u ring readback failed\n", i + 1);
			return false;
		}
		wr(reg + CE_DST_WR, wcn3990_dma.posted[i]);
		unsigned count = (wcn3990_dma.posted[i] + WCN3990_RX_ENTRIES - wcn3990_dma.first[i]) % WCN3990_RX_ENTRIES;
		tell("WCN3990: CE%u posted %u RX buffers at ring IOVA %#x\n", i + 1, count, base);
	}

	return true;
}

static bool
wcn3990_ce_dma_ok(void)
{
	uint32_t fsr = rd(wcn3990_dma.cb + SMMU_CB_FSR);

	if ((fsr & SMMU_FSR_ALL) == 0) {
		return true;
	}
	tell("WCN3990: CE DMA fault, FSR=%#x FAR=%#x\n", fsr, rd(wcn3990_dma.cb + SMMU_CB_FAR));
	return false;
}

static const uint8_t *
wcn3990_ce_wait(unsigned endpoint, uint32_t id, unsigned *size)
{
	unsigned first_pipe = endpoint == 0 ? 0 : 1;
	unsigned tx_pipe = endpoint == 0 ? 0 : 3;
	vm_offset_t tx = wcn3990_dma.ce + tx_pipe * WCN3990_CE_STRIDE;

	for (unsigned wait = 0; wait < 5000 && link_runs && !os_atomic_load(&wcn3990_gone, acquire); wait += 10) {
		vm_offset_t cb = wcn3990_dma.cb;
		uint32_t fault = rd(cb + SMMU_CB_FSR) & SMMU_FSR_ALL;
		if (fault != 0) {
			uint64_t iova = rd(cb + SMMU_CB_FAR) | (uint64_t)rd(cb + SMMU_CB_FAR + 4) << 32;
			tell("WCN3990: CE SMMU fault status %#x IOVA %#llx syndrome %#x\n",
			    fault, (unsigned long long)iova, rd(cb + SMMU_CB_FSYNR0));
			return NULL;
		}
		uint32_t tx_status = rd(tx + CE_MISC_IS);
		if (tx_status & CE_ERROR_MASK) {
			tell("WCN3990: CE%u TX error status %#x\n", tx_pipe, tx_status);
			return NULL;
		}
		for (unsigned i = first_pipe; i < 2; i++) {
			vm_offset_t reg = wcn3990_dma.ce + (i + 1) * WCN3990_CE_STRIDE;
			struct wcn3990_ce_desc *ring = (void *)(wcn3990_dma.memory + i * WCN3990_RX_ENTRIES * sizeof(*ring));
			uint32_t status = rd(reg + CE_MISC_IS);

			if (status & CE_ERROR_MASK) {
				tell("WCN3990: CE%u error status %#x\n", i + 1, status);
				return NULL;
			}
			FlushPoC_DcacheRegion((vm_offset_t)ring, WCN3990_RX_ENTRIES * sizeof(*ring));
			while (wcn3990_dma.first[i] != wcn3990_dma.posted[i]) {
				unsigned slot = wcn3990_dma.first[i];
				unsigned length = ring[slot].length;

				if (length == 0) {
					break;
				}
				if (length < WCN3990_HTC_HEADER || length > WCN3990_RX_SIZE) {
					tell("WCN3990: CE%u invalid HTC RX completion length %u\n", i + 1, length);
					return NULL;
				}
				vm_offset_t buffer = wcn3990_dma.memory + WCN3990_RX_DATA +
				    (i * WCN3990_RX_ENTRIES + slot) * WCN3990_RX_SIZE;
				FlushPoC_DcacheRegion(buffer, length);
				const uint8_t *frame = (const void *)buffer;
				wcn3990_dma.first[i] = (slot + 1) % WCN3990_RX_ENTRIES;
				wcn3990_dma.wmi_credits = MIN(1, wcn3990_dma.wmi_credits +
				    wcn3990_htc_credits(frame, length, wcn3990_dma.wmi_endpoint));
				if (endpoint == 0) {
					const uint8_t *control = wcn3990_htc_control(frame, length, (uint16_t)id);
					if (control != NULL) {
						return control;
					}
					continue;
				}
				unsigned payload;
				const uint8_t *message = wcn3990_htc_payload(frame, length, endpoint, &payload);
				if (message != NULL && payload >= 4 && (wcn3990_le32(message) & 0xffffff) == id) {
					*size = payload - 4;
					return message + 4;
				}
			}
		}
		sleep_ms(10);
	}
	tell("WCN3990: timed out waiting for HTC endpoint %u message %#x\n", endpoint, id);
	return NULL;
}

/* Source rings for HTC control, WMI and HTT. */
static const struct {
	unsigned pipe, entries, ring, data, stride, max;
} wcn3990_tx[] = {
	{ 0, 16, WCN3990_TX_RING, WCN3990_TX_DATA, WCN3990_HTC_TX_STRIDE, WCN3990_RX_SIZE },
	{ 3, 32, WCN3990_TX_RING + 16 * sizeof(struct wcn3990_ce_desc),
	    WCN3990_TX_DATA + 16 * WCN3990_HTC_TX_STRIDE, WCN3990_TX_STRIDE, WCN3990_RX_SIZE },
	{ 4, WCN3990_HTT_TX_ENTRIES, WCN3990_HTT_TX_RING, WCN3990_HTT_TX_DATA, WCN3990_HTT_TX_STRIDE, 256 },
};

static bool
wcn3990_ce_init_tx(unsigned tx)
{
	unsigned pipe = wcn3990_tx[tx].pipe, entries = wcn3990_tx[tx].entries;
	vm_offset_t reg = wcn3990_dma.ce + pipe * WCN3990_CE_STRIDE;
	uint32_t read = rd(reg + CE_SRC_RD), write = rd(reg + CE_SRC_WR);
	uint32_t base = WCN3990_IOVA + wcn3990_tx[tx].ring;

	if (read >= entries || write != read || rd(reg + CE_SRC_SIZE) != 0) {
		tell("WCN3990: CE%u source already configured or unavailable (rd=%#x wr=%#x)\n", pipe, read, write);
		return false;
	}
	wcn3990_dma.tx_index[tx] = read;
	wr(reg + CE_HOST_IE, 0);
	wr(reg + CE_MISC_IE, 0);
	wr(reg + CE_MISC_IS, CE_ERROR_MASK);
	wr(reg + CE_SRC_BASE_LO, base);
	wr(reg + CE_SRC_BASE_HI, 0);
	wr(reg + CE_SRC_SIZE, entries);
	wr(reg + CE_CTRL, (rd(reg + CE_CTRL) & ~(CE_SRC_SWAP | CE_SRC_MAX_MASK)) | CE_WRITE_RRI | wcn3990_tx[tx].max);
	wr(reg + CE_SRC_WATERMARK, entries);
	settle();
	if (rd(reg + CE_SRC_BASE_LO) != base || rd(reg + CE_SRC_SIZE) != entries) {
		tell("WCN3990: CE%u source ring readback failed\n", pipe);
		return false;
	}
	tell("WCN3990: CE%u source ring IOVA %#x entries=%u\n", pipe, base, entries);
	return true;
}

static bool
wcn3990_ce_receive(void)
{
	if (!wcn3990_ce_post_receive() || !wcn3990_ce_init_tx(0) || !wcn3990_ce_init_tx(1)) {
		return false;
	}
	const uint8_t *ready = wcn3990_ce_wait(0, WCN3990_HTC_READY, NULL);
	if (ready == NULL) {
		return false;
	}
	wcn3990_dma.credit_size = wcn3990_le16(ready + 4);
	wcn3990_dma.max_endpoints = ready[6];
	tell("WCN3990: HTC READY credits=%u credit size=%u endpoints=%u\n",
	    wcn3990_le16(ready + 2), wcn3990_dma.credit_size, wcn3990_dma.max_endpoints);
	return wcn3990_dma.credit_size != 0 && wcn3990_dma.max_endpoints > 1;
}

static bool
wcn3990_ce_send(unsigned tx, const uint8_t *message, unsigned length)
{
	unsigned pipe = wcn3990_tx[tx].pipe, entries = wcn3990_tx[tx].entries;
	vm_offset_t reg = wcn3990_dma.ce + pipe * WCN3990_CE_STRIDE;
	unsigned slot = wcn3990_dma.tx_index[tx], next = (slot + 1) % entries;
	uint32_t read = rd(reg + CE_SRC_RD);

	if (length > wcn3990_tx[tx].stride || read >= entries || read == next || (rd(reg + CE_MISC_IS) & CE_ERROR_MASK)) {
		tell("WCN3990: CE%u cannot queue %u TX bytes (rd=%#x slot=%u)\n", pipe, length, read, slot);
		return false;
	}
	unsigned data_offset = wcn3990_tx[tx].data + slot * wcn3990_tx[tx].stride;
	uint8_t *frame = (void *)(wcn3990_dma.memory + data_offset);
	struct wcn3990_ce_desc *ring = (void *)(wcn3990_dma.memory + wcn3990_tx[tx].ring);

	memcpy(frame, message, length);
	ring[slot] = (struct wcn3990_ce_desc){
		.address = WCN3990_IOVA + data_offset, .length = (uint16_t)length, .flags = (uint16_t)message[0] << 4,
	};
	FlushPoC_DcacheRegion((vm_offset_t)frame, length);
	FlushPoC_DcacheRegion((vm_offset_t)&ring[slot], sizeof(*ring));
	settle();
	wcn3990_dma.tx_index[tx] = next;
	wr(wcn3990_dma.shadow + WCN3990_SHADOW_SRC + pipe * sizeof(uint32_t), next);
	return true;
}

static bool
wcn3990_ce_connect_service(uint16_t service, uint8_t *endpoint)
{
	uint8_t frame[WCN3990_HTC_CTL_FRAME];

	wcn3990_htc_connect_frame(frame, service, 1);
	if (!wcn3990_ce_send(0, frame, sizeof(frame))) {
		return false;
	}
	tell("WCN3990: CE0 sent HTC CONNECT_SERVICE %#x\n", service);
	const uint8_t *reply = wcn3990_ce_wait(0, WCN3990_HTC_RESPONSE, NULL);
	if (reply == NULL) {
		return false;
	}
	unsigned max_message = wcn3990_le16(reply + 6);
	tell("WCN3990: HTC CONNECT_SERVICE %#x status=%u endpoint=%u max message=%u\n",
	    wcn3990_le16(reply + 2), reply[4], reply[5], max_message);
	if (wcn3990_le16(reply + 2) != service || reply[4] != 0 || reply[5] == 0 ||
	    reply[5] >= wcn3990_dma.max_endpoints || max_message == 0) {
		return false;
	}
	*endpoint = reply[5];
	if (service == WCN3990_HTC_WMI) {
		wcn3990_dma.wmi_max_message = (uint16_t)max_message;
		wcn3990_dma.wmi_credits = 1;
	}
	return true;
}

static bool
wcn3990_ce_htc(void)
{
	uint8_t htt = 0;
	uint8_t setup[WCN3990_HTC_SETUP_FRAME];

	if (!wcn3990_ce_connect_service(WCN3990_HTC_HTT, &htt) ||
	    !wcn3990_ce_connect_service(WCN3990_HTC_WMI, &wcn3990_dma.wmi_endpoint) ||
	    htt == wcn3990_dma.wmi_endpoint) {
		return false;
	}
	uint32_t txlog = 0;
	wcn3990_dma.txlog_requested = PE_parse_boot_argn("wifi_txlog", &txlog, sizeof(txlog)) && txlog == 1;
	if (wcn3990_dma.txlog_requested) {
		uint8_t log_endpoint = 0;
		if (wcn3990_ce_connect_service(0x600, &log_endpoint) && log_endpoint != htt &&
		    log_endpoint != wcn3990_dma.wmi_endpoint) {
			wcn3990_dma.txlog_endpoint = log_endpoint;
		} else {
			wcn3990_dma.txlog_requested = false;
		}
	}
	wcn3990_htc_setup_frame(setup);
	setup[5] = wcn3990_dma.txlog_endpoint != 0 ? 3 : 2;
	if (!wcn3990_ce_send(0, setup, sizeof(setup))) {
		return false;
	}
	wcn3990_dma.htt_endpoint = htt;
	tell("WCN3990: HTC SETUP_COMPLETE_EX sent, WMI endpoint %u HTT endpoint %u\n", wcn3990_dma.wmi_endpoint, htt);
	return true;
}

static bool
wcn3990_ce_wmi(void)
{
	uint8_t endpoint = wcn3990_dma.wmi_endpoint;
	uint8_t init[WCN3990_WMI_INIT_MAX], mac[6];
	struct wcn3990_wmi_service service;
	unsigned size, used;
	uint32_t revision, status;
	const uint8_t *event = wcn3990_ce_wait(endpoint, WCN3990_WMI_SERVICE_READY, &size);

	if (event == NULL) {
		return false;
	}
	if (!wcn3990_wmi_service_parse(event, size, &service)) {
		tell("WCN3990: malformed or incompatible WMI SERVICE_READY (%u bytes)\n", size);
		return false;
	}
	tell("WCN3990: WMI SERVICE_READY build=%#x ABI revision=%u host memory requests=%u\n",
	    service.build, service.abi_revision, service.count);
	tell("WCN3990: WMI capabilities mgmt_tx_wmi=%u sync_delete=%u full_reorder=%u\n",
	    (unsigned)service.mgmt_tx_wmi, (unsigned)service.sync_delete, (unsigned)service.full_reorder);
	if (service.reg_capabilities) {
		tell("WCN3990: WMI regulatory EEPROM=%#x ext=%#x RF chains=%u modes=%#x 2G=%u..%u 5G=%u..%u\n",
		    service.eeprom_rd, service.eeprom_rd_ext, service.rf_chains, service.wireless_modes,
		    service.low_2g, service.high_2g, service.low_5g, service.high_5g);
	}

	wcn3990_dma.mgmt_by_ref = service.mgmt_tx_wmi && service.build == WCN3990_NABU_WMI_BUILD;
	wcn3990_dma.peer_assoc_conf = service.peer_assoc_conf;
	wcn3990_dma.sync_delete = service.sync_delete;
	wcn3990_dma.eeprom_rd = service.eeprom_rd;
	wcn3990_dma.rf_chains = service.rf_chains;
	wcn3990_dma.low_5g = (uint16_t)service.low_5g;
	wcn3990_dma.high_5g = (uint16_t)service.high_5g;
	wcn3990_dma.has_5g = service.reg_capabilities && service.low_5g >= 4800 &&
	    service.high_5g >= service.low_5g && service.high_5g <= 6500;
	wcn3990_dma.txlog_requested &= wcn3990_dma.mgmt_by_ref;
	unsigned arena_limit = wcn3990_dma.txlog_requested ? WCN3990_TXLOG_RING : WCN3990_DATA_DMA;
	unsigned length = wcn3990_wmi_init_frame(init, endpoint, &service, WCN3990_IOVA + WCN3990_WMI_MEMORY,
	    arena_limit - WCN3990_WMI_MEMORY, &used);
	if (length == 0 || length > wcn3990_dma.credit_size ||
	    length - WCN3990_HTC_HEADER > wcn3990_dma.wmi_max_message) {
		tell("WCN3990: WMI INIT does not fit its DMA arena or HTC limits (frame=%u credit=%u max=%u)\n",
		    length, wcn3990_dma.credit_size, wcn3990_dma.wmi_max_message);
		return false;
	}
	init[5] = wcn3990_dma.wmi_seq++;
	if (!wcn3990_ce_send(1, init, length)) {
		return false;
	}
	wcn3990_dma.wmi_credits = 0;
	tell("WCN3990: WMI INIT sent via CE3 (%u bytes, %u bytes of host memory)\n", length, used);
	event = wcn3990_ce_wait(endpoint, WCN3990_WMI_READY, &size);
	if (event == NULL) {
		return false;
	}
	if (!wcn3990_wmi_ready_parse(event, size, mac, &revision, &status)) {
		tell("WCN3990: malformed WMI READY (%u bytes)\n", size);
		return false;
	}
	tell("WCN3990: WMI READY status=%#x MAC=%02x:%02x:%02x:%02x:%02x:%02x firmware build=%#x ABI revision=%u\n",
	    status, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], service.build, revision);
	memcpy(wcn3990_dma.ready_mac, mac, sizeof(mac));
	return status == 0;
}
