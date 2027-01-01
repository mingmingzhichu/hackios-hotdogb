/* WCN3990 WMI-TLV scan ABI. Included after wcn3990_wmi.h. */
enum {
	WCN3990_WMI_START_SCAN = 0x3001, WCN3990_WMI_STOP_SCAN = 0x3002,
	WCN3990_WMI_SCAN_CHAN_LIST = 0x3003, WCN3990_WMI_PDEV_REGDOMAIN = 0x4001, WCN3990_WMI_PDEV_PARAM = 0x4003,
	WCN3990_WMI_VDEV_CREATE = 0x5001,
	WCN3990_WMI_SCAN_EVENT = 0x3001, WCN3990_WMI_TX_PAUSE = 0x4005, WCN3990_WMI_MGMT_RX = 0x7001,
	WCN3990_SCAN_REQUESTOR = 0xa001, WCN3990_SCAN_VDEV = 0,
	WCN3990_SCAN_STARTED = 1, WCN3990_SCAN_COMPLETED = 2,
	WCN3990_SCAN_FOREIGN_CHANNEL = 8, WCN3990_SCAN_START_FAILED = 64,
	WCN3990_SCAN_MAX_MS = 10000,
	WCN3990_SCAN_ADD_CCK_RATES = 0x4, WCN3990_SCAN_ADD_OFDM_RATES = 0x8,
	WCN3990_SCAN_FILTER_PROBE_REQ = 0x20, WCN3990_SCAN_ADD_DS_IE = 0x800,
	WMI_TAG_SCAN_EVENT = 36, WMI_TAG_MGMT_RX = 44, WMI_ARRAY_BYTE = 17,
	WMI_ARRAY_FIXED = 19, WMI_TAG_START_SCAN = 77, WMI_TAG_STOP_SCAN = 78,
	WMI_TAG_SCAN_CHAN_LIST = 79, WMI_TAG_CHANNEL = 80,
	WMI_TAG_PDEV_REGDOMAIN = 81, WMI_TAG_PDEV_PARAM = 82, WMI_TAG_VDEV_CREATE = 86,
	WMI_TAG_TX_PAUSE = 230, WCN3990_PDEV_REGDOMAIN_SIZE = 68,
	WCN3990_MODE_11A = 0, WCN3990_MODE_11G = 1,
	WCN3990_MODE_11NA_HT20 = 4, WCN3990_MODE_11NG_HT20 = 5,
	WCN3990_MODE_11NA_HT40 = 6, WCN3990_MODE_11NG_HT40 = 7,
	WCN3990_MODE_11AC_VHT20 = 8, WCN3990_MODE_11AC_VHT40 = 9, WCN3990_MODE_11AC_VHT80 = 10,
	WCN3990_CHAN_PASSIVE = 1u << 7, WCN3990_CHAN_DFS = 1u << 10, WCN3990_CHAN_ALLOW_HT = 1u << 11,
	WCN3990_CHAN_ALLOW_VHT = 1u << 12,
};

static const uint16_t wcn3990_scan_frequencies[] = {
	2412, 2417, 2422, 2427, 2432, 2437, 2442, 2447, 2452, 2457, 2462, 2467, 2472,
	5180, 5200, 5220, 5240, 5745, 5765, 5785, 5805, 5825,
	5260, 5280, 5300, 5320,
	5500, 5520, 5540, 5560, 5580, 5600, 5620, 5640, 5660, 5680, 5700, 5720,
};

#define WCN3990_LEGACY_CHANNELS 22u
#define WCN3990_SCAN_CHANNELS (sizeof(wcn3990_scan_frequencies) / sizeof(wcn3990_scan_frequencies[0]))
#define WCN3990_CHANNEL_LIST_SIZE (20 + 28 * WCN3990_SCAN_CHANNELS)
#define WCN3990_REG_TX_POWER_DBM 5u
#define WCN3990_SCAN_FIXED_SIZE 100u
#define WCN3990_PROBE_FIXED_SIZE 156u
#define WCN3990_PROBE_CMD_SIZE (4 + WCN3990_PROBE_FIXED_SIZE + 8 + 40 + 12 + 5 * 4)
#define WCN3990_SCAN_CMD_SIZE (4 + WCN3990_SCAN_FIXED_SIZE + 16 + 8 + 4 * WCN3990_SCAN_CHANNELS)

