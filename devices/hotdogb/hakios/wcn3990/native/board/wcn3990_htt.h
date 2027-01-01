/* WCN3990 uses the 64-bit HTT RX ring command and v2 RX descriptors. */
#define WCN3990_HTT_RING_CMD_SIZE 48u
#define WCN3990_HTT_BANK_CMD_SIZE 64u
#define WCN3990_HTT_RX_IN_ORDER 0x12u
#define WCN3990_HTT_RX_SLOT_COUNT 255u
#define WCN3990_HTT_RX_STRIDE 2048u
#define WCN3990_HTT_RX_HEADER 8u
#define WCN3990_HTT_RX_ENTRY 12u
#define WCN3990_HTT_RX_ATTENTION 4u
#define WCN3990_HTT_RX_MSDU_START 28u
#define WCN3990_HTT_RX_MSDU_END 48u
#define WCN3990_HTT_RX_PAYLOAD 360u
#define WCN3990_HTT_RX_DONE (1u << 31)
#define WCN3990_HTT_FRAG_DESC_SIZE 72u

static inline void
wcn3990_htt_bank_command(uint8_t out[WCN3990_HTT_BANK_CMD_SIZE], uint64_t iova)
{
	memset(out, 0, WCN3990_HTT_BANK_CMD_SIZE);
	out[0] = 6;
	out[2] = 1;
	out[3] = WCN3990_HTT_FRAG_DESC_SIZE;
	wcn3990_wmi_put32(out + 4, (uint32_t)iova);
	wcn3990_wmi_put32(out + 8, (uint32_t)(iova >> 32));
	wcn3990_wmi_put32(out + 36, (WCN3990_WMI_MSDUS - 1) << 16);
	out[60] = 1;
}

static inline void
wcn3990_htt_ring_command(uint8_t out[WCN3990_HTT_RING_CMD_SIZE], uint32_t index, uint32_t ring,
    uint16_t entries, uint16_t fill, uint16_t buffer_size)
{
	const uint8_t offsets[] = { 74, WCN3990_HTT_RX_PAYLOAD / 4, 27, 37, 4, 26,
		WCN3990_HTT_RX_MSDU_START / 4, WCN3990_HTT_RX_MSDU_END / 4, WCN3990_HTT_RX_ATTENTION / 4, 2 };
	memset(out, 0, WCN3990_HTT_RING_CMD_SIZE);
	out[0] = 2;
	out[1] = 1;
	wcn3990_wmi_put32(out + 4, index);
	wcn3990_wmi_put32(out + 12, ring);
	wcn3990_wmi_put32(out + 20, (uint32_t)entries | (uint32_t)buffer_size << 16);

	wcn3990_wmi_put32(out + 24, 0x0fffu | (uint32_t)fill << 16);
	for (unsigned i = 0; i < sizeof(offsets); i++) {
		out[28 + i * 2] = offsets[i];
	}
}

/* Packed HTT 3.x TX_FRM header and 64-bit descriptor, followed by the
 * classification prefix. The payload itself is named by an MSDU fragment. */
#define WCN3990_HTT_DATA_HEADER 20u
#define WCN3990_HTT_DATA_PREFETCH 52u
#define WCN3990_HTT_DATA_CMD_SIZE (WCN3990_HTT_DATA_HEADER + WCN3990_HTT_DATA_PREFETCH)
#define WCN3990_HTT_ETHER_MIN 14u
#define WCN3990_HTT_ETHER_MAX 1514u
#define WCN3990_HTT_TX_TID_QOS_BE 0u
#define WCN3990_HTT_TX_TID_NON_QOS 16u
#define WCN3990_HTT_TX_SLOTS 32u

static inline int
wcn3990_htt_tx_alloc(uint32_t *busy)
{
	uint32_t free_mask = ~(*busy);
	if (free_mask == 0) {
		return -1;
	}
	unsigned slot = (unsigned)__builtin_ctz(free_mask);
	*busy |= 1u << slot;
	return (int)slot;
}

static inline void
wcn3990_htt_tx_free(uint32_t *busy, unsigned slot)
{
	if (slot < WCN3990_HTT_TX_SLOTS) {
		*busy &= ~(1u << slot);
	}
}

