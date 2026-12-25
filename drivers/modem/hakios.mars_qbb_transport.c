/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * QRTR transport adapter for a quiescent mars baseband hand-over.  See the
 * header for the ownership precondition.  This translation unit deliberately
 * contains no call to the imported bridge and no hardware access.
 */
#include "hakios.mars_qbb_transport.h"

/*
 * QcomBaseband's callbacks carry no context argument.  The adapter therefore
 * supports one active bridge at a time.  init() and shutdown() are called only
 * while the transport is quiescent, so no atomic is needed here.
 */
static struct mars_qbb_transport *bound_state;

static void
zero_bytes(void *address, size_t length)
{
	__builtin_memset(address, 0, length);
}

static void
mars_qbb_server_rx(void *context, bool arrived, uint32_t service,
    uint32_t version, uint32_t instance, uint32_t node, uint32_t port)
{
	struct mars_qbb_transport *state = context;
	uint32_t version_instance;

	if (state == NULL || !state->active) {
		return;
	}
	if (arrived) {
		state->stats.bridges_seen++;
		/* QRTR's version_instance is version in bits 0..7, instance above. */
		version_instance = (version & 0xffu) | ((instance & 0xffffffu) << 8);
		state->bridge->new_server(state->bridge_context, service,
		    version_instance, node, port);
	} else {
		state->stats.bridges_gone++;
		state->bridge->del_server(state->bridge_context, service, node, port);
	}
}

static void
mars_qbb_data_rx(void *context, uint32_t node, uint32_t port,
    const void *data, size_t length)
{
	struct mars_qbb_slot *slot = context;
	struct mars_qbb_transport *state;
	uint32_t local_port;

	if (slot == NULL || (state = slot->owner) == NULL || !state->active ||
	    slot->port == NULL || length > UINT32_MAX) {
		return;
	}
	local_port = MARS_QBB_PORT_FIRST + slot->index;
	if (state->bridge->receive(state->bridge_context, local_port, node, port,
	    data, (uint32_t)length) != 0) {
		slot->rx_ok++;
	} else {
		slot->rx_rejected++;
		state->stats.bridge_rx_rejected++;
	}
}

int
mars_qbb_init(struct mars_qbb_transport *state,
    const struct hakios_qrtr_ops *transport,
    const struct mars_qbb_bridge_ops *bridge, void *bridge_context,
    const uint32_t *services, size_t service_count)
{
	size_t at;

	if (state == NULL || transport == NULL || bridge == NULL ||
	    services == NULL || service_count == 0 ||
	    service_count > MARS_QBB_MAX_SERVICES ||
	    transport->open == NULL || transport->send == NULL ||
	    transport->lookup == NULL || transport->close == NULL ||
	    bridge->poll == NULL || bridge->receive == NULL ||
	    bridge->new_server == NULL || bridge->del_server == NULL) {
		return MARS_QBB_ERR_ARGUMENT;
	}
	/* A live instance or stale callbacks from an unfinished teardown. */
	if (bound_state != NULL) {
		return MARS_QBB_ERR_BUSY;
	}
	for (at = 0; at < service_count; at++) {
		size_t previous;

		/* QMUX service identifiers are 8-bit; zero is the local CTL. */
		if (services[at] == 0 || services[at] > 0xffu) {
			return MARS_QBB_ERR_ARGUMENT;
		}
		for (previous = 0; previous < at; previous++) {
			if (services[previous] == services[at]) {
				return MARS_QBB_ERR_ARGUMENT;
			}
		}
	}

	zero_bytes(state, sizeof(*state));
	state->transport = transport;
	state->bridge = bridge;
	state->bridge_context = bridge_context;
	state->active = true;
	bound_state = state;

	for (at = 0; at < service_count; at++) {
		struct mars_qbb_subscription *subscription;
		int error;

		if (at % MARS_QBB_LOOKUPS_PER_PORT == 0) {
			struct hakios_qrtr_port *port =
			    transport->open(NULL, mars_qbb_server_rx, state);
			if (port == NULL) {
				state->stats.open_failures++;
				(void)mars_qbb_shutdown(state);
				return MARS_QBB_ERR_PORT;
			}
			subscription = &state->subscription[state->subscription_count++];
			subscription->port = port;
			state->stats.control_ports_opened++;
		} else {
			subscription = &state->subscription[state->subscription_count - 1];
		}
		error = transport->lookup(subscription->port, services[at], 0, 0);
		if (error != 0) {
			(void)mars_qbb_shutdown(state);
			return MARS_QBB_ERR_LOOKUP;
		}
		subscription->lookups++;
	}
	return MARS_QBB_OK;
}

