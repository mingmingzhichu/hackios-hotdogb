/* Included by mpss.c after the SNOC transport. Hardware operations hold dsp_lock. */
#include "wcn3990_htt.h"
#include "wcn3990_scan_wire.h"
#include "wcn3990_join_wire.h"
#include "display_power.h"
#include "wcn3990_mlme_wire.h"
#include "wcn3990_peer_wire.h"
#include "wcn3990_wpa_wire.h"
#include "wcn3990_ap_wire.h"

static void wcn3990_ap_htt_event(const uint8_t *p, unsigned size);
static bool wcn3990_ap_wmi_event(uint32_t id, const uint8_t *p, unsigned size);
static void wcn3990_ap_data_rx(const uint8_t *buffer, unsigned length);
static void wcn3990_ap_tick_locked(void);
static int wcn3990_ap_stop_locked(void);
static void wcn3990_ap_reset_transport(void);
static bool wcn3990_ap_is_active(void);
static uint32_t wcn3990_ap_rx_count(void);

#define WCN3990_BSS_MAX 128u

static LCK_SPIN_DECLARE(wcn3990_link_lock, &mpss_lock_group);
static struct hakios_sta_bss wcn3990_link_bss;
static int wcn3990_ps_mode = -1;
static uint64_t wcn3990_ps_retry_at;
static int wcn3990_link_security;
static int wcn3990_link_error;
static struct wcn3990_rsn wcn3990_link_rsn;

static struct {
	struct hakios_sta_bss bss[WCN3990_BSS_MAX];
	struct hakios_sta_bss cache[WCN3990_BSS_MAX];
	const struct hakios_sta_scan *request;
	const struct hakios_sta_bss *probe_target;
	unsigned probe_replies;
	enum hakios_sta_phase phase;
	unsigned count, cache_count, wmi_rx, mgmt_rx, channels_2g, channels_5g;
	unsigned id, event, reason;
	uint32_t vdev_wait, vdev_status;
	unsigned htt_major, htt_minor, received_frames;
	uint64_t last_scan_us;
	bool htt_version, finished, published, scan_blocked;
} wcn3990_sta;

/* Only accessed under dsp_lock; only one frame can be owned by firmware. */
#define WCN3990_PEER_WORDS 64u
enum {
	WCN3990_WMI_DEBUG_MESG_FLUSH = 0x16008,
	WCN3990_WMI_GET_TPC_CONFIG = 0x400c,
	WCN3990_WMI_TPC_CONFIG = 0x4001,
	WMI_TAG_GET_TPC_CONFIG = 171,
	WMI_TAG_TPC_CONFIG = 37,
	WCN3990_WMI_DEBUG_MESG = 0x1d003,
	WCN3990_WMI_DEBUG_LOG_CONFIG = 0x1d003,
	WCN3990_WMI_COEX_CONFIG = 0x29003,
	WMI_TAG_COEX_CONFIG = 0x20a,
	WCN3990_DEBUG_MGMT_TXRX = 13,
	WCN3990_DEBUG_WAL = 19,
	WCN3990_DEBUG_VERBOSE = 0,
	WCN3990_DEBUG_ERROR = 5,
	WCN3990_MLME_IDLE = 0,
	WCN3990_MLME_AUTH,
	WCN3990_MLME_ASSOC,
	WCN3990_MGMT_TX_NO_ACK = 3,
	WCN3990_MLME_RETRY_MS = 10,
	WCN3990_MLME_SILENT_TRIES = 3,
	WCN3990_MLME_NO_ACK_TRIES = 6,
	WCN3990_JOIN_TX_DRAIN_MS = 500,
};

static struct {
	const struct hakios_sta_bss *bss;
	uint32_t peer_map[WCN3990_PEER_WORDS];
	unsigned peers, debug_events, debug_records, exchange;
	bool tracing, mapped, deleting, delete_response, pending, reply, assoc_wait, assoc_confirmed;
	bool watch_beacon, saw_beacon, wait_stats, got_stats;
	struct wcn3990_tx_counters stats;
	uint16_t reply_status, aid, assoc_capability, tpc_frequency;
	uint32_t descriptor, tx_status, assoc_status;
	bool wpa_ready, eapol_wait, peer_qos, enterprise, pmk_wait;
	unsigned eapol_rx_said, eapol_tx_said;
	uint8_t rsn_ie[22];
	unsigned rsn_ie_length, eapol_rx_len;
	uint8_t eapol_rx[512];
} wcn3990_auth;

_Static_assert(WCN3990_CHANNEL_LIST_SIZE + WCN3990_HTC_HEADER + 4 <= WCN3990_TX_STRIDE &&
    WCN3990_HTT_RING_CMD_SIZE + WCN3990_HTC_HEADER <= WCN3990_HTT_TX_STRIDE &&
    WCN3990_HTT_BANK_CMD_SIZE + WCN3990_HTC_HEADER <= WCN3990_HTT_TX_STRIDE,
    "WLAN commands fit CE slots");
_Static_assert(WCN3990_HTT_FRAG_BANK + WCN3990_WMI_MSDUS * WCN3990_HTT_FRAG_DESC_SIZE <= WCN3990_MGMT_DMA,
    "HTT bank must not overlap WMI management frame");

_Static_assert(WCN3990_MGMT_DMA + WCN3990_ASSOC_MAX_LENGTH <= WCN3990_ARENA_SIZE &&
    WCN3990_DATA_TX_SLOTS == WCN3990_HTT_TX_SLOTS &&
    WCN3990_DATA_TX_SLOTS <= WCN3990_WMI_MSDUS &&
    WCN3990_HTT_ETHER_MAX <= WCN3990_DATA_TX_STRIDE &&
    WCN3990_HTT_DATA_CMD_SIZE + WCN3990_HTC_HEADER <= WCN3990_HTT_TX_STRIDE &&
    HAKIOS_NET_FRAME_MAX == WCN3990_HTT_ETHER_MAX, "WLAN Ethernet TX buffers");

static bool
wcn3990_transport_live(void)
{
	return dsp_started && link_runs && !os_atomic_load(&wcn3990_gone, acquire) &&
	    !os_atomic_load(&wcn3990_wlan_pd_lost, acquire);
}

static bool
wcn3990_auth_enabled(void)
{
	uint32_t auth = 0;
	if (PE_parse_boot_argn("wifi_auth_probe", &auth, sizeof(auth))) {
		return auth == 1;
	}
	return true;
}

static struct hakios_net_link wcn3990_net = {
	.name = "WCN3990",
	.unit = 0,
	.wireless = true,
	.poll_fast_us = 50,
};

static struct {
	char cc[3];
	uint32_t domain, sta_domain;
	uint64_t sta_channels;
	uint16_t scan_frequencies[WCN3990_SCAN_CHANNELS];
	unsigned scan_count;
	bool dfs, indoor;
	uint16_t frequency;
	bool waiting, ready, allowed;
} wcn3990_reg;

static struct {
	uint64_t deadline;
	uint16_t frequency;
	bool quiet, down, switching;
} wcn3990_switch;

_Static_assert(WCN3990_SCAN_CHANNELS <= 64, "WCN3990 country channel mask");

static bool wcn3990_request_country(const char cc[3], uint16_t frequency);

static bool
wcn3990_station_channel_allowed(uint16_t frequency)
{
	for (unsigned i = 0; i < WCN3990_SCAN_CHANNELS; i++) {
		if (wcn3990_scan_frequencies[i] == frequency) {
			return (wcn3990_reg.sta_channels & (1ull << i)) != 0;
		}
	}
	return false;
}

static bool
wcn3990_scan_has_channel(uint16_t frequency)
{
	for (unsigned i = 0; i < wcn3990_reg.scan_count; i++) {
		if (wcn3990_reg.scan_frequencies[i] == frequency) {
			return true;
		}
	}
	return false;
}

static void
wcn3990_store_bss(struct hakios_sta_bss *list, unsigned *count, const struct hakios_sta_bss *bss)
{
	unsigned slot;
	for (slot = 0; slot < *count; slot++) {
		struct hakios_sta_bss *old = &list[slot];
		if (old->frequency == bss->frequency && memcmp(old->bssid, bss->bssid, 6) == 0) {
			if ((old->ssid_length == 0 && bss->ssid_length != 0) ||
			    ((old->ssid_length == 0 || bss->ssid_length != 0) && bss->rssi > old->rssi)) {
				*old = *bss;
			}
			return;
		}
	}
	if (slot < WCN3990_BSS_MAX) {
		list[slot] = *bss;
		(*count)++;
	}
}

static bool
wcn3990_scan_match(const struct hakios_sta_scan *request, const struct hakios_sta_bss *bss)
{
	if (request->ssid_length != 0 &&
	    (request->ssid_length != bss->ssid_length || memcmp(request->ssid, bss->ssid, bss->ssid_length) != 0)) {
		return false;
	}
	if (request->frequency_count != 0) {
		bool requested_channel = false;
		for (unsigned i = 0; i < request->frequency_count; i++) {
			requested_channel |= request->frequencies[i] == bss->frequency;
		}
		if (!requested_channel) {
			return false;
		}
	}
	return true;
}

static void
wcn3990_scan_from_cache(const struct hakios_sta_scan *request, unsigned age_ms)
{
	wcn3990_sta.count = 0;
	for (unsigned i = 0; i < wcn3990_sta.cache_count; i++) {
		struct hakios_sta_bss bss = wcn3990_sta.cache[i];
		if (!wcn3990_scan_match(request, &bss)) {
			continue;
		}
		bss.age_ms = age_ms;
		wcn3990_store_bss(wcn3990_sta.bss, &wcn3990_sta.count, &bss);
	}
}

static void
wcn3990_scan_receive(const uint8_t *data, unsigned length)
{
	const struct hakios_sta_bss *target = wcn3990_sta.probe_target;
	if (target != NULL) {
		if (wcn3990_probe_reply(data, length, wcn3990_net.address, target->bssid)) {
			++wcn3990_sta.probe_replies;
		}
		return;
	}
	struct hakios_sta_bss bss;
	const struct hakios_sta_scan *request = wcn3990_sta.request;
	if (!wcn3990_scan_bss(data, length, &bss) ||
	    (wcn3990_dfs_channel(bss.frequency) && !wcn3990_scan_has_channel(bss.frequency))) {
		return;
	}
	wcn3990_store_bss(wcn3990_sta.cache, &wcn3990_sta.cache_count, &bss);
	if (!wcn3990_scan_match(request, &bss)) {
		return;
	}
	wcn3990_store_bss(wcn3990_sta.bss, &wcn3990_sta.count, &bss);
}

static void
wcn3990_auth_htt_event(const uint8_t *p, unsigned size)
{
	if (wcn3990_auth.bss == NULL || size < 4) {
		return;
	}
	uint16_t peer = wcn3990_le16(p + 2);
	if (peer >= WCN3990_PEER_WORDS * 32) {
		return;
	}
	uint32_t *word = &wcn3990_auth.peer_map[peer / 32];
	uint32_t bit = 1u << (peer % 32);
	if (wcn3990_peer_map(p, size, wcn3990_auth.bss->bssid, &peer) && !(*word & bit)) {
		*word |= bit;
		wcn3990_auth.peers++;
		wcn3990_auth.mapped = true;
	} else if (wcn3990_peer_unmap(p, size, peer) && (*word & bit)) {
		*word &= ~bit;
		wcn3990_auth.peers--;
	}
}

static void
wcn3990_auth_wmi_event(uint32_t id, const uint8_t *p, unsigned size);

/* Read both fault registers because an unmatched stream can fault globally
 * without setting this driver's context fault status. */
static void
wcn3990_mgmt_dma_status(const char *phase)
{
	uint32_t context = rd(wcn3990_dma.cb + SMMU_CB_FSR) & SMMU_FSR_ALL;
	uint32_t global = rd(apps_smmu.base + SMMU_SGFSR);
	uint32_t stream = global ? rd(apps_smmu.base + SMMU_SGFSYNR1) & 0x7fff : 0;
	tell("WCN3990: MGMT DMA %s context=%#x global=%#x stream=%#x\n", phase, context, global, stream);
}

static void
wcn3990_schedule_switch(const struct wcn3990_csa *csa)
{
	const struct hakios_sta_bss *bss = &wcn3990_link_bss;
	if (csa->frequency == bss->frequency) {
		return;
	}
	uint64_t deadline = now_us() + (uint64_t)csa->count * MAX(1u, bss->beacon_interval) * 1024;
	if (wcn3990_switch.frequency != csa->frequency || deadline < wcn3990_switch.deadline) {
		wcn3990_switch.deadline = deadline;
	}
	wcn3990_switch.frequency = csa->frequency;
	wcn3990_switch.quiet |= csa->quiet;
}

static void
wcn3990_station_mgmt_rx(uint32_t id, const uint8_t *p, unsigned size)
{
	if ((id != WCN3990_WMI_MGMT_RX && id != WCN3990_WMI_CSA) ||
	    os_atomic_load(&wcn3990_sta.phase, acquire) != HAKIOS_STA_JOINED) {
		return;
	}
	struct hakios_sta_bss *bss = &wcn3990_link_bss;
	bool watch_csa = !wcn3990_switch.switching && bss->frequency >= 3000 &&
	    (wcn3990_reg.dfs || wcn3990_dfs_channel(bss->frequency));
	struct wcn3990_csa csa;
	if (id == WCN3990_WMI_CSA) {
		if (watch_csa && wcn3990_csa_event(p, size, wcn3990_net.address, bss->bssid, &csa)) {
			wcn3990_schedule_switch(&csa);
		}
		return;
	}
	unsigned length;
	uint32_t snr;
	const uint8_t *frame = wcn3990_mlme_rx_snr(p, size, bss->frequency, &length, &snr);
	if (frame == NULL) {
		return;
	}
	int16_t rssi;
	if (wcn3990_beacon_rssi(frame, length, bss->bssid, snr, &rssi) && rssi != bss->rssi) {
		lck_spin_lock(&wcn3990_link_lock);
		bss->rssi = rssi;
		lck_spin_unlock(&wcn3990_link_lock);
	}
	if (watch_csa && wcn3990_csa_frame(frame, length, wcn3990_net.address, bss->bssid, &csa)) {
		wcn3990_schedule_switch(&csa);
	}
}

_Static_assert(WCN3990_HTT_FILL == WCN3990_HTT_RX_SLOT_COUNT && WCN3990_RX_SIZE == WCN3990_HTT_RX_STRIDE,
    "HTT RX address validation must cover the posted DMA buffers");

