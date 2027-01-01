#ifndef WCN3990_AP_H
#define WCN3990_AP_H

#include <sys/board/ap.h>

enum {
	WCN3990_AP_STA_NONE = 0,
	WCN3990_AP_STA_AUTH,
	WCN3990_AP_STA_EAPOL_M1,
	WCN3990_AP_STA_EAPOL_M3,
	WCN3990_AP_STA_AUTHORIZED,
	WCN3990_AP_MGMT_DMA_OFF = 2048u,
	WCN3990_VDEV_PARAM_BCN_INTVAL = 3u,
	WCN3990_VDEV_PARAM_DTIM_PERIOD = 13u,
	WCN3990_VDEV_PARAM_DEF_KEYID = 33u,
	WCN3990_AP_EAPOL_RETRY_US = 1000000u,
	WCN3990_AP_EAPOL_MAX_RETRIES = 4u,
	WCN3990_AP_IDLE_TIMEOUT_US = 300000000ull,
};

_Static_assert(WCN3990_AP_MGMT_DMA_OFF + WCN3990_AP_BEACON_MAX <= WCN3990_GRANULE &&
    WCN3990_ASSOC_MAX_LENGTH <= WCN3990_AP_MGMT_DMA_OFF, "AP management DMA extent");

struct wcn3990_ap_client {
	bool used;
	bool peer_created;
	bool peer_mapped;
	bool authorized;
	bool assoc_confirmed;
	bool delete_confirmed;
	bool delete_pending;
	bool kickout;
	uint32_t assoc_status;
	bool qos;
	bool ht;
	uint8_t state;
	uint8_t aid;
	uint16_t peer_id;
	uint8_t mac[6];
	uint8_t anonce[32];
	uint8_t ptk[48];
	uint64_t replay;
	uint64_t eapol_deadline_us;
	uint64_t last_seen_us;
	unsigned eapol_retries;
};

static LCK_SPIN_DECLARE(wcn3990_ap_lock, &mpss_lock_group);

static struct {
	bool active;
	bool vdev_created;
	bool self_peer_created;
	bool self_peer_mapped;
	bool self_peer_deleting;
	bool self_peer_deleted;
	bool vdev_started;
	bool vdev_up;
	bool net_attached;
	uint16_t self_peer_id;
	uint32_t vdev_wait;
	uint32_t vdev_status;
	uint32_t channel;
	uint16_t frequency;
	uint16_t seq;
	uint32_t mgmt_desc;
	uint32_t mgmt_pending;
	uint32_t mgmt_status;
	unsigned diag_count, probe_diag_count;
	bool data_said;
	unsigned beacon_diagnostics;
	unsigned tx_diagnostics;
	unsigned eapol_diagnostics;
	struct wcn3990_ap_rx_queue rx_queue;
	unsigned rx_drop_diagnostics;
	uint32_t rx_frames;
	int32_t last_error;
	uint8_t ap_mac[6];
	uint8_t ssid[HAKIOS_AP_SSID_MAX];
	uint8_t ssid_len;
	uint8_t pmk[32];
	uint8_t gtk[16];
	uint8_t gtk_id;
	struct wcn3990_ap_client clients[WCN3990_AP_MAX_CLIENTS];
} wcn3990_ap;

static struct hakios_net_link wcn3990_ap_net = {
	.name = "WCN3990-AP",
	.unit = 2,
	.wireless = false,
	.poll_fast_us = 200,
};

static struct wcn3990_ap_client *
wcn3990_ap_find_client(const uint8_t mac[6])
{
	for (unsigned i = 0; i < WCN3990_AP_MAX_CLIENTS; i++) {
		if (wcn3990_ap.clients[i].used && memcmp(wcn3990_ap.clients[i].mac, mac, 6) == 0) {
			return &wcn3990_ap.clients[i];
		}
	}
	return NULL;
}

static struct wcn3990_ap_client *
wcn3990_ap_alloc_client(const uint8_t mac[6])
{
	struct wcn3990_ap_client *c = wcn3990_ap_find_client(mac);
	if (c != NULL) {
		return c;
	}
	for (unsigned i = 0; i < WCN3990_AP_MAX_CLIENTS; i++) {
		if (!wcn3990_ap.clients[i].used) {
			c = &wcn3990_ap.clients[i];
			memset(c, 0, sizeof(*c));
			c->used = true;
			c->aid = (uint8_t)(i + 1u);
			memcpy(c->mac, mac, 6);
			c->last_seen_us = now_us();
			return c;
		}
	}
	return NULL;
}

static bool
wcn3990_ap_drop_client(struct wcn3990_ap_client *c)
{
	if (!c->used) {
		return true;
	}
	c->authorized = false;
	c->state = WCN3990_AP_STA_NONE;
	c->eapol_deadline_us = 0u;
	memset(c->ptk, 0, sizeof(c->ptk));
	if (c->peer_created && wcn3990_transport_live()) {
		if (!c->delete_pending) {
			uint8_t del[WCN3990_PEER_DELETE_SIZE];
			wcn3990_ap_peer_delete(del, c->mac);
			c->delete_confirmed = false;
			c->delete_pending = wcn3990_wmi_command(WCN3990_WMI_PEER_DELETE, del, sizeof(del));
			if (!c->delete_pending) {
				return false;
			}
		}
		uint64_t deadline = now_us() + 500000u;
		while ((c->peer_mapped || (wcn3990_dma.sync_delete && !c->delete_confirmed)) &&
		    now_us() < deadline && wcn3990_station_poll()) {
			sleep_us(200);
		}
		if (c->peer_mapped || (wcn3990_dma.sync_delete && !c->delete_confirmed)) {
			return false;
		}
	}
	memset(c, 0, sizeof(*c));
	return true;
}

static bool
wcn3990_ap_wait_mgmt(void)
{
	uint64_t deadline = now_us() + 500000u;
	while (wcn3990_ap.mgmt_pending != 0u && now_us() < deadline) {
		if (!wcn3990_station_poll()) {
			return false;
		}
		sleep_us(200);
	}
	return wcn3990_ap.mgmt_pending == 0u;
}