int
mars_qbb_send(struct mars_qbb_transport *state, uint32_t local_port,
    uint32_t node, uint32_t port, const void *data, uint32_t size)
{
	struct mars_qbb_slot *slot;
	uint32_t index;
	int error;

	if (state == NULL || !state->active) {
		return MARS_QBB_ERR_STATE;
	}
	if (local_port < MARS_QBB_PORT_FIRST ||
	    (index = local_port - MARS_QBB_PORT_FIRST) >= MARS_QBB_PORT_CAPACITY) {
		state->stats.local_port_errors++;
		return MARS_QBB_ERR_ARGUMENT;
	}
	slot = &state->data[index];
	if (data == NULL || size == 0 || size > MARS_QBB_MAX_DATAGRAM) {
		slot->tx_error++;
		return MARS_QBB_ERR_ARGUMENT;
	}
	if (slot->port == NULL) {
		/* QRTR allocates a real local port on first use of this client. */
		slot->owner = state;
		slot->index = index;
		slot->port = state->transport->open(mars_qbb_data_rx, NULL, slot);
		if (slot->port == NULL) {
			state->stats.open_failures++;
			slot->tx_error++;
			return MARS_QBB_ERR_PORT;
		}
		state->stats.data_ports_opened++;
	}
	error = state->transport->send(slot->port, node, port, data, size);
	if (error != 0) {
		slot->tx_error++;
		return MARS_QBB_ERR_PORT;
	}
	slot->tx_ok++;
	return MARS_QBB_OK;
}

void
mars_qbb_del_client(struct mars_qbb_transport *state, uint32_t local_port)
{
	struct mars_qbb_slot *slot;
	uint32_t index;

	if (state == NULL || !state->active) {
		return;
	}
	if (local_port < MARS_QBB_PORT_FIRST ||
	    (index = local_port - MARS_QBB_PORT_FIRST) >= MARS_QBB_PORT_CAPACITY) {
		state->stats.local_port_errors++;
		return;
	}
	slot = &state->data[index];
	if (slot->port == NULL) {
		return;
	}
	state->transport->close(slot->port);
	slot->port = NULL;
	state->stats.data_closes++;
}

int
mars_qbb_poll(struct mars_qbb_transport *state)
{
	if (state == NULL || !state->active) {
		return MARS_QBB_ERR_STATE;
	}
	if (state->polling) {
		state->stats.poll_while_polling++;
		return MARS_QBB_ERR_BUSY;
	}
	state->polling = true;
	state->stats.polls++;
	state->bridge->poll(state->bridge_context);
	state->polling = false;
	return MARS_QBB_OK;
}

int
mars_qbb_shutdown(struct mars_qbb_transport *state)
{
	size_t at;

	if (state == NULL) {
		return MARS_QBB_ERR_ARGUMENT;
	}
	if (!state->active) {
		return MARS_QBB_OK;
	}
	/* Refuse new callbacks before the first port is closed. */
	state->active = false;
	state->polling = false;
	if (bound_state == state) {
		bound_state = NULL;
	}
	for (at = 0; at < MARS_QBB_PORT_CAPACITY; at++) {
		if (state->data[at].port != NULL) {
			state->transport->close(state->data[at].port);
			state->data[at].port = NULL;
			state->stats.data_closes++;
		}
	}
	for (at = 0; at < state->subscription_count; at++) {
		if (state->subscription[at].port != NULL) {
			state->transport->close(state->subscription[at].port);
			state->subscription[at].port = NULL;
		}
		state->subscription[at].lookups = 0;
	}
	state->subscription_count = 0;
	return MARS_QBB_OK;
}

void
mars_qbb_bridge_send(uint32_t local_port, uint32_t node, uint32_t port,
    const void *data, uint32_t size)
{
	if (bound_state != NULL) {
		(void)mars_qbb_send(bound_state, local_port, node, port, data, size);
	}
}

void
mars_qbb_bridge_del_client(uint32_t local_port)
{
	if (bound_state != NULL) {
		mars_qbb_del_client(bound_state, local_port);
	}
}

/*
 * The bridge has explicit paths for these modem services.  This is an
 * initial subscription list, not a claim that every modem service or every
 * Apple QMI message is implemented.
 */
const uint32_t mars_qbb_coachz_services[MARS_QBB_COACHZ_SERVICE_COUNT] = {
	0x01u, /* WDS: data bearer control and status. */
	0x02u, /* DMS: device management, firmware version, IMEI/MEID, operating mode. */
	0x03u, /* NAS: registration and serving-system reports. */
	0x04u, /* QOS: data-port binding used by the reference data path. */
	0x05u, /* WMS: SMS / messaging. */
	0x09u, /* VOICE: CS/VoLTE voice. */
	0x0au, /* CAT: card application toolkit. */
	0x0bu, /* UIM: SIM identity and card status. */
	0x0cu, /* PBM: phonebook manager. */
	0x10u, /* LOC: location. */
	0x12u, /* IMS: IMS service configuration. */
	0x21u, /* IMSA: IMS application registration and VoLTE status. */
	0x1au, /* WDA: data aggregation and format negotiation. */
	0x22u, /* COEX: coexistence. */
	0x2au, /* DSD: data system determination. */
	0x2fu, /* DPM: data-port open. */
	0xe2u  /* BSP: baseband service protocol/activation. */
};
