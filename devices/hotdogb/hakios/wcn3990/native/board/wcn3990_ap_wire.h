#ifndef WCN3990_AP_WIRE_H
#define WCN3990_AP_WIRE_H

enum {
	WCN3990_AP_VDEV = 1u,
	WCN3990_WMI_VDEV_TYPE_AP = 1u,
	WCN3990_WMI_VDEV_DELETE = 0x5002u,
	WCN3990_WMI_VDEV_SET_PARAM = 0x5008u,
	WCN3990_WMI_BCN_TMPL = 0x7003u,
	WCN3990_WMI_PRB_TMPL = 0x7007u,
	WCN3990_WMI_BCN_TX_STATUS = 0x7004u,
	WCN3990_WMI_PEER_KICKOUT = 0x6001u,
	WMI_TAG_BCN_TX_STATUS = 222u,
	WMI_TAG_PEER_KICKOUT = 43u,
	WMI_TAG_VDEV_DELETE = 87u,
	WMI_TAG_VDEV_SET_PARAM = 95u,
	WMI_TAG_BCN_TMPL = 103u,
	WMI_TAG_PRB_TMPL = 104u,
	WMI_TAG_BCN_PRB_INFO = 105u,
	WCN3990_VDEV_DELETE_SIZE = 8u,
	WCN3990_VDEV_SET_PARAM_SIZE = 16u,
	WCN3990_AP_MAX_CLIENTS = 8u,
	WCN3990_AP_BEACON_MAX = 320u,
	WCN3990_AP_BCN_TMPL_FIXED = 24u,
	WCN3990_AP_TMPL_CMD_MAX = 4u + WCN3990_AP_BCN_TMPL_FIXED + 4u + 8u + 4u + WCN3990_AP_BEACON_MAX,
	WCN3990_AP_ASSOC_RESP_MAX = 160u,
	WCN3990_AP_DEAUTH_LENGTH = 26u,
	WCN3990_AP_EAPOL_M1_LENGTH = 14u + 4u + 95u,
	WCN3990_AP_EAPOL_M3_MAX = 14u + 4u + 95u + 96u,
};

enum {
	WCN3990_AP_RX_QUEUE = 16u,
	WCN3990_AP_RX_MAX = 2048u,
};

struct wcn3990_ap_rx_entry {
	unsigned length;
	bool eapol;
	uint8_t frame[WCN3990_AP_RX_MAX];
};

struct wcn3990_ap_rx_queue {
	unsigned head, count;
	struct wcn3990_ap_rx_entry entries[WCN3990_AP_RX_QUEUE];
};

static inline bool
wcn3990_ap_rx_enqueue(struct wcn3990_ap_rx_queue *q, const uint8_t *frame, unsigned length, bool eapol)
{
	if (length > (eapol ? WCN3990_EAPOL_MAX : WCN3990_AP_RX_MAX) || q->count == WCN3990_AP_RX_QUEUE) {
		return false;
	}
	unsigned tail = (q->head + q->count) % WCN3990_AP_RX_QUEUE;
	q->entries[tail].length = length;
	q->entries[tail].eapol = eapol;
	memcpy(q->entries[tail].frame, frame, length);
	q->count++;
	return true;
}

static inline bool
wcn3990_ap_rx_dequeue(struct wcn3990_ap_rx_queue *q, struct wcn3990_ap_rx_entry *entry)
{
	if (q->count == 0u) {
		return false;
	}
	const struct wcn3990_ap_rx_entry *src = &q->entries[q->head];
	entry->length = src->length;
	entry->eapol = src->eapol;
	memcpy(entry->frame, src->frame, src->length);
	q->head = (q->head + 1u) % WCN3990_AP_RX_QUEUE;
	q->count--;
	return true;
}

struct wcn3990_ap_assoc_req {
	uint8_t sta_mac[6];
	bool reassoc;
	uint16_t capability;
	uint8_t rates[12];
	unsigned rate_count;
	bool has_rsn;
	bool qos;
	bool ht;
	uint16_t ht_caps;
};

static inline void
wcn3990_ap_mac_from_sta(uint8_t ap_mac[6], const uint8_t sta_mac[6])
{
	memcpy(ap_mac, sta_mac, 6);
	ap_mac[0] = (uint8_t)((ap_mac[0] | 0x02u) & ~0x01u);
	if (memcmp(ap_mac, sta_mac, 6) == 0) {
		ap_mac[5] ^= 0x01u;
	}
}

static inline void
wcn3990_ap_rsn_ie(uint8_t out[WCN3990_RSN_IE_LENGTH])
{
	static const uint8_t rsn[WCN3990_RSN_IE_LENGTH] = {
		0x30u, 20u,
		0x01u, 0x00u,
		0x00u, 0x0fu, 0xacu, 0x04u,
		0x01u, 0x00u,
		0x00u, 0x0fu, 0xacu, 0x04u,
		0x01u, 0x00u,
		0x00u, 0x0fu, 0xacu, 0x02u,
		0x0cu, 0x00u,
	};
	memcpy(out, rsn, sizeof(rsn));
}

static inline unsigned
wcn3990_ap_vdev_create(uint8_t out[WCN3990_VDEV_CREATE_SIZE], const uint8_t address[6], bool extended,
    unsigned streams)
{
	if (streams < 1u) {
		streams = 1u;
	} else if (streams > 2u) {
		streams = 2u;
	}
	memset(out, 0, WCN3990_VDEV_CREATE_SIZE);
	unsigned fixed = extended ? WCN3990_VDEV_CREATE_FIXED : WCN3990_VDEV_CREATE_LEGACY - 4u;
	uint8_t *p = wcn3990_put_tlv(out, WMI_TAG_VDEV_CREATE, fixed);
	wcn3990_wmi_put32(p, WCN3990_AP_VDEV);
	wcn3990_wmi_put32(p + 4, WCN3990_WMI_VDEV_TYPE_AP);
	memcpy(p + 12, address, 6);
	if (!extended) {
		return WCN3990_VDEV_CREATE_LEGACY;
	}
	wcn3990_wmi_put32(p + 20, 2u);
	wcn3990_wmi_put32(p + 24, WMI_PDEV_FIRST);
	p = wcn3990_put_tlv(p + fixed, WMI_ARRAY_STRUCT, 32u);
	for (unsigned band = 0; band < 2u; band++) {
		p = wcn3990_put_tlv(p, WMI_TAG_VDEV_TXRX_STREAMS, 12u);
		wcn3990_wmi_put32(p, band);
		wcn3990_wmi_put32(p + 4, streams);
		wcn3990_wmi_put32(p + 8, streams);
		p += 12u;
	}
	return WCN3990_VDEV_CREATE_SIZE;
}