static bool
wcn3990_ap_tx_mgmt(const uint8_t *frame, unsigned length)
{
	if (!wcn3990_transport_live() || !wcn3990_ce_dma_ok() ||
	    length < WCN3990_MGMT_HDR || length > WCN3990_AP_BEACON_MAX || !wcn3990_ap_wait_mgmt()) {
		return false;
	}
	vm_offset_t payload = wcn3990_dma.memory + WCN3990_MGMT_DMA + WCN3990_AP_MGMT_DMA_OFF;
	uint64_t iova = WCN3990_IOVA + WCN3990_MGMT_DMA + WCN3990_AP_MGMT_DMA_OFF;
	memcpy((void *)payload, frame, length);
	FlushPoC_DcacheRegion(payload, length);
	settle();
	uint8_t cmd[WCN3990_MGMT_TX_SIZE];
	uint32_t desc = 0x8000u | (++wcn3990_ap.mgmt_desc & 0x7fffu);
	unsigned size = wcn3990_ap_mgmt_tx(cmd, frame, length, iova, desc, wcn3990_ap.frequency);
	if (size == 0u || !wcn3990_wmi_command(WCN3990_WMI_MGMT_TX, cmd, size)) {
		return false;
	}
	wcn3990_ap.mgmt_pending = desc;
	return wcn3990_ap_wait_mgmt() && wcn3990_ap.mgmt_status == 0u;
}

static bool
wcn3990_ap_tx_raw(const uint8_t *frame, unsigned length, bool no_encrypt, bool qos)
{
	if (!wcn3990_transport_live() || !wcn3990_ce_dma_ok() || !wcn3990_ap.active ||
	    length < WCN3990_HTT_ETHER_MIN || length > WCN3990_HTT_ETHER_MAX) {
		return false;
	}
	int slot = wcn3990_htt_tx_alloc(&wcn3990_dma.data_tx_busy);
	if (slot < 0) {
		return false;
	}
	unsigned data_offset = WCN3990_DATA_DMA + (unsigned)slot * WCN3990_DATA_TX_STRIDE;
	vm_offset_t payload = wcn3990_dma.memory + data_offset;
	uint16_t id = (uint16_t)slot;
	unsigned frag_offset = WCN3990_HTT_FRAG_BANK + id * WCN3990_HTT_FRAG_DESC_SIZE;
	vm_offset_t fragment = wcn3990_dma.memory + frag_offset;
	memcpy((void *)payload, frame, length);
	uint8_t tid = qos && !no_encrypt && !(frame[0] & 1u) ?
	    WCN3990_HTT_TX_TID_QOS_BE : WCN3990_HTT_TX_TID_NON_QOS;
	uint8_t cmd[WCN3990_HTT_DATA_CMD_SIZE];
	unsigned size = wcn3990_htt_data_command_tid(cmd, id, WCN3990_AP_VDEV,
	    WCN3990_IOVA + frag_offset, frame, length, tid);
	if (size != 0u && no_encrypt) {
		cmd[1] |= 0x04u;
	}
	bool sent = false;
	if (size != 0u) {
		wcn3990_htt_tx_fragment((void *)fragment, WCN3990_IOVA + data_offset, (uint16_t)length);
		FlushPoC_DcacheRegion(payload, length);
		FlushPoC_DcacheRegion(fragment, WCN3990_HTT_FRAG_DESC_SIZE);
		settle();
		sent = wcn3990_htt_send(cmd, size);
	}
	if (!sent) {
		wcn3990_htt_tx_free(&wcn3990_dma.data_tx_busy, (unsigned)slot);
	}
	return sent;
}

static void
wcn3990_ap_send_m1(struct wcn3990_ap_client *c)
{
	uint8_t m1[WCN3990_AP_EAPOL_M1_LENGTH];
	wcn3990_ap_eapol_m1(m1, c->mac, wcn3990_ap.ap_mac, c->replay, c->anonce);
	bool sent = wcn3990_ap_tx_raw(m1, sizeof(m1), true, false);
	if (wcn3990_ap.eapol_diagnostics < 16u) {
		wcn3990_ap.eapol_diagnostics++;
		tell("WCN3990: SoftAP EAPOL M1 TX=%u retry=%u\n", sent, c->eapol_retries);
	}
	c->eapol_deadline_us = now_us() + WCN3990_AP_EAPOL_RETRY_US;
}

static void
wcn3990_ap_send_m3(struct wcn3990_ap_client *c)
{
	uint8_t m3[WCN3990_AP_EAPOL_M3_MAX];
	unsigned len = wcn3990_ap_eapol_m3(m3, c->mac, wcn3990_ap.ap_mac, c->replay,
	    c->anonce, c->ptk, wcn3990_ap.gtk, wcn3990_ap.gtk_id);
	bool sent = len != 0u && wcn3990_ap_tx_raw(m3, len, true, false);
	if (wcn3990_ap.eapol_diagnostics < 16u) {
		wcn3990_ap.eapol_diagnostics++;
		tell("WCN3990: SoftAP EAPOL M3 TX=%u retry=%u\n", sent, c->eapol_retries);
	}
	c->eapol_deadline_us = now_us() + WCN3990_AP_EAPOL_RETRY_US;
}

static void
wcn3990_ap_htt_event(const uint8_t *p, unsigned size)
{
	if (!wcn3990_ap.active && !wcn3990_ap.self_peer_created) {
		return;
	}
	uint8_t mac[6];
	uint16_t peer_id = 0;
	if (wcn3990_ap_peer_map(p, size, mac, &peer_id)) {
		if (wcn3990_ap.self_peer_created && memcmp(mac, wcn3990_ap.ap_mac, 6) == 0) {
			wcn3990_ap.self_peer_mapped = true;
			wcn3990_ap.self_peer_id = peer_id;
			return;
		}
		struct wcn3990_ap_client *c = wcn3990_ap_find_client(mac);
		if (c != NULL) {
			c->peer_mapped = true;
			c->peer_id = peer_id;
		}
		return;
	}
	if (wcn3990_ap_peer_unmap(p, size, &peer_id)) {
		if (wcn3990_ap.self_peer_mapped && wcn3990_ap.self_peer_id == peer_id) {
			wcn3990_ap.self_peer_mapped = false;
			return;
		}
		for (unsigned i = 0; i < WCN3990_AP_MAX_CLIENTS; i++) {
			if (wcn3990_ap.clients[i].used && wcn3990_ap.clients[i].peer_mapped &&
			    wcn3990_ap.clients[i].peer_id == peer_id) {
				wcn3990_ap.clients[i].peer_mapped = false;
				break;
			}
		}
	}
}

static void
wcn3990_ap_enqueue(const uint8_t *frame, unsigned length, bool eapol)
{
	if (!wcn3990_ap_rx_enqueue(&wcn3990_ap.rx_queue, frame, length, eapol) &&
	    wcn3990_ap.rx_drop_diagnostics < 4u) {
		wcn3990_ap.rx_drop_diagnostics++;
		tell("WCN3990: SoftAP RX queue drop bytes=%u EAPOL=%u\n", length, eapol);
	}
}