static void
wcn3990_station_data_rx(const uint8_t *event, unsigned size)
{
	if (!wcn3990_dma.htt_rx_ready || wcn3990_dma.htt_rx_fault) {
		return;
	}
	if (size >= WCN3990_HTT_RX_HEADER && wcn3990_le16(event + 6) == 0) {
		return;
	}
	uint8_t slots[WCN3990_HTT_RX_SLOT_COUNT];
	uint32_t base = WCN3990_IOVA + WCN3990_HTT_BUFFERS;
	unsigned count = wcn3990_htt_rx_slots(event, size, base, slots);
	if (count == 0) {
		wcn3990_dma.htt_rx_fault = true;
		tell("WCN3990: invalid HTT RX address list; retaining the ring until shutdown\n");
		return;
	}

	bool offload = (event[1] & 0x20u) != 0;
	vm_offset_t buffers = wcn3990_dma.memory + WCN3990_HTT_BUFFERS;
	for (unsigned i = 0; i < count; ++i) {
		vm_offset_t address = buffers + slots[i] * WCN3990_RX_SIZE;
		unsigned length = wcn3990_le16(event + WCN3990_HTT_RX_HEADER + i * WCN3990_HTT_RX_ENTRY + 8);
		unsigned flush_len = WCN3990_HTT_RX_PAYLOAD + length;
		if (flush_len > WCN3990_RX_SIZE) {
			flush_len = WCN3990_RX_SIZE;
		}
		FlushPoC_DcacheRegion(address, flush_len);
		if (!offload && !(wcn3990_le32((const uint8_t *)address + WCN3990_HTT_RX_ATTENTION) & WCN3990_HTT_RX_DONE)) {
			wcn3990_dma.htt_rx_fault = true;
			tell("WCN3990: unfinished HTT RX DMA; retaining the ring until shutdown\n");
			return;
		}
	}

	unsigned peer = wcn3990_le16(event + 2);
	enum hakios_sta_phase phase = os_atomic_load(&wcn3990_sta.phase, acquire);
	bool open = wcn3990_auth.bss != NULL && (wcn3990_auth.bss->capability & 0x10u) == 0;
	bool wpa_data = wcn3990_auth.bss != NULL && wcn3990_auth.wpa_ready;
	bool wpa_eapol = wcn3990_auth.bss != NULL && wcn3990_auth.eapol_wait &&
	    (phase == HAKIOS_STA_JOINING || phase == HAKIOS_STA_JOINED);
	bool enterprise = wcn3990_auth.enterprise && phase == HAKIOS_STA_JOINED;
	bool deliver = !(event[1] & 0x60u) && event[4] == WCN3990_SCAN_VDEV &&
	    (open || wpa_data || wpa_eapol) && (phase == HAKIOS_STA_JOINED || wpa_eapol) &&
	    peer < WCN3990_PEER_WORDS * 32 && (wcn3990_auth.peer_map[peer / 32] & (1u << (peer % 32)));
#ifdef WCN3990_AP_WIRE_H
	bool ap_deliver = !(event[1] & 0x60u) && event[4] == WCN3990_AP_VDEV;
#endif
	uint64_t *ring = (void *)(wcn3990_dma.memory + WCN3990_HTT_RING);
	unsigned start = wcn3990_dma.htt_rx_index;
	unsigned next = start;
	for (unsigned i = 0; i < count; ++i) {
		vm_offset_t address = buffers + slots[i] * WCN3990_RX_SIZE;
		uint8_t *buffer = (void *)address;
#ifdef WCN3990_AP_WIRE_H
		if (ap_deliver) {
			unsigned length = wcn3990_le16(event + WCN3990_HTT_RX_HEADER + i * WCN3990_HTT_RX_ENTRY + 8);
			wcn3990_ap_data_rx(buffer, length);
		} else
#endif
		if (deliver) {
			uint8_t ethernet[WCN3990_HTT_ETHER_MAX];
			const uint8_t *frame_ptr = NULL;
			unsigned length = wcn3990_le16(event + WCN3990_HTT_RX_HEADER + i * WCN3990_HTT_RX_ENTRY + 8);
			unsigned frame_size = wcn3990_htt_rx_ethernet_ref(buffer, length, wcn3990_net.address,
			    wcn3990_auth.bss->bssid, ethernet, &frame_ptr);
			enum wcn3990_eapol_way way = frame_size != 0 ?
			    wcn3990_eapol_rx_way(frame_ptr, frame_size, enterprise) : WCN3990_EAPOL_DROP;
			if (enterprise && frame_size >= 18u && way != WCN3990_EAPOL_DATA && wcn3990_auth.eapol_rx_said < 64) {
				wcn3990_auth.eapol_rx_said++;
				tell("WCN3990: 802.1X EAPOL in: %u bytes, type %u, %s\n", frame_size, frame_ptr[15],
				    way == WCN3990_EAPOL_STACK ? "to eapolclient" : way == WCN3990_EAPOL_KEY ? "EAPOL-Key" : "dropped");
			}
			if (way == WCN3990_EAPOL_KEY) {
				if (wpa_eapol && (wcn3990_auth.eapol_rx_len == 0 || wcn3990_auth.pmk_wait) &&
				    frame_size <= sizeof(wcn3990_auth.eapol_rx)) {
					memcpy(wcn3990_auth.eapol_rx, frame_ptr, frame_size);
					wcn3990_auth.eapol_rx_len = frame_size;
				}
			} else if (way == WCN3990_EAPOL_STACK) {
				hakios_net_input(frame_ptr, frame_size);
				wcn3990_sta.received_frames++;
			} else if (way == WCN3990_EAPOL_DATA) {
				if ((open || wpa_data) && phase == HAKIOS_STA_JOINED) {
					hakios_net_input(frame_ptr, frame_size);
					wcn3990_sta.received_frames++;
				}
			}
		}
		wcn3990_wmi_put32(buffer + WCN3990_HTT_RX_ATTENTION, 0);
		FlushPoC_DcacheRegion(address + WCN3990_HTT_RX_ATTENTION, sizeof(uint32_t));
		ring[next] = base + slots[i] * WCN3990_RX_SIZE;
		next = (next + 1) % WCN3990_HTT_ENTRIES;
	}
	if (start + count <= WCN3990_HTT_ENTRIES) {
		FlushPoC_DcacheRegion((vm_offset_t)&ring[start], count * sizeof(ring[0]));
	} else {
		unsigned tail = WCN3990_HTT_ENTRIES - start;
		FlushPoC_DcacheRegion((vm_offset_t)&ring[start], tail * sizeof(ring[0]));
		FlushPoC_DcacheRegion((vm_offset_t)&ring[0], (count - tail) * sizeof(ring[0]));
	}
	settle();
	wcn3990_dma.htt_rx_index = next;
	uint32_t *index = (void *)(wcn3990_dma.memory + WCN3990_HTT_INDEX);
	*index = next;
	FlushPoC_DcacheRegion((vm_offset_t)index, sizeof(*index));
	if (wcn3990_dma.htt_rx_events++ == 0) {
		tell("WCN3990: HTT RX ring first indication recycled %u buffers\n", count);
	}
}

static void
wcn3990_station_rx(const uint8_t *frame, unsigned length)
{
	unsigned size;
	uint8_t endpoint = frame[0];
	wcn3990_dma.wmi_credits = MIN(1, wcn3990_dma.wmi_credits +
	    wcn3990_htc_credits(frame, length, wcn3990_dma.wmi_endpoint));
	const uint8_t *p = wcn3990_htc_payload(frame, length, endpoint, &size);
	if (p == NULL || size < 4) {
		return;
	}
	if (endpoint == wcn3990_dma.htt_endpoint) {
		if (p[0] == 0 && !wcn3990_sta.htt_version) {
			wcn3990_sta.htt_minor = p[1];
			wcn3990_sta.htt_major = p[2];
			wcn3990_sta.htt_version = true;
		} else if (p[0] == 7) {
			if (wcn3990_dma.data_tx_busy != 0) {
				unsigned status = 0;
				wcn3990_dma.data_tx_completed += wcn3990_htt_tx_complete_mask(p, size,
				    &wcn3990_dma.data_tx_busy, &status);
			}
		} else if (p[0] == WCN3990_HTT_RX_IN_ORDER) {
			wcn3990_station_data_rx(p, size);
		} else {
			wcn3990_auth_htt_event(p, size);
			wcn3990_ap_htt_event(p, size);
		}
		return;
	}
	if (endpoint != wcn3990_dma.wmi_endpoint) {
		return;
	}
	uint32_t id = wcn3990_le32(p) & 0xffffff;
	p += 4;
	size -= 4;
	if (id == WCN3990_WMI_COUNTRY_RULES && wcn3990_reg.waiting && size >= 28 &&
	    wcn3990_le32(p + 8) == 0 && memcmp(p + 12, wcn3990_reg.cc, 2) == 0) {
		if (wcn3990_reg.frequency == 0 && wcn3990_reg.dfs) {
			for (unsigned i = 0; i < WCN3990_SCAN_CHANNELS; i++) {
				uint16_t freq = wcn3990_scan_frequencies[i];
				if (freq >= 3000 && (!wcn3990_dma.has_5g ||
				    freq < wcn3990_dma.low_5g || freq > wcn3990_dma.high_5g)) {
					continue;
				}
				if (wcn3990_country_allows_sta(p, size, wcn3990_reg.cc, freq, true, wcn3990_reg.indoor)) {
					wcn3990_reg.sta_channels |= 1ull << i;
				}
			}
			wcn3990_reg.allowed = wcn3990_reg.sta_channels != 0;
		} else {
			bool dfs = wcn3990_dfs_channel(wcn3990_reg.frequency);
			wcn3990_reg.allowed = wcn3990_country_allows_sta(p, size, wcn3990_reg.cc,
			    wcn3990_reg.frequency, dfs, dfs && wcn3990_reg.indoor);
			if (wcn3990_reg.allowed) {
				wcn3990_reg.sta_channels = 0;
				for (unsigned i = 0; i < WCN3990_SCAN_CHANNELS; i++) {
					uint16_t freq = wcn3990_scan_frequencies[i];
					if (freq >= 3000 && (!wcn3990_dma.has_5g ||
					    freq < wcn3990_dma.low_5g || freq > wcn3990_dma.high_5g)) {
						continue;
					}
					bool ch_dfs = wcn3990_dfs_channel(freq);
					if (wcn3990_country_allows_sta(p, size, wcn3990_reg.cc, freq,
					    dfs || ch_dfs, ch_dfs && wcn3990_reg.indoor)) {
						wcn3990_reg.sta_channels |= 1ull << i;
					}
				}
			}
		}
		if (wcn3990_reg.allowed) {
			wcn3990_reg.domain = wcn3990_le32(p + 24);
		}
		wcn3990_reg.ready = true;
	}
	struct wcn3990_vdev_radio radio;
	bool restart = wcn3990_sta.vdev_wait == WCN3990_WMI_VDEV_RESTART;
	uint32_t response = restart ? WCN3990_WMI_VDEV_START_RESPONSE : wcn3990_sta.vdev_wait;
	if (id == response && wcn3990_vdev_event_sta(id, p, size, restart, &wcn3990_sta.vdev_status, &radio)) {
		if (radio.present) {
			tell("WCN3990: VDEV_START pdev=%u chains=%#x smps=%u TX streams=%u RX streams=%u max dBm=%d\n",
			    radio.pdev, radio.chain_mask, radio.smps, radio.tx_streams, radio.rx_streams, radio.max_power_dbm);
		}
		wcn3990_sta.vdev_wait = 0;
		return;
	}
	if (wcn3990_auth.tracing && id == WCN3990_WMI_TX_PAUSE) {
		struct wcn3990_tlv event = { 0 };
		if (wcn3990_scan_tlvs(p, size, WMI_TAG_TX_PAUSE, &event, NULL) && event.size >= 20) {
			tell("WCN3990: auth probe TX pause type=%u action=%u vdev mask=%#x peer=%u TIDs=%#x\n",
			    wcn3990_le32(event.data), wcn3990_le32(event.data + 4),
			    wcn3990_le32(event.data + 8), wcn3990_le32(event.data + 12),
			    wcn3990_le32(event.data + 16));
		}
	}
	if (wcn3990_ap_wmi_event(id, p, size)) {
		return;
	}
	wcn3990_station_mgmt_rx(id, p, size);
	bool pending = wcn3990_auth.pending;
	wcn3990_auth_wmi_event(id, p, size);
	if (wcn3990_auth.tracing && id == WCN3990_WMI_MGMT_TX_COMPLETE && pending && !wcn3990_auth.pending) {
		wcn3990_mgmt_dma_status("complete");
	}
	if (wcn3990_sta.request == NULL || wcn3990_sta.finished) {
		return;
	}
	wcn3990_sta.wmi_rx++;
	if (id == WCN3990_WMI_MGMT_RX) {
		wcn3990_sta.mgmt_rx++;
		wcn3990_scan_receive(p, size);
	} else if (id == WCN3990_WMI_SCAN_EVENT) {
		struct wcn3990_tlv event = { 0 };
		if (!wcn3990_scan_tlvs(p, size, WMI_TAG_SCAN_EVENT, &event, NULL) || event.size < 24) {
			return;
		}
		unsigned type = wcn3990_le32(event.data), requestor = wcn3990_le32(event.data + 12);
		unsigned scan_id = wcn3990_le32(event.data + 16), vdev = wcn3990_le32(event.data + 20);
		if (requestor != WCN3990_SCAN_REQUESTOR || scan_id != wcn3990_sta.id || vdev != WCN3990_SCAN_VDEV) {
			if (type != WCN3990_SCAN_FOREIGN_CHANNEL) {
				tell("WCN3990: ignoring WMI SCAN event=%#x requestor=%#x id=%#x vdev=%u\n",
				    type, requestor, scan_id, vdev);
			}
			return;
		}
		if (type == WCN3990_SCAN_FOREIGN_CHANNEL) {
			unsigned frequency = wcn3990_le32(event.data + 8);
			wcn3990_sta.channels_2g += frequency >= 2412 && frequency <= 2484;
			wcn3990_sta.channels_5g += frequency >= 5000 && frequency < 5900;
			return;
		}
		wcn3990_sta.event = type;
		wcn3990_sta.reason = wcn3990_le32(event.data + 4);
		tell("WCN3990: WMI SCAN event=%#x reason=%u id=%#x\n", wcn3990_sta.event, wcn3990_sta.reason, wcn3990_sta.id);
		wcn3990_sta.finished = (wcn3990_sta.event & (WCN3990_SCAN_COMPLETED | WCN3990_SCAN_START_FAILED)) != 0;
	}
}

static bool
wcn3990_txlog_setup(void)
{
	vm_offset_t reg = wcn3990_dma.ce + WCN3990_TXLOG_PIPE * WCN3990_CE_STRIDE;
	uint32_t read = rd(reg + CE_DST_RD);
	if (read >= WCN3990_RX_ENTRIES || rd(reg + CE_DST_WR) != read || rd(reg + CE_DST_SIZE) != 0) {
		tell("WCN3990: CE11 packet-log RX unavailable\n");
		return false;
	}
	struct wcn3990_ce_desc *ring = (void *)(wcn3990_dma.memory + WCN3990_TXLOG_RING);
	for (unsigned i = 0; i < WCN3990_RX_ENTRIES; ++i) {
		ring[i].address = WCN3990_IOVA + WCN3990_TXLOG_DATA + i * WCN3990_RX_SIZE;
	}
	FlushPoC_DcacheRegion((vm_offset_t)ring, WCN3990_RX_ENTRIES * sizeof(*ring));
	settle();
	uint32_t base = WCN3990_IOVA + WCN3990_TXLOG_RING;
	wr(reg + CE_HOST_IE, 0);
	wr(reg + CE_MISC_IE, 0);
	wr(reg + CE_MISC_IS, CE_ERROR_MASK);
	wr(reg + CE_DST_BASE_LO, base);
	wr(reg + CE_DST_BASE_HI, 0);
	wr(reg + CE_DST_SIZE, WCN3990_RX_ENTRIES);
	wr(reg + CE_CTRL, rd(reg + CE_CTRL) & ~(CE_DST_SWAP | CE_WRITE_RRI));
	wr(reg + CE_DST_WATERMARK, WCN3990_RX_ENTRIES);
	settle();
	if (rd(reg + CE_DST_BASE_LO) != base || rd(reg + CE_DST_SIZE) != WCN3990_RX_ENTRIES) {
		return false;
	}
	wcn3990_dma.txlog_first = read;

	wcn3990_dma.txlog_posted = (read + WCN3990_RX_ENTRIES - 1) % WCN3990_RX_ENTRIES;
	wr(reg + CE_DST_WR, wcn3990_dma.txlog_posted);
	wcn3990_dma.txlog_ready = true;
	tell("WCN3990: CE11 packet-log RX configured\n");
	return true;
}

static void
wcn3990_txlog_poll(void)
{
	if (!wcn3990_dma.txlog_ready) {
		return;
	}
	vm_offset_t reg = wcn3990_dma.ce + WCN3990_TXLOG_PIPE * WCN3990_CE_STRIDE;
	uint32_t status = rd(reg + CE_MISC_IS) & CE_ERROR_MASK;
	if (status != 0) {
		wcn3990_dma.txlog_ready = false;
		tell("WCN3990: CE11 packet-log RX error %#x\n", status);
		return;
	}
	struct wcn3990_ce_desc *ring = (void *)(wcn3990_dma.memory + WCN3990_TXLOG_RING);
	FlushPoC_DcacheRegion((vm_offset_t)ring, WCN3990_RX_ENTRIES * sizeof(*ring));
	while (wcn3990_dma.txlog_first != wcn3990_dma.txlog_posted) {
		unsigned slot = wcn3990_dma.txlog_first, length = ring[slot].length;
		if (length == 0) {
			return;
		}
		if (length < WCN3990_HTC_HEADER || length > WCN3990_RX_SIZE) {
			wcn3990_dma.txlog_ready = false;
			tell("WCN3990: CE11 packet-log invalid RX length %u\n", length);
			return;
		}
		vm_offset_t buffer = wcn3990_dma.memory + WCN3990_TXLOG_DATA + slot * WCN3990_RX_SIZE;
		FlushPoC_DcacheRegion(buffer, length);
		const uint8_t *frame = (const void *)buffer;
		unsigned size, type, bytes;
		const uint8_t *payload = wcn3990_htc_payload(frame, length, wcn3990_dma.txlog_endpoint, &size);
		wcn3990_dma.txlog_frames++;
		if (payload != NULL && wcn3990_htt_txlog_record(payload, size, &type, &bytes) &&
		    ++wcn3990_dma.txlog_records <= 8) {
			tell("WCN3990: CE11 TX log record header type=%u body=%u bytes\n", type, bytes);
		}
		wcn3990_dma.txlog_first = (slot + 1) % WCN3990_RX_ENTRIES;
	}
}

