/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Wiring from mars_qbb_transport to the callback API of the imported
 * QcomBaseband reference bridge.  Passing this table to mars_qbb_init() does
 * not enable the reference, open a modem, or claim a running system's ports.
 * The caller must establish exclusive ownership and satisfy its activation
 * and hardware prerequisites first.
 */
#ifndef MARS_QBB_REFERENCE_BRIDGE_H
#define MARS_QBB_REFERENCE_BRIDGE_H

struct mars_qbb_bridge_ops;

extern const struct mars_qbb_bridge_ops mars_qbb_reference_bridge_ops;

#endif