static bool
wcn3990_ap_wait_client(struct wcn3990_ap_client *c, bool assoc)
{
	uint64_t deadline = now_us() + 500000u;
	while (now_us() < deadline) {
		if (assoc ? (!wcn3990_dma.peer_assoc_conf || c->assoc_confirmed) : c->peer_mapped) {
			return !assoc || c->assoc_status == 0u;
		}
		if (!wcn3990_station_poll()) {
			break;
		}
		sleep_us(200);
	}
	return false;
}

static bool
wcn3990_ap_create_client_peer(struct wcn3990_ap_client *c)
{
	uint8_t pc[WCN3990_PEER_CREATE_SIZE];
	wcn3990_ap_peer_create(pc, c->mac);
	c->peer_created = wcn3990_wmi_command(WCN3990_WMI_PEER_CREATE, pc, sizeof(pc));
	return c->peer_created && wcn3990_ap_wait_client(c, false);
}

static bool
wcn3990_ap_wmi_event(uint32_t id, const uint8_t *p, unsigned size)
{
	struct wcn3990_mgmt_completion completion;
	if (id == WCN3990_WMI_MGMT_TX_COMPLETE && wcn3990_ap.mgmt_pending != 0u &&
	    wcn3990_mlme_tx_complete(p, size, wcn3990_ap.mgmt_pending, &completion)) {
		wcn3990_ap.mgmt_pending = 0u;
		wcn3990_ap.mgmt_status = completion.status;
		if (wcn3990_ap.tx_diagnostics < 16u) {
			wcn3990_ap.tx_diagnostics++;
			tell("WCN3990: SoftAP management TX status=%u\n", completion.status);
		}
		return true;
	}
	if (id == WCN3990_WMI_BCN_TX_STATUS && wcn3990_ap.vdev_created) {
		struct wcn3990_tlv fixed = { 0 };
		if (wcn3990_scan_tlvs(p, size, WMI_TAG_BCN_TX_STATUS, &fixed, NULL) &&
		    fixed.size >= 8u && wcn3990_le32(fixed.data) == WCN3990_AP_VDEV) {
			if (wcn3990_ap.beacon_diagnostics < 4u) {
				wcn3990_ap.beacon_diagnostics++;
				tell("WCN3990: SoftAP beacon TX status=%u\n", wcn3990_le32(fixed.data + 4));
			}
			return true;
		}
	}
	if (id == WCN3990_WMI_PEER_KICKOUT && wcn3990_ap.active) {
		struct wcn3990_tlv fixed = { 0 };
		if (wcn3990_scan_tlvs(p, size, WMI_TAG_PEER_KICKOUT, &fixed, NULL) && fixed.size >= 8u) {
			struct wcn3990_ap_client *c = wcn3990_ap_find_client(fixed.data);
			if (c != NULL && c->peer_created) {
				c->kickout = true;
			}
		}
	}
	if (id == WCN3990_WMI_PEER_ASSOC_CONF && wcn3990_ap.active) {
		struct wcn3990_tlv fixed = { 0 };
		if (wcn3990_scan_tlvs(p, size, WMI_TAG_PEER_ASSOC_CONF, &fixed, NULL) &&
		    fixed.size >= 16u && wcn3990_le32(fixed.data) == WCN3990_AP_VDEV) {
			struct wcn3990_ap_client *c = wcn3990_ap_find_client(fixed.data + 4);
			if (c != NULL) {
				c->assoc_status = wcn3990_le32(fixed.data + 12);
				c->assoc_confirmed = true;
			}
			return true;
		}
	}
	if (wcn3990_ap.self_peer_deleting && id == WCN3990_WMI_PEER_DELETE_RESPONSE &&
	    wcn3990_ap_peer_delete_response(p, size, wcn3990_ap.ap_mac)) {
		wcn3990_ap.self_peer_deleted = true;
		return true;
	}
	if (id == WCN3990_WMI_PEER_DELETE_RESPONSE) {
		for (unsigned i = 0; i < WCN3990_AP_MAX_CLIENTS; i++) {
			struct wcn3990_ap_client *c = &wcn3990_ap.clients[i];
			if (c->used && wcn3990_ap_peer_delete_response(p, size, c->mac)) {
				c->delete_confirmed = true;
				return true;
			}
		}
	}
	if (wcn3990_ap.vdev_wait != 0u && id == wcn3990_ap.vdev_wait) {
		uint32_t status = 0;
		if (wcn3990_ap_vdev_event(id, p, size, &status)) {
			wcn3990_ap.vdev_status = status;
			wcn3990_ap.vdev_wait = 0u;
			return true;
		}
	}
	if (!wcn3990_ap.active || id != WCN3990_WMI_MGMT_RX) {
		return false;
	}
	unsigned length = 0;
	const uint8_t *frame = wcn3990_ap_mgmt_rx(p, size, wcn3990_ap.frequency, wcn3990_ap.ap_mac, &length);
	if (frame == NULL) {
		struct wcn3990_tlv header = { 0 }, bytes = { 0 };
		if (wcn3990_ap.rx_drop_diagnostics < 4u &&
		    wcn3990_scan_tlvs(p, size, WMI_TAG_MGMT_RX, &header, &bytes) && header.size >= 40u &&
		    wcn3990_ap_mgmt_for_bss(bytes.data, bytes.size, wcn3990_ap.ap_mac)) {
			wcn3990_ap.rx_drop_diagnostics++;
			tell("WCN3990: SoftAP management RX rejected channel=%u status=%#x bytes=%u\n",
			    wcn3990_le32(header.data), wcn3990_le32(header.data + 20), wcn3990_le32(header.data + 16));
		}
		return false;
	}
	if (frame[0] == 0x40u) {
		uint8_t src[6];
		if (!wcn3990_ap_parse_probe_req(frame, length, wcn3990_ap.ssid, wcn3990_ap.ssid_len, src)) {
			return false;
		}
		if (wcn3990_ap.rx_queue.count >= WCN3990_AP_RX_QUEUE / 2u) {
			return true;
		}
	}
	wcn3990_ap_enqueue(frame, length, false);
	return true;
}

