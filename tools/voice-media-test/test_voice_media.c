#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../../drivers/audio/hakios.q6voice.h"

static uint16_t
read16(const uint8_t *p)
{
	return (uint16_t)(p[0] | (uint16_t)p[1] << 8);
}

static uint32_t
read32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

int
main(void)
{
	uint8_t payload[64];
	size_t length;

	assert(HAKIOS_Q6VOICE_SERVICE_MVM == 9 && HAKIOS_Q6VOICE_SERVICE_CVS == 10 &&
	    HAKIOS_Q6VOICE_SERVICE_CVP == 11 && HAKIOS_Q6VOICE_VOLTE_INDEX == 2);
	assert(HAKIOS_Q6VOICE_PORT_WSA_RX0 == 0xb000 && HAKIOS_Q6VOICE_PORT_RX_CODEC_RX0 == 0xb030 &&
	    HAKIOS_Q6VOICE_PORT_TX_CODEC_TX3 == 0xb037);
	assert(HAKIOS_Q6VOICE_TOPOLOGY_NONE == 0x10f70 && HAKIOS_Q6VOICE_TOPOLOGY_RX_DEFAULT == 0x10f77);
	length = hakios_q6voice_session_name(payload, sizeof(payload), "default volte voice");
	assert(length == 20 && memcmp(payload, "default volte voice", 19) == 0 && payload[19] == 0);
	assert(hakios_q6voice_session_name(payload, 19, "voice") == 0);
	assert(hakios_q6voice_session_name(payload, sizeof(payload), "1234567890123456789extra") == 20);
	assert(memcmp(payload, "1234567890123456789", 19) == 0 && payload[19] == 0);

	assert(hakios_q6voice_dual_control(payload, sizeof(payload)) == 1 && payload[0] == 1);
	assert(hakios_q6voice_dual_control(payload, 0) == 0);

	length = hakios_q6voice_cvp_create(payload, sizeof(payload), 0xb037, 0x12345678, 0x9001, 0x90abcdef,
	    HAKIOS_Q6VOICE_PROFILE_NONE, HAKIOS_Q6VOICE_MODE_EC_INTERNAL, HAKIOS_Q6VOICE_PORT_NONE,
	    "default volte voice");
	assert(length == 44);
	assert(read16(payload) == HAKIOS_Q6VOICE_DIRECTION_RX_TX && read16(payload + 2) == 0xb037);
	assert(read32(payload + 4) == 0x12345678 && read16(payload + 8) == 0x9001);
	assert(read32(payload + 10) == 0x90abcdef && read32(payload + 14) == HAKIOS_Q6VOICE_PROFILE_NONE);
	assert(read32(payload + 18) == HAKIOS_Q6VOICE_MODE_EC_INTERNAL);
	assert(read16(payload + 22) == HAKIOS_Q6VOICE_PORT_NONE);
	assert(memcmp(payload + 24, "default volte voice", 19) == 0 && payload[43] == 0);
	assert(hakios_q6voice_cvp_create(payload, 43, 0, 0, 0, 0, 0, 0, 0, "voice") == 0);

	length = hakios_q6voice_cvp_set_device(payload, sizeof(payload), 0xb037, 0x11111111, 0x9001, 0x22222222,
	    HAKIOS_Q6VOICE_MODE_EC_EXTERNAL, 0x9002);
	assert(length == 18 && read16(payload) == 0xb037 && read32(payload + 2) == 0x11111111);
	assert(read16(payload + 6) == 0x9001 && read32(payload + 8) == 0x22222222);
	assert(read32(payload + 12) == HAKIOS_Q6VOICE_MODE_EC_EXTERNAL && read16(payload + 16) == 0x9002);
	assert(hakios_q6voice_cvp_set_device(payload, 17, 0, 0, 0, 0, 0, 0) == 0);

	assert(hakios_q6voice_attach_vocproc(payload, sizeof(payload), 0x1234) == 2 && read16(payload) == 0x1234);
	assert(hakios_q6voice_attach_vocproc(payload, 1, 1) == 0);
	length = hakios_q6voice_register_device(payload, sizeof(payload), 0x89abcdef, 0x01234567, 0x40000000, 4096);
	assert(length == 16 && read32(payload) == 0x89abcdef && read32(payload + 4) == 0x01234567);
	assert(read32(payload + 8) == 0x40000000 && read32(payload + 12) == 4096);
	assert(hakios_q6voice_register_device(payload, 15, 0, 0, 0, 0) == 0);

	puts("voice-media-test: q6voice MVM/CVS/CVP constants, passive names, CVP create/set-device, attach and calibration payloads verified");
	return 0;
}