static inline uint8_t *
wcn3990_put_tlv(uint8_t *p, unsigned tag, unsigned size)
{
	wcn3990_wmi_put32(p, tag << 16 | size);
	return p + 4;
}

static inline bool
wcn3990_unicast(const uint8_t mac[6])
{
	return !(mac[0] & 1) && (mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5]) != 0;
}

static inline void
wcn3990_serial_mac(uint8_t mac[6], const uint8_t *serial, unsigned size)
{
	const char domain[] = "nabu-wlan";
	uint64_t hash = 14695981039346656037ull;
	for (unsigned i = 0; i < sizeof(domain); i++) {
		hash = (hash ^ (uint8_t)domain[i]) * 1099511628211ull;
	}
	for (unsigned i = 0; i < size; i++) {
		hash = (hash ^ serial[i]) * 1099511628211ull;
	}
	for (unsigned i = 0; i < 6; i++) {
		mac[i] = (uint8_t)(hash >> (8 * i));
	}
	mac[0] = (mac[0] & 0xfc) | 2;
}

static inline bool
wcn3990_dfs_channel(uint16_t frequency)
{
	return (frequency >= 5260 && frequency <= 5320 && (frequency - 5260) % 20 == 0) ||
	    (frequency >= 5500 && frequency <= 5720 && (frequency - 5500) % 20 == 0);
}

static inline bool
wcn3990_auth_channel(uint16_t frequency)
{
	return (frequency >= 2412 && frequency <= 2462 && (frequency - 2412) % 5 == 0) ||
	    (frequency >= 5180 && frequency <= 5240 && (frequency - 5180) % 20 == 0) ||
	    (frequency >= 5745 && frequency <= 5825 && (frequency - 5745) % 20 == 0);
}

struct wcn3990_bss_phy {
	uint32_t phymode;
	uint32_t vht_caps;
	uint16_t center_freq1;
	uint16_t ht_caps;
	uint16_t vht_rx_mcs_map;
	uint16_t vht_rx_highest;
	uint16_t vht_tx_mcs_map;
	uint16_t vht_tx_highest;
	uint8_t ampdu_factor;
	uint8_t mpdu_density;
	uint8_t ht_mcs[2];
	uint8_t width;
	uint8_t nss;
	bool ht;
	bool vht;
	bool qos;
};

static inline const char *
wcn3990_phymode_name(uint32_t phymode)
{
	switch (phymode) {
	case WCN3990_MODE_11NA_HT20:
	case WCN3990_MODE_11NG_HT20:
		return "HT20";
	case WCN3990_MODE_11NA_HT40:
	case WCN3990_MODE_11NG_HT40:
		return "HT40";
	case WCN3990_MODE_11AC_VHT20:
		return "VHT20";
	case WCN3990_MODE_11AC_VHT40:
		return "VHT40";
	case WCN3990_MODE_11AC_VHT80:
		return "VHT80";
	default:
		return "legacy";
	}
}

static inline bool
wcn3990_channel_same_class(uint16_t freq, bool dfs)
{
	return dfs ? wcn3990_dfs_channel(freq) : wcn3990_auth_channel(freq);
}

