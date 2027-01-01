/* WCN3990 STA VDEV preparation. Included after wcn3990_scan_wire.h. */
enum {
	WCN3990_WMI_SET_BASE_MAC = 0x400d,
	WMI_TAG_SET_BASE_MAC = 172,
	WCN3990_WMI_VDEV_START = 0x5003,
	WCN3990_WMI_VDEV_RESTART = 0x5004,
	WCN3990_WMI_VDEV_UP = 0x5005,
	WCN3990_WMI_VDEV_STOP = 0x5006,
	WCN3990_WMI_VDEV_DOWN = 0x5007,
	WCN3990_WMI_STA_VDEV_SET_PARAM = 0x5008,
	WCN3990_WMI_STA_POWER_SAVE = 0x9001,
	WCN3990_WMI_STA_PS_PARAM = 0x9002,
	WCN3990_WMI_VDEV_START_RESPONSE = 0x5001,
	WCN3990_WMI_VDEV_STOPPED = 0x5002,
	WMI_TAG_VDEV_START_RESPONSE = 40,
	WMI_TAG_VDEV_STOPPED = 41,
	WMI_TAG_VDEV_START_REQUEST = 88,
	WMI_TAG_VDEV_UP = 92,
	WMI_TAG_VDEV_STOP = 93,
	WMI_TAG_VDEV_DOWN = 94,
	WMI_TAG_STA_VDEV_SET_PARAM = 95,
	WMI_TAG_STA_POWER_SAVE = 108,
	WMI_TAG_STA_PS_PARAM = 109,
	WMI_TAG_VDEV_TXRX_STREAMS = 411,
	WCN3990_VDEV_PARAM_LISTEN_INTERVAL = 5,
	WCN3990_STA_PS_PARAM_INACTIVITY_TIME = 3,
	WCN3990_STA_LISTEN_INTERVAL_LIT = 1,
	WCN3990_STA_LISTEN_INTERVAL_DARK = 5,
	WCN3990_STA_PS_INACTIVITY_DARK_MS = 100,
	WCN3990_VDEV_CREATE_LEGACY = 24,
	WCN3990_VDEV_CREATE_FIXED = 36,
	WCN3990_VDEV_CREATE_SIZE = 4 + WCN3990_VDEV_CREATE_FIXED + 4 + 2 * 16,
	/* Nabu's stock driver includes the extended VDEV_START fields. */
	WCN3990_VDEV_START_FIXED = 104,
	WCN3990_VDEV_START_LDPC_RX = 1u << 3,
	WCN3990_VDEV_START_SIZE = 4 + WCN3990_VDEV_START_FIXED + 28 + 4,
	WCN3990_VDEV_UP_SIZE = 40,
	WCN3990_VDEV_STOP_SIZE = 8,
	WCN3990_VDEV_DOWN_SIZE = 8,
	WCN3990_STA_VDEV_SET_PARAM_SIZE = 16,
	WCN3990_STA_POWER_SAVE_SIZE = 12,
	WCN3990_STA_PS_PARAM_SIZE = 16,
};

static inline void
wcn3990_base_mac(uint8_t out[16], const uint8_t address[6])
{
	uint8_t *p = wcn3990_put_tlv(out, WMI_TAG_SET_BASE_MAC, 12);
	wcn3990_wmi_put32(p, 0);
	memcpy(p + 4, address, 6);
	p[10] = p[11] = 0;
}

static inline unsigned
wcn3990_vdev_create_streams(uint8_t out[WCN3990_VDEV_CREATE_SIZE], const uint8_t address[6], bool extended,
    unsigned streams)
{
	if (streams < 1) {
		streams = 1;
	} else if (streams > 2) {
		streams = 2;
	}
	memset(out, 0, WCN3990_VDEV_CREATE_SIZE);
	unsigned fixed = extended ? WCN3990_VDEV_CREATE_FIXED : WCN3990_VDEV_CREATE_LEGACY - 4;
	uint8_t *p = wcn3990_put_tlv(out, WMI_TAG_VDEV_CREATE, fixed);
	wcn3990_wmi_put32(p, WCN3990_SCAN_VDEV);
	wcn3990_wmi_put32(p + 4, 2);
	memcpy(p + 12, address, 6);
	if (!extended) {
		return WCN3990_VDEV_CREATE_LEGACY;
	}

	wcn3990_wmi_put32(p + 20, 2);

	wcn3990_wmi_put32(p + 24, WMI_PDEV_FIRST);
	p = wcn3990_put_tlv(p + fixed, WMI_ARRAY_STRUCT, 32);
	for (unsigned band = 0; band < 2; band++) {
		p = wcn3990_put_tlv(p, WMI_TAG_VDEV_TXRX_STREAMS, 12);
		wcn3990_wmi_put32(p, band);
		wcn3990_wmi_put32(p + 4, streams);
		wcn3990_wmi_put32(p + 8, streams);
		p += 12;
	}
	return WCN3990_VDEV_CREATE_SIZE;
}

