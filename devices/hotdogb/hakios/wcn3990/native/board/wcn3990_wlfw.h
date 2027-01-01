/* Integrated Nabu WLAN diagnostics over the MSS driver's GLINK/QRTR session.
 * Wire layout: Qualcomm wlan_firmware_service_v01 and Linux ath10k/qmi.c.
 * Included by mpss.c, on the MPSS worker with QRTR callbacks on the link worker.
 */
#define WCN3990_WLFW_SERVICE    0x45
#define WCN3990_WLFW_VERSION    1
#define WCN3990_IND_REGISTER    0x20
#define WCN3990_FW_READY        0x21
#define WCN3990_WLAN_MODE       0x22
#define WCN3990_WLAN_CFG        0x23
#define WCN3990_CAP             0x24
#define WCN3990_BDF_DOWNLOAD    0x25
#define WCN3990_CAL_REPORT      0x26
#define WCN3990_CAL_DOWNLOAD    0x27
#define WCN3990_CAL_DOWNLOAD_IND 0x28
#define WCN3990_CAL_UPDATE_IND  0x2a
#define WCN3990_MSA_READY_IND   0x2b
#define WCN3990_PIN_RESULT_IND  0x2c
#define WCN3990_MSA_INFO        0x2d
#define WCN3990_MSA_READY_REQ   0x2e
#define WCN3990_INI             0x2f
#define WCN3990_FW_INIT_DONE    0x38
#define WCN3990_CAL_DONE        0x3e
#define WCN3990_STATUS_REGISTERED 0x01ull
#define WCN3990_STATUS_FW_READY 0x02ull
#define WCN3990_STATUS_MSA_READY 0x04ull
#define WCN3990_MSA_BASE        0x8bc00000ull
#define WCN3990_MSA_SIZE        0x180000u
#define WCN3990_TIMEOUT_MS      3000
#define WCN3990_DAEMON_TIMEOUT_MS 10000
#define WCN3990_PIN_GRACE_US    1000000ull
#define WCN3990_BDF_SEGMENT     6144u
#define WCN3990_BDF_MAX_MSG     (WCN3990_BDF_SEGMENT + 38)

#define WLFW_FIELD(type, tlv, st, field) \
	{ type, 1, sizeof(((struct st *)0)->field), NO_ARRAY, tlv, offsetof(struct st, field), NULL }
#define WLFW_RESULT(st) \
	{ QMI_STRUCT, 1, sizeof(struct qmi_response_type_v01), NO_ARRAY, 2, offsetof(struct st, response), qmi_response_type_v01_ei }

struct wcn3990_ind_req {
	uint8_t ready_valid, ready, msa_valid, msa, pin_valid, pin, client_valid;
	uint8_t cal_download_valid, cal_download, cal_update_valid, cal_update;
	uint32_t client;
};
struct wcn3990_ind_resp {
	struct qmi_response_type_v01 response;
	uint8_t status_valid;
	uint64_t status;
};
struct wcn3990_cal_report {
	uint32_t count;
	uint32_t ids[5];
	uint8_t cal_remove_valid, cal_remove;
};
struct wcn3990_cal_download {
	uint8_t valid, size_valid;
	uint32_t size;
};
struct wcn3990_response {
	struct qmi_response_type_v01 response;
};
struct wcn3990_ini_req {
	uint8_t fwlog_valid, fwlog;
};
struct wcn3990_pin_result {
	uint8_t power_valid, phy_valid, rf_valid;
	uint32_t power, phy, rf;
};
struct wcn3990_msa_req {
	uint64_t address;
	uint32_t size;
};
struct wcn3990_region {
	uint64_t address;
	uint32_t size;
	uint8_t secure;
};
static bool wcn3990_assign(const struct wcn3990_region *region);

struct wcn3990_msa_resp {
	struct qmi_response_type_v01 response;
	uint32_t count;
	struct wcn3990_region regions[2];
};
struct wcn3990_cap_resp {
	struct qmi_response_type_v01 response;
	uint8_t chip_valid, board_valid;
	uint32_t chip[2], board;
};
struct wcn3990_bdf_req {
	uint8_t valid, file_valid, size_valid, segment_valid, data_valid, end_valid, type_valid;
	uint8_t end, type;
	uint32_t file, size, segment, length;
	uint8_t data[WCN3990_BDF_SEGMENT];
};
enum { WCN3990_BDF_BIN = 0, WCN3990_BDF_ELF = 1, WCN3990_BDF_REGDB = 4 };