static inline void
wcn3990_bss_phy_parse(const struct hakios_sta_bss *bss, unsigned max_nss, struct wcn3990_bss_phy *phy)
{
	memset(phy, 0, sizeof(*phy));
	phy->phymode = bss->frequency < 3000 ? WCN3990_MODE_11G : WCN3990_MODE_11A;
	phy->center_freq1 = bss->frequency;
	phy->width = 20;
	phy->nss = 1;
	if (max_nss < 1) {
		max_nss = 1;
	} else if (max_nss > 2) {
		max_nss = 2;
	}
	bool dfs = wcn3990_dfs_channel(bss->frequency);
	if (!(wcn3990_auth_channel(bss->frequency) || dfs) || bss->elements_length > sizeof(bss->elements)) {
		return;
	}
	bool has_ht_cap = false, has_ht_op = false, has_vht_cap = false, has_vht_op = false, has_wmm = false;
	uint16_t ht_cap_info = 0, vht_rx_mcs = 0, vht_rx_hi = 0, vht_tx_mcs = 0, vht_tx_hi = 0;
	uint32_t vht_cap_info = 0;
	uint8_t ampdu_params = 0, ht_mcs[2] = { 0 }, ht_sec = 0, ht_sta_w = 0, vht_op_w = 0, vht_op_c0 = 0;
	unsigned base = bss->frequency < 3000 ? 2407u : 5000u;
	for (unsigned offset = 0; offset < bss->elements_length;) {
		const uint8_t *ie = bss->elements + offset;
		if (bss->elements_length - offset < 2 || ie[1] > bss->elements_length - offset - 2) {
			return;
		}
		if (ie[0] == 45 && ie[1] == 26) {
			has_ht_cap = true;
			ht_cap_info = wcn3990_le16(ie + 2);
			ampdu_params = ie[4];
			ht_mcs[0] = ie[5];
			ht_mcs[1] = ie[6];
		} else if (ie[0] == 61 && ie[1] == 22 && base + 5u * ie[2] == bss->frequency) {
			has_ht_op = true;
			ht_sec = ie[3] & 3u;
			ht_sta_w = (ie[3] >> 2) & 1u;
		} else if (bss->frequency >= 3000 && ie[0] == 191 && ie[1] == 12) {
			has_vht_cap = true;
			vht_cap_info = wcn3990_le32(ie + 2);
			vht_rx_mcs = wcn3990_le16(ie + 6);
			vht_rx_hi = wcn3990_le16(ie + 8) & 0x1fffu;
			vht_tx_mcs = wcn3990_le16(ie + 10);
			vht_tx_hi = wcn3990_le16(ie + 12) & 0x1fffu;
		} else if (bss->frequency >= 3000 && ie[0] == 192 && ie[1] == 5) {
			has_vht_op = true;
			vht_op_w = ie[2];
			vht_op_c0 = ie[3];
		} else if (ie[0] == 221 && ie[1] >= 7 && ie[2] == 0x00 && ie[3] == 0x50 &&
		    ie[4] == 0xf2 && ie[5] == 0x02) {
			has_wmm = true;
		}
		offset += 2 + ie[1];
	}
	phy->qos = has_wmm;
	if (!has_ht_cap || !has_ht_op) {
		return;
	}
	phy->ht = true;
	phy->ht_caps = ht_cap_info;
	phy->ampdu_factor = ampdu_params & 3u;
	phy->mpdu_density = (ampdu_params >> 2) & 7u;
	phy->ht_mcs[0] = ht_mcs[0];
	phy->ht_mcs[1] = max_nss >= 2 ? ht_mcs[1] : 0;
	phy->nss = (max_nss >= 2 && phy->ht_mcs[1] != 0) ? 2 : 1;
	if (bss->frequency < 3000) {
		phy->phymode = WCN3990_MODE_11NG_HT20;
		return;
	}
	phy->phymode = WCN3990_MODE_11NA_HT20;
	if ((ht_cap_info & 0x0002u) && ht_sta_w && (ht_sec == 1 || ht_sec == 3)) {
		uint16_t sec = ht_sec == 1 ? (uint16_t)(bss->frequency + 20) : (uint16_t)(bss->frequency - 20);
		if (wcn3990_channel_same_class(sec, dfs)) {
			phy->width = 40;
			phy->center_freq1 = ht_sec == 1 ? (uint16_t)(bss->frequency + 10) : (uint16_t)(bss->frequency - 10);
			phy->phymode = WCN3990_MODE_11NA_HT40;
		}
	}
	if (!has_vht_cap || !has_vht_op) {
		return;
	}
	phy->vht = true;
	phy->vht_caps = vht_cap_info;
	phy->vht_rx_mcs_map = vht_rx_mcs;
	phy->vht_rx_highest = vht_rx_hi;
	phy->vht_tx_mcs_map = vht_tx_mcs;
	phy->vht_tx_highest = vht_tx_hi;
	phy->nss = (max_nss >= 2 && ((vht_rx_mcs >> 2) & 3u) != 3u) ? 2 : 1;
	phy->phymode = phy->width == 40 ? WCN3990_MODE_11AC_VHT40 : WCN3990_MODE_11AC_VHT20;
	if (vht_op_w == 1 && vht_op_c0 >= 42) {
		unsigned center = 5000u + 5u * vht_op_c0;
		unsigned diff = center > bss->frequency ? center - bss->frequency : bss->frequency - center;
		if ((diff == 10 || diff == 30) &&
		    wcn3990_channel_same_class((uint16_t)(center - 30), dfs) &&
		    wcn3990_channel_same_class((uint16_t)(center - 10), dfs) &&
		    wcn3990_channel_same_class((uint16_t)(center + 10), dfs) &&
		    wcn3990_channel_same_class((uint16_t)(center + 30), dfs)) {
			phy->width = 80;
			phy->center_freq1 = (uint16_t)center;
			phy->phymode = WCN3990_MODE_11AC_VHT80;
		}
	}
}

