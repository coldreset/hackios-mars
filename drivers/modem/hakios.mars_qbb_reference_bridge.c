/* SPDX-License-Identifier: BSD-2-Clause */
#include "hakios.mars_qbb_reference_bridge.h"
#include "hakios.mars_qbb_gate.h"
#include "hakios.mars_qbb_transport.h"

/*
 * These are the reference's context-free C entry points.  Its callback model
 * permits one active bridge, matching mars_qbb_transport's singleton rule.
 * Keep this translation unit free of IOKit includes so its argument forwarding
 * can also be checked with ordinary host tools.
 */
extern void coachz_baseband_poll(void);
extern int coachz_baseband_qrtr(uint32_t dst_port, uint32_t src_node,
    uint32_t src_port, const void *body, uint32_t size);
extern void coachz_baseband_new_server(uint32_t service,
    uint32_t version_instance, uint32_t node, uint32_t port);
extern void coachz_baseband_del_server(uint32_t service,
    uint32_t node, uint32_t port);

static void
mars_reference_poll(void *context)
{
	(void)context;
	if (!mars_qbb_gate_enabled()) {
		return;
	}
	coachz_baseband_poll();
}

static int
mars_reference_receive(void *context, uint32_t dst_port, uint32_t src_node,
    uint32_t src_port, const void *body, uint32_t size)
{
	(void)context;
	if (!mars_qbb_gate_enabled()) {
		return 0;
	}
	return coachz_baseband_qrtr(dst_port, src_node, src_port, body, size);
}

static void
mars_reference_new_server(void *context, uint32_t service,
    uint32_t version_instance, uint32_t node, uint32_t port)
{
	(void)context;
	if (!mars_qbb_gate_enabled()) {
		return;
	}
	coachz_baseband_new_server(service, version_instance, node, port);
}

static void
mars_reference_del_server(void *context, uint32_t service,
    uint32_t node, uint32_t port)
{
	(void)context;
	if (!mars_qbb_gate_enabled()) {
		return;
	}
	coachz_baseband_del_server(service, node, port);
}

const struct mars_qbb_bridge_ops mars_qbb_reference_bridge_ops = {
	.poll = mars_reference_poll,
	.receive = mars_reference_receive,
	.new_server = mars_reference_new_server,
	.del_server = mars_reference_del_server,
};