static bool
wcn3990_station_poll(void)
{
	if (!wcn3990_transport_live() || !wcn3990_ce_dma_ok()) {
		return false;
	}
	wcn3990_txlog_poll();
	for (unsigned i = 0; i < 2; i++) {
		vm_offset_t reg = wcn3990_dma.ce + (i + 1) * WCN3990_CE_STRIDE;
		uint32_t status = rd(reg + CE_MISC_IS);
		struct wcn3990_ce_desc *ring = (void *)(wcn3990_dma.memory + i * WCN3990_RX_ENTRIES * sizeof(*ring));
		if (status & CE_ERROR_MASK) {
			tell("WCN3990: CE%u runtime RX error %#x\n", i + 1, status);
			return false;
		}
		FlushPoC_DcacheRegion((vm_offset_t)ring, WCN3990_RX_ENTRIES * sizeof(*ring));
		unsigned first = wcn3990_dma.first[i], posted = wcn3990_dma.posted[i];
		while (first != posted && ring[first].length != 0) {
			unsigned length = ring[first].length;
			if (length < WCN3990_HTC_HEADER || length > WCN3990_RX_SIZE) {
				tell("WCN3990: CE%u runtime RX invalid length %u\n", i + 1, length);
				return false;
			}
			vm_offset_t buffer = wcn3990_dma.memory + WCN3990_RX_DATA +
			    (i * WCN3990_RX_ENTRIES + first) * WCN3990_RX_SIZE;
			FlushPoC_DcacheRegion(buffer, length);
			wcn3990_station_rx((const void *)buffer, length);
			first = (first + 1) % WCN3990_RX_ENTRIES;
		}
		wcn3990_dma.first[i] = first;

		unsigned free = first > posted ? first - posted : WCN3990_RX_ENTRIES + first - posted;
		while (free > WCN3990_RX_BATCH) {
			for (unsigned j = 0; j < WCN3990_RX_BATCH; j++) {
				ring[posted + j].length = 0;
			}
			FlushPoC_DcacheRegion((vm_offset_t)&ring[posted], WCN3990_RX_BATCH * sizeof(*ring));
			posted = (posted + WCN3990_RX_BATCH) % WCN3990_RX_ENTRIES;
			free -= WCN3990_RX_BATCH;
		}
		if (posted != wcn3990_dma.posted[i]) {
			settle();
			wcn3990_dma.posted[i] = posted;
			wr(reg + CE_DST_WR, posted);
		}
	}
	return true;
}

static bool
wcn3990_htt_send(const uint8_t *command, unsigned size)
{
	uint8_t frame[WCN3990_HTT_TX_STRIDE] = { 0 };

	if (size > sizeof(frame) - WCN3990_HTC_HEADER) {
		return false;
	}
	wcn3990_wmi_put32(frame, wcn3990_dma.htt_endpoint | size << 16);
	frame[5] = wcn3990_dma.htt_seq++;
	memcpy(frame + WCN3990_HTC_HEADER, command, size);
	return wcn3990_ce_send(2, frame, WCN3990_HTC_HEADER + size);
}

static bool
wcn3990_htt_init(void)
{
	const uint8_t version[4] = { 0 };
	if (!wcn3990_ce_init_tx(2) || !wcn3990_htt_send(version, sizeof(version))) {
		return false;
	}
	tell("WCN3990: HTT VERSION_REQ sent via CE4\n");
	uint64_t deadline = now_us() + 2000000;
	while (!wcn3990_sta.htt_version && now_us() < deadline) {
		if (!wcn3990_station_poll()) {
			return false;
		}
		if (!wcn3990_sta.htt_version) {
			sleep_ms(2);
		}
	}
	if (!wcn3990_sta.htt_version) {
		tell("WCN3990: HTT VERSION_CONF timed out\n");
		return false;
	}
	tell("WCN3990: HTT VERSION_CONF %u.%u\n", wcn3990_sta.htt_major, wcn3990_sta.htt_minor);
	if (wcn3990_sta.htt_major != 2 && wcn3990_sta.htt_major != 3) {
		return false;
	}

	if (wcn3990_auth_enabled() && wcn3990_dma.mgmt_by_ref) {
		uint8_t bank[WCN3990_HTT_BANK_CMD_SIZE];

		wcn3990_htt_bank_command(bank, WCN3990_IOVA + WCN3990_HTT_FRAG_BANK);
		if (!wcn3990_htt_send(bank, sizeof(bank))) {
			return false;
		}
		tell("WCN3990: HTT continuous TX fragment bank sent (%u descriptors)\n", WCN3990_WMI_MSDUS);
	}

	uint64_t *ring = (void *)(wcn3990_dma.memory + WCN3990_HTT_RING);
	uint32_t *index = (void *)(wcn3990_dma.memory + WCN3990_HTT_INDEX);
	for (unsigned i = 0; i < WCN3990_HTT_FILL; i++) {
		ring[i] = WCN3990_IOVA + WCN3990_HTT_BUFFERS + i * WCN3990_RX_SIZE;
	}
	*index = WCN3990_HTT_FILL;
	FlushPoC_DcacheRegion((vm_offset_t)ring, WCN3990_HTT_ENTRIES * sizeof(*ring));
	FlushPoC_DcacheRegion((vm_offset_t)index, sizeof(*index));

	uint8_t command[WCN3990_HTT_RING_CMD_SIZE];
	wcn3990_htt_ring_command(command, WCN3990_IOVA + WCN3990_HTT_INDEX,
	    WCN3990_IOVA + WCN3990_HTT_RING, WCN3990_HTT_ENTRIES, WCN3990_HTT_FILL, WCN3990_RX_SIZE);
	if (!wcn3990_htt_send(command, sizeof(command))) {
		return false;
	}
	wcn3990_dma.htt_rx_index = WCN3990_HTT_FILL;
	wcn3990_dma.htt_rx_ready = true;
	tell("WCN3990: HTT RX_RING_CFG sent, entries=%u posted=%u\n", WCN3990_HTT_ENTRIES, WCN3990_HTT_FILL);
	return true;
}

static bool
wcn3990_wmi_command(uint32_t id, const uint8_t *body, unsigned size)
{
	uint8_t frame[WCN3990_TX_STRIDE] = { 0 };
	unsigned length = WCN3990_HTC_HEADER + 4 + size;
	if (length > sizeof(frame) || length > wcn3990_dma.credit_size ||
	    length - WCN3990_HTC_HEADER > wcn3990_dma.wmi_max_message) {
		return false;
	}
	uint64_t deadline = now_us() + 2000000;
	while (wcn3990_dma.wmi_credits == 0) {
		if (!wcn3990_station_poll()) {
			return false;
		}
		if (wcn3990_dma.wmi_credits != 0) {
			break;
		}
		if (now_us() >= deadline) {
			tell("WCN3990: no HTC WMI credit for command %#x\n", id);
			return false;
		}
		sleep_ms(2);
	}
	if (!wcn3990_transport_live()) {
		return false;
	}
	wcn3990_wmi_put32(frame, wcn3990_dma.wmi_endpoint | 1u << 8 | (length - WCN3990_HTC_HEADER) << 16);
	frame[5] = wcn3990_dma.wmi_seq++;
	wcn3990_wmi_put32(frame + WCN3990_HTC_HEADER, id);
	memcpy(frame + WCN3990_HTC_HEADER + 4, body, size);
	if (id == WCN3990_WMI_MGMT_TX && wcn3990_auth.tracing) {
		wcn3990_mgmt_dma_status("submit");
	}
	if (!wcn3990_ce_send(1, frame, length)) {
		return false;
	}
	wcn3990_dma.wmi_credits--;
	return true;
}

static bool
wcn3990_mac_address(uint8_t address[6])
{
	DTEntry node;
	const void *value;
	unsigned size;
	if (wcn3990_unicast(wcn3990_dma.ready_mac)) {
		memcpy(address, wcn3990_dma.ready_mac, 6);
		tell("WCN3990: station MAC from WMI READY\n");
		return true;
	}
	if (SecureDTLookupEntry(NULL, "/arm-io/wlan", &node) == kSuccess &&
	    SecureDTGetProperty(node, "local-mac-address", &value, &size) == kSuccess &&
	    size == 6 && wcn3990_unicast(value)) {
		memcpy(address, value, 6);
		tell("WCN3990: station MAC from the WLAN device tree node\n");
		return true;
	}
	if (SecureDTLookupEntry(NULL, "/", &node) == kSuccess &&
	    SecureDTGetProperty(node, "serial-number", &value, &size) == kSuccess && size > 0) {
		unsigned length = (unsigned)strnlen(value, size);
		if (length != 0) {
			wcn3990_serial_mac(address, value, length);
			tell("WCN3990: derived local station MAC from board serial\n");
			return true;
		}
	}
	if (SecureDTLookupEntry(NULL, "/chosen", &node) == kSuccess &&
	    SecureDTGetProperty(node, "unique-chip-id", &value, &size) == kSuccess && size == sizeof(uint64_t)) {
		uint64_t ecid;
		memcpy(&ecid, value, sizeof(ecid));
		if (ecid != 0) {
			wcn3990_serial_mac(address, value, size);
			tell("WCN3990: derived local station MAC from ECID\n");
			return true;
		}
	}
	tell("WCN3990: no valid WLAN MAC or stable board identity\n");
	return false;
}

static void
wcn3990_auth_debug_event(const uint8_t *p, unsigned size)
{
	struct wcn3990_tlv bytes = { 0 };
	if (!wcn3990_scan_tlvs(p, size, WMI_ARRAY_BYTE, &bytes, NULL) || bytes.size < 4) {
		return;
	}
	++wcn3990_auth.debug_events;

	for (unsigned offset = 4; bytes.size - offset >= 8 && wcn3990_auth.debug_records < 24;) {
		const uint8_t *record = bytes.data + offset;
		uint32_t header = wcn3990_le32(record + 4);
		unsigned module = (header >> 10) & 0xff, id = header & 0x3ff;
		unsigned length = 8 + (header >> 26) * 4;
		if (length > bytes.size - offset) {
			break;
		}
		if ((module == WCN3990_DEBUG_MGMT_TXRX && id >= 2 && id <= 4) ||
		    (module == WCN3990_DEBUG_WAL && (id == 42 || (id >= 49 && id <= 52) || (id >= 85 && id <= 89)))) {
			++wcn3990_auth.debug_records;
			tell("WCN3990: AUTH firmware debug module=%u id=%u timestamp=%u\n", module, id, wcn3990_le32(record));
		}
		offset += length;
	}
}

static void
wcn3990_auth_wmi_event(uint32_t id, const uint8_t *p, unsigned size)
{
	if (id == WCN3990_WMI_TPC_CONFIG && wcn3990_auth.tpc_frequency != 0) {
		struct wcn3990_tlv config = { 0 };
		if (wcn3990_scan_tlvs(p, size, WMI_TAG_TPC_CONFIG, &config, NULL) && config.size >= 44 &&
		    wcn3990_le32(config.data + 4) == wcn3990_auth.tpc_frequency) {
			const uint8_t *data = config.data;
			uint32_t pdev = config.size >= 100 ? wcn3990_le32(data + 96) : UINT32_MAX;
			tell("WCN3990: TPC freq=%u pdev=%#x len=%u reg=%#x phy=%u reg_half_dbm=%u limit=%u rates=%u chains=%u ctl=%#x\n",
			    wcn3990_le32(data + 4), pdev, config.size, wcn3990_le32(data), wcn3990_le32(data + 8),
			    wcn3990_le32(data + 16), wcn3990_le32(data + 24), wcn3990_le32(data + 28),
			    wcn3990_le32(data + 32), wcn3990_le32(data + 36));
			wcn3990_auth.tpc_frequency = 0;
		}
		return;
	}
	if (id == WCN3990_WMI_UPDATE_STATS && wcn3990_auth.wait_stats &&
	    wcn3990_pdev_tx_counters(p, size, &wcn3990_auth.stats)) {
		wcn3990_auth.got_stats = true;
		wcn3990_auth.wait_stats = false;
		return;
	}
	if (id == WCN3990_WMI_DEBUG_MESG && wcn3990_auth.tracing) {
		wcn3990_auth_debug_event(p, size);
		return;
	}

	struct wcn3990_mgmt_completion completion;
	if (id == WCN3990_WMI_MGMT_TX_COMPLETE && wcn3990_auth.pending &&
	    wcn3990_mlme_tx_complete(p, size, wcn3990_auth.descriptor, &completion)) {
		wcn3990_auth.pending = false;
		wcn3990_auth.tx_status = completion.status;
		tell("WCN3990: auth probe TX complete descriptor=%u status=%u ppdu=%u pdev=%u\n",
		    wcn3990_auth.descriptor, completion.status, completion.ppdu, completion.pdev);
		if (completion.extended && wcn3990_auth.tracing) {
			tell("WCN3990: MGMT TX firmware rate=%u phy=%u retries=%u tsf=%llu\n",
			    completion.rate, completion.phy, completion.retries, (unsigned long long)completion.tsf);
		}
	}
	if (wcn3990_auth.bss == NULL) {
		return;
	}
	if (id == WCN3990_WMI_PEER_ASSOC_CONF && wcn3990_auth.assoc_wait &&
	    wcn3990_peer_assoc_confirm(p, size, wcn3990_auth.bss->bssid, &wcn3990_auth.assoc_status)) {
		wcn3990_auth.assoc_confirmed = true;
	}
	if (id == WCN3990_WMI_PEER_DELETE_RESPONSE && wcn3990_auth.deleting &&
	    wcn3990_peer_delete_response(p, size, wcn3990_auth.bss->bssid)) {
		wcn3990_auth.delete_response = true;
	}
	if (id != WCN3990_WMI_MGMT_RX ||
	    (!wcn3990_auth.watch_beacon && (wcn3990_auth.exchange == WCN3990_MLME_IDLE || wcn3990_auth.reply))) {
		return;
	}
	unsigned length;
	const uint8_t *frame = wcn3990_mlme_rx(p, size, wcn3990_auth.bss->frequency, &length);
	if (frame == NULL) {
		return;
	}
	const uint8_t *bssid = wcn3990_auth.bss->bssid;
	if (wcn3990_auth.watch_beacon) {
		struct wcn3990_csa csa;
		if (length >= 36 && frame[0] == 0x80 && memcmp(frame + 10, bssid, 6) == 0 &&
		    memcmp(frame + 16, bssid, 6) == 0 && (!wcn3990_dfs_channel(wcn3990_auth.bss->frequency) ||
		    !wcn3990_csa_ies(frame + 36, length - 36, &csa))) {
			wcn3990_auth.saw_beacon = true;
		}
		return;
	}
	if (wcn3990_auth.exchange == WCN3990_MLME_AUTH) {
		wcn3990_auth.reply = wcn3990_mlme_auth_reply(frame, length, wcn3990_net.address, bssid,
		    &wcn3990_auth.reply_status);
		if (wcn3990_auth.reply) {
			tell("WCN3990: AUTH response status=%u\n", (unsigned)wcn3990_auth.reply_status);
		}
	} else {
		wcn3990_auth.reply = wcn3990_mlme_assoc_reply(frame, length, wcn3990_net.address, bssid,
		    &wcn3990_auth.reply_status, &wcn3990_auth.aid);
		if (wcn3990_auth.reply) {
			wcn3990_auth.assoc_capability = wcn3990_le16(frame + WCN3990_MGMT_HDR);
			tell("WCN3990: ASSOC response status=%u aid=%u\n",
			    (unsigned)wcn3990_auth.reply_status, (unsigned)wcn3990_auth.aid);
		}
	}
}

static bool
wcn3990_pdev_param(uint32_t id, uint32_t value)
{
	uint8_t command[16];
	uint8_t *p = wcn3990_put_tlv(command, WMI_TAG_PDEV_PARAM, sizeof(command) - 4);
	wcn3990_wmi_put32(p, 0);
	wcn3990_wmi_put32(p + 4, id);
	wcn3990_wmi_put32(p + 8, value);
	return wcn3990_wmi_command(WCN3990_WMI_PDEV_PARAM, command, sizeof(command));
}

static bool
wcn3990_send_channels_phy(uint16_t auth_frequency, const struct wcn3990_bss_phy *phy)
{
	uint8_t channels[WCN3990_CHANNEL_LIST_SIZE];
	uint16_t center = phy != NULL ? phy->center_freq1 : auth_frequency;
	uint32_t phymode = phy != NULL ? phy->phymode :
	    (auth_frequency < 3000 ? WCN3990_MODE_11G : WCN3990_MODE_11A);
	unsigned size = wcn3990_make_channel_list_phy(channels, wcn3990_reg.scan_frequencies, wcn3990_reg.scan_count,
	    auth_frequency, center, phymode);
	return size != 0 && wcn3990_wmi_command(WCN3990_WMI_SCAN_CHAN_LIST, channels, size);
}

static bool
wcn3990_send_channels(uint16_t auth_frequency, bool ht20)
{
	uint8_t channels[WCN3990_CHANNEL_LIST_SIZE];
	unsigned size = wcn3990_make_channel_list(channels, wcn3990_reg.scan_frequencies, wcn3990_reg.scan_count,
	    auth_frequency, ht20);
	return size != 0 && wcn3990_wmi_command(WCN3990_WMI_SCAN_CHAN_LIST, channels, size);
}