static inline void
wcn3990_ap_vdev_delete(uint8_t out[WCN3990_VDEV_DELETE_SIZE])
{
	uint8_t *p = wcn3990_put_tlv(out, WMI_TAG_VDEV_DELETE, 4u);
	wcn3990_wmi_put32(p, WCN3990_AP_VDEV);
}

static inline void
wcn3990_ap_vdev_set_param(uint8_t out[WCN3990_VDEV_SET_PARAM_SIZE], uint32_t param_id, uint32_t value)
{
	uint8_t *p = wcn3990_put_tlv(out, WMI_TAG_VDEV_SET_PARAM, 12u);
	wcn3990_wmi_put32(p, WCN3990_AP_VDEV);
	wcn3990_wmi_put32(p + 4, param_id);
	wcn3990_wmi_put32(p + 8, value);
}

static inline void
wcn3990_ap_vdev_start(uint8_t out[WCN3990_VDEV_START_SIZE], const uint8_t *ssid, unsigned ssid_len,
    uint16_t frequency, uint16_t center, uint32_t phymode, uint32_t domain, unsigned streams)
{
	if (streams < 1u) {
		streams = 1u;
	} else if (streams > 2u) {
		streams = 2u;
	}
	if (ssid_len > 32u) {
		ssid_len = 32u;
	}
	memset(out, 0, WCN3990_VDEV_START_SIZE);
	uint8_t *p = wcn3990_put_tlv(out, WMI_TAG_VDEV_START_REQUEST, WCN3990_VDEV_START_FIXED);
	wcn3990_wmi_put32(p, WCN3990_AP_VDEV);
	wcn3990_wmi_put32(p + 8, 100u);
	wcn3990_wmi_put32(p + 12, 2u);
	wcn3990_wmi_put32(p + 16, WCN3990_VDEV_START_LDPC_RX);
	wcn3990_wmi_put32(p + 20, ssid_len);
	if (ssid != NULL && ssid_len != 0u) {
		memcpy(p + 24, ssid, ssid_len);
	}
	wcn3990_wmi_put32(p + 68, 0u);
	wcn3990_wmi_put32(p + 72, streams);
	wcn3990_wmi_put32(p + 76, streams);
	wcn3990_wmi_put32(p + 88, domain);
	p = wcn3990_channel_phy(p + WCN3990_VDEV_START_FIXED, frequency, center, phymode, true, false, false);
	wcn3990_put_tlv(p, WMI_ARRAY_STRUCT, 0u);
}

static inline void
wcn3990_ap_vdev_up(uint8_t out[WCN3990_VDEV_UP_SIZE], const uint8_t bssid[6])
{
	memset(out, 0, WCN3990_VDEV_UP_SIZE);
	uint8_t *p = wcn3990_put_tlv(out, WMI_TAG_VDEV_UP, WCN3990_VDEV_UP_SIZE - 4u);
	wcn3990_wmi_put32(p, WCN3990_AP_VDEV);
	wcn3990_wmi_put32(p + 4, 0u);
	memcpy(p + 8, bssid, 6);
}

static inline void
wcn3990_ap_vdev_stop(uint8_t out[WCN3990_VDEV_STOP_SIZE])
{
	uint8_t *p = wcn3990_put_tlv(out, WMI_TAG_VDEV_STOP, 4u);
	wcn3990_wmi_put32(p, WCN3990_AP_VDEV);
}

static inline void
wcn3990_ap_vdev_down(uint8_t out[WCN3990_VDEV_DOWN_SIZE])
{
	uint8_t *p = wcn3990_put_tlv(out, WMI_TAG_VDEV_DOWN, 4u);
	wcn3990_wmi_put32(p, WCN3990_AP_VDEV);
}

static inline void
wcn3990_ap_peer_create(uint8_t out[WCN3990_PEER_CREATE_SIZE], const uint8_t mac[6])
{
	uint8_t *p = wcn3990_put_tlv(out, WMI_TAG_PEER_CREATE, WCN3990_PEER_CREATE_SIZE - 4u);
	memset(p, 0, WCN3990_PEER_CREATE_SIZE - 4u);
	wcn3990_wmi_put32(p, WCN3990_AP_VDEV);
	memcpy(p + 4, mac, 6);
}

static inline void
wcn3990_ap_peer_delete(uint8_t out[WCN3990_PEER_DELETE_SIZE], const uint8_t mac[6])
{
	uint8_t *p = wcn3990_put_tlv(out, WMI_TAG_PEER_DELETE, WCN3990_PEER_DELETE_SIZE - 4u);
	memset(p, 0, WCN3990_PEER_DELETE_SIZE - 4u);
	wcn3990_wmi_put32(p, WCN3990_AP_VDEV);
	memcpy(p + 4, mac, 6);
}

