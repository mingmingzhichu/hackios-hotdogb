/* WCN3990 WPA2-PSK/WPA3-SAE/802.1X crypto, RSN IE, EAPOL-Key, and WMI key/authorization encoders.
 * Self-contained for both kernel compilation and host ASan/UBSan testing. */
#include "wcn3990_sae_wire.h"

enum {
	WCN3990_WMI_VDEV_INSTALL_KEY = 0x5009,
	WCN3990_WMI_PEER_SET_PARAM = 0x6004,
	WMI_TAG_VDEV_INSTALL_KEY = 96,
	WMI_TAG_PEER_SET_PARAM = 100,
	WCN3990_PEER_PARAM_AUTHORIZE = 3,
	WCN3990_PEER_FLAG_AUTH = 1u,
	WCN3990_PEER_FLAG_NEED_PTK_4WAY = 4u,
	WCN3990_KEY_PAIRWISE = 0u,
	WCN3990_KEY_GROUP = 1u,
	WCN3990_CIPHER_TKIP = 2u,
	WCN3990_CIPHER_AES_CCM = 4u,
	WCN3990_CIPHER_AES_CMAC = 6u,
	WCN3990_AKM_8021X = 1u,
	WCN3990_AKM_PSK = 2u,
	WCN3990_AKM_8021X_SHA256 = 5u,
	WCN3990_AKM_SAE = 8u,
	WCN3990_RSN_CAP_MFPR = 0x0040u,
	WCN3990_RSN_CAP_MFPC = 0x0080u,
	WCN3990_RSN_IE_LENGTH = 22u,
	WCN3990_RSN_IE_MAX = 28u,
	WCN3990_EAPOL_MAX = 512u,
	WCN3990_EAPOL_M2_LENGTH = 14u + 4u + 95u + WCN3990_RSN_IE_LENGTH,
	WCN3990_EAPOL_M2_MAX = 14u + 4u + 95u + WCN3990_RSN_IE_MAX,
	WCN3990_EAPOL_M4_LENGTH = 14u + 4u + 95u,
	WCN3990_INSTALL_KEY_FIXED = 100u,
	WCN3990_INSTALL_KEY_MAX = 4u + WCN3990_INSTALL_KEY_FIXED + 4u + 32u,
	WCN3990_PEER_PARAM_SIZE = 24u,
};

enum wcn3990_m3_status {
	WCN3990_M3_IGNORE = 0,
	WCN3990_M3_OK = 1,
	WCN3990_M3_BAD_MIC = -1,
	WCN3990_M3_BAD_KEY_DATA = -2,
	WCN3990_M3_BAD_RSN = -3,
};

struct wcn3990_igtk {
	uint8_t key[16];
	uint8_t ipn[6];
	uint16_t key_id;
	bool present;
};

struct wcn3990_rsn {
	uint8_t ie[WCN3990_RSN_IE_LENGTH];
	uint8_t rsn_ie[WCN3990_RSN_IE_MAX];
	unsigned ie_length;
	uint8_t ap_ie[257];
	unsigned ap_ie_length;
	uint8_t m3_ie[257];
	unsigned m3_ie_length;
	uint8_t group_cipher;
	uint8_t pairwise_cipher;
	uint8_t akm;
	uint8_t mgmt_cipher;
	bool pmf;
};

static inline uint16_t
wcn3990_be16(const uint8_t *bytes)
{
	return (uint16_t)bytes[0] << 8 | bytes[1];
}

static inline void
wcn3990_put_be16(uint8_t *bytes, uint16_t value)
{
	bytes[0] = (uint8_t)(value >> 8);
	bytes[1] = (uint8_t)value;
}

static inline uint32_t
wcn3990_be32(const uint8_t *bytes)
{
	return (uint32_t)bytes[0] << 24 | (uint32_t)bytes[1] << 16 | (uint32_t)bytes[2] << 8 | bytes[3];
}

static inline void
wcn3990_put_be32(uint8_t *bytes, uint32_t value)
{
	bytes[0] = (uint8_t)(value >> 24);
	bytes[1] = (uint8_t)(value >> 16);
	bytes[2] = (uint8_t)(value >> 8);
	bytes[3] = (uint8_t)value;
}

static inline uint64_t
wcn3990_be64(const uint8_t *bytes)
{
	return ((uint64_t)wcn3990_be32(bytes) << 32) | wcn3990_be32(bytes + 4);
}

static inline bool
wcn3990_ct_equal(const uint8_t *a, const uint8_t *b, unsigned len)
{
	uint8_t diff = 0;
	for (unsigned i = 0; i < len; i++) {
		diff |= a[i] ^ b[i];
	}
	return diff == 0;
}

/* ---- SHA-1, HMAC-SHA1, PBKDF2-HMAC-SHA1, PRF-384 ---- */

static inline uint32_t
wcn3990_rol32(uint32_t v, unsigned n)
{
	return (v << n) | (v >> (32 - n));
}

static inline void
wcn3990_sha1_block(uint32_t state[5], const uint8_t block[64])
{
	uint32_t w[80];
	for (unsigned i = 0; i < 16; i++) {
		w[i] = wcn3990_be32(block + i * 4);
	}
	for (unsigned i = 16; i < 80; i++) {
		w[i] = wcn3990_rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
	}
	uint32_t a = state[0], b = state[1], c = state[2], d = state[3], e = state[4];
	for (unsigned i = 0; i < 80; i++) {
		uint32_t f, k;
		if (i < 20) {
			f = (b & c) | ((~b) & d);
			k = 0x5a827999u;
		} else if (i < 40) {
			f = b ^ c ^ d;
			k = 0x6ed9eba1u;
		} else if (i < 60) {
			f = (b & c) | (b & d) | (c & d);
			k = 0x8f1bbcdcu;
		} else {
			f = b ^ c ^ d;
			k = 0xca62c1d6u;
		}
		uint32_t temp = wcn3990_rol32(a, 5) + f + e + k + w[i];
		e = d;
		d = c;
		c = wcn3990_rol32(b, 30);
		b = a;
		a = temp;
	}
	state[0] += a;
	state[1] += b;
	state[2] += c;
	state[3] += d;
	state[4] += e;
}

