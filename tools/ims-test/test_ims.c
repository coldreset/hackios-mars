#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../../drivers/modem/hakios.ims.h"

static size_t
tlv(uint8_t *packet, size_t at, uint8_t type, const void *data, uint16_t length)
{
	return hakios_ims_tlv(packet, at, 512, type, data, length);
}

int
main(void)
{
	uint8_t packet[128];
	struct hakios_ims_response response;
	size_t length;

	length = hakios_ims_bind_request(packet, sizeof(packet), 0x1234);
	assert(length == 22 && packet[0] == 0 && hakios_ims_le16(packet + 1) == 0x1234);
	assert(hakios_ims_le16(packet + 3) == HAKIOS_WDS_BIND_MUX && hakios_ims_le16(packet + 5) == 15);
	assert(packet[7] == 0x10 && packet[8] == 8 && packet[10] == 4 && packet[14] == 1);
	assert(packet[18] == 0x11 && packet[19] == 1 && packet[21] == HAKIOS_IMS_MUX);
	assert(hakios_ims_bind_request(packet, 6, 1) == 0);

	length = hakios_ims_family_request(packet, sizeof(packet), 1, 6);
	assert(length == 11 && packet[7] == 1 && packet[8] == 1 && packet[10] == 6);
	length = hakios_ims_start_request(packet, sizeof(packet), 2, 2);
	assert(length == 11 && packet[7] == 0x31 && packet[8] == 1 && packet[10] == 2);
	assert(hakios_ims_le16(packet + 5) == 4);
	length = hakios_ims_start_request(packet, sizeof(packet), 2, 4);
	assert(length == 11 && packet[10] == 4);
	length = hakios_ims_settings_request(packet, sizeof(packet), 3);
	assert(length == 14 && packet[7] == 0x10 && packet[8] == 4);
	assert(hakios_ims_le32(packet + 10) == HAKIOS_IMS_SETTINGS_MASK);
	length = hakios_ims_stop_request(packet, sizeof(packet), 4, 0x89abcdef);
	assert(length == 14 && hakios_ims_le32(packet + 10) == 0x89abcdef);
	length = hakios_ims_abort_request(packet, sizeof(packet), 5, 0x3456);
	assert(length == 12 && hakios_ims_le16(packet + 3) == HAKIOS_WDS_ABORT);
	assert(hakios_ims_le16(packet + 10) == 0x3456);

	{
		uint8_t reply[64] = { 2, 0x34, 0x12, 0x2d, 0, 0, 0 };
		uint8_t result[4] = { 0, 0, 0, 0 };
		uint8_t handle[4] = { 0x78, 0x56, 0x34, 0x12 };
		uint8_t ip[4] = { 10, 0, 0, 2 };
		uint8_t pcscf[6] = { 1, 1, 1, 1, 1, 1 };
		uint8_t family = 8;
		size_t at = 7;

		at = tlv(reply, at, 2, result, 4);
		at = tlv(reply, at, 1, handle, 4);
		at = tlv(reply, at, 0x1e, ip, 4);
		at = tlv(reply, at, 0x23, pcscf, sizeof(pcscf));
		at = tlv(reply, at, 0x2b, &family, 1);
		hakios_ims_put16(reply + 5, (uint16_t)(at - 7));
		assert(hakios_ims_parse_response(reply, at, &response));
		assert(response.message == 0x2d && response.transaction == 0x1234);
		assert(response.result == 0 && response.error == 0 && response.handle == 0x12345678);
		assert(response.ipv4 == 0x0200000a && response.family == 8 && response.has_pcscf);
		assert(strcmp(response.pcscf, "1.1.1.1") == 0);
		reply[5] = 0xff;
		assert(!hakios_ims_parse_response(reply, at, &response));
	}
	{
		uint8_t reply[32] = { 2, 0, 0, 0x2d, 0, 7, 0, 0x23, 4, 0, 1, 0, 0 };
		struct hakios_ims_response parsed;

		assert(!hakios_ims_parse_response(reply, sizeof(reply), &parsed));
	}
	{
		uint8_t reply[40] = { 2, 0, 0, 0x2d, 0, 0, 0 };
		uint8_t pcscf[5] = { 1, 0, 0, 0, 0 };
		uint8_t ipv6[17] = { 0x20, 0x01, 0x0d, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 64 };
		char text[64];
		size_t at = 7;

		at = tlv(reply, at, 0x23, pcscf, sizeof(pcscf));
		at = tlv(reply, at, 0x25, ipv6, sizeof(ipv6));
		hakios_ims_put16(reply + 5, (uint16_t)(at - 7));
		assert(hakios_ims_parse_response(reply, at, &response));
		assert(!response.has_pcscf && response.ipv6);
		hakios_ims_ip6_string(text, sizeof(text), response.ipv6_address);
		assert(strcmp(text, "2001:db8:0:0:0:0:0:1") == 0);
	}
	puts("ims-test: WDS mux bind, optional family, profile-only start, settings mask, abort/stop and bounded P-CSCF parsing verified");
	return 0;
}
