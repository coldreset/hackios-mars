#include <assert.h>
#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../drivers/bluetooth/hakios.bt_firmware.h"

static unsigned packets, wakes;

static int
packet(void *context, const uint8_t *bytes, size_t size)
{
	unsigned *expected = context;

	assert(*expected < 4 && size == 4 && bytes[0] == 4 && bytes[1] == 0x0e && bytes[2] == 1);
	(*expected)++;
	packets++;
	return 0;
}

static int
ibs(void *context, uint8_t byte)
{
	(void)context;
	assert(byte == HAKIOS_BT_IBS_WAKE);
	wakes++;
	return 0;
}

static void
put32(uint8_t *p, uint32_t value)
{
	for (unsigned i = 0; i < 4; i++) {
		p[i] = (uint8_t)(value >> (i * 8));
	}
}

static size_t
tag(uint8_t *p, unsigned id, unsigned length, uint8_t value)
{
	memset(p, 0, 12 + length);
	p[0] = (uint8_t)id;
	p[2] = (uint8_t)length;
	memset(p + 12, value, length);
	return 12 + length;
}

static uint8_t *
read_file(const char *path, size_t *size)
{
	FILE *file = fopen(path, "rb");
	long length;
	uint8_t *data;

	assert(file != NULL);
	assert(fseek(file, 0, SEEK_END) == 0);
	length = ftell(file);
	assert(length > 0);
	rewind(file);
	data = malloc((size_t)length);
	assert(data != NULL);
	assert(fread(data, 1, (size_t)length, file) == (size_t)length);
	assert(fclose(file) == 0);
	*size = (size_t)length;
	return data;
}