static bool
wcn3990_station_setup(void)
{
	uint8_t vdev[WCN3990_VDEV_CREATE_SIZE];

	if (!wcn3990_mac_address(wcn3990_net.address)) {
		return false;
	}
	bool auth = wcn3990_auth_enabled();
	bool native_tx = auth && wcn3990_dma.mgmt_by_ref;
	if (native_tx) {
		static const struct { uint8_t id, value; } policy[] = {
			{ 0x96, 0 },
			{ 0x4d, 1 },
			{ 0x6d, 15 },
			{ 0x90, 0 },
			{ 0x91, 0 },
		};
		for (unsigned i = 0; i < sizeof(policy) / sizeof(policy[0]); ++i) {
			if (!wcn3990_pdev_param(policy[i].id, policy[i].value)) {
				return false;
			}
		}
		tell("WCN3990: sent stock Nabu PDEV TX policy\n");
	}
	if (!wcn3990_pdev_param(0x25, 1) ||
	    !wcn3990_pdev_param(0x2c, native_tx)) {
		return false;
	}
	if (auth && !wcn3990_unicast(wcn3990_dma.ready_mac)) {
		uint8_t base[16], radio_address[6];
		bool provisioned = wcn3990_wifi_radio_address(radio_address);

		wcn3990_base_mac(base, provisioned ? radio_address : wcn3990_net.address);
		if (!wcn3990_wmi_command(WCN3990_WMI_SET_BASE_MAC, base, sizeof(base))) {
			return false;
		}
		tell("WCN3990: sent %s base MAC before VDEV_CREATE\n", provisioned ? "provisioned radio" : "station");
	}
	unsigned streams = wcn3990_dma.rf_chains >= 2 ? 2u : 1u;
	unsigned vdev_size = wcn3990_vdev_create_streams(vdev, wcn3990_net.address, auth, streams);
	if (!wcn3990_wmi_command(WCN3990_WMI_VDEV_CREATE, vdev, vdev_size)) {
		return false;
	}
	tell("WCN3990: WMI VDEV_CREATE sent for STA %u (%u bytes)\n", WCN3990_SCAN_VDEV, vdev_size);

	uint32_t coex_on = 1;
	PE_parse_boot_argn("wifi_coex", &coex_on, sizeof(coex_on));
	if (coex_on != 0) {
		static const struct { uint32_t type, arg1, arg2; } coex[] = {
			{ 12, 100, 0 },
			{ 19, (uint32_t)-80, 0 },
			{ 24, 0, 0 },
			{ 25, 25, 0 },
			{ 26, (uint32_t)-80, 0 },
			{ 27, (uint32_t)-25, (uint32_t)-21 },
		};
		for (unsigned i = 0; i < sizeof(coex) / sizeof(coex[0]); ++i) {
			uint8_t command[36] = { 0 };
			uint8_t *p = wcn3990_put_tlv(command, WMI_TAG_COEX_CONFIG, sizeof(command) - 4);
			wcn3990_wmi_put32(p, WCN3990_SCAN_VDEV);
			wcn3990_wmi_put32(p + 4, coex[i].type);
			wcn3990_wmi_put32(p + 8, coex[i].arg1);
			wcn3990_wmi_put32(p + 12, coex[i].arg2);
			if (!wcn3990_wmi_command(WCN3990_WMI_COEX_CONFIG, command, sizeof(command))) {
				return false;
			}
		}
		tell("WCN3990: sent stock Nabu COEX configuration\n");
	}

	uint32_t dfs = 0;
	char cc[3] = { 0 };
	/* wifi_dfs=1 enables station DFS with the configured country code, with 2 also allowing indoor-only channels. */
	wcn3990_reg.dfs = auth && PE_parse_boot_argn("wifi_dfs", &dfs, sizeof(dfs)) &&
	    (dfs == 1 || dfs == 2) && PE_parse_boot_arg_str("wifi_cc", cc, sizeof(cc)) && wcn3990_country_code(cc);
	wcn3990_reg.indoor = dfs == 2;
	wcn3990_reg.sta_channels = 0;
	if (wcn3990_reg.dfs && (!wcn3990_request_country(cc, 0) || wcn3990_reg.domain == 0)) {
		wcn3990_reg.dfs = false;
		wcn3990_reg.sta_channels = 0;
	}
	wcn3990_reg.sta_domain = wcn3990_reg.domain;
	wcn3990_reg.scan_count = 0;
	for (unsigned i = 0; i < WCN3990_SCAN_CHANNELS; i++) {
		uint16_t frequency = wcn3990_scan_frequencies[i];
		if (i < WCN3990_LEGACY_CHANNELS || (wcn3990_dma.has_5g &&
		    frequency >= wcn3990_dma.low_5g && frequency <= wcn3990_dma.high_5g &&
		    (!wcn3990_reg.dfs || (wcn3990_reg.sta_channels & (1ull << i))))) {
			wcn3990_reg.scan_frequencies[wcn3990_reg.scan_count++] = frequency;
		}
	}
	if (!wcn3990_send_channels(0, false)) {
		if (wcn3990_reg.scan_count <= WCN3990_LEGACY_CHANNELS || !wcn3990_transport_live()) {
			return false;
		}
		tell("WCN3990: DFS channel table send failed, using legacy channels\n");
		wcn3990_reg.scan_count = WCN3990_LEGACY_CHANNELS;
		if (!wcn3990_send_channels(0, false)) {
			return false;
		}
	}
	tell("WCN3990: WMI PDEV params and %u passive channels sent\n", wcn3990_reg.scan_count);
	os_atomic_store(&wcn3990_sta.phase, HAKIOS_STA_IDLE, release);
	return true;
}

static bool
wcn3990_scan_wait(uint64_t deadline)
{
	while (!wcn3990_sta.finished && now_us() < deadline) {
		if (!wcn3990_station_poll()) {
			return false;
		}
		if (!wcn3990_sta.finished) {
			sleep_ms(2);
		}
	}
	return wcn3990_sta.finished;
}

static void
wcn3990_scan_log(void)
{
	for (unsigned i = 0; i < wcn3990_sta.count; i++) {
		const struct hakios_sta_bss *bss = &wcn3990_sta.bss[i];
		char ssid[33];
		for (unsigned j = 0; j < bss->ssid_length; j++) {
			uint8_t c = bss->ssid[j];
			ssid[j] = c >= 32 && c <= 126 ? (char)c : '.';
		}
		ssid[bss->ssid_length] = 0;
		unsigned frequency = bss->frequency;
		unsigned channel = frequency < 3000 ? (frequency - 2407) / 5 : (frequency - 5000) / 5;
		tell("WCN3990: scan found SSID=\"%s\" BSSID=%02x:%02x:%02x:%02x:%02x:%02x channel=%u (%u MHz) RSSI=%d dBm\n",
		    bss->ssid_length ? ssid : "<hidden>", bss->bssid[0], bss->bssid[1], bss->bssid[2], bss->bssid[3],
		    bss->bssid[4], bss->bssid[5], channel, frequency, bss->rssi);
	}
}

static int
wcn3990_scan_locked(const struct hakios_sta_scan *request, const struct hakios_sta_bss *probe_target)
{
	uint8_t command[MAX(WCN3990_SCAN_CMD_SIZE, WCN3990_PROBE_CMD_SIZE)];
	if (probe_target == NULL) {
		wcn3990_sta.count = 0;
	}

	if (!wcn3990_transport_live() || wcn3990_sta.scan_blocked ||
	    os_atomic_load(&wcn3990_sta.phase, acquire) == HAKIOS_STA_OFF) {
		return ENETDOWN;
	}
	if (request->frequency_count > sizeof(request->frequencies) / sizeof(request->frequencies[0]) ||
	    request->ssid_length > sizeof(request->ssid)) {
		return EINVAL;
	}

	const uint16_t *frequencies = wcn3990_reg.scan_frequencies;
	unsigned frequency_count = wcn3990_reg.scan_count;

	if (!wcn3990_station_poll()) {
		return EIO;
	}
	wcn3990_sta.id = 0xa000 | ((wcn3990_sta.id + 1) & 0xfff);
	wcn3990_sta.wmi_rx = wcn3990_sta.mgmt_rx = wcn3990_sta.event = wcn3990_sta.reason = 0;
	wcn3990_sta.channels_2g = wcn3990_sta.channels_5g = 0;
	wcn3990_sta.finished = false;
	wcn3990_sta.request = request;
	wcn3990_sta.probe_target = probe_target;
	wcn3990_sta.probe_replies = 0;
	os_atomic_store(&wcn3990_sta.phase, HAKIOS_STA_SCANNING, release);

	unsigned dwell = request->dwell_ms != 0 ? MAX(110, MIN(160, request->dwell_ms)) : 130;
	if (request->ssid_length != 0) {
		dwell = MAX(dwell, 230);
	}

	unsigned size = probe_target != NULL ? wcn3990_start_probe(command, wcn3990_sta.id, probe_target) :
	    wcn3990_start_scan(command, wcn3990_sta.id, frequencies, frequency_count, dwell);
	bool sent = size != 0 && wcn3990_wmi_command(WCN3990_WMI_START_SCAN, command, size);
	int error = EIO;
	enum hakios_sta_phase phase = HAKIOS_STA_IDLE;
	if (sent) {
		if (probe_target != NULL) {
			tell("WCN3990: directed firmware probe on %u MHz\n", probe_target->frequency);
		} else {
			tell("WCN3990: WMI START_SCAN id=%#x channels=%u passive dwell=%u ms SSID filter=%u channel filters=%u\n",
			    wcn3990_sta.id, frequency_count, dwell,
			    request->ssid_length != 0, (unsigned)request->frequency_count);
		}
		if (wcn3990_scan_wait(now_us() + 1000ull * (WCN3990_SCAN_MAX_MS + 1000))) {
			error = wcn3990_sta.event == WCN3990_SCAN_COMPLETED && wcn3990_sta.reason == 0 ? 0 : EIO;
		} else {
			uint8_t stop[20] = { 0 };
			uint8_t *p = wcn3990_put_tlv(stop, WMI_TAG_STOP_SCAN, sizeof(stop) - 4);
			wcn3990_wmi_put32(p, WCN3990_SCAN_REQUESTOR);
			wcn3990_wmi_put32(p + 4, wcn3990_sta.id);
			wcn3990_wmi_put32(p + 12, WCN3990_SCAN_VDEV);
			error = ETIMEDOUT;
			if (!wcn3990_wmi_command(WCN3990_WMI_STOP_SCAN, stop, sizeof(stop)) ||
			    !wcn3990_scan_wait(now_us() + 1000000)) {
				tell("WCN3990: scan stop unconfirmed, station disabled until reboot\n");
				wcn3990_sta.scan_blocked = true;
				phase = HAKIOS_STA_OFF;
			}
		}
	}
	wcn3990_sta.request = NULL;
	wcn3990_sta.probe_target = NULL;
	os_atomic_store(&wcn3990_sta.phase, phase, release);
	if (probe_target != NULL) {
		tell("WCN3990: directed firmware probe status=%d replies=%u 2G channel visits=%u\n",
		    error, wcn3990_sta.probe_replies, wcn3990_sta.channels_2g);
		return error;
	}
	wcn3990_scan_log();
	tell("WCN3990: scan done status=%d BSS=%u management=%u WMI=%u channel visits 2G=%u 5G=%u\n",
	    error, wcn3990_sta.count, wcn3990_sta.mgmt_rx, wcn3990_sta.wmi_rx,
	    wcn3990_sta.channels_2g, wcn3990_sta.channels_5g);
	if (error != 0) {
		wcn3990_sta.count = 0;
	} else {
		wcn3990_sta.last_scan_us = now_us();
	}
	return error;
}

static bool
wcn3990_boot_scan(void)
{
	static const struct hakios_sta_scan all = { 0 };
	if (wcn3990_scan_locked(&all, NULL) != 0) {
		if (wcn3990_reg.scan_count <= WCN3990_LEGACY_CHANNELS || wcn3990_sta.scan_blocked ||
		    !wcn3990_transport_live()) {
			return false;
		}
		tell("WCN3990: DFS boot scan failed, retrying with legacy channels\n");
		wcn3990_reg.scan_count = WCN3990_LEGACY_CHANNELS;
		if (!wcn3990_send_channels(0, false) || wcn3990_scan_locked(&all, NULL) != 0) {
			return false;
		}
	}
	return true;
}

static int
wcn3990_station_scan(const struct hakios_sta_scan *request)
{
	lck_mtx_lock(&dsp_lock);
	enum hakios_sta_phase phase = os_atomic_load(&wcn3990_sta.phase, acquire);
	uint64_t last = wcn3990_sta.last_scan_us;
	uint64_t now = now_us();
	unsigned age = last != 0 && now >= last ? (unsigned)((now - last) / 1000) : 0;
	int error = 0;
	if (phase == HAKIOS_STA_JOINED) {
		wcn3990_scan_from_cache(request, age);
	} else if (last != 0 && now >= last && now - last < 5000000 && wcn3990_sta.cache_count != 0 &&
	    request->ssid_length == 0 && wcn3990_transport_live() && phase == HAKIOS_STA_IDLE) {
		wcn3990_scan_from_cache(request, age);
		tell("WCN3990: publishing %u cached scan results to Apple80211 (age=%u ms)\n", wcn3990_sta.count, age);
	} else {
		error = wcn3990_scan_locked(request, NULL);
	}
	lck_mtx_unlock(&dsp_lock);
	return error;
}

static void
wcn3990_station_heard(void (*each)(const struct hakios_sta_bss *, void *), void *context)
{
	for (unsigned i = 0; i < wcn3990_sta.count; i++) {
		each(&wcn3990_sta.bss[i], context);
	}
}

static int wcn3990_leave_locked(void);

static int
wcn3990_station_power(bool on)
{
	static int last_result = -1;

	lck_mtx_lock(&dsp_lock);
	bool joined = os_atomic_load(&wcn3990_sta.phase, acquire) == HAKIOS_STA_JOINED;
	int error = 0;
	if (!on) {
		if (joined) {
			error = wcn3990_leave_locked();
			if (error != 0 && os_atomic_load(&wcn3990_sta.phase, acquire) == HAKIOS_STA_JOINED) {
				goto out;
			}
			error = 0;
		}
		wcn3990_sta.last_scan_us = 0;
		os_atomic_store(&wcn3990_sta.phase, HAKIOS_STA_OFF, release);
	} else if (!wcn3990_transport_live() || !wcn3990_sta.published || wcn3990_sta.scan_blocked) {
		error = ENXIO;
	} else if (!joined) {
		os_atomic_store(&wcn3990_sta.phase, HAKIOS_STA_IDLE, release);
	}
out:
	if (error == 0 || error != last_result) {
		tell("WCN3990: station power %s result=%d (live=%u pub=%u blk=%u dsp=%u link=%u gone=%u pdlost=%u)\n",
		    on ? "on" : "off", error, wcn3990_transport_live(), wcn3990_sta.published,
		    wcn3990_sta.scan_blocked, dsp_started, link_runs,
		    os_atomic_load(&wcn3990_gone, acquire), os_atomic_load(&wcn3990_wlan_pd_lost, acquire));
	}
	last_result = error;
	lck_mtx_unlock(&dsp_lock);
	return error;
}

static int
wcn3990_vdev_wait(void)
{
	uint64_t deadline = now_us() + 2000000;
	while (wcn3990_sta.vdev_wait != 0 && now_us() < deadline) {
		if (!wcn3990_station_poll()) {
			return EIO;
		}
		if (wcn3990_sta.vdev_wait != 0) {
			sleep_ms(2);
		}
	}
	return wcn3990_sta.vdev_wait == 0 ? 0 : ETIMEDOUT;
}

static bool
wcn3990_auth_peer_ready(void)
{
	return wcn3990_auth.peers != 0;
}

static bool
wcn3990_auth_tx_done(void)
{
	return !wcn3990_auth.pending;
}

static bool
wcn3990_auth_ap_replied(void)
{
	return wcn3990_auth.reply;
}

static bool
wcn3990_auth_peer_gone(void)
{
	if (wcn3990_dma.sync_delete) {
		return wcn3990_auth.delete_response && wcn3990_auth.peers == 0;
	}
	return wcn3990_auth.mapped && wcn3990_auth.peers == 0;
}

static int
wcn3990_auth_wait(bool (*done)(void), unsigned timeout_ms)
{
	uint64_t deadline = now_us() + (uint64_t)timeout_ms * 1000;
	while (!done() && now_us() < deadline) {
		if (!wcn3990_station_poll()) {
			return EIO;
		}
		if (!done()) {
			sleep_ms(2);
		}
	}
	return done() ? 0 : ETIMEDOUT;
}

