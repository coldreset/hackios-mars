#ifndef HAKIOS_MIC_WIRE_H
#define HAKIOS_MIC_WIRE_H

/*
 * A single, self-describing diagnostic record for one contiguous run of
 * microphone samples. This header has no kernel dependencies and is also
 * compiled by the host-side boundary tests.
 *
 * Each sample is printed as its unsigned 16-bit two's-complement value, most
 * significant hex digit first: -1 -> "ffff", -32768 -> "8000". Decode each
 * four-character word as an unsigned word, then view its 16 bits as int16_t.
 * The header and trailer emitted by the driver name the byte order and rate.
 */
#include <stddef.h>
#include <stdint.h>

#define HAKIOS_MIC_WIRE_SAMPLES_PER_LINE 30u
#define HAKIOS_MIC_WIRE_LINE_CAPACITY    320

/*
 * Write "mic-pcm: <first-sample-index> <hex words>\n" and a terminator.
 * Return the number of characters excluding the terminator, or -1 for an
 * invalid count/pointer or a destination that cannot hold the entire line.
 * On error no output is written.
 */
static inline int
hakios_mic_wire_line(char *destination, size_t capacity, uint32_t first_sample,
    const int16_t *samples, uint32_t count)
{
	static const char prefix[] = "mic-pcm: ";
	static const char digits[] = "0123456789abcdef";
	uint32_t value, divisor = 1;
	size_t at = 0, digits_count = 1, length;

	if (destination == NULL || samples == NULL || count == 0 ||
	    count > HAKIOS_MIC_WIRE_SAMPLES_PER_LINE) {
		return -1;
	}
	/* Fixed prefix, decimal index, separator, hex words, newline, terminator. */
	for (value = first_sample; value >= 10; value /= 10) {
		digits_count++;
	}
	length = sizeof(prefix) - 1 + digits_count + 1 + (size_t)count * 4 + 1 + 1;
	if (capacity < length) {
		return -1;
	}
	for (size_t i = 0; i < sizeof(prefix) - 1; i++) {
		destination[at++] = prefix[i];
	}
	for (uint32_t remaining = first_sample; remaining >= 10; remaining /= 10) {
		divisor *= 10;
	}
	do {
		destination[at++] = (char)('0' + (first_sample / divisor) % 10);
		divisor /= 10;
	} while (divisor != 0);
	destination[at++] = ' ';
	for (uint32_t i = 0; i < count; i++) {
		uint32_t sample = (uint16_t)samples[i];

		destination[at++] = digits[(sample >> 12) & 0xfu];
		destination[at++] = digits[(sample >> 8) & 0xfu];
		destination[at++] = digits[(sample >> 4) & 0xfu];
		destination[at++] = digits[sample & 0xfu];
	}
	destination[at++] = '\n';
	destination[at] = '\0';
	return (int)at;
}

#endif /* HAKIOS_MIC_WIRE_H */