static inline unsigned
wcn3990_ap_peer_assoc(uint8_t out[WCN3990_PEER_ASSOC_SIZE], const uint8_t mac[6], uint16_t aid,
    uint16_t capability, const uint8_t *rates, unsigned count, uint32_t peer_flags, uint16_t frequency,
    bool qos, bool ht, uint16_t ht_caps)
{
	if (!wcn3990_unicast(mac) || aid < 1u || aid > 2007u || count == 0u || count > 12u) {
		return 0u;
	}
	uint32_t flags = peer_flags;
	uint32_t phymode = frequency < 3000u ? WCN3990_MODE_11G : WCN3990_MODE_11A;
	uint32_t rate_caps = 0u, max_mpdu = 0u, mpdu_density = 0u;
	uint8_t ht_rates[8];
	unsigned ht_count = 0u;
	if (qos) {
		flags |= WCN3990_PEER_FLAG_QOS;
	}
	if (ht) {
		phymode = frequency < 3000u ? WCN3990_MODE_11NG_HT20 : WCN3990_MODE_11NA_HT20;
		flags |= WCN3990_PEER_FLAG_HT;
		rate_caps |= WCN3990_RC_HT_FLAG;
		max_mpdu = 65535u;
		mpdu_density = 4u;
		if (ht_caps & 0x0020u) {
			rate_caps |= WCN3990_RC_SGI_FLAG;
		}
		for (unsigned i = 0; i < 8u; i++) {
			ht_rates[ht_count++] = (uint8_t)i;
		}
	}
	unsigned rate_bytes = (count + 3u) & ~3u;
	unsigned ht_bytes = (ht_count + 3u) & ~3u;
	unsigned size = 204u + rate_bytes + ht_bytes;
	memset(out, 0, size);
	uint8_t *p = wcn3990_put_tlv(out, WMI_TAG_PEER_ASSOC, WCN3990_PEER_ASSOC_FIXED);
	memcpy(p, mac, 6);
	wcn3990_wmi_put32(p + 8, WCN3990_AP_VDEV);
	wcn3990_wmi_put32(p + 12, 1u);
	wcn3990_wmi_put32(p + 16, aid);
	wcn3990_wmi_put32(p + 20, flags);
	wcn3990_wmi_put32(p + 24, capability);
	wcn3990_wmi_put32(p + 28, 10u);
	wcn3990_wmi_put32(p + 32, ht ? ht_caps : 0u);
	wcn3990_wmi_put32(p + 36, max_mpdu);
	wcn3990_wmi_put32(p + 40, mpdu_density);
	wcn3990_wmi_put32(p + 44, rate_caps);
	wcn3990_wmi_put32(p + 48, 1u);
	wcn3990_wmi_put32(p + 56, phymode);
	wcn3990_wmi_put32(p + 68, count);
	wcn3990_wmi_put32(p + 72, ht_count);
	p = wcn3990_put_tlv(p + WCN3990_PEER_ASSOC_FIXED, WMI_ARRAY_BYTE, rate_bytes);
	memcpy(p, rates, count);
	p = wcn3990_put_tlv(p + rate_bytes, WMI_ARRAY_BYTE, ht_bytes);
	if (ht_count != 0u) {
		memcpy(p, ht_rates, ht_count);
	}
	p = wcn3990_put_tlv(p + ht_bytes, WMI_TAG_PEER_VHT_RATE_SET, 20u);
	wcn3990_put_tlv(p + 20u, WMI_ARRAY_STRUCT, 0u);
	return size;
}

static inline unsigned
wcn3990_ap_bcn_tmpl(uint8_t out[WCN3990_AP_TMPL_CMD_MAX], const uint8_t *beacon, unsigned beacon_len,
    uint32_t tim_ie_offset)
{
	if (beacon == NULL || beacon_len == 0u || beacon_len > WCN3990_AP_BEACON_MAX ||
	    tim_ie_offset >= beacon_len) {
		return 0u;
	}
	unsigned aligned = (beacon_len + 3u) & ~3u;
	unsigned total = 4u + WCN3990_AP_BCN_TMPL_FIXED + 4u + 8u + 4u + aligned;
	memset(out, 0, total);
	uint8_t *p = wcn3990_put_tlv(out, WMI_TAG_BCN_TMPL, WCN3990_AP_BCN_TMPL_FIXED);
	wcn3990_wmi_put32(p, WCN3990_AP_VDEV);
	wcn3990_wmi_put32(p + 4, tim_ie_offset);
	wcn3990_wmi_put32(p + 8, beacon_len);
	p = wcn3990_put_tlv(p + WCN3990_AP_BCN_TMPL_FIXED, WMI_TAG_BCN_PRB_INFO, 8u);
	wcn3990_wmi_put32(p, 0u);
	wcn3990_wmi_put32(p + 4, 0u);
	p = wcn3990_put_tlv(p + 8u, WMI_ARRAY_BYTE, aligned);
	memcpy(p, beacon, beacon_len);
	return total;
}

static inline unsigned
wcn3990_ap_prb_tmpl(uint8_t out[WCN3990_AP_TMPL_CMD_MAX], const uint8_t *probe, unsigned probe_len)
{
	if (probe == NULL || probe_len == 0u || probe_len > WCN3990_AP_BEACON_MAX) {
		return 0u;
	}
	unsigned aligned = (probe_len + 3u) & ~3u;
	unsigned total = 4u + 8u + 4u + 8u + 4u + aligned;
	memset(out, 0, total);
	uint8_t *p = wcn3990_put_tlv(out, WMI_TAG_PRB_TMPL, 8u);
	wcn3990_wmi_put32(p, WCN3990_AP_VDEV);
	wcn3990_wmi_put32(p + 4, probe_len);
	p = wcn3990_put_tlv(p + 8u, WMI_TAG_BCN_PRB_INFO, 8u);
	wcn3990_wmi_put32(p, 0u);
	wcn3990_wmi_put32(p + 4, 0u);
	p = wcn3990_put_tlv(p + 8u, WMI_ARRAY_BYTE, aligned);
	memcpy(p, probe, probe_len);
	return total;
}

static inline unsigned
wcn3990_ap_mgmt_tx(uint8_t out[WCN3990_MGMT_TX_SIZE], const uint8_t *frame, unsigned length,
    uint64_t iova, uint32_t descriptor, uint32_t channel)
{
	if (length < WCN3990_MGMT_HDR || length > WCN3990_AP_BEACON_MAX || iova == 0u) {
		return 0u;
	}
	unsigned inline_length = length < WCN3990_MGMT_TX_INLINE ? length : WCN3990_MGMT_TX_INLINE;
	unsigned aligned = (inline_length + 3u) & ~3u;
	unsigned total = 8u + WCN3990_MGMT_TX_FIXED + aligned;
	memset(out, 0, total);
	uint8_t *p = wcn3990_put_tlv(out, WMI_TAG_MGMT_TX, WCN3990_MGMT_TX_FIXED);
	wcn3990_wmi_put32(p, WCN3990_AP_VDEV);
	wcn3990_wmi_put32(p + 4, descriptor);
	wcn3990_wmi_put32(p + 8, channel);
	wcn3990_wmi_put32(p + 12, (uint32_t)iova);
	wcn3990_wmi_put32(p + 16, (uint32_t)(iova >> 32));
	wcn3990_wmi_put32(p + 20, length);
	wcn3990_wmi_put32(p + 24, inline_length);
	wcn3990_wmi_put32(p + 28, 0u);
	wcn3990_wmi_put32(p + 32, 0u);
	p = wcn3990_put_tlv(p + WCN3990_MGMT_TX_FIXED, WMI_ARRAY_BYTE, aligned);
	memcpy(p, frame, inline_length);
	return total;
}

static inline bool
wcn3990_ap_vdev_event(uint32_t id, const uint8_t *p, unsigned size, uint32_t *status)
{
	bool start = id == WCN3990_WMI_VDEV_START_RESPONSE;
	if (!start && id != WCN3990_WMI_VDEV_STOPPED) {
		return false;
	}
	struct wcn3990_tlv fixed = { 0 };
	unsigned tag = start ? WMI_TAG_VDEV_START_RESPONSE : WMI_TAG_VDEV_STOPPED;
	if (!wcn3990_scan_tlvs(p, size, tag, &fixed, NULL) || fixed.size < (start ? 16u : 4u) ||
	    wcn3990_le32(fixed.data) != WCN3990_AP_VDEV) {
		return false;
	}
	*status = start ? wcn3990_le32(fixed.data + 12) : 0u;
	return true;
}