static int
wcn3990_mlme_exchange(const struct hakios_sta_bss *bss, unsigned exchange)
{
	uint8_t command[WCN3990_MGMT_TX_SIZE], frame[WCN3990_ASSOC_MAX_LENGTH];
	uint32_t descriptor = ++wcn3990_auth.descriptor;
	uint16_t sequence = (uint16_t)(descriptor & 0xfffu);
	uint64_t iova = WCN3990_IOVA + WCN3990_MGMT_DMA;
	bool assoc = exchange == WCN3990_MLME_ASSOC;
	const char *name = assoc ? "ASSOC" : "AUTH";
	unsigned streams = wcn3990_dma.rf_chains >= 2 ? 2u : 1u;
	struct wcn3990_bss_phy phy;
	wcn3990_bss_phy_parse(bss, streams, &phy);
	unsigned length = !assoc ? wcn3990_mlme_auth(frame, wcn3990_net.address, bss->bssid, sequence) :
	    wcn3990_mlme_assoc_with_phy(frame, wcn3990_net.address, bss, sequence, 10,
	        wcn3990_auth.rsn_ie_length != 0 ? wcn3990_auth.rsn_ie : NULL,
	        wcn3990_auth.rsn_ie_length, &phy, streams);
	unsigned size = wcn3990_mlme_tx(command, descriptor, iova, frame, length);
	wcn3990_auth.tx_status = UINT32_MAX;
	if (size == 0) {
		return EINVAL;
	}

	vm_offset_t payload = wcn3990_dma.memory + WCN3990_MGMT_DMA;
	memcpy((void *)payload, frame, length);
	FlushPoC_DcacheRegion(payload, length);
	settle();
	wcn3990_auth.reply = false;
	wcn3990_auth.exchange = exchange;
	wcn3990_auth.pending = true;
	if (!wcn3990_wmi_command(WCN3990_WMI_MGMT_TX, command, size)) {
		wcn3990_auth.pending = false;
		wcn3990_auth.exchange = WCN3990_MLME_IDLE;
		return EIO;
	}
	tell("WCN3990: auth probe %s sent descriptor=%u\n", name, descriptor);

	int error = wcn3990_auth_wait(wcn3990_auth_tx_done, 2000);
	if (error == 0 && wcn3990_auth.tx_status == 0) {
		error = wcn3990_auth_wait(wcn3990_auth_ap_replied, 500);
	}
	wcn3990_auth.exchange = WCN3990_MLME_IDLE;
	if (error != 0) {
		tell("WCN3990: %s probe response wait failed (%d), DMA retained=%u\n",
		    name, error, (unsigned)wcn3990_auth.pending);
		return error;
	}
	if (wcn3990_auth.tx_status != 0) {
		return EIO;
	}
	return wcn3990_auth.reply_status == 0 ? 0 : EACCES;
}

/* Match Redwood's bounded retry when the AP is silent after TX or does not acknowledge the frame. */
static int
wcn3990_mlme_exchange_retry(const struct hakios_sta_bss *bss, unsigned exchange)
{
	int error;
	unsigned silent_tries = 0, gap_ms = WCN3990_MLME_RETRY_MS;
	for (unsigned attempt = 0; attempt < WCN3990_MLME_NO_ACK_TRIES; attempt++) {
		error = wcn3990_mlme_exchange(bss, exchange);
		bool silent = error == ETIMEDOUT && !wcn3990_auth.pending && wcn3990_auth.tx_status == 0;
		bool unacked = error == EIO && !wcn3990_auth.pending && wcn3990_auth.tx_status == WCN3990_MGMT_TX_NO_ACK;
		if ((!silent && !unacked) || (silent && ++silent_tries >= WCN3990_MLME_SILENT_TRIES) ||
		    attempt + 1 == WCN3990_MLME_NO_ACK_TRIES) {
			break;
		}
		if (unacked) {
			tell("WCN3990: %s not acknowledged by the access point at %u MHz, attempt %u of %u, next in %u ms\n",
			    exchange == WCN3990_MLME_ASSOC ? "ASSOC" : "AUTH", bss->frequency, attempt + 1,
			    WCN3990_MLME_NO_ACK_TRIES, gap_ms);
			sleep_ms(gap_ms);
			gap_ms *= 2;
		} else {
			sleep_ms(WCN3990_MLME_RETRY_MS);
		}
	}
	return error;
}

static int
wcn3990_auth_create_peer(const struct hakios_sta_bss *bss)
{
	uint8_t create[WCN3990_PEER_CREATE_SIZE];
	wcn3990_peer_create(create, bss->bssid);

	wcn3990_auth.bss = bss;
	memset(wcn3990_auth.peer_map, 0, sizeof(wcn3990_auth.peer_map));
	wcn3990_auth.peers = 0;
	wcn3990_auth.mapped = false;
	wcn3990_auth.aid = 0;
	wcn3990_auth.reply = false;
	wcn3990_auth.delete_response = false;
	wcn3990_auth.wpa_ready = false;
	wcn3990_auth.eapol_wait = wcn3990_auth.rsn_ie_length != 0;
	wcn3990_auth.eapol_rx_len = 0;
	if (!wcn3990_wmi_command(WCN3990_WMI_PEER_CREATE, create, sizeof(create))) {
		wcn3990_auth.bss = NULL;
		return EIO;
	}

	int error = wcn3990_auth_wait(wcn3990_auth_peer_ready, 2000);
	if (error == 0) {
		tell("WCN3990: auth probe PEER_MAP confirmed\n");
	} else {
		tell("WCN3990: auth probe PEER_MAP wait failed (%d)\n", error);
	}
	return error;
}

static bool
wcn3990_auth_delete_peer(const struct hakios_sta_bss *bss)
{
	uint8_t delete[WCN3990_PEER_DELETE_SIZE];
	wcn3990_peer_delete(delete, bss->bssid);
	wcn3990_auth.deleting = true;
	bool removed = wcn3990_wmi_command(WCN3990_WMI_PEER_DELETE, delete, sizeof(delete)) &&
	    wcn3990_auth_wait(wcn3990_auth_peer_gone, 2000) == 0;
	if (!removed) {
		tell("WCN3990: auth probe PEER_DELETE unconfirmed, station disabled until reboot\n");
		wcn3990_sta.scan_blocked = true;
		os_atomic_store(&wcn3990_sta.phase, HAKIOS_STA_OFF, release);
	} else {
		tell("WCN3990: auth probe PEER_DELETE confirmed\n");
	}
	wcn3990_auth.bss = NULL;
	wcn3990_auth.deleting = false;
	return removed;
}

static int
wcn3990_join_start(const struct hakios_sta_bss *bss, bool auth, uint32_t domain, bool restart, bool *needs_stop)
{
	uint8_t start[WCN3990_VDEV_START_SIZE];
	unsigned streams = wcn3990_dma.rf_chains >= 2 ? 2u : 1u;
	struct wcn3990_bss_phy phy;
	wcn3990_bss_phy_parse(bss, streams, &phy);
	wcn3990_vdev_start_sta_phy(start, bss, auth, domain, auth && wcn3990_dfs_channel(bss->frequency),
	    auth ? &phy : NULL, streams);
	wcn3990_sta.vdev_wait = restart ? WCN3990_WMI_VDEV_RESTART : WCN3990_WMI_VDEV_START_RESPONSE;
	if (!wcn3990_wmi_command(restart ? WCN3990_WMI_VDEV_RESTART : WCN3990_WMI_VDEV_START, start, sizeof(start))) {
		wcn3990_sta.vdev_wait = 0;
		return EIO;
	}
	tell("WCN3990: VDEV_%s on %u MHz domain=%#x\n", restart ? "RESTART" : "START", bss->frequency, domain);
	int error = wcn3990_vdev_wait();

	if (needs_stop != NULL) {
		*needs_stop = error != 0 || wcn3990_sta.vdev_status == 0;
	}
	if (error != 0) {
		return error;
	}
	tell("WCN3990: join probe VDEV_START firmware status=%u\n", wcn3990_sta.vdev_status);
	return wcn3990_sta.vdev_status == 0 ? 0 : EIO;
}

static bool
wcn3990_read_tx_counters(__unused const char *when, struct wcn3990_tx_counters *counters)
{
	uint8_t command[WCN3990_PDEV_STATS_REQUEST_SIZE];
	wcn3990_pdev_stats_request(command);
	wcn3990_auth.got_stats = false;
	wcn3990_auth.wait_stats = true;
	if (wcn3990_wmi_command(WCN3990_WMI_REQUEST_STATS, command, sizeof(command))) {
		uint64_t deadline = now_us() + 350000;
		while (wcn3990_auth.wait_stats && now_us() < deadline && wcn3990_station_poll()) {
			if (wcn3990_auth.wait_stats) {
				sleep_ms(2);
			}
		}
	}
	wcn3990_auth.wait_stats = false;
	if (!wcn3990_auth.got_stats) {
		tell("WCN3990: PDEV TX counters %s unavailable\n", when);
		return false;
	}
	*counters = wcn3990_auth.stats;
	tell("WCN3990: PDEV TX counters %s pdev=%u frames=%u local queued=%u freed=%u HW queued=%u reaped=%u illegal rate=%u\n",
	    when, counters->pdev, counters->frames, counters->local_enqueued, counters->local_freed,
	    counters->hw_queued, counters->hw_reaped, counters->illegal_rate);
	return true;
}

static void
wcn3990_auth_read_tpc(uint16_t frequency)
{
	uint8_t command[12] = { 0 };
	uint8_t *p = wcn3990_put_tlv(command, WMI_TAG_GET_TPC_CONFIG, sizeof(command) - 4);
	wcn3990_wmi_put32(p, WMI_PDEV_FIRST);
	wcn3990_wmi_put32(p + 4, 1);
	wcn3990_auth.tpc_frequency = frequency;
	if (wcn3990_wmi_command(WCN3990_WMI_GET_TPC_CONFIG, command, sizeof(command))) {
		uint64_t deadline = now_us() + 150000;
		while (wcn3990_auth.tpc_frequency != 0 && now_us() < deadline && wcn3990_station_poll()) {
			sleep_ms(2);
		}
	}
	if (wcn3990_auth.tpc_frequency != 0) {
		tell("WCN3990: TPC reply unavailable on %u MHz\n", (unsigned)frequency);
		wcn3990_auth.tpc_frequency = 0;
	}
}

static bool
wcn3990_peer_assoc_done(void)
{
	return wcn3990_auth.assoc_confirmed;
}

static int
wcn3990_join_vdev_up(const struct hakios_sta_bss *bss)
{
	uint8_t command[WCN3990_PEER_ASSOC_SIZE], rates[12];
	unsigned count = wcn3990_mlme_rates(bss, rates);
	uint32_t peer_flags = wcn3990_auth.rsn_ie_length != 0 ? 4u : 1u;
	uint32_t phymode = bss->frequency < 3000 ? WCN3990_MODE_11G : WCN3990_MODE_11A;
	unsigned streams = wcn3990_dma.rf_chains >= 2 ? 2u : 1u;
	struct wcn3990_bss_phy phy;
	wcn3990_bss_phy_parse(bss, streams, &phy);
	unsigned length = wcn3990_peer_assoc_with_phy(command, bss->bssid, wcn3990_auth.aid,
	    wcn3990_auth.assoc_capability, rates, count, peer_flags, phymode, &phy);
	if (length == 0) {
		return EINVAL;
	}

	wcn3990_auth.peer_qos = phy.qos;
	wcn3990_auth.assoc_confirmed = false;
	wcn3990_auth.assoc_wait = wcn3990_dma.peer_assoc_conf;
	bool sent = wcn3990_wmi_command(WCN3990_WMI_PEER_ASSOC, command, length);
	int error = sent ? 0 : EIO;
	if (sent && wcn3990_auth.assoc_wait) {
		error = wcn3990_auth_wait(wcn3990_peer_assoc_done, 2000);
	}
	bool rejected = wcn3990_auth.assoc_wait && wcn3990_auth.assoc_status != 0;
	wcn3990_auth.assoc_wait = false;
	if (error != 0 || rejected) {
		return error != 0 ? error : EIO;
	}

	uint8_t up[WCN3990_VDEV_UP_SIZE];
	wcn3990_vdev_up(up, bss->bssid, wcn3990_auth.aid);
	if (!wcn3990_wmi_command(WCN3990_WMI_VDEV_UP, up, sizeof(up))) {
		return EIO;
	}
	tell("WCN3990: VDEV_UP sent for association ID %u\n", (unsigned)wcn3990_auth.aid);
	return 0;
}

static int
wcn3990_join_cleanup(const struct hakios_sta_bss *bss, bool needs_stop, bool vdev_up, int error)
{
	wcn3990_auth.wpa_ready = false;
	wcn3990_auth.eapol_wait = false;
	wcn3990_auth.peer_qos = false;
	wcn3990_auth.enterprise = false;
	wcn3990_auth.pmk_wait = false;
	wcn3990_auth.eapol_rx_len = 0;
	if (vdev_up) {
		uint8_t down[WCN3990_VDEV_DOWN_SIZE];
		wcn3990_vdev_down(down);
		if (!wcn3990_wmi_command(WCN3990_WMI_VDEV_DOWN, down, sizeof(down))) {
			error = EIO;
			vdev_up = false;
		}
	}
	if (wcn3990_auth.bss != NULL && !wcn3990_auth_delete_peer(bss)) {
		error = EIO;
	}
	if (!needs_stop) {
		return error;
	}
	uint8_t stop[WCN3990_VDEV_STOP_SIZE];
	wcn3990_vdev_stop(stop);
	wcn3990_sta.vdev_wait = WCN3990_WMI_VDEV_STOPPED;
	if (!wcn3990_wmi_command(WCN3990_WMI_VDEV_STOP, stop, sizeof(stop)) || wcn3990_vdev_wait() != 0) {
		wcn3990_sta.vdev_wait = 0;
		wcn3990_sta.scan_blocked = true;
		os_atomic_store(&wcn3990_sta.phase, HAKIOS_STA_OFF, release);
		tell("WCN3990: join probe VDEV_STOP unconfirmed, station disabled until reboot\n");
		return EIO;
	}
	tell("WCN3990: join probe VDEV_STOP confirmed, start error=%d\n", error);

	if (!vdev_up && !wcn3990_sta.scan_blocked) {
		uint8_t down[WCN3990_VDEV_DOWN_SIZE];
		wcn3990_vdev_down(down);
		if (!wcn3990_wmi_command(WCN3990_WMI_VDEV_DOWN, down, sizeof(down))) {
			wcn3990_sta.scan_blocked = true;
			os_atomic_store(&wcn3990_sta.phase, HAKIOS_STA_OFF, release);
			tell("WCN3990: join probe VDEV_DOWN failed, station disabled until reboot\n");
			return EIO;
		}
		tell("WCN3990: join probe VDEV_DOWN command sent\n");
	}
	return error;
}

/* Start an open link, or verify the channel when authentication is disabled. */
static int
wcn3990_join_probe(const struct hakios_sta_bss *bss, bool auth, uint32_t domain)
{
	bool dfs = wcn3990_dfs_channel(bss->frequency);
	if (dfs ? !auth : auth && !wcn3990_auth_channel(bss->frequency)) {
		tell("WCN3990: auth probe channel %u MHz outside test range\n", bss->frequency);
		return EOPNOTSUPP;
	}
	if (!wcn3990_station_poll()) {
		return EIO;
	}

	bool needs_stop = false, vdev_up = false;
	int error = wcn3990_join_start(bss, auth, domain, false, &needs_stop);
	if (auth && error == 0) {
		error = wcn3990_auth_create_peer(bss);
	}
	if (auth && error == 0) {
		wcn3990_auth.tx_status = UINT32_MAX;

		uint64_t began = now_us();
		uint64_t deadline = began + 25000;
		wcn3990_auth.saw_beacon = false;
		wcn3990_auth.watch_beacon = wcn3990_auth.tracing || dfs;
		if (wcn3990_auth.watch_beacon) {
			unsigned listen_us = 2u * bss->beacon_interval * 1024u;
			deadline = began + (listen_us < 100000 ? 100000 : listen_us > 350000 ? 350000 : listen_us);
		}
		bool transport_ok = true;
		while (now_us() < deadline) {
			transport_ok = wcn3990_station_poll();
			if (!transport_ok || (wcn3990_auth.saw_beacon && now_us() - began >= 25000)) {
				break;
			}
			sleep_ms(2);
		}
		if (wcn3990_auth.watch_beacon) {
			tell("WCN3990: home-channel beacon observed=%u after %llu us\n",
			    wcn3990_auth.saw_beacon, (unsigned long long)(now_us() - began));
			wcn3990_auth.watch_beacon = false;
		}
		struct wcn3990_tx_counters before, after;
		bool measured = transport_ok && wcn3990_auth.tracing && wcn3990_read_tx_counters("before AUTH", &before);
		if (!transport_ok) {
			error = EIO;
		} else if (dfs && !wcn3990_auth.saw_beacon) {
			error = ETIMEDOUT;
		} else {
			error = wcn3990_mlme_exchange_retry(bss, WCN3990_MLME_AUTH);
		}
		if (measured && wcn3990_read_tx_counters("after AUTH", &after) && before.pdev == after.pdev) {
			tell("WCN3990: PDEV AUTH delta frames=%u local queued=%u freed=%u HW queued=%u reaped=%u illegal rate=%u\n",
			    after.frames - before.frames, after.local_enqueued - before.local_enqueued,
			    after.local_freed - before.local_freed, after.hw_queued - before.hw_queued,
			    after.hw_reaped - before.hw_reaped, after.illegal_rate - before.illegal_rate);
			tell("WCN3990: PDEV AUTH errors delta MAC underrun=%u abort=%u retries=%u SW retries=%u timeout=%u resets=%u TID alloc=%u PHY underrun=%u TXOP overflow=%u\n",
			    after.underrun - before.underrun, after.aborts - before.aborts,
			    after.excessive_retries - before.excessive_retries, after.sw_retry_failure - before.sw_retry_failure,
			    after.timeout - before.timeout, after.resets - before.resets,
			    after.tid_alloc_failure - before.tid_alloc_failure, after.phy_underrun - before.phy_underrun,
			    after.txop_overflow - before.txop_overflow);
		}
		if (error == EIO && !wcn3990_auth.pending && wcn3990_auth.tx_status == 1 &&
		    wcn3990_auth.tracing) {
			wcn3990_auth_read_tpc(bss->frequency);
		}

		if (error == 0 && ((bss->capability & 0x10u) == 0 || wcn3990_auth.rsn_ie_length != 0)) {
			error = wcn3990_mlme_exchange_retry(bss, WCN3990_MLME_ASSOC);
			if (error == 0) {
				error = wcn3990_join_vdev_up(bss);
				vdev_up = error == 0;
			}
		}
	}
	if (vdev_up) {
		return 0;
	}
	return wcn3990_join_cleanup(bss, needs_stop, false, error != 0 ? error : EOPNOTSUPP);
}