static inline unsigned
wcn3990_vdev_create(uint8_t out[WCN3990_VDEV_CREATE_SIZE], const uint8_t address[6], bool extended)
{
	return wcn3990_vdev_create_streams(out, address, extended, 1);
}

static inline bool
wcn3990_join_valid(const struct hakios_sta_join *request)
{
	const uint8_t any_bssid[6] = { 0 };
	return request->ssid_length != 0 && request->ssid_length <= sizeof(request->ssid) &&
	       (memcmp(request->bssid, any_bssid, sizeof(any_bssid)) == 0 || wcn3990_unicast(request->bssid)) &&
	       (request->security == HAKIOS_STA_OPEN || request->security == HAKIOS_STA_WPA2_PSK ||
	        request->security == HAKIOS_STA_WPA2_8021X);
}

/* Select the requested BSSID, or the strongest matching BSS when unspecified.
 * Privacy distinguishes open networks for this probe. Actual WPA2 association
 * will also have to negotiate suites from the cached RSN element. */
static inline const struct hakios_sta_bss *
wcn3990_join_bss(const struct hakios_sta_bss *bss, unsigned count, const struct hakios_sta_join *request)
{
	const struct hakios_sta_bss *best = NULL;
	const uint8_t any_bssid[6] = { 0 };
	bool any = memcmp(request->bssid, any_bssid, sizeof(any_bssid)) == 0;
	if (!wcn3990_join_valid(request)) {
		return NULL;
	}
	for (unsigned i = 0; i < count; i++) {
		const struct hakios_sta_bss *candidate = &bss[i];
		bool privacy = (candidate->capability & 0x10u) != 0;
		if (candidate->ssid_length != request->ssid_length ||
		    memcmp(candidate->ssid, request->ssid, request->ssid_length) != 0 ||
		    (!any && memcmp(candidate->bssid, request->bssid, sizeof(candidate->bssid)) != 0) ||
		    privacy != (request->security != HAKIOS_STA_OPEN)) {
			continue;
		}
		bool dfs = wcn3990_dfs_channel(candidate->frequency);
		if (best == NULL || (dfs == wcn3990_dfs_channel(best->frequency) ?
		    candidate->rssi > best->rssi : !dfs)) {
			best = candidate;
		}
	}
	return best;
}

/* Channel-only probes stay passive. An AUTH probe needs a transmit-capable vdev. */
static inline void
wcn3990_vdev_start_sta_phy(uint8_t out[WCN3990_VDEV_START_SIZE], const struct hakios_sta_bss *bss,
    bool auth, uint32_t domain, bool allow_dfs, const struct wcn3990_bss_phy *phy, unsigned streams)
{
	if (streams < 1) {
		streams = 1;
	} else if (streams > 2) {
		streams = 2;
	}
	auth = auth && (wcn3990_auth_channel(bss->frequency) || (allow_dfs && wcn3990_dfs_channel(bss->frequency)));
	memset(out, 0, WCN3990_VDEV_START_SIZE);
	uint8_t *p = wcn3990_put_tlv(out, WMI_TAG_VDEV_START_REQUEST, WCN3990_VDEV_START_FIXED);
	wcn3990_wmi_put32(p, WCN3990_SCAN_VDEV);
	wcn3990_wmi_put32(p + 8, bss->beacon_interval);
	if (auth) {
		wcn3990_wmi_put32(p + 12, 1);
		wcn3990_wmi_put32(p + 16, WCN3990_VDEV_START_LDPC_RX);

		if (bss->ssid_length <= sizeof(bss->ssid)) {
			wcn3990_wmi_put32(p + 20, bss->ssid_length);
			memcpy(p + 24, bss->ssid, bss->ssid_length);
		}
		wcn3990_wmi_put32(p + 72, streams);
		wcn3990_wmi_put32(p + 76, streams);
		wcn3990_wmi_put32(p + 88, domain);
	}
	wcn3990_wmi_put32(p + 68, !auth);
	uint32_t phymode = bss->frequency < 3000 ? WCN3990_MODE_11G : WCN3990_MODE_11A;
	uint16_t center = bss->frequency;
	if (auth && phy != NULL) {
		phymode = phy->phymode;
		center = phy->center_freq1;
	} else if (auth && wcn3990_bss_ht20(bss)) {
		phymode = bss->frequency < 3000 ? WCN3990_MODE_11NG_HT20 : WCN3990_MODE_11NA_HT20;
	}
	p = wcn3990_channel_phy(p + WCN3990_VDEV_START_FIXED, bss->frequency, center, phymode, auth, !auth, false);
	wcn3990_put_tlv(p, WMI_ARRAY_STRUCT, 0);
}