static inline bool
wcn3990_ap_peer_map(const uint8_t *p, unsigned size, uint8_t mac_out[6], uint16_t *peer_out)
{
	if (size < 12u || p[0] != WCN3990_HTT_PEER_MAP || p[1] != WCN3990_AP_VDEV) {
		return false;
	}
	*peer_out = wcn3990_le16(p + 2);
	memcpy(mac_out, p + 4, 6);
	return true;
}

static inline bool
wcn3990_ap_peer_assoc_confirm(const uint8_t *p, unsigned size, const uint8_t mac[6], uint32_t *status)
{
	struct wcn3990_tlv fixed = { 0 };
	if (!wcn3990_scan_tlvs(p, size, WMI_TAG_PEER_ASSOC_CONF, &fixed, NULL) || fixed.size < 16u ||
	    wcn3990_le32(fixed.data) != WCN3990_AP_VDEV || memcmp(fixed.data + 4, mac, 6) != 0) {
		return false;
	}
	*status = wcn3990_le32(fixed.data + 12);
	return true;
}

static inline bool
wcn3990_ap_peer_delete_response(const uint8_t *p, unsigned size, const uint8_t mac[6])
{
	struct wcn3990_tlv fixed = { 0 };
	return wcn3990_scan_tlvs(p, size, WMI_TAG_PEER_DELETE_RESPONSE, &fixed, NULL) &&
	       fixed.size >= 12u && wcn3990_le32(fixed.data) == WCN3990_AP_VDEV &&
	       memcmp(fixed.data + 4, mac, 6) == 0;
}

static inline unsigned
wcn3990_ap_channel_number(uint16_t frequency)
{
	if (frequency == 2484u) {
		return 14u;
	}
	if (frequency >= 2412u && frequency <= 2472u && (frequency - 2407u) % 5u == 0u) {
		return (frequency - 2407u) / 5u;
	}
	if (frequency >= 5180u && frequency <= 5885u && (frequency - 5000u) % 5u == 0u) {
		return (frequency - 5000u) / 5u;
	}
	return 0u;
}

static inline uint16_t
wcn3990_ap_channel_frequency(unsigned channel)
{
	if (channel >= 1u && channel <= 13u) {
		return (uint16_t)(2407u + 5u * channel);
	}
	if (channel == 36u || channel == 40u || channel == 44u || channel == 48u ||
	    channel == 149u || channel == 153u || channel == 157u || channel == 161u || channel == 165u) {
		return (uint16_t)(5000u + 5u * channel);
	}
	return 0u;
}

static inline unsigned
wcn3990_ap_build_bcn_or_prb(uint8_t out[WCN3990_AP_BEACON_MAX], bool is_beacon, const uint8_t dst_mac[6],
    const uint8_t ap_mac[6], const uint8_t *ssid, unsigned ssid_len, uint16_t frequency, uint16_t seq,
    uint32_t *tim_ie_offset)
{
	unsigned channel = wcn3990_ap_channel_number(frequency);
	if (channel == 0u || ssid == NULL || ssid_len == 0u || ssid_len > 32u || !wcn3990_unicast(ap_mac)) {
		return 0u;
	}
	bool is_2g = frequency < 3000u;
	memset(out, 0, WCN3990_AP_BEACON_MAX);
	out[0] = is_beacon ? 0x80u : 0x50u;
	memcpy(out + 4, dst_mac, 6);
	memcpy(out + 10, ap_mac, 6);
	memcpy(out + 16, ap_mac, 6);
	wcn3990_mlme_put16(out + 22, (uint16_t)(seq << 4));
	wcn3990_mlme_put16(out + 32, 100u);
	wcn3990_mlme_put16(out + 34, is_2g ? 0x0431u : 0x0011u);
	uint8_t *p = out + 36u;

	*p++ = 0u;
	*p++ = (uint8_t)ssid_len;
	memcpy(p, ssid, ssid_len);
	p += ssid_len;

	if (is_2g) {
		static const uint8_t rates_2g[8] = { 0x82u, 0x84u, 0x8bu, 0x96u, 0x0cu, 0x12u, 0x18u, 0x24u };
		static const uint8_t ext_rates_2g[4] = { 0x30u, 0x48u, 0x60u, 0x6cu };
		*p++ = 1u;
		*p++ = sizeof(rates_2g);
		memcpy(p, rates_2g, sizeof(rates_2g));
		p += sizeof(rates_2g);

		*p++ = 3u;
		*p++ = 1u;
		*p++ = (uint8_t)channel;

		if (is_beacon) {
			if (tim_ie_offset != NULL) {
				*tim_ie_offset = (uint32_t)(p - out);
			}
			*p++ = 5u;
			*p++ = 4u;
			*p++ = 0u;
			*p++ = 2u;
			*p++ = 0u;
			*p++ = 0u;
		}

		*p++ = 42u;
		*p++ = 1u;
		*p++ = 0u;

		*p++ = 50u;
		*p++ = sizeof(ext_rates_2g);
		memcpy(p, ext_rates_2g, sizeof(ext_rates_2g));
		p += sizeof(ext_rates_2g);
	} else {
		static const uint8_t rates_5g[8] = { 0x8cu, 0x12u, 0x98u, 0x24u, 0xb0u, 0x48u, 0x60u, 0x6cu };
		*p++ = 1u;
		*p++ = sizeof(rates_5g);
		memcpy(p, rates_5g, sizeof(rates_5g));
		p += sizeof(rates_5g);

		if (is_beacon) {
			if (tim_ie_offset != NULL) {
				*tim_ie_offset = (uint32_t)(p - out);
			}
			*p++ = 5u;
			*p++ = 4u;
			*p++ = 0u;
			*p++ = 2u;
			*p++ = 0u;
			*p++ = 0u;
		}
	}

	wcn3990_ap_rsn_ie(p);
	p += WCN3990_RSN_IE_LENGTH;

	memset(p, 0, 28u);
	p[0] = 45u;
	p[1] = 26u;
	wcn3990_mlme_put16(p + 2, 0x012cu);
	p[4] = 0x17u;
	p[5] = 0xffu;
	p += 28u;

	memset(p, 0, 24u);
	p[0] = 61u;
	p[1] = 22u;
	p[2] = (uint8_t)channel;
	p += 24u;

	static const uint8_t wmm_param[26] = {
		221u, 24u, 0x00u, 0x50u, 0xf2u, 0x02u, 0x01u, 0x01u, 0x00u, 0x00u,
		0x03u, 0xa4u, 0x00u, 0x00u,
		0x27u, 0xa4u, 0x00u, 0x00u,
		0x42u, 0x43u, 0x5eu, 0x00u,
		0x62u, 0x32u, 0x2fu, 0x00u,
	};
	memcpy(p, wmm_param, sizeof(wmm_param));
	p += sizeof(wmm_param);

	return (unsigned)(p - out);
}

