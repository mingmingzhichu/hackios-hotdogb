#ifndef WCN3990_SAE_WIRE_H
#define WCN3990_SAE_WIRE_H

enum {
	WCN3990_AUTH_ALG_SAE = 3u,
	WCN3990_SAE_SEQ_COMMIT = 1u,
	WCN3990_SAE_SEQ_CONFIRM = 2u,
	WCN3990_SAE_GROUP_P256 = 19u,
	WCN3990_STATUS_ANTI_CLOGGING_TOKEN_REQ = 76u,
	WCN3990_SAE_TOKEN_MAX = 128u,
	WCN3990_SAE_COMMIT_MIN = 24u + 6u + 2u + 32u + 64u,
	WCN3990_SAE_COMMIT_MAX = WCN3990_SAE_COMMIT_MIN + WCN3990_SAE_TOKEN_MAX,
	WCN3990_SAE_CONFIRM_LENGTH = 24u + 6u + 2u + 32u,
};

enum wcn3990_sae_rx_status {
	WCN3990_SAE_RX_IGNORE = 0,
	WCN3990_SAE_RX_OK = 1,
	WCN3990_SAE_RX_TOKEN_REQ = 2,
	WCN3990_SAE_RX_REJECT = -1,
};

static inline uint16_t
wcn3990_sae_le16(const uint8_t *b)
{
	return (uint16_t)(b[0] | ((uint16_t)b[1] << 8));
}

static inline void
wcn3990_sae_put_le16(uint8_t *b, uint16_t v)
{
	b[0] = (uint8_t)v;
	b[1] = (uint8_t)(v >> 8);
}

static inline uint32_t
wcn3990_sae_be32(const uint8_t *b)
{
	return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
}

static inline void
wcn3990_sae_put_be32(uint8_t *b, uint32_t v)
{
	b[0] = (uint8_t)(v >> 24);
	b[1] = (uint8_t)(v >> 16);
	b[2] = (uint8_t)(v >> 8);
	b[3] = (uint8_t)v;
}

static inline bool
wcn3990_sae_ct_equal(const uint8_t *a, const uint8_t *b, unsigned len)
{
	uint8_t diff = 0;
	for (unsigned i = 0; i < len; i++) {
		diff |= a[i] ^ b[i];
	}
	return diff == 0;
}

static inline uint32_t
wcn3990_ror32(uint32_t v, unsigned n)
{
	return (v >> n) | (v << (32u - n));
}

/* ---- SHA-256, HMAC-SHA256, KDF-SHA256 ---- */

struct wcn3990_sha256_ctx {
	uint32_t state[8];
	uint64_t total;
	uint8_t buf[64];
};

static inline void
wcn3990_sha256_block(uint32_t state[8], const uint8_t block[64])
{
	static const uint32_t k[64] = {
		0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
		0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
		0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
		0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
		0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
		0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
		0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
		0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
		0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
		0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
		0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
		0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
		0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
		0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
		0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
		0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
	};
	uint32_t w[64];
	for (unsigned i = 0; i < 16; i++) {
		w[i] = wcn3990_sae_be32(block + i * 4u);
	}
	for (unsigned i = 16; i < 64; i++) {
		uint32_t s0 = wcn3990_ror32(w[i - 15], 7) ^ wcn3990_ror32(w[i - 15], 18) ^ (w[i - 15] >> 3);
		uint32_t s1 = wcn3990_ror32(w[i - 2], 17) ^ wcn3990_ror32(w[i - 2], 19) ^ (w[i - 2] >> 10);
		w[i] = w[i - 16] + s0 + w[i - 7] + s1;
	}
	uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
	uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
	for (unsigned i = 0; i < 64; i++) {
		uint32_t s1 = wcn3990_ror32(e, 6) ^ wcn3990_ror32(e, 11) ^ wcn3990_ror32(e, 25);
		uint32_t ch = (e & f) ^ ((~e) & g);
		uint32_t t1 = h + s1 + ch + k[i] + w[i];
		uint32_t s0 = wcn3990_ror32(a, 2) ^ wcn3990_ror32(a, 13) ^ wcn3990_ror32(a, 22);
		uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
		uint32_t t2 = s0 + maj;
		h = g;
		g = f;
		f = e;
		e = d + t1;
		d = c;
		c = b;
		b = a;
		a = t1 + t2;
	}
	state[0] += a;
	state[1] += b;
	state[2] += c;
	state[3] += d;
	state[4] += e;
	state[5] += f;
	state[6] += g;
	state[7] += h;
}

static inline void
wcn3990_sha256_init(struct wcn3990_sha256_ctx *ctx)
{
	ctx->state[0] = 0x6a09e667u;
	ctx->state[1] = 0xbb67ae85u;
	ctx->state[2] = 0x3c6ef372u;
	ctx->state[3] = 0xa54ff53au;
	ctx->state[4] = 0x510e527fu;
	ctx->state[5] = 0x9b05688cu;
	ctx->state[6] = 0x1f83d9abu;
	ctx->state[7] = 0x5be0cd19u;
	ctx->total = 0;
}

static inline void
wcn3990_sha256_update(struct wcn3990_sha256_ctx *ctx, const uint8_t *data, unsigned len)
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
			wcn3990_sha256_block(ctx->state, ctx->buf);
			fill = 0;
		}
	}
}

static inline void
wcn3990_sha256_final(struct wcn3990_sha256_ctx *ctx, uint8_t out[32])
{
	uint64_t bits = ctx->total * 8u;
	uint8_t pad = 0x80u;
	wcn3990_sha256_update(ctx, &pad, 1);
	uint8_t zero = 0;
	while ((ctx->total & 63u) != 56u) {
		wcn3990_sha256_update(ctx, &zero, 1);
	}
	uint8_t len_be[8];
	wcn3990_sae_put_be32(len_be, (uint32_t)(bits >> 32));
	wcn3990_sae_put_be32(len_be + 4, (uint32_t)bits);
	wcn3990_sha256_update(ctx, len_be, 8);
	for (unsigned i = 0; i < 8; i++) {
		wcn3990_sae_put_be32(out + i * 4u, ctx->state[i]);
	}
}

static inline void
wcn3990_sha256(const uint8_t *data, unsigned len, uint8_t out[32])
{
	struct wcn3990_sha256_ctx ctx;
	wcn3990_sha256_init(&ctx);
	wcn3990_sha256_update(&ctx, data, len);
	wcn3990_sha256_final(&ctx, out);
}