static inline bool
wcn3990_bss_ht20(const struct hakios_sta_bss *bss)
{
	struct wcn3990_bss_phy phy;
	wcn3990_bss_phy_parse(bss, 1, &phy);
	return phy.ht;
}

static inline uint8_t *
wcn3990_channel_phy(uint8_t *out, uint16_t frequency, uint16_t center_freq1, uint32_t phymode,
    bool auth, bool passive, bool radar)
{
	uint8_t *p = wcn3990_put_tlv(out, WMI_TAG_CHANNEL, 24);
	wcn3990_wmi_put32(p, frequency);
	wcn3990_wmi_put32(p + 4, auth && center_freq1 != 0 ? center_freq1 : frequency);
	uint32_t mode = frequency < 3000 ? WCN3990_MODE_11G : WCN3990_MODE_11A;
	if (auth && phymode >= WCN3990_MODE_11NA_HT20) {
		mode = phymode | WCN3990_CHAN_ALLOW_HT;
		if (phymode >= WCN3990_MODE_11AC_VHT20) {
			mode |= WCN3990_CHAN_ALLOW_VHT;
		}
	}
	if (radar) {
		mode |= WCN3990_CHAN_DFS;
	}
	wcn3990_wmi_put32(p + 12, mode | (passive ? WCN3990_CHAN_PASSIVE : 0));
	if (auth) {
		p[17] = p[18] = p[21] = WCN3990_REG_TX_POWER_DBM;
	}
	return p + 24;
}

static inline uint8_t *
wcn3990_channel(uint8_t *out, uint16_t frequency, bool auth, bool ht20, bool passive, bool radar)
{
	uint32_t phymode = frequency < 3000 ? (ht20 ? WCN3990_MODE_11NG_HT20 : WCN3990_MODE_11G) :
	    (ht20 ? WCN3990_MODE_11NA_HT20 : WCN3990_MODE_11A);
	return wcn3990_channel_phy(out, frequency, frequency, phymode, auth, passive, radar);
}

/* ath maps the observed country-coded EEPROM value to APL1_WORLD. */
static inline bool
wcn3990_auth_regdomain(uint8_t out[WCN3990_PDEV_REGDOMAIN_SIZE], uint32_t eeprom_rd)
{
	if (eeprom_rd != 0x809cu) {
		return false;
	}

	memset(out, 0, WCN3990_PDEV_REGDOMAIN_SIZE);
	uint8_t *p = wcn3990_put_tlv(out, WMI_TAG_PDEV_REGDOMAIN, WCN3990_PDEV_REGDOMAIN_SIZE - 4);
	wcn3990_wmi_put32(p, 0);
	wcn3990_wmi_put32(p + 4, 0x52);
	wcn3990_wmi_put32(p + 8, 0x52);
	wcn3990_wmi_put32(p + 12, 0x52);
	wcn3990_wmi_put32(p + 16, 0x30);
	wcn3990_wmi_put32(p + 20, 0x10);
	return true;
}