static inline unsigned
wcn3990_ap_build_beacon(uint8_t out[WCN3990_AP_BEACON_MAX], const uint8_t ap_mac[6], const uint8_t *ssid,
    unsigned ssid_len, uint16_t frequency, uint32_t *tim_ie_offset)
{
	static const uint8_t bcast[6] = { 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu };
	return wcn3990_ap_build_bcn_or_prb(out, true, bcast, ap_mac, ssid, ssid_len, frequency, 0u, tim_ie_offset);
}

static inline unsigned
wcn3990_ap_build_probe_resp(uint8_t out[WCN3990_AP_BEACON_MAX], const uint8_t dst_mac[6],
    const uint8_t ap_mac[6], const uint8_t *ssid, unsigned ssid_len, uint16_t frequency, uint16_t seq)
{
	return wcn3990_ap_build_bcn_or_prb(out, false, dst_mac, ap_mac, ssid, ssid_len, frequency, seq, NULL);
}

static inline bool
wcn3990_ap_mgmt_for_bss(const uint8_t *frame, unsigned len, const uint8_t ap_mac[6])
{
	static const uint8_t broadcast[6] = { 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu };
	if (len < WCN3990_MGMT_HDR || !wcn3990_unicast(frame + 10) ||
	    memcmp(frame + 10, ap_mac, 6) == 0) {
		return false;
	}
	if (frame[0] == 0x40u) {
		return (memcmp(frame + 4, ap_mac, 6) == 0 || memcmp(frame + 4, broadcast, 6) == 0) &&
		       (memcmp(frame + 16, ap_mac, 6) == 0 || memcmp(frame + 16, broadcast, 6) == 0);
	}
	return (frame[0] == 0xb0u || frame[0] == 0x00u || frame[0] == 0x20u ||
	       frame[0] == 0xa0u || frame[0] == 0xc0u) &&
	       memcmp(frame + 4, ap_mac, 6) == 0 && memcmp(frame + 16, ap_mac, 6) == 0;
}

static inline const uint8_t *
wcn3990_ap_mgmt_rx(const uint8_t *p, unsigned size, uint16_t frequency,
    const uint8_t ap_mac[6], unsigned *length)
{
	const uint8_t *frame = wcn3990_mlme_rx(p, size, frequency, length);
	return frame != NULL && wcn3990_ap_mgmt_for_bss(frame, *length, ap_mac) ? frame : NULL;
}

static inline bool
wcn3990_ap_parse_probe_req(const uint8_t *frame, unsigned len, const uint8_t *ap_ssid, unsigned ap_ssid_len,
    uint8_t src_mac[6])
{
	if (len < WCN3990_MGMT_HDR || frame[0] != 0x40u || !wcn3990_unicast(frame + 10)) {
		return false;
	}
	bool matched = false;
	for (unsigned off = WCN3990_MGMT_HDR; off + 2u <= len;) {
		uint8_t id = frame[off], ilen = frame[off + 1];
		if (off + 2u + ilen > len) {
			return false;
		}
		if (id == 0u) {
			if (ilen == 0u || (ilen == ap_ssid_len && memcmp(frame + off + 2, ap_ssid, ap_ssid_len) == 0)) {
				matched = true;
			}
		}
		off += 2u + ilen;
	}
	if (!matched) {
		return false;
	}
	memcpy(src_mac, frame + 10, 6);
	return true;
}

static inline bool
wcn3990_ap_parse_auth_req(const uint8_t *frame, unsigned len, const uint8_t ap_mac[6], uint8_t src_mac[6],
    uint16_t *alg, uint16_t *seq_num)
{
	if (len < WCN3990_AUTH_LENGTH || frame[0] != 0xb0u ||
	    memcmp(frame + 4, ap_mac, 6) != 0 || memcmp(frame + 16, ap_mac, 6) != 0 ||
	    !wcn3990_unicast(frame + 10) || memcmp(frame + 10, ap_mac, 6) == 0) {
		return false;
	}
	memcpy(src_mac, frame + 10, 6);
	*alg = wcn3990_le16(frame + 24);
	*seq_num = wcn3990_le16(frame + 26);
	return true;
}

static inline unsigned
wcn3990_ap_build_auth_resp(uint8_t out[WCN3990_AUTH_LENGTH], const uint8_t dst_mac[6], const uint8_t ap_mac[6],
    uint16_t status, uint16_t seq)
{
	if (!wcn3990_unicast(dst_mac) || !wcn3990_unicast(ap_mac)) {
		return 0u;
	}
	memset(out, 0, WCN3990_AUTH_LENGTH);
	out[0] = 0xb0u;
	memcpy(out + 4, dst_mac, 6);
	memcpy(out + 10, ap_mac, 6);
	memcpy(out + 16, ap_mac, 6);
	wcn3990_mlme_put16(out + 22, (uint16_t)(seq << 4));
	wcn3990_mlme_put16(out + 24, 0u);
	wcn3990_mlme_put16(out + 26, 2u);
	wcn3990_mlme_put16(out + 28, status);
	return WCN3990_AUTH_LENGTH;
}