struct wcn3990_sha1_ctx {
	uint32_t state[5];
	uint64_t total;
	uint8_t buf[64];
};

static inline void
wcn3990_sha1_init(struct wcn3990_sha1_ctx *ctx)
{
	ctx->state[0] = 0x67452301u;
	ctx->state[1] = 0xefcdab89u;
	ctx->state[2] = 0x98badcfeu;
	ctx->state[3] = 0x10325476u;
	ctx->state[4] = 0xc3d2e1f0u;
	ctx->total = 0;
}

static inline void
wcn3990_sha1_update(struct wcn3990_sha1_ctx *ctx, const uint8_t *data, unsigned len)
{
	unsigned fill = (unsigned)(ctx->total & 63u);
	ctx->total += len;
	while (len > 0) {
		unsigned take = 64u - fill;
		if (take > len) {
			take = len;
		}
		memcpy(ctx->buf + fill, data, take);
		data += take;
		len -= take;
		fill += take;
		if (fill == 64u) {
			wcn3990_sha1_block(ctx->state, ctx->buf);
			fill = 0;
		}
	}
}

static inline void
wcn3990_sha1_final(struct wcn3990_sha1_ctx *ctx, uint8_t out[20])
{
	uint64_t bits = ctx->total * 8u;
	uint8_t pad = 0x80u;
	wcn3990_sha1_update(ctx, &pad, 1);
	uint8_t zero = 0;
	while ((ctx->total & 63u) != 56u) {
		wcn3990_sha1_update(ctx, &zero, 1);
	}
	uint8_t len_be[8];
	wcn3990_put_be32(len_be, (uint32_t)(bits >> 32));
	wcn3990_put_be32(len_be + 4, (uint32_t)bits);
	wcn3990_sha1_update(ctx, len_be, 8);
	for (unsigned i = 0; i < 5; i++) {
		wcn3990_put_be32(out + i * 4, ctx->state[i]);
	}
}

static inline void
wcn3990_hmac_sha1_pads(const uint8_t *key, unsigned key_len, uint8_t ipad[64], uint8_t opad[64])
{
	uint8_t k[64];
	memset(k, 0, sizeof(k));
	if (key_len > 64u) {
		struct wcn3990_sha1_ctx ctx;
		wcn3990_sha1_init(&ctx);
		wcn3990_sha1_update(&ctx, key, key_len);
		wcn3990_sha1_final(&ctx, k);
	} else if (key_len > 0) {
		memcpy(k, key, key_len);
	}
	for (unsigned i = 0; i < 64u; i++) {
		ipad[i] = k[i] ^ 0x36u;
		opad[i] = k[i] ^ 0x5cu;
	}
	memset(k, 0, sizeof(k));
}

static inline void
wcn3990_hmac_sha1_with_pads(const uint8_t ipad[64], const uint8_t opad[64],
    const uint8_t *data, unsigned len, uint8_t out[20])
{
	struct wcn3990_sha1_ctx ctx;
	uint8_t inner[20];
	wcn3990_sha1_init(&ctx);
	wcn3990_sha1_update(&ctx, ipad, 64);
	wcn3990_sha1_update(&ctx, data, len);
	wcn3990_sha1_final(&ctx, inner);
	wcn3990_sha1_init(&ctx);
	wcn3990_sha1_update(&ctx, opad, 64);
	wcn3990_sha1_update(&ctx, inner, 20);
	wcn3990_sha1_final(&ctx, out);
}

static inline void
wcn3990_hmac_sha1(const uint8_t *key, unsigned key_len, const uint8_t *data, unsigned len, uint8_t out[20])
{
	uint8_t ipad[64], opad[64];
	wcn3990_hmac_sha1_pads(key, key_len, ipad, opad);
	wcn3990_hmac_sha1_with_pads(ipad, opad, data, len, out);
	memset(ipad, 0, sizeof(ipad));
	memset(opad, 0, sizeof(opad));
}

static inline void
wcn3990_wpa_pbkdf2_sha1(const uint8_t *pass, unsigned pass_len, const uint8_t *ssid, unsigned ssid_len,
    uint8_t pmk[32])
{
	uint8_t ipad[64], opad[64], salt[36];
	wcn3990_hmac_sha1_pads(pass, pass_len, ipad, opad);
	unsigned salt_len = ssid_len <= 32u ? ssid_len : 32u;
	memcpy(salt, ssid, salt_len);

	uint8_t digest[40];
	for (uint32_t block = 1; block <= 2; block++) {
		wcn3990_put_be32(salt + salt_len, block);
		uint8_t u[20], f[20];
		wcn3990_hmac_sha1_with_pads(ipad, opad, salt, salt_len + 4u, u);
		memcpy(f, u, 20);
		for (unsigned iter = 1; iter < 4096u; iter++) {
			wcn3990_hmac_sha1_with_pads(ipad, opad, u, 20, u);
			for (unsigned j = 0; j < 20; j++) {
				f[j] ^= u[j];
			}
		}
		memcpy(digest + (block - 1) * 20u, f, 20);
	}
	memcpy(pmk, digest, 32);
	memset(ipad, 0, sizeof(ipad));
	memset(opad, 0, sizeof(opad));
}

static inline bool
wcn3990_akm_sha256(uint8_t akm)
{
	return akm == WCN3990_AKM_SAE || akm == WCN3990_AKM_8021X_SHA256;
}

static inline uint16_t
wcn3990_akm_key_version(uint8_t akm)
{
	return akm == WCN3990_AKM_SAE ? 0u : akm == WCN3990_AKM_8021X_SHA256 ? 3u : 2u;
}