struct wcn3990_hmac_sha256_ctx {
	struct wcn3990_sha256_ctx inner;
	uint8_t opad[64];
};

static inline void
wcn3990_hmac_sha256_init(struct wcn3990_hmac_sha256_ctx *ctx, const uint8_t *key, unsigned key_len)
{
	uint8_t k[64], ipad[64];
	memset(k, 0, sizeof(k));
	if (key_len > 64u) {
		wcn3990_sha256(key, key_len, k);
	} else if (key_len > 0) {
		memcpy(k, key, key_len);
	}
	for (unsigned i = 0; i < 64u; i++) {
		ipad[i] = k[i] ^ 0x36u;
		ctx->opad[i] = k[i] ^ 0x5cu;
	}
	wcn3990_sha256_init(&ctx->inner);
	wcn3990_sha256_update(&ctx->inner, ipad, 64);
	memset(k, 0, sizeof(k));
	memset(ipad, 0, sizeof(ipad));
}

static inline void
wcn3990_hmac_sha256_update(struct wcn3990_hmac_sha256_ctx *ctx, const uint8_t *data, unsigned len)
{
	wcn3990_sha256_update(&ctx->inner, data, len);
}

static inline void
wcn3990_hmac_sha256_final(struct wcn3990_hmac_sha256_ctx *ctx, uint8_t out[32])
{
	uint8_t inner_hash[32];
	wcn3990_sha256_final(&ctx->inner, inner_hash);
	struct wcn3990_sha256_ctx outer;
	wcn3990_sha256_init(&outer);
	wcn3990_sha256_update(&outer, ctx->opad, 64);
	wcn3990_sha256_update(&outer, inner_hash, 32);
	wcn3990_sha256_final(&outer, out);
	memset(inner_hash, 0, sizeof(inner_hash));
	memset(ctx->opad, 0, sizeof(ctx->opad));
}

static inline void
wcn3990_hmac_sha256(const uint8_t *key, unsigned key_len, const uint8_t *data, unsigned len, uint8_t out[32])
{
	struct wcn3990_hmac_sha256_ctx ctx;
	wcn3990_hmac_sha256_init(&ctx, key, key_len);
	wcn3990_hmac_sha256_update(&ctx, data, len);
	wcn3990_hmac_sha256_final(&ctx, out);
}

static inline void
wcn3990_kdf_sha256(const uint8_t *key, unsigned key_len, const uint8_t *label, unsigned label_len,
    const uint8_t *context, unsigned context_len, uint8_t *out, unsigned out_len)
{
	uint8_t len_le[2];
	wcn3990_sae_put_le16(len_le, (uint16_t)(out_len * 8u));
	unsigned pos = 0;
	for (uint16_t iter = 1; pos < out_len; iter++) {
		uint8_t iter_le[2], block[32];
		wcn3990_sae_put_le16(iter_le, iter);
		struct wcn3990_hmac_sha256_ctx ctx;
		wcn3990_hmac_sha256_init(&ctx, key, key_len);
		wcn3990_hmac_sha256_update(&ctx, iter_le, 2);
		wcn3990_hmac_sha256_update(&ctx, label, label_len);
		wcn3990_hmac_sha256_update(&ctx, context, context_len);
		wcn3990_hmac_sha256_update(&ctx, len_le, 2);
		wcn3990_hmac_sha256_final(&ctx, block);
		unsigned take = out_len - pos;
		if (take > 32u) {
			take = 32u;
		}
		memcpy(out + pos, block, take);
		pos += take;
		memset(block, 0, sizeof(block));
	}
}

static inline void
wcn3990_kdf_sha256_384(const uint8_t *key, unsigned key_len, const uint8_t *label, unsigned label_len,
    const uint8_t *context, unsigned context_len, uint8_t out[48])
{
	wcn3990_kdf_sha256(key, key_len, label, label_len, context, context_len, out, 48u);
}

/* ---- AES-128 encrypt and AES-128-CMAC (RFC 4493) ---- */

static inline uint8_t
wcn3990_sae_gf_mul2(uint8_t a)
{
	return (uint8_t)((a << 1) ^ ((a & 0x80u) ? 0x1bu : 0u));
}

static inline void
wcn3990_aes128_expand_key(const uint8_t key[16], uint8_t rk[176])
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
	memcpy(rk, key, 16);
	for (unsigned i = 4; i < 44; i++) {
		uint8_t tmp[4];
		memcpy(tmp, rk + (i - 1u) * 4u, 4);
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
}

static inline void
wcn3990_aes128_encrypt_block(const uint8_t rk[176], const uint8_t in[16], uint8_t out[16])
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
	uint8_t s[16];
	for (unsigned i = 0; i < 16; i++) {
		s[i] = in[i] ^ rk[i];
	}
	for (unsigned r = 1; r <= 10; r++) {
		uint8_t t[16];
		t[0] = sbox[s[0]];
		t[4] = sbox[s[4]];
		t[8] = sbox[s[8]];
		t[12] = sbox[s[12]];
		t[1] = sbox[s[5]];
		t[5] = sbox[s[9]];
		t[9] = sbox[s[13]];
		t[13] = sbox[s[1]];
		t[2] = sbox[s[10]];
		t[6] = sbox[s[14]];
		t[10] = sbox[s[2]];
		t[14] = sbox[s[6]];
		t[3] = sbox[s[15]];
		t[7] = sbox[s[3]];
		t[11] = sbox[s[7]];
		t[15] = sbox[s[11]];
		if (r < 10) {
			for (unsigned c = 0; c < 4; c++) {
				uint8_t *col = t + c * 4u;
				uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
				uint8_t x0 = wcn3990_sae_gf_mul2(a0);
				uint8_t x1 = wcn3990_sae_gf_mul2(a1);
				uint8_t x2 = wcn3990_sae_gf_mul2(a2);
				uint8_t x3 = wcn3990_sae_gf_mul2(a3);
				col[0] = x0 ^ x1 ^ a1 ^ a2 ^ a3;
				col[1] = a0 ^ x1 ^ x2 ^ a2 ^ a3;
				col[2] = a0 ^ a1 ^ x2 ^ x3 ^ a3;
				col[3] = x0 ^ a0 ^ a1 ^ a2 ^ x3;
			}
		}
		for (unsigned i = 0; i < 16; i++) {
			s[i] = t[i] ^ rk[r * 16u + i];
		}
	}
	memcpy(out, s, 16);
}