static bool
wcn3990_request_txlog(bool enable)
{
	uint8_t command[16] = { 0 };
	if (enable) {
		uint8_t *p = wcn3990_put_tlv(command, 165, 12);
		wcn3990_wmi_put32(p + 4, 2);
		wcn3990_wmi_put32(p + 8, 1);
		return wcn3990_wmi_command(0x4004, command, sizeof(command));
	}
	wcn3990_put_tlv(command, 166, 4);
	return wcn3990_wmi_command(0x4005, command, 8);
}

static bool
wcn3990_auth_debug_config(unsigned module, unsigned level)
{
	uint8_t command[80] = { 0 };
	uint8_t *p = wcn3990_put_tlv(command, 190, 8);
	wcn3990_wmi_put32(p, 1);
	wcn3990_wmi_put32(p + 4, module << 16 | level);
	wcn3990_put_tlv(p + 8, WMI_ARRAY_UINT32, 64);
	return wcn3990_wmi_command(WCN3990_WMI_DEBUG_LOG_CONFIG, command, sizeof(command));
}

static void
wcn3990_auth_debug_flush(void)
{
	uint8_t command[8] = { 0 };
	wcn3990_put_tlv(command, 399, sizeof(command) - 4);
	if (!wcn3990_wmi_command(WCN3990_WMI_DEBUG_MESG_FLUSH, command, sizeof(command))) {
		tell("WCN3990: AUTH firmware debug flush command failed\n");
		return;
	}
	uint64_t deadline = now_us() + 200000;
	while (now_us() < deadline && wcn3990_station_poll()) {
		sleep_ms(2);
	}
}

static int
wcn3990_join_auth_channel(const struct hakios_sta_bss *bss)
{
	uint8_t reg[WCN3990_PDEV_REGDOMAIN_SIZE];
	char cc[3] = { 0 };
	bool country = PE_parse_boot_arg_str("wifi_cc", cc, sizeof(cc));
	bool band_ok = bss->frequency < 3000 ||
	    (wcn3990_dma.has_5g && bss->frequency >= wcn3990_dma.low_5g && bss->frequency <= wcn3990_dma.high_5g);
	bool dfs = wcn3990_dfs_channel(bss->frequency);
	if (dfs && !wcn3990_reg.dfs && !country) {
		country = wcn3990_bss_country(bss, cc);
	}
	bool allowed = wcn3990_reg.dfs ? wcn3990_station_channel_allowed(bss->frequency) :
	    (dfs ? country : wcn3990_auth_channel(bss->frequency)) &&
	    (country ? wcn3990_country_code(cc) : wcn3990_auth_regdomain(reg, wcn3990_dma.eeprom_rd));
	if (!allowed || !band_ok || (dfs && !wcn3990_scan_has_channel(bss->frequency))) {
		tell("WCN3990: auth probe lacks a supported regulatory profile at %u MHz\n", bss->frequency);
		return EOPNOTSUPP;
	}

	unsigned streams = wcn3990_dma.rf_chains >= 2 ? 2u : 1u;
	struct wcn3990_bss_phy phy;
	wcn3990_bss_phy_parse(bss, streams, &phy);
	int error = EIO;
	bool rules_ok = wcn3990_reg.dfs || (country ? wcn3990_request_country(cc, bss->frequency) :
	    wcn3990_wmi_command(WCN3990_WMI_PDEV_REGDOMAIN, reg, sizeof(reg)));
	if (dfs && !wcn3990_reg.dfs && (!rules_ok || wcn3990_reg.domain == 0)) {
		return EOPNOTSUPP;
	}
	if (!wcn3990_reg.dfs && country && rules_ok && wcn3990_reg.domain != 0) {
		wcn3990_reg.sta_domain = wcn3990_reg.domain;
	}
	if (rules_ok && wcn3990_send_channels_phy(bss->frequency, &phy)) {
		tell("WCN3990: auth probe regulatory settings sent for %u MHz (%s center=%u MHz %ux%u)\n",
		    bss->frequency, wcn3990_phymode_name(phy.phymode), phy.center_freq1, phy.nss, phy.nss);

		uint32_t directed_probe = 0;
		if (!dfs && PE_parse_boot_argn("wifi_directed_probe", &directed_probe, sizeof(directed_probe)) && directed_probe == 1) {
			static const struct hakios_sta_scan directed = { 0 };
			wcn3990_scan_locked(&directed, bss);
			if (wcn3990_sta.scan_blocked || !wcn3990_transport_live()) {
				goto restore_channels;
			}
		}
		wcn3990_auth.debug_events = wcn3990_auth.debug_records = 0;
		wcn3990_auth.tracing = true;
		bool mgmt_log = wcn3990_auth_debug_config(WCN3990_DEBUG_MGMT_TXRX, WCN3990_DEBUG_VERBOSE);
		bool wal_log = wcn3990_auth_debug_config(WCN3990_DEBUG_WAL, WCN3990_DEBUG_VERBOSE);
		bool txlog = false;
		if (wcn3990_dma.txlog_requested && !wcn3990_dma.txlog_used) {
			wcn3990_dma.txlog_used = true;
			txlog = wcn3990_txlog_setup() && wcn3990_request_txlog(true);
			tell("WCN3990: CE11 TX log request sent=%u\n", txlog);
		}
		uint32_t domain = wcn3990_reg.dfs ? wcn3990_reg.sta_domain : country ? wcn3990_reg.domain : wcn3990_le32(reg + 8);
		error = wcn3990_join_probe(bss, true, domain);
		if (error == 0) {
			wcn3990_reg.sta_domain = domain;
		}
		if (txlog) {
			bool stopped = wcn3990_request_txlog(false);
			tell("WCN3990: CE11 TX log disable sent=%u frames=%u records=%u\n",
			    stopped, wcn3990_dma.txlog_frames, wcn3990_dma.txlog_records);
		}
		if (mgmt_log || wal_log) {
			wcn3990_auth_debug_flush();
		}
		if (mgmt_log) {
			wcn3990_auth_debug_config(WCN3990_DEBUG_MGMT_TXRX, WCN3990_DEBUG_ERROR);
		}
		if (wal_log) {
			wcn3990_auth_debug_config(WCN3990_DEBUG_WAL, WCN3990_DEBUG_ERROR);
		}
		wcn3990_auth.tracing = false;
		tell("WCN3990: AUTH firmware debug MGMT=%u WAL=%u events=%u selected records=%u\n",
		    mgmt_log, wal_log, wcn3990_auth.debug_events, wcn3990_auth.debug_records);
	}
	if (error == 0) {
		return 0;
	}
restore_channels:
	if (!wcn3990_send_channels(0, false)) {
		wcn3990_sta.scan_blocked = true;
		os_atomic_store(&wcn3990_sta.phase, HAKIOS_STA_OFF, release);
		tell("WCN3990: failed to restore passive channel table, station disabled until reboot\n");
		return EIO;
	}
	return error;
}

static bool
wcn3990_request_country(const char cc[3], uint16_t frequency)
{
	uint8_t command[12];
	wcn3990_set_country(command, cc);
	memcpy(wcn3990_reg.cc, cc, sizeof(wcn3990_reg.cc));
	wcn3990_reg.frequency = frequency;
	wcn3990_reg.domain = 0;
	if (!wcn3990_reg.dfs) {
		wcn3990_reg.sta_channels = 0;
	}
	wcn3990_reg.ready = wcn3990_reg.allowed = false;
	wcn3990_reg.waiting = true;
	if (wcn3990_wmi_command(WCN3990_WMI_SET_COUNTRY, command, sizeof(command))) {
		uint64_t deadline = now_us() + 1000000;
		while (!wcn3990_reg.ready && now_us() < deadline && wcn3990_station_poll()) {
			sleep_ms(2);
		}
	}
	wcn3990_reg.waiting = false;
	tell("WCN3990: country rules %s on %u MHz: reply=%u allowed=%u domain=%#x\n",
	    cc, frequency, wcn3990_reg.ready, wcn3990_reg.allowed, wcn3990_reg.domain);
	return wcn3990_reg.ready && wcn3990_reg.allowed;
}

static bool
wcn3990_wpa_tx_done(void)
{
	return wcn3990_dma.data_tx_busy == 0;
}

static bool
wcn3990_wpa_eapol_ready(void)
{
	return wcn3990_auth.eapol_rx_len != 0;
}

static int
wcn3990_station_tx_raw(const void *frame, unsigned length, bool no_encrypt)
{
	if (length < WCN3990_HTT_ETHER_MIN || length > HAKIOS_NET_FRAME_MAX) {
		return EINVAL;
	}
	if (wcn3990_dma.data_tx_busy != 0) {
		int wait_err = wcn3990_auth_wait(wcn3990_wpa_tx_done, 2000);
		if (wait_err != 0) {
			return wait_err;
		}
	}
	int slot = wcn3990_htt_tx_alloc(&wcn3990_dma.data_tx_busy);
	if (slot < 0) {
		return EBUSY;
	}
	unsigned data_offset = WCN3990_DATA_DMA + (unsigned)slot * WCN3990_DATA_TX_STRIDE;
	vm_offset_t payload = wcn3990_dma.memory + data_offset;
	uint16_t id = (uint16_t)slot;
	unsigned offset = WCN3990_HTT_FRAG_BANK + id * WCN3990_HTT_FRAG_DESC_SIZE;
	vm_offset_t fragment = wcn3990_dma.memory + offset;
	uint8_t command[WCN3990_HTT_DATA_CMD_SIZE];
	memcpy((void *)payload, frame, length);
	unsigned size = wcn3990_htt_data_command(command, id, WCN3990_SCAN_VDEV,
	    WCN3990_IOVA + offset, (const void *)payload, length);
	if (size == 0) {
		wcn3990_htt_tx_free(&wcn3990_dma.data_tx_busy, (unsigned)slot);
		return EINVAL;
	}
	if (no_encrypt) {
		command[1] |= 0x04u;
	}
	wcn3990_htt_tx_fragment((void *)fragment, WCN3990_IOVA + data_offset, (uint16_t)length);
	FlushPoC_DcacheRegion(payload, length);
	FlushPoC_DcacheRegion(fragment, WCN3990_HTT_FRAG_DESC_SIZE);
	settle();
	if (!wcn3990_htt_send(command, size)) {
		wcn3990_htt_tx_free(&wcn3990_dma.data_tx_busy, (unsigned)slot);
		return EIO;
	}
	return wcn3990_auth_wait(wcn3990_wpa_tx_done, 2000);
}

static void
wcn3990_tell_ie(const char *whose, const uint8_t *ie, unsigned length)
{
	char hex[2 * 64 + 1] = "";
	for (unsigned i = 0; i < length && i < 64; i++) {
		snprintf(hex + 2 * i, sizeof(hex) - 2 * i, "%02x", ie[i]);
	}
	tell("WCN3990: RSN element of the %s, %u bytes: %s\n", whose, length, hex);
}

static int
wcn3990_join_wpa2(const struct hakios_sta_bss *bss, struct wcn3990_rsn *rsn, const uint8_t pmk[32])
{
	uint8_t rx[WCN3990_EAPOL_MAX], anonce[32], replay1[8], replay3[8];
	uint8_t snonce[32], ptk[48], gtk[32], rsc[8];
	uint8_t m2[WCN3990_EAPOL_M2_MAX], m4[WCN3990_EAPOL_M4_LENGTH];
	unsigned m2_len;
	uint8_t key_cmd[WCN3990_INSTALL_KEY_MAX], auth_cmd[WCN3990_PEER_PARAM_SIZE];
	unsigned gtk_len = 0;
	uint8_t gtk_id = 0;
	int error = ETIMEDOUT;
	bool got_m1 = false;

	uint64_t deadline = now_us() + 3500000ULL;
	while (!got_m1 && now_us() < deadline) {
		unsigned rem_ms = (unsigned)((deadline - now_us() + 999ULL) / 1000ULL);
		int wait_err = wcn3990_auth_wait(wcn3990_wpa_eapol_ready, rem_ms);
		if (wait_err != 0) {
			error = wait_err;
			goto out;
		}
		unsigned len = wcn3990_auth.eapol_rx_len;
		if (len > sizeof(rx)) {
			len = sizeof(rx);
		}
		memcpy(rx, wcn3990_auth.eapol_rx, len);
		wcn3990_auth.eapol_rx_len = 0;
		got_m1 = wcn3990_wpa_parse_m1_akm(rx, len, wcn3990_net.address, bss->bssid, rsn->akm, anonce, replay1);
	}
	if (!got_m1) {
		error = ETIMEDOUT;
		goto out;
	}
	tell("WCN3990: EAPOL M1 received\n");

	read_random(snonce, sizeof(snonce));
	wcn3990_wpa_derive_ptk_rsn(rsn, pmk, bss->bssid, wcn3990_net.address, anonce, snonce, ptk);
	m2_len = wcn3990_wpa_build_m2_rsn(m2, wcn3990_net.address, bss->bssid, replay1, snonce, rsn, ptk);
	error = wcn3990_station_tx_raw(m2, m2_len, true);
	if (error != 0) {
		tell("WCN3990: EAPOL M2 TX failed (%d)\n", error);
		goto out;
	}
	tell("WCN3990: EAPOL M2 sent\n");

	bool got_m3 = false;
	unsigned m1_retries = 0;
	deadline = now_us() + 3500000ULL;
	while (!got_m3 && now_us() < deadline) {
		unsigned rem_ms = (unsigned)((deadline - now_us() + 999ULL) / 1000ULL);
		int wait_err = wcn3990_auth_wait(wcn3990_wpa_eapol_ready, rem_ms);
		if (wait_err != 0) {
			error = wait_err == ETIMEDOUT ? EAUTH : wait_err;
			goto out;
		}
		unsigned len = wcn3990_auth.eapol_rx_len;
		if (len > sizeof(rx)) {
			len = sizeof(rx);
		}
		memcpy(rx, wcn3990_auth.eapol_rx, len);
		wcn3990_auth.eapol_rx_len = 0;
		enum wcn3990_m3_status st = wcn3990_wpa_parse_m3_rsn(rx, len, wcn3990_net.address, bss->bssid,
		    replay1, anonce, ptk, rsn, replay3, gtk, &gtk_len, &gtk_id, rsc, NULL);
		if (st == WCN3990_M3_BAD_RSN || (st == WCN3990_M3_OK && rsn->m3_ie_length != 0 && !wcn3990_rsn_ie_equal(rsn))) {
			tell("WCN3990: EAPOL M3 RSN element differs from the beacon's, security policy %s\n",
			    st == WCN3990_M3_OK ? "the same" : "changed");
			wcn3990_tell_ie("beacon", rsn->ap_ie, rsn->ap_ie_length);
			wcn3990_tell_ie("M3", rsn->m3_ie, rsn->m3_ie_length);
		}
		if (st < 0) {
			tell("WCN3990: EAPOL M3 refused: %s (frame %u bytes, key info %#x, key data %u bytes)\n",
			    st == WCN3990_M3_BAD_MIC ? "MIC" : st == WCN3990_M3_BAD_RSN ? "RSN element" : "key data unwrap",
			    len, wcn3990_be16(rx + 19), wcn3990_be16(rx + 111));
			error = EPROTO;
			goto out;
		}
		if (st == WCN3990_M3_OK) {
			got_m3 = true;
			break;
		}
		if (wcn3990_wpa_parse_m1_akm(rx, len, wcn3990_net.address, bss->bssid, rsn->akm, anonce, replay1)) {
			if (m1_retries++ >= 2) {
				tell("WCN3990: AP repeated EAPOL M1 after M2 (wrong passphrase)\n");
				error = EAUTH;
				goto out;
			}
			wcn3990_wpa_derive_ptk_rsn(rsn, pmk, bss->bssid, wcn3990_net.address, anonce, snonce, ptk);
			m2_len = wcn3990_wpa_build_m2_rsn(m2, wcn3990_net.address, bss->bssid, replay1, snonce, rsn, ptk);
			error = wcn3990_station_tx_raw(m2, m2_len, true);
			if (error != 0) {
				goto out;
			}
		}
	}
	if (!got_m3) {
		error = EAUTH;
		goto out;
	}
	tell("WCN3990: EAPOL M3 verified (gtk_id=%u gtk_len=%u cipher=%u)\n", gtk_id, gtk_len, rsn->group_cipher);

	wcn3990_wpa_build_m4_rsn(m4, wcn3990_net.address, bss->bssid, replay3, rsn, ptk);

	unsigned key_len = wcn3990_wmi_install_key(key_cmd, WCN3990_SCAN_VDEV, bss->bssid,
	    0, WCN3990_KEY_PAIRWISE, WCN3990_CIPHER_AES_CCM, NULL, ptk + 32, 16u);
	if (key_len == 0 || !wcn3990_wmi_command(WCN3990_WMI_VDEV_INSTALL_KEY, key_cmd, key_len)) {
		error = EIO;
		goto out;
	}
	key_len = wcn3990_wmi_install_key(key_cmd, WCN3990_SCAN_VDEV, bss->bssid,
	    gtk_id, WCN3990_KEY_GROUP, rsn->group_cipher, rsc, gtk, gtk_len);
	if (key_len == 0 || !wcn3990_wmi_command(WCN3990_WMI_VDEV_INSTALL_KEY, key_cmd, key_len)) {
		error = EIO;
		goto out;
	}
	for (unsigned i = 0; i < 8; i++) {
		if (!wcn3990_station_poll()) {
			error = EIO;
			goto out;
		}
		sleep_ms(2);
	}

	error = wcn3990_station_tx_raw(m4, sizeof(m4), true);
	if (error != 0) {
		tell("WCN3990: EAPOL M4 TX failed (%d)\n", error);
		goto out;
	}
	tell("WCN3990: EAPOL M4 sent\n");
	wcn3990_wmi_peer_authorize(auth_cmd, WCN3990_SCAN_VDEV, bss->bssid, 1u);
	if (!wcn3990_wmi_command(WCN3990_WMI_PEER_SET_PARAM, auth_cmd, sizeof(auth_cmd))) {
		error = EIO;
		goto out;
	}
	for (unsigned i = 0; i < 8; i++) {
		if (!wcn3990_station_poll()) {
			error = EIO;
			goto out;
		}
		sleep_ms(2);
	}
	wcn3990_auth.eapol_wait = false;
	wcn3990_auth.wpa_ready = true;
	error = 0;
	tell("WCN3990: %s keys installed and peer authorized (AKM 00-0F-AC:%u)\n",
	    wcn3990_auth.enterprise ? "802.1X" : "WPA2-PSK", rsn->akm);
out:
	memset(rx, 0, sizeof(rx));
	memset(ptk, 0, sizeof(ptk));
	memset(gtk, 0, sizeof(gtk));
	memset(key_cmd, 0, sizeof(key_cmd));
	return error;
}