static inline void
wcn3990_wpa_derive_ptk(const uint8_t pmk[32], const uint8_t aa[6], const uint8_t spa[6],
    const uint8_t anonce[32], const uint8_t snonce[32], uint8_t ptk[48])
{
	static const uint8_t label[23] = "Pairwise key expansion";
	uint8_t msg[23 + 76 + 1];
	memcpy(msg, label, sizeof(label));
	uint8_t *p = msg + sizeof(label);
	bool aa_first = memcmp(aa, spa, 6) < 0;
	memcpy(p, aa_first ? aa : spa, 6);
	memcpy(p + 6, aa_first ? spa : aa, 6);
	bool an_first = memcmp(anonce, snonce, 32) < 0;
	memcpy(p + 12, an_first ? anonce : snonce, 32);
	memcpy(p + 44, an_first ? snonce : anonce, 32);

	uint8_t raw[60];
	for (uint8_t i = 0; i < 3; i++) {
		msg[sizeof(msg) - 1] = i;
		wcn3990_hmac_sha1(pmk, 32, msg, sizeof(msg), raw + i * 20u);
	}
	memcpy(ptk, raw, 48);
	memset(raw, 0, sizeof(raw));
}

static inline void
wcn3990_wpa_derive_ptk_sae(const uint8_t pmk[32], const uint8_t aa[6], const uint8_t spa[6],
    const uint8_t anonce[32], const uint8_t snonce[32], uint8_t ptk[48])
{
	static const char label[] = "Pairwise key expansion";
	uint8_t ctx[76];
	bool aa_first = memcmp(aa, spa, 6) < 0;
	memcpy(ctx, aa_first ? aa : spa, 6);
	memcpy(ctx + 6, aa_first ? spa : aa, 6);
	bool an_first = memcmp(anonce, snonce, 32) < 0;
	memcpy(ctx + 12, an_first ? anonce : snonce, 32);
	memcpy(ctx + 44, an_first ? snonce : anonce, 32);
	wcn3990_kdf_sha256_384(pmk, 32, (const uint8_t *)label, sizeof(label) - 1u, ctx, sizeof(ctx), ptk);
}

static inline void
wcn3990_wpa_derive_ptk_rsn(const struct wcn3990_rsn *rsn, const uint8_t pmk[32], const uint8_t aa[6],
    const uint8_t spa[6], const uint8_t anonce[32], const uint8_t snonce[32], uint8_t ptk[48])
{
	if (wcn3990_akm_sha256(rsn->akm)) {
		wcn3990_wpa_derive_ptk_sae(pmk, aa, spa, anonce, snonce, ptk);
	} else {
		wcn3990_wpa_derive_ptk(pmk, aa, spa, anonce, snonce, ptk);
	}
}

/* ---- AES-128 block decrypt and RFC 3394 AES Key Unwrap ---- */

static inline uint8_t
wcn3990_gf_mul(uint8_t a, uint8_t b)
{
	uint8_t r = 0;
	for (unsigned i = 0; i < 8; i++) {
		if (b & 1u) {
			r ^= a;
		}
		uint8_t hi = a & 0x80u;
		a <<= 1;
		if (hi) {
			a ^= 0x1bu;
		}
		b >>= 1;
	}
	return r;
}

static inline void
wcn3990_aes128_decrypt_block(const uint8_t rk[176], const uint8_t in[16], uint8_t out[16])
{
	static const uint8_t rsbox[256] = {
		0x52, 0x09, 0x6a, 0xd5, 0x30, 0x36, 0xa5, 0x38, 0xbf, 0x40, 0xa3, 0x9e, 0x81, 0xf3, 0xd7, 0xfb,
		0x7c, 0xe3, 0x39, 0x82, 0x9b, 0x2f, 0xff, 0x87, 0x34, 0x8e, 0x43, 0x44, 0xc4, 0xde, 0xe9, 0xcb,
		0x54, 0x7b, 0x94, 0x32, 0xa6, 0xc2, 0x23, 0x3d, 0xee, 0x4c, 0x95, 0x0b, 0x42, 0xfa, 0xc3, 0x4e,
		0x08, 0x2e, 0xa1, 0x66, 0x28, 0xd9, 0x24, 0xb2, 0x76, 0x5b, 0xa2, 0x49, 0x6d, 0x8b, 0xd1, 0x25,
		0x72, 0xf8, 0xf6, 0x64, 0x86, 0x68, 0x98, 0x16, 0xd4, 0xa4, 0x5c, 0xcc, 0x5d, 0x65, 0xb6, 0x92,
		0x6c, 0x70, 0x48, 0x50, 0xfd, 0xed, 0xb9, 0xda, 0x5e, 0x15, 0x46, 0x57, 0xa7, 0x8d, 0x9d, 0x84,
		0x90, 0xd8, 0xab, 0x00, 0x8c, 0xbc, 0xd3, 0x0a, 0xf7, 0xe4, 0x58, 0x05, 0xb8, 0xb3, 0x45, 0x06,
		0xd0, 0x2c, 0x1e, 0x8f, 0xca, 0x3f, 0x0f, 0x02, 0xc1, 0xaf, 0xbd, 0x03, 0x01, 0x13, 0x8a, 0x6b,
		0x3a, 0x91, 0x11, 0x41, 0x4f, 0x67, 0xdc, 0xea, 0x97, 0xf2, 0xcf, 0xce, 0xf0, 0xb4, 0xe6, 0x73,
		0x96, 0xac, 0x74, 0x22, 0xe7, 0xad, 0x35, 0x85, 0xe2, 0xf9, 0x37, 0xe8, 0x1c, 0x75, 0xdf, 0x6e,
		0x47, 0xf1, 0x1a, 0x71, 0x1d, 0x29, 0xc5, 0x89, 0x6f, 0xb7, 0x62, 0x0e, 0xaa, 0x18, 0xbe, 0x1b,
		0xfc, 0x56, 0x3e, 0x4b, 0xc6, 0xd2, 0x79, 0x20, 0x9a, 0xdb, 0xc0, 0xfe, 0x78, 0xcd, 0x5a, 0xf4,
		0x1f, 0xdd, 0xa8, 0x33, 0x88, 0x07, 0xc7, 0x31, 0xb1, 0x12, 0x10, 0x59, 0x27, 0x80, 0xec, 0x5f,
		0x60, 0x51, 0x7f, 0xa9, 0x19, 0xb5, 0x4a, 0x0d, 0x2d, 0xe5, 0x7a, 0x9f, 0x93, 0xc9, 0x9c, 0xef,
		0xa0, 0xe0, 0x3b, 0x4d, 0xae, 0x2a, 0xf5, 0xb0, 0xc8, 0xeb, 0xbb, 0x3c, 0x83, 0x53, 0x99, 0x61,
		0x17, 0x2b, 0x04, 0x7e, 0xba, 0x77, 0xd6, 0x26, 0xe1, 0x69, 0x14, 0x63, 0x55, 0x21, 0x0c, 0x7d,
	};
	uint8_t s[16];
	for (unsigned i = 0; i < 16; i++) {
		s[i] = in[i] ^ rk[160u + i];
	}
	for (unsigned round = 9; ; round--) {
		uint8_t t[16];
		t[0] = rsbox[s[0]];
		t[4] = rsbox[s[4]];
		t[8] = rsbox[s[8]];
		t[12] = rsbox[s[12]];
		t[1] = rsbox[s[13]];
		t[5] = rsbox[s[1]];
		t[9] = rsbox[s[5]];
		t[13] = rsbox[s[9]];
		t[2] = rsbox[s[10]];
		t[6] = rsbox[s[14]];
		t[10] = rsbox[s[2]];
		t[14] = rsbox[s[6]];
		t[3] = rsbox[s[7]];
		t[7] = rsbox[s[11]];
		t[11] = rsbox[s[15]];
		t[15] = rsbox[s[3]];
		const uint8_t *k = rk + round * 16u;
		for (unsigned i = 0; i < 16; i++) {
			s[i] = t[i] ^ k[i];
		}
		if (round == 0) {
			break;
		}
		for (unsigned c = 0; c < 4; c++) {
			uint8_t *col = s + c * 4u;
			uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
			col[0] = wcn3990_gf_mul(0x0e, a0) ^ wcn3990_gf_mul(0x0b, a1) ^
			         wcn3990_gf_mul(0x0d, a2) ^ wcn3990_gf_mul(0x09, a3);
			col[1] = wcn3990_gf_mul(0x09, a0) ^ wcn3990_gf_mul(0x0e, a1) ^
			         wcn3990_gf_mul(0x0b, a2) ^ wcn3990_gf_mul(0x0d, a3);
			col[2] = wcn3990_gf_mul(0x0d, a0) ^ wcn3990_gf_mul(0x09, a1) ^
			         wcn3990_gf_mul(0x0e, a2) ^ wcn3990_gf_mul(0x0b, a3);
			col[3] = wcn3990_gf_mul(0x0b, a0) ^ wcn3990_gf_mul(0x0d, a1) ^
			         wcn3990_gf_mul(0x09, a2) ^ wcn3990_gf_mul(0x0e, a3);
		}
	}
	memcpy(out, s, 16);
}

