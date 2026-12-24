/*
 * mars-baseband: explicit, one-way permission latch for the imported bridge.
 *
 * This replaces the reference board's /chosen/coachz-baseband lookup.  Nothing
 * in this file parses boot arguments or decides that legacy owners stopped.
 * An integration which has actually completed the hand-off must call enable.
 * The upstream bridge has no teardown, so permission is never cleared here.
 */
#ifndef MARS_QBB_GATE_H
#define MARS_QBB_GATE_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Returns 0 on the first successful hand-off, EALREADY if already enabled. */
int mars_qbb_gate_enable(void);

/* Side-effect-free predicate used by the mars build of the upstream bridge. */
bool mars_qbb_gate_enabled(void);

#ifdef __cplusplus
}
#endif

#endif