static inline unsigned
wcn3990_htt_tx_complete_mask(const uint8_t *data, unsigned length, uint32_t *busy, unsigned *status)
{
	if (length < 4 || data[0] != 7 || data[2] == 0 || data[2] > (length - 4) / 2) {
		return 0;
	}
	unsigned completed = 0;
	for (unsigned i = 0; i < data[2]; ++i) {
		uint16_t id = wcn3990_le16(data + 4 + i * 2);
		if (id < WCN3990_HTT_TX_SLOTS && (*busy & (1u << id)) != 0) {
			*busy &= ~(1u << id);
			completed++;
		}
	}
	if (completed != 0 && status != NULL) {
		*status = data[1] & 7;
	}
	return completed;
}

static inline void
wcn3990_htt_tx_fragment(uint8_t out[WCN3990_HTT_FRAG_DESC_SIZE], uint64_t address, uint16_t length)
{
	memset(out, 0, WCN3990_HTT_FRAG_DESC_SIZE);
	wcn3990_wmi_put32(out + 24, (uint32_t)address);
	wcn3990_wmi_put32(out + 28, (uint32_t)(address >> 32) | (uint32_t)length << 16);
}

static inline unsigned
wcn3990_htt_data_command_tid(uint8_t out[WCN3990_HTT_DATA_CMD_SIZE], uint16_t id, uint8_t vdev,
    uint64_t fragment, const uint8_t *ethernet, unsigned length, uint8_t tid)
{
	if (length < WCN3990_HTT_ETHER_MIN || length > WCN3990_HTT_ETHER_MAX ||
	    vdev >= 64 || tid > 31 || id >= WCN3990_WMI_MSDUS || fragment == 0 || (fragment & 7) != 0 ||
	    fragment > (UINT64_C(1) << 37) - WCN3990_HTT_FRAG_DESC_SIZE) {
		return 0;
	}
	unsigned copied = length < 50 ? length : 50;
	unsigned prefix = (copied + 3) & ~3u;
	memset(out, 0, WCN3990_HTT_DATA_HEADER + prefix);
	out[0] = 1;
	out[1] = 2u << 5;
	uint16_t flags = vdev | ((uint16_t)tid << 6) | (1u << 11);
	out[2] = (uint8_t)flags;
	out[3] = (uint8_t)(flags >> 8);
	wcn3990_wmi_put32(out + 4, length | (uint32_t)id << 16);
	wcn3990_wmi_put32(out + 8, (uint32_t)fragment);
	wcn3990_wmi_put32(out + 12, (uint32_t)(fragment >> 32));
	wcn3990_wmi_put32(out + 16, 0xffff);
	memcpy(out + WCN3990_HTT_DATA_HEADER, ethernet, copied);
	return WCN3990_HTT_DATA_HEADER + prefix;
}

static inline unsigned
wcn3990_htt_data_command(uint8_t out[WCN3990_HTT_DATA_CMD_SIZE], uint16_t id, uint8_t vdev,
    uint64_t fragment, const uint8_t *ethernet, unsigned length)
{
	return wcn3990_htt_data_command_tid(out, id, vdev, fragment, ethernet, length,
	    WCN3990_HTT_TX_TID_NON_QOS);
}

static inline bool
wcn3990_htt_data_completed(const uint8_t *data, unsigned length, uint16_t id, unsigned *status)
{
	if (length < 4 || data[0] != 7 || data[2] == 0 || data[2] > (length - 4) / 2) {
		return false;
	}
	for (unsigned i = 0; i < data[2]; ++i) {
		if (wcn3990_le16(data + 4 + i * 2) == id) {
			*status = data[1] & 7;
			return true;
		}
	}
	return false;
}

/* Validate the complete list before handing any DMA buffers back to firmware. */
static inline unsigned
wcn3990_htt_rx_slots(const uint8_t *data, unsigned length, uint32_t base,
    uint8_t slots[WCN3990_HTT_RX_SLOT_COUNT])
{
	if (length < WCN3990_HTT_RX_HEADER || data[0] != WCN3990_HTT_RX_IN_ORDER) {
		return 0;
	}
	unsigned count = wcn3990_le16(data + 6);
	if (count > WCN3990_HTT_RX_SLOT_COUNT || count > (length - WCN3990_HTT_RX_HEADER) / WCN3990_HTT_RX_ENTRY) {
		return 0;
	}
	uint32_t seen[(WCN3990_HTT_RX_SLOT_COUNT + 31) / 32] = { 0 };
	for (unsigned i = 0; i < count; ++i) {
		const uint8_t *entry = data + WCN3990_HTT_RX_HEADER + i * WCN3990_HTT_RX_ENTRY;
		uint32_t address = wcn3990_le32(entry);
		uint32_t offset = address - base;
		unsigned slot = offset / WCN3990_HTT_RX_STRIDE;
		if (wcn3990_le32(entry + 4) != 0 || address < base || slot >= WCN3990_HTT_RX_SLOT_COUNT ||
		    offset % WCN3990_HTT_RX_STRIDE != 0) {
			return 0;
		}
		uint32_t bit = 1u << (slot % 32);
		if (seen[slot / 32] & bit) {
			return 0;
		}
		seen[slot / 32] |= bit;
		slots[i] = (uint8_t)slot;
	}
	return count;
}

