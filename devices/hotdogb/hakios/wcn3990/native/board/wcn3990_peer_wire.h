/* WCN3990 peer commands and event matching. Include after wcn3990_scan_wire.h. */
enum {
	WCN3990_WMI_PEER_CREATE = 0x6001,
	WCN3990_WMI_PEER_DELETE = 0x6002,
	WCN3990_WMI_PEER_ASSOC = 0x6005,
	WCN3990_WMI_PEER_ASSOC_CONF = 0x6006,
	WCN3990_WMI_PEER_DELETE_RESPONSE = 0x6007,
	WMI_TAG_PEER_CREATE = 97,
	WMI_TAG_PEER_DELETE = 98,
	WMI_TAG_PEER_ASSOC = 101,
	WMI_TAG_PEER_VHT_RATE_SET = 102,
	WMI_TAG_PEER_ASSOC_CONF = 434,
	WMI_TAG_PEER_DELETE_RESPONSE = 451,
	WCN3990_PEER_CREATE_SIZE = 20,
	WCN3990_PEER_DELETE_SIZE = 16,
	WCN3990_PEER_ASSOC_FIXED = 164,
	WCN3990_PEER_ASSOC_SIZE = 204 + 12 + 16,
	WCN3990_HTT_PEER_MAP = 3,
	WCN3990_HTT_PEER_UNMAP = 4,
	WCN3990_PEER_FLAG_QOS = 0x00000002u,
	WCN3990_PEER_FLAG_NEED_PTK = 0x00000004u,
	WCN3990_PEER_FLAG_PMF = 0x00000100u,
	WCN3990_PEER_FLAG_HT = 0x00001000u,
	WCN3990_PEER_FLAG_40MHZ = 0x00002000u,
	WCN3990_PEER_FLAG_STBC = 0x00008000u,
	WCN3990_PEER_FLAG_LDPC = 0x00010000u,
	WCN3990_PEER_FLAG_SPATIAL_MUX = 0x00200000u,
	WCN3990_PEER_FLAG_VHT = 0x02000000u,
	WCN3990_PEER_FLAG_80MHZ = 0x04000000u,
	WCN3990_RC_DS_FLAG = 0x01u,
	WCN3990_RC_CW40_FLAG = 0x02u,
	WCN3990_RC_SGI_FLAG = 0x04u,
	WCN3990_RC_HT_FLAG = 0x08u,
	WCN3990_RC_TX_STBC_FLAG = 0x20u,
};

/* ath10k uses the generic peer type (0) for the STA's remote AP. */
static inline void
wcn3990_peer_create(uint8_t out[WCN3990_PEER_CREATE_SIZE], const uint8_t bssid[6])
{
	uint8_t *p = wcn3990_put_tlv(out, WMI_TAG_PEER_CREATE, WCN3990_PEER_CREATE_SIZE - 4);
	memset(p, 0, WCN3990_PEER_CREATE_SIZE - 4);
	wcn3990_wmi_put32(p, WCN3990_SCAN_VDEV);
	memcpy(p + 4, bssid, 6);
}

static inline void
wcn3990_peer_delete(uint8_t out[WCN3990_PEER_DELETE_SIZE], const uint8_t bssid[6])
{
	uint8_t *p = wcn3990_put_tlv(out, WMI_TAG_PEER_DELETE, WCN3990_PEER_DELETE_SIZE - 4);
	memset(p, 0, WCN3990_PEER_DELETE_SIZE - 4);
	wcn3990_wmi_put32(p, WCN3990_SCAN_VDEV);
	memcpy(p + 4, bssid, 6);
}

