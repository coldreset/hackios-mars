/*
 * WPA3-Personal SAE (IEEE 802.11-2020, 12.4, ECC Group 19 / NIST P-256) and SHA-256/KDF-SHA256.
 * Freestanding pure C: no kernel headers, no floating-point, no heap allocations.
 */
#ifdef _KERNEL
#include <sys/param.h>
#include <sys/systm.h>
#else
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#endif

#include "lx_sae.h"

/* --- SHA-256 (FIPS 180-4) -------------------------------------------------------------------- */

struct sha256 {
	uint32_t h[8];
	uint64_t bytes;
	uint8_t block[64];
	unsigned have;
};

static const uint32_t sha256_k[64] = {
	0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
	0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
	0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
	0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
	0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
	0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
	0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
	0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

static uint32_t
rotr32(uint32_t x, unsigned n)
{
	return (x >> n) | (x << (32 - n));
}

static void
sha256_block(uint32_t h[8], const uint8_t *p)
{
	uint32_t w[64], a, b, c, d, e, f, g, hh;

	for (unsigned i = 0; i < 16; i++, p += 4) {
		w[i] = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
	}
	for (unsigned i = 16; i < 64; i++) {
		uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
		uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
		w[i] = w[i - 16] + s0 + w[i - 7] + s1;
	}
	a = h[0]; b = h[1]; c = h[2]; d = h[3];
	e = h[4]; f = h[5]; g = h[6]; hh = h[7];
	for (unsigned i = 0; i < 64; i++) {
		uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
		uint32_t ch = (e & f) ^ (~e & g);
		uint32_t t1 = hh + S1 + ch + sha256_k[i] + w[i];
		uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
		uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
		uint32_t t2 = S0 + maj;

		hh = g; g = f; f = e; e = d + t1;
		d = c; c = b; b = a; a = t1 + t2;
	}
	h[0] += a; h[1] += b; h[2] += c; h[3] += d;
	h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

static void
sha256_begin(struct sha256 *s)
{
	s->h[0] = 0x6a09e667u; s->h[1] = 0xbb67ae85u; s->h[2] = 0x3c6ef372u; s->h[3] = 0xa54ff53au;
	s->h[4] = 0x510e527fu; s->h[5] = 0x9b05688cu; s->h[6] = 0x1f83d9abu; s->h[7] = 0x5be0cd19u;
	s->bytes = 0;
	s->have = 0;
}

static void
sha256_more(struct sha256 *s, const uint8_t *data, unsigned length)
{
	s->bytes += length;
	while (length > 0) {
		unsigned take = 64 - s->have < length ? 64 - s->have : length;

		memcpy(s->block + s->have, data, take);
		s->have += take;
		data += take;
		length -= take;
		if (s->have == 64) {
			sha256_block(s->h, s->block);
			s->have = 0;
		}
	}
}

static void
sha256_end(struct sha256 *s, uint8_t digest[32])
{
	uint64_t bits = s->bytes * 8;
	uint8_t pad = 0x80, zero = 0, tail[8];

	sha256_more(s, &pad, 1);
	while (s->have != 56) {
		sha256_more(s, &zero, 1);
	}
	for (unsigned i = 0; i < 8; i++) {
		tail[i] = (uint8_t)(bits >> (56 - i * 8));
	}
	sha256_more(s, tail, 8);
	for (unsigned i = 0; i < 8; i++) {
		digest[i * 4] = (uint8_t)(s->h[i] >> 24);
		digest[i * 4 + 1] = (uint8_t)(s->h[i] >> 16);
		digest[i * 4 + 2] = (uint8_t)(s->h[i] >> 8);
		digest[i * 4 + 3] = (uint8_t)s->h[i];
	}
}

void
lx_sha256(const uint8_t *data, unsigned length, uint8_t digest[32])
{
	struct sha256 s;

	sha256_begin(&s);
	sha256_more(&s, data, length);
	sha256_end(&s, digest);
}

void
lx_hmac_sha256(const uint8_t *key, unsigned key_length,
    const uint8_t *const pieces[], const unsigned lengths[], unsigned count,
    uint8_t digest[32])
{
	uint8_t block[64], inner[32];
	struct sha256 s;

	memset(block, 0, sizeof(block));
	if (key_length > 64) {
		lx_sha256(key, key_length, block);
	} else {
		memcpy(block, key, key_length);
	}
	for (unsigned i = 0; i < 64; i++) {
		block[i] ^= 0x36;
	}
	sha256_begin(&s);
	sha256_more(&s, block, 64);
	for (unsigned i = 0; i < count; i++) {
		if (lengths[i] != 0) {
			sha256_more(&s, pieces[i], lengths[i]);
		}
	}
	sha256_end(&s, inner);
	for (unsigned i = 0; i < 64; i++) {
		block[i] ^= 0x36 ^ 0x5c;
	}
	sha256_begin(&s);
	sha256_more(&s, block, 64);
	sha256_more(&s, inner, 32);
	sha256_end(&s, digest);
	memset(block, 0, sizeof(block));
	memset(inner, 0, sizeof(inner));
}

/* IEEE 802.11-2020, 12.7.1.7.2: KDF-SHA256-Length (LE16 counter, label without NUL, context, LE16 bits). */
void
lx_kdf_sha256(const uint8_t *key, unsigned key_length,
    const char *label, const uint8_t *context, unsigned context_length,
    uint8_t *out, unsigned bits)
{
	unsigned label_len = (unsigned)strlen(label);
	unsigned total_bytes = (bits + 7) / 8;
	uint8_t len_le[2] = { (uint8_t)(bits & 0xffu), (uint8_t)((bits >> 8) & 0xffu) };
	unsigned produced = 0;

	for (unsigned iter = 1; produced < total_bytes; iter++) {
		uint8_t iter_le[2] = { (uint8_t)(iter & 0xffu), (uint8_t)((iter >> 8) & 0xffu) };
		const uint8_t *pieces[4] = { iter_le, (const uint8_t *)label, context, len_le };
		const unsigned lengths[4] = { 2, label_len, context_length, 2 };
		uint8_t digest[32];
		unsigned take = total_bytes - produced < 32 ? total_bytes - produced : 32;

		lx_hmac_sha256(key, key_length, pieces, lengths, 4, digest);
		memcpy(out + produced, digest, take);
		produced += take;
	}
	if ((bits & 7) != 0) {
		out[total_bytes - 1] &= (uint8_t)(0xffu << (8 - (bits & 7)));
	}
}

/* --- 256-bit arithmetic & NIST P-256 (Group 19) --------------------------------------------- */

typedef struct {
	uint64_t w[4];		/* little-endian 64-bit limbs */
} u256;

static const u256 P256_P = {{
	0xffffffffffffffffull, 0x00000000ffffffffull, 0x0000000000000000ull, 0xffffffff00000001ull
}};
static const u256 P256_Q = {{
	0xf3b9cac2fc632551ull, 0xbce6faada7179e84ull, 0xffffffffffffffffull, 0xffffffff00000000ull
}};
static const u256 P256_B = {{
	0x3bce3c3e27d2604bull, 0x651d06b0cc53b0f6ull, 0xb3ebbd55769886bcull, 0x5ac635d8aa3a93e7ull
}};
/* (p + 1) / 4 for square root mod p (since p == 3 mod 4) */
static const u256 P256_SQRT_EXP = {{
	0x0000000000000000ull, 0x0000000040000000ull, 0x4000000000000000ull, 0x3fffffffc0000000ull
}};
/* p - 2 for modular inverse */
static const u256 P256_INV_EXP = {{
	0xfffffffffffffffdull, 0x00000000ffffffffull, 0x0000000000000000ull, 0xffffffff00000001ull
}};
static const uint8_t P256_P_BE[32] = {
	0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff
};

static void
u256_from_be(u256 *r, const uint8_t be[32])
{
	for (unsigned i = 0; i < 4; i++) {
		const uint8_t *p = be + (3 - i) * 8;
		r->w[i] = (uint64_t)p[0] << 56 | (uint64_t)p[1] << 48 | (uint64_t)p[2] << 40 | (uint64_t)p[3] << 32 |
		    (uint64_t)p[4] << 24 | (uint64_t)p[5] << 16 | (uint64_t)p[6] << 8 | p[7];
	}
}

static void
u256_to_be(const u256 *a, uint8_t be[32])
{
	for (unsigned i = 0; i < 4; i++) {
		uint64_t v = a->w[3 - i];
		uint8_t *p = be + i * 8;
		p[0] = (uint8_t)(v >> 56); p[1] = (uint8_t)(v >> 48); p[2] = (uint8_t)(v >> 40); p[3] = (uint8_t)(v >> 32);
		p[4] = (uint8_t)(v >> 24); p[5] = (uint8_t)(v >> 16); p[6] = (uint8_t)(v >> 8);  p[7] = (uint8_t)v;
	}
}

static int
u256_is_zero(const u256 *a)
{
	return (a->w[0] | a->w[1] | a->w[2] | a->w[3]) == 0;
}

static int
u256_is_one(const u256 *a)
{
	return a->w[0] == 1 && (a->w[1] | a->w[2] | a->w[3]) == 0;
}

static int
u256_cmp(const u256 *a, const u256 *b)
{
	for (int i = 3; i >= 0; i--) {
		if (a->w[i] < b->w[i]) return -1;
		if (a->w[i] > b->w[i]) return 1;
	}
	return 0;
}

static uint64_t
u256_add(u256 *r, const u256 *a, const u256 *b)
{
	uint64_t c = 0;
	for (unsigned i = 0; i < 4; i++) {
		unsigned __int128 s = (unsigned __int128)a->w[i] + b->w[i] + c;
		r->w[i] = (uint64_t)s;
		c = (uint64_t)(s >> 64);
	}
	return c;
}

static uint64_t
u256_sub(u256 *r, const u256 *a, const u256 *b)
{
	uint64_t bw = 0;
	for (unsigned i = 0; i < 4; i++) {
		unsigned __int128 av = a->w[i], bv = (unsigned __int128)b->w[i] + bw;
		r->w[i] = (uint64_t)(av - bv);
		bw = av < bv ? 1 : 0;
	}
	return bw;
}

static void
mod_add(u256 *r, const u256 *a, const u256 *b, const u256 *m)
{
	uint64_t c = u256_add(r, a, b);
	if (c || u256_cmp(r, m) >= 0) {
		u256_sub(r, r, m);
	}
}

static void
mod_sub(u256 *r, const u256 *a, const u256 *b, const u256 *m)
{
	if (u256_sub(r, a, b)) {
		u256_add(r, r, m);
	}
}

static void
mod_mul(u256 *r, const u256 *a, const u256 *b, const u256 *m)
{
	u256 acc = {{ 0, 0, 0, 0 }}, aa = *a;

	while (u256_cmp(&aa, m) >= 0) {
		u256_sub(&aa, &aa, m);
	}
	for (int i = 255; i >= 0; i--) {
		mod_add(&acc, &acc, &acc, m);
		if ((b->w[i >> 6] >> (i & 63)) & 1ull) {
			mod_add(&acc, &acc, &aa, m);
		}
	}
	*r = acc;
}

static void
mod_pow(u256 *r, const u256 *base, const u256 *exp, const u256 *m)
{
	u256 res = {{ 1, 0, 0, 0 }}, b = *base;

	for (unsigned i = 0; i < 256; i++) {
		if ((exp->w[i >> 6] >> (i & 63)) & 1ull) {
			mod_mul(&res, &res, &b, m);
		}
		mod_mul(&b, &b, &b, m);
	}
	*r = res;
}

static void fp_add(u256 *r, const u256 *a, const u256 *b) { mod_add(r, a, b, &P256_P); }
static void fp_sub(u256 *r, const u256 *a, const u256 *b) { mod_sub(r, a, b, &P256_P); }
static void fp_mul(u256 *r, const u256 *a, const u256 *b) { mod_mul(r, a, b, &P256_P); }
static void fp_sqr(u256 *r, const u256 *a) { mod_mul(r, a, a, &P256_P); }
static void fp_neg(u256 *r, const u256 *a) { u256 z = {{0,0,0,0}}; fp_sub(r, &z, a); }
static void fp_inv(u256 *r, const u256 *a) { mod_pow(r, a, &P256_INV_EXP, &P256_P); }
static void fp_sqrt(u256 *r, const u256 *a) { mod_pow(r, a, &P256_SQRT_EXP, &P256_P); }

/* Jacobian coordinates (X, Y, Z); infinity is Z == 0. */
typedef struct {
	u256 x, y, z;
} ec_pt;

static int
ec_on_curve(const u256 *x, const u256 *y)
{
	u256 lhs, rhs, x2, x3, three_x;

	if (u256_cmp(x, &P256_P) >= 0 || u256_cmp(y, &P256_P) >= 0) {
		return 0;
	}
	fp_sqr(&lhs, y);
	fp_sqr(&x2, x);
	fp_mul(&x3, &x2, x);
	fp_add(&three_x, x, x);
	fp_add(&three_x, &three_x, x);
	fp_sub(&rhs, &x3, &three_x);
	fp_add(&rhs, &rhs, &P256_B);
	return u256_cmp(&lhs, &rhs) == 0;
}

static void
ec_double(ec_pt *r, const ec_pt *p)
{
	u256 delta, gamma, beta, alpha, t1, t2, x3, y3, z3;

	if (u256_is_zero(&p->z) || u256_is_zero(&p->y)) {
		memset(r, 0, sizeof(*r));
		return;
	}
	/* a = -3 Jacobian doubling (dbl-2001-b) */
	fp_sqr(&delta, &p->z);
	fp_sqr(&gamma, &p->y);
	fp_mul(&beta, &p->x, &gamma);
	fp_sub(&t1, &p->x, &delta);
	fp_add(&t2, &p->x, &delta);
	fp_mul(&alpha, &t1, &t2);
	fp_add(&t1, &alpha, &alpha);
	fp_add(&alpha, &t1, &alpha);		/* alpha = 3*(X - Z^2)*(X + Z^2) */

	fp_sqr(&x3, &alpha);
	fp_add(&t1, &beta, &beta);
	fp_add(&t1, &t1, &t1);
	fp_add(&t2, &t1, &t1);			/* 8*beta */
	fp_sub(&x3, &x3, &t2);

	fp_add(&z3, &p->y, &p->z);
	fp_sqr(&z3, &z3);
	fp_sub(&z3, &z3, &gamma);
	fp_sub(&z3, &z3, &delta);

	fp_sub(&t2, &t1, &x3);			/* 4*beta - X3 */
	fp_mul(&y3, &alpha, &t2);
	fp_sqr(&t1, &gamma);
	fp_add(&t1, &t1, &t1);
	fp_add(&t1, &t1, &t1);
	fp_add(&t1, &t1, &t1);			/* 8*gamma^2 */
	fp_sub(&y3, &y3, &t1);

	r->x = x3; r->y = y3; r->z = z3;
}

static void
ec_add(ec_pt *r, const ec_pt *p, const ec_pt *q)
{
	u256 z1z1, z2z2, u1, u2, s1, s2, h, hh, hhh, r_val, v, x3, y3, z3, t1, t2;

	if (u256_is_zero(&p->z)) { *r = *q; return; }
	if (u256_is_zero(&q->z)) { *r = *p; return; }

	fp_sqr(&z1z1, &p->z);
	fp_sqr(&z2z2, &q->z);
	fp_mul(&u1, &p->x, &z2z2);
	fp_mul(&u2, &q->x, &z1z1);
	fp_mul(&t1, &q->z, &z2z2);
	fp_mul(&s1, &p->y, &t1);
	fp_mul(&t2, &p->z, &z1z1);
	fp_mul(&s2, &q->y, &t2);

	if (u256_cmp(&u1, &u2) == 0) {
		if (u256_cmp(&s1, &s2) == 0) {
			ec_double(r, p);
		} else {
			memset(r, 0, sizeof(*r));
		}
		return;
	}
	fp_sub(&h, &u2, &u1);
	fp_sub(&r_val, &s2, &s1);
	fp_sqr(&hh, &h);
	fp_mul(&hhh, &h, &hh);
	fp_mul(&v, &u1, &hh);

	fp_sqr(&x3, &r_val);
	fp_sub(&x3, &x3, &hhh);
	fp_add(&t1, &v, &v);
	fp_sub(&x3, &x3, &t1);

	fp_sub(&t1, &v, &x3);
	fp_mul(&y3, &r_val, &t1);
	fp_mul(&t2, &s1, &hhh);
	fp_sub(&y3, &y3, &t2);

	fp_mul(&z3, &p->z, &q->z);
	fp_mul(&z3, &z3, &h);

	r->x = x3; r->y = y3; r->z = z3;
}

static void
ec_mul(ec_pt *r, const u256 *k, const ec_pt *p)
{
	ec_pt acc;

	memset(&acc, 0, sizeof(acc));
	for (int i = 255; i >= 0; i--) {
		ec_double(&acc, &acc);
		if ((k->w[i >> 6] >> (i & 63)) & 1ull) {
			ec_add(&acc, &acc, p);
		}
	}
	*r = acc;
}

static int
ec_to_affine(u256 *ax, u256 *ay, const ec_pt *p)
{
	u256 zi, zi2, zi3;

	if (u256_is_zero(&p->z)) {
		return -1;
	}
	fp_inv(&zi, &p->z);
	fp_sqr(&zi2, &zi);
	fp_mul(&zi3, &zi2, &zi);
	fp_mul(ax, &p->x, &zi2);
	fp_mul(ay, &p->y, &zi3);
	return 0;
}

/* Reduce a 32-byte random value into (1 < out < q). */
static void
scalar_from_seed(u256 *out, const uint8_t seed[32])
{
	u256 two = {{ 2, 0, 0, 0 }};

	u256_from_be(out, seed);
	while (u256_cmp(out, &P256_Q) >= 0) {
		u256_sub(out, out, &P256_Q);
	}
	if (u256_is_zero(out) || u256_is_one(out)) {
		*out = two;
	}
}

/* --- SAE Dragonfly (Group 19, Hunting-and-Pecking) ------------------------------------------ */

static int
sae_derive_pwe(const uint8_t own[6], const uint8_t peer[6],
    const uint8_t *passphrase, unsigned passphrase_length,
    u256 *pwe_x, u256 *pwe_y)
{
	uint8_t addrs[12];
	int own_gt = memcmp(own, peer, 6) > 0;

	memcpy(addrs, own_gt ? own : peer, 6);
	memcpy(addrs + 6, own_gt ? peer : own, 6);

	for (unsigned counter = 1; counter <= 40; counter++) {
		uint8_t c = (uint8_t)counter;
		const uint8_t *pieces[2] = { passphrase, &c };
		const unsigned lengths[2] = { passphrase_length, 1 };
		uint8_t pwd_seed[32], pwd_val[32];
		u256 x, x2, x3, three_x, rhs, y, y2;

		lx_hmac_sha256(addrs, 12, pieces, lengths, 2, pwd_seed);
		lx_kdf_sha256(pwd_seed, 32, "SAE Hunting and Pecking", P256_P_BE, 32, pwd_val, 256);
		u256_from_be(&x, pwd_val);
		if (u256_cmp(&x, &P256_P) >= 0) {
			continue;
		}
		fp_sqr(&x2, &x);
		fp_mul(&x3, &x2, &x);
		fp_add(&three_x, &x, &x);
		fp_add(&three_x, &three_x, &x);
		fp_sub(&rhs, &x3, &three_x);
		fp_add(&rhs, &rhs, &P256_B);

		fp_sqrt(&y, &rhs);
		fp_sqr(&y2, &y);
		if (u256_cmp(&y2, &rhs) != 0) {
			continue;
		}
		if ((y.w[0] & 1ull) != (uint64_t)(pwd_seed[31] & 1u)) {
			fp_neg(&y, &y);
		}
		*pwe_x = x;
		*pwe_y = y;
		return 0;
	}
	return -1;
}

int
lx_sae_commit(struct lx_sae *sae, const uint8_t own[6], const uint8_t peer[6],
    const uint8_t *passphrase, unsigned passphrase_length,
    const uint8_t seed[64], uint8_t out_commit[LX_SAE_COMMIT_LEN])
{
	u256 pwe_x, pwe_y, rand_v, mask_v, scalar, ex, ey;
	ec_pt pwe, m_pwe;

	memset(sae, 0, sizeof(*sae));
	memcpy(sae->own, own, 6);
	memcpy(sae->peer, peer, 6);

	if (sae_derive_pwe(own, peer, passphrase, passphrase_length, &pwe_x, &pwe_y) != 0) {
		return -1;
	}
	u256_to_be(&pwe_x, sae->pwe_x);
	u256_to_be(&pwe_y, sae->pwe_y);

	scalar_from_seed(&rand_v, seed);
	scalar_from_seed(&mask_v, seed + 32);
	mod_add(&scalar, &rand_v, &mask_v, &P256_Q);
	if (u256_is_zero(&scalar) || u256_is_one(&scalar)) {
		u256 two = {{ 2, 0, 0, 0 }};
		mod_add(&mask_v, &mask_v, &two, &P256_Q);
		mod_add(&scalar, &rand_v, &mask_v, &P256_Q);
	}

	pwe.x = pwe_x;
	pwe.y = pwe_y;
	pwe.z = (u256){{ 1, 0, 0, 0 }};
	ec_mul(&m_pwe, &mask_v, &pwe);
	if (ec_to_affine(&ex, &ey, &m_pwe) != 0) {
		return -1;
	}
	/* element = -(mask * PWE) = (ex, p - ey) */
	fp_neg(&ey, &ey);

	u256_to_be(&rand_v, sae->rand_val);
	u256_to_be(&scalar, sae->own_scalar);
	u256_to_be(&ex, sae->own_elem_x);
	u256_to_be(&ey, sae->own_elem_y);
	sae->have_commit = 1;

	out_commit[0] = (uint8_t)(LX_SAE_GROUP_P256 & 0xffu);
	out_commit[1] = (uint8_t)(LX_SAE_GROUP_P256 >> 8);
	memcpy(out_commit + 2, sae->own_scalar, 32);
	memcpy(out_commit + 34, sae->own_elem_x, 32);
	memcpy(out_commit + 66, sae->own_elem_y, 32);
	return 0;
}

int
lx_sae_process_commit(struct lx_sae *sae, const uint8_t *peer_commit, unsigned length,
    uint8_t out_confirm[LX_SAE_CONFIRM_LEN], const char **why)
{
	const char *nothing;
	uint16_t group;
	u256 p_sc, p_ex, p_ey, pwe_x, pwe_y, rand_v, own_sc, sum_sc, kx, ky;
	ec_pt pwe, peer_pt, tmp, sum_pt, shared_pt;
	uint8_t zeros[32] = { 0 }, k_be[32], keyseed[32], ctx[32], kck_pmk[64], sc_le[2];

	why = why != NULL ? why : &nothing;
	*why = "";
	if (!sae->have_commit) {
		*why = "no local SAE commit";
		return -1;
	}
	if (length < LX_SAE_COMMIT_LEN) {
		*why = "peer SAE commit too short";
		return -1;
	}
	group = (uint16_t)(peer_commit[0] | ((uint16_t)peer_commit[1] << 8));
	if (group != LX_SAE_GROUP_P256) {
		*why = "peer SAE group is not 19 (NIST P-256)";
		return -1;
	}
	memcpy(sae->peer_scalar, peer_commit + 2, 32);
	memcpy(sae->peer_elem_x, peer_commit + 34, 32);
	memcpy(sae->peer_elem_y, peer_commit + 66, 32);

	u256_from_be(&p_sc, sae->peer_scalar);
	u256_from_be(&p_ex, sae->peer_elem_x);
	u256_from_be(&p_ey, sae->peer_elem_y);
	if (u256_is_zero(&p_sc) || u256_is_one(&p_sc) || u256_cmp(&p_sc, &P256_Q) >= 0) {
		*why = "peer SAE scalar out of range";
		return -1;
	}
	if (!ec_on_curve(&p_ex, &p_ey)) {
		*why = "peer SAE element not on P-256";
		return -1;
	}
	if (memcmp(sae->peer_scalar, sae->own_scalar, 32) == 0 &&
	    memcmp(sae->peer_elem_x, sae->own_elem_x, 32) == 0 &&
	    memcmp(sae->peer_elem_y, sae->own_elem_y, 32) == 0) {
		*why = "peer SAE commit reflected our own";
		return -1;
	}

	u256_from_be(&pwe_x, sae->pwe_x);
	u256_from_be(&pwe_y, sae->pwe_y);
	u256_from_be(&rand_v, sae->rand_val);
	u256_from_be(&own_sc, sae->own_scalar);

	/* K = rand * (peer_scalar * PWE + peer_element) */
	pwe.x = pwe_x; pwe.y = pwe_y; pwe.z = (u256){{ 1, 0, 0, 0 }};
	peer_pt.x = p_ex; peer_pt.y = p_ey; peer_pt.z = (u256){{ 1, 0, 0, 0 }};
	ec_mul(&tmp, &p_sc, &pwe);
	ec_add(&sum_pt, &tmp, &peer_pt);
	ec_mul(&shared_pt, &rand_v, &sum_pt);
	if (ec_to_affine(&kx, &ky, &shared_pt) != 0) {
		*why = "SAE shared secret is point at infinity";
		return -1;
	}
	u256_to_be(&kx, k_be);

	/* keyseed = HMAC-SHA256(0^32, k) */
	const uint8_t *kp[1] = { k_be };
	const unsigned kl[1] = { 32 };
	lx_hmac_sha256(zeros, 32, kp, kl, 1, keyseed);

	/* ctx = (own_scalar + peer_scalar) mod q; PMKID = ctx[0..15] */
	mod_add(&sum_sc, &own_sc, &p_sc, &P256_Q);
	u256_to_be(&sum_sc, ctx);
	memcpy(sae->pmkid, ctx, 16);

	/* KCK || PMK = KDF-SHA256-512(keyseed, "SAE KCK and PMK", ctx) */
	lx_kdf_sha256(keyseed, 32, "SAE KCK and PMK", ctx, 32, kck_pmk, 512);
	memcpy(sae->kck, kck_pmk, 32);
	memcpy(sae->pmk, kck_pmk + 32, 32);
	sae->have_keys = 1;

	sae->send_confirm++;
	sc_le[0] = (uint8_t)(sae->send_confirm & 0xffu);
	sc_le[1] = (uint8_t)(sae->send_confirm >> 8);
	const uint8_t *cp[7] = {
		sc_le, sae->own_scalar, sae->own_elem_x, sae->own_elem_y,
		sae->peer_scalar, sae->peer_elem_x, sae->peer_elem_y
	};
	const unsigned cl[7] = { 2, 32, 32, 32, 32, 32, 32 };
	out_confirm[0] = sc_le[0];
	out_confirm[1] = sc_le[1];
	lx_hmac_sha256(sae->kck, 32, cp, cl, 7, out_confirm + 2);

	memset(k_be, 0, sizeof(k_be));
	memset(keyseed, 0, sizeof(keyseed));
	memset(kck_pmk, 0, sizeof(kck_pmk));
	return 0;
}

int
lx_sae_verify_confirm(const struct lx_sae *sae, const uint8_t *peer_confirm, unsigned length,
    const char **why)
{
	const char *nothing;
	uint8_t expected[32];
	unsigned diff = 0;

	why = why != NULL ? why : &nothing;
	*why = "";
	if (!sae->have_keys) {
		*why = "no SAE keys derived yet";
		return -1;
	}
	if (length < LX_SAE_CONFIRM_LEN) {
		*why = "peer SAE confirm too short";
		return -1;
	}
	const uint8_t *cp[7] = {
		peer_confirm, sae->peer_scalar, sae->peer_elem_x, sae->peer_elem_y,
		sae->own_scalar, sae->own_elem_x, sae->own_elem_y
	};
	const unsigned cl[7] = { 2, 32, 32, 32, 32, 32, 32 };
	lx_hmac_sha256(sae->kck, 32, cp, cl, 7, expected);
	for (unsigned i = 0; i < 32; i++) {
		diff |= expected[i] ^ peer_confirm[2 + i];
	}
	if (diff != 0) {
		*why = "peer SAE confirm tag mismatch (wrong passphrase?)";
		return -1;
	}
	return 0;
}
