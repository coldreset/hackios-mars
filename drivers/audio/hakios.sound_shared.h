#ifndef HAKIOS_SOUND_SHARED_H
#define HAKIOS_SOUND_SHARED_H

#include <stdbool.h>
#include <stdint.h>

/*
 * DSP-visible memory owned by Mars sound and, while capturing, its microphone.
 *
 * The playback periods occupy the first eight 4 KiB pages.  The microphone's
 * ASM mapping starts immediately after them and needs eight pages.  Reserve
 * sixteen, as the Redwood audio bridge does, so the region is a whole number
 * of pages and has room for both encoded and linear microphone periods.
 *
 * The caller serializes ownership changes with hakios_smmu_lock.  Speaker and
 * microphone may start and stop in either order: only the first take sets up
 * the SMMU view and only the last release removes it.
 */
#define HAKIOS_SOUND_SHARED_PAGE_BYTES          4096u
#define HAKIOS_SOUND_SHARED_PLAYBACK_PAGES      8u
#define HAKIOS_SOUND_SHARED_MIC_PAGES           16u
#define HAKIOS_SOUND_SHARED_PLAYBACK_BYTES      \
	(HAKIOS_SOUND_SHARED_PLAYBACK_PAGES * HAKIOS_SOUND_SHARED_PAGE_BYTES)
#define HAKIOS_SOUND_SHARED_MIC_BYTES           \
	(HAKIOS_SOUND_SHARED_MIC_PAGES * HAKIOS_SOUND_SHARED_PAGE_BYTES)
#define HAKIOS_SOUND_SHARED_MIC_PAGE            HAKIOS_SOUND_SHARED_PLAYBACK_PAGES
#define HAKIOS_SOUND_SHARED_BYTES               \
	(HAKIOS_SOUND_SHARED_PLAYBACK_BYTES + HAKIOS_SOUND_SHARED_MIC_BYTES)
#define HAKIOS_SOUND_SHARED_PAGES               \
	(HAKIOS_SOUND_SHARED_BYTES / HAKIOS_SOUND_SHARED_PAGE_BYTES)

#define HAKIOS_SOUND_SHARED_SPEAKER             (1u << 0)
#define HAKIOS_SOUND_SHARED_MICROPHONE          (1u << 1)
#define HAKIOS_SOUND_SHARED_OWNERS              \
	(HAKIOS_SOUND_SHARED_SPEAKER | HAKIOS_SOUND_SHARED_MICROPHONE)

static inline bool
hakios_sound_shared_owner_valid(uint32_t owner)
{
	return owner != 0 && (owner & (owner - 1u)) == 0 &&
	    (owner & HAKIOS_SOUND_SHARED_OWNERS) == owner;
}

static inline bool
hakios_sound_shared_take(uint32_t *users, uint32_t owner)
{
	if (!hakios_sound_shared_owner_valid(owner)) {
		return false;
	}
	*users |= owner;
	return true;
}

static inline bool
hakios_sound_shared_give(uint32_t *users, uint32_t owner)
{
	if (!hakios_sound_shared_owner_valid(owner)) {
		return false;
	}
	*users &= ~owner;
	return true;
}

#endif /* HAKIOS_SOUND_SHARED_H */