static inline unsigned
wcn3990_peer_assoc_with_phy(uint8_t out[WCN3990_PEER_ASSOC_SIZE], const uint8_t bssid[6],
    uint16_t aid, uint16_t capability, const uint8_t *rates, unsigned count, uint32_t peer_flags,
    uint32_t phymode, const struct wcn3990_bss_phy *phy)
{
	if (!wcn3990_unicast(bssid) || aid < 1 || aid > 2007 || count == 0 || count > 12) {
		return 0;
	}
	uint32_t flags = peer_flags, ht_caps = 0, max_mpdu = 0, mpdu_density = 0;
	uint32_t rate_caps = 0, vht_caps = 0, nss = 1;
	uint8_t ht_rates[16];
	unsigned ht_count = 0;
	if (phy != NULL) {
		phymode = phy->phymode;
		if (phy->qos) {
			flags |= WCN3990_PEER_FLAG_QOS;
		}
		if (phy->ht) {
			static const uint8_t density_map[8] = { 0, 1, 1, 1, 2, 4, 8, 16 };
			nss = phy->nss >= 2 ? 2u : 1u;
			flags |= WCN3990_PEER_FLAG_HT;
			ht_caps = phy->ht_caps;
			max_mpdu = (1u << (13u + (phy->ampdu_factor & 3u))) - 1u;
			mpdu_density = density_map[phy->mpdu_density & 7u];
			rate_caps |= WCN3990_RC_HT_FLAG;
			if (phy->ht_caps & 0x0001u) {
				flags |= WCN3990_PEER_FLAG_LDPC;
			}
			if (phy->width >= 40) {
				flags |= WCN3990_PEER_FLAG_40MHZ;
				rate_caps |= WCN3990_RC_CW40_FLAG;
			}
			if (phy->ht_caps & 0x0060u) {
				rate_caps |= WCN3990_RC_SGI_FLAG;
			}
			if (phy->ht_caps & 0x0080u) {
				flags |= WCN3990_PEER_FLAG_STBC;
				rate_caps |= WCN3990_RC_TX_STBC_FLAG;
			}
			if (phy->ht_caps & 0x0300u) {
				flags |= WCN3990_PEER_FLAG_STBC;
				rate_caps |= ((phy->ht_caps & 0x0300u) >> 8) << 6;
			}
			if (nss >= 2) {
				flags |= WCN3990_PEER_FLAG_SPATIAL_MUX;
				rate_caps |= WCN3990_RC_DS_FLAG;
			}
			for (unsigned i = 0; i < nss * 8u; i++) {
				if (phy->ht_mcs[i / 8] & (1u << (i % 8))) {
					ht_rates[ht_count++] = (uint8_t)i;
				}
			}
			if (ht_count == 0) {
				for (unsigned i = 0; i < 8; i++) {
					ht_rates[ht_count++] = (uint8_t)i;
				}
			}
		}
		if (phy->vht) {
			flags |= WCN3990_PEER_FLAG_VHT;
			vht_caps = phy->vht_caps;
			uint32_t vht_mpdu = (1u << (13u + ((phy->vht_caps >> 23) & 7u))) - 1u;
			if (vht_mpdu > max_mpdu) {
				max_mpdu = vht_mpdu;
			}
			if (phy->width >= 80) {
				flags |= WCN3990_PEER_FLAG_80MHZ;
			}
			if (phy->vht_caps & 0x00000010u) {
				flags |= WCN3990_PEER_FLAG_LDPC;
			}
		}
	}
	unsigned rate_bytes = (count + 3) & ~3u;
	unsigned ht_bytes = (ht_count + 3) & ~3u;
	unsigned size = 204 + rate_bytes + ht_bytes;
	memset(out, 0, size);
	uint8_t *p = wcn3990_put_tlv(out, WMI_TAG_PEER_ASSOC, WCN3990_PEER_ASSOC_FIXED);
	memcpy(p, bssid, 6);
	wcn3990_wmi_put32(p + 8, WCN3990_SCAN_VDEV);
	wcn3990_wmi_put32(p + 12, 1);
	wcn3990_wmi_put32(p + 16, aid);
	wcn3990_wmi_put32(p + 20, flags);
	wcn3990_wmi_put32(p + 24, capability);
	wcn3990_wmi_put32(p + 28, 10);
	wcn3990_wmi_put32(p + 32, ht_caps);
	wcn3990_wmi_put32(p + 36, max_mpdu);
	wcn3990_wmi_put32(p + 40, mpdu_density);
	wcn3990_wmi_put32(p + 44, rate_caps);
	wcn3990_wmi_put32(p + 48, nss);
	wcn3990_wmi_put32(p + 52, vht_caps);
	wcn3990_wmi_put32(p + 56, phymode);
	wcn3990_wmi_put32(p + 68, count);
	wcn3990_wmi_put32(p + 72, ht_count);
	p = wcn3990_put_tlv(p + WCN3990_PEER_ASSOC_FIXED, WMI_ARRAY_BYTE, rate_bytes);
	memcpy(p, rates, count);
	p = wcn3990_put_tlv(p + rate_bytes, WMI_ARRAY_BYTE, ht_bytes);
	if (ht_count != 0) {
		memcpy(p, ht_rates, ht_count);
	}
	p = wcn3990_put_tlv(p + ht_bytes, WMI_TAG_PEER_VHT_RATE_SET, 20);
	if (phy != NULL && phy->vht) {
		uint32_t keep = nss >= 2 ? 0x000fu : 0x0003u;
		uint32_t pad = ~keep & 0xffffu;
		wcn3990_wmi_put32(p, phy->vht_rx_highest);
		wcn3990_wmi_put32(p + 4, (phy->vht_rx_mcs_map & keep) | pad);
		wcn3990_wmi_put32(p + 8, phy->vht_tx_highest);
		wcn3990_wmi_put32(p + 12, (phy->vht_tx_mcs_map & keep) | pad);
	}
	wcn3990_put_tlv(p + 20, WMI_ARRAY_STRUCT, 0);
	return size;
}

