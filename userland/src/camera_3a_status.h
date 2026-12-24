/*
 * Conservative status reporting for Mars' software 3A.  These are policy flags for what this
 * implementation has observed, not a claim that an image is sharp or a scene will stay unchanged.
 */
#ifndef CAMERA_3A_STATUS_H
#define CAMERA_3A_STATUS_H

#include <math.h>
#include <stdbool.h>
#include <stdint.h>

/* Frame phases used by the contrast-AF walker in camera_device.c. */
enum { AF_WATCH, AF_STEADY, AF_CLIMB, AF_SWEEP, AF_FINE_SEARCH, AF_SETTLE };

struct camera_3a_status {
	unsigned ae_quiet_frames, awb_quiet_frames;
	bool ae_stable, awb_stable;
	bool af_searching, af_locked;
};

#define CAMERA_3A_SETTLE_FRAMES 6u
/* About 0.2% of an ISP gain adjustment in one frame. */
#define CAMERA_3A_AWB_QUIET_STEP 0.002f

static inline void
camera_3a_reset(struct camera_3a_status *s)
{
	s->ae_quiet_frames = s->awb_quiet_frames = 0;
	s->ae_stable = s->awb_stable = false;
	s->af_searching = s->af_locked = false;
}

/*
 * A request sent this frame, or one still waiting to take effect, is never stable.  Only quiet
 * frames after a request has taken effect count; if the scene later asks for another change the
 * window starts again.  command_applied is true before the first request (the camera's initial
 * state is accepted), so a scene already inside the AE deadband can settle without a command.
 */
static inline void
camera_3a_note_ae(struct camera_3a_status *s, bool command_sent, bool command_applied)
{
	if (command_sent || !command_applied) {
		s->ae_quiet_frames = 0;
		s->ae_stable = false;
		return;
	}
	if (s->ae_quiet_frames < CAMERA_3A_SETTLE_FRAMES) {
		s->ae_quiet_frames++;
	}
	s->ae_stable = s->ae_quiet_frames >= CAMERA_3A_SETTLE_FRAMES;
}

/*
 * measured is false when isp_awb had too little light to update.  An unchanged output is quiet
 * only when a real update took place; a clamped or unmeasured estimate must not be called stable.
 * The delta is relative to green, matching the two gains the grey-world implementation changes.
 */
static inline void
camera_3a_note_awb(struct camera_3a_status *s, bool measured, float before_r, float before_b, float after_r, float after_b)
{
	if (!measured || !(before_r > 0) || !(before_b > 0) || !(after_r > 0) || !(after_b > 0) ||
	    fabsf(after_r - before_r) > CAMERA_3A_AWB_QUIET_STEP * before_r ||
	    fabsf(after_b - before_b) > CAMERA_3A_AWB_QUIET_STEP * before_b) {
		s->awb_quiet_frames = 0;
		s->awb_stable = false;
	} else {
		if (s->awb_quiet_frames < CAMERA_3A_SETTLE_FRAMES) {
			s->awb_quiet_frames++;
		}
		s->awb_stable = s->awb_quiet_frames >= CAMERA_3A_SETTLE_FRAMES;
	}
}

/* Active motor movement, scanning, fine search or settling to the selected point. */
static inline bool
camera_af_searching(int phase)
{
	switch (phase) {
	case AF_CLIMB:
	case AF_SWEEP:
	case AF_FINE_SEARCH:
	case AF_SETTLE:
		return true;
	default:
		return false;
	}
}

/*
 * LockAFNow is an instruction to the walker, not merely a status bit for later frames.  A request
 * during a scan or between steps abandons its remaining travel and measurements, clears a pending
 * tap/sweep request, and holds the last position actually commanded.  No new write is needed:
 * af_go has already sent that position to the actuator, and the next AutoFocusNow resets the
 * search state to start again from here.  Return true only when this call changed the walker.
 */
static inline bool
camera_af_obey_lock(int *phase, uint32_t *at, uint32_t *target, unsigned *wait, bool *pending_now, bool *pending_sweep)
{
	if (*phase == AF_WATCH) {
		return false;
	}
	*phase = AF_WATCH;
	*target = *at;
	*wait = 0;
	*pending_now = false;
	*pending_sweep = false;
	return true;
}

#endif
