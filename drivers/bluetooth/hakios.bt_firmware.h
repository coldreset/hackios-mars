#ifndef HAKIOS_BT_FIRMWARE_H
#define HAKIOS_BT_FIRMWARE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "hakios.bt_protocol.h"

struct hakios_bt_patch {
	uint16_t product, rom, patch;
	uint8_t mode;
};

static inline unsigned
hakios_bt_firmware_family(uint16_t product, uint16_t rom)
{
	if (product != 0x13) {
		return 0;
	}
	if (rom == 0x100) {
		return 10;
	}
	if (rom == 0x201) {
		return 21;
	}
	return 0;
}

static inline int
hakios_bt_tlv_extent(const uint8_t *data, size_t size, unsigned type)
{
	return data != NULL && size >= 4 && data[0] == type && (hakios_bt_le32(data) >> 8) == size - 4;
}

static inline int
hakios_bt_patch_info(const uint8_t *data, size_t size, struct hakios_bt_patch *patch)
{
	if (patch == NULL || size < 28 || size > 2 * 1024 * 1024 || !hakios_bt_tlv_extent(data, size, 1)) {
		return 0;
	}
	if (data[14] != 0 && data[14] != 3) {
		return 0;
	}
	if (hakios_bt_le16(data + 16) == 0 || hakios_bt_le16(data + 18) == 0 || hakios_bt_le16(data + 20) == 0) {
		return 0;
	}
	patch->product = hakios_bt_le16(data + 16);
	patch->rom = hakios_bt_le16(data + 18);
	patch->patch = hakios_bt_le16(data + 20);
	patch->mode = data[14];
	return 1;
}

static inline int
hakios_bt_nvm_validate(const uint8_t *data, size_t size)
{
	if (data == NULL || size < 4 || size > 65536) {
		return 0;
	}
	if (data[0] == 4) {
		size_t offset = 4;
		unsigned nvm_children = 0;

		if (!hakios_bt_tlv_extent(data, size, 4)) {
			return 0;
		}
		while (offset < size) {
			size_t child;

			if (size - offset < 4) {
				return 0;
			}
			child = (size_t)(hakios_bt_le32(data + offset) >> 8) + 4;
			if (child > size - offset || data[offset] == 4) {
				return 0;
			}
			if (data[offset] == 2) {
				if (!hakios_bt_nvm_validate(data + offset, child)) {
					return 0;
				}
				nvm_children++;
			}
			offset += child;
		}
		return nvm_children == 1;
	}
	if (!hakios_bt_tlv_extent(data, size, 2)) {
		return 0;
	}
	{
		size_t offset = 4;
		unsigned address = 0, transport = 0, sleep = 0;

		while (offset < size) {
			unsigned tag;
			size_t length;

			if (size - offset < 12) {
				return 0;
			}
			tag = hakios_bt_le16(data + offset);
			length = hakios_bt_le16(data + offset + 2);
			if (length > size - offset - 12) {
				return 0;
			}
			if (tag == 2 && (++address != 1 || length != 6)) {
				return 0;
			}
			if (tag == 17 && (++transport != 1 || length < 3)) {
				return 0;
			}
			if (tag == 27 && (++sleep != 1 || length < 1)) {
				return 0;
			}
			offset += 12 + length;
		}
		return address == 1 && transport == 1 && sleep == 1;
	}
}

static inline int
hakios_bt_nvm_address(const uint8_t *data, size_t size, uint8_t address[6])
{
	if (address == NULL || !hakios_bt_nvm_validate(data, size)) {
		return 0;
	}
	if (data[0] == 4) {
		for (size_t offset = 4; offset < size;) {
			size_t child = (size_t)(hakios_bt_le32(data + offset) >> 8) + 4;

			if (data[offset] == 2) {
				memcpy(address, data + offset + 12, 6);
				return 1;
			}
			offset += child;
		}
		return 0;
	}
	for (size_t offset = 4; offset < size;) {
		unsigned tag = hakios_bt_le16(data + offset);
		size_t length = hakios_bt_le16(data + offset + 2);

		if (tag == 2) {
			memcpy(address, data + offset + 12, 6);
			return 1;
		}
		offset += 12 + length;
	}
	return 0;
}

static inline int
hakios_bt_address_valid(const uint8_t address[6])
{
	unsigned nonzero = 0, not_ff = 0;

	if (address == NULL) {
		return 0;
	}
	for (unsigned i = 0; i < 6; i++) {
		nonzero |= address[i];
		not_ff |= address[i] ^ 0xffu;
	}
	return nonzero != 0 && not_ff != 0 && (address[5] & 1u) == 0;
}

static inline int
hakios_bt_nvm_prepare_baud(uint8_t *data, size_t size, const uint8_t address[6], uint8_t baud_code)
{
	if (address == NULL || !hakios_bt_address_valid(address) || !hakios_bt_nvm_validate(data, size)) {
		return 0;
	}
	if (data[0] == 4) {
		for (size_t offset = 4; offset < size;) {
			size_t child = (size_t)(hakios_bt_le32(data + offset) >> 8) + 4;

			if (data[offset] == 2) {
				return hakios_bt_nvm_prepare_baud(data + offset, child, address, baud_code);
			}
			offset += child;
		}
		return 0;
	}
	for (size_t offset = 4; offset < size;) {
		unsigned tag = hakios_bt_le16(data + offset);
		size_t length = hakios_bt_le16(data + offset + 2);
		uint8_t *value = data + offset + 12;

		if (tag == 2) {
			memcpy(value, address, 6);
		}
		if (tag == 17) {
			value[0] &= ~0x80u;
			value[1] = baud_code;
		}
		if (tag == 27) {
			value[0] &= ~1u;
		}
		offset += 12 + length;
	}
	return 1;
}

static inline int
hakios_bt_nvm_prepare(uint8_t *data, size_t size, const uint8_t address[6])
{
	return hakios_bt_nvm_prepare_baud(data, size, address, 0);
}

#endif