static inline unsigned
wcn3990_make_channel_list_phy(uint8_t out[WCN3990_CHANNEL_LIST_SIZE], const uint16_t *frequencies,
    unsigned count, uint16_t auth_frequency, uint16_t center_freq1, uint32_t phymode)
{
	if (count == 0 || count > WCN3990_SCAN_CHANNELS) {
		return 0;
	}
	unsigned size = 20 + count * 28;
	memset(out, 0, size);
	uint8_t *p = wcn3990_put_tlv(out, WMI_TAG_SCAN_CHAN_LIST, 12);
	wcn3990_wmi_put32(p, count);
	p = wcn3990_put_tlv(p + 12, WMI_ARRAY_STRUCT, count * 28);
	for (unsigned i = 0; i < count; i++) {
		uint16_t frequency = frequencies[i];
		bool dfs = wcn3990_dfs_channel(frequency);
		bool selected = frequency == auth_frequency && (dfs || wcn3990_auth_channel(frequency));
		uint32_t mode = selected ? phymode : (frequency < 3000 ? WCN3990_MODE_11G : WCN3990_MODE_11A);
		uint16_t center = selected ? center_freq1 : frequency;
		p = wcn3990_channel_phy(p, frequency, center, mode, selected, dfs || !selected, dfs);
	}
	return size;
}

static inline unsigned
wcn3990_make_channel_list(uint8_t out[WCN3990_CHANNEL_LIST_SIZE], const uint16_t *frequencies,
    unsigned count, uint16_t auth_frequency, bool ht20)
{
	uint32_t phymode = auth_frequency < 3000 ? (ht20 ? WCN3990_MODE_11NG_HT20 : WCN3990_MODE_11G) :
	    (ht20 ? WCN3990_MODE_11NA_HT20 : WCN3990_MODE_11A);
	return wcn3990_make_channel_list_phy(out, frequencies, count, auth_frequency, auth_frequency, phymode);
}

static inline void
wcn3990_channel_list(uint8_t out[WCN3990_CHANNEL_LIST_SIZE], uint16_t auth_frequency, bool ht20)
{
	wcn3990_make_channel_list(out, wcn3990_scan_frequencies, WCN3990_LEGACY_CHANNELS, auth_frequency, ht20);
}

static inline unsigned
wcn3990_start_scan(uint8_t out[WCN3990_SCAN_CMD_SIZE], unsigned id,
    const uint16_t *frequencies, unsigned count, unsigned dwell)
{
	if (count == 0 || count > WCN3990_SCAN_CHANNELS) {
		return 0;
	}

	const uint32_t config[] = {
		id, WCN3990_SCAN_REQUESTOR, WCN3990_SCAN_VDEV, 1,
		WCN3990_SCAN_STARTED | WCN3990_SCAN_COMPLETED | WCN3990_SCAN_FOREIGN_CHANNEL | WCN3990_SCAN_START_FAILED,
		dwell, dwell, 50, 500, 0, 0, 0, WCN3990_SCAN_MAX_MS, 0,
		0x21,
		0, count, 1, 0, 0, 0,
	};
	_Static_assert(sizeof(config) + 16 == WCN3990_SCAN_FIXED_SIZE, "scan fixed layout");
	memset(out, 0, WCN3990_SCAN_CMD_SIZE);
	uint8_t *p = wcn3990_put_tlv(out, WMI_TAG_START_SCAN, WCN3990_SCAN_FIXED_SIZE);
	for (unsigned i = 0; i < sizeof(config) / sizeof(config[0]); i++) {
		wcn3990_wmi_put32(p + 4 * i, config[i]);
	}
	p = wcn3990_put_tlv(p + WCN3990_SCAN_FIXED_SIZE, WMI_ARRAY_UINT32, count * 4);
	for (unsigned i = 0; i < count; i++, p += 4) {
		wcn3990_wmi_put32(p, frequencies[i]);
	}
	p = wcn3990_put_tlv(p, WMI_ARRAY_FIXED, 0);
	p = wcn3990_put_tlv(p, WMI_ARRAY_FIXED, 8);
	memset(p, 0xff, 6);
	p = wcn3990_put_tlv(p + 8, WMI_ARRAY_BYTE, 0);
	return (unsigned)(p - out);
}