static const struct qmi_elem_info wcn3990_ind_req_ei[] = {
	WLFW_FIELD(QMI_OPT_FLAG, 0x10, wcn3990_ind_req, ready_valid),
	WLFW_FIELD(QMI_UNSIGNED_1_BYTE, 0x10, wcn3990_ind_req, ready),
	WLFW_FIELD(QMI_OPT_FLAG, 0x11, wcn3990_ind_req, cal_download_valid),
	WLFW_FIELD(QMI_UNSIGNED_1_BYTE, 0x11, wcn3990_ind_req, cal_download),
	WLFW_FIELD(QMI_OPT_FLAG, 0x12, wcn3990_ind_req, cal_update_valid),
	WLFW_FIELD(QMI_UNSIGNED_1_BYTE, 0x12, wcn3990_ind_req, cal_update),
	WLFW_FIELD(QMI_OPT_FLAG, 0x13, wcn3990_ind_req, msa_valid),
	WLFW_FIELD(QMI_UNSIGNED_1_BYTE, 0x13, wcn3990_ind_req, msa),
	WLFW_FIELD(QMI_OPT_FLAG, 0x14, wcn3990_ind_req, pin_valid),
	WLFW_FIELD(QMI_UNSIGNED_1_BYTE, 0x14, wcn3990_ind_req, pin),
	WLFW_FIELD(QMI_OPT_FLAG, 0x15, wcn3990_ind_req, client_valid),
	WLFW_FIELD(QMI_UNSIGNED_4_BYTE, 0x15, wcn3990_ind_req, client),
	{ .data_type = QMI_EOTI },
};
static const struct qmi_elem_info wcn3990_ind_resp_ei[] = {
	WLFW_RESULT(wcn3990_ind_resp),
	WLFW_FIELD(QMI_OPT_FLAG, 0x10, wcn3990_ind_resp, status_valid),
	WLFW_FIELD(QMI_UNSIGNED_8_BYTE, 0x10, wcn3990_ind_resp, status),
	{ .data_type = QMI_EOTI },
};
static const struct qmi_elem_info wcn3990_cal_report_ei[] = {
	{ QMI_DATA_LEN, 1, 1, NO_ARRAY, 1, offsetof(struct wcn3990_cal_report, count), NULL },
	{ QMI_UNSIGNED_4_BYTE, 5, sizeof(uint32_t), VAR_LEN_ARRAY, 1, offsetof(struct wcn3990_cal_report, ids), NULL },
	WLFW_FIELD(QMI_OPT_FLAG, 0x11, wcn3990_cal_report, cal_remove_valid),
	WLFW_FIELD(QMI_UNSIGNED_1_BYTE, 0x11, wcn3990_cal_report, cal_remove),
	{ .data_type = QMI_EOTI },
};
static const struct qmi_elem_info wcn3990_cal_download_ei[] = {
	WLFW_FIELD(QMI_UNSIGNED_1_BYTE, 1, wcn3990_cal_download, valid),
	WLFW_FIELD(QMI_OPT_FLAG, 0x11, wcn3990_cal_download, size_valid),
	WLFW_FIELD(QMI_UNSIGNED_4_BYTE, 0x11, wcn3990_cal_download, size),
	{ .data_type = QMI_EOTI },
};
static const struct qmi_elem_info wcn3990_cal_ind_ei[] = {
	{ QMI_UNSIGNED_4_BYTE, 1, sizeof(uint32_t), NO_ARRAY, 1, 0, NULL },
	{ .data_type = QMI_EOTI },
};
static const struct qmi_elem_info wcn3990_response_ei[] = { WLFW_RESULT(wcn3990_response), { .data_type = QMI_EOTI } };
static const struct qmi_elem_info wcn3990_empty_ei[] = { { .data_type = QMI_EOTI } };
static const struct qmi_elem_info wcn3990_ini_ei[] = {
	WLFW_FIELD(QMI_OPT_FLAG, 0x10, wcn3990_ini_req, fwlog_valid),
	WLFW_FIELD(QMI_UNSIGNED_1_BYTE, 0x10, wcn3990_ini_req, fwlog),
	{ .data_type = QMI_EOTI },
};
static const struct qmi_elem_info wcn3990_pin_result_ei[] = {
	WLFW_FIELD(QMI_OPT_FLAG, 0x10, wcn3990_pin_result, power_valid),
	WLFW_FIELD(QMI_UNSIGNED_4_BYTE, 0x10, wcn3990_pin_result, power),
	WLFW_FIELD(QMI_OPT_FLAG, 0x11, wcn3990_pin_result, phy_valid),
	WLFW_FIELD(QMI_UNSIGNED_4_BYTE, 0x11, wcn3990_pin_result, phy),
	WLFW_FIELD(QMI_OPT_FLAG, 0x12, wcn3990_pin_result, rf_valid),
	WLFW_FIELD(QMI_UNSIGNED_4_BYTE, 0x12, wcn3990_pin_result, rf),
	{ .data_type = QMI_EOTI },
};
static const struct qmi_elem_info wcn3990_msa_req_ei[] = {
	WLFW_FIELD(QMI_UNSIGNED_8_BYTE, 1, wcn3990_msa_req, address),
	WLFW_FIELD(QMI_UNSIGNED_4_BYTE, 2, wcn3990_msa_req, size),
	{ .data_type = QMI_EOTI },
};
static const struct qmi_elem_info wcn3990_region_ei[] = {
	WLFW_FIELD(QMI_UNSIGNED_8_BYTE, 0, wcn3990_region, address),
	WLFW_FIELD(QMI_UNSIGNED_4_BYTE, 0, wcn3990_region, size),
	WLFW_FIELD(QMI_UNSIGNED_1_BYTE, 0, wcn3990_region, secure),
	{ .data_type = QMI_EOTI },
};
static const struct qmi_elem_info wcn3990_msa_resp_ei[] = {
	WLFW_RESULT(wcn3990_msa_resp),
	{ QMI_DATA_LEN, 1, 1, NO_ARRAY, 3, offsetof(struct wcn3990_msa_resp, count), NULL },
	{ QMI_STRUCT, 2, sizeof(struct wcn3990_region), VAR_LEN_ARRAY, 3, offsetof(struct wcn3990_msa_resp, regions),
	  wcn3990_region_ei },
	{ .data_type = QMI_EOTI },
};
static const struct qmi_elem_info wcn3990_cap_resp_ei[] = {
	WLFW_RESULT(wcn3990_cap_resp),
	WLFW_FIELD(QMI_OPT_FLAG, 0x10, wcn3990_cap_resp, chip_valid),
	{ QMI_UNSIGNED_4_BYTE, 2, sizeof(uint32_t), STATIC_ARRAY, 0x10, offsetof(struct wcn3990_cap_resp, chip), NULL },
	WLFW_FIELD(QMI_OPT_FLAG, 0x11, wcn3990_cap_resp, board_valid),
	WLFW_FIELD(QMI_UNSIGNED_4_BYTE, 0x11, wcn3990_cap_resp, board),
	{ .data_type = QMI_EOTI },
};
static const struct qmi_elem_info wcn3990_bdf_req_ei[] = {
	WLFW_FIELD(QMI_UNSIGNED_1_BYTE, 1, wcn3990_bdf_req, valid),
	WLFW_FIELD(QMI_OPT_FLAG, 0x10, wcn3990_bdf_req, file_valid),
	WLFW_FIELD(QMI_UNSIGNED_4_BYTE, 0x10, wcn3990_bdf_req, file),
	WLFW_FIELD(QMI_OPT_FLAG, 0x11, wcn3990_bdf_req, size_valid),
	WLFW_FIELD(QMI_UNSIGNED_4_BYTE, 0x11, wcn3990_bdf_req, size),
	WLFW_FIELD(QMI_OPT_FLAG, 0x12, wcn3990_bdf_req, segment_valid),
	WLFW_FIELD(QMI_UNSIGNED_4_BYTE, 0x12, wcn3990_bdf_req, segment),
	WLFW_FIELD(QMI_OPT_FLAG, 0x13, wcn3990_bdf_req, data_valid),
	{ QMI_DATA_LEN, 1, 2, NO_ARRAY, 0x13, offsetof(struct wcn3990_bdf_req, length), NULL },
	{ QMI_UNSIGNED_1_BYTE, WCN3990_BDF_SEGMENT, 1, VAR_LEN_ARRAY, 0x13, offsetof(struct wcn3990_bdf_req, data), NULL },
	WLFW_FIELD(QMI_OPT_FLAG, 0x14, wcn3990_bdf_req, end_valid),
	WLFW_FIELD(QMI_UNSIGNED_1_BYTE, 0x14, wcn3990_bdf_req, end),
	WLFW_FIELD(QMI_OPT_FLAG, 0x15, wcn3990_bdf_req, type_valid),
	WLFW_FIELD(QMI_UNSIGNED_1_BYTE, 0x15, wcn3990_bdf_req, type),
	{ .data_type = QMI_EOTI },
};

