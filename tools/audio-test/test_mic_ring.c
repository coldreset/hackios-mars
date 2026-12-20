#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hakios.mic_ring.h"

static unsigned checks;
static unsigned failures;

static void
check(int condition, const char *what)
{
	checks++;
	if (!condition) {
		failures++;
		fprintf(stderr, "FAIL: %s\n", what);
	}
}

static uint64_t
write_frames(uint16_t *ring, uint64_t written, uint32_t count)
{
	for (uint32_t i = 0; i < count; i++) {
		ring[(written + i) % HAKIOS_MIC_RING_FRAMES] = (uint16_t)(written + i);
	}
	return written + count;
}

static void
layout_and_small_reader(void)
{
	uint16_t ring[HAKIOS_MIC_RING_FRAMES] = { 0 };
	struct hakios_mic_ring_reader reader;
	uint32_t at = 999, count = 999;

	check(HAKIOS_MIC_RING_FRAMES == 32768u, "ring holds 32768 frames");
	check(HAKIOS_MIC_RING_KEEP == 1920u, "retain at least 40 ms");
	check(HAKIOS_MIC_RING_MOST == 4800u, "legacy 100 ms backlog threshold is unchanged");
	check(HAKIOS_MIC_RING_MAX_READ == 16384u, "one read is bounded by half the ring");
	check(hakios_mic_ring_desired(0) == 1920u, "zero-length preference falls back to keep");
	check(hakios_mic_ring_desired(512) == 1920u, "small read primes on keep");
	check(hakios_mic_ring_desired(2048) == 2048u, "medium read primes on its own size");
	check(hakios_mic_ring_desired(16384) == 16384u, "largest HAL read primes on its own size");
	check(hakios_mic_ring_desired(100000) == 16384u, "oversize read is capped");
	check(hakios_mic_ring_target(512) == 1920u, "small target matches legacy keep count");
	check(hakios_mic_ring_target(2048) == 3968u, "medium target leaves 40 ms of headroom");
	check(hakios_mic_ring_target(16384) == 18304u, "largest target leaves 40 ms of headroom");
	check(hakios_mic_ring_backlog(512) == 4800u, "small reads retain legacy backlog limit");
	check(hakios_mic_ring_backlog(2048) == 4800u, "medium reads keep at least legacy limit");
	check(hakios_mic_ring_backlog(16384) == 18304u, "large reads do not trim below their target");
	check(hakios_mic_ring_target(16384) <= HAKIOS_MIC_RING_FRAMES - 14464u,
	    "largest target leaves space for the concurrently writing period");

	hakios_mic_ring_reset(&reader, 0);
	check(reader.read == 0 && reader.skipped == 0 && reader.dry == 0 && !reader.primed,
	    "reset clears reader state and starts at the published counter");
	check(!hakios_mic_ring_begin(&reader, 0, 512, HAKIOS_MIC_RING_FRAMES, &at, &count),
	    "empty ring gives no bytes");
	check(reader.dry == 0 && !reader.primed, "not yet primed is not a dry underrun");
	uint64_t written = write_frames(ring, 0, 1919);
	check(!hakios_mic_ring_begin(&reader, written, 512, HAKIOS_MIC_RING_FRAMES, &at, &count),
	    "one frame before keep still gives nothing");
	written = write_frames(ring, written, 1);
	check(hakios_mic_ring_begin(&reader, written, 512, HAKIOS_MIC_RING_FRAMES, &at, &count),
	    "keep frames are enough for a small read");
	check(at == 0 && count == 512 && reader.read == 512 && reader.primed,
	    "small read starts at zero and consumes exactly its request");
	check(!hakios_mic_ring_begin(&reader, written, 0, HAKIOS_MIC_RING_FRAMES, &at, &count),
	    "zero frame request is refused");
	check(reader.read == 512, "zero frame request changes nothing");
	check(!hakios_mic_ring_begin(&reader, written, 512, HAKIOS_MIC_RING_FRAMES - 1u, &at, &count),
	    "wrong capacity is refused");
	check(reader.read == 512, "refused capacity changes nothing");
}

