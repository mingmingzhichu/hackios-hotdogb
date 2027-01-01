/* SERVREG notifier client on the MSS QRTR worker. */
#define WCN3990_SERVREG_NOTIF 66
#define WCN3990_SERVREG_REGISTER 0x20
#define WCN3990_SERVREG_STATE 0x22
#define WCN3990_SERVREG_ACK 0x23
#define WCN3990_PD_UP 0x1fffffffu
#define WCN3990_PD_DOWN 0x0fffffffu

static struct wcn3990_pd {
	const char *name;
	uint16_t registration;
	uint32_t state;
	uint64_t retry_at;
	unsigned attempts;
	bool state_valid, registered;
} wcn3990_domains[] = {
	{ .name = "msm/modem/root_pd" },
	{ .name = "msm/modem/wlan_pd" },
};
static struct hakios_qrtr_port *wcn3990_pdr_port;
static uint32_t wcn3990_pdr_node, wcn3990_pdr_peer;
static uint16_t wcn3990_pdr_transaction;
static bool wcn3990_wlan_pd_lost;
static bool wcn3990_wlan_pd_restarted;

static unsigned
wcn3990_pdr_tlv(uint8_t *out, uint8_t type, const void *data, uint16_t size)
{
	out[0] = type;
	out[1] = (uint8_t)size;
	out[2] = (uint8_t)(size >> 8);
	memcpy(out + 3, data, size);
	return 3 + size;
}

static uint16_t
wcn3990_pdr_send(uint8_t message, const char *path, const uint8_t *indication)
{
	uint8_t packet[7 + 3 + 64 + 3 + 2] = { 0 };
	uint16_t txn = ++wcn3990_pdr_transaction;
	unsigned at = 7;

	if (txn == 0) {
		txn = ++wcn3990_pdr_transaction;
	}
	if (message == WCN3990_SERVREG_REGISTER) {
		const uint8_t enable = 1;

		at += wcn3990_pdr_tlv(packet + at, 1, &enable, sizeof(enable));
		at += wcn3990_pdr_tlv(packet + at, 2, path, (uint16_t)strlen(path));
	} else {
		at += wcn3990_pdr_tlv(packet + at, 1, path, (uint16_t)strlen(path));
		at += wcn3990_pdr_tlv(packet + at, 2, indication, 2);
	}
	packet[1] = (uint8_t)txn;
	packet[2] = (uint8_t)(txn >> 8);
	packet[3] = message;
	packet[5] = (uint8_t)(at - 7);
	int error = qrtr_send(wcn3990_pdr_port, wcn3990_pdr_node, wcn3990_pdr_peer, packet, at);

	printf("pdmap: notifier request %#x txn %u %s send %d\n", message, txn, path, error);
	return error == 0 ? txn : 0;
}

static void
wcn3990_pdr_state(struct wcn3990_pd *pd, uint32_t state)
{
	if (pd == &wcn3990_domains[1] && pd->state_valid) {
		if (pd->state == WCN3990_PD_UP && state == WCN3990_PD_DOWN) {
			os_atomic_store(&wcn3990_wlan_pd_restarted, false, release);
			os_atomic_store(&wcn3990_wlan_pd_lost, true, release);
		} else if (pd->state == WCN3990_PD_DOWN && state == WCN3990_PD_UP) {
			os_atomic_store(&wcn3990_wlan_pd_restarted, true, release);
		}
	}
	pd->state = state;
	pd->state_valid = true;
	printf("pdmap: %s state %#x (%s)\n", pd->name, state,
	    state == WCN3990_PD_UP ? "up" : state == WCN3990_PD_DOWN ? "down" : "other");
}

