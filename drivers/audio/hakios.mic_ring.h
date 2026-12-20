#ifndef HAKIOS_MIC_RING_H
#define HAKIOS_MIC_RING_H

/*
 * Reader-side arithmetic for the microphone's single-producer, single-reader
 * handoff. The caller owns the sample array and the acquire/release ordering
 * of the published write counter; this header only decides which consecutive
 * frames a nonblocking read may copy. It has no kernel dependencies so the
 * host tests can exercise the same policy as hakios.mic.c.
 *
 * Reads up to the legacy 1920-frame keep depth use the original 4800-frame
 * backlog limit. A larger read is entitled to keep that many frames, plus a
 * 1920-frame cushion, rather than being trimmed to 1920 before it is served.
 * One call serves at most 16384 frames, leaving at least that much room for a
 * producer that keeps writing while the reader copies. The reader never
 * returns a short nonempty block: if the requested number is not yet ready it
 * returns nothing and leaves the samples queued for the next call.
 */
#include <stdbool.h>
#include <stdint.h>

#define HAKIOS_MIC_RING_FRAMES    32768u
#define HAKIOS_MIC_RING_KEEP      1920u
#define HAKIOS_MIC_RING_MOST      4800u
#define HAKIOS_MIC_RING_MAX_READ  16384u

struct hakios_mic_ring_reader {
	uint64_t read;          /* absolute first unread frame */
	uint64_t skipped;       /* frames deliberately dropped from the oldest tail */
	uint64_t dry;           /* primed reads that found less than requested */
	bool primed;
};

/* How much must be waiting before a read of this size can be served? */
static inline uint32_t
hakios_mic_ring_desired(uint64_t want)
{
	if (want > HAKIOS_MIC_RING_MAX_READ) {
		want = HAKIOS_MIC_RING_MAX_READ;
	}
	return want > HAKIOS_MIC_RING_KEEP ? (uint32_t)want : HAKIOS_MIC_RING_KEEP;
}

/* How far behind the writer should a trimmed reader be left? */
static inline uint64_t
hakios_mic_ring_target(uint64_t want)
{
	return want > HAKIOS_MIC_RING_KEEP ?
	    (uint64_t)hakios_mic_ring_desired(want) + HAKIOS_MIC_RING_KEEP : HAKIOS_MIC_RING_KEEP;
}

/* How much backlog may accumulate before the oldest frames are trimmed? */
static inline uint64_t
hakios_mic_ring_backlog(uint64_t want)
{
	uint64_t target = hakios_mic_ring_target(want);

	return target > HAKIOS_MIC_RING_MOST ? target : HAKIOS_MIC_RING_MOST;
}

static inline void
hakios_mic_ring_reset(struct hakios_mic_ring_reader *reader, uint64_t written)
{
	reader->read = written;
	reader->skipped = 0;
	reader->dry = 0;
	reader->primed = false;
}

/*
 * On true, *at is the first ring index and *count the contiguous frames to
 * copy. Advance reader->read by count; a request that spans the end of the
 * array is finished by calling again with the remaining want and the same
 * published written counter. False means no bytes should be returned now.
 */
static inline bool
hakios_mic_ring_begin(struct hakios_mic_ring_reader *reader, uint64_t written, uint64_t want,
    uint32_t capacity, uint32_t *at, uint32_t *count)
{
	uint64_t avail, target, backlog, n;
	uint32_t desired, position;

	if (reader == NULL || at == NULL || count == NULL || want == 0 ||
	    capacity != HAKIOS_MIC_RING_FRAMES || written < reader->read) {
		return false;
	}
	if (want > HAKIOS_MIC_RING_MAX_READ) {
		want = HAKIOS_MIC_RING_MAX_READ;
	}
	avail = written - reader->read;
	target = hakios_mic_ring_target(want);
	backlog = hakios_mic_ring_backlog(want);
	if (avail > backlog) {
		reader->skipped += avail - target;
		reader->read = written - target;
		avail = target;
	}
	desired = hakios_mic_ring_desired(want);
	if (!reader->primed) {
		if (avail < desired) {
			return false;
		}
		reader->primed = true;
	}
	if (avail < want) {
		reader->dry++;
		reader->primed = false;
		return false;
	}
	n = avail < want ? avail : want;
	position = (uint32_t)(reader->read % capacity);
	if (n > capacity - position) {
		n = capacity - position;
	}
	*at = position;
	*count = (uint32_t)n;
	reader->read += n;
	return true;
}

#endif /* HAKIOS_MIC_RING_H */