/* One directed probe scan on a previously observed, transmit-capable channel. */
static inline unsigned
wcn3990_start_probe(uint8_t out[WCN3990_PROBE_CMD_SIZE], unsigned id, const struct hakios_sta_bss *target)
{
	if (!wcn3990_auth_channel(target->frequency) || target->ssid_length == 0 ||
	    target->ssid_length > sizeof(target->ssid)) {
		return 0;
	}
	memset(out, 0, WCN3990_PROBE_CMD_SIZE);
	uint32_t ctrl = WCN3990_SCAN_FILTER_PROBE_REQ | WCN3990_SCAN_ADD_OFDM_RATES;
	if (target->frequency < 3000) {
		ctrl |= WCN3990_SCAN_ADD_CCK_RATES | WCN3990_SCAN_ADD_DS_IE;
	}
	const uint32_t config[] = {
		id, WCN3990_SCAN_REQUESTOR, WCN3990_SCAN_VDEV, 1,
		WCN3990_SCAN_STARTED | WCN3990_SCAN_COMPLETED | WCN3990_SCAN_FOREIGN_CHANNEL | WCN3990_SCAN_START_FAILED,
		110, 110, 50, 500, 20, 20, 0, WCN3990_SCAN_MAX_MS, 0,
		ctrl,
		0, 1, 1, 1, 0, 2,
	};
	uint8_t *p = wcn3990_put_tlv(out, WMI_TAG_START_SCAN, WCN3990_PROBE_FIXED_SIZE);
	for (unsigned i = 0; i < sizeof(config) / sizeof(config[0]); i++) {
		wcn3990_wmi_put32(p + 4 * i, config[i]);
	}
	p = wcn3990_put_tlv(p + WCN3990_PROBE_FIXED_SIZE, WMI_ARRAY_UINT32, 4);
	wcn3990_wmi_put32(p, target->frequency);
	p = wcn3990_put_tlv(p + 4, WMI_ARRAY_FIXED, 36);
	wcn3990_wmi_put32(p, target->ssid_length);
	memcpy(p + 4, target->ssid, target->ssid_length);
	p = wcn3990_put_tlv(p + 36, WMI_ARRAY_FIXED, 8);
	memset(p, 0xff, 6);
	p = wcn3990_put_tlv(p + 8, WMI_ARRAY_BYTE, 0);
	p = wcn3990_put_tlv(p, WMI_ARRAY_STRUCT, 0);
	p = wcn3990_put_tlv(p, WMI_ARRAY_BYTE, 0);
	p = wcn3990_put_tlv(p, WMI_ARRAY_FIXED, 0);
	p = wcn3990_put_tlv(p, WMI_ARRAY_FIXED, 0);
	return (unsigned)(p - out);
}

struct wcn3990_tlv {
	const uint8_t *data;
	unsigned size;
};

/* Find up to two TLVs while validating the complete stream. */
static inline bool
wcn3990_scan_tlvs(const uint8_t *p, unsigned size, unsigned fixed_tag, struct wcn3990_tlv *fixed,
    struct wcn3990_tlv *bytes)
{
	while (size >= 4) {
		unsigned length = wcn3990_le16(p), tag = wcn3990_le16(p + 2);
		if (length > size - 4) {
			return false;
		}
		struct wcn3990_tlv *out = tag == fixed_tag ? fixed : tag == WMI_ARRAY_BYTE ? bytes : NULL;
		if (out != NULL) {
			if (out->data != NULL) {
				return false;
			}
			*out = (struct wcn3990_tlv){ p + 4, length };
		}
		p += 4 + length;
		size -= 4 + length;
	}
	return size == 0 && fixed->data != NULL && (bytes == NULL || bytes->data != NULL);
}

static inline bool
wcn3990_country_code(const char cc[3])
{
	return cc[0] >= 'A' && cc[0] <= 'Z' && cc[1] >= 'A' && cc[1] <= 'Z' && cc[2] == '\0';
}

static inline bool
wcn3990_bss_country(const struct hakios_sta_bss *bss, char cc[3])
{
	if (!wcn3990_dfs_channel(bss->frequency) || bss->elements_length > sizeof(bss->elements)) {
		return false;
	}
	unsigned channel = (bss->frequency - 5000) / 5;
	bool found = false, covered = false;
	for (unsigned offset = 0; offset < bss->elements_length;) {
		const uint8_t *ie = bss->elements + offset;
		if (bss->elements_length - offset < 2 || ie[1] > bss->elements_length - offset - 2) {
			return false;
		}
		if (ie[0] == 7) {
			unsigned length = ie[1];
			if (found || length < 6 || length % 2 != 0 ||
			    (length % 3 != 0 && (length % 3 != 1 || ie[1 + length] != 0))) {
				return false;
			}
			found = true;
			cc[0] = (char)ie[2];
			cc[1] = (char)ie[3];
			cc[2] = '\0';
			for (unsigned i = 3; i + 3 <= length; i += 3) {
				const uint8_t *triplet = ie + 2 + i;
				unsigned first = triplet[0];
				if (first >= 36 && first < 201 && first <= channel &&
				    (channel - first) % 4 == 0 && (channel - first) / 4 < triplet[1] &&
				    (int8_t)triplet[2] >= (int)WCN3990_REG_TX_POWER_DBM) {
					covered = true;
				}
			}
		}
		offset += 2 + ie[1];
	}
	return covered && wcn3990_country_code(cc);
}

