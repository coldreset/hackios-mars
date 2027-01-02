/*
 * WPA3-Personal (IEEE 802.11-2020, 12.4: SAE / Dragonfly, ECC Group 19 / NIST P-256)
 * plus SHA-256, HMAC-SHA256, and IEEE 802.11 KDF-SHA256-Length.
 * Freestanding arithmetic only -- runs identically in tools/wpa-test and in XNU.
 */
#ifndef _LX_SAE_H_
#define _LX_SAE_H_

#include <stdint.h>

void lx_sha256(const uint8_t *data, unsigned length, uint8_t digest[32]);
void lx_hmac_sha256(const uint8_t *key, unsigned key_length,
    const uint8_t *const pieces[], const unsigned lengths[], unsigned count,
    uint8_t digest[32]);
void lx_kdf_sha256(const uint8_t *key, unsigned key_length,
    const char *label, const uint8_t *context, unsigned context_length,
    uint8_t *out, unsigned bits);

#define LX_SAE_GROUP_P256       19
#define LX_SAE_COMMIT_LEN       98      /* group(2) + scalar(32) + elem_x(32) + elem_y(32) */
#define LX_SAE_CONFIRM_LEN      34      /* send_confirm(2) + confirm(32) */

struct lx_sae {
	uint8_t own[6], peer[6];
	uint8_t pwe_x[32], pwe_y[32];
	uint8_t rand_val[32];
	uint8_t own_scalar[32], own_elem_x[32], own_elem_y[32];
	uint8_t peer_scalar[32], peer_elem_x[32], peer_elem_y[32];
	uint8_t kck[32];
	uint8_t pmk[32];
	uint8_t pmkid[16];
	uint16_t send_confirm;
	int have_commit;
	int have_keys;
};

/*
 * Derive PWE (Hunting-and-Pecking, Group 19) and build the 98-byte SAE Commit body
 * (starting at Finite Cyclic Group; caller prepends auth alg=3, seq=1, status=0).
 * `seed` must be 64 fresh unpredictable bytes. Returns 0 on success, -1 on failure.
 */
int lx_sae_commit(struct lx_sae *sae, const uint8_t own[6], const uint8_t peer[6],
    const uint8_t *passphrase, unsigned passphrase_length,
    const uint8_t seed[64], uint8_t out_commit[LX_SAE_COMMIT_LEN]);

/*
 * Process the peer's SAE Commit body (starting at Finite Cyclic Group, >= 98 bytes),
 * derive KCK, PMK, PMKID, and build the 34-byte SAE Confirm body
 * (starting at send-confirm; caller prepends auth alg=3, seq=2, status=0).
 * Returns 0 on success, -1 if peer Commit is invalid (sets *why).
 */
int lx_sae_process_commit(struct lx_sae *sae, const uint8_t *peer_commit, unsigned length,
    uint8_t out_confirm[LX_SAE_CONFIRM_LEN], const char **why);

/*
 * Verify the peer's SAE Confirm body (starting at send-confirm, >= 34 bytes).
 * Returns 0 on success, -1 if invalid (sets *why).
 */
int lx_sae_verify_confirm(const struct lx_sae *sae, const uint8_t *peer_confirm, unsigned length,
    const char **why);

#endif
