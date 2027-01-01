/* The HTC endpoint-zero control frame shared by CE bring-up and the host test. */
#define WCN3990_HTC_HEADER      8u
#define WCN3990_HTC_CTL_SIZE    8u
#define WCN3990_HTC_CTL_FRAME   (WCN3990_HTC_HEADER + WCN3990_HTC_CTL_SIZE)
#define WCN3990_HTC_READY       1u
#define WCN3990_HTC_CONNECT     2u
#define WCN3990_HTC_RESPONSE    3u
#define WCN3990_HTC_SETUP_EX    5u
#define WCN3990_HTC_SETUP_FRAME 20u
#define WCN3990_HTC_WMI         0x0100u
#define WCN3990_HTC_HTT         0x0300u

static uint16_t
wcn3990_le16(const uint8_t *bytes)
{
	return (uint16_t)(bytes[0] | (unsigned)bytes[1] << 8);
}

static const uint8_t *
wcn3990_htc_payload(const uint8_t *frame, unsigned length, uint8_t endpoint, unsigned *size)
{
	if (length < WCN3990_HTC_HEADER || frame[0] != endpoint) {
		return NULL;
	}
	unsigned payload = wcn3990_le16(frame + 2);
	unsigned trailer = (frame[1] & 2) ? frame[4] : 0;
	if (payload > length - WCN3990_HTC_HEADER || trailer > payload) {
		return NULL;
	}
	*size = payload - trailer;
	return frame + WCN3990_HTC_HEADER;
}

/* Four-byte record headers and four-byte credit report entries. */
static inline unsigned
wcn3990_htc_credits(const uint8_t *frame, unsigned length, uint8_t endpoint)
{
	unsigned payload, credits = 0;
	const uint8_t *body;

	if (length < WCN3990_HTC_HEADER || endpoint == 0 || !(frame[1] & 2) ||
	    (body = wcn3990_htc_payload(frame, length, frame[0], &payload)) == NULL) {
		return 0;
	}
	const uint8_t *p = body + payload;
	unsigned left = frame[4];
	while (left >= 4) {
		unsigned n = p[1];
		if (n > left - 4 || (p[0] == 1 && n % 4 != 0)) {
			return 0;
		}
		if (p[0] == 1) {
			for (unsigned i = 4; i < 4 + n; i += 4) {
				if (p[i] == endpoint) {
					credits += p[i + 1];
				}
			}
		}
		p += 4 + n;
		left -= 4 + n;
	}
	return left == 0 ? credits : 0;
}

static const uint8_t *
wcn3990_htc_control(const uint8_t *frame, unsigned length, uint16_t id)
{
	unsigned size;
	const uint8_t *message = wcn3990_htc_payload(frame, length, 0, &size);

	return message != NULL && size >= WCN3990_HTC_CTL_SIZE && wcn3990_le16(message) == id ? message : NULL;
}

static void
wcn3990_htc_setup_frame(uint8_t frame[WCN3990_HTC_SETUP_FRAME])
{
	memset(frame, 0, WCN3990_HTC_SETUP_FRAME);
	frame[2] = WCN3990_HTC_SETUP_FRAME - WCN3990_HTC_HEADER;
	frame[8] = WCN3990_HTC_SETUP_EX;
}

static void
wcn3990_htc_connect_frame(uint8_t frame[WCN3990_HTC_CTL_FRAME], uint16_t service, uint8_t credits)
{
	memset(frame, 0, WCN3990_HTC_CTL_FRAME);
	frame[2] = WCN3990_HTC_CTL_SIZE;
	frame[8] = WCN3990_HTC_CONNECT;
	frame[10] = (uint8_t)service;
	frame[11] = (uint8_t)(service >> 8);
	if (service == WCN3990_HTC_WMI) {
		frame[13] = credits;
	} else {
		frame[12] = 8;
	}
}