static inline bool
wcn3990_ap_parse_assoc_req(const uint8_t *frame, unsigned len, const uint8_t ap_mac[6], const uint8_t *ap_ssid,
    unsigned ap_ssid_len, struct wcn3990_ap_assoc_req *req)
{
	bool reassoc = frame != NULL && len >= WCN3990_MGMT_HDR + 10u && frame[0] == 0x20u;
	bool assoc = frame != NULL && len >= WCN3990_MGMT_HDR + 4u && frame[0] == 0x00u;
	if ((!assoc && !reassoc) || memcmp(frame + 4, ap_mac, 6) != 0 || memcmp(frame + 16, ap_mac, 6) != 0 ||
	    !wcn3990_unicast(frame + 10) || memcmp(frame + 10, ap_mac, 6) == 0) {
		return false;
	}
	memset(req, 0, sizeof(*req));
	memcpy(req->sta_mac, frame + 10, 6);
	req->reassoc = reassoc;
	req->capability = wcn3990_le16(frame + 24);
	unsigned off = WCN3990_MGMT_HDR + (reassoc ? 10u : 4u);
	bool ssid_ok = false;
	while (off + 2u <= len) {
		uint8_t id = frame[off], ilen = frame[off + 1];
		if (off + 2u + ilen > len) {
			return false;
		}
		const uint8_t *val = frame + off + 2u;
		if (id == 0u) {
			ssid_ok = (ilen == ap_ssid_len && memcmp(val, ap_ssid, ap_ssid_len) == 0);
		} else if (id == 1u || id == 50u) {
			for (unsigned i = 0; i < ilen && req->rate_count < 12u; i++) {
				uint8_t rate = val[i] & 0x7fu;
				bool dup = false;
				for (unsigned j = 0; j < req->rate_count; j++) {
					if (req->rates[j] == rate) {
						dup = true;
						break;
					}
				}
				if (!dup && rate != 0u) {
					req->rates[req->rate_count++] = rate;
				}
			}
		} else if (id == 48u && ilen >= 18u) {
			static const uint8_t ccmp[4] = { 0x00u, 0x0fu, 0xacu, 0x04u };
			static const uint8_t psk[4] = { 0x00u, 0x0fu, 0xacu, 0x02u };
			if (wcn3990_le16(val) == 1u && memcmp(val + 2, ccmp, 4) == 0) {
				uint16_t pc = wcn3990_le16(val + 6);
				unsigned pos = 8u + 4u * pc;
				if (pc >= 1u && pos + 2u <= ilen) {
					bool p_ok = false;
					for (unsigned i = 0; i < pc; i++) {
						if (memcmp(val + 8u + 4u * i, ccmp, 4) == 0) {
							p_ok = true;
						}
					}
					uint16_t ac = wcn3990_le16(val + pos);
					if (p_ok && ac >= 1u && pos + 2u + 4u * ac <= ilen) {
						for (unsigned i = 0; i < ac; i++) {
							if (memcmp(val + pos + 2u + 4u * i, psk, 4) == 0) {
								req->has_rsn = true;
							}
						}
					}
				}
			}
		} else if (id == 45u && ilen >= 26u) {
			req->ht = true;
			req->ht_caps = wcn3990_le16(val);
		} else if (id == 221u && ilen >= 7u && val[0] == 0x00u && val[1] == 0x50u &&
		           val[2] == 0xf2u && val[3] == 0x02u) {
			req->qos = true;
		}
		off += 2u + ilen;
	}
	if (!ssid_ok || req->rate_count == 0u) {
		return false;
	}
	return true;
}

static inline unsigned
wcn3990_ap_build_assoc_resp(uint8_t out[WCN3990_AP_ASSOC_RESP_MAX], const uint8_t dst_mac[6],
    const uint8_t ap_mac[6], bool reassoc, uint16_t status, uint16_t aid, uint16_t frequency,
    bool ht, bool qos, uint16_t seq)
{
	unsigned channel = wcn3990_ap_channel_number(frequency);
	if (channel == 0u || !wcn3990_unicast(dst_mac) || !wcn3990_unicast(ap_mac)) {
		return 0u;
	}
	bool is_2g = frequency < 3000u;
	memset(out, 0, WCN3990_AP_ASSOC_RESP_MAX);
	out[0] = reassoc ? 0x30u : 0x10u;
	memcpy(out + 4, dst_mac, 6);
	memcpy(out + 10, ap_mac, 6);
	memcpy(out + 16, ap_mac, 6);
	wcn3990_mlme_put16(out + 22, (uint16_t)(seq << 4));
	wcn3990_mlme_put16(out + 24, is_2g ? 0x0431u : 0x0011u);
	wcn3990_mlme_put16(out + 26, status);
	wcn3990_mlme_put16(out + 28, status == 0u ? (uint16_t)(0xc000u | (aid & 0x3fffu)) : 0u);
	uint8_t *p = out + 30u;

	if (is_2g) {
		static const uint8_t rates_2g[8] = { 0x82u, 0x84u, 0x8bu, 0x96u, 0x0cu, 0x12u, 0x18u, 0x24u };
		static const uint8_t ext_rates_2g[4] = { 0x30u, 0x48u, 0x60u, 0x6cu };
		*p++ = 1u;
		*p++ = sizeof(rates_2g);
		memcpy(p, rates_2g, sizeof(rates_2g));
		p += sizeof(rates_2g);
		*p++ = 50u;
		*p++ = sizeof(ext_rates_2g);
		memcpy(p, ext_rates_2g, sizeof(ext_rates_2g));
		p += sizeof(ext_rates_2g);
	} else {
		static const uint8_t rates_5g[8] = { 0x8cu, 0x12u, 0x98u, 0x24u, 0xb0u, 0x48u, 0x60u, 0x6cu };
		*p++ = 1u;
		*p++ = sizeof(rates_5g);
		memcpy(p, rates_5g, sizeof(rates_5g));
		p += sizeof(rates_5g);
	}
	if (status == 0u && ht) {
		memset(p, 0, 28u);
		p[0] = 45u;
		p[1] = 26u;
		wcn3990_mlme_put16(p + 2, 0x012cu);
		p[4] = 0x17u;
		p[5] = 0xffu;
		p += 28u;

		memset(p, 0, 24u);
		p[0] = 61u;
		p[1] = 22u;
		p[2] = (uint8_t)channel;
		p += 24u;
	}
	if (status == 0u && qos) {
		static const uint8_t wmm_param[26] = {
			221u, 24u, 0x00u, 0x50u, 0xf2u, 0x02u, 0x01u, 0x01u, 0x00u, 0x00u,
			0x03u, 0xa4u, 0x00u, 0x00u,
			0x27u, 0xa4u, 0x00u, 0x00u,
			0x42u, 0x43u, 0x5eu, 0x00u,
			0x62u, 0x32u, 0x2fu, 0x00u,
		};
		memcpy(p, wmm_param, sizeof(wmm_param));
		p += sizeof(wmm_param);
	}
	return (unsigned)(p - out);
}

static inline unsigned
wcn3990_ap_build_deauth(uint8_t out[WCN3990_AP_DEAUTH_LENGTH], const uint8_t dst_mac[6],
    const uint8_t ap_mac[6], uint16_t reason, uint16_t seq)
{
	memset(out, 0, WCN3990_AP_DEAUTH_LENGTH);
	out[0] = 0xc0u;
	memcpy(out + 4, dst_mac, 6);
	memcpy(out + 10, ap_mac, 6);
	memcpy(out + 16, ap_mac, 6);
	wcn3990_mlme_put16(out + 22, (uint16_t)(seq << 4));
	wcn3990_mlme_put16(out + 24, reason);
	return WCN3990_AP_DEAUTH_LENGTH;
}

