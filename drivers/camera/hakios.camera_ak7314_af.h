/*
 * AK7314 voice-coil motor commands, taken from the Mars wide module's vendor
 * actuator tables. This file only builds and sends register payloads; lens
 * calibration, focus search and the choice of a resting position belong to
 * the caller. No hardware access is hidden in this header, so the command
 * contract can be exercised on the host with a recording bus.
 */
#ifndef _HAKIOS_CAMERA_AK7314_AF_H_
#define _HAKIOS_CAMERA_AK7314_AF_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Seven-bit slave address. The transport shifts it left for the wire. */
#define CAMERA_AK7314_I2C_ADDRESS       0x0c
#define CAMERA_AK7314_REGISTER_DAC       0x00
#define CAMERA_AK7314_REGISTER_CONTROL   0x02
#define CAMERA_AK7314_CONTROL_STANDBY    0x40
#define CAMERA_AK7314_DAC_MAXIMUM        1023u
#define CAMERA_AK7314_DAC_SHIFT          6u
#define CAMERA_AK7314_MAX_MESSAGE        3u

enum camera_ak7314_mode {
	CAMERA_AK7314_MODE_INITIALISE,
	CAMERA_AK7314_MODE_ACTIVE,
	CAMERA_AK7314_MODE_STANDBY,
};

struct camera_ak7314_command {
	uint8_t bytes[CAMERA_AK7314_MAX_MESSAGE];
	uint8_t length;
	uint32_t wait_us;
};

/* Return true only when the transport reports that the complete message was acknowledged. */
typedef bool (*camera_ak7314_write_fn)(void *context, uint8_t address, const uint8_t *bytes, unsigned int length);
typedef void (*camera_ak7314_delay_fn)(void *context, uint32_t microseconds);

static inline bool
camera_ak7314_command_for_mode(enum camera_ak7314_mode mode, struct camera_ak7314_command *out)
{
	if (out == NULL) {
		return false;
	}
	out->bytes[0] = CAMERA_AK7314_REGISTER_CONTROL;
	out->bytes[1] = 0;
	out->bytes[2] = 0;
	out->length = 2;
	switch (mode) {
	case CAMERA_AK7314_MODE_INITIALISE:
		out->wait_us = 2200;
		return true;
	case CAMERA_AK7314_MODE_ACTIVE:
		out->wait_us = 10000;
		return true;
	case CAMERA_AK7314_MODE_STANDBY:
		out->bytes[1] = CAMERA_AK7314_CONTROL_STANDBY;
		out->wait_us = 200;
		return true;
	}
	return false;
}

static inline bool
camera_ak7314_command_for_dac(uint32_t dac, struct camera_ak7314_command *out)
{
	uint16_t word;

	if (out == NULL || dac > CAMERA_AK7314_DAC_MAXIMUM) {
		return false;
	}
	/* DAC is ten bits, left aligned in a sixteen-bit big-endian register value. */
	word = (uint16_t)(dac << CAMERA_AK7314_DAC_SHIFT);
	out->bytes[0] = CAMERA_AK7314_REGISTER_DAC;
	out->bytes[1] = (uint8_t)(word >> 8);
	out->bytes[2] = (uint8_t)word;
	out->length = 3;
	out->wait_us = 0;
	return true;
}

static inline bool
camera_ak7314_send(const struct camera_ak7314_command *command, camera_ak7314_write_fn write,
		    camera_ak7314_delay_fn delay, void *context)
{
	if (command == NULL || write == NULL || delay == NULL || command->length == 0 ||
	    command->length > CAMERA_AK7314_MAX_MESSAGE) {
		return false;
	}
	if (!write(context, CAMERA_AK7314_I2C_ADDRESS, command->bytes, command->length)) {
		return false;
	}
	if (command->wait_us != 0) {
		delay(context, command->wait_us);
	}
	return true;
}

/* Initialise, then select active mode; do not continue if INIT is unacknowledged. */
static inline bool
camera_ak7314_start(camera_ak7314_write_fn write, camera_ak7314_delay_fn delay, void *context)
{
	struct camera_ak7314_command command;

	if (!camera_ak7314_command_for_mode(CAMERA_AK7314_MODE_INITIALISE, &command) ||
	    !camera_ak7314_send(&command, write, delay, context)) {
		return false;
	}
	if (!camera_ak7314_command_for_mode(CAMERA_AK7314_MODE_ACTIVE, &command)) {
		return false;
	}
	return camera_ak7314_send(&command, write, delay, context);
}

/* One DAC update. The caller is responsible for settling/damping and focus policy. */
static inline bool
camera_ak7314_move(uint32_t dac, camera_ak7314_write_fn write, camera_ak7314_delay_fn delay, void *context)
{
	struct camera_ak7314_command command;

	return camera_ak7314_command_for_dac(dac, &command) && camera_ak7314_send(&command, write, delay, context);
}

/* Vendor standby value for this module is 0x40. The shared VIO/VAF rails are not touched here. */
static inline bool
camera_ak7314_sleep(camera_ak7314_write_fn write, camera_ak7314_delay_fn delay, void *context)
{
	struct camera_ak7314_command command;

	return camera_ak7314_command_for_mode(CAMERA_AK7314_MODE_STANDBY, &command) &&
	       camera_ak7314_send(&command, write, delay, context);
}

#endif