static void
wcn3990_ap_handle_mgmt(const uint8_t *frame, unsigned length)
{
	unsigned *count = frame[0] == 0x40u ? &wcn3990_ap.probe_diag_count : &wcn3990_ap.diag_count;
	if (*count < 8u) {
		(*count)++;
		tell("WCN3990: SoftAP management RX subtype=%#x length=%u\n", frame[0], length);
	}
	uint8_t src[6];
	if (wcn3990_ap_parse_probe_req(frame, length, wcn3990_ap.ssid, wcn3990_ap.ssid_len, src)) {
		uint8_t resp[WCN3990_AP_BEACON_MAX];
		unsigned rlen = wcn3990_ap_build_probe_resp(resp, src, wcn3990_ap.ap_mac,
		    wcn3990_ap.ssid, wcn3990_ap.ssid_len, wcn3990_ap.frequency, ++wcn3990_ap.seq);
		if (rlen != 0u) {
			(void)wcn3990_ap_tx_mgmt(resp, rlen);
		}
		return;
	}
	uint16_t alg = 0, seq_num = 0;
	if (wcn3990_ap_parse_auth_req(frame, length, wcn3990_ap.ap_mac, src, &alg, &seq_num)) {
		uint16_t status = 0u;
		if (alg != 0u) {
			status = 13u;
		} else if (seq_num != 1u) {
			status = 14u;
		} else {
			struct wcn3990_ap_client *c = wcn3990_ap_alloc_client(src);
			if (c == NULL) {
				status = 17u;
			} else {
				if ((c->peer_created && c->state != WCN3990_AP_STA_AUTH) || c->delete_pending) {
					c = wcn3990_ap_drop_client(c) ? wcn3990_ap_alloc_client(src) : NULL;
				}
				if (c == NULL || (c->peer_created ? !c->peer_mapped : !wcn3990_ap_create_client_peer(c))) {
					if (c != NULL) {
						wcn3990_ap_drop_client(c);
					}
					status = 17u;
				}
				if (status == 0u) {
					c->authorized = false;
					c->state = WCN3990_AP_STA_AUTH;
					c->last_seen_us = now_us();
				}
			}
		}
		uint8_t resp[WCN3990_AUTH_LENGTH];
		unsigned rlen = wcn3990_ap_build_auth_resp(resp, src, wcn3990_ap.ap_mac, status, ++wcn3990_ap.seq);
		bool sent = rlen != 0u && wcn3990_ap_tx_mgmt(resp, rlen);
		if (wcn3990_ap.diag_count < 8u) {
			wcn3990_ap.diag_count++;
			tell("WCN3990: SoftAP authentication status=%u TX=%u\n", status, sent);
		}
		return;
	}
	struct wcn3990_ap_assoc_req req;
	if (wcn3990_ap_parse_assoc_req(frame, length, wcn3990_ap.ap_mac, wcn3990_ap.ssid, wcn3990_ap.ssid_len, &req)) {
		struct wcn3990_ap_client *c = wcn3990_ap_find_client(req.sta_mac);
		uint16_t status = 0u;
		if (c == NULL) {
			status = 1u;
		} else if (!req.has_rsn) {
			status = 40u;
		} else if (c->state == WCN3990_AP_STA_EAPOL_M1 && c->peer_mapped && !c->delete_pending) {
			uint8_t resp[WCN3990_AP_ASSOC_RESP_MAX];
			unsigned rlen = wcn3990_ap_build_assoc_resp(resp, req.sta_mac, wcn3990_ap.ap_mac,
			    req.reassoc, 0u, c->aid, wcn3990_ap.frequency, c->ht, c->qos, ++wcn3990_ap.seq);
			if (rlen != 0u && wcn3990_ap_tx_mgmt(resp, rlen)) {
				wcn3990_ap_send_m1(c);
			}
			return;
		} else {
			if (!c->peer_mapped || c->state != WCN3990_AP_STA_AUTH) {
				status = 17u;
			} else {
				c->qos = req.qos;
				c->ht = req.ht;
				uint8_t pa[WCN3990_PEER_ASSOC_SIZE];
				unsigned plen = wcn3990_ap_peer_assoc(pa, c->mac, c->aid, req.capability,
				    req.rates, req.rate_count, WCN3990_PEER_FLAG_NEED_PTK_4WAY,
				    wcn3990_ap.frequency, req.qos, req.ht, req.ht_caps);
				c->assoc_confirmed = false;
				c->assoc_status = 0u;
				if (plen == 0u || !wcn3990_wmi_command(WCN3990_WMI_PEER_ASSOC, pa, plen) ||
				    !wcn3990_ap_wait_client(c, true)) {
					status = 17u;
				}
			}
		}
		uint8_t resp[WCN3990_AP_ASSOC_RESP_MAX];
		unsigned rlen = wcn3990_ap_build_assoc_resp(resp, req.sta_mac, wcn3990_ap.ap_mac,
		    req.reassoc, status, c != NULL ? c->aid : 0u, wcn3990_ap.frequency,
		    req.ht, req.qos, ++wcn3990_ap.seq);
		bool response_sent = rlen != 0u && wcn3990_ap_tx_mgmt(resp, rlen);
		if (status == 0u && c != NULL && response_sent) {
			read_random(c->anonce, sizeof(c->anonce));
			c->replay = 1u;
			c->eapol_retries = 0u;
			c->state = WCN3990_AP_STA_EAPOL_M1;
			c->last_seen_us = now_us();
			wcn3990_ap_send_m1(c);
			tell("WCN3990: SoftAP client %02x:%02x:%02x:%02x:%02x:%02x associated (aid=%u)\n",
			    c->mac[0], c->mac[1], c->mac[2], c->mac[3], c->mac[4], c->mac[5], c->aid);
		} else if (c != NULL) {
			wcn3990_ap_drop_client(c);
		}
		return;
	}
	if (wcn3990_ap_parse_deauth_disassoc(frame, length, wcn3990_ap.ap_mac, src)) {
		struct wcn3990_ap_client *c = wcn3990_ap_find_client(src);
		if (c != NULL) {
			tell("WCN3990: SoftAP client %02x:%02x:%02x:%02x:%02x:%02x disconnected\n",
			    src[0], src[1], src[2], src[3], src[4], src[5]);
			wcn3990_ap_drop_client(c);
		}
		return;
	}
	return;
}