static inline bool
wcn3990_ap_parse_deauth_disassoc(const uint8_t *frame, unsigned len, const uint8_t ap_mac[6],
    uint8_t src_mac[6])
{
	if (len < WCN3990_AP_DEAUTH_LENGTH || (frame[0] != 0xc0u && frame[0] != 0xa0u) ||
	    memcmp(frame + 4, ap_mac, 6) != 0 || memcmp(frame + 16, ap_mac, 6) != 0 ||
	    !wcn3990_unicast(frame + 10)) {
		return false;
	}
	memcpy(src_mac, frame + 10, 6);
	return true;
}

static inline bool
wcn3990_aes128_wrap(const uint8_t kek[16], const uint8_t *plain, unsigned plain_len,
    uint8_t *cipher, unsigned *cipher_len)
{
	if (plain_len < 16u || (plain_len & 7u) != 0u || plain_len > 256u) {
		return false;
	}
	unsigned n = plain_len / 8u;
	uint8_t rk[176];
	wcn3990_aes128_expand_key(kek, rk);
	uint8_t a[8];
	memset(a, 0xa6u, 8);
	memcpy(cipher + 8, plain, plain_len);
	for (unsigned j = 0; j < 6u; j++) {
		for (unsigned i = 1u; i <= n; i++) {
			uint8_t in[16], b[16];
			memcpy(in, a, 8);
			memcpy(in + 8, cipher + 8u * i, 8);
			wcn3990_aes128_encrypt_block(rk, in, b);
			uint64_t t = (uint64_t)n * j + i;
			for (unsigned k = 0; k < 8u; k++) {
				a[k] = b[k] ^ (uint8_t)(t >> (56u - 8u * k));
			}
			memcpy(cipher + 8u * i, b + 8, 8);
		}
	}
	memcpy(cipher, a, 8);
	*cipher_len = plain_len + 8u;
	memset(rk, 0, sizeof(rk));
	return true;
}

static inline void
wcn3990_ap_eapol_m1(uint8_t out[WCN3990_AP_EAPOL_M1_LENGTH], const uint8_t sta_mac[6],
    const uint8_t ap_mac[6], uint64_t replay, const uint8_t anonce[32])
{
	memset(out, 0, WCN3990_AP_EAPOL_M1_LENGTH);
	memcpy(out, sta_mac, 6);
	memcpy(out + 6, ap_mac, 6);
	out[12] = 0x88u;
	out[13] = 0x8eu;
	out[14] = 2u;
	out[15] = 3u;
	wcn3990_put_be16(out + 16, 95u);
	uint8_t *body = out + 18u;
	body[0] = 2u;
	wcn3990_put_be16(body + 1, 0x008au);
	wcn3990_put_be16(body + 3, 16u);
	wcn3990_put_be32(body + 5, (uint32_t)(replay >> 32));
	wcn3990_put_be32(body + 9, (uint32_t)replay);
	memcpy(body + 13, anonce, 32);
}

static inline bool
wcn3990_ap_eapol_parse_m2(const uint8_t *frame, unsigned len, const uint8_t sta_mac[6],
    const uint8_t ap_mac[6], uint64_t expected_replay, const uint8_t pmk[32],
    const uint8_t anonce[32], uint8_t ptk_out[48], uint8_t snonce_out[32])
{
	if (len < 14u + 4u + 95u || len > WCN3990_EAPOL_MAX ||
	    memcmp(frame, ap_mac, 6) != 0 || memcmp(frame + 6, sta_mac, 6) != 0 ||
	    frame[12] != 0x88u || frame[13] != 0x8eu || frame[15] != 3u) {
		return false;
	}
	uint16_t eapol_len = wcn3990_be16(frame + 16);
	if (eapol_len < 95u || 18u + eapol_len > len) {
		return false;
	}
	const uint8_t *body = frame + 18u;
	if (body[0] != 2u) {
		return false;
	}
	uint16_t info = wcn3990_be16(body + 1);
	if ((info & 0x0007u) != 2u || (info & 0x01c8u) != 0x0108u) {
		return false;
	}
	uint64_t replay = wcn3990_be64(body + 5);
	if (replay != expected_replay) {
		return false;
	}
	uint16_t kd_len = wcn3990_be16(body + 93);
	if (95u + kd_len > eapol_len) {
		return false;
	}
	uint8_t snonce[32];
	memcpy(snonce, body + 13, 32);
	uint8_t ptk[48];
	wcn3990_wpa_derive_ptk(pmk, sta_mac, ap_mac, anonce, snonce, ptk);

	uint8_t copy[WCN3990_EAPOL_MAX];
	unsigned msg_len = 4u + eapol_len;
	memcpy(copy, frame + 14u, msg_len);
	memset(copy + 4u + 77u, 0, 16);
	uint8_t mic[20];
	wcn3990_hmac_sha1(ptk, 16, copy, msg_len, mic);
	bool ok = wcn3990_ct_equal(mic, body + 77u, 16u);
	memset(copy, 0, sizeof(copy));
	memset(mic, 0, sizeof(mic));
	if (!ok) {
		memset(ptk, 0, sizeof(ptk));
		return false;
	}
	memcpy(ptk_out, ptk, 48);
	if (snonce_out != NULL) {
		memcpy(snonce_out, snonce, 32);
	}
	memset(ptk, 0, sizeof(ptk));
	return true;
}