static int
wcn3990_station_join(const struct hakios_sta_join *request)
{
	uint32_t probe = 0;
	bool auth = wcn3990_auth_enabled();
	bool wpa2 = request->security == HAKIOS_STA_WPA2_PSK;
	bool enterprise = request->security == HAKIOS_STA_WPA2_8021X;
	if ((!auth && (wpa2 || enterprise || !PE_parse_boot_argn("wifi_join_probe", &probe, sizeof(probe)) || probe != 1))) {
		return EOPNOTSUPP;
	}
	if (!wcn3990_join_valid(request)) {
		return EINVAL;
	}
	lck_mtx_lock(&dsp_lock);
	int error = ENETDOWN;
	if (os_atomic_load(&wcn3990_sta.phase, acquire) == HAKIOS_STA_JOINED) {
		if (wcn3990_link_security == request->security &&
		    wcn3990_join_bss(&wcn3990_link_bss, 1, request) != NULL) {
			lck_mtx_unlock(&dsp_lock);
			return 0;
		}
		wcn3990_leave_locked();
	}
	if (wcn3990_transport_live() && !wcn3990_sta.scan_blocked &&
	    os_atomic_load(&wcn3990_sta.phase, acquire) == HAKIOS_STA_IDLE) {
		if (wcn3990_ap_stop_locked() != 0) {
			lck_mtx_unlock(&dsp_lock);
			return EIO;
		}
		uint64_t drain_until = now_us() + WCN3990_JOIN_TX_DRAIN_MS * 1000u;
		while (auth && wcn3990_dma.data_tx_busy != 0 && now_us() < drain_until && wcn3990_station_poll()) {
			sleep_ms(2);
		}
		if (auth && (!wcn3990_dma.mgmt_by_ref || wcn3990_auth.pending ||
		    !wcn3990_dma.htt_rx_ready || wcn3990_dma.htt_rx_fault || wcn3990_dma.data_tx_busy != 0)) {
			tell("WCN3990: join unavailable (WMI DMA busy=%u, HTT RX ready=%u fault=%u, HTT TX busy=%#x)\n",
			    wcn3990_auth.pending, wcn3990_dma.htt_rx_ready, wcn3990_dma.htt_rx_fault, wcn3990_dma.data_tx_busy);
			lck_mtx_unlock(&dsp_lock);
			return EOPNOTSUPP;
		}
		const struct hakios_sta_bss *bss = wcn3990_join_bss(wcn3990_sta.bss, wcn3990_sta.count, request);
		if (bss == NULL || wcn3990_dfs_channel(bss->frequency)) {
			const struct hakios_sta_bss *cached = wcn3990_join_bss(wcn3990_sta.cache,
			    wcn3990_sta.cache_count, request);
			if (bss == NULL || (cached != NULL && !wcn3990_dfs_channel(cached->frequency))) {
				bss = cached;
			}
		}
		error = 0;
		if (bss == NULL) {
			struct hakios_sta_scan scan = { .ssid_length = request->ssid_length, .passive = true };
			memcpy(scan.ssid, request->ssid, request->ssid_length);

			for (unsigned attempt = 0; attempt < 3 && error == 0 && bss == NULL; attempt++) {
				error = wcn3990_scan_locked(&scan, NULL);
				if (error == 0) {
					bss = wcn3990_join_bss(wcn3990_sta.bss, wcn3990_sta.count, request);
				}
			}
		}
		if (error == 0) {
			struct wcn3990_rsn rsn;
			uint8_t pmk[32];
			if (bss == NULL) {
				error = ENOENT;
			} else if (wpa2 && !wcn3990_wpa_select_rsn(bss, &rsn)) {
				tell("WCN3990: BSS lacks supported WPA2-PSK CCMP RSN IE\n");
				error = EOPNOTSUPP;
			} else if (enterprise && !wcn3990_wpa_select_rsn_akm(bss, &rsn, WCN3990_AKM_8021X)) {
				tell("WCN3990: BSS lacks a supported 802.1X CCMP RSN IE (AKM 1 or 5 without required PMF)\n");
				error = EOPNOTSUPP;
			} else {
				if (enterprise) {
					memcpy(wcn3990_auth.rsn_ie, rsn.ie, sizeof(rsn.ie));
					wcn3990_auth.rsn_ie_length = sizeof(rsn.ie);
					wcn3990_auth.eapol_rx_len = 0;
					wcn3990_auth.eapol_wait = true;
					wcn3990_link_rsn = rsn;
					tell("WCN3990: 802.1X join with AKM 00-0F-AC:%u, group cipher %u\n", rsn.akm, rsn.group_cipher);
				} else if (wpa2) {
					if (request->passphrase_length != 0) {
						wcn3990_wpa_pbkdf2_sha1(request->passphrase, request->passphrase_length,
						    bss->ssid, bss->ssid_length, pmk);
					} else {
						memcpy(pmk, request->pmk, sizeof(pmk));
					}
					memcpy(wcn3990_auth.rsn_ie, rsn.ie, sizeof(rsn.ie));
					wcn3990_auth.rsn_ie_length = sizeof(rsn.ie);
					wcn3990_auth.eapol_rx_len = 0;
					wcn3990_auth.eapol_wait = true;
				} else {
					wcn3990_auth.rsn_ie_length = 0;
				}
				os_atomic_store(&wcn3990_sta.phase, HAKIOS_STA_JOINING, release);
				error = auth ? wcn3990_join_auth_channel(bss) : wcn3990_join_probe(bss, false, 0);
				if (error == 0 && wpa2) {
					error = wcn3990_join_wpa2(bss, &rsn, pmk);
					if (error != 0) {
						error = wcn3990_join_cleanup(bss, true, true, error);
						if (!wcn3990_sta.scan_blocked && !wcn3990_send_channels(0, false)) {
							wcn3990_sta.scan_blocked = true;
							os_atomic_store(&wcn3990_sta.phase, HAKIOS_STA_OFF, release);
							error = EIO;
						}
					}
				}
				wcn3990_auth.rsn_ie_length = 0;
				memset(pmk, 0, sizeof(pmk));
				if (error == 0 && enterprise) {
					wcn3990_auth.enterprise = true;
					wcn3990_auth.pmk_wait = true;
					wcn3990_auth.eapol_rx_said = wcn3990_auth.eapol_tx_said = 0;
					tell("WCN3990: 802.1X associated, port closed to all but EAPOL until the PMK\n");
				}
				if (error == 0) {
					wcn3990_ps_mode = -1;
					wcn3990_ps_retry_at = 0;
					lck_spin_lock(&wcn3990_link_lock);
					wcn3990_link_bss = *bss;
					wcn3990_link_security = request->security;
					wcn3990_auth.bss = &wcn3990_link_bss;
					os_atomic_store(&wcn3990_sta.phase, HAKIOS_STA_JOINED, release);
					lck_spin_unlock(&wcn3990_link_lock);
					hakios_net_link_state(true);
				} else if (!wcn3990_sta.scan_blocked) {
					os_atomic_store(&wcn3990_sta.phase, HAKIOS_STA_IDLE, release);
				}
			}
		}
	}
	lck_spin_lock(&wcn3990_link_lock);
	wcn3990_link_error = error;
	lck_spin_unlock(&wcn3990_link_lock);
	lck_mtx_unlock(&dsp_lock);
	return error;
}

static int
wcn3990_leave_locked(void)
{
	if (os_atomic_load(&wcn3990_sta.phase, acquire) != HAKIOS_STA_JOINED) {
		return 0;
	}
	if (wcn3990_ap_stop_locked() != 0) {
		return EIO;
	}
	bool vdev_up = !wcn3990_switch.down;
	memset(&wcn3990_switch, 0, sizeof(wcn3990_switch));
	os_atomic_store(&wcn3990_sta.phase, HAKIOS_STA_IDLE, release);
	hakios_net_link_state(false);
	int error = wcn3990_join_cleanup(&wcn3990_link_bss, true, vdev_up, 0);
	if (!wcn3990_sta.scan_blocked && !wcn3990_send_channels(0, false)) {
		wcn3990_sta.scan_blocked = true;
		os_atomic_store(&wcn3990_sta.phase, HAKIOS_STA_OFF, release);
		return EIO;
	}
	return error;
}

static int
wcn3990_station_leave(void)
{
	lck_mtx_lock(&dsp_lock);
	int error = wcn3990_leave_locked();
	lck_mtx_unlock(&dsp_lock);
	return error;
}

static void
wcn3990_station_state(struct hakios_sta_state *state)
{
	memset(state, 0, sizeof(*state));
	lck_spin_lock(&wcn3990_link_lock);
	state->phase = os_atomic_load(&wcn3990_gone, acquire) || os_atomic_load(&wcn3990_wlan_pd_lost, acquire) ?
	    HAKIOS_STA_OFF : os_atomic_load(&wcn3990_sta.phase, acquire);
	if (state->phase == HAKIOS_STA_JOINED) {
		state->bss = wcn3990_link_bss;
		state->security = wcn3990_link_security;
		state->akm = wcn3990_link_security == HAKIOS_STA_WPA2_8021X ? wcn3990_link_rsn.akm : 0;
	}
	state->last_error = wcn3990_link_error;
	lck_spin_unlock(&wcn3990_link_lock);
}

static unsigned
wcn3990_station_channels(struct hakios_sta_channel *channels, unsigned most)
{
	unsigned count = MIN(most, wcn3990_reg.scan_count);
	for (unsigned i = 0; i < count; i++) {
		uint16_t frequency = wcn3990_reg.scan_frequencies[i];
		uint16_t flags = HAKIOS_STA_CHANNEL_PASSIVE;
		if (wcn3990_dfs_channel(frequency)) {
			flags |= HAKIOS_STA_CHANNEL_RADAR;
		}
		channels[i] = (struct hakios_sta_channel){ frequency, flags };
	}
	return count;
}

static int
wcn3990_switch_channel(void)
{
	if (wcn3990_switch.frequency == 0) {
		return 0;
	}
	bool due = now_us() >= wcn3990_switch.deadline;
	if ((due || wcn3990_switch.quiet) && !wcn3990_switch.down) {
		if (wcn3990_ap_stop_locked() != 0) {
			return EIO;
		}
		uint8_t down[WCN3990_VDEV_DOWN_SIZE];
		wcn3990_vdev_down(down);
		if (!wcn3990_wmi_command(WCN3990_WMI_VDEV_DOWN, down, sizeof(down))) {
			return EIO;
		}
		wcn3990_switch.down = true;
	}
	if (!due && now_us() < wcn3990_switch.deadline) {
		return 0;
	}
	uint16_t frequency = wcn3990_switch.frequency;
	tell("WCN3990: AP channel switch %u -> %u MHz\n", wcn3990_link_bss.frequency, frequency);
	bool dfs = wcn3990_dfs_channel(frequency);
	bool band_ok = frequency < 3000 ||
	    (wcn3990_dma.has_5g && frequency >= wcn3990_dma.low_5g && frequency <= wcn3990_dma.high_5g);
	bool allowed = band_ok && wcn3990_scan_has_channel(frequency) &&
	    (wcn3990_reg.dfs || dfs ? wcn3990_station_channel_allowed(frequency) : wcn3990_auth_channel(frequency));
	if (!allowed) {
		return EOPNOTSUPP;
	}

	wcn3990_switch.switching = true;
	struct hakios_sta_bss target = wcn3990_link_bss;
	target.frequency = frequency;
	for (unsigned at = 0; at + 2 <= target.elements_length;) {
		uint8_t *ie = target.elements + at;
		if (ie[1] > target.elements_length - at - 2) {
			break;
		}
		if (ie[0] == 61 && ie[1] == 22) {
			ie[2] = (uint8_t)(frequency < 3000 ? (frequency - 2407) / 5 : (frequency - 5000) / 5);
		}
		at += 2 + ie[1];
	}
	unsigned streams = wcn3990_dma.rf_chains >= 2 ? 2u : 1u;
	struct wcn3990_bss_phy phy;
	wcn3990_bss_phy_parse(&target, streams, &phy);
	if (!wcn3990_send_channels_phy(frequency, &phy)) {
		return EIO;
	}
	int error = wcn3990_join_start(&target, true, wcn3990_reg.sta_domain, true, NULL);
	if (error != 0) {
		return error;
	}
	if (wcn3990_dfs_channel(frequency)) {
		wcn3990_auth.bss = &target;
		wcn3990_auth.watch_beacon = true;
		wcn3990_auth.saw_beacon = false;
		uint64_t deadline = now_us() + 1000000;
		while (!wcn3990_auth.saw_beacon && now_us() < deadline) {
			if (!wcn3990_station_poll() || wcn3990_auth.peers == 0 || wcn3990_dma.htt_rx_fault) {
				break;
			}
			sleep_ms(2);
		}
		wcn3990_auth.watch_beacon = false;
		wcn3990_auth.bss = &wcn3990_link_bss;
		if (!wcn3990_auth.saw_beacon || wcn3990_auth.peers == 0 || wcn3990_dma.htt_rx_fault) {
			return ETIMEDOUT;
		}
	}

	uint8_t up[WCN3990_VDEV_UP_SIZE];
	wcn3990_vdev_up(up, target.bssid, wcn3990_auth.aid);
	if (!wcn3990_wmi_command(WCN3990_WMI_VDEV_UP, up, sizeof(up))) {
		return EIO;
	}
	lck_spin_lock(&wcn3990_link_lock);
	wcn3990_link_bss = target;
	lck_spin_unlock(&wcn3990_link_lock);
	memset(&wcn3990_switch, 0, sizeof(wcn3990_switch));
	wcn3990_ps_mode = -1;
	wcn3990_ps_retry_at = 0;
	tell("WCN3990: AP channel switch complete on %u MHz\n", frequency);
	return 0;
}

/* The net stack still owns the mbuf. Serialize the CE submission with the
 * receive poller and retain the payload and fragment until HTT completes. */