static inline unsigned
wcn3990_peer_assoc_for_band(uint8_t out[WCN3990_PEER_ASSOC_SIZE], const uint8_t bssid[6],
    uint16_t aid, uint16_t capability, const uint8_t *rates, unsigned count, uint32_t peer_flags,
    uint32_t phymode)
{
	return wcn3990_peer_assoc_with_phy(out, bssid, aid, capability, rates, count, peer_flags, phymode, NULL);
}

static inline unsigned
wcn3990_peer_assoc_with_flags(uint8_t out[WCN3990_PEER_ASSOC_SIZE], const uint8_t bssid[6],
    uint16_t aid, uint16_t capability, const uint8_t *rates, unsigned count, uint32_t peer_flags)
{
	return wcn3990_peer_assoc_for_band(out, bssid, aid, capability, rates, count, peer_flags,
	    WCN3990_MODE_11G);
}

static inline unsigned
wcn3990_peer_assoc(uint8_t out[WCN3990_PEER_ASSOC_SIZE], const uint8_t bssid[6],
    uint16_t aid, uint16_t capability, const uint8_t *rates, unsigned count)
{
	return wcn3990_peer_assoc_with_flags(out, bssid, aid, capability, rates, count, 1);
}

static inline bool
wcn3990_peer_assoc_confirm(const uint8_t *p, unsigned size, const uint8_t bssid[6], uint32_t *status)
{
	struct wcn3990_tlv fixed = { 0 };
	if (!wcn3990_scan_tlvs(p, size, WMI_TAG_PEER_ASSOC_CONF, &fixed, NULL) || fixed.size < 16 ||
	    wcn3990_le32(fixed.data) != WCN3990_SCAN_VDEV || memcmp(fixed.data + 4, bssid, 6) != 0) {
		return false;
	}
	*status = wcn3990_le32(fixed.data + 12);
	return true;
}

/* These are complete HTT payloads after removing the HTC envelope. */
static inline bool
wcn3990_peer_map(const uint8_t *p, unsigned size, const uint8_t bssid[6], uint16_t *peer)
{
	if (size < 12 || p[0] != WCN3990_HTT_PEER_MAP || p[1] != WCN3990_SCAN_VDEV ||
	    memcmp(p + 4, bssid, 6) != 0) {
		return false;
	}
	*peer = wcn3990_le16(p + 2);
	return true;
}

static inline bool
wcn3990_peer_unmap(const uint8_t *p, unsigned size, uint16_t peer)
{
	return size >= 4 && p[0] == WCN3990_HTT_PEER_UNMAP && wcn3990_le16(p + 2) == peer;
}

static inline bool
wcn3990_peer_delete_response(const uint8_t *p, unsigned size, const uint8_t bssid[6])
{
	struct wcn3990_tlv fixed = { 0 };
	return wcn3990_scan_tlvs(p, size, WMI_TAG_PEER_DELETE_RESPONSE, &fixed, NULL) &&
	       fixed.size >= 12 && wcn3990_le32(fixed.data) == WCN3990_SCAN_VDEV &&
	       memcmp(fixed.data + 4, bssid, 6) == 0;
}