static inline void
wcn3990_cmac_shift_left(const uint8_t in[16], uint8_t out[16])
{
	uint8_t carry = 0;
	for (unsigned i = 16; i > 0; i--) {
		uint8_t b = in[i - 1u];
		out[i - 1u] = (uint8_t)((b << 1) | carry);
		carry = (b >> 7) & 1u;
	}
	if (in[0] & 0x80u) {
		out[15] ^= 0x87u;
	}
}

static inline void
wcn3990_aes128_cmac(const uint8_t key[16], const uint8_t *msg, unsigned msg_len, uint8_t out[16])
{
	uint8_t rk[176], l[16], k1[16], k2[16], x[16], y[16];
	wcn3990_aes128_expand_key(key, rk);
	memset(x, 0, 16);
	wcn3990_aes128_encrypt_block(rk, x, l);
	wcn3990_cmac_shift_left(l, k1);
	wcn3990_cmac_shift_left(k1, k2);

	unsigned n = (msg_len + 15u) / 16u;
	bool complete = msg_len > 0 && (msg_len & 15u) == 0;
	if (n == 0) {
		n = 1;
	}
	for (unsigned i = 0; i + 1u < n; i++) {
		for (unsigned j = 0; j < 16; j++) {
			y[j] = x[j] ^ msg[i * 16u + j];
		}
		wcn3990_aes128_encrypt_block(rk, y, x);
	}
	uint8_t last[16];
	memset(last, 0, 16);
	unsigned tail = msg_len - (n - 1u) * 16u;
	if (tail > 0) {
		memcpy(last, msg + (n - 1u) * 16u, tail);
	}
	if (complete) {
		for (unsigned j = 0; j < 16; j++) {
			y[j] = x[j] ^ last[j] ^ k1[j];
		}
	} else {
		last[tail] = 0x80u;
		for (unsigned j = 0; j < 16; j++) {
			y[j] = x[j] ^ last[j] ^ k2[j];
		}
	}
	wcn3990_aes128_encrypt_block(rk, y, out);
	memset(rk, 0, sizeof(rk));
	memset(l, 0, sizeof(l));
	memset(k1, 0, sizeof(k1));
	memset(k2, 0, sizeof(k2));
}

/* ---- NIST P-256 (Group 19) arithmetic ---- */

struct wcn3990_u256 {
	uint32_t w[8];
};

struct wcn3990_p256_point {
	struct wcn3990_u256 x;
	struct wcn3990_u256 y;
	bool inf;
};

struct wcn3990_p256_jac {
	struct wcn3990_u256 x;
	struct wcn3990_u256 y;
	struct wcn3990_u256 z;
	bool inf;
};

static const struct wcn3990_u256 wcn3990_p256_p = {
	{ 0xffffffffu, 0xffffffffu, 0xffffffffu, 0x00000000u,
	  0x00000000u, 0x00000000u, 0x00000001u, 0xffffffffu }
};

static const struct wcn3990_u256 wcn3990_p256_n = {
	{ 0xfc632551u, 0xf3b9cac2u, 0xa7179e84u, 0xbce6faadu,
	  0xffffffffu, 0xffffffffu, 0x00000000u, 0xffffffffu }
};

static const struct wcn3990_u256 wcn3990_p256_b = {
	{ 0x27d2604bu, 0x3bce3c3eu, 0xcc53b0f6u, 0x651d06b0u,
	  0x769886bcu, 0xb3ebbd55u, 0xaa3a93e7u, 0x5ac635d8u }
};

static const struct wcn3990_p256_point wcn3990_p256_g = {
	{ { 0xd898c296u, 0xf4a13945u, 0x2deb33a0u, 0x77037d81u,
	    0x63a440f2u, 0xf8bce6e5u, 0xe12c4247u, 0x6b17d1f2u } },
	{ { 0x37bf51f5u, 0xcbb64068u, 0x6b315eceu, 0x2bce3357u,
	    0x7c0f9e16u, 0x8ee7eb4au, 0xfe1a7f9bu, 0x4fe342e2u } },
	false
};

static inline void
wcn3990_u256_from_be(struct wcn3990_u256 *r, const uint8_t in[32])
{
	for (unsigned i = 0; i < 8; i++) {
		r->w[7u - i] = wcn3990_sae_be32(in + i * 4u);
	}
}

static inline void
wcn3990_u256_to_be(const struct wcn3990_u256 *a, uint8_t out[32])
{
	for (unsigned i = 0; i < 8; i++) {
		wcn3990_sae_put_be32(out + i * 4u, a->w[7u - i]);
	}
}

static inline int
wcn3990_u256_cmp(const struct wcn3990_u256 *a, const struct wcn3990_u256 *b)
{
	for (unsigned i = 8; i > 0; i--) {
		if (a->w[i - 1u] != b->w[i - 1u]) {
			return a->w[i - 1u] < b->w[i - 1u] ? -1 : 1;
		}
	}
	return 0;
}

static inline bool
wcn3990_u256_is_zero(const struct wcn3990_u256 *a)
{
	uint32_t v = 0;
	for (unsigned i = 0; i < 8; i++) {
		v |= a->w[i];
	}
	return v == 0;
}

static inline uint32_t
wcn3990_u256_add_raw(struct wcn3990_u256 *r, const struct wcn3990_u256 *a, const struct wcn3990_u256 *b)
{
	uint64_t c = 0;
	for (unsigned i = 0; i < 8; i++) {
		uint64_t s = (uint64_t)a->w[i] + b->w[i] + c;
		r->w[i] = (uint32_t)s;
		c = s >> 32;
	}
	return (uint32_t)c;
}

static inline uint32_t
wcn3990_u256_sub_raw(struct wcn3990_u256 *r, const struct wcn3990_u256 *a, const struct wcn3990_u256 *b)
{
	uint64_t borrow = 0;
	for (unsigned i = 0; i < 8; i++) {
		uint64_t av = a->w[i];
		uint64_t bv = (uint64_t)b->w[i] + borrow;
		r->w[i] = (uint32_t)(av - bv);
		borrow = av < bv ? 1u : 0u;
	}
	return (uint32_t)borrow;
}