/* Convert a completed, unfragmented open-STA MSDU into an Ethernet frame.
 * WCN3990 v2 descriptors do not use extra L3 padding (ath10k). */
static inline unsigned
wcn3990_htt_rx_ethernet_ref(const uint8_t buffer[WCN3990_HTT_RX_STRIDE], unsigned length,
    const uint8_t station[6], const uint8_t bssid[6], uint8_t scratch[WCN3990_HTT_ETHER_MAX],
    const uint8_t **frame_out)
{
	const uint32_t bad = (3u << 8) | (1u << 13) | (3u << 16) | (1u << 24) | (0x1fu << 26);
	uint32_t attention = wcn3990_le32(buffer + WCN3990_HTT_RX_ATTENTION);
	uint32_t msdu_end = wcn3990_le32(buffer + WCN3990_HTT_RX_MSDU_END + 16);
	if ((attention & (bad | WCN3990_HTT_RX_DONE)) != WCN3990_HTT_RX_DONE ||
	    length > WCN3990_HTT_RX_STRIDE - WCN3990_HTT_RX_PAYLOAD) {
		return 0;
	}

	const uint8_t *frame = buffer + WCN3990_HTT_RX_PAYLOAD;
	unsigned format = (wcn3990_le32(buffer + WCN3990_HTT_RX_MSDU_START + 8) >> 8) & 3;
	const uint8_t *da, *sa, *type;
	unsigned header;
	if (format == 1) {
		static const uint8_t snap[] = { 0xaa, 0xaa, 3, 0, 0 };
		if ((msdu_end & (3u << 14)) != (3u << 14)) {
			return 0;
		}
		unsigned qos = frame[0] == 0x88 ? 2 : 0;
		header = 32 + qos;
		if (length < header || (frame[0] != 0x08 && frame[0] != 0x88) || (frame[1] & 0xc7) != 2 ||
		    (frame[22] & 15) != 0 || memcmp(frame + 10, bssid, 6) != 0 ||
		    memcmp(frame + 24 + qos, snap, sizeof(snap)) != 0 ||
		    (frame[29 + qos] != 0 && frame[29 + qos] != 0xf8)) {
			return 0;
		}
		da = frame + 4;
		sa = frame + 16;
		type = frame + 30 + qos;
	} else if (format == 2 && length >= WCN3990_HTT_ETHER_MIN) {
		header = WCN3990_HTT_ETHER_MIN;
		da = frame;
		sa = frame + 6;
		type = frame + 12;
	} else {
		return 0;
	}

	unsigned size = WCN3990_HTT_ETHER_MIN + length - header;
	if (size > WCN3990_HTT_ETHER_MAX || (!(da[0] & 1) && memcmp(da, station, 6) != 0) ||
	    (sa[0] & 1) || type[0] < 6) {
		return 0;
	}
	if (format == 2) {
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

static inline unsigned
wcn3990_htt_rx_ethernet(const uint8_t buffer[WCN3990_HTT_RX_STRIDE], unsigned length,
    const uint8_t station[6], const uint8_t bssid[6], uint8_t out[WCN3990_HTT_ETHER_MAX])
{
	const uint8_t *ref = NULL;
	unsigned size = wcn3990_htt_rx_ethernet_ref(buffer, length, station, bssid, out, &ref);
	if (size != 0 && ref != out) {
		memcpy(out, ref, size);
	}
	return size;
}

/* Packet-log records have a bounded 12-byte header; inspect metadata only. */
static inline bool
wcn3990_htt_txlog_record(const uint8_t *data, unsigned length, unsigned *type, unsigned *bytes)
{
	if (length < 12) {
		return false;
	}
	*type = wcn3990_le16(data + 4);
	*bytes = wcn3990_le16(data + 6);
	return *type != 0 && *bytes != 0 && *bytes <= length - 12;
}
