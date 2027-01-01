/* WCN3990 legacy STA management frames and WMI transport, following ath10k.
 * Include after wcn3990_scan_wire.h. No transport or association state is owned here. */
enum {
	WCN3990_WMI_MGMT_TX = 0x7008,
	WCN3990_WMI_MGMT_TX_COMPLETE = 0x7006,
	WMI_TAG_MGMT_TX = 422,
	WMI_TAG_MGMT_TX_COMPLETE = 423,
	WCN3990_MGMT_HDR = 24,
	WCN3990_AUTH_LENGTH = WCN3990_MGMT_HDR + 6,
	WCN3990_MGMT_TX_INLINE = 64,
	/* The stock Nabu WLAN driver uses a 36-byte fixed TLV for 0x7008. */
	WCN3990_MGMT_TX_FIXED = 36,
	WCN3990_MGMT_TX_SIZE = 8 + WCN3990_MGMT_TX_FIXED + WCN3990_MGMT_TX_INLINE,
	WCN3990_ASSOC_RSN_MAX = 22,
	WCN3990_ASSOC_HT_LENGTH = 28,
	WCN3990_ASSOC_VHT_LENGTH = 14,
	WCN3990_ASSOC_WMM_LENGTH = 9,
	WCN3990_ASSOC_LENGTH = WCN3990_MGMT_HDR + 4 + 2 + 32 + 4 + 12,
	WCN3990_ASSOC_RSN_LENGTH = WCN3990_ASSOC_LENGTH + WCN3990_ASSOC_RSN_MAX,
	WCN3990_ASSOC_MAX_LENGTH = WCN3990_ASSOC_RSN_LENGTH + WCN3990_ASSOC_HT_LENGTH +
	    WCN3990_ASSOC_VHT_LENGTH + WCN3990_ASSOC_WMM_LENGTH,
};

static inline void
wcn3990_mlme_put16(uint8_t *out, uint16_t value)
{
	out[0] = (uint8_t)value;
	out[1] = (uint8_t)(value >> 8);
}

static inline bool
wcn3990_mlme_addresses(const uint8_t station[6], const uint8_t bssid[6])
{
	return wcn3990_unicast(station) && wcn3990_unicast(bssid) && memcmp(station, bssid, 6) != 0;
}

static inline void
wcn3990_mlme_request(uint8_t *out, uint8_t type, const uint8_t station[6], const uint8_t bssid[6],
    uint16_t sequence)
{
	memset(out, 0, WCN3990_MGMT_HDR);
	out[0] = type;
	memcpy(out + 4, bssid, 6);
	memcpy(out + 10, station, 6);
	memcpy(out + 16, bssid, 6);
	wcn3990_mlme_put16(out + 22, sequence << 4);
}

static inline unsigned
wcn3990_mlme_auth(uint8_t out[WCN3990_AUTH_LENGTH], const uint8_t station[6], const uint8_t bssid[6],
    uint16_t sequence)
{
	if (sequence > 4095 || !wcn3990_mlme_addresses(station, bssid)) {
		return 0;
	}
	wcn3990_mlme_request(out, 0xb0, station, bssid, sequence);
	wcn3990_mlme_put16(out + 24, 0);
	wcn3990_mlme_put16(out + 26, 1);
	wcn3990_mlme_put16(out + 28, 0);
	return WCN3990_AUTH_LENGTH;
}

/* Rates are 500 kbit/s units. Reject any required rate outside the
 * legacy 11a/g capabilities of this path. */
static inline unsigned
wcn3990_mlme_rates(const struct hakios_sta_bss *bss, uint8_t out[12])
{
	static const uint8_t legacy_rates[] = { 2, 4, 11, 22, 12, 18, 24, 36, 48, 72, 96, 108 };
	unsigned count = 0;
	unsigned first = bss->frequency < 3000 ? 0 : 4;
	bool supported = false;
	if (bss->elements_length > sizeof(bss->elements)) {
		return 0;
	}
	for (unsigned off = 0; off < bss->elements_length;) {
		const uint8_t *ie = bss->elements + off;
		if (bss->elements_length - off < 2 || ie[1] > bss->elements_length - off - 2) {
			return 0;
		}
		off += 2 + ie[1];
		if (ie[0] != 1 && ie[0] != 50) {
			continue;
		}
		if (ie[0] == 1) {
			if (supported || ie[1] == 0 || ie[1] > 8) {
				return 0;
			}
			supported = true;
		}
		for (unsigned i = 0; i < ie[1]; i++) {
			uint8_t value = ie[2 + i], rate = value & 0x7f;
			bool usable = false;
			for (unsigned j = first; j < sizeof(legacy_rates); j++) {
				usable |= rate == legacy_rates[j];
			}
			if (!usable) {
				if (value & 0x80) {
					return 0;
				}
				continue;
			}
			unsigned index;
			for (index = 0; index < count && out[index] != rate; index++) {
			}
			if (index == count) {
				out[count++] = rate;
			}
		}
	}
	return supported ? count : 0;
}