static inline bool
wcn3990_aes128_unwrap(const uint8_t kek[16], const uint8_t *cipher, unsigned cipher_len,
    uint8_t *plain, unsigned *plain_len)
{
	static const uint8_t sbox[256] = {
		0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
		0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
		0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
		0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
		0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
		0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
		0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
		0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
		0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
		0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
		0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
		0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
		0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
		0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
		0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
		0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16,
	};
	static const uint8_t rcon[10] = { 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36 };

	if (cipher_len < 24u || (cipher_len & 7u) != 0 || cipher_len > WCN3990_EAPOL_MAX) {
		return false;
	}
	uint8_t rk[176];
	memcpy(rk, kek, 16);
	for (unsigned i = 4; i < 44; i++) {
		uint8_t tmp[4];
		memcpy(tmp, rk + (i - 1) * 4u, 4);
		if ((i & 3u) == 0) {
			uint8_t z = tmp[0];
			tmp[0] = sbox[tmp[1]] ^ rcon[i / 4u - 1u];
			tmp[1] = sbox[tmp[2]];
			tmp[2] = sbox[tmp[3]];
			tmp[3] = sbox[z];
		}
		for (unsigned b = 0; b < 4; b++) {
			rk[i * 4u + b] = rk[(i - 4u) * 4u + b] ^ tmp[b];
		}
	}

	unsigned n = cipher_len / 8u - 1u;
	uint8_t a[8];
	memcpy(a, cipher, 8);
	memcpy(plain, cipher + 8, n * 8u);
	for (int j = 5; j >= 0; j--) {
		for (unsigned i = n; i >= 1; i--) {
			uint64_t t = (uint64_t)n * (uint64_t)j + i;
			for (unsigned b = 0; b < 8; b++) {
				a[b] ^= (uint8_t)(t >> (56u - b * 8u));
			}
			uint8_t blk[16];
			memcpy(blk, a, 8);
			memcpy(blk + 8, plain + (i - 1u) * 8u, 8);
			wcn3990_aes128_decrypt_block(rk, blk, blk);
			memcpy(a, blk, 8);
			memcpy(plain + (i - 1u) * 8u, blk + 8, 8);
		}
	}
	memset(rk, 0, sizeof(rk));
	static const uint8_t iv[8] = { 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6 };
	if (!wcn3990_ct_equal(a, iv, 8)) {
		memset(plain, 0, n * 8u);
		return false;
	}
	*plain_len = n * 8u;
	return true;
}

/* ---- RSN IE parsing & building (WPA2-PSK, WPA3-SAE and WPA2-Enterprise) ---- */