static bool
wcn3990_station_tx(mbuf_t packet, size_t length)
{
	if (length < WCN3990_HTT_ETHER_MIN || length > HAKIOS_NET_FRAME_MAX ||
	    os_atomic_load(&wcn3990_sta.phase, acquire) != HAKIOS_STA_JOINED) {
		return false;
	}
	lck_mtx_lock(&dsp_lock);
	bool sent = false;
	if (wcn3990_transport_live() && !wcn3990_sta.scan_blocked &&
	    os_atomic_load(&wcn3990_sta.phase, acquire) == HAKIOS_STA_JOINED &&
	    wcn3990_ce_dma_ok() && !wcn3990_switch.quiet &&
	    (wcn3990_switch.frequency == 0 || now_us() < wcn3990_switch.deadline)) {
		int slot = wcn3990_htt_tx_alloc(&wcn3990_dma.data_tx_busy);
		if (slot < 0) {
			uint64_t wait_until = now_us() + 2000;
			while (slot < 0 && now_us() < wait_until && wcn3990_station_poll()) {
				slot = wcn3990_htt_tx_alloc(&wcn3990_dma.data_tx_busy);
				if (slot < 0) {
					sleep_us(25);
				}
			}
		}
		if (slot >= 0) {
			unsigned data_offset = WCN3990_DATA_DMA + (unsigned)slot * WCN3990_DATA_TX_STRIDE;
			vm_offset_t payload = wcn3990_dma.memory + data_offset;
			uint16_t id = (uint16_t)slot;
			unsigned offset = WCN3990_HTT_FRAG_BANK + id * WCN3990_HTT_FRAG_DESC_SIZE;
			vm_offset_t fragment = wcn3990_dma.memory + offset;
			uint8_t command[WCN3990_HTT_DATA_CMD_SIZE];
			bool plain = false;
			if (mbuf_copydata(packet, 0, length, (void *)payload) == 0 &&
			    wcn3990_port_tx((const uint8_t *)payload, (unsigned)length,
			    wcn3990_auth.enterprise && !wcn3990_auth.wpa_ready, &plain)) {
				bool eapol = ((const uint8_t *)payload)[12] == 0x88u && ((const uint8_t *)payload)[13] == 0x8eu;
				uint8_t tid = wcn3990_auth.peer_qos && !eapol && !(((const uint8_t *)payload)[0] & 1u) ?
				    WCN3990_HTT_TX_TID_QOS_BE : WCN3990_HTT_TX_TID_NON_QOS;
				unsigned size = wcn3990_htt_data_command_tid(command, id, WCN3990_SCAN_VDEV,
				    WCN3990_IOVA + offset, (const void *)payload, (unsigned)length, tid);
				if (size != 0 && plain) {
					command[1] |= 0x04u;
				}
				if (wcn3990_auth.enterprise && eapol && wcn3990_auth.eapol_tx_said < 64) {
					wcn3990_auth.eapol_tx_said++;
					tell("WCN3990: 802.1X EAPOL out: %u bytes, type %u%s\n", (unsigned)length,
					    ((const uint8_t *)payload)[15], plain ? ", unencrypted" : "");
				}
				if (size != 0) {
					wcn3990_htt_tx_fragment((void *)fragment, WCN3990_IOVA + data_offset, (uint16_t)length);
					FlushPoC_DcacheRegion(payload, length);
					FlushPoC_DcacheRegion(fragment, WCN3990_HTT_FRAG_DESC_SIZE);
					settle();
					sent = wcn3990_htt_send(command, size);
				}
			}
			if (!sent) {
				wcn3990_htt_tx_free(&wcn3990_dma.data_tx_busy, (unsigned)slot);
			}
		}
	}
	lck_mtx_unlock(&dsp_lock);
	return sent;
}

static void
wcn3990_station_update_power_save(void)
{
	bool enabled = hakios_display_dark();
	uint64_t now;
	uint8_t command[WCN3990_STA_POWER_SAVE_SIZE];
	uint8_t vparam[WCN3990_STA_VDEV_SET_PARAM_SIZE];
	uint8_t psparam[WCN3990_STA_PS_PARAM_SIZE];
	unsigned need = enabled ? 3u : 2u;

	if (wcn3990_ps_mode == (int)enabled || wcn3990_switch.frequency != 0 || wcn3990_dma.wmi_credits < need) {
		return;
	}
	now = now_us();
	if (now < wcn3990_ps_retry_at) {
		return;
	}
	if (enabled) {
		wcn3990_sta_vdev_set_param(vparam, WCN3990_VDEV_PARAM_LISTEN_INTERVAL, WCN3990_STA_LISTEN_INTERVAL_DARK);
		(void)wcn3990_wmi_command(WCN3990_WMI_STA_VDEV_SET_PARAM, vparam, sizeof(vparam));
		wcn3990_sta_ps_param(psparam, WCN3990_STA_PS_PARAM_INACTIVITY_TIME, WCN3990_STA_PS_INACTIVITY_DARK_MS);
		(void)wcn3990_wmi_command(WCN3990_WMI_STA_PS_PARAM, psparam, sizeof(psparam));
	}
	wcn3990_sta_power_save(command, enabled);
	if (wcn3990_wmi_command(WCN3990_WMI_STA_POWER_SAVE, command, sizeof(command))) {
		if (!enabled) {
			wcn3990_sta_vdev_set_param(vparam, WCN3990_VDEV_PARAM_LISTEN_INTERVAL, WCN3990_STA_LISTEN_INTERVAL_LIT);
			(void)wcn3990_wmi_command(WCN3990_WMI_STA_VDEV_SET_PARAM, vparam, sizeof(vparam));
		}
		wcn3990_ps_mode = enabled;
		wcn3990_ps_retry_at = 0;
		tell("WCN3990: station power save %s requested (listen=%u%s)\n", enabled ? "on" : "off",
		    enabled ? WCN3990_STA_LISTEN_INTERVAL_DARK : WCN3990_STA_LISTEN_INTERVAL_LIT,
		    enabled ? ", inactivity=100ms" : "");
	} else {
		wcn3990_ps_retry_at = now + 1000000;
	}
}

static struct hakios_sta_ops wcn3990_station_ops;
static bool wcn3990_recovering;
static unsigned wcn3990_recover_attempts;

static void
wcn3990_station_reset_locked(void)
{
	wcn3990_ap_stop_locked();
	wcn3990_ap_reset_transport();
	bzero(&wcn3990_auth, sizeof(wcn3990_auth));
	bzero(&wcn3990_reg, sizeof(wcn3990_reg));
	bzero(&wcn3990_switch, sizeof(wcn3990_switch));
	lck_spin_lock(&wcn3990_link_lock);
	bzero(&wcn3990_link_bss, sizeof(wcn3990_link_bss));
	bzero(&wcn3990_link_rsn, sizeof(wcn3990_link_rsn));
	wcn3990_link_security = 0;
	wcn3990_link_error = 0;
	lck_spin_unlock(&wcn3990_link_lock);
	wcn3990_ps_mode = -1;
	wcn3990_ps_retry_at = 0;
	wcn3990_sta.count = 0;
	wcn3990_sta.cache_count = 0;
	wcn3990_sta.vdev_wait = 0;
	wcn3990_sta.vdev_status = 0;
	wcn3990_sta.htt_version = false;
	wcn3990_sta.last_scan_us = 0;
}

static void
wcn3990_pdr_recover_thread(__unused void *parameter, __unused wait_result_t result)
{
	bool (*const recover_steps[])(void) = {
		wcn3990_msa, wcn3990_start_firmware, wcn3990_wait_ready, wcn3990_radio_on,
		wcn3990_ce_receive, wcn3990_ce_htc, wcn3990_ce_wmi, wcn3990_htt_init,
		wcn3990_station_setup,
	};
	unsigned failed_step = 0;
	bool ok = false;

	tell("WCN3990: starting WLAN PD recovery (attempt %u)\n", wcn3990_recover_attempts);
	hakios_sta_attach(NULL);

	lck_mtx_lock(&dsp_lock);
	if (dsp_started && link_runs && wcn3990_sta.published) {
		wcn3990_station_reset_locked();
		if (wcn3990_ce_cleanup()) {
			wcn3990_wlfw_reset();
			os_atomic_store(&wcn3990_wlan_pd_restarted, false, release);
			os_atomic_store(&wcn3990_wlan_pd_lost, false, release);
			ok = wcn3990_discover(true);
			if (!ok) {
				failed_step = 11;
			}
			for (unsigned i = 0; ok && i < sizeof(recover_steps) / sizeof(recover_steps[0]); i++) {
				ok = dsp_started && link_runs &&
				    !os_atomic_load(&wcn3990_wlan_pd_lost, acquire) && recover_steps[i]();
				if (!ok) {
					failed_step = 12 + i;
				}
			}
		} else {
			failed_step = 10;
		}
		if (ok) {
			wcn3990_sta.scan_blocked = false;
			os_atomic_store(&wcn3990_sta.phase, HAKIOS_STA_IDLE, release);
			wcn3990_recover_attempts = 0;
		} else {
			wcn3990_sta.scan_blocked = true;
			os_atomic_store(&wcn3990_sta.phase, HAKIOS_STA_OFF, release);
		}
	}
	lck_mtx_unlock(&dsp_lock);

	if (ok) {
		memcpy(wcn3990_station_ops.address, wcn3990_net.address, 6);
		hakios_sta_attach(&wcn3990_station_ops);
		tell("WCN3990: WLAN PD recovery complete, en0 station restored\n");
		const struct hakios_sta_scan all = { 0 };
		(void)hakios_sta_ask_scan(&all);
	} else {
		tell("WCN3990: WLAN PD recovery failed at step %u\n", failed_step);
	}
	os_atomic_store(&wcn3990_recovering, false, release);
	thread_terminate(current_thread());
}

static unsigned
wcn3990_station_idle_poll(void)
{
	if (os_atomic_load(&wcn3990_sta.phase, acquire) == HAKIOS_STA_JOINED || wcn3990_ap_is_active()) {
		lck_mtx_lock(&dsp_lock);
	} else if (!lck_mtx_try_lock(&dsp_lock)) {
		return 0;
	}
	unsigned before = wcn3990_sta.received_frames;
	unsigned before_tx = wcn3990_dma.data_tx_completed;
	uint32_t before_ap = wcn3990_ap_rx_count();
	bool joined = os_atomic_load(&wcn3990_sta.phase, acquire) == HAKIOS_STA_JOINED;
	bool start_recovery = false;
	int lost = 0;
	if (wcn3990_sta.published && !wcn3990_sta.scan_blocked) {
		if (!wcn3990_transport_live() || !wcn3990_station_poll()) {
			wcn3990_sta.scan_blocked = true;
			os_atomic_store(&wcn3990_sta.phase, HAKIOS_STA_OFF, release);
			wcn3990_ap_stop_locked();
			if (joined) {
				hakios_net_link_state(false);
				lost = EIO;
			}
		} else {
			wcn3990_ap_tick_locked();
			if (joined) {
				if (wcn3990_auth.peers == 0 || wcn3990_dma.htt_rx_fault) {
					lost = ECONNRESET;
				} else {
					lost = wcn3990_switch_channel();
				}
				if (lost != 0) {
					if (wcn3990_switch.frequency != 0) {
						tell("WCN3990: AP channel switch failed (%d)\n", lost);
					}
					if (wcn3990_leave_locked() != 0) {
						lost = EIO;
					}
				} else if (!wcn3990_ap_is_active()) {
					wcn3990_station_update_power_save();
				}
			}
		}
	} else if (wcn3990_sta.published && wcn3990_sta.scan_blocked && dsp_started && link_runs &&
	           os_atomic_load(&wcn3990_wlan_pd_restarted, acquire) &&
	           !os_atomic_load(&wcn3990_recovering, acquire) &&
	           wcn3990_recover_attempts < 5) {
		os_atomic_store(&wcn3990_recovering, true, release);
		wcn3990_recover_attempts++;
		start_recovery = true;
	}
	if (lost != 0) {
		lck_spin_lock(&wcn3990_link_lock);
		wcn3990_link_error = lost;
		lck_spin_unlock(&wcn3990_link_lock);
	}
	unsigned received = wcn3990_sta.received_frames - before;
	unsigned activity = received + (wcn3990_dma.data_tx_completed - before_tx) +
	    (wcn3990_ap_rx_count() - before_ap);
	lck_mtx_unlock(&dsp_lock);
	if (start_recovery) {
		thread_t thread;
		if (kernel_thread_start(wcn3990_pdr_recover_thread, NULL, &thread) == KERN_SUCCESS) {
			thread_set_thread_name(thread, "wcn3990-pdr");
			thread_deallocate(thread);
		} else {
			os_atomic_store(&wcn3990_recovering, false, release);
		}
	}
	if (received != 0 && hakios_display_dark()) {
		hakios_sleep_note_wake(HAKIOS_WAKE_WIFI);
	}
	if (lost != 0) {
		hakios_sta_lost(lost);
	}
	return activity;
}

static int
wcn3990_station_pmk(const uint8_t pmk[32])
{
	lck_mtx_lock(&dsp_lock);
	int error;
	if (os_atomic_load(&wcn3990_sta.phase, acquire) != HAKIOS_STA_JOINED || !wcn3990_auth.enterprise ||
	    wcn3990_auth.bss == NULL) {
		tell("WCN3990: 802.1X PMK without an 802.1X link\n");
		error = ENOTCONN;
	} else if (wcn3990_auth.wpa_ready) {
		tell("WCN3990: 802.1X PMK again; the port is open already\n");
		error = 0;
	} else {
		tell("WCN3990: 802.1X PMK received, 4-way handshake with AKM 00-0F-AC:%u\n", wcn3990_link_rsn.akm);
		wcn3990_auth.pmk_wait = false;
		error = wcn3990_join_wpa2(&wcn3990_link_bss, &wcn3990_link_rsn, pmk);
		if (error != 0) {
			tell("WCN3990: 802.1X 4-way handshake failed (%d), leaving\n", error);
			if (wcn3990_leave_locked() != 0) {
				error = EIO;
			}
			lck_spin_lock(&wcn3990_link_lock);
			wcn3990_link_error = error;
			lck_spin_unlock(&wcn3990_link_lock);
		}
	}
	lck_mtx_unlock(&dsp_lock);
	return error;
}

#include "wcn3990_ap.h"

static bool
wcn3990_ap_is_active(void)
{
	return wcn3990_ap.active;
}

static uint32_t
wcn3990_ap_rx_count(void)
{
	return wcn3990_ap.rx_frames;
}

static struct hakios_sta_ops wcn3990_station_ops = {
	.pmk = wcn3990_station_pmk,
	.power = wcn3990_station_power,
	.scan = wcn3990_station_scan,
	.heard = wcn3990_station_heard,
	.join = wcn3990_station_join,
	.leave = wcn3990_station_leave,
	.state = wcn3990_station_state,
	.channels = wcn3990_station_channels,
};

/* Attach outside dsp_lock: registry and station callbacks can call back into the driver. */
static bool
wcn3990_station_publish(void)
{
	if (hakios_sta_present()) {
		tell("WCN3990: another Wi-Fi station owns the station interface\n");
		return false;
	}
	memcpy(wcn3990_station_ops.address, wcn3990_net.address, 6);
	wcn3990_net.transmit = wcn3990_station_tx;
	wcn3990_net.poll = wcn3990_station_idle_poll;
	hakios_sta_attach(&wcn3990_station_ops);
	if (!hakios_sta_present()) {
		return false;
	}
	lck_mtx_lock(&dsp_lock);
	wcn3990_sta.published = wcn3990_transport_live();
	bool live = wcn3990_sta.published;
	lck_mtx_unlock(&dsp_lock);
	if (!live || !hakios_net_attach(&wcn3990_net)) {
		hakios_sta_attach(NULL);
		lck_mtx_lock(&dsp_lock);
		wcn3990_sta.published = false;
		lck_mtx_unlock(&dsp_lock);
		return false;
	}
	hakios_apple80211_event(HAKIOS_STA_POWER, hakios_sta_powered());
	tell("WCN3990: en0 scan station attached\n");
	hakios_ap_attach(&wcn3990_ap_ops);
	char ssid[33] = { 0 }, pass[65] = { 0 };
	if (wcn3990_auth_enabled() && PE_parse_boot_arg_str("wifi_probe_ssid", ssid, sizeof(ssid))) {
		struct hakios_sta_join request = { .security = HAKIOS_STA_OPEN };
		size_t length = strnlen(ssid, sizeof(ssid));
		size_t pass_len = PE_parse_boot_arg_str("wifi_probe_pass", pass, sizeof(pass)) ?
		    strnlen(pass, sizeof(pass)) : 0;
		if (pass_len >= 8 && pass_len <= 63) {
			request.security = HAKIOS_STA_WPA2_PSK;
			request.passphrase_length = (uint8_t)pass_len;
			memcpy(request.passphrase, pass, pass_len);
		}
		if (length != 0 && length <= sizeof(request.ssid)) {
			request.ssid_length = (uint8_t)length;
			memcpy(request.ssid, ssid, length);
			int error = hakios_sta_ask_join_standing(&request);
			tell("WCN3990: configured %s network join queued (%d)\n",
			    request.security == HAKIOS_STA_WPA2_PSK ? "WPA2-PSK" : "open", error);
			memset(pass, 0, sizeof(pass));
			memset(&request, 0, sizeof(request));
			if (error == 0) {
				return true;
			}
		}
		memset(pass, 0, sizeof(pass));
	}
	const struct hakios_sta_scan all = { 0 };
	int error = hakios_sta_ask_scan(&all);
	if (error != 0) {
		tell("WCN3990: initial Apple80211 cache scan queue returned %d\n", error);
	}
	return true;
}