enum { WCN3990_CE_IN = 1, WCN3990_CE_OUT = 2, WCN3990_CE_INOUT = 3, WCN3990_CE_HOST_ONLY = 4 };
enum { WCN3990_MISSION = 0, WCN3990_OFF = 4, WCN3990_CE_NO_IRQ = 8 };

struct wcn3990_ce_pipe {
	uint32_t pipe, direction, entries, max_bytes, flags;
};
struct wcn3990_ce_service {
	uint32_t service, direction, pipe;
};
struct wcn3990_ce_shadow {
	uint16_t pipe, offset;
};
struct wcn3990_wlan_cfg {
	uint8_t pipes_valid, services_valid, shadow_valid;
	uint32_t pipe_count, service_count, shadow_count;
	struct wcn3990_ce_pipe pipes[12];
	struct wcn3990_ce_service services[21];
	struct wcn3990_ce_shadow shadow[12];
};
struct wcn3990_wlan_mode {
	uint32_t mode;
	uint8_t debug_valid, debug;
};

static const struct wcn3990_wlan_cfg wcn3990_snoc_cfg = {
	.pipes_valid = 1, .pipe_count = 12,
	.pipes = {
	    { 0, WCN3990_CE_OUT, 32, 2048, 0 }, { 1, WCN3990_CE_IN, 32, 2048, 0 },
	    { 2, WCN3990_CE_IN, 64, 2048, 0 }, { 3, WCN3990_CE_OUT, 32, 2048, 0 },
	    { 4, WCN3990_CE_OUT, 256, 256, WCN3990_CE_NO_IRQ },
	    { 5, WCN3990_CE_OUT, 1024, 64, WCN3990_CE_NO_IRQ },
	    { 6, WCN3990_CE_INOUT, 32, 16384, 0 },
	    { 7, WCN3990_CE_HOST_ONLY, 0, 0, WCN3990_CE_NO_IRQ },
	    { 8, WCN3990_CE_IN, 32, 2048, 0 }, { 9, WCN3990_CE_IN, 32, 2048, 0 },
	    { 10, WCN3990_CE_IN, 32, 2048, 0 }, { 11, WCN3990_CE_IN, 32, 2048, 0 },
	},
	.services_valid = 1, .service_count = 21,
	.services = {
	    { 0x104, WCN3990_CE_OUT, 3 }, { 0x104, WCN3990_CE_IN, 2 },
	    { 0x102, WCN3990_CE_OUT, 3 }, { 0x102, WCN3990_CE_IN, 2 },
	    { 0x101, WCN3990_CE_OUT, 3 }, { 0x101, WCN3990_CE_IN, 2 },
	    { 0x103, WCN3990_CE_OUT, 3 }, { 0x103, WCN3990_CE_IN, 2 },
	    { 0x100, WCN3990_CE_OUT, 3 }, { 0x100, WCN3990_CE_IN, 2 },
	    { 0x001, WCN3990_CE_OUT, 0 }, { 0x001, WCN3990_CE_IN, 2 },
	    { 0xfe00, WCN3990_CE_OUT, 0 }, { 0xfe00, WCN3990_CE_IN, 2 },
	    { 0x300, WCN3990_CE_OUT, 4 }, { 0x300, WCN3990_CE_IN, 1 },
	    { 0xfe00, WCN3990_CE_OUT, 5 }, { 0x301, WCN3990_CE_IN, 9 },
	    { 0x302, WCN3990_CE_IN, 10 }, { 0x600, WCN3990_CE_IN, 11 },
	    { 0, 0, 0 },
	},
	.shadow_valid = 1, .shadow_count = 12,
	.shadow = {
	    { 0, 0x3c }, { 3, 0x3c }, { 4, 0x3c }, { 5, 0x3c }, { 7, 0x3c },
	    { 1, 0x40 }, { 2, 0x40 }, { 7, 0x40 }, { 8, 0x40 }, { 9, 0x40 }, { 10, 0x40 }, { 11, 0x40 },
	},
};
static const struct qmi_elem_info wcn3990_ce_pipe_ei[] = {
	WLFW_FIELD(QMI_UNSIGNED_4_BYTE, 0, wcn3990_ce_pipe, pipe),
	WLFW_FIELD(QMI_UNSIGNED_4_BYTE, 0, wcn3990_ce_pipe, direction),
	WLFW_FIELD(QMI_UNSIGNED_4_BYTE, 0, wcn3990_ce_pipe, entries),
	WLFW_FIELD(QMI_UNSIGNED_4_BYTE, 0, wcn3990_ce_pipe, max_bytes),
	WLFW_FIELD(QMI_UNSIGNED_4_BYTE, 0, wcn3990_ce_pipe, flags),
	{ .data_type = QMI_EOTI },
};
static const struct qmi_elem_info wcn3990_ce_service_ei[] = {
	WLFW_FIELD(QMI_UNSIGNED_4_BYTE, 0, wcn3990_ce_service, service),
	WLFW_FIELD(QMI_UNSIGNED_4_BYTE, 0, wcn3990_ce_service, direction),
	WLFW_FIELD(QMI_UNSIGNED_4_BYTE, 0, wcn3990_ce_service, pipe),
	{ .data_type = QMI_EOTI },
};
static const struct qmi_elem_info wcn3990_ce_shadow_ei[] = {
	WLFW_FIELD(QMI_UNSIGNED_2_BYTE, 0, wcn3990_ce_shadow, pipe),
	WLFW_FIELD(QMI_UNSIGNED_2_BYTE, 0, wcn3990_ce_shadow, offset),
	{ .data_type = QMI_EOTI },
};
#define WLFW_CFG_ARRAY(tlv, count, field, element) \
	{ QMI_DATA_LEN, 1, 1, NO_ARRAY, tlv, offsetof(struct wcn3990_wlan_cfg, count), NULL }, \
	{ QMI_STRUCT, sizeof(wcn3990_snoc_cfg.field) / sizeof(struct element), sizeof(struct element), VAR_LEN_ARRAY, \
	  tlv, offsetof(struct wcn3990_wlan_cfg, field), element##_ei }
static const struct qmi_elem_info wcn3990_wlan_cfg_ei[] = {
	WLFW_FIELD(QMI_OPT_FLAG, 0x11, wcn3990_wlan_cfg, pipes_valid),
	WLFW_CFG_ARRAY(0x11, pipe_count, pipes, wcn3990_ce_pipe),
	WLFW_FIELD(QMI_OPT_FLAG, 0x12, wcn3990_wlan_cfg, services_valid),
	WLFW_CFG_ARRAY(0x12, service_count, services, wcn3990_ce_service),
	WLFW_FIELD(QMI_OPT_FLAG, 0x13, wcn3990_wlan_cfg, shadow_valid),
	WLFW_CFG_ARRAY(0x13, shadow_count, shadow, wcn3990_ce_shadow),
	{ .data_type = QMI_EOTI },
};
static const struct qmi_elem_info wcn3990_wlan_mode_ei[] = {
	WLFW_FIELD(QMI_SIGNED_4_BYTE_ENUM, 1, wcn3990_wlan_mode, mode),
	WLFW_FIELD(QMI_OPT_FLAG, 0x10, wcn3990_wlan_mode, debug_valid),
	WLFW_FIELD(QMI_UNSIGNED_1_BYTE, 0x10, wcn3990_wlan_mode, debug),
	{ .data_type = QMI_EOTI },
};
#undef WLFW_CFG_ARRAY
#undef WLFW_RESULT
#undef WLFW_FIELD

static struct qmi_handle wcn3990_qmi, wcn3990_daemon_qmi;
static bool wcn3990_connected, wcn3990_gone, wcn3990_ready, wcn3990_msa_ready_seen;
static bool wcn3990_pin_seen;
static uint32_t wcn3990_node, wcn3990_port;
static unsigned wcn3990_cal_pending;
static struct wcn3990_msa_resp wcn3990_msa_layout, wcn3990_msa_assigned_layout;
static bool wcn3990_mode_attempted, wcn3990_msa_assigned, wcn3990_powered;

static void
wcn3990_wlfw_reset(void)
{
	qmi_handle_release(&wcn3990_daemon_qmi);
	qmi_handle_release(&wcn3990_qmi);
	os_atomic_store(&wcn3990_connected, false, release);
	os_atomic_store(&wcn3990_gone, false, release);
	os_atomic_store(&wcn3990_ready, false, release);
	os_atomic_store(&wcn3990_msa_ready_seen, false, release);
	os_atomic_store(&wcn3990_pin_seen, false, release);
	os_atomic_store(&wcn3990_cal_pending, 0u, release);
	wcn3990_node = 0;
	wcn3990_port = 0;
	wcn3990_mode_attempted = false;
	bzero(&wcn3990_msa_layout, sizeof(wcn3990_msa_layout));
}

static bool
wcn3990_msa_layout_matches(const struct wcn3990_msa_resp *a, const struct wcn3990_msa_resp *b)
{
	if (a->count == 0 || a->count != b->count) {
		return false;
	}
	for (unsigned i = 0; i < a->count; i++) {
		if (a->regions[i].address != b->regions[i].address ||
		    a->regions[i].size != b->regions[i].size ||
		    a->regions[i].secure != b->regions[i].secure) {
			return false;
		}
	}
	return true;
}

static hakios_qrtr_receive_t wcn3990_qmi_receive;

static void
wcn3990_log_qmi(const void *data, size_t length, const char *direction)
{
	static const char digits[] = "0123456789abcdef";
	const uint8_t *bytes = data;
	char hex[2 * 64 + 3 + 2 * 8 + 1];
	size_t shown = length < 64 ? length : 64, at = 0;

	if (length < QMI_HEADER_SIZE) {
		return;
	}
	uint16_t id = bytes[3] | bytes[4] << 8;
	for (size_t i = 0; i < shown; i++) {
		hex[at++] = digits[bytes[i] >> 4];
		hex[at++] = digits[bytes[i] & 15];
	}
	if (bytes[0] == QMI_REQUEST && id == WCN3990_BDF_DOWNLOAD && length > shown) {
		size_t tail = length - 8;
		if (tail > shown) {
			memcpy(hex + at, "...", 3);
			at += 3;
		} else {
			tail = shown;
		}
		for (size_t i = tail; i < length; i++) {
			hex[at++] = digits[bytes[i] >> 4];
			hex[at++] = digits[bytes[i] & 15];
		}
		shown += length - tail;
	}
	hex[at] = '\0';
	tell("WCN3990: WLFW raw %s id=%#x (%zu/%zu bytes) %s\n", direction, id, shown, length, hex);
}

static void
wcn3990_receive(void *context, uint32_t node, uint32_t port, const void *data, size_t length)
{
	const uint8_t *bytes = data;

	if (!os_atomic_load(&wcn3990_connected, acquire) || node != wcn3990_node || port != wcn3990_port) {
		return;
	}
	if (length >= QMI_HEADER_SIZE) {
		wcn3990_log_qmi(data, length, bytes[0] == QMI_INDICATION ? "indication" : "response");
	}
	wcn3990_qmi_receive(context, node, port, data, length);
}

static int
wcn3990_send(struct hakios_qrtr_port *port, uint32_t node, uint32_t to, const void *data, size_t length)
{
	wcn3990_log_qmi(data, length, "request");
	return qrtr_send(port, node, to, data, length);
}

static struct hakios_qrtr_port *
wcn3990_open(hakios_qrtr_receive_t receive, hakios_qrtr_server_t server, void *context)
{
	if (wcn3990_qmi_receive == NULL) {
		wcn3990_qmi_receive = receive;
	}
	return qrtr_ops.open(wcn3990_receive, server, context);
}

static const struct hakios_qrtr_ops wcn3990_qrtr_ops = {
	.open = wcn3990_open, .send = wcn3990_send, .lookup = qrtr_lookup, .close = qrtr_close,
};

static int
wcn3990_server(struct qmi_handle *qmi, struct qmi_service *service)
{
	int error;

	if (service->version != WCN3990_WLFW_VERSION || service->instance != 0 || os_atomic_load(&wcn3990_connected, acquire)) {
		return -EINVAL;
	}
	error = hakios_qmi_connect(qmi->sock, service->node, service->port);
	if (error == 0) {
		wcn3990_node = service->node;
		wcn3990_port = service->port;
		tell("WCN3990: WLFW service %#x version %u instance %u at %u:%u\n",
		    service->service, service->version, service->instance, service->node, service->port);
		os_atomic_store(&wcn3990_connected, true, release);
	}
	return error;
}

static void
wcn3990_server_gone(__unused struct qmi_handle *qmi, __unused struct qmi_service *service)
{
	os_atomic_store(&wcn3990_gone, true, release);
}

static void
wcn3990_fw_ready(__unused struct qmi_handle *qmi, __unused struct sockaddr_qrtr *from,
    __unused struct qmi_txn *txn, __unused const void *data)
{
	os_atomic_store(&wcn3990_ready, true, release);
	tell("WCN3990: WLFW FW_READY indication\n");
}

static void
wcn3990_msa_ready(__unused struct qmi_handle *qmi, __unused struct sockaddr_qrtr *from,
    __unused struct qmi_txn *txn, __unused const void *data)
{
	os_atomic_store(&wcn3990_msa_ready_seen, true, release);
	tell("WCN3990: WLFW MSA_READY indication\n");
}

static void
wcn3990_pin_result(__unused struct qmi_handle *qmi, __unused struct sockaddr_qrtr *from,
    __unused struct qmi_txn *txn, const void *data)
{
	const struct wcn3990_pin_result *pin = data;

	tell("WCN3990: WLFW PIN_CONNECT_RESULT power=%#x (valid=%u) phy=%#x (valid=%u) rf=%#x (valid=%u)\n",
	    pin->power, pin->power_valid, pin->phy, pin->phy_valid, pin->rf, pin->rf_valid);
	os_atomic_store(&wcn3990_pin_seen, true, release);
}

static void
wcn3990_cal_download_ind(__unused struct qmi_handle *qmi, __unused struct sockaddr_qrtr *from,
    __unused struct qmi_txn *txn, const void *data)
{
	const uint32_t *id = data;

	tell("WCN3990: WLFW calibration download requested id=%u\n", *id);
	os_atomic_inc(&wcn3990_cal_pending, relaxed);
}

static const struct qmi_ops wcn3990_qmi_ops = { .new_server = wcn3990_server, .del_server = wcn3990_server_gone };
static const struct qmi_msg_handler wcn3990_indications[] = {
	{ QMI_INDICATION, WCN3990_FW_READY, wcn3990_empty_ei, 1, wcn3990_fw_ready },
	{ QMI_INDICATION, WCN3990_MSA_READY_IND, wcn3990_empty_ei, 1, wcn3990_msa_ready },
	{ QMI_INDICATION, WCN3990_PIN_RESULT_IND, wcn3990_pin_result_ei, sizeof(struct wcn3990_pin_result), wcn3990_pin_result },
	{ 0 },
};
static const struct qmi_msg_handler wcn3990_daemon_indications[] = {
	{ QMI_INDICATION, WCN3990_FW_READY, wcn3990_empty_ei, 1, wcn3990_fw_ready },
	{ QMI_INDICATION, WCN3990_MSA_READY_IND, wcn3990_empty_ei, 1, wcn3990_msa_ready },
	{ QMI_INDICATION, WCN3990_CAL_DOWNLOAD_IND, wcn3990_cal_ind_ei, sizeof(uint32_t), wcn3990_cal_download_ind },
	{ 0 },
};

/* All replies start with a QMI result, including those with additional TLVs. */
static int
wcn3990_exchange(struct qmi_handle *qmi, const char *name, uint16_t id, size_t size,
    const struct qmi_elem_info *req_ei, const void *req,
    const struct qmi_elem_info *resp_ei, struct qmi_response_type_v01 *response)
{
	struct qmi_txn txn;
	int error;

	if (os_atomic_load(&wcn3990_gone, acquire)) {
		tell("WCN3990: WLFW server disappeared before %s\n", name);
		return -ENOTCONN;
	}

	response->result = QMI_RESULT_FAILURE_V01;
	error = qmi_txn_init(qmi, &txn, resp_ei, response);
	if (error >= 0) {
		error = qmi_send_request(qmi, NULL, &txn, id, size, req_ei, req);
		if (error == 0) {
			error = hakios_qmi_txn_wait_ms(&txn, qmi == &wcn3990_daemon_qmi ?
			    WCN3990_DAEMON_TIMEOUT_MS : WCN3990_TIMEOUT_MS);
			if (error > 0) {
				error = 0;
			}
		} else {
			qmi_txn_cancel(&txn);
		}
	}
	tell("WCN3990: WLFW %s %s (%#x) transport=%d result=%u error=%u\n",
	    qmi == &wcn3990_daemon_qmi ? "DMON" : "KNEL", name, id, error, response->result, response->error);
	return os_atomic_load(&wcn3990_gone, acquire) ? -ENOTCONN : error;
}

static bool
wcn3990_request(struct qmi_handle *qmi, const char *name, uint16_t id, size_t size,
    const struct qmi_elem_info *req_ei, const void *req,
    const struct qmi_elem_info *resp_ei, struct qmi_response_type_v01 *response)
{
	return wcn3990_exchange(qmi, name, id, size, req_ei, req, resp_ei, response) == 0 &&
	    response->result == QMI_RESULT_SUCCESS_V01 && response->error == QMI_ERR_NONE_V01;
}

static bool
wcn3990_register_client(struct qmi_handle *qmi, bool daemon)
{
	const struct wcn3990_ind_req request = {
		.ready_valid = 1, .ready = 1, .msa_valid = 1, .msa = 1,
		.pin_valid = !daemon, .pin = 1, .client_valid = 1,
		.client = daemon ? 0x444d4f4e : 0x4b4e454c,
		.cal_download_valid = daemon, .cal_download = 1, .cal_update_valid = daemon, .cal_update = 1,
	};
	struct wcn3990_ind_resp reply = { 0 };

	if (!wcn3990_request(qmi, "IND_REGISTER", WCN3990_IND_REGISTER, daemon ? 23 : 19,
	    wcn3990_ind_req_ei, &request, wcn3990_ind_resp_ei, &reply.response)) {
		return false;
	}
	tell("WCN3990: %s WLFW status present=%u value=%#llx already_registered=%u fw_ready=%u msa_ready=%u\n",
	    daemon ? "daemon" : "kernel", reply.status_valid, (unsigned long long)reply.status,
	    !!(reply.status & WCN3990_STATUS_REGISTERED),
	    !!(reply.status & WCN3990_STATUS_FW_READY), !!(reply.status & WCN3990_STATUS_MSA_READY));
	if (reply.status_valid && (reply.status & WCN3990_STATUS_FW_READY)) {
		os_atomic_store(&wcn3990_ready, true, release);
	}
	if (reply.status_valid && (reply.status & WCN3990_STATUS_MSA_READY)) {
		os_atomic_store(&wcn3990_msa_ready_seen, true, release);
	}
	if (daemon && reply.status_valid && (reply.status & WCN3990_STATUS_REGISTERED) &&
	    !os_atomic_load(&wcn3990_ready, acquire)) {
		tell("WCN3990: WLFW daemon already registered with firmware still starting\n");
		return false;
	}
	return true;
}

static bool
wcn3990_discover(bool power)
{
	int error = hakios_qmi_handle_init_transport(&wcn3990_qmi, 1024, &wcn3990_qmi_ops,
	    wcn3990_indications, &wcn3990_qrtr_ops);

	if (error == 0) {
		error = qmi_add_lookup(&wcn3990_qmi, WCN3990_WLFW_SERVICE, WCN3990_WLFW_VERSION, 0);
	}
	if (error != 0) {
		tell("WCN3990: cannot look up WLFW over MSS QRTR (%d)\n", error);
		return false;
	}
	uint64_t began = now_us();

	tell("WCN3990: waiting up to 60 s for WLFW instance 0 while MSS services run\n");
	while (link_runs && !os_atomic_load(&wcn3990_connected, acquire) && now_us() - began < 60000000ull) {
		sleep_ms(20);
	}
	if (!os_atomic_load(&wcn3990_connected, acquire)) {
		tell("WCN3990: WLFW instance 0 absent after %llu ms (MSS link %s)\n",
		    (unsigned long long)((now_us() - began) / 1000), link_runs ? "running" : "down");
		return false;
	}
	if (power && !wcn3990_powered) {
		if (!wcn3990_power()) {
			return false;
		}
		wcn3990_powered = true;
	}
	if (!wcn3990_register_client(&wcn3990_qmi, false)) {
		return false;
	}
	if (!power || os_atomic_load(&wcn3990_ready, acquire)) {
		return true;
	}
	error = hakios_qmi_handle_init_transport(&wcn3990_daemon_qmi, 1024, NULL,
	    wcn3990_daemon_indications, &wcn3990_qrtr_ops);
	if (error == 0) {
		error = hakios_qmi_connect(wcn3990_daemon_qmi.sock, wcn3990_node, wcn3990_port);
	}
	if (error != 0) {
		tell("WCN3990: cannot connect WLFW daemon client (%d)\n", error);
		return false;
	}
	return wcn3990_register_client(&wcn3990_daemon_qmi, true);
}

static bool
wcn3990_capabilities(struct qmi_handle *qmi)
{
	struct wcn3990_cap_resp cap = { 0 };

	if (!wcn3990_request(qmi, "CAP", WCN3990_CAP, 0, wcn3990_empty_ei, NULL, wcn3990_cap_resp_ei, &cap.response)) {
		return false;
	}
	tell("WCN3990: chip present=%u id=%#x family=%#x, board present=%u id=%#x\n",
	    cap.chip_valid, cap.chip[0], cap.chip[1], cap.board_valid, cap.board);
	return true;
}

static bool
wcn3990_msa(void)
{
	const struct wcn3990_msa_req request = { .address = WCN3990_MSA_BASE, .size = WCN3990_MSA_SIZE };
	struct wcn3990_msa_resp reply = { 0 };

	if (os_atomic_load(&wcn3990_ready, acquire)) {
		return wcn3990_capabilities(&wcn3990_qmi);
	}
	if (!wcn3990_request(&wcn3990_qmi, "MSA_INFO", WCN3990_MSA_INFO, 18, wcn3990_msa_req_ei, &request,
	    wcn3990_msa_resp_ei, &reply.response)) {
		return false;
	}
	if (reply.count == 0 || reply.count > sizeof(reply.regions) / sizeof(reply.regions[0])) {
		tell("WCN3990: WLFW MSA_INFO has invalid region count %u\n", reply.count);
		return false;
	}
	for (unsigned i = 0; i < reply.count; i++) {
		const struct wcn3990_region *region = &reply.regions[i];

		tell("WCN3990: WLFW MSA region %u address=%#llx size=%#x secure=%u\n", i,
		    (unsigned long long)region->address, region->size, region->secure);
		if (region->address < request.address || region->size == 0 || region->size > request.size ||
		    region->address - request.address > request.size - region->size || region->secure > 1 ||
		    ((region->address | region->size) & 0xfff) != 0) {
			tell("WCN3990: rejected MSA region outside the stock WLAN window or with invalid flags\n");
			return false;
		}
		for (unsigned j = 0; j < i; j++) {
			const struct wcn3990_region *prev = &reply.regions[j];

			if (region->address < prev->address + prev->size && prev->address < region->address + region->size) {
				tell("WCN3990: rejected overlapping MSA regions\n");
				return false;
			}
		}
	}
	wcn3990_msa_layout = reply;
	return true;
}

static bool
wcn3990_start_firmware(void)
{
	struct wcn3990_response reply = { 0 };

	if (os_atomic_load(&wcn3990_ready, acquire)) {
		return wcn3990_msa_layout.count == 0 || wcn3990_capabilities(&wcn3990_qmi);
	}
	if (wcn3990_msa_assigned && wcn3990_msa_layout_matches(&wcn3990_msa_layout, &wcn3990_msa_assigned_layout)) {
		tell("WCN3990: reusing existing MSA permissions after PD restart\n");
	} else {
		for (unsigned i = 0; i < wcn3990_msa_layout.count; i++) {
			wcn3990_msa_attempted = true;
			if (!wcn3990_assign(&wcn3990_msa_layout.regions[i])) {
				return false;
			}
		}
		wcn3990_msa_assigned = true;
		wcn3990_msa_assigned_layout = wcn3990_msa_layout;
	}
	if (!wcn3990_request(&wcn3990_qmi, "MSA_READY", WCN3990_MSA_READY_REQ, 0, wcn3990_empty_ei, NULL,
	    wcn3990_response_ei, &reply.response) || !wcn3990_capabilities(&wcn3990_qmi)) {
		return false;
	}
	uint64_t began = now_us();
	while (link_runs && !os_atomic_load(&wcn3990_gone, acquire)) {
		if (os_atomic_load(&wcn3990_ready, acquire)) {
			return true;
		}
		if (os_atomic_load(&wcn3990_msa_ready_seen, acquire)) {
			return wcn3990_capabilities(&wcn3990_daemon_qmi);
		}
		if (now_us() - began >= WCN3990_DAEMON_TIMEOUT_MS * 1000ull) {
			break;
		}
		sleep_ms(20);
	}
	tell("WCN3990: MSA_READY indication unavailable after MSA_READY request\n");
	return false;
}

static bool
wcn3990_download_file(const char *name, bool regdb, bool *found)
{
	uint64_t size = 0;
	const uint8_t *data = service_firmware(name, &size);
	struct wcn3990_bdf_req *req;
	bool success = false;

	*found = data != NULL;
	if (data == NULL) {
		return false;
	}
	if (size == 0 || size > UINT32_MAX) {
		goto out_file;
	}
	req = kalloc_data(sizeof(*req), Z_WAITOK | Z_ZERO);
	if (req == NULL) {
		goto out_file;
	}
	req->valid = req->file_valid = req->size_valid = req->segment_valid = 1;
	req->data_valid = req->end_valid = req->type_valid = 1;

	req->file = 0;
	req->size = (uint32_t)size;
	req->type = regdb ? WCN3990_BDF_REGDB :
	    size >= 4 && memcmp(data, "\177ELF", 4) == 0 ? WCN3990_BDF_ELF : WCN3990_BDF_BIN;

	for (uint32_t offset = 0; offset < req->size; offset += req->length, req->segment++) {
		struct wcn3990_response reply = { 0 };
		uint32_t left = req->size - offset;

		if (os_atomic_load(&wcn3990_wlan_pd_lost, acquire)) {
			goto out_request;
		}
		req->length = left > WCN3990_BDF_SEGMENT ? WCN3990_BDF_SEGMENT : left;
		req->end = req->length == left;
		memcpy(req->data, data + offset, req->length);
		tell("WCN3990: %s id=%#x type=%u segment=%u offset=%u bytes=%u total=%u end=%u\n",
		    name, req->file, req->type, req->segment, offset, req->length, req->size, req->end);
		int error = wcn3990_exchange(&wcn3990_daemon_qmi, "BDF_DOWNLOAD", WCN3990_BDF_DOWNLOAD, WCN3990_BDF_MAX_MSG,
		    wcn3990_bdf_req_ei, req, wcn3990_response_ei, &reply.response);
		if (error != 0) {
			goto out_request;
		}
		if (reply.response.result != QMI_RESULT_SUCCESS_V01 || reply.response.error != QMI_ERR_NONE_V01) {
			if (regdb || !req->end || reply.response.result != QMI_RESULT_FAILURE_V01 ||
			    reply.response.error != QMI_ERR_MALFORMED_MSG_V01) {
				goto out_request;
			}
			tell("WCN3990: final BDF segment reported malformed; waiting for FW_READY\n");
		}
	}
	success = true;
out_request:
	kfree_data(req, sizeof(*req));
out_file:
	kfree_data(data, size);
	return success;
}

static bool
wcn3990_download_board(void)
{
	const char *board = "bdwlan.bin";
	char hwc[16] = { 0 };
	char override[65] = { 0 };
	char path[sizeof("image/") + sizeof(override)];
	bool found;

	if (PE_parse_boot_arg_str("androidboot.hwc", hwc, sizeof(hwc)) && strcmp(hwc, "CHINA") == 0) {
		board = "bd_k82c.bin";
	}
	if (PE_parse_boot_arg_str("wifi_bdf", override, sizeof(override))) {
		size_t length = strlen(override);
		size_t valid = 0;

		for (; valid < length; valid++) {
			char ch = override[valid];
			if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
			    ch == '_' || ch == '-' || (ch == '.' && valid != 0))) {
				break;
			}
		}
		if (length == 0 || length >= sizeof(override) - 1 || valid != length) {
			tell("WCN3990: wifi_bdf requires a firmware filename under image/\n");
			return false;
		}
		board = override;
	}
	snprintf(path, sizeof(path), "image/%s", board);
	tell("WCN3990: selecting %s (hwc=%s)\n", path, hwc[0] ? hwc : "unspecified");

	if (!wcn3990_download_file("image/regdb.bin", true, &found)) {
		if (found) {
			tell("WCN3990: optional regdb.bin download failed\n");
		} else {
			tell("WCN3990: optional regdb.bin absent\n");
		}
	}
	bool sent = wcn3990_download_file(path, false, &found);
	if (!found) {
		tell("WCN3990: required %s absent\n", path);
	}
	return sent;
}