static inline void
wcn3990_vdev_start_sta(uint8_t out[WCN3990_VDEV_START_SIZE], const struct hakios_sta_bss *bss,
    bool auth, uint32_t domain, bool allow_dfs)
{
	wcn3990_vdev_start_sta_phy(out, bss, auth, domain, allow_dfs, NULL, 1);
}

static inline void
wcn3990_vdev_start(uint8_t out[WCN3990_VDEV_START_SIZE], const struct hakios_sta_bss *bss, bool auth, uint32_t domain)
{
	wcn3990_vdev_start_sta(out, bss, auth, domain, false);
}

static inline void
wcn3990_vdev_up(uint8_t out[WCN3990_VDEV_UP_SIZE], const uint8_t bssid[6], uint16_t aid)
{
	memset(out, 0, WCN3990_VDEV_UP_SIZE);
	uint8_t *p = wcn3990_put_tlv(out, WMI_TAG_VDEV_UP, WCN3990_VDEV_UP_SIZE - 4);
	wcn3990_wmi_put32(p, WCN3990_SCAN_VDEV);
	wcn3990_wmi_put32(p + 4, aid);
	memcpy(p + 8, bssid, 6);
}

static inline void
wcn3990_vdev_stop(uint8_t out[WCN3990_VDEV_STOP_SIZE])
{
	uint8_t *p = wcn3990_put_tlv(out, WMI_TAG_VDEV_STOP, 4);
	wcn3990_wmi_put32(p, WCN3990_SCAN_VDEV);
}

static inline void
wcn3990_vdev_down(uint8_t out[WCN3990_VDEV_DOWN_SIZE])
{
	uint8_t *p = wcn3990_put_tlv(out, WMI_TAG_VDEV_DOWN, 4);
	wcn3990_wmi_put32(p, WCN3990_SCAN_VDEV);
}

static inline void
wcn3990_sta_power_save(uint8_t out[WCN3990_STA_POWER_SAVE_SIZE], bool enabled)
{
	uint8_t *p = wcn3990_put_tlv(out, WMI_TAG_STA_POWER_SAVE, 8);
	wcn3990_wmi_put32(p, WCN3990_SCAN_VDEV);
	wcn3990_wmi_put32(p + 4, enabled);
}

static inline void
wcn3990_sta_vdev_set_param(uint8_t out[WCN3990_STA_VDEV_SET_PARAM_SIZE], uint32_t param_id, uint32_t value)
{
	uint8_t *p = wcn3990_put_tlv(out, WMI_TAG_STA_VDEV_SET_PARAM, 12);
	wcn3990_wmi_put32(p, WCN3990_SCAN_VDEV);
	wcn3990_wmi_put32(p + 4, param_id);
	wcn3990_wmi_put32(p + 8, value);
}

static inline void
wcn3990_sta_ps_param(uint8_t out[WCN3990_STA_PS_PARAM_SIZE], uint32_t param_id, uint32_t value)
{
	uint8_t *p = wcn3990_put_tlv(out, WMI_TAG_STA_PS_PARAM, 12);
	wcn3990_wmi_put32(p, WCN3990_SCAN_VDEV);
	wcn3990_wmi_put32(p + 4, param_id);
	wcn3990_wmi_put32(p + 8, value);
}

struct wcn3990_vdev_radio {
	uint32_t chain_mask, smps, pdev, tx_streams, rx_streams;
	int32_t max_power_dbm;
	bool present;
};

