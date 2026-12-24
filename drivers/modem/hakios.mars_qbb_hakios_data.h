/*
 * Optional kernel glue: mars' existing IPA driver already carries raw IP in
 * QMAPv4 on one-based mux ids.  These wrappers match the two board functions
 * used by the QcomBaseband packet path without including Coachz IPA or DMA.
 *
 * Installing this glue alone is not an ownership handoff.  While it is active,
 * only one thread may drain hakios_ipa_poll, and the legacy HakiOS cell
 * interface must not also consume that same stream.  This module does not
 * stop en1, WDS or hakios.mpss, and does not publish pdp_ip interfaces.
 */
#ifndef MARS_QBB_HAKIOS_DATA_H
#define MARS_QBB_HAKIOS_DATA_H

#include "hakios.mars_qbb_data.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Initialise with the already programmed, ready mars IPA transmit/poll path. */
int mars_qbb_hakios_data_init(struct mars_qbb_data *data);
void mars_qbb_hakios_data_shutdown(struct mars_qbb_data *data);

/*
 * Coachz board-call equivalents, with the instance supplied explicitly.
 * Receiver registration follows mars_qbb_data_set_receiver semantics.
 */
int mars_qbb_hakios_data_set_receiver(struct mars_qbb_data *data,
    void (*receiver)(uint32_t mux, const uint8_t *ip, uint32_t length,
    uint32_t ip_version));
int mars_qbb_hakios_data_send(struct mars_qbb_data *data, uint32_t mux,
    const uint8_t *ip, uint32_t length);
unsigned mars_qbb_hakios_data_poll(struct mars_qbb_data *data);

#ifdef __cplusplus
}
#endif

#endif