int
main(int argc, char **argv)
{
	struct hakios_bt_parser parser;
	unsigned delivered = 0;
	const uint8_t event[] = { 4, 0x0e, 1, 0 };
	const uint8_t fragmented[] = { HAKIOS_BT_IBS_WAKE, 4, 0x0e, 1, 0, 4, 0x0e, 1, 0 };
	const uint8_t version_packet[21] = {
		4, 0x0e, 18, 0, 0, 0xfc, 0, 0x19, 12,
		0x13, 0, 0, 0, 0x2a, 0x42, 0, 1, 0x10, 0x01, 0x0c, 0x40,
	};
	const uint8_t board_packet[11] = { 4, 0x0e, 8, 0, 0, 0xfc, 0, 0x23, 2, 0x12, 0x34 };
	const uint8_t address_packet[13] = { 4, 0x0e, 10, 0, 9, 0x10, 0, 1, 2, 3, 4, 5, 2 };
	struct hakios_bt_version version;
	unsigned board;
	uint8_t address[6];
	uint8_t patch[64] = { 0 }, nvm[256] = { 0 }, original[256];
	struct hakios_bt_patch patch_info;
	size_t end = 4;

	hakios_bt_parser_init(&parser, HAKIOS_BT_FROM_CONTROLLER, 1);
	assert(hakios_bt_parse(&parser, event, sizeof(event), packet, ibs, &delivered) == HAKIOS_BT_PARSE_OK);
	assert(delivered == 1 && packets == 1 && parser.used == 0);
	assert(hakios_bt_parse(&parser, fragmented, 3, packet, ibs, &delivered) == HAKIOS_BT_PARSE_OK);
	assert(wakes == 1 && delivered == 1 && parser.used == 2);
	assert(hakios_bt_parse(&parser, fragmented + 3, sizeof(fragmented) - 3, packet, ibs, &delivered) == HAKIOS_BT_PARSE_OK);
	assert(delivered == 3 && packets == 3 && parser.used == 0);
	hakios_bt_parser_init(&parser, HAKIOS_BT_FROM_CONTROLLER, 0);
	assert(hakios_bt_parse(&parser, (const uint8_t *)"\x06", 1, packet, ibs, &delivered) == HAKIOS_BT_PARSE_TYPE);
	assert(hakios_bt_parse(&parser, event, sizeof(event), packet, ibs, &delivered) == HAKIOS_BT_PARSE_TYPE);
	hakios_bt_parser_init(&parser, HAKIOS_BT_FROM_CONTROLLER, 0);
	assert(hakios_bt_parse(&parser, (const uint8_t *)"\x02\x00\x00\xff\xff", 5, packet, ibs, &delivered) == HAKIOS_BT_PARSE_LENGTH);

	assert(hakios_bt_read_version(version_packet, sizeof(version_packet), &version));
	assert(version.product == 0x13 && version.rom == 0x100 && version.patch == 0x422a && version.soc == 0x400c0110);
	assert(hakios_bt_firmware_family(version.product, version.rom) == 10);
	assert(hakios_bt_firmware_family(0x13, 0x201) == 21);
	assert(hakios_bt_firmware_family(0x13, 0x999) == 0);
	assert(hakios_bt_read_board(board_packet, sizeof(board_packet), &board) && board == 0x1234);
	assert(hakios_bt_read_address(address_packet, sizeof(address_packet), address));
	assert(memcmp(address, (const uint8_t[]){ 1, 2, 3, 4, 5, 2 }, 6) == 0);
	{
		uint8_t le_host[6] = { 1, 0x6d, 0x0c, 2, 1, 1 };
		uint8_t le_original[6], le_corrected[6];

		memcpy(le_original, le_host, sizeof(le_host));
		assert(hakios_bt_legacy_le_host(le_host, sizeof(le_host), le_corrected));
		assert(memcmp(le_host, le_original, sizeof(le_host)) == 0);
		assert(le_corrected[4] == 1 && le_corrected[5] == 0);
		le_host[4] = 0;
		assert(hakios_bt_legacy_le_host(le_host, sizeof(le_host), le_corrected));
		assert(le_corrected[4] == 0 && le_corrected[5] == 0);
		le_host[4] = 2;
		assert(!hakios_bt_legacy_le_host(le_host, sizeof(le_host), le_corrected));
		le_host[4] = 1;
		le_host[5] = 0;
		assert(!hakios_bt_legacy_le_host(le_host, sizeof(le_host), le_corrected));
		le_host[5] = 1;
		le_host[1] = 0x6c;
		assert(!hakios_bt_legacy_le_host(le_host, sizeof(le_host), le_corrected));
		assert(!hakios_bt_legacy_le_host(le_host, sizeof(le_host) - 1, le_corrected));
	}

	put32(patch, ((sizeof(patch) - 4) << 8) | 1);
	patch[14] = 3;
	patch[16] = 0x13;
	patch[19] = 1;
	patch[20] = 7;
	assert(hakios_bt_patch_info(patch, sizeof(patch), &patch_info));
	assert(patch_info.product == 0x13 && patch_info.rom == 0x100 && patch_info.patch == 7 && patch_info.mode == 3);
	for (size_t i = 0; i < sizeof(patch); i++) {
		assert(!hakios_bt_patch_info(patch, i, &patch_info));
	}
	patch[14] = 2;
	assert(!hakios_bt_patch_info(patch, sizeof(patch), &patch_info));
	patch[14] = 0;
	assert(hakios_bt_patch_info(patch, sizeof(patch), &patch_info));

	end += tag(nvm + end, 2, 6, 0x22);
	end += tag(nvm + end, 17, 3, 0xff);
	end += tag(nvm + end, 27, 1, 0xff);
	end += tag(nvm + end, 99, 16, 0xa5);
	put32(nvm, ((end - 4) << 8) | 2);
	assert(hakios_bt_nvm_validate(nvm, end));
	memcpy(original, nvm, sizeof(nvm));
	{
		const uint8_t valid[6] = { 1, 2, 3, 4, 5, 2 };
		const uint8_t zero[6] = { 0 };
		const uint8_t multicast[6] = { 1, 2, 3, 4, 5, 1 };

		assert(!hakios_bt_nvm_prepare(nvm, end, zero));
		assert(!hakios_bt_nvm_prepare(nvm, end, multicast));
		assert(memcmp(original, nvm, end) == 0);
		assert(hakios_bt_nvm_prepare(nvm, end, valid));
		memcpy(original + 16, valid, 6);
		original[34] = 0x7f;
		original[35] = 0;
		original[49] = 0xfe;
		assert(memcmp(nvm, original, end) == 0);
	}
	for (size_t i = 0; i < end; i++) {
		assert(!hakios_bt_nvm_validate(nvm, i));
	}
	nvm[6] = 0xff;
	assert(!hakios_bt_nvm_validate(nvm, end));
	memcpy(nvm, original, end);
	nvm[4 + 18] = 2;
	assert(!hakios_bt_nvm_validate(nvm, end));

	if (argc == 2) {
		char path[1024];
		const char *names[] = { "hpbtfw10.tlv", "hpbtfw21.tlv", "hpnv10.bin", "hpnv21.bin" };
		const unsigned families[] = { 10, 21, 0, 0 };

		for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
			size_t size;
			uint8_t *data;

			assert(snprintf(path, sizeof(path), "%s/%s", argv[1], names[i]) < (int)sizeof(path));
			data = read_file(path, &size);
			if (families[i] != 0) {
				assert(hakios_bt_patch_info(data, size, &patch_info));
				assert(hakios_bt_firmware_family(patch_info.product, patch_info.rom) == families[i]);
			} else {
				assert(hakios_bt_nvm_validate(data, size));
				assert(hakios_bt_nvm_address(data, size, address));
				assert(hakios_bt_address_valid(address));
			}
			free(data);
		}
		{
			DIR *directory = opendir(argv[1]);
			struct dirent *entry;
			unsigned nvm_files = 0, patch_files = 0;

			assert(directory != NULL);
			while ((entry = readdir(directory)) != NULL) {
				size_t size;
				uint8_t *data;

				if (strncmp(entry->d_name, "hpnv", 4) != 0 && strncmp(entry->d_name, "hpbtfw", 6) != 0) {
					continue;
				}
				assert(snprintf(path, sizeof(path), "%s/%s", argv[1], entry->d_name) < (int)sizeof(path));
				data = read_file(path, &size);
				if (strncmp(entry->d_name, "hpnv", 4) == 0) {
					assert(hakios_bt_nvm_validate(data, size));
					nvm_files++;
				} else {
					assert(hakios_bt_patch_info(data, size, &patch_info));
					patch_files++;
				}
				free(data);
			}
			assert(closedir(directory) == 0);
			assert(nvm_files != 0 && patch_files != 0);
		}
		assert(snprintf(path, sizeof(path), "%s/bt-address", argv[1]) < (int)sizeof(path));
		{
			FILE *file = fopen(path, "rb");

			if (file != NULL) {
				size_t size;
				uint8_t *data;

				assert(fclose(file) == 0);
				data = read_file(path, &size);
				assert(size == 6 && hakios_bt_address_valid(data));
				free(data);
			}
		}
	}
	puts("bt-test: H4 framing, IBS boundaries, version/board/address parsing, legacy LE-host bounds, firmware selection and NVM bounds verified");
	return 0;
}