static void
wcn3990_ap_data_rx(const uint8_t *buffer, unsigned length)
{
	if (!wcn3990_ap.active) {
		return;
	}
	uint8_t scratch[WCN3990_HTT_ETHER_MAX];
	const uint8_t *frame = NULL;
	unsigned size = wcn3990_ap_htt_rx_ethernet(buffer, length, wcn3990_ap.ap_mac, scratch, &frame);
	if (size < WCN3990_HTT_ETHER_MIN) {
		return;
	}
	struct wcn3990_ap_client *c = wcn3990_ap_find_client(frame + 6);
	if (c == NULL) {
		return;
	}
	c->last_seen_us = now_us();
	wcn3990_ap.rx_frames++;
	if (frame[12] == 0x88u && frame[13] == 0x8eu) {
		wcn3990_ap_enqueue(frame, size, true);
		return;
	}
	if (!c->authorized) {
		return;
	}
	if (!(frame[0] & 1u)) {
		struct wcn3990_ap_client *dst = wcn3990_ap_find_client(frame);
		if (dst != NULL && dst->authorized && dst != c) {
			(void)wcn3990_ap_tx_raw(frame, size, false, dst->qos);
			return;
		}
	}
	if (!wcn3990_ap.data_said) {
		wcn3990_ap.data_said = true;
		tell("WCN3990: SoftAP authorized data RX ethertype=%02x%02x bytes=%u\n", frame[12], frame[13], size);
	}
	hakios_net_input_unit(2u, frame, size);
}

static void
wcn3990_ap_handle_eapol(const uint8_t *frame, unsigned size)
{
	struct wcn3990_ap_client *c = wcn3990_ap_find_client(frame + 6);
	if (c == NULL) {
		return;
	}
	if (frame[12] == 0x88u && frame[13] == 0x8eu) {
		if (wcn3990_ap.eapol_diagnostics < 16u) {
			wcn3990_ap.eapol_diagnostics++;
			tell("WCN3990: SoftAP EAPOL RX state=%u bytes=%u\n", c->state, size);
		}
		if (c->state == WCN3990_AP_STA_EAPOL_M1) {
			uint8_t ptk[48];
			if (wcn3990_ap_eapol_parse_m2(frame, size, c->mac, wcn3990_ap.ap_mac,
			    c->replay, wcn3990_ap.pmk, c->anonce, ptk, NULL)) {
				memcpy(c->ptk, ptk, sizeof(ptk));
				memset(ptk, 0, sizeof(ptk));
				c->replay++;
				c->eapol_retries = 0u;
				c->state = WCN3990_AP_STA_EAPOL_M3;
				wcn3990_ap_send_m3(c);
			}
		} else if (c->state == WCN3990_AP_STA_EAPOL_M3) {
			if (wcn3990_ap_eapol_parse_m4(frame, size, c->mac, wcn3990_ap.ap_mac,
			    c->replay, c->ptk)) {
				uint8_t kcmd[WCN3990_INSTALL_KEY_MAX];
				unsigned klen = wcn3990_wmi_install_key(kcmd, WCN3990_AP_VDEV, c->mac, 0u,
				    WCN3990_KEY_PAIRWISE, WCN3990_CIPHER_AES_CCM, NULL, c->ptk + 32, 16u);
				uint8_t acmd[WCN3990_PEER_PARAM_SIZE];
				wcn3990_wmi_peer_authorize(acmd, WCN3990_AP_VDEV, c->mac, 1u);
				if (klen != 0u &&
				    wcn3990_wmi_command(WCN3990_WMI_VDEV_INSTALL_KEY, kcmd, klen) &&
				    wcn3990_wmi_command(WCN3990_WMI_PEER_SET_PARAM, acmd, sizeof(acmd))) {
					c->state = WCN3990_AP_STA_AUTHORIZED;
					c->authorized = true;
					c->eapol_deadline_us = 0u;
					tell("WCN3990: SoftAP client %02x:%02x:%02x:%02x:%02x:%02x authorized\n",
					    c->mac[0], c->mac[1], c->mac[2], c->mac[3], c->mac[4], c->mac[5]);
				}
			}
		}
		return;
	}
}

static void
wcn3990_ap_tick_locked(void)
{
	if (!wcn3990_ap.active) {
		return;
	}
	struct wcn3990_ap_rx_entry entry;
	for (unsigned i = 0; i < WCN3990_AP_RX_QUEUE && wcn3990_ap_rx_dequeue(&wcn3990_ap.rx_queue, &entry); i++) {
		if (entry.eapol) {
			wcn3990_ap_handle_eapol(entry.frame, entry.length);
		} else {
			wcn3990_ap_handle_mgmt(entry.frame, entry.length);
		}
	}

	uint64_t now = now_us();
	for (unsigned i = 0; i < WCN3990_AP_MAX_CLIENTS; i++) {
		struct wcn3990_ap_client *c = &wcn3990_ap.clients[i];
		if (!c->used) {
			continue;
		}
		if (c->kickout || (c->state == WCN3990_AP_STA_NONE && c->peer_created)) {
			if (!c->delete_pending || (!c->peer_mapped && (!wcn3990_dma.sync_delete || c->delete_confirmed))) {
				wcn3990_ap_drop_client(c);
			}
			continue;
		}
		if ((c->state == WCN3990_AP_STA_EAPOL_M1 || c->state == WCN3990_AP_STA_EAPOL_M3) &&
		    c->eapol_deadline_us != 0u && now >= c->eapol_deadline_us) {
			if (c->eapol_retries >= WCN3990_AP_EAPOL_MAX_RETRIES) {
				uint8_t deauth[WCN3990_AP_DEAUTH_LENGTH];
				unsigned dlen = wcn3990_ap_build_deauth(deauth, c->mac, wcn3990_ap.ap_mac,
				    15u, ++wcn3990_ap.seq);
				(void)wcn3990_ap_tx_mgmt(deauth, dlen);
				wcn3990_ap_drop_client(c);
				continue;
			}
			c->eapol_retries++;
			if (c->state == WCN3990_AP_STA_EAPOL_M1) {
				wcn3990_ap_send_m1(c);
			} else {
				wcn3990_ap_send_m3(c);
			}
		} else if (now - c->last_seen_us > WCN3990_AP_IDLE_TIMEOUT_US) {
			uint8_t deauth[WCN3990_AP_DEAUTH_LENGTH];
			unsigned dlen = wcn3990_ap_build_deauth(deauth, c->mac, wcn3990_ap.ap_mac,
			    4u, ++wcn3990_ap.seq);
			(void)wcn3990_ap_tx_mgmt(deauth, dlen);
			wcn3990_ap_drop_client(c);
		}
	}
}

static bool
wcn3990_ap_vdev_wait_locked(uint32_t event_id)
{
	wcn3990_ap.vdev_wait = event_id;
	wcn3990_ap.vdev_status = 1u;
	uint64_t deadline = now_us() + 2000000u;
	while (wcn3990_ap.vdev_wait != 0u && now_us() < deadline) {
		if (!wcn3990_station_poll()) {
			break;
		}
		sleep_ms(2);
	}
	bool ok = wcn3990_ap.vdev_wait == 0u && wcn3990_ap.vdev_status == 0u;
	wcn3990_ap.vdev_wait = 0u;
	return ok;
}

