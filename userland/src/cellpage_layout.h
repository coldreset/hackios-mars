#ifndef CELLPAGE_LAYOUT_H
#define CELLPAGE_LAYOUT_H

#include <stdbool.h>

/* Frame for the cellular page's table. Returns false while the controller view has no usable
 * bounds (setting a frame with a negative height at that moment crashes or spins the table).
 * Safe-area insets below the phone's minimums are replaced with the panel's status+nav and
 * home-indicator sizes; when the view is too short for both, the insets are dropped. */
static inline bool
cellpage_table_frame(double bx, double by, double bw, double bh,
    double safe_top, double safe_bottom, double *ox, double *oy, double *ow, double *oh)
{
	if (bw < 1.0 || bh < 1.0) return false;
	if (safe_top < 80.0) safe_top = 88.0;
	if (safe_bottom < 10.0) safe_bottom = 34.0;
	if (bh <= safe_top + safe_bottom + 1.0) safe_top = safe_bottom = 0.0;
	*ox = bx;
	*oy = by + safe_top;
	*ow = bw;
	*oh = bh - safe_top - safe_bottom;
	return *oh >= 1.0;
}

#endif