static inline void
wcn3990_mod_add(struct wcn3990_u256 *r, const struct wcn3990_u256 *a, const struct wcn3990_u256 *b,
    const struct wcn3990_u256 *m)
{
	uint32_t c = wcn3990_u256_add_raw(r, a, b);
	if (c != 0 || wcn3990_u256_cmp(r, m) >= 0) {
		wcn3990_u256_sub_raw(r, r, m);
	}
}

static inline void
wcn3990_mod_sub(struct wcn3990_u256 *r, const struct wcn3990_u256 *a, const struct wcn3990_u256 *b,
    const struct wcn3990_u256 *m)
{
	if (wcn3990_u256_sub_raw(r, a, b) != 0) {
		wcn3990_u256_add_raw(r, r, m);
	}
}

static inline void
wcn3990_fp_add(struct wcn3990_u256 *r, const struct wcn3990_u256 *a, const struct wcn3990_u256 *b)
{
	wcn3990_mod_add(r, a, b, &wcn3990_p256_p);
}

static inline void
wcn3990_fp_sub(struct wcn3990_u256 *r, const struct wcn3990_u256 *a, const struct wcn3990_u256 *b)
{
	wcn3990_mod_sub(r, a, b, &wcn3990_p256_p);
}

static inline void
wcn3990_fp_neg(struct wcn3990_u256 *r, const struct wcn3990_u256 *a)
{
	if (wcn3990_u256_is_zero(a)) {
		memset(r, 0, sizeof(*r));
	} else {
		wcn3990_u256_sub_raw(r, &wcn3990_p256_p, a);
	}
}

static inline void
wcn3990_fp_mul(struct wcn3990_u256 *r, const struct wcn3990_u256 *a, const struct wcn3990_u256 *b)
{
	uint32_t prod[16];
	memset(prod, 0, sizeof(prod));
	for (unsigned i = 0; i < 8; i++) {
		uint64_t carry = 0;
		for (unsigned j = 0; j < 8; j++) {
			uint64_t v = (uint64_t)a->w[i] * b->w[j] + prod[i + j] + carry;
			prod[i + j] = (uint32_t)v;
			carry = v >> 32;
		}
		prod[i + 8] = (uint32_t)carry;
	}
	int64_t c[16];
	for (unsigned i = 0; i < 16; i++) {
		c[i] = (int64_t)prod[i];
	}
	int64_t acc[8];
	acc[0] = c[0] + c[8] + c[9] - c[11] - c[12] - c[13] - c[14];
	acc[1] = c[1] + c[9] + c[10] - c[12] - c[13] - c[14] - c[15];
	acc[2] = c[2] + c[10] + c[11] - c[13] - c[14] - c[15];
	acc[3] = c[3] + 2 * c[11] + 2 * c[12] + c[13] - c[15] - c[8] - c[9];
	acc[4] = c[4] + 2 * c[12] + 2 * c[13] + c[14] - c[9] - c[10];
	acc[5] = c[5] + 2 * c[13] + 2 * c[14] + c[15] - c[10] - c[11];
	acc[6] = c[6] + 3 * c[14] + 2 * c[15] + c[13] - c[8] - c[9];
	acc[7] = c[7] + 3 * c[15] + c[8] - c[10] - c[11] - c[12] - c[13];

	int64_t carry = 0;
	for (unsigned i = 0; i < 8; i++) {
		int64_t v = acc[i] + carry;
		r->w[i] = (uint32_t)(uint64_t)v;
		carry = (v - (int64_t)(uint64_t)r->w[i]) / 4294967296LL;
	}
	while (carry > 0) {
		carry -= (int64_t)wcn3990_u256_sub_raw(r, r, &wcn3990_p256_p);
	}
	while (carry < 0) {
		carry += (int64_t)wcn3990_u256_add_raw(r, r, &wcn3990_p256_p);
	}
	if (wcn3990_u256_cmp(r, &wcn3990_p256_p) >= 0) {
		wcn3990_u256_sub_raw(r, r, &wcn3990_p256_p);
	}
}

static inline void
wcn3990_fp_sqr(struct wcn3990_u256 *r, const struct wcn3990_u256 *a)
{
	wcn3990_fp_mul(r, a, a);
}

static inline void
wcn3990_fp_pow(struct wcn3990_u256 *r, const struct wcn3990_u256 *base, const struct wcn3990_u256 *exp)
{
	struct wcn3990_u256 res = { { 1u, 0, 0, 0, 0, 0, 0, 0 } };
	struct wcn3990_u256 b = *base;
	for (unsigned i = 0; i < 256; i++) {
		if ((exp->w[i >> 5] >> (i & 31u)) & 1u) {
			wcn3990_fp_mul(&res, &res, &b);
		}
		wcn3990_fp_sqr(&b, &b);
	}
	*r = res;
}

static inline void
wcn3990_fp_inv(struct wcn3990_u256 *r, const struct wcn3990_u256 *a)
{
	static const struct wcn3990_u256 p_minus_2 = {
		{ 0xfffffffdu, 0xffffffffu, 0xffffffffu, 0x00000000u,
		  0x00000000u, 0x00000000u, 0x00000001u, 0xffffffffu }
	};
	wcn3990_fp_pow(r, a, &p_minus_2);
}

static inline bool
wcn3990_fp_sqrt(struct wcn3990_u256 *r, const struct wcn3990_u256 *a)
{
	static const struct wcn3990_u256 p_plus_1_div_4 = {
		{ 0x00000000u, 0x00000000u, 0x40000000u, 0x00000000u,
		  0x00000000u, 0x40000000u, 0xc0000000u, 0x3fffffffu }
	};
	struct wcn3990_u256 y, check;
	wcn3990_fp_pow(&y, a, &p_plus_1_div_4);
	wcn3990_fp_sqr(&check, &y);
	if (wcn3990_u256_cmp(&check, a) != 0) {
		return false;
	}
	*r = y;
	return true;
}

static inline void
wcn3990_p256_rhs(struct wcn3990_u256 *y2, const struct wcn3990_u256 *x)
{
	struct wcn3990_u256 t, three_x;
	wcn3990_fp_sqr(&t, x);
	wcn3990_fp_mul(&t, &t, x);
	wcn3990_fp_add(&three_x, x, x);
	wcn3990_fp_add(&three_x, &three_x, x);
	wcn3990_fp_sub(&t, &t, &three_x);
	wcn3990_fp_add(y2, &t, &wcn3990_p256_b);
}