static bool
wcn3990_ap_wait_self_peer_locked(bool want_mapped)
{
	uint64_t deadline = now_us() + 2000000u;
	while (now_us() < deadline) {
		if (want_mapped) {
			if (wcn3990_ap.self_peer_mapped) {
				return true;
			}
		} else {
			bool del_done = !wcn3990_dma.sync_delete || wcn3990_ap.self_peer_deleted;
			if (!wcn3990_ap.self_peer_mapped && del_done) {
				return true;
			}
		}
		if (!wcn3990_station_poll()) {
			break;
		}
		sleep_ms(2);
	}
	return want_mapped ? wcn3990_ap.self_peer_mapped :
	       !wcn3990_ap.self_peer_mapped && (!wcn3990_dma.sync_delete || wcn3990_ap.self_peer_deleted);
}

static int
wcn3990_ap_stop_locked(void)
{
	if (!wcn3990_ap.active && !wcn3990_ap.vdev_created && !wcn3990_ap.self_peer_created) {
		return 0;
	}
	lck_spin_lock(&wcn3990_ap_lock);
	wcn3990_ap.active = false;
	wcn3990_ap.rx_queue.count = 0u;
	wcn3990_ap.rx_queue.head = 0u;
	lck_spin_unlock(&wcn3990_ap_lock);
	hakios_net_link_state_unit(2u, false);

	for (unsigned i = 0; i < WCN3990_AP_MAX_CLIENTS; i++) {
		struct wcn3990_ap_client *c = &wcn3990_ap.clients[i];
		if (c->used) {
			if (wcn3990_transport_live() && !c->delete_pending && c->state != WCN3990_AP_STA_NONE) {
				uint8_t deauth[WCN3990_AP_DEAUTH_LENGTH];
				unsigned dlen = wcn3990_ap_build_deauth(deauth, c->mac, wcn3990_ap.ap_mac,
				    3u, ++wcn3990_ap.seq);
				(void)wcn3990_ap_tx_mgmt(deauth, dlen);
			}
			if (!wcn3990_ap_drop_client(c) && wcn3990_transport_live()) {
				return EIO;
			}
		}
	}
	if (wcn3990_transport_live()) {
		if (wcn3990_ap.vdev_up) {
			uint8_t down[WCN3990_VDEV_DOWN_SIZE];
			wcn3990_ap_vdev_down(down);
			if (!wcn3990_wmi_command(WCN3990_WMI_VDEV_DOWN, down, sizeof(down))) {
				return EIO;
			}
			wcn3990_ap.vdev_up = false;
		}
		if (wcn3990_ap.vdev_started) {
			uint8_t stop[WCN3990_VDEV_STOP_SIZE];
			wcn3990_ap_vdev_stop(stop);
			if (!wcn3990_wmi_command(WCN3990_WMI_VDEV_STOP, stop, sizeof(stop)) ||
			    !wcn3990_ap_vdev_wait_locked(WCN3990_WMI_VDEV_STOPPED)) {
				return EIO;
			}
			wcn3990_ap.vdev_started = false;
		}
		if (wcn3990_ap.self_peer_created) {
			if (!wcn3990_ap.self_peer_deleting) {
				uint8_t del[WCN3990_PEER_DELETE_SIZE];
				wcn3990_ap_peer_delete(del, wcn3990_ap.ap_mac);
				wcn3990_ap.self_peer_deleted = false;
				if (!wcn3990_wmi_command(WCN3990_WMI_PEER_DELETE, del, sizeof(del))) {
					return EIO;
				}
				wcn3990_ap.self_peer_deleting = true;
			}
			if (!wcn3990_ap_wait_self_peer_locked(false)) {
				return EIO;
			}
			wcn3990_ap.self_peer_deleting = false;
			wcn3990_ap.self_peer_created = false;
		}
		if (wcn3990_ap.vdev_created) {
			uint8_t del[WCN3990_VDEV_DELETE_SIZE];
			wcn3990_ap_vdev_delete(del);
			if (!wcn3990_wmi_command(WCN3990_WMI_VDEV_DELETE, del, sizeof(del))) {
				return EIO;
			}
		}
	}
	lck_spin_lock(&wcn3990_ap_lock);
	wcn3990_ap.vdev_created = false;
	wcn3990_ap.self_peer_created = false;
	wcn3990_ap.self_peer_mapped = false;
	wcn3990_ap.self_peer_deleting = false;
	wcn3990_ap.self_peer_deleted = false;
	wcn3990_ap.self_peer_id = 0u;
	wcn3990_ap.vdev_started = false;
	wcn3990_ap.vdev_up = false;
	memset(wcn3990_ap.pmk, 0, sizeof(wcn3990_ap.pmk));
	memset(wcn3990_ap.gtk, 0, sizeof(wcn3990_ap.gtk));
	lck_spin_unlock(&wcn3990_ap_lock);
	tell("WCN3990: SoftAP stopped\n");
	return 0;
}

static void
wcn3990_ap_reset_transport(void)
{
	wcn3990_ap.mgmt_pending = 0u;
}

static bool
wcn3990_ap_has_authorized_client(void)
{
	for (unsigned i = 0; i < WCN3990_AP_MAX_CLIENTS; i++) {
		if (wcn3990_ap.clients[i].used && wcn3990_ap.clients[i].authorized) {
			return true;
		}
	}
	return false;
}

static bool
wcn3990_ap_tx(mbuf_t packet, size_t length)
{
	if (length < WCN3990_HTT_ETHER_MIN || length > HAKIOS_NET_FRAME_MAX) {
		return false;
	}
	uint8_t frame[HAKIOS_NET_FRAME_MAX];
	if (mbuf_copydata(packet, 0, length, frame) != 0) {
		return false;
	}
	lck_mtx_lock(&dsp_lock);
	bool sent = false;
	if (wcn3990_ap.active) {
		bool qos = false;
		if (!(frame[0] & 1u)) {
			struct wcn3990_ap_client *c = wcn3990_ap_find_client(frame);
			if (c == NULL || !c->authorized) {
				lck_mtx_unlock(&dsp_lock);
				return false;
			}
			qos = c->qos;
		} else if (!wcn3990_ap.self_peer_mapped || !wcn3990_ap_has_authorized_client()) {
			lck_mtx_unlock(&dsp_lock);
			return false;
		}
		sent = wcn3990_ap_tx_raw(frame, (unsigned)length, false, qos);
	}
	lck_mtx_unlock(&dsp_lock);
	return sent;
}

