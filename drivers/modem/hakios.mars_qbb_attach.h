/*
 * mars-baseband: one-shot owner of the mars QRTR bridge wiring.
 *
 * This is the first callable assembly of the mars gate, reference bridge,
 * QRTR transport and IPA board adapter.  It does not boot a modem, quiesce
 * the legacy HakiOS consumers, create a thread, or expose a boot argument.
 * Its caller must provide an already-quiescent HakiOS QRTR transport and
 * ensure all calls, including callbacks, are serialized on one owner thread.
 *
 * The imported bridge has no teardown.  A failed attempt remains latched and
 * is not retried in the same kernel boot.
 */
#ifndef MARS_QBB_ATTACH_H
#define MARS_QBB_ATTACH_H

#include <sys/hakios.qrtr.h>

#ifdef __cplusplus
extern "C" {
#endif

enum mars_qbb_attach_status {
	MARS_QBB_ATTACH_OK = 0,
	MARS_QBB_ATTACH_ERR_ARGUMENT = -1,
	MARS_QBB_ATTACH_ERR_ALREADY = -2,
	MARS_QBB_ATTACH_ERR_GATE = -3,
	MARS_QBB_ATTACH_ERR_TRANSPORT = -4,
	MARS_QBB_ATTACH_ERR_BOARD = -5,
	MARS_QBB_ATTACH_ERR_NOT_ATTACHED = -6,
	MARS_QBB_ATTACH_ERR_POLL = -7,
	MARS_QBB_ATTACH_ERR_BUSY = -8,
	MARS_QBB_ATTACH_ERR_PUBLISH = -9
};

/*
 * Validate the four QRTR operations without side effects, latch the one mars
 * attempt, enable the explicit gate, subscribe the bridge's seven services,
 * claim the IPA board adapter and call the reference configure entry point.
 * Leaving the stream quiet until mars_qbb_attach_poll is called is required.
 *
 * Once configure is called there is no rollback of published IOKit objects.
 * A nonzero return means publication was not requested on this attempt,
 * except for ERR_PUBLISH where the bridge was latched after an incomplete
 * publication. In that case active is true and the owner may keep pumping so
 * its diagnostic counters can still identify which services exist.
 */
int mars_qbb_attach(const struct hakios_qrtr_ops *qrtr);

/*
 * One non-reentrant owner turn: drain outgoing QRTR and IP work through the
 * bridge, then drain incoming IPA packets into the registered bridge receiver.
 * Returns zero after both pumps ran, a mars_qbb_poll error, or a negative
 * mars_qbb_attach_status.  A failed bridge poll skips the IPA pump that turn.
 */
int mars_qbb_attach_poll(void);

/* Forward a diagnostic snapshot only after publication was requested. */
void mars_qbb_attach_report(unsigned second);

/* True after configure returned, including incomplete publication diagnostics. */
bool mars_qbb_attach_active(void);
int mars_qbb_attach_result(void);
uint64_t mars_qbb_attach_polls(void);
uint64_t mars_qbb_attach_reentrant_polls(void);
uint64_t mars_qbb_attach_board_polls(void);
uint64_t mars_qbb_attach_transport_errors(void);

#ifdef __cplusplus
}
#endif

#endif