static void
large_reads_and_wrap(void)
{
	uint16_t ring[HAKIOS_MIC_RING_FRAMES] = { 0 };
	struct hakios_mic_ring_reader reader;
	uint32_t at = 0, count = 0;
	uint64_t written;

	/* 4800 frames are available. A 4096-frame request must not first throw
	 * the backlog down to 1920 and return a short read, as the old ring did. */
	written = write_frames(ring, 0, 4800);
	hakios_mic_ring_reset(&reader, 0);
	check(hakios_mic_ring_begin(&reader, written, 4096, HAKIOS_MIC_RING_FRAMES, &at, &count),
	    "4096-frame read begins when 4800 frames are waiting");
	check(at == 0 && count == 4096 && reader.skipped == 0 && reader.dry == 0,
	    "4096-frame read returns all requested frames without discarding data");
	for (uint32_t i = 0; i < count; i++) {
		if (ring[(at + i) % HAKIOS_MIC_RING_FRAMES] != (uint16_t)i) {
			check(0, "4096-frame read preserves sample order");
			break;
		}
	}

	/* An oversize backlog is shortened only to the request plus its 40 ms
	 * headroom. The read returns the newest 8192 frames contiguously. */
	memset(ring, 0, sizeof(ring));
	for (uint64_t seq = 0; seq < 16000; seq++) {
		ring[seq % HAKIOS_MIC_RING_FRAMES] = (uint16_t)seq;
	}
	written = 16000;
	hakios_mic_ring_reset(&reader, 0);
	check(hakios_mic_ring_begin(&reader, written, 8192, HAKIOS_MIC_RING_FRAMES, &at, &count),
	    "8192-frame read begins from a 16000-frame backlog");
	check(reader.skipped == 5888 && at == 5888 && count == 8192,
	    "8192-frame read retains request plus keep and starts at the first retained frame");
	check(ring[at] == (uint16_t)5888 && ring[(at + count - 1) % HAKIOS_MIC_RING_FRAMES] == (uint16_t)14079,
	    "8192-frame retained interval has the expected first and last samples");

	/* Start near the end of the array so one read spans the wrap. */
	memset(ring, 0, sizeof(ring));
	for (uint64_t seq = 32700; seq < 34760; seq++) {
		ring[seq % HAKIOS_MIC_RING_FRAMES] = (uint16_t)seq;
	}
	hakios_mic_ring_reset(&reader, 32700);
	check(hakios_mic_ring_begin(&reader, 34760, 512, HAKIOS_MIC_RING_FRAMES, &at, &count),
	    "read starts near the end of the array");
	check(at == 32700 && count == 68, "first segment stops at array end");
	check(hakios_mic_ring_begin(&reader, 34760, 512 - count, HAKIOS_MIC_RING_FRAMES, &at, &count),
	    "same request continues at array start");
	check(at == 0 && count == 444 && reader.read == 33212 && reader.dry == 0,
	    "wrapped read completes without a dry flag or loss");
	check(ring[0] == (uint16_t)32768 && ring[count - 1] == (uint16_t)33211,
	    "wrapped samples retain their sequence");
}

struct run_totals {
	uint64_t calls, returned, full, partial, empty, gaps;
};

static struct run_totals
run_stream(uint32_t want, unsigned seconds)
{
	static uint16_t ring[HAKIOS_MIC_RING_FRAMES];
	struct hakios_mic_ring_reader reader;
	struct run_totals total = { 0 };
	const uint32_t period_frames = 960;
	const uint32_t period_ms = 20;
	uint64_t written = 0, previous = 0;
	bool have_previous = false;
	double next_write = period_ms, next_read = want * 1000.0 / 48000.0;
	const double end = seconds * 1000.0;

	memset(ring, 0, sizeof(ring));
	hakios_mic_ring_reset(&reader, 0);
	while (next_read <= end) {
		while (next_write <= next_read && next_write <= end) {
			written = write_frames(ring, written, period_frames);
			next_write += period_ms;
		}
		uint32_t remaining = want, at = 0, count = 0;
		uint64_t got = 0;
		bool first_piece = true;
		while (remaining > 0) {
			if (!hakios_mic_ring_begin(&reader, written, remaining, HAKIOS_MIC_RING_FRAMES, &at, &count)) {
				break;
			}
			if (count == 0 || count > remaining) {
				check(0, "reader returned a valid nonzero count within the request");
				break;
			}
			uint64_t expected_start = reader.read - count;
			for (uint32_t i = 0; i < count; i++) {
				if (ring[(at + i) % HAKIOS_MIC_RING_FRAMES] != (uint16_t)(expected_start + i)) {
					check(0, "streamed samples are intact and consecutive within each read");
					break;
				}
			}
			if (first_piece) {
				if (have_previous) {
					total.gaps += expected_start - previous;
				}
				first_piece = false;
			}
			previous = expected_start + count;
			have_previous = true;
			remaining -= count;
			got += count;
		}
		total.calls++;
		total.returned += got;
		if (got == 0) {
			total.empty++;
		} else if (got == want) {
			total.full++;
		} else {
			total.partial++;
		}
		next_read += want * 1000.0 / 48000.0;
	}
	check(total.returned == (uint64_t)total.full * want, "every nonempty read is complete");
	check(total.partial == 0, "no partial reads are returned to the audio server");
	check(total.returned > 0 && total.full > 0, "a paced consumer receives data");
	check(total.gaps <= reader.skipped, "gaps between supplied reads come only from accounted trims");
	check(reader.skipped <= written - total.returned, "skipped frames are never also returned");
	check(reader.dry <= total.calls, "dry flags are bounded by calls");
	if (want > 1920u) {
		check(reader.skipped * 5u <= written, "large reads discard at most 20 percent while pacing");
	} else {
		check(reader.skipped * 20u <= written, "small reads discard at most 5 percent");
	}
	printf("N=%5u calls=%3llu full=%3llu empty=%3llu returned=%6llu written=%6llu skipped=%5llu dry=%2llu gaps=%5llu\n",
	    want, (unsigned long long)total.calls, (unsigned long long)total.full,
	    (unsigned long long)total.empty, (unsigned long long)total.returned,
	    (unsigned long long)written, (unsigned long long)reader.skipped,
	    (unsigned long long)reader.dry, (unsigned long long)total.gaps);
	return total;
}

int
main(void)
{
	layout_and_small_reader();
	large_reads_and_wrap();
	const uint32_t sizes[] = { 256, 512, 1024, 2048, 4096, 8192, 16384 };
	for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
		struct run_totals now = run_stream(sizes[i], 5);
		if (sizes[i] >= 8192u) {
			check(now.returned >= 200000u, "large buffered reads no longer collapse delivery");
			check(now.returned * 5u >= 4u * 240000u, "large buffered reads deliver at least 80 percent in the paced test");
		}
	}
	printf("microphone ring: %u checks, %u failures\n", checks, failures);
	return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