static inline bool
wcn3990_p256_point_valid(const struct wcn3990_p256_point *pt)
{
	if (pt->inf || wcn3990_u256_cmp(&pt->x, &wcn3990_p256_p) >= 0 ||
	    wcn3990_u256_cmp(&pt->y, &wcn3990_p256_p) >= 0) {
		return false;
	}
	struct wcn3990_u256 lhs, rhs;
	wcn3990_fp_sqr(&lhs, &pt->y);
	wcn3990_p256_rhs(&rhs, &pt->x);
	return wcn3990_u256_cmp(&lhs, &rhs) == 0;
}

static inline void
wcn3990_p256_point_neg(struct wcn3990_p256_point *r, const struct wcn3990_p256_point *a)
{
	*r = *a;
	if (!a->inf) {
		wcn3990_fp_neg(&r->y, &a->y);
	}
}

static inline void
wcn3990_p256_jac_double(struct wcn3990_p256_jac *r, const struct wcn3990_p256_jac *p)
{
	if (p->inf || wcn3990_u256_is_zero(&p->y)) {
		memset(r, 0, sizeof(*r));
		r->inf = true;
		return;
	}
	struct wcn3990_u256 delta, gamma, beta, alpha, t1, t2, x3, y3, z3;
	wcn3990_fp_sqr(&delta, &p->z);
	wcn3990_fp_sqr(&gamma, &p->y);
	wcn3990_fp_mul(&beta, &p->x, &gamma);
	wcn3990_fp_sub(&t1, &p->x, &delta);
	wcn3990_fp_add(&t2, &p->x, &delta);
	wcn3990_fp_mul(&alpha, &t1, &t2);
	wcn3990_fp_add(&t1, &alpha, &alpha);
	wcn3990_fp_add(&alpha, &t1, &alpha);

	wcn3990_fp_add(&t1, &beta, &beta);
	wcn3990_fp_add(&t1, &t1, &t1);
	wcn3990_fp_add(&t2, &t1, &t1);
	wcn3990_fp_sqr(&x3, &alpha);
	wcn3990_fp_sub(&x3, &x3, &t2);

	wcn3990_fp_add(&z3, &p->y, &p->z);
	wcn3990_fp_sqr(&z3, &z3);
	wcn3990_fp_sub(&z3, &z3, &gamma);
	wcn3990_fp_sub(&z3, &z3, &delta);

	wcn3990_fp_sub(&t1, &t1, &x3);
	wcn3990_fp_mul(&y3, &alpha, &t1);
	wcn3990_fp_sqr(&t2, &gamma);
	wcn3990_fp_add(&t2, &t2, &t2);
	wcn3990_fp_add(&t2, &t2, &t2);
	wcn3990_fp_add(&t2, &t2, &t2);
	wcn3990_fp_sub(&y3, &y3, &t2);

	r->x = x3;
	r->y = y3;
	r->z = z3;
	r->inf = false;
}

static inline void
wcn3990_p256_jac_add(struct wcn3990_p256_jac *r, const struct wcn3990_p256_jac *p, const struct wcn3990_p256_jac *q)
{
	if (p->inf) {
		*r = *q;
		return;
	}
	if (q->inf) {
		*r = *p;
		return;
	}
	struct wcn3990_u256 z1z1, z2z2, u1, u2, s1, s2, h, i_val, j_val, rr, v, t1, t2;
	wcn3990_fp_sqr(&z1z1, &p->z);
	wcn3990_fp_sqr(&z2z2, &q->z);
	wcn3990_fp_mul(&u1, &p->x, &z2z2);
	wcn3990_fp_mul(&u2, &q->x, &z1z1);
	wcn3990_fp_mul(&s1, &p->y, &q->z);
	wcn3990_fp_mul(&s1, &s1, &z2z2);
	wcn3990_fp_mul(&s2, &q->y, &p->z);
	wcn3990_fp_mul(&s2, &s2, &z1z1);
	if (wcn3990_u256_cmp(&u1, &u2) == 0) {
		if (wcn3990_u256_cmp(&s1, &s2) == 0) {
			wcn3990_p256_jac_double(r, p);
		} else {
			memset(r, 0, sizeof(*r));
			r->inf = true;
		}
		return;
	}
	wcn3990_fp_sub(&h, &u2, &u1);
	wcn3990_fp_add(&t1, &h, &h);
	wcn3990_fp_sqr(&i_val, &t1);
	wcn3990_fp_mul(&j_val, &h, &i_val);
	wcn3990_fp_sub(&rr, &s2, &s1);
	wcn3990_fp_add(&rr, &rr, &rr);
	wcn3990_fp_mul(&v, &u1, &i_val);

	struct wcn3990_u256 x3, y3, z3;
	wcn3990_fp_sqr(&x3, &rr);
	wcn3990_fp_sub(&x3, &x3, &j_val);
	wcn3990_fp_add(&t1, &v, &v);
	wcn3990_fp_sub(&x3, &x3, &t1);

	wcn3990_fp_sub(&t1, &v, &x3);
	wcn3990_fp_mul(&y3, &rr, &t1);
	wcn3990_fp_mul(&t2, &s1, &j_val);
	wcn3990_fp_add(&t2, &t2, &t2);
	wcn3990_fp_sub(&y3, &y3, &t2);

	wcn3990_fp_add(&z3, &p->z, &q->z);
	wcn3990_fp_sqr(&z3, &z3);
	wcn3990_fp_sub(&z3, &z3, &z1z1);
	wcn3990_fp_sub(&z3, &z3, &z2z2);
	wcn3990_fp_mul(&z3, &z3, &h);

	r->x = x3;
	r->y = y3;
	r->z = z3;
	r->inf = false;
}

static inline void
wcn3990_p256_jac_to_affine(struct wcn3990_p256_point *r, const struct wcn3990_p256_jac *p)
{
	if (p->inf || wcn3990_u256_is_zero(&p->z)) {
		memset(r, 0, sizeof(*r));
		r->inf = true;
		return;
	}
	struct wcn3990_u256 zinv, zinv2, zinv3;
	wcn3990_fp_inv(&zinv, &p->z);
	wcn3990_fp_sqr(&zinv2, &zinv);
	wcn3990_fp_mul(&zinv3, &zinv2, &zinv);
	wcn3990_fp_mul(&r->x, &p->x, &zinv2);
	wcn3990_fp_mul(&r->y, &p->y, &zinv3);
	r->inf = false;
}