static inline bool
wcn3990_wpa_select_rsn_akm(const struct hakios_sta_bss *bss, struct wcn3990_rsn *rsn, uint8_t preferred_akm)
{
	static const uint8_t oui[3] = { 0x00, 0x0f, 0xac };
	memset(rsn, 0, sizeof(*rsn));
	if ((bss->capability & 0x13u) != 0x11u || bss->elements_length > sizeof(bss->elements)) {
		return false;
	}
	const uint8_t *p = bss->elements;
	unsigned left = bss->elements_length;
	while (left >= 2) {
		uint8_t id = p[0], len = p[1];
		if (len > left - 2) {
			return false;
		}
		if (id == 48u && len >= 8u && wcn3990_le16(p + 2) == 1u) {
			const uint8_t *body = p + 2;
			unsigned pos = 2;
			if (memcmp(body + pos, oui, 3) != 0) {
				goto next;
			}
			uint8_t group = body[pos + 3];
			if (group != WCN3990_CIPHER_AES_CCM && group != WCN3990_CIPHER_TKIP) {
				goto next;
			}
			pos += 4;
			uint16_t pw_count = wcn3990_le16(body + pos);
			pos += 2;
			if (pw_count == 0 || (unsigned)pw_count * 4u > len - pos) {
				goto next;
			}
			bool has_ccmp = false;
			for (unsigned i = 0; i < pw_count; i++) {
				if (memcmp(body + pos + i * 4u, oui, 3) == 0 &&
				    body[pos + i * 4u + 3] == WCN3990_CIPHER_AES_CCM) {
					has_ccmp = true;
				}
			}
			pos += (unsigned)pw_count * 4u;
			if (!has_ccmp || len - pos < 2u) {
				goto next;
			}
			uint16_t akm_count = wcn3990_le16(body + pos);
			pos += 2;
			if (akm_count == 0 || (unsigned)akm_count * 4u > len - pos) {
				goto next;
			}
			bool has_psk = false, has_sae = false, has_8021x = false, has_8021x_sha256 = false;
			for (unsigned i = 0; i < akm_count; i++) {
				if (memcmp(body + pos + i * 4u, oui, 3) == 0) {
					uint8_t suite = body[pos + i * 4u + 3];
					if (suite == WCN3990_AKM_PSK) {
						has_psk = true;
					} else if (suite == WCN3990_AKM_SAE) {
						has_sae = true;
					} else if (suite == WCN3990_AKM_8021X) {
						has_8021x = true;
					} else if (suite == WCN3990_AKM_8021X_SHA256) {
						has_8021x_sha256 = true;
					}
				}
			}
			pos += (unsigned)akm_count * 4u;
			uint16_t caps = 0;
			if (len - pos >= 2u) {
				caps = wcn3990_le16(body + pos);
				pos += 2;
			}
			bool mfpr = (caps & WCN3990_RSN_CAP_MFPR) != 0;
			bool mfpc = (caps & WCN3990_RSN_CAP_MFPC) != 0;
			uint8_t mgmt = WCN3990_CIPHER_AES_CMAC;
			if (len - pos >= 2u) {
				uint16_t pmkid_count = wcn3990_le16(body + pos);
				pos += 2;
				if ((unsigned)pmkid_count * 16u > len - pos) {
					goto next;
				}
				pos += (unsigned)pmkid_count * 16u;
				if (len - pos >= 4u) {
					if (memcmp(body + pos, oui, 3) != 0) {
						mgmt = 0;
					} else {
						mgmt = body[pos + 3];
					}
				}
			}
			bool can_sae = has_sae && mfpc && mgmt == WCN3990_CIPHER_AES_CMAC;
			bool can_psk = has_psk && !mfpr;
			uint8_t chosen = 0;
			if (preferred_akm == WCN3990_AKM_8021X) {
				if (has_8021x && !mfpr) {
					chosen = WCN3990_AKM_8021X;
				} else if (has_8021x_sha256 && !mfpr) {
					chosen = WCN3990_AKM_8021X_SHA256;
				}
			} else if (preferred_akm == WCN3990_AKM_SAE) {
				if (can_sae) {
					chosen = WCN3990_AKM_SAE;
				}
			} else if (preferred_akm == WCN3990_AKM_PSK) {
				if (can_psk) {
					chosen = WCN3990_AKM_PSK;
				}
			} else {
				if (can_sae) {
					chosen = WCN3990_AKM_SAE;
				} else if (can_psk) {
					chosen = WCN3990_AKM_PSK;
				}
			}
			if (chosen == 0) {
				goto next;
			}
			rsn->group_cipher = group;
			rsn->pairwise_cipher = WCN3990_CIPHER_AES_CCM;
			rsn->akm = chosen;
			if (chosen == WCN3990_AKM_SAE) {
				static const uint8_t sae_tmpl[WCN3990_RSN_IE_MAX] = {
					48, 26, 1, 0,
					0x00, 0x0f, 0xac, 4,
					1, 0, 0x00, 0x0f, 0xac, 4,
					1, 0, 0x00, 0x0f, 0xac, 8,
					0xc0, 0x00,
					0, 0,
					0x00, 0x0f, 0xac, 6,
				};
				memcpy(rsn->rsn_ie, sae_tmpl, sizeof(sae_tmpl));
				rsn->rsn_ie[7] = group;
				rsn->ie_length = sizeof(sae_tmpl);
				rsn->mgmt_cipher = WCN3990_CIPHER_AES_CMAC;
				rsn->pmf = true;
			} else {
				static const uint8_t psk_tmpl[WCN3990_RSN_IE_LENGTH] = {
					48, 20, 1, 0,
					0x00, 0x0f, 0xac, 4,
					1, 0, 0x00, 0x0f, 0xac, 4,
					1, 0, 0x00, 0x0f, 0xac, 2,
					0, 0,
				};
				memcpy(rsn->ie, psk_tmpl, sizeof(psk_tmpl));
				rsn->ie[7] = group;
				rsn->ie[19] = chosen;
				memcpy(rsn->rsn_ie, rsn->ie, sizeof(psk_tmpl));
				rsn->ie_length = sizeof(psk_tmpl);
				rsn->mgmt_cipher = 0;
				rsn->pmf = false;
			}
			rsn->ap_ie_length = 2u + len;
			memcpy(rsn->ap_ie, p, rsn->ap_ie_length);
			return true;
		}
next:
		p += 2u + len;
		left -= 2u + len;
	}
	return false;
}

static inline bool
wcn3990_wpa_select_rsn(const struct hakios_sta_bss *bss, struct wcn3990_rsn *rsn)
{
	return wcn3990_wpa_select_rsn_akm(bss, rsn, WCN3990_AKM_PSK);
}

/* ---- EAPOL-Key 4-way handshake frames ---- */

