#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../../drivers/modem/hakios.pdc.h"

static size_t
tlv(uint8_t *packet, size_t at, uint8_t type, const void *data, uint16_t length)
{
	return hakios_pdc_tlv(packet, at, 256, type, data, length);
}

int
main(void)
{
	uint8_t packet[128], reply[128];
	struct hakios_pdc_result result;
	size_t length, at;
	uint8_t token_bytes[4] = { 0x78, 0x56, 0x34, 0x12 };
	uint8_t active[5] = { 4, 1, 2, 3, 4 };
	const char description[] = "CMCC Commercial Volte_OpenMkt";
	uint8_t desc[1 + sizeof(description) - 1];
	uint8_t total[4] = { 0x40, 0x42, 0x0f, 0 };
	uint8_t version[4] = { 0x34, 0x12, 0, 0 };

	length = hakios_pdc_selected_request(packet, sizeof(packet), 0x1234, 0x12345678);
	assert(length == 21 && hakios_pdc_le16(packet + 3) == HAKIOS_PDC_GET_SELECTED);
	assert(packet[7] == 1 && packet[8] == 4 && hakios_pdc_le32(packet + 10) == 1);
	assert(packet[14] == 0x10 && hakios_pdc_le32(packet + 17) == 0x12345678);
	length = hakios_pdc_info_request(packet, sizeof(packet), 0x1235, 0x12345678, active + 1, 4);
	assert(length == 26 && hakios_pdc_le16(packet + 3) == HAKIOS_PDC_GET_INFO);
	assert(packet[7] == 1 && packet[8] == 9 && packet[14] == 4);
	assert(memcmp(packet + 15, active + 1, 4) == 0);
	assert(hakios_pdc_info_request(packet, sizeof(packet), 1, 1, NULL, 0) == 0);

	memset(reply, 0, sizeof(reply));
	reply[0] = 4;
	hakios_pdc_put16(reply + 1, 0x1234);
	hakios_pdc_put16(reply + 3, HAKIOS_PDC_GET_SELECTED);
	at = 7;
	at = tlv(reply, at, 0x10, token_bytes, 4);
	at = tlv(reply, at, 0x11, active, sizeof(active));
	hakios_pdc_put16(reply + 5, (uint16_t)(at - 7));
	assert(hakios_pdc_parse_response(reply, at, &result));
	assert(result.indication && result.token == 0x12345678 && result.has_active);
	assert(result.active_size == 4 && memcmp(result.active, active + 1, 4) == 0);

	memset(reply, 0, sizeof(reply));
	reply[0] = 4;
	hakios_pdc_put16(reply + 1, 0x1235);
	hakios_pdc_put16(reply + 3, HAKIOS_PDC_GET_INFO);
	desc[0] = sizeof(description) - 1;
	memcpy(desc + 1, description, sizeof(description) - 1);
	at = 7;
	at = tlv(reply, at, 0x10, token_bytes, 4);
	at = tlv(reply, at, 0x11, total, 4);
	at = tlv(reply, at, 0x12, desc, sizeof(desc));
	at = tlv(reply, at, 0x13, version, 4);
	hakios_pdc_put16(reply + 5, (uint16_t)(at - 7));
	assert(hakios_pdc_parse_response(reply, at, &result));
	assert(result.has_description && strcmp(result.description, description) == 0);
	assert(result.total_size == 0x000f4240 && result.version == 0x1234);
	reply[5] = 0xff;
	assert(!hakios_pdc_parse_response(reply, at, &result));
	puts("pdc-test: selected-config request, active ID, config-info request and bounded description parsing verified");
	return 0;
}