static inline void
wcn3990_p256_point_add(struct wcn3990_p256_point *r, const struct wcn3990_p256_point *a,
    const struct wcn3990_p256_point *b)
{
	struct wcn3990_p256_jac ja, jb, jr;
	static const struct wcn3990_u256 one = { { 1u, 0, 0, 0, 0, 0, 0, 0 } };
	ja.x = a->x;
	ja.y = a->y;
	ja.z = one;
	ja.inf = a->inf;
	jb.x = b->x;
	jb.y = b->y;
	jb.z = one;
	jb.inf = b->inf;
	wcn3990_p256_jac_add(&jr, &ja, &jb);
	wcn3990_p256_jac_to_affine(r, &jr);
}

static inline void
wcn3990_p256_scalar_mul(struct wcn3990_p256_point *r, const struct wcn3990_u256 *k,
    const struct wcn3990_p256_point *p)
{
	struct wcn3990_p256_jac acc, base;
	memset(&acc, 0, sizeof(acc));
	acc.inf = true;
	if (p->inf || wcn3990_u256_is_zero(k)) {
		memset(r, 0, sizeof(*r));
		r->inf = true;
		return;
	}
	base.x = p->x;
	base.y = p->y;
	memset(&base.z, 0, sizeof(base.z));
	base.z.w[0] = 1u;
	base.inf = false;
	for (unsigned i = 256; i > 0; i--) {
		wcn3990_p256_jac_double(&acc, &acc);
		if ((k->w[(i - 1u) >> 5] >> ((i - 1u) & 31u)) & 1u) {
			wcn3990_p256_jac_add(&acc, &acc, &base);
		}
	}
	wcn3990_p256_jac_to_affine(r, &acc);
}

/* ---- SAE Hunting-and-Pecking PWE and Commit/Confirm ---- */

static inline bool
wcn3990_sae_scalar_valid(const struct wcn3990_u256 *s)
{
	static const struct wcn3990_u256 one = { { 1u, 0, 0, 0, 0, 0, 0, 0 } };
	return wcn3990_u256_cmp(s, &one) > 0 && wcn3990_u256_cmp(s, &wcn3990_p256_n) < 0;
}

static inline void
wcn3990_sae_reduce_scalar(struct wcn3990_u256 *s, const uint8_t raw[32])
{
	static const struct wcn3990_u256 two = { { 2u, 0, 0, 0, 0, 0, 0, 0 } };
	wcn3990_u256_from_be(s, raw);
	if (wcn3990_u256_cmp(s, &wcn3990_p256_n) >= 0) {
		wcn3990_u256_sub_raw(s, s, &wcn3990_p256_n);
	}
	if (!wcn3990_sae_scalar_valid(s)) {
		wcn3990_mod_add(s, s, &two, &wcn3990_p256_n);
	}
}

static inline bool
wcn3990_sae_derive_pwe(const uint8_t addr1[6], const uint8_t addr2[6],
    const uint8_t *pass, unsigned pass_len, struct wcn3990_p256_point *pwe)
{
	static const char label[] = "SAE Hunting and Pecking";
	uint8_t base[12], p_be[32];
	bool a1_ge = memcmp(addr1, addr2, 6) >= 0;
	memcpy(base, a1_ge ? addr1 : addr2, 6);
	memcpy(base + 6, a1_ge ? addr2 : addr1, 6);
	wcn3990_u256_to_be(&wcn3990_p256_p, p_be);

	bool found = false;
	struct wcn3990_p256_point res;
	memset(&res, 0, sizeof(res));
	res.inf = true;

	for (unsigned counter = 1; counter <= 255u; counter++) {
		uint8_t c_byte = (uint8_t)counter;
		uint8_t pwd_seed[32], pwd_value[32];
		struct wcn3990_hmac_sha256_ctx hctx;
		wcn3990_hmac_sha256_init(&hctx, base, sizeof(base));
		wcn3990_hmac_sha256_update(&hctx, pass, pass_len);
		wcn3990_hmac_sha256_update(&hctx, &c_byte, 1);
		wcn3990_hmac_sha256_final(&hctx, pwd_seed);

		wcn3990_kdf_sha256(pwd_seed, sizeof(pwd_seed), (const uint8_t *)label, sizeof(label) - 1u,
		    p_be, sizeof(p_be), pwd_value, sizeof(pwd_value));

		struct wcn3990_u256 x, y2, y;
		wcn3990_u256_from_be(&x, pwd_value);
		if (wcn3990_u256_cmp(&x, &wcn3990_p256_p) < 0) {
			wcn3990_p256_rhs(&y2, &x);
			if (!wcn3990_u256_is_zero(&y2) && wcn3990_fp_sqrt(&y, &y2)) {
				if ((y.w[0] & 1u) != (pwd_seed[31] & 1u)) {
					wcn3990_fp_neg(&y, &y);
				}
				if (!found) {
					res.x = x;
					res.y = y;
					res.inf = false;
					found = true;
				}
			}
		}
		memset(pwd_seed, 0, sizeof(pwd_seed));
		memset(pwd_value, 0, sizeof(pwd_value));
		if (found && counter >= 40u) {
			break;
		}
	}
	if (!found) {
		return false;
	}
	*pwe = res;
	return true;
}

struct wcn3990_sae_ctx {
	struct wcn3990_p256_point pwe;
	struct wcn3990_u256 rand;
	struct wcn3990_u256 mask;
	struct wcn3990_u256 scalar;
	uint8_t scalar_be[32];
	uint8_t elem_x[32];
	uint8_t elem_y[32];
	uint8_t peer_scalar_be[32];
	uint8_t peer_x[32];
	uint8_t peer_y[32];
	uint8_t kck[32];
	uint8_t pmk[32];
	uint8_t pmkid[16];
	uint16_t send_confirm;
};