enum {
	WCN3990_WMI_SET_COUNTRY = 0x3a001, WCN3990_WMI_COUNTRY_RULES = 0x3a001,
	WMI_TAG_SET_COUNTRY = 607, WMI_TAG_REG_RULE = 608, WMI_TAG_COUNTRY_RULES = 609,
};

static inline void
wcn3990_set_country(uint8_t out[12], const char cc[3])
{
	uint8_t *p = wcn3990_put_tlv(out, WMI_TAG_SET_COUNTRY, 8);
	wcn3990_wmi_put32(p, 1);
	wcn3990_wmi_put32(p + 4, (uint8_t)cc[0] | (uint32_t)(uint8_t)cc[1] << 8);
}

static inline bool
wcn3990_country_allows_sta(const uint8_t *p, unsigned size, const char cc[3], uint16_t freq,
    bool dfs_sta, bool indoor)
{
	bool dfs = wcn3990_dfs_channel(freq);
	if (!(wcn3990_auth_channel(freq) || (dfs_sta && dfs)) || !wcn3990_country_code(cc) || size < 64 ||
	    wcn3990_le16(p + 2) != WMI_TAG_COUNTRY_RULES) {
		return false;
	}
	unsigned fixed = wcn3990_le16(p);
	if (fixed < 56 || fixed > size - 8 || wcn3990_le32(p + 4) != 0 ||
	    wcn3990_le32(p + 8) != 0 || wcn3990_le32(p + 16) == 0 || memcmp(p + 12, cc, 2) != 0) {
		return false;
	}
	if (dfs && (wcn3990_le32(p + 28) == 0 || wcn3990_le32(p + 28) > 5)) {
		return false;
	}
	if (dfs_sta && freq >= 3000 && (wcn3990_le32(p + 32) & 1u ||
	    wcn3990_le32(p + 44) > 20 || wcn3990_le32(p + 48) < 20)) {
		return false;
	}
	const unsigned no_ir = 1u << 1, radar = 1u << 3, indoor_only = 1u << 9;
	const unsigned width_limits = (1u << 4) | (1u << 7) | (1u << 8) | (1u << 12);
	unsigned permitted = dfs_sta ? width_limits : 0;
	permitted |= (dfs ? no_ir | radar : 0u) | (indoor ? indoor_only : 0u);
	unsigned rules_2g = wcn3990_le32(p + 52), rules_5g = wcn3990_le32(p + 56);
	p += 4 + fixed;
	size -= 4 + fixed;
	unsigned bytes = wcn3990_le16(p);
	if (wcn3990_le16(p + 2) != WMI_ARRAY_STRUCT || bytes != size - 4 || bytes % 16 != 0 ||
	    rules_2g > bytes / 16 || rules_5g != bytes / 16 - rules_2g) {
		return false;
	}
	bool allowed = false;
	unsigned start = freq < 3000 ? 0u : rules_2g;
	unsigned end = freq < 3000 ? rules_2g : rules_2g + rules_5g;
	for (unsigned i = 0; i < rules_2g + rules_5g; ++i) {
		const uint8_t *rule = p + 4 + i * 16;
		if (wcn3990_le32(rule) != ((uint32_t)WMI_TAG_REG_RULE << 16 | 12)) {
			return false;
		}
		if (i < start || i >= end) {
			continue;
		}
		if (wcn3990_le16(rule + 4) <= freq - 10 && wcn3990_le16(rule + 6) >= freq + 10) {
			unsigned flags = wcn3990_le16(rule + 12);
			if (wcn3990_le16(rule + 8) < 20 || (int8_t)rule[10] < (int)WCN3990_REG_TX_POWER_DBM ||
			    (flags & ~permitted) != 0 || (dfs && !(flags & radar))) {
				return false;
			}
			allowed = true;
		}
	}
	return allowed;
}