static bool
wcn3990_wait_ready(void)
{
	bool already_ready = os_atomic_load(&wcn3990_ready, acquire);
	uint64_t pin_until = 0;

	if (os_atomic_load(&wcn3990_wlan_pd_lost, acquire)) {
		goto pd_lost;
	}
	if (!already_ready) {
		const struct wcn3990_cal_report report = { .cal_remove_valid = 1 };
		struct wcn3990_response reply = { 0 };

		bool board_sent = wcn3990_download_board();
		if (os_atomic_load(&wcn3990_wlan_pd_lost, acquire)) {
			goto pd_lost;
		}
		if (!board_sent) {
			return false;
		}

		const struct wcn3990_ini_req ini = { .fwlog_valid = 1, .fwlog = 1 };
		wcn3990_request(&wcn3990_qmi, "INI (enablefwlog=1)", WCN3990_INI, 4, wcn3990_ini_ei,
		    &ini, wcn3990_response_ei, &reply.response);
		if (os_atomic_load(&wcn3990_wlan_pd_lost, acquire)) {
			goto pd_lost;
		}
		reply = (struct wcn3990_response){ 0 };
		if (!wcn3990_request(&wcn3990_daemon_qmi, "CAL_REPORT (0 cached IDs)", WCN3990_CAL_REPORT, 8,
		    wcn3990_cal_report_ei, &report, wcn3990_response_ei, &reply.response)) {
			return false;
		}
	}
	uint64_t began = now_us();
	uint64_t deadline = began + 50000000ull;
	while (link_runs && !os_atomic_load(&wcn3990_gone, acquire)) {
		if (os_atomic_load(&wcn3990_wlan_pd_lost, acquire)) {
			goto pd_lost;
		}
		unsigned pending = os_atomic_xchg(&wcn3990_cal_pending, 0, relaxed);
		for (unsigned i = 0; i < pending && now_us() < deadline; i++) {
			const struct wcn3990_cal_download request = { .size_valid = 1 };
			struct wcn3990_response reply = { 0 };

			if (!wcn3990_request(&wcn3990_daemon_qmi, "CAL_DOWNLOAD (no cached data)", WCN3990_CAL_DOWNLOAD, 11,
			    wcn3990_cal_download_ei, &request, wcn3990_response_ei, &reply.response)) {
				return false;
			}
			if (os_atomic_load(&wcn3990_wlan_pd_lost, acquire)) {
				goto pd_lost;
			}
		}
		uint64_t now = now_us();
		if (os_atomic_load(&wcn3990_ready, acquire)) {
			bool pin_seen = os_atomic_load(&wcn3990_pin_seen, acquire);

			if (pin_until == 0) {
				pin_until = now + WCN3990_PIN_GRACE_US;
			}
			if (pin_seen || already_ready || now >= pin_until || now >= deadline) {
				tell("WCN3990: WLFW firmware ready (PIN_CONNECT_RESULT %s)\n",
				    pin_seen ? "received" : "missing");
				return true;
			}
		}
		if (now >= deadline) {
			break;
		}
		sleep_ms(20);
	}
	tell("WCN3990: FW_READY unavailable after BDF_DOWNLOAD and CAL_REPORT (PIN_CONNECT_RESULT %s)\n",
	    os_atomic_load(&wcn3990_pin_seen, acquire) ? "received" : "missing");
	return false;
pd_lost:
	tell("WCN3990: WLAN protection domain went down during bring-up (PIN_CONNECT_RESULT %s)\n",
	    os_atomic_load(&wcn3990_pin_seen, acquire) ? "received" : "missing");
	return false;
}

static bool
wcn3990_set_mode(uint32_t mode)
{
	const struct wcn3990_wlan_mode request = { .mode = mode, .debug_valid = 1 };
	struct wcn3990_response reply = { 0 };

	return wcn3990_request(&wcn3990_qmi, mode == WCN3990_OFF ? "WLAN_MODE off" : "WLAN_MODE mission",
	           WCN3990_WLAN_MODE, 11,
	           wcn3990_wlan_mode_ei, &request, wcn3990_response_ei, &reply.response);
}

static bool
wcn3990_radio_on(void)
{
	struct wcn3990_response reply = { 0 };

	if (os_atomic_load(&wcn3990_wlan_pd_lost, acquire)) {
		tell("WCN3990: WLAN protection domain went down before WLAN_CFG\n");
		return false;
	}
	if (!wcn3990_request(&wcn3990_qmi, "WLAN_CFG", WCN3990_WLAN_CFG, 803, wcn3990_wlan_cfg_ei, &wcn3990_snoc_cfg,
	    wcn3990_response_ei, &reply.response)) {
		return false;
	}
	wcn3990_mode_attempted = true;
	return wcn3990_set_mode(WCN3990_MISSION);
}
