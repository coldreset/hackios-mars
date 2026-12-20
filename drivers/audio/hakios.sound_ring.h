#ifndef HAKIOS_SOUND_RING_H
#define HAKIOS_SOUND_RING_H

#include <stdint.h>

/*
 * Stereo, 48 kHz playback ring for Mars.
 *
 * One producer (the audio sink, serialized by hakios.audio.c) and one consumer
 * (the DSP feeder).  Never overwrite unread audio: a full ring refuses new
 * frames, which the HAL accounts as refused.  Monotonic 32-bit frame indices
 * select physical slots; unsigned subtraction keeps them valid across wrap.
 */
#define HAKIOS_SOUND_RING_FRAMES (1u << 19) /* 524288 frames, about 10.9 s */

static inline uint32_t
hakios_sound_ring_available(uint32_t head, uint32_t tail)
{
	uint32_t used = head - tail;

	return used < HAKIOS_SOUND_RING_FRAMES ? used : HAKIOS_SOUND_RING_FRAMES;
}

static inline uint32_t
hakios_sound_ring_room(uint32_t head, uint32_t tail)
{
	return HAKIOS_SOUND_RING_FRAMES - hakios_sound_ring_available(head, tail);
}

static inline uint32_t
hakios_sound_ring_write(int16_t *ring, uint32_t head, uint32_t tail,
    uint32_t count, const int16_t *from)
{
	uint32_t room = hakios_sound_ring_room(head, tail);
	uint32_t taken = count < room ? count : room;

	for (uint32_t i = 0; i < taken; i++) {
		uint32_t slot = (head + i) & (HAKIOS_SOUND_RING_FRAMES - 1u);

		ring[2u * slot] = from[2u * i];
		ring[2u * slot + 1u] = from[2u * i + 1u];
	}
	return taken;
}

static inline uint32_t
hakios_sound_ring_read(int16_t *ring, uint32_t head, uint32_t tail,
    uint32_t count, int16_t *out)
{
	uint32_t available = hakios_sound_ring_available(head, tail);
	uint32_t taken = count < available ? count : available;

	for (uint32_t i = 0; i < taken; i++) {
		uint32_t slot = (tail + i) & (HAKIOS_SOUND_RING_FRAMES - 1u);

		out[2u * i] = ring[2u * slot];
		out[2u * i + 1u] = ring[2u * slot + 1u];
	}
	for (uint32_t i = taken; i < count; i++) {
		out[2u * i] = 0;
		out[2u * i + 1u] = 0;
	}
	return taken;
}

#endif /* HAKIOS_SOUND_RING_H */