static int
wcn3990_ap_start(const struct hakios_ap_config *cfg)
{
	if (cfg == NULL || cfg->ssid_len == 0u || cfg->ssid_len > HAKIOS_AP_SSID_MAX ||
	    cfg->pass_len < HAKIOS_AP_PASS_MIN || cfg->pass_len > HAKIOS_AP_PASS_MAX) {
		return EINVAL;
	}
	uint8_t pmk[32];
	wcn3990_wpa_pbkdf2_sha1(cfg->passphrase, cfg->pass_len, cfg->ssid, cfg->ssid_len, pmk);

	lck_mtx_lock(&dsp_lock);
	if (!wcn3990_transport_live() || !wcn3990_sta.published || wcn3990_sta.scan_blocked) {
		lck_mtx_unlock(&dsp_lock);
		memset(pmk, 0, sizeof(pmk));
		return ENXIO;
	}
	if (wcn3990_switch.frequency != 0u) {
		lck_mtx_unlock(&dsp_lock);
		memset(pmk, 0, sizeof(pmk));
		return EBUSY;
	}
	if (wcn3990_ap_stop_locked() != 0 || !wcn3990_ap_wait_mgmt()) {
		lck_mtx_unlock(&dsp_lock);
		memset(pmk, 0, sizeof(pmk));
		return EIO;
	}

	uint16_t freq = 0u;
	if (cfg->channel != 0u) {
		freq = wcn3990_ap_channel_frequency(cfg->channel);
	} else if (os_atomic_load(&wcn3990_sta.phase, acquire) == HAKIOS_STA_JOINED &&
	           wcn3990_link_bss.frequency != 0u && !wcn3990_dfs_channel(wcn3990_link_bss.frequency)) {
		freq = wcn3990_link_bss.frequency;
	}
	if (freq == 0u && cfg->channel == 0u) {
		freq = 2437u;
	}
	if (!wcn3990_auth_channel(freq) ||
	    (os_atomic_load(&wcn3990_sta.phase, acquire) == HAKIOS_STA_JOINED &&
	    wcn3990_link_bss.frequency != freq)) {
		lck_mtx_unlock(&dsp_lock);
		memset(pmk, 0, sizeof(pmk));
		return EINVAL;
	}
	unsigned channel = wcn3990_ap_channel_number(freq);
	uint8_t ap_mac[6];
	wcn3990_ap_mac_from_sta(ap_mac, wcn3990_net.address);

	int err = EIO;
	unsigned streams = wcn3990_dma.rf_chains >= 2 ? 2u : 1u;
	bool sta_joined = os_atomic_load(&wcn3990_sta.phase, acquire) == HAKIOS_STA_JOINED;
	uint32_t domain = wcn3990_reg.sta_domain;
	uint16_t center = freq;
	uint32_t phymode = freq < 3000u ? WCN3990_MODE_11NG_HT20 : WCN3990_MODE_11NA_HT20;
	if (!wcn3990_scan_has_channel(freq) ||
	    (wcn3990_reg.dfs && !wcn3990_station_channel_allowed(freq))) {
		err = EINVAL;
		goto fail;
	}
	if (sta_joined) {
		struct wcn3990_bss_phy phy;
		wcn3990_bss_phy_parse(&wcn3990_link_bss, streams, &phy);
		center = phy.center_freq1;
		if (phy.phymode >= WCN3990_MODE_11NA_HT20) {
			phymode = phy.phymode;
		} else {
			phy.phymode = phymode;
		}
		uint8_t ps[WCN3990_STA_POWER_SAVE_SIZE];
		wcn3990_sta_power_save(ps, false);
		if (domain == 0u || !wcn3990_wmi_command(WCN3990_WMI_STA_POWER_SAVE, ps, sizeof(ps)) ||
		    !wcn3990_send_channels_phy(freq, &phy)) {
			goto fail;
		}
		wcn3990_ps_mode = 0;
	} else {
		if (wcn3990_reg.domain != 0u) {
			domain = wcn3990_reg.domain;
			if (!wcn3990_station_channel_allowed(freq)) {
				err = EINVAL;
				goto fail;
			}
		} else {
			uint8_t reg[WCN3990_PDEV_REGDOMAIN_SIZE];
			if (!wcn3990_auth_regdomain(reg, wcn3990_dma.eeprom_rd) ||
			    !wcn3990_wmi_command(WCN3990_WMI_PDEV_REGDOMAIN, reg, sizeof(reg))) {
				goto fail;
			}
			domain = wcn3990_le32(reg + 8);
		}
		if (!wcn3990_send_channels(freq, true)) {
			goto fail;
		}
	}
	wcn3990_ap.beacon_diagnostics = 0u;
	wcn3990_ap.tx_diagnostics = 0u;
	wcn3990_ap.eapol_diagnostics = 0u;
	tell("WCN3990: SoftAP radio primary=%u center=%u mode=%u domain=%#x STA=%u\n",
	    freq, center, phymode, domain, sta_joined);

	lck_spin_lock(&wcn3990_ap_lock);
	memcpy(wcn3990_ap.ap_mac, ap_mac, 6);
	lck_spin_unlock(&wcn3990_ap_lock);

	uint8_t vc[WCN3990_VDEV_CREATE_SIZE];
	unsigned vc_len = wcn3990_ap_vdev_create(vc, ap_mac, wcn3990_auth_enabled(), streams);
	if (!wcn3990_wmi_command(WCN3990_WMI_VDEV_CREATE, vc, vc_len)) {
		goto fail;
	}
	wcn3990_ap.vdev_created = true;

	uint8_t sp[WCN3990_PEER_CREATE_SIZE];
	wcn3990_ap_peer_create(sp, ap_mac);
	wcn3990_ap.self_peer_mapped = false;
	wcn3990_ap.self_peer_id = 0u;
	wcn3990_ap.self_peer_created = wcn3990_wmi_command(WCN3990_WMI_PEER_CREATE, sp, sizeof(sp));
	if (!wcn3990_ap.self_peer_created || !wcn3990_ap_wait_self_peer_locked(true)) {
		goto fail;
	}

	uint8_t vs[WCN3990_VDEV_START_SIZE];
	wcn3990_ap_vdev_start(vs, cfg->ssid, cfg->ssid_len, freq, center, phymode, domain, streams);
	wcn3990_ap.vdev_started = wcn3990_wmi_command(WCN3990_WMI_VDEV_START, vs, sizeof(vs));
	if (!wcn3990_ap.vdev_started || !wcn3990_ap_vdev_wait_locked(WCN3990_WMI_VDEV_START_RESPONSE)) {
		goto fail;
	}

	uint8_t param[WCN3990_VDEV_SET_PARAM_SIZE];
	wcn3990_ap_vdev_set_param(param, WCN3990_VDEV_PARAM_BCN_INTVAL, 100u);
	if (!wcn3990_wmi_command(WCN3990_WMI_VDEV_SET_PARAM, param, sizeof(param))) {
		goto fail;
	}
	wcn3990_ap_vdev_set_param(param, WCN3990_VDEV_PARAM_DTIM_PERIOD, 2u);
	if (!wcn3990_wmi_command(WCN3990_WMI_VDEV_SET_PARAM, param, sizeof(param))) {
		goto fail;
	}

	uint8_t bcn[WCN3990_AP_BEACON_MAX];
	uint32_t tim_off = 0u;
	unsigned bcn_len = wcn3990_ap_build_beacon(bcn, ap_mac, cfg->ssid, cfg->ssid_len, freq, &tim_off);
	uint8_t tmpl[WCN3990_AP_TMPL_CMD_MAX];
	unsigned tlen = wcn3990_ap_bcn_tmpl(tmpl, bcn, bcn_len, tim_off);
	if (tlen == 0u || !wcn3990_wmi_command(WCN3990_WMI_BCN_TMPL, tmpl, tlen)) {
		goto fail;
	}
	static const uint8_t bcast[6] = { 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu };
	unsigned prb_len = wcn3990_ap_build_probe_resp(bcn, bcast, ap_mac, cfg->ssid, cfg->ssid_len, freq, 0u);
	tlen = wcn3990_ap_prb_tmpl(tmpl, bcn, prb_len);
	if (tlen == 0u || !wcn3990_wmi_command(WCN3990_WMI_PRB_TMPL, tmpl, tlen)) {
		goto fail;
	}

	uint8_t up[WCN3990_VDEV_UP_SIZE];
	wcn3990_ap_vdev_up(up, ap_mac);
	if (!wcn3990_wmi_command(WCN3990_WMI_VDEV_UP, up, sizeof(up))) {
		goto fail;
	}
	wcn3990_ap.vdev_up = true;

	read_random(wcn3990_ap.gtk, sizeof(wcn3990_ap.gtk));
	wcn3990_ap.gtk_id = 1u;
	uint8_t kcmd[WCN3990_INSTALL_KEY_MAX];
	unsigned klen = wcn3990_wmi_install_key(kcmd, WCN3990_AP_VDEV, ap_mac, wcn3990_ap.gtk_id,
	    WCN3990_KEY_GROUP, WCN3990_CIPHER_AES_CCM, NULL, wcn3990_ap.gtk, sizeof(wcn3990_ap.gtk));
	if (klen == 0u || !wcn3990_wmi_command(WCN3990_WMI_VDEV_INSTALL_KEY, kcmd, klen)) {
		goto fail;
	}
	wcn3990_ap_vdev_set_param(param, WCN3990_VDEV_PARAM_DEF_KEYID, wcn3990_ap.gtk_id);
	if (!wcn3990_wmi_command(WCN3990_WMI_VDEV_SET_PARAM, param, sizeof(param))) {
		goto fail;
	}

	lck_spin_lock(&wcn3990_ap_lock);
	memcpy(wcn3990_ap.ap_mac, ap_mac, 6);
	memcpy(wcn3990_ap.ssid, cfg->ssid, cfg->ssid_len);
	wcn3990_ap.ssid_len = cfg->ssid_len;
	memcpy(wcn3990_ap.pmk, pmk, sizeof(pmk));
	wcn3990_ap.channel = channel;
	wcn3990_ap.frequency = freq;
	wcn3990_ap.last_error = 0;
	wcn3990_ap.diag_count = 0;
	wcn3990_ap.probe_diag_count = 0;
	wcn3990_ap.rx_drop_diagnostics = 0;
	wcn3990_ap.data_said = false;
	wcn3990_ap.active = true;
	lck_spin_unlock(&wcn3990_ap_lock);
	memset(pmk, 0, sizeof(pmk));

	bool need_attach = !wcn3990_ap.net_attached;
	if (need_attach) {
		memcpy(wcn3990_ap_net.address, ap_mac, 6);
		wcn3990_ap_net.transmit = wcn3990_ap_tx;
		wcn3990_ap_net.up = true;
		wcn3990_ap.net_attached = true;
	}
	lck_mtx_unlock(&dsp_lock);

	if (need_attach) {
		(void)hakios_net_attach(&wcn3990_ap_net);
	} else {
		hakios_net_link_state_unit(2u, true);
	}
	tell("WCN3990: SoftAP started SSID=\"%.*s\" ch=%u (%u MHz) BSSID=%02x:%02x:%02x:%02x:%02x:%02x\n",
	    (int)cfg->ssid_len, (const char *)cfg->ssid, channel, freq,
	    ap_mac[0], ap_mac[1], ap_mac[2], ap_mac[3], ap_mac[4], ap_mac[5]);
	return 0;

fail:
	wcn3990_ap.last_error = err;
	wcn3990_ap_stop_locked();
	lck_mtx_unlock(&dsp_lock);
	memset(pmk, 0, sizeof(pmk));
	tell("WCN3990: SoftAP start failed (%d)\n", err);
	return err;
}