static inline bool
wcn3990_sae_init_commit(struct wcn3990_sae_ctx *ctx, const uint8_t sta[6], const uint8_t ap[6],
    const uint8_t *pass, unsigned pass_len, const uint8_t rand_bytes[32], const uint8_t mask_bytes[32])
{
	memset(ctx, 0, sizeof(*ctx));
	if (!wcn3990_sae_derive_pwe(sta, ap, pass, pass_len, &ctx->pwe)) {
		return false;
	}
	wcn3990_sae_reduce_scalar(&ctx->rand, rand_bytes);
	wcn3990_sae_reduce_scalar(&ctx->mask, mask_bytes);
	wcn3990_mod_add(&ctx->scalar, &ctx->rand, &ctx->mask, &wcn3990_p256_n);
	if (!wcn3990_sae_scalar_valid(&ctx->scalar)) {
		static const struct wcn3990_u256 two = { { 2u, 0, 0, 0, 0, 0, 0, 0 } };
		wcn3990_mod_add(&ctx->rand, &ctx->rand, &two, &wcn3990_p256_n);
		wcn3990_mod_add(&ctx->scalar, &ctx->rand, &ctx->mask, &wcn3990_p256_n);
	}
	struct wcn3990_p256_point elem;
	wcn3990_p256_scalar_mul(&elem, &ctx->mask, &ctx->pwe);
	wcn3990_p256_point_neg(&elem, &elem);
	if (!wcn3990_p256_point_valid(&elem)) {
		return false;
	}
	wcn3990_u256_to_be(&ctx->scalar, ctx->scalar_be);
	wcn3990_u256_to_be(&elem.x, ctx->elem_x);
	wcn3990_u256_to_be(&elem.y, ctx->elem_y);
	return true;
}

static inline bool
wcn3990_sae_process_commit(struct wcn3990_sae_ctx *ctx, const uint8_t peer_scalar[32],
    const uint8_t peer_x[32], const uint8_t peer_y[32])
{
	struct wcn3990_u256 ps;
	struct wcn3990_p256_point pe;
	wcn3990_u256_from_be(&ps, peer_scalar);
	wcn3990_u256_from_be(&pe.x, peer_x);
	wcn3990_u256_from_be(&pe.y, peer_y);
	pe.inf = false;
	if (!wcn3990_sae_scalar_valid(&ps) || !wcn3990_p256_point_valid(&pe)) {
		return false;
	}
	struct wcn3990_p256_point t1, t2, ss;
	wcn3990_p256_scalar_mul(&t1, &ps, &ctx->pwe);
	wcn3990_p256_point_add(&t2, &t1, &pe);
	wcn3990_p256_scalar_mul(&ss, &ctx->rand, &t2);
	if (ss.inf) {
		return false;
	}
	memcpy(ctx->peer_scalar_be, peer_scalar, 32);
	memcpy(ctx->peer_x, peer_x, 32);
	memcpy(ctx->peer_y, peer_y, 32);

	uint8_t zero_salt[32], ss_x[32], keyseed[32], sum_be[32], kck_pmk[64];
	memset(zero_salt, 0, sizeof(zero_salt));
	wcn3990_u256_to_be(&ss.x, ss_x);
	wcn3990_hmac_sha256(zero_salt, sizeof(zero_salt), ss_x, sizeof(ss_x), keyseed);

	struct wcn3990_u256 sum;
	wcn3990_mod_add(&sum, &ctx->scalar, &ps, &wcn3990_p256_n);
	wcn3990_u256_to_be(&sum, sum_be);
	static const char label[] = "SAE KCK and PMK";
	wcn3990_kdf_sha256(keyseed, sizeof(keyseed), (const uint8_t *)label, sizeof(label) - 1u,
	    sum_be, sizeof(sum_be), kck_pmk, sizeof(kck_pmk));

	memcpy(ctx->kck, kck_pmk, 32);
	memcpy(ctx->pmk, kck_pmk + 32, 32);
	memcpy(ctx->pmkid, sum_be, 16);
	memset(ss_x, 0, sizeof(ss_x));
	memset(keyseed, 0, sizeof(keyseed));
	memset(kck_pmk, 0, sizeof(kck_pmk));
	return true;
}

static inline void
wcn3990_sae_confirm_hash(const uint8_t kck[32], uint16_t send_confirm,
    const uint8_t s1[32], const uint8_t x1[32], const uint8_t y1[32],
    const uint8_t s2[32], const uint8_t x2[32], const uint8_t y2[32], uint8_t out[32])
{
	uint8_t sc_le[2];
	wcn3990_sae_put_le16(sc_le, send_confirm);
	struct wcn3990_hmac_sha256_ctx hctx;
	wcn3990_hmac_sha256_init(&hctx, kck, 32);
	wcn3990_hmac_sha256_update(&hctx, sc_le, 2);
	wcn3990_hmac_sha256_update(&hctx, s1, 32);
	wcn3990_hmac_sha256_update(&hctx, x1, 32);
	wcn3990_hmac_sha256_update(&hctx, y1, 32);
	wcn3990_hmac_sha256_update(&hctx, s2, 32);
	wcn3990_hmac_sha256_update(&hctx, x2, 32);
	wcn3990_hmac_sha256_update(&hctx, y2, 32);
	wcn3990_hmac_sha256_final(&hctx, out);
}

static inline void
wcn3990_sae_compute_confirm(struct wcn3990_sae_ctx *ctx, uint16_t send_confirm, uint8_t out[32])
{
	ctx->send_confirm = send_confirm;
	wcn3990_sae_confirm_hash(ctx->kck, send_confirm,
	    ctx->scalar_be, ctx->elem_x, ctx->elem_y,
	    ctx->peer_scalar_be, ctx->peer_x, ctx->peer_y, out);
}

static inline bool
wcn3990_sae_verify_confirm(const struct wcn3990_sae_ctx *ctx, uint16_t peer_send_confirm,
    const uint8_t peer_confirm[32])
{
	uint8_t expected[32];
	wcn3990_sae_confirm_hash(ctx->kck, peer_send_confirm,
	    ctx->peer_scalar_be, ctx->peer_x, ctx->peer_y,
	    ctx->scalar_be, ctx->elem_x, ctx->elem_y, expected);
	bool ok = wcn3990_sae_ct_equal(expected, peer_confirm, 32);
	memset(expected, 0, sizeof(expected));
	return ok;
}

/* ---- SAE 802.11 Authentication frame builders and parsers ---- */