static inline unsigned
wcn3990_ap_eapol_m3(uint8_t out[WCN3990_AP_EAPOL_M3_MAX], const uint8_t sta_mac[6],
    const uint8_t ap_mac[6], uint64_t replay, const uint8_t anonce[32], const uint8_t ptk[48],
    const uint8_t gtk[16], uint8_t gtk_id)
{
	uint8_t plain[64];
	unsigned pos = 0u;
	wcn3990_ap_rsn_ie(plain + pos);
	pos += WCN3990_RSN_IE_LENGTH;
	plain[pos++] = 0xddu;
	plain[pos++] = 22u;
	plain[pos++] = 0x00u;
	plain[pos++] = 0x0fu;
	plain[pos++] = 0xacu;
	plain[pos++] = 0x01u;
	plain[pos++] = (uint8_t)(gtk_id & 0x03u);
	plain[pos++] = 0x00u;
	memcpy(plain + pos, gtk, 16);
	pos += 16u;
	if ((pos & 7u) != 0u) {
		plain[pos++] = 0xddu;
		while ((pos & 7u) != 0u) {
			plain[pos++] = 0x00u;
		}
	}
	uint8_t wrapped[72];
	unsigned wrapped_len = 0u;
	if (!wcn3990_aes128_wrap(ptk + 16, plain, pos, wrapped, &wrapped_len)) {
		memset(plain, 0, sizeof(plain));
		return 0u;
	}
	memset(plain, 0, sizeof(plain));
	unsigned total = 14u + 4u + 95u + wrapped_len;
	memset(out, 0, total);
	memcpy(out, sta_mac, 6);
	memcpy(out + 6, ap_mac, 6);
	out[12] = 0x88u;
	out[13] = 0x8eu;
	out[14] = 2u;
	out[15] = 3u;
	wcn3990_put_be16(out + 16, (uint16_t)(95u + wrapped_len));
	uint8_t *body = out + 18u;
	body[0] = 2u;
	wcn3990_put_be16(body + 1, 0x13cau);
	wcn3990_put_be16(body + 3, 16u);
	wcn3990_put_be32(body + 5, (uint32_t)(replay >> 32));
	wcn3990_put_be32(body + 9, (uint32_t)replay);
	memcpy(body + 13, anonce, 32);
	wcn3990_put_be16(body + 93, (uint16_t)wrapped_len);
	memcpy(body + 95, wrapped, wrapped_len);
	uint8_t mic[20];
	wcn3990_hmac_sha1(ptk, 16, out + 14u, total - 14u, mic);
	memcpy(body + 77u, mic, 16);
	memset(mic, 0, sizeof(mic));
	return total;
}

static inline bool
wcn3990_ap_eapol_parse_m4(const uint8_t *frame, unsigned len, const uint8_t sta_mac[6],
    const uint8_t ap_mac[6], uint64_t expected_replay, const uint8_t kck[16])
{
	if (len < 14u + 4u + 95u || len > WCN3990_EAPOL_MAX ||
	    memcmp(frame, ap_mac, 6) != 0 || memcmp(frame + 6, sta_mac, 6) != 0 ||
	    frame[12] != 0x88u || frame[13] != 0x8eu || frame[15] != 3u) {
		return false;
	}
	uint16_t eapol_len = wcn3990_be16(frame + 16);
	if (eapol_len < 95u || 18u + eapol_len > len) {
		return false;
	}
	const uint8_t *body = frame + 18u;
	if (body[0] != 2u) {
		return false;
	}
	uint16_t info = wcn3990_be16(body + 1);
	if ((info & 0x0007u) != 2u || (info & 0x03c8u) != 0x0308u) {
		return false;
	}
	if (wcn3990_be64(body + 5) != expected_replay) {
		return false;
	}
	uint8_t copy[WCN3990_EAPOL_MAX];
	unsigned msg_len = 4u + eapol_len;
	memcpy(copy, frame + 14u, msg_len);
	memset(copy + 4u + 77u, 0, 16);
	uint8_t mic[20];
	wcn3990_hmac_sha1(kck, 16, copy, msg_len, mic);
	bool ok = wcn3990_ct_equal(mic, body + 77u, 16u);
	memset(copy, 0, sizeof(copy));
	memset(mic, 0, sizeof(mic));
	return ok;
}

static inline bool
wcn3990_ap_peer_unmap(const uint8_t *p, unsigned size, uint16_t *peer_out)
{
	if (size < 4u || p[0] != WCN3990_HTT_PEER_UNMAP) {
		return false;
	}
	*peer_out = wcn3990_le16(p + 2);
	return true;
}

static inline unsigned
wcn3990_ap_htt_rx_ethernet(const uint8_t buffer[WCN3990_HTT_RX_STRIDE], unsigned length,
    const uint8_t ap_mac[6], uint8_t scratch[WCN3990_HTT_ETHER_MAX], const uint8_t **frame_out)
{
	const uint32_t bad = (3u << 8) | (1u << 13) | (3u << 16) | (1u << 24) | (0x1fu << 26);
	uint32_t attention = wcn3990_le32(buffer + WCN3990_HTT_RX_ATTENTION);
	uint32_t msdu_end = wcn3990_le32(buffer + WCN3990_HTT_RX_MSDU_END + 16);
	if ((attention & (bad | WCN3990_HTT_RX_DONE)) != WCN3990_HTT_RX_DONE ||
	    length > WCN3990_HTT_RX_STRIDE - WCN3990_HTT_RX_PAYLOAD) {
		return 0u;
	}

	const uint8_t *frame = buffer + WCN3990_HTT_RX_PAYLOAD;
	unsigned format = (wcn3990_le32(buffer + WCN3990_HTT_RX_MSDU_START + 8) >> 8) & 3u;
	const uint8_t *da, *sa, *type;
	unsigned header;
	if (format == 1u) {
		static const uint8_t snap[] = { 0xaa, 0xaa, 3, 0, 0 };
		if ((msdu_end & (3u << 14)) != (3u << 14)) {
			return 0u;
		}
		unsigned qos = frame[0] == 0x88u ? 2u : 0u;
		header = 32u + qos;
		if (length < header || (frame[0] != 0x08u && frame[0] != 0x88u) || (frame[1] & 0xc7u) != 1u ||
		    (frame[22] & 15u) != 0u || memcmp(frame + 4, ap_mac, 6) != 0 ||
		    memcmp(frame + 24 + qos, snap, sizeof(snap)) != 0 ||
		    (frame[29 + qos] != 0u && frame[29 + qos] != 0xf8u)) {
			return 0u;
		}
		sa = frame + 10;
		da = frame + 16;
		type = frame + 30 + qos;
	} else if (format == 2u && length >= WCN3990_HTT_ETHER_MIN) {
		header = WCN3990_HTT_ETHER_MIN;
		da = frame;
		sa = frame + 6;
		type = frame + 12;
	} else {
		return 0u;
	}

	unsigned size = WCN3990_HTT_ETHER_MIN + length - header;
	if (size > WCN3990_HTT_ETHER_MAX || (sa[0] & 1u) || type[0] < 6u) {
		return 0u;
	}
	if (format == 2u) {
		*frame_out = frame;
		return size;
	}
	memcpy(scratch, da, 6);
	memcpy(scratch + 6, sa, 6);
	memcpy(scratch + 12, type, 2);
	memcpy(scratch + WCN3990_HTT_ETHER_MIN, frame + header, length - header);
	*frame_out = scratch;
	return size;
}

#endif