static inline unsigned
wcn3990_mlme_assoc_with_phy(uint8_t out[WCN3990_ASSOC_MAX_LENGTH], const uint8_t station[6],
    const struct hakios_sta_bss *bss, uint16_t sequence, uint16_t listen_interval,
    const uint8_t *rsn, unsigned rsn_length, const struct wcn3990_bss_phy *phy, unsigned streams)
{
	uint16_t expect_cap = rsn_length != 0 ? 0x11u : 1u;
	if (sequence > 4095 || listen_interval == 0 || !wcn3990_mlme_addresses(station, bss->bssid) ||
	    bss->ssid_length == 0 || bss->ssid_length > sizeof(bss->ssid) || (bss->capability & 0x13u) != expect_cap ||
	    (rsn_length != 0 && (rsn == NULL || rsn_length > WCN3990_ASSOC_RSN_MAX))) {
		return 0;
	}
	bool known_channel = false;
	for (unsigned i = 0; i < WCN3990_SCAN_CHANNELS; i++) {
		known_channel |= wcn3990_scan_frequencies[i] == bss->frequency;
	}
	if (!known_channel) {
		return 0;
	}
	uint8_t rates[12];
	unsigned count = wcn3990_mlme_rates(bss, rates);
	if (count == 0) {
		return 0;
	}
	wcn3990_mlme_request(out, 0x00, station, bss->bssid, sequence);
	uint16_t capability = 1;
	if (bss->frequency < 3000) {
		capability |= bss->capability & (0x20u | 0x400u);
	}
	wcn3990_mlme_put16(out + 24, capability);
	wcn3990_mlme_put16(out + 26, listen_interval);
	uint8_t *p = out + 28;
	*p++ = 0;
	*p++ = bss->ssid_length;
	memcpy(p, bss->ssid, bss->ssid_length);
	p += bss->ssid_length;
	unsigned basic_length = count < 8 ? count : 8;
	*p++ = 1;
	*p++ = (uint8_t)basic_length;
	memcpy(p, rates, basic_length);
	p += basic_length;
	if (count > basic_length) {
		unsigned extra = count - basic_length;
		*p++ = 50;
		*p++ = (uint8_t)extra;
		memcpy(p, rates + basic_length, extra);
		p += extra;
	}
	if (rsn_length != 0) {
		memcpy(p, rsn, rsn_length);
		p += rsn_length;
	}
	if (phy != NULL && phy->ht) {
		uint8_t nss = streams >= 2 ? 2 : 1;
		memset(p, 0, WCN3990_ASSOC_HT_LENGTH);
		p[0] = 45;
		p[1] = 26;
		uint16_t ht_cap = 0x000cu | 0x0100u | (phy->ht_caps & (0x0001u | 0x0020u));
		if (phy->width >= 40) {
			ht_cap |= 0x0002u | (phy->ht_caps & 0x0040u);
		}
		if (nss >= 2) {
			ht_cap |= 0x0080u;
		}
		wcn3990_mlme_put16(p + 2, ht_cap);
		p[4] = 0x17;
		p[5] = 0xff;
		if (nss >= 2) {
			p[6] = 0xff;
		}
		p += WCN3990_ASSOC_HT_LENGTH;
		if (phy->vht) {
			memset(p, 0, WCN3990_ASSOC_VHT_LENGTH);
			p[0] = 191;
			p[1] = 12;
			uint32_t vht_cap = 0x00000100u | (7u << 23) | (phy->vht_caps & 0x00000010u);
			if (phy->width >= 80) {
				vht_cap |= phy->vht_caps & 0x00000020u;
			}
			if (nss >= 2) {
				vht_cap |= 0x00000080u;
			}
			wcn3990_wmi_put32(p + 2, vht_cap);
			uint16_t mcs_map = nss >= 2 ? 0xfffau : 0xfffeu;
			wcn3990_mlme_put16(p + 6, mcs_map);
			wcn3990_mlme_put16(p + 10, mcs_map);
			p += WCN3990_ASSOC_VHT_LENGTH;
		}
	}
	if (phy != NULL && phy->qos) {
		static const uint8_t wmm_info[WCN3990_ASSOC_WMM_LENGTH] = {
			221, 7, 0x00, 0x50, 0xf2, 0x02, 0x00, 0x01, 0x00,
		};
		memcpy(p, wmm_info, sizeof(wmm_info));
		p += sizeof(wmm_info);
	}
	return (unsigned)(p - out);
}