static inline unsigned
wcn3990_sae_build_commit(uint8_t out[WCN3990_SAE_COMMIT_MAX], const uint8_t station[6], const uint8_t bssid[6],
    uint16_t sequence, const uint8_t *token, unsigned token_len,
    const uint8_t scalar[32], const uint8_t elem_x[32], const uint8_t elem_y[32])
{
	if (sequence > 4095u || token_len > WCN3990_SAE_TOKEN_MAX || (token_len != 0 && token == NULL)) {
		return 0;
	}
	memset(out, 0, 32);
	out[0] = 0xb0u;
	memcpy(out + 4, bssid, 6);
	memcpy(out + 10, station, 6);
	memcpy(out + 16, bssid, 6);
	wcn3990_sae_put_le16(out + 22, (uint16_t)(sequence << 4));
	wcn3990_sae_put_le16(out + 24, WCN3990_AUTH_ALG_SAE);
	wcn3990_sae_put_le16(out + 26, WCN3990_SAE_SEQ_COMMIT);
	wcn3990_sae_put_le16(out + 28, 0u);
	wcn3990_sae_put_le16(out + 30, WCN3990_SAE_GROUP_P256);
	uint8_t *p = out + 32;
	if (token_len != 0) {
		memcpy(p, token, token_len);
		p += token_len;
	}
	memcpy(p, scalar, 32);
	memcpy(p + 32, elem_x, 32);
	memcpy(p + 64, elem_y, 32);
	return WCN3990_SAE_COMMIT_MIN + token_len;
}

static inline unsigned
wcn3990_sae_build_confirm(uint8_t out[WCN3990_SAE_CONFIRM_LENGTH], const uint8_t station[6], const uint8_t bssid[6],
    uint16_t sequence, uint16_t send_confirm, const uint8_t confirm[32])
{
	if (sequence > 4095u) {
		return 0;
	}
	memset(out, 0, 32);
	out[0] = 0xb0u;
	memcpy(out + 4, bssid, 6);
	memcpy(out + 10, station, 6);
	memcpy(out + 16, bssid, 6);
	wcn3990_sae_put_le16(out + 22, (uint16_t)(sequence << 4));
	wcn3990_sae_put_le16(out + 24, WCN3990_AUTH_ALG_SAE);
	wcn3990_sae_put_le16(out + 26, WCN3990_SAE_SEQ_CONFIRM);
	wcn3990_sae_put_le16(out + 28, 0u);
	wcn3990_sae_put_le16(out + 30, send_confirm);
	memcpy(out + 32, confirm, 32);
	return WCN3990_SAE_CONFIRM_LENGTH;
}

static inline enum wcn3990_sae_rx_status
wcn3990_sae_parse_commit(const uint8_t *frame, unsigned len, const uint8_t station[6], const uint8_t bssid[6],
    uint8_t peer_scalar[32], uint8_t peer_x[32], uint8_t peer_y[32],
    uint8_t token_out[WCN3990_SAE_TOKEN_MAX], unsigned *token_len_out, uint16_t *status_out)
{
	if (len < 30u || (frame[0] & 0xfcu) != 0xb0u ||
	    memcmp(frame + 4, station, 6) != 0 || memcmp(frame + 10, bssid, 6) != 0 ||
	    memcmp(frame + 16, bssid, 6) != 0) {
		return WCN3990_SAE_RX_IGNORE;
	}
	uint16_t alg = wcn3990_sae_le16(frame + 24);
	uint16_t seq = wcn3990_sae_le16(frame + 26);
	uint16_t status = wcn3990_sae_le16(frame + 28);
	if (alg != WCN3990_AUTH_ALG_SAE || seq != WCN3990_SAE_SEQ_COMMIT) {
		return WCN3990_SAE_RX_IGNORE;
	}
	if (status_out != NULL) {
		*status_out = status;
	}
	if (status == WCN3990_STATUS_ANTI_CLOGGING_TOKEN_REQ) {
		if (len <= 32u || wcn3990_sae_le16(frame + 30) != WCN3990_SAE_GROUP_P256) {
			return WCN3990_SAE_RX_REJECT;
		}
		unsigned tlen = len - 32u;
		if (tlen > WCN3990_SAE_TOKEN_MAX) {
			return WCN3990_SAE_RX_REJECT;
		}
		if (token_out != NULL && token_len_out != NULL) {
			memcpy(token_out, frame + 32, tlen);
			*token_len_out = tlen;
		}
		return WCN3990_SAE_RX_TOKEN_REQ;
	}
	if (status != 0u) {
		return WCN3990_SAE_RX_REJECT;
	}
	if (len < WCN3990_SAE_COMMIT_MIN || wcn3990_sae_le16(frame + 30) != WCN3990_SAE_GROUP_P256) {
		return WCN3990_SAE_RX_REJECT;
	}
	memcpy(peer_scalar, frame + 32, 32);
	memcpy(peer_x, frame + 64, 32);
	memcpy(peer_y, frame + 96, 32);
	return WCN3990_SAE_RX_OK;
}

static inline enum wcn3990_sae_rx_status
wcn3990_sae_parse_confirm(const uint8_t *frame, unsigned len, const uint8_t station[6], const uint8_t bssid[6],
    uint16_t *send_confirm_out, uint8_t confirm_out[32], uint16_t *status_out)
{
	if (len < 30u || (frame[0] & 0xfcu) != 0xb0u ||
	    memcmp(frame + 4, station, 6) != 0 || memcmp(frame + 10, bssid, 6) != 0 ||
	    memcmp(frame + 16, bssid, 6) != 0) {
		return WCN3990_SAE_RX_IGNORE;
	}
	uint16_t alg = wcn3990_sae_le16(frame + 24);
	uint16_t seq = wcn3990_sae_le16(frame + 26);
	uint16_t status = wcn3990_sae_le16(frame + 28);
	if (alg != WCN3990_AUTH_ALG_SAE || seq != WCN3990_SAE_SEQ_CONFIRM) {
		return WCN3990_SAE_RX_IGNORE;
	}
	if (status_out != NULL) {
		*status_out = status;
	}
	if (status != 0u) {
		return WCN3990_SAE_RX_REJECT;
	}
	if (len < WCN3990_SAE_CONFIRM_LENGTH) {
		return WCN3990_SAE_RX_REJECT;
	}
	*send_confirm_out = wcn3990_sae_le16(frame + 30);
	memcpy(confirm_out, frame + 32, 32);
	return WCN3990_SAE_RX_OK;
}

#endif