static inline bool
wcn3990_wpa_eapol_check(const uint8_t *frame, unsigned len, const uint8_t station[6], const uint8_t bssid[6],
    const uint8_t **body_out, unsigned *eapol_len_out)
{
	if (len < 18u + 95u || frame[12] != 0x88u || frame[13] != 0x8eu ||
	    memcmp(frame, station, 6) != 0 || memcmp(frame + 6, bssid, 6) != 0) {
		return false;
	}
	uint8_t ver = frame[14], type = frame[15];
	uint16_t body_len = wcn3990_be16(frame + 16);
	if ((ver != 1u && ver != 2u && ver != 3u) || type != 3u || body_len < 95u || 18u + body_len > len) {
		return false;
	}
	const uint8_t *body = frame + 18u;
	uint16_t kd_len = wcn3990_be16(body + 93);
	if (body[0] != 2u || 95u + kd_len > body_len) {
		return false;
	}
	*body_out = body;
	*eapol_len_out = 4u + body_len;
	return true;
}

static inline void
wcn3990_wpa_eapol_mic(uint8_t akm, const uint8_t kck[16], const uint8_t *data, unsigned len, uint8_t out[16])
{
	if (wcn3990_akm_sha256(akm)) {
		wcn3990_aes128_cmac(kck, data, len, out);
	} else {
		uint8_t mic[20];
		wcn3990_hmac_sha1(kck, 16, data, len, mic);
		memcpy(out, mic, 16);
	}
}

static inline bool
wcn3990_wpa_parse_m1_akm(const uint8_t *frame, unsigned len, const uint8_t station[6], const uint8_t bssid[6],
    uint8_t akm, uint8_t anonce[32], uint8_t replay[8])
{
	const uint8_t *body;
	unsigned eapol_len;
	if (!wcn3990_wpa_eapol_check(frame, len, station, bssid, &body, &eapol_len)) {
		return false;
	}
	uint16_t info = wcn3990_be16(body + 1);
	uint16_t expect = 0x0088u | wcn3990_akm_key_version(akm);
	if ((info & 0x17cfu) != expect) {
		return false;
	}
	memcpy(replay, body + 5, 8);
	memcpy(anonce, body + 13, 32);
	return true;
}

static inline bool
wcn3990_wpa_parse_m1(const uint8_t *frame, unsigned len, const uint8_t station[6], const uint8_t bssid[6],
    uint8_t anonce[32], uint8_t replay[8])
{
	return wcn3990_wpa_parse_m1_akm(frame, len, station, bssid, WCN3990_AKM_PSK, anonce, replay);
}

static inline unsigned
wcn3990_wpa_build_m2_rsn(uint8_t out[WCN3990_EAPOL_M2_MAX], const uint8_t station[6], const uint8_t bssid[6],
    const uint8_t replay[8], const uint8_t snonce[32], const struct wcn3990_rsn *rsn, const uint8_t kck[16])
{
	bool is_sae = rsn->akm == WCN3990_AKM_SAE;
	const uint8_t *ie = (rsn->ie_length != 0 && rsn->ie_length <= WCN3990_RSN_IE_MAX) ? rsn->rsn_ie : rsn->ie;
	unsigned ie_len = (rsn->ie_length != 0 && rsn->ie_length <= WCN3990_RSN_IE_MAX) ?
	    rsn->ie_length : WCN3990_RSN_IE_LENGTH;
	unsigned total = 14u + 4u + 95u + ie_len;
	memset(out, 0, total);
	memcpy(out, bssid, 6);
	memcpy(out + 6, station, 6);
	out[12] = 0x88u;
	out[13] = 0x8eu;
	out[14] = is_sae ? 3u : 1u;
	out[15] = 3u;
	wcn3990_put_be16(out + 16, (uint16_t)(95u + ie_len));
	uint8_t *body = out + 18u;
	body[0] = 2u;
	wcn3990_put_be16(body + 1, 0x0108u | wcn3990_akm_key_version(rsn->akm));
	memcpy(body + 5, replay, 8);
	memcpy(body + 13, snonce, 32);
	wcn3990_put_be16(body + 93, (uint16_t)ie_len);
	memcpy(body + 95, ie, ie_len);
	wcn3990_wpa_eapol_mic(rsn->akm, kck, out + 14u, total - 14u, body + 77);
	return total;
}

static inline void
wcn3990_wpa_build_m2(uint8_t out[WCN3990_EAPOL_M2_LENGTH], const uint8_t station[6], const uint8_t bssid[6],
    const uint8_t replay[8], const uint8_t snonce[32], const struct wcn3990_rsn *rsn, const uint8_t kck[16])
{
	memset(out, 0, WCN3990_EAPOL_M2_LENGTH);
	memcpy(out, bssid, 6);
	memcpy(out + 6, station, 6);
	out[12] = 0x88u;
	out[13] = 0x8eu;
	out[14] = 1u;
	out[15] = 3u;
	wcn3990_put_be16(out + 16, 95u + WCN3990_RSN_IE_LENGTH);
	uint8_t *body = out + 18u;
	body[0] = 2u;
	wcn3990_put_be16(body + 1, 0x010au);
	memcpy(body + 5, replay, 8);
	memcpy(body + 13, snonce, 32);
	wcn3990_put_be16(body + 93, WCN3990_RSN_IE_LENGTH);
	memcpy(body + 95, rsn->ie, WCN3990_RSN_IE_LENGTH);
	uint8_t mic[20];
	wcn3990_hmac_sha1(kck, 16, out + 14u, WCN3990_EAPOL_M2_LENGTH - 14u, mic);
	memcpy(body + 77, mic, 16);
}

static inline bool
wcn3990_rsn_ie_equal(const struct wcn3990_rsn *rsn)
{
	return rsn->m3_ie_length == rsn->ap_ie_length && memcmp(rsn->m3_ie, rsn->ap_ie, rsn->ap_ie_length) == 0;
}

static inline bool
wcn3990_rsn_policy(const uint8_t *ie, unsigned *suites_end, uint16_t *pmf)
{
	unsigned end = 2u + ie[1], at = 8;
	for (unsigned list = 0; list < 2; list++) {
		if (end < at + 2u) {
			return false;
		}
		unsigned count = wcn3990_le16(ie + at);
		at += 2u;
		if (count == 0 || count * 4u > end - at) {
			return false;
		}
		at += count * 4u;
	}
	*suites_end = at;
	*pmf = end >= at + 2u ? wcn3990_le16(ie + at) & (WCN3990_RSN_CAP_MFPR | WCN3990_RSN_CAP_MFPC) : 0;
	return true;
}

