/*
 * mars-baseband: packet-plane boundary for the native telephony stack.
 *
 * This module moves raw IP packets between QcomBaseband's pdp_ip paths and
 * an injected IPA backend.  It does not program IPA, bring up WDS, or claim
 * that the existing mars IPA code has been handed over to this owner.
 *
 * One instance, no locking.  Initialisation, sending, polling and shutdown
 * must be serialised on the IPA owner thread.  A receive callback runs on
 * the thread calling mars_qbb_data_poll; it must not recursively pump.
 */
#ifndef MARS_QBB_DATA_H
#define MARS_QBB_DATA_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MARS_QBB_DATA_INTERFACES 4u
#define MARS_QBB_DATA_MTU        1492u

/* Positive errno values are returned to QcomBaseband, as in its board code. */
struct mars_qbb_data_ops {
	/*
	 * Send one unframed IPv4/IPv6 packet on a one-based QMAP mux.
	 * Return zero on handoff, EBUSY when the backend should retry later,
	 * or another positive errno when the packet could not be sent.
	 * The backend owns its QMAP framing, DMA and buffer lifetime.
	 */
	int (*transmit)(void *context, uint32_t mux, const uint8_t *ip,
	    uint32_t length);
	/*
	 * Poll the backend and call deliver for each already unframed raw IP
	 * packet.  Return the backend's received-packet count.  Every deliver
	 * call must happen before this function returns.  The raw packet is
	 * valid only during deliver; the receiver must copy what it retains.
	 */
	unsigned (*poll)(void *context,
	    void (*deliver)(void *deliver_context, uint32_t mux,
	    const uint8_t *ip, uint32_t length, uint32_t ip_version),
	    void *deliver_context);
};

struct mars_qbb_data_stats {
	uint64_t handed_to_backend;
	uint64_t invalid_send;
	uint64_t backend_errors;
	uint64_t delivered;
	uint64_t invalid_receive;
	uint64_t no_receiver;
};

struct mars_qbb_data {
	struct mars_qbb_data_ops ops;
	void *ops_context;
	struct mars_qbb_data_stats stats;
	bool attached;
	void (*receiver)(uint32_t mux, const uint8_t *ip, uint32_t length,
	    uint32_t ip_version);
};

/*
 * Return 0 on success, EINVAL for malformed arguments or EALREADY when this
 * instance already owns a backend.  A failed call leaves the instance
 * unchanged.  Both transmit and poll callbacks are mandatory.  On the first
 * call, data must be zero-initialised (or previously detached by this API).
 */
int mars_qbb_data_init(struct mars_qbb_data *data,
    const struct mars_qbb_data_ops *ops, void *ops_context);
void mars_qbb_data_shutdown(struct mars_qbb_data *data);

/*
 * Install or clear the downstream receiver.  ENODEV before initialisation;
 * EINVAL for a null object or callback.  Clearing is legal while detached.
 */
int mars_qbb_data_set_receiver(struct mars_qbb_data *data,
    void (*receiver)(uint32_t mux, const uint8_t *ip, uint32_t length,
    uint32_t ip_version));

/*
 * Hand one raw packet to the backend.  Validate the one-based mux, IP length
 * and version nibble before touching the backend.  All failures are positive
 * errno values: ENODEV while detached, EINVAL for a malformed packet, or the
 * backend's positive error.  Only zero means the backend accepted the packet.
 */
int mars_qbb_data_send(struct mars_qbb_data *data, uint32_t mux,
    const uint8_t *ip, uint32_t length);

/*
 * Poll once.  Detached instances return zero without touching the backend.
 * Incoming packets are checked again at the boundary; malformed packets and
 * packets with no downstream receiver are counted and not delivered.
 */
unsigned mars_qbb_data_poll(struct mars_qbb_data *data);

#ifdef __cplusplus
}
#endif

#endif