static inline unsigned
wcn3990_mlme_assoc_with_rsn(uint8_t out[WCN3990_ASSOC_RSN_LENGTH], const uint8_t station[6],
    const struct hakios_sta_bss *bss, uint16_t sequence, uint16_t listen_interval,
    const uint8_t *rsn, unsigned rsn_length)
{
	return wcn3990_mlme_assoc_with_phy(out, station, bss, sequence, listen_interval, rsn, rsn_length, NULL, 1);
}

static inline unsigned
wcn3990_mlme_assoc(uint8_t out[WCN3990_ASSOC_LENGTH], const uint8_t station[6],
    const struct hakios_sta_bss *bss, uint16_t sequence, uint16_t listen_interval)
{
	return wcn3990_mlme_assoc_with_rsn(out, station, bss, sequence, listen_interval, NULL, 0);
}

static inline bool
wcn3990_mlme_reply(const uint8_t *frame, unsigned length, uint8_t subtype, const uint8_t station[6],
    const uint8_t bssid[6])
{
	return length >= WCN3990_MGMT_HDR && wcn3990_mlme_addresses(station, bssid) &&
	       frame[0] == subtype && (frame[1] & 0xc7) == 0 && (frame[22] & 0xf) == 0 &&
	       memcmp(frame + 4, station, 6) == 0 && memcmp(frame + 10, bssid, 6) == 0 &&
	       memcmp(frame + 16, bssid, 6) == 0;
}

static inline bool
wcn3990_mlme_auth_reply(const uint8_t *frame, unsigned length, const uint8_t station[6],
    const uint8_t bssid[6], uint16_t *status)
{
	if (length < WCN3990_AUTH_LENGTH || !wcn3990_mlme_reply(frame, length, 0xb0, station, bssid) ||
	    wcn3990_le16(frame + 24) != 0 || wcn3990_le16(frame + 26) != 2) {
		return false;
	}
	*status = wcn3990_le16(frame + 28);
	return true;
}

static inline bool
wcn3990_mlme_assoc_reply(const uint8_t *frame, unsigned length, const uint8_t station[6],
    const uint8_t bssid[6], uint16_t *status, uint16_t *aid)
{
	if (length < WCN3990_MGMT_HDR + 6 || !wcn3990_mlme_reply(frame, length, 0x10, station, bssid)) {
		return false;
	}
	for (unsigned off = WCN3990_MGMT_HDR + 6; off < length;) {
		if (length - off < 2 || frame[off + 1] > length - off - 2) {
			return false;
		}
		off += 2 + frame[off + 1];
	}
	uint16_t result = wcn3990_le16(frame + 26);
	uint16_t id = wcn3990_le16(frame + 28);
	if (result == 0 && (id < 0xc001 || id > 0xc000 + 2007)) {
		return false;
	}
	*status = result;
	*aid = result == 0 ? id & 0x3fffu : 0;
	return true;
}

/* IOVA refers to the full frame and is retained until TX completion.
 * The WMI byte array is a padded preview, up to 64 bytes. */
