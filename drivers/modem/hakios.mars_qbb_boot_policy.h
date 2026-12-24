/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef MARS_QBB_BOOT_POLICY_H
#define MARS_QBB_BOOT_POLICY_H

#include <stdbool.h>
#include <stdint.h>

/* A pure decision: this file has no dependency on boot-arg parsing or hardware. */
enum mars_qbb_boot_mode {
	MARS_QBB_BOOT_IGNORED = 0,       /* neither a full modem boot nor a native request */
	MARS_QBB_BOOT_NATIVE_NEEDS_MODEM, /* modem_native without automatic modem=1 */
	MARS_QBB_BOOT_NATIVE_REJECTED,    /* conflicting or malformed native request */
	MARS_QBB_BOOT_LEGACY,             /* unchanged legacy modem or modem_step path */
	MARS_QBB_BOOT_NATIVE              /* exclusive native owner, automatic boot only */
};

enum mars_qbb_boot_mode mars_qbb_boot_policy(uint32_t native, bool has_modem,
    uint32_t modem, uint32_t last_step, bool modem_return, bool ipa_only,
    bool again);

#endif
