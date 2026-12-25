/*
 * mars-baseband: a narrow adapter from HakiOS QRTR ports to the QcomBaseband
 * callback interface.  This is transport plumbing only.  It does not start a
 * modem, publish an IOKit service, program IPA, or choose a WDS/SIM owner.
 *
 * The caller must provide a quiescent transport.  On a running mars kernel
 * this means the existing mpss control paths must already have handed over
 * ownership (or be disabled); installing this adapter alongside them is not
 * supported.  All functions, including callbacks, are single-threaded.
 */
#ifndef MARS_QBB_TRANSPORT_H
#define MARS_QBB_TRANSPORT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <sys/hakios.qrtr.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MARS_QBB_PORT_FIRST       0x4100u
#define MARS_QBB_PORT_CAPACITY    128u
#define MARS_QBB_LOOKUPS_PER_PORT 4u
#define MARS_QBB_MAX_SERVICES     64u
#define MARS_QBB_MAX_DATAGRAM     8192u
#define MARS_QBB_MAX_SUBSCRIPTIONS \
	((MARS_QBB_MAX_SERVICES + MARS_QBB_LOOKUPS_PER_PORT - 1u) / MARS_QBB_LOOKUPS_PER_PORT)

enum mars_qbb_status {
	MARS_QBB_OK = 0,
	MARS_QBB_ERR_ARGUMENT = -1,
	MARS_QBB_ERR_STATE = -2,
	MARS_QBB_ERR_BUSY = -3,
	MARS_QBB_ERR_PORT = -4,
	MARS_QBB_ERR_LOOKUP = -5
};

/* The bridge side is injected so this file has no IOKit or XNU dependency. */
struct mars_qbb_bridge_ops {
	/* Dequeue requests and let the bridge issue its send callback. */
	void (*poll)(void *context);
	/* Return nonzero when dst_port belongs to the bridge. */
	int (*receive)(void *context, uint32_t dst_port, uint32_t src_node,
	    uint32_t src_port, const void *body, uint32_t size);
	void (*new_server)(void *context, uint32_t service,
	    uint32_t version_instance, uint32_t node, uint32_t port);
	void (*del_server)(void *context, uint32_t service,
	    uint32_t node, uint32_t port);
};

struct mars_qbb_subscription {
	struct hakios_qrtr_port *port;
	uint32_t lookups;
};

struct mars_qbb_slot {
	struct mars_qbb_transport *owner;
	struct hakios_qrtr_port *port;
	uint32_t index;
	uint32_t reserved;
	uint64_t tx_ok;
	uint64_t tx_error;
	uint64_t rx_ok;
	uint64_t rx_rejected;
};

struct mars_qbb_stats {
	uint64_t polls;
	uint64_t poll_while_polling;
	uint64_t control_ports_opened;
	uint64_t data_ports_opened;
	uint64_t open_failures;
	uint64_t data_closes;
	uint64_t bridges_seen;
	uint64_t bridges_gone;
	uint64_t local_port_errors;
	uint64_t bridge_rx_rejected;
};

/*
 * Opaque storage with no dynamic allocation.  A caller may place it in static
 * or kernel-wired storage.  At most one instance may be active because the
 * upstream bridge's send and release callbacks carry no context argument.
 */
struct mars_qbb_transport {
	const struct hakios_qrtr_ops *transport;
	const struct mars_qbb_bridge_ops *bridge;
	void *bridge_context;
	bool active;
	bool polling;
	struct mars_qbb_slot data[MARS_QBB_PORT_CAPACITY];
	struct mars_qbb_subscription subscription[MARS_QBB_MAX_SUBSCRIPTIONS];
	uint32_t subscription_count;
	struct mars_qbb_stats stats;
};

/*
 * Claim a quiescent QRTR transport and subscribe to the listed modem
 * services.  The service array is copied and may be released on return.
 * Lookups use version and instance wildcards; duplicate and zero service
 * numbers are rejected.  Failures after opening a port close it again.
 *
 * `transport` is the existing sys/hakios.qrtr.h operations table.  `bridge`
 * supplies the protocol side.  This call does not configure that protocol
 * side.  On success the exported callback pair is bound to `state`.
 */
int mars_qbb_init(struct mars_qbb_transport *state,
    const struct hakios_qrtr_ops *transport,
    const struct mars_qbb_bridge_ops *bridge, void *bridge_context,
    const uint32_t *services, size_t service_count);

/*
 * Run one bridge poll turn.  Re-entrant polling is rejected.  The bridge may
 * synchronously issue any number of send/release callbacks from poll().
 */
int mars_qbb_poll(struct mars_qbb_transport *state);

/* Direct entry points; the exported bridge callbacks use the bound instance. */
int mars_qbb_send(struct mars_qbb_transport *state, uint32_t local_port,
    uint32_t node, uint32_t port, const void *data, uint32_t size);
void mars_qbb_del_client(struct mars_qbb_transport *state, uint32_t local_port);

/*
 * Stop and close every port opened by this adapter.  Does not call the bridge.
 * On return no new callback is dispatched to that bridge by this state.
 */
int mars_qbb_shutdown(struct mars_qbb_transport *state);

/* Callback pair to pass to the upstream bridge's configure(send, del_client). */
void mars_qbb_bridge_send(uint32_t local_port, uint32_t node, uint32_t port,
    const void *data, uint32_t size);
void mars_qbb_bridge_del_client(uint32_t local_port);

/* Initial list covering the service handlers visible in the imported bridge. */
extern const uint32_t mars_qbb_coachz_services[];
#define MARS_QBB_COACHZ_SERVICE_COUNT 17u

#ifdef __cplusplus
}
#endif

#endif