static inline unsigned
wcn3990_mlme_tx(uint8_t out[WCN3990_MGMT_TX_SIZE], uint32_t descriptor, uint64_t iova,
    const uint8_t *frame, unsigned length)
{
	if (length < WCN3990_MGMT_HDR || length > 2304 || (frame[0] & 0xf) != 0 ||
	    iova == 0 || iova % 4 != 0 || iova > (UINT64_C(1) << 37) - length) {
		return 0;
	}
	unsigned copied = length < WCN3990_MGMT_TX_INLINE ? length : WCN3990_MGMT_TX_INLINE;
	unsigned padded = (copied + 3) & ~3u;
	unsigned size = 8 + WCN3990_MGMT_TX_FIXED + padded;
	memset(out, 0, size);
	uint8_t *p = wcn3990_put_tlv(out, WMI_TAG_MGMT_TX, WCN3990_MGMT_TX_FIXED);
	wcn3990_wmi_put32(p, WCN3990_SCAN_VDEV);
	wcn3990_wmi_put32(p + 4, descriptor);
	wcn3990_wmi_put32(p + 12, (uint32_t)iova);
	wcn3990_wmi_put32(p + 16, (uint32_t)(iova >> 32));
	wcn3990_wmi_put32(p + 20, length);

	wcn3990_wmi_put32(p + 24, copied);
	p = wcn3990_put_tlv(p + WCN3990_MGMT_TX_FIXED, WMI_ARRAY_BYTE, padded);
	memcpy(p, frame, copied);
	return size;
}

struct wcn3990_mgmt_completion {
	uint32_t status, pdev, ppdu, rate, phy, retries;
	uint64_t tsf;
	bool extended;
};

static inline bool
wcn3990_mlme_tx_complete(const uint8_t *body, unsigned size, uint32_t descriptor,
    struct wcn3990_mgmt_completion *completion)
{
	struct wcn3990_tlv fixed = { 0 };
	if (!wcn3990_scan_tlvs(body, size, WMI_TAG_MGMT_TX_COMPLETE, &fixed, NULL) ||
	    fixed.size < 16 || wcn3990_le32(fixed.data) != descriptor) {
		return false;
	}
	*completion = (struct wcn3990_mgmt_completion){
		.status = wcn3990_le32(fixed.data + 4),
		.pdev = wcn3990_le32(fixed.data + 8),
		.ppdu = wcn3990_le32(fixed.data + 12),
		.extended = fixed.size >= 40,
	};
	if (completion->extended) {
		completion->rate = wcn3990_le32(fixed.data + 20);
		completion->phy = wcn3990_le32(fixed.data + 24);
		completion->retries = wcn3990_le32(fixed.data + 28);
		completion->tsf = (uint64_t)wcn3990_le32(fixed.data + 36) << 32 | wcn3990_le32(fixed.data + 32);
	}
	return true;
}

static inline const uint8_t *
wcn3990_mlme_rx_snr(const uint8_t *body, unsigned size, uint16_t frequency, unsigned *frame_length, uint32_t *snr)
{
	struct wcn3990_tlv header = { 0 }, bytes = { 0 };
	if (!wcn3990_scan_tlvs(body, size, WMI_TAG_MGMT_RX, &header, &bytes) || header.size < 40) {
		return NULL;
	}
	uint32_t channel = wcn3990_le32(header.data);
	uint32_t length = wcn3990_le32(header.data + 16);
	uint32_t flags = wcn3990_le32(header.data + 20);
	uint32_t mhz = channel > 2000 ? channel : channel <= 13 ? 2407 + channel * 5 :
	    channel == 14 ? 2484 : 5000 + channel * 5;
	if (mhz != frequency || (flags & ~0x40u) != 0 || length < WCN3990_MGMT_HDR ||
	    length > bytes.size || (bytes.data[0] & 0xf) != 0) {
		return NULL;
	}
	*frame_length = length;
	if (snr != NULL) {
		*snr = wcn3990_le32(header.data + 4);
	}
	return bytes.data;
}

static inline const uint8_t *
wcn3990_mlme_rx(const uint8_t *body, unsigned size, uint16_t frequency, unsigned *frame_length)
{
	return wcn3990_mlme_rx_snr(body, size, frequency, frame_length, NULL);
}

static inline bool
wcn3990_beacon_rssi(const uint8_t *frame, unsigned length, const uint8_t bssid[6], uint32_t snr, int16_t *rssi)
{
	if (length < 36 || frame[0] != 0x80 || snr > 95 ||
	    memcmp(frame + 10, bssid, 6) != 0 || memcmp(frame + 16, bssid, 6) != 0) {
		return false;
	}
	*rssi = (int16_t)((int)snr - 95);
	return true;
}

