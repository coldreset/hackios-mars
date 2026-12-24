/* SPDX-License-Identifier: BSD-2-Clause */
#include "hakios.mars_qbb_gate.h"

#ifdef KERNEL
#include <sys/errno.h>
#else
#include <errno.h>
#endif

/*
 * A single integration thread calls enable() after it has quiesced the legacy
 * control/data paths and installed the mars adapters.  The bridge's read-only
 * checks may then happen on its polling thread.  This latch does not itself
 * perform a hand-off or claim that those conditions hold.
 */
static bool mars_qbb_gate_allowed;

int
mars_qbb_gate_enable(void)
{
	if (__atomic_load_n(&mars_qbb_gate_allowed, __ATOMIC_ACQUIRE)) {
		return EALREADY;
	}
	return __atomic_compare_exchange_n(&mars_qbb_gate_allowed, &(bool){ false },
	    true, false, __ATOMIC_RELEASE, __ATOMIC_ACQUIRE) ? 0 : EALREADY;
}

bool
mars_qbb_gate_enabled(void)
{
	return __atomic_load_n(&mars_qbb_gate_allowed, __ATOMIC_ACQUIRE);
}

