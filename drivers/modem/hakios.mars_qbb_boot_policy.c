/* SPDX-License-Identifier: BSD-2-Clause */
#include "hakios.mars_qbb_boot_policy.h"

enum mars_qbb_boot_mode
mars_qbb_boot_policy(uint32_t native, bool has_modem, uint32_t modem,
    uint32_t last_step, bool modem_return, bool ipa_only, bool again)
{
	const bool automatic = last_step == 0 && has_modem && modem == 1;

	if (native != 0) {
		if (last_step == 0 && !automatic) {
			return MARS_QBB_BOOT_NATIVE_NEEDS_MODEM;
		}
		if (native != 1 || !automatic || modem_return || ipa_only || again) {
			return MARS_QBB_BOOT_NATIVE_REJECTED;
		}
		return MARS_QBB_BOOT_NATIVE;
	}
	if (automatic || last_step != 0) {
		return MARS_QBB_BOOT_LEGACY;
	}
	return MARS_QBB_BOOT_IGNORED;
}