struct wcn3990_csa {
	uint16_t frequency;
	uint8_t count;
	bool quiet;
};

static inline bool
wcn3990_csa_ies(const uint8_t *ies, unsigned length, struct wcn3990_csa *csa)
{
	*csa = (struct wcn3990_csa){ 0 };
	while (length >= 2) {
		unsigned id = ies[0], size = ies[1];
		if (size > length - 2) {
			return false;
		}
		if ((id == 37 && size == 3) || (id == 60 && size == 4)) {
			unsigned channel = ies[id == 37 ? 3 : 4];
			unsigned count = ies[id == 37 ? 4 : 5];
			unsigned operating_class = id == 37 ? 0 : ies[3];
			if (ies[2] > 1 || channel == 0) {
				return false;
			}
			unsigned frequency = 5000 + 5 * channel;
			if (id == 60 && (operating_class < 115 || operating_class > 130)) {
				frequency = UINT16_MAX;
			}
			if (csa->frequency != 0 && csa->count != count) {
				return false;
			}
			if (csa->frequency != 0 && csa->frequency != UINT16_MAX && frequency != UINT16_MAX &&
			    csa->frequency != frequency) {
				return false;
			}
			if (csa->frequency != UINT16_MAX) {
				csa->frequency = (uint16_t)frequency;
			}
			csa->count = (uint8_t)count;
			csa->quiet |= ies[2] == 1;
		}
		ies += 2 + size;
		length -= 2 + size;
	}
	return length == 0 && csa->frequency != 0;
}

static inline bool
wcn3990_csa_frame(const uint8_t *frame, unsigned length, const uint8_t station[6],
    const uint8_t bssid[6], struct wcn3990_csa *csa)
{
	if (length < WCN3990_MGMT_HDR || memcmp(frame + 10, bssid, 6) != 0 ||
	    memcmp(frame + 16, bssid, 6) != 0) {
		return false;
	}
	static const uint8_t broadcast[6] = { 255, 255, 255, 255, 255, 255 };
	if (memcmp(frame + 4, broadcast, 6) != 0 && memcmp(frame + 4, station, 6) != 0) {
		return false;
	}
	if (frame[0] == 0x80 && length >= 36) {
		return wcn3990_csa_ies(frame + 36, length - 36, csa);
	}
	if (frame[0] != 0xd0 || length < 26 || (frame[1] & 0x40)) {
		return false;
	}
	if (frame[24] == 0 && frame[25] == 4) {
		return wcn3990_csa_ies(frame + 26, length - 26, csa);
	}
	if (frame[24] == 4 && frame[25] == 4 && length >= 30) {
		const uint8_t ie[] = { 60, 4, frame[26], frame[27], frame[28], frame[29] };
		return wcn3990_csa_ies(ie, sizeof(ie), csa);
	}
	return false;
}

enum { WCN3990_WMI_CSA = 0x1a001, WMI_TAG_CSA_EVENT = 58 };

static inline bool
wcn3990_csa_event(const uint8_t *data, unsigned size, const uint8_t station[6],
    const uint8_t bssid[6], struct wcn3990_csa *csa)
{
	struct wcn3990_tlv fixed = { 0 };
	static const uint8_t broadcast[6] = { 255, 255, 255, 255, 255, 255 };
	if (!wcn3990_scan_tlvs(data, size, WMI_TAG_CSA_EVENT, &fixed, NULL) || fixed.size < 52 ||
	    fixed.data[0] != 0x80 || memcmp(fixed.data + 12, bssid, 6) != 0 ||
	    (memcmp(fixed.data + 4, broadcast, 6) != 0 && memcmp(fixed.data + 4, station, 6) != 0)) {
		return false;
	}
	uint32_t present = wcn3990_le32(fixed.data + 48);
	uint8_t ies[11];
	unsigned length = 0;
	if ((present & 1) && fixed.data[20] == 37 && fixed.data[21] == 3) {
		memcpy(ies, fixed.data + 20, 5);
		length = 5;
	}
	if ((present & 2) && fixed.data[28] == 60 && fixed.data[29] == 4) {
		memcpy(ies + length, fixed.data + 28, 6);
		length += 6;
	}
	return wcn3990_csa_ies(ies, length, csa);
}