/* The version, every cipher and key management suite and the management frame protection bits agree. */
static inline bool
wcn3990_rsn_same_policy(const uint8_t *a, const uint8_t *b)
{
	unsigned a_end, b_end;
	uint16_t a_pmf, b_pmf;
	return wcn3990_rsn_policy(a, &a_end, &a_pmf) && wcn3990_rsn_policy(b, &b_end, &b_pmf) &&
	    a_end == b_end && a_pmf == b_pmf && memcmp(a + 2, b + 2, a_end - 2u) == 0;
}

static inline enum wcn3990_m3_status
wcn3990_wpa_parse_m3_rsn(const uint8_t *frame, unsigned len, const uint8_t station[6], const uint8_t bssid[6],
    const uint8_t min_replay[8], const uint8_t expected_anonce[32], const uint8_t ptk[48],
    struct wcn3990_rsn *rsn, uint8_t replay3[8], uint8_t gtk[32], unsigned *gtk_len_out,
    uint8_t *gtk_id_out, uint8_t rsc[8], struct wcn3990_igtk *igtk_out)
{
	if (igtk_out != NULL) {
		memset(igtk_out, 0, sizeof(*igtk_out));
	}
	const uint8_t *body;
	unsigned eapol_len;
	if (!wcn3990_wpa_eapol_check(frame, len, station, bssid, &body, &eapol_len)) {
		return WCN3990_M3_IGNORE;
	}
	uint16_t info = wcn3990_be16(body + 1);
	if ((info & 0x17cfu) != (0x13c8u | wcn3990_akm_key_version(rsn->akm))) {
		return WCN3990_M3_IGNORE;
	}
	if (wcn3990_be64(body + 5) <= wcn3990_be64(min_replay) ||
	    memcmp(body + 13, expected_anonce, 32) != 0) {
		return WCN3990_M3_IGNORE;
	}
	if (eapol_len > WCN3990_EAPOL_MAX - 14u) {
		return WCN3990_M3_IGNORE;
	}
	uint8_t copy[WCN3990_EAPOL_MAX];
	memcpy(copy, frame + 14u, eapol_len);
	memset(copy + 4u + 77u, 0, 16);
	uint8_t mic[16];
	wcn3990_wpa_eapol_mic(rsn->akm, ptk, copy, eapol_len, mic);
	if (!wcn3990_ct_equal(mic, body + 77, 16)) {
		return WCN3990_M3_BAD_MIC;
	}
	uint16_t kd_len = wcn3990_be16(body + 93);
	uint8_t unwrapped[WCN3990_EAPOL_MAX];
	unsigned plain_len = 0;
	if (!wcn3990_aes128_unwrap(ptk + 16, body + 95, kd_len, unwrapped, &plain_len)) {
		return WCN3990_M3_BAD_KEY_DATA;
	}

	rsn->m3_ie_length = 0;
	unsigned expect_gtk = rsn->group_cipher == WCN3990_CIPHER_TKIP ? 32u : 16u;
	bool got_gtk = false, got_igtk = false;
	const uint8_t *p = unwrapped;
	unsigned left = plain_len;
	while (left >= 2u) {
		if (p[0] == 0xdd && p[1] == 0x00) {
			break;
		}
		uint8_t id = p[0], ie_len = p[1];
		if (ie_len > left - 2u) {
			break;
		}
		static const uint8_t gtk_kde_hdr[4] = { 0x00, 0x0f, 0xac, 0x01 };
		static const uint8_t igtk_kde_hdr[4] = { 0x00, 0x0f, 0xac, 0x09 };
		if (id == 0xdd && ie_len == 6u + expect_gtk && memcmp(p + 2, gtk_kde_hdr, 4) == 0) {
			*gtk_id_out = p[6] & 0x03u;
			memcpy(gtk, p + 8, expect_gtk);
			*gtk_len_out = expect_gtk;
			got_gtk = true;
		} else if (id == 0xdd && ie_len == 28u && memcmp(p + 2, igtk_kde_hdr, 4) == 0) {
			if (igtk_out != NULL) {
				igtk_out->key_id = wcn3990_le16(p + 6);
				memcpy(igtk_out->ipn, p + 8, 6);
				memcpy(igtk_out->key, p + 14, 16);
				igtk_out->present = true;
			}
			got_igtk = true;
		} else if (id == 48u && rsn->ap_ie_length != 0 && rsn->m3_ie_length == 0) {
			rsn->m3_ie_length = 2u + ie_len;
			memcpy(rsn->m3_ie, p, rsn->m3_ie_length);
			if (!wcn3990_rsn_ie_equal(rsn) && (rsn->pmf || !wcn3990_rsn_same_policy(rsn->m3_ie, rsn->ap_ie))) {
				memset(unwrapped, 0, sizeof(unwrapped));
				return WCN3990_M3_BAD_RSN;
			}
		}
		p += 2u + ie_len;
		left -= 2u + ie_len;
	}
	memset(unwrapped, 0, sizeof(unwrapped));
	if (!got_gtk || (rsn->pmf && !got_igtk)) {
		return WCN3990_M3_IGNORE;
	}
	memcpy(replay3, body + 5, 8);
	memcpy(rsc, body + 61, 8);
	return WCN3990_M3_OK;
}

static inline enum wcn3990_m3_status
wcn3990_wpa_parse_m3(const uint8_t *frame, unsigned len, const uint8_t station[6], const uint8_t bssid[6],
    const uint8_t min_replay[8], const uint8_t expected_anonce[32], const uint8_t ptk[48],
    struct wcn3990_rsn *rsn, uint8_t replay3[8], uint8_t gtk[32], unsigned *gtk_len_out,
    uint8_t *gtk_id_out, uint8_t rsc[8])
{
	return wcn3990_wpa_parse_m3_rsn(frame, len, station, bssid, min_replay, expected_anonce, ptk, rsn,
	    replay3, gtk, gtk_len_out, gtk_id_out, rsc, NULL);
}