static inline bool
wcn3990_country_allows(const uint8_t *p, unsigned size, const char cc[3], uint16_t freq)
{
	return wcn3990_country_allows_sta(p, size, cc, freq, false, false);
}

static inline bool
wcn3990_probe_reply(const uint8_t *p, unsigned size, const uint8_t station[6], const uint8_t bssid[6])
{
	struct wcn3990_tlv header = { 0 }, bytes = { 0 };
	if (!wcn3990_scan_tlvs(p, size, WMI_TAG_MGMT_RX, &header, &bytes) || header.size < 40) {
		return false;
	}
	uint32_t length = wcn3990_le32(header.data + 16);
	const uint8_t *frame = bytes.data;
	return length >= 36 && length <= bytes.size && (wcn3990_le32(header.data + 20) & ~0x40u) == 0 &&
	    frame[0] == 0x50 && memcmp(frame + 4, station, 6) == 0 && memcmp(frame + 10, bssid, 6) == 0 &&
	    memcmp(frame + 16, bssid, 6) == 0;
}

static inline bool
wcn3990_scan_bss(const uint8_t *p, unsigned size, struct hakios_sta_bss *bss)
{
	struct wcn3990_tlv header = { 0 }, bytes = { 0 };
	if (!wcn3990_scan_tlvs(p, size, WMI_TAG_MGMT_RX, &header, &bytes) || header.size < 40) {
		return false;
	}
	uint32_t channel = wcn3990_le32(header.data), snr = wcn3990_le32(header.data + 4);
	uint32_t length = wcn3990_le32(header.data + 16), status = wcn3990_le32(header.data + 20);
	const uint8_t *frame = bytes.data;
	if ((status & ~0x40u) != 0 || length < 36 || length > bytes.size || snr > 95 ||
	    (frame[0] != 0x80 && frame[0] != 0x50) || !wcn3990_unicast(frame + 16)) {
		return false;
	}

	unsigned frequency = channel > 2000 ? channel : channel <= 13 ? 2407 + channel * 5 :
	    channel == 14 ? 2484 : 5000 + channel * 5;
	bool supported = false;
	for (unsigned i = 0; i < WCN3990_SCAN_CHANNELS; i++) {
		supported |= frequency == wcn3990_scan_frequencies[i];
	}
	if (!supported || (wcn3990_dfs_channel((uint16_t)frequency) &&
	    (frame[0] != 0x80 || memcmp(frame + 10, frame + 16, 6) != 0))) {
		return false;
	}
	memset(bss, 0, sizeof(*bss));
	memcpy(bss->bssid, frame + 16, 6);
	bss->frequency = (uint16_t)frequency;
	bss->rssi = (int16_t)((int)snr - 95);
	bss->beacon_interval = wcn3990_le16(frame + 32);
	bss->capability = wcn3990_le16(frame + 34);
	bool ssid = false;
	unsigned ds_channel = 0, ht_channel = 0;
	for (unsigned off = 36; off < length;) {
		if (length - off < 2 || frame[off + 1] > length - off - 2) {
			return false;
		}
		const uint8_t *ie = frame + off;
		unsigned n = ie[1];
		if (ie[0] == 0) {
			if (ssid || n > sizeof(bss->ssid)) {
				return false;
			}
			ssid = true;
			bss->ssid_length = (uint8_t)n;
			memcpy(bss->ssid, ie + 2, n);
		} else if (ie[0] == 3 && n == 1 && ie[2] >= 1 && ie[2] <= 13) {
			ds_channel = ie[2];
		} else if (ie[0] == 61 && n == 22 && ie[2] >= 1 && ie[2] <= 13) {
			ht_channel = ie[2];
		}
		if (bss->elements_length == off - 36 && n + 2 <= sizeof(bss->elements) - bss->elements_length) {
			memcpy(bss->elements + bss->elements_length, ie, n + 2);
			bss->elements_length += (uint16_t)(n + 2);
		}
		off += n + 2;
	}

	unsigned primary = ds_channel != 0 ? ds_channel : ht_channel;
	if (frequency < 3000 && primary != 0) {
		bss->frequency = (uint16_t)(2407 + primary * 5);
	}
	return ssid;
}
