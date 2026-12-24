/* SPDX-License-Identifier: BSD-2-Clause */
#include "hakios.mars_qbb_attach.h"
#include "hakios.mars_qbb_board.h"
#include "hakios.mars_qbb_gate.h"
#include "hakios.mars_qbb_reference_bridge.h"
#include "hakios.mars_qbb_transport.h"

/* The imported bridge's mars C++ entry points, without IOKit in this TU. */
/* mars variant: zero only when every expected Apple service was published. */
extern int coachz_baseband_configure(void (*send)(uint32_t local_port,
    uint32_t node, uint32_t port, const void *, uint32_t length),
    void (*del_client)(uint32_t local_port));
extern void coachz_baseband_poll(void);
extern void coachz_baseband_report(unsigned second);

static struct mars_qbb_transport attach_transport;
static bool attach_attempted;
static bool attach_published;
static bool attach_polling;
static int attach_last_result = MARS_QBB_ATTACH_ERR_NOT_ATTACHED;
static uint64_t attach_polls;
static uint64_t attach_reentrant_polls;
static uint64_t attach_board_polls;
static uint64_t attach_transport_errors;

static bool
qrtr_usable(const struct hakios_qrtr_ops *qrtr)
{
	return qrtr != NULL && qrtr->open != NULL && qrtr->send != NULL &&
	    qrtr->lookup != NULL && qrtr->close != NULL;
}

int
mars_qbb_attach(const struct hakios_qrtr_ops *qrtr)
{
	int status;

	if (!qrtr_usable(qrtr)) {
		return MARS_QBB_ATTACH_ERR_ARGUMENT;
	}
	if (__atomic_exchange_n(&attach_attempted, true, __ATOMIC_ACQ_REL)) {
		return MARS_QBB_ATTACH_ERR_ALREADY;
	}

	/*
	 * The gate is enabled before subscribing: a lookup may announce an
	 * already-present modem service synchronously.  The board is claimed
	 * before configure, because the bridge registers its IP receiver there.
	 */
	status = mars_qbb_gate_enable();
	if (status != 0) {
		attach_last_result = MARS_QBB_ATTACH_ERR_GATE;
		return attach_last_result;
	}
	status = mars_qbb_init(&attach_transport, qrtr,
	    &mars_qbb_reference_bridge_ops, NULL, mars_qbb_coachz_services,
	    MARS_QBB_COACHZ_SERVICE_COUNT);
	if (status != 0) {
		attach_last_result = MARS_QBB_ATTACH_ERR_TRANSPORT;
		return attach_last_result;
	}
	status = mars_qbb_board_init();
	if (status != 0) {
		(void)mars_qbb_shutdown(&attach_transport);
		attach_last_result = MARS_QBB_ATTACH_ERR_BOARD;
		return attach_last_result;
	}

	attach_published = true;
	status = coachz_baseband_configure(mars_qbb_bridge_send,
	    mars_qbb_bridge_del_client);
	if (status != 0) {
		/* The reference has already latched internal state. Keep polling for
		 * diagnostics, but never report successful attachment or retry it. */
		attach_last_result = MARS_QBB_ATTACH_ERR_PUBLISH;
		return attach_last_result;
	}
	attach_last_result = MARS_QBB_ATTACH_OK;
	return MARS_QBB_ATTACH_OK;
}

int
mars_qbb_attach_poll(void)
{
	int status;

	if (!attach_published) {
		return MARS_QBB_ATTACH_ERR_NOT_ATTACHED;
	}
	if (attach_polling) {
		attach_reentrant_polls++;
		return MARS_QBB_ATTACH_ERR_BUSY;
	}

	attach_polling = true;
	attach_polls++;
	status = mars_qbb_poll(&attach_transport);
	if (status == 0) {
		attach_board_polls++;
		(void)mars_qbb_board_poll();
	} else {
		attach_transport_errors++;
		/* Do not let receive-side work bypass a stalled bridge poll. */
		status = MARS_QBB_ATTACH_ERR_POLL;
	}
	attach_polling = false;
	return status;
}

void
mars_qbb_attach_report(unsigned second)
{
	if (attach_published) {
		coachz_baseband_report(second);
	}
}

bool
mars_qbb_attach_active(void)
{
	return attach_published;
}

int
mars_qbb_attach_result(void)
{
	return attach_last_result;
}

uint64_t
mars_qbb_attach_polls(void)
{
	return attach_polls;
}

uint64_t
mars_qbb_attach_reentrant_polls(void)
{
	return attach_reentrant_polls;
}

uint64_t
mars_qbb_attach_board_polls(void)
{
	return attach_board_polls;
}

uint64_t
mars_qbb_attach_transport_errors(void)
{
	return attach_transport_errors;
}