static inline void
wcn3990_wpa_build_m4_rsn(uint8_t out[WCN3990_EAPOL_M4_LENGTH], const uint8_t station[6], const uint8_t bssid[6],
    const uint8_t replay3[8], const struct wcn3990_rsn *rsn, const uint8_t kck[16])
{
	bool is_sae = rsn->akm == WCN3990_AKM_SAE;
	memset(out, 0, WCN3990_EAPOL_M4_LENGTH);
	memcpy(out, bssid, 6);
	memcpy(out + 6, station, 6);
	out[12] = 0x88u;
	out[13] = 0x8eu;
	out[14] = is_sae ? 3u : 1u;
	out[15] = 3u;
	wcn3990_put_be16(out + 16, 95u);
	uint8_t *body = out + 18u;
	body[0] = 2u;
	wcn3990_put_be16(body + 1, 0x0308u | wcn3990_akm_key_version(rsn->akm));
	memcpy(body + 5, replay3, 8);
	wcn3990_wpa_eapol_mic(rsn->akm, kck, out + 14u, WCN3990_EAPOL_M4_LENGTH - 14u, body + 77);
}

static inline void
wcn3990_wpa_build_m4(uint8_t out[WCN3990_EAPOL_M4_LENGTH], const uint8_t station[6], const uint8_t bssid[6],
    const uint8_t replay3[8], const uint8_t kck[16])
{
	memset(out, 0, WCN3990_EAPOL_M4_LENGTH);
	memcpy(out, bssid, 6);
	memcpy(out + 6, station, 6);
	out[12] = 0x88u;
	out[13] = 0x8eu;
	out[14] = 1u;
	out[15] = 3u;
	wcn3990_put_be16(out + 16, 95u);
	uint8_t *body = out + 18u;
	body[0] = 2u;
	wcn3990_put_be16(body + 1, 0x030au);
	memcpy(body + 5, replay3, 8);
	uint8_t mic[20];
	wcn3990_hmac_sha1(kck, 16, out + 14u, WCN3990_EAPOL_M4_LENGTH - 14u, mic);
	memcpy(body + 77, mic, 16);
}

/* ---- WMI key install and peer authorization ---- */

static inline unsigned
wcn3990_wmi_install_key(uint8_t out[WCN3990_INSTALL_KEY_MAX], uint32_t vdev_id, const uint8_t peer_mac[6],
    uint32_t key_ix, uint32_t key_flags, uint32_t cipher, const uint8_t rsc[8], const uint8_t *key, unsigned key_len)
{
	if ((key_len != 16u && key_len != 32u) ||
	    ((cipher == WCN3990_CIPHER_AES_CCM || cipher == WCN3990_CIPHER_AES_CMAC) && key_len != 16u) ||
	    (cipher == WCN3990_CIPHER_TKIP && key_len != 32u)) {
		return 0;
	}
	unsigned aligned = (key_len + 3u) & ~3u;
	unsigned total = 4u + WCN3990_INSTALL_KEY_FIXED + 4u + aligned;
	memset(out, 0, total);
	uint8_t *p = wcn3990_put_tlv(out, WMI_TAG_VDEV_INSTALL_KEY, WCN3990_INSTALL_KEY_FIXED);
	wcn3990_wmi_put32(p + 0, vdev_id);
	memcpy(p + 4, peer_mac, 6);
	wcn3990_wmi_put32(p + 12, key_ix);
	wcn3990_wmi_put32(p + 16, key_flags);
	wcn3990_wmi_put32(p + 20, cipher);
	if (rsc != NULL) {
		memcpy(p + 24, rsc, 8);
	}
	wcn3990_wmi_put32(p + 80, key_len);
	if (cipher == WCN3990_CIPHER_TKIP) {
		wcn3990_wmi_put32(p + 84, 8u);
		wcn3990_wmi_put32(p + 88, 8u);
	}
	uint8_t *arr = wcn3990_put_tlv(p + WCN3990_INSTALL_KEY_FIXED, WMI_ARRAY_BYTE, aligned);
	memcpy(arr, key, key_len);
	return total;
}

static inline void
wcn3990_wmi_peer_authorize(uint8_t out[WCN3990_PEER_PARAM_SIZE], uint32_t vdev_id, const uint8_t peer_mac[6],
    uint32_t authorized)
{
	memset(out, 0, WCN3990_PEER_PARAM_SIZE);
	uint8_t *p = wcn3990_put_tlv(out, WMI_TAG_PEER_SET_PARAM, WCN3990_PEER_PARAM_SIZE - 4u);
	wcn3990_wmi_put32(p + 0, vdev_id);
	memcpy(p + 4, peer_mac, 6);
	wcn3990_wmi_put32(p + 12, WCN3990_PEER_PARAM_AUTHORIZE);
	wcn3990_wmi_put32(p + 16, authorized);
}

/* ---- 802.1X controlled port ---- */

enum wcn3990_eapol_way {
	WCN3990_EAPOL_DATA = 0,
	WCN3990_EAPOL_KEY,
	WCN3990_EAPOL_STACK,
	WCN3990_EAPOL_DROP,
};

static inline enum wcn3990_eapol_way
wcn3990_eapol_rx_way(const uint8_t *frame, unsigned len, bool enterprise)
{
	if (len < 14u || frame[12] != 0x88u || frame[13] != 0x8eu) {
		return WCN3990_EAPOL_DATA;
	}
	if (len < 18u || 18u + wcn3990_be16(frame + 16) > len) {
		return WCN3990_EAPOL_DROP;
	}
	if (frame[15] == 3u) {
		return WCN3990_EAPOL_KEY;
	}
	return enterprise ? WCN3990_EAPOL_STACK : WCN3990_EAPOL_DROP;
}

static inline bool
wcn3990_port_tx(const uint8_t *frame, unsigned len, bool closed, bool *plain)
{
	bool eapol = len >= 18u && frame[12] == 0x88u && frame[13] == 0x8eu;
	*plain = closed && eapol;
	return !closed || eapol;
}