static int
wcn3990_ap_stop(void)
{
	lck_mtx_lock(&dsp_lock);
	int err = wcn3990_ap_stop_locked();
	lck_mtx_unlock(&dsp_lock);
	return err;
}

static void
wcn3990_ap_status(struct hakios_ap_status *st)
{
	memset(st, 0, sizeof(*st));
	lck_spin_lock(&wcn3990_ap_lock);
	st->active = wcn3990_ap.active ? 1u : 0u;
	st->channel = wcn3990_ap.channel;
	st->frequency = wcn3990_ap.frequency;
	st->last_error = wcn3990_ap.last_error;
	memcpy(st->bssid, wcn3990_ap.ap_mac, 6);
	st->ssid_len = wcn3990_ap.ssid_len;
	memcpy(st->ssid, wcn3990_ap.ssid, st->ssid_len);
	unsigned n = 0u;
	for (unsigned i = 0; i < WCN3990_AP_MAX_CLIENTS; i++) {
		if (wcn3990_ap.clients[i].used && wcn3990_ap.clients[i].authorized) {
			memcpy(st->clients[n++], wcn3990_ap.clients[i].mac, 6);
		}
	}
	st->client_count = n;
	lck_spin_unlock(&wcn3990_ap_lock);
}

static const struct hakios_ap_ops wcn3990_ap_ops = {
	.start = wcn3990_ap_start,
	.stop = wcn3990_ap_stop,
	.status = wcn3990_ap_status,
};

#endif