static inline bool
wcn3990_vdev_event_sta(uint32_t id, const uint8_t *p, unsigned size, bool restart, uint32_t *status,
    struct wcn3990_vdev_radio *radio)
{
	bool start = id == WCN3990_WMI_VDEV_START_RESPONSE;
	if (!start && id != WCN3990_WMI_VDEV_STOPPED) {
		return false;
	}
	struct wcn3990_tlv fixed = { 0 };
	unsigned tag = start ? WMI_TAG_VDEV_START_RESPONSE : WMI_TAG_VDEV_STOPPED;
	if (!wcn3990_scan_tlvs(p, size, tag, &fixed, NULL) || fixed.size < (start ? 16u : 4u) ||
	    wcn3990_le32(fixed.data) != WCN3990_SCAN_VDEV) {
		return false;
	}
	if (start && (wcn3990_le32(fixed.data + 4) != 0 || wcn3990_le32(fixed.data + 8) != (unsigned)restart)) {
		return false;
	}
	*status = start ? wcn3990_le32(fixed.data + 12) : 0;
	*radio = (struct wcn3990_vdev_radio){ 0 };
	if (start && fixed.size >= 40) {
		const uint8_t *data = fixed.data;
		*radio = (struct wcn3990_vdev_radio){
			.chain_mask = wcn3990_le32(data + 16), .smps = wcn3990_le32(data + 20),
			.pdev = wcn3990_le32(data + 24), .tx_streams = wcn3990_le32(data + 28),
			.rx_streams = wcn3990_le32(data + 32), .max_power_dbm = (int32_t)wcn3990_le32(data + 36),
			.present = true,
		};
	}
	return true;
}

enum {
	WCN3990_WMI_REQUEST_STATS = 0x16001,
	WCN3990_WMI_UPDATE_STATS = 0x1d004,
	WMI_TAG_PDEV_STATS_EVENT = 70,
	WMI_TAG_REQUEST_STATS = 143,
	WCN3990_REQUEST_PDEV_STATS = 4,
	WCN3990_PDEV_STATS_REQUEST_SIZE = 24,
};

struct wcn3990_tx_counters {
	uint32_t pdev, frames, local_enqueued, local_freed, hw_queued, hw_reaped, illegal_rate;
	uint32_t underrun, aborts, excessive_retries, sw_retry_failure, timeout;
	uint32_t resets, tid_alloc_failure, phy_underrun, txop_overflow;
};

static inline void
wcn3990_pdev_stats_request(uint8_t out[WCN3990_PDEV_STATS_REQUEST_SIZE])
{
	memset(out, 0, WCN3990_PDEV_STATS_REQUEST_SIZE);
	uint8_t *p = wcn3990_put_tlv(out, WMI_TAG_REQUEST_STATS, WCN3990_PDEV_STATS_REQUEST_SIZE - 4);
	wcn3990_wmi_put32(p, WCN3990_REQUEST_PDEV_STATS);
	wcn3990_wmi_put32(p + 16, WMI_PDEV_FIRST);
}

static inline bool
wcn3990_pdev_tx_counters(const uint8_t *body, unsigned size, struct wcn3990_tx_counters *counters)
{
	struct wcn3990_tlv fixed = { 0 }, data = { 0 };
	if (!wcn3990_scan_tlvs(body, size, WMI_TAG_PDEV_STATS_EVENT, &fixed, &data) ||
	    fixed.size < 32 || !(wcn3990_le32(fixed.data) & WCN3990_REQUEST_PDEV_STATS) ||
	    wcn3990_le32(fixed.data + 4) != 1 || data.size < 240) {
		return false;
	}

	const uint8_t *p = data.data;
	*counters = (struct wcn3990_tx_counters){
		.pdev = wcn3990_le32(fixed.data + 28), .frames = wcn3990_le32(p + 4),
		.local_enqueued = wcn3990_le32(p + 48), .local_freed = wcn3990_le32(p + 52),
		.hw_queued = wcn3990_le32(p + 56), .hw_reaped = wcn3990_le32(p + 60),
		.underrun = wcn3990_le32(p + 64), .aborts = wcn3990_le32(p + 72),
		.excessive_retries = wcn3990_le32(p + 80), .sw_retry_failure = wcn3990_le32(p + 96),
		.illegal_rate = wcn3990_le32(p + 100), .timeout = wcn3990_le32(p + 108),
		.resets = wcn3990_le32(p + 112), .tid_alloc_failure = wcn3990_le32(p + 116),
		.phy_underrun = wcn3990_le32(p + 120), .txop_overflow = wcn3990_le32(p + 124),
	};
	return true;
}

static inline bool
wcn3990_vdev_event(uint32_t id, const uint8_t *p, unsigned size, uint32_t *status,
    struct wcn3990_vdev_radio *radio)
{
	return wcn3990_vdev_event_sta(id, p, size, false, status, radio);
}