static void
wcn3990_pdr_receive(__unused void *context, uint32_t node, uint32_t port, const void *data, size_t length)
{
	const uint8_t *m = data, *value, *state;
	uint16_t size = 0, state_size = 0, message, txn;

	if (port == 0 || node != wcn3990_pdr_node || port != wcn3990_pdr_peer ||
	    length < 7 || length - 7 != (size_t)(m[5] | m[6] << 8)) {
		return;
	}
	message = m[3] | m[4] << 8;
	txn = m[1] | m[2] << 8;
	if (m[0] == QMI_RESPONSE && (message == WCN3990_SERVREG_REGISTER || message == WCN3990_SERVREG_ACK)) {
		value = qmi_tlv(m, length, 2, &size);
		if (value == NULL || size != 4) {
			return;
		}
		printf("pdmap: notifier reply %#x txn %u result %u error %u\n",
		    message, txn, value[0] | value[1] << 8, value[2] | value[3] << 8);
		if (message != WCN3990_SERVREG_REGISTER || txn == 0 || value[0] != 0 || value[1] != 0) {
			return;
		}
		state = qmi_tlv(m, length, 0x10, &state_size);
		for (unsigned i = 0; i < sizeof(wcn3990_domains) / sizeof(wcn3990_domains[0]); i++) {
			struct wcn3990_pd *pd = &wcn3990_domains[i];

			if (txn == pd->registration) {
				pd->registered = true;
				if (state != NULL && state_size == 4 && !pd->state_valid) {
					wcn3990_pdr_state(pd, le32(state));
				}
				break;
			}
		}
	} else if (m[0] == 4 && message == WCN3990_SERVREG_STATE) {
		const uint8_t *path, *indication;
		uint16_t path_size = 0, ind_size = 0;

		state = qmi_tlv(m, length, 1, &state_size);
		path = qmi_tlv(m, length, 2, &path_size);
		indication = qmi_tlv(m, length, 3, &ind_size);
		if (state == NULL || state_size != 4 || path == NULL || indication == NULL || ind_size != 2) {
			return;
		}
		for (unsigned i = 0; i < sizeof(wcn3990_domains) / sizeof(wcn3990_domains[0]); i++) {
			struct wcn3990_pd *pd = &wcn3990_domains[i];

			if (path_size == strlen(pd->name) && memcmp(path, pd->name, path_size) == 0) {
				uint32_t next = le32(state);

				pd->registered = true;
				if (pd == &wcn3990_domains[1] && next == WCN3990_PD_DOWN &&
				    (!pd->state_valid || pd->state != WCN3990_PD_DOWN)) {
					log_crash_reason(pd->name);
				}
				wcn3990_pdr_state(pd, next);
				wcn3990_pdr_send(WCN3990_SERVREG_ACK, pd->name, indication);
				break;
			}
		}
	}
}

static void
wcn3990_pdr_poll(void)
{
	if (wcn3990_pdr_peer == 0) {
		return;
	}
	for (unsigned i = 0; i < sizeof(wcn3990_domains) / sizeof(wcn3990_domains[0]); i++) {
		struct wcn3990_pd *pd = &wcn3990_domains[i];

		if (!pd->registered && pd->attempts < 3 && now_us() >= pd->retry_at) {
			pd->attempts++;
			pd->registration = wcn3990_pdr_send(WCN3990_SERVREG_REGISTER, pd->name, NULL);
			pd->retry_at = now_us() + 2000000;
		}
	}
}

static void
wcn3990_pdr_server(__unused void *context, bool arrived, __unused uint32_t service, __unused uint32_t version,
    __unused uint32_t instance, uint32_t node, uint32_t port)
{
	if ((arrived && wcn3990_pdr_peer != 0) ||
	    (!arrived && (node != wcn3990_pdr_node || port != wcn3990_pdr_peer))) {
		return;
	}
	wcn3990_pdr_node = node;
	wcn3990_pdr_peer = arrived ? port : 0;
	for (unsigned i = 0; i < sizeof(wcn3990_domains) / sizeof(wcn3990_domains[0]); i++) {
		struct wcn3990_pd *pd = &wcn3990_domains[i];

		pd->state_valid = false;
		pd->registered = false;
		pd->registration = 0;
		pd->attempts = 0;
		pd->retry_at = 0;
	}
	if (arrived) {
		wcn3990_pdr_poll();
	} else {
		printf("pdmap: notifier %u:%u removed\n", node, port);
	}
}
