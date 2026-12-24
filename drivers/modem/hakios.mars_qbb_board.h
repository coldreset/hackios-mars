/*
 * mars-baseband board boundary for the reference AppleBaseband bridge.
 *
 * This replaces only the two Coachz data callbacks at link time.  It is not a
 * modem power manager, a QRTR router, or permission to run alongside the old
 * hakios.cell / hakios.mpss data owners.
 */
#ifndef MARS_QBB_BOARD_H
#define MARS_QBB_BOARD_H

#include "hakios.mars_qbb_data.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Claim the single mars QBB data owner.  Initialise this before invoking any
 * code that registers a receiver or transmits network packets.  The caller
 * must already have quiesced the old IPA consumer on this thread.
 */
int mars_qbb_board_init(void);

/* Detach the receiver and release the board-owned data state.  Idempotent. */
void mars_qbb_board_shutdown(void);

bool mars_qbb_board_active(void);

/* Read-only snapshot for diagnostics; NULL while inactive. */
const struct mars_qbb_data *mars_qbb_board_state(void);

/* Passive pump: deliver pending IPA packets while the owner permits polling. */
unsigned mars_qbb_board_poll(void);

/*
 * Compatibility names expected by the unmodified reference bridge object.
 * This object supplies their definitions in place of the Coachz board.  They
 * are C entry points, not a new public C++ API.
 *
 * send returns 0 on handoff, positive errno for the bridge to handle, including
 * EBUSY for its retry queue.  register is void in the upstream ABI; calls made
 * before init or after shutdown are counted in mars_qbb_board_rejected().
 */
int coachz_modem_data_send(uint32_t mux, const uint8_t *ip, uint32_t length);
void coachz_modem_data_receiver(void (*receiver)(uint32_t mux,
    const uint8_t *ip, uint32_t length, uint32_t ip_version));

/* Count of registration attempts discarded because this board was inactive. */
unsigned mars_qbb_board_rejected(void);

#ifdef __cplusplus
}
#endif

#endif
