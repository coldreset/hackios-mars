#ifndef HAKIOS_BT_PROTOCOL_H
#define HAKIOS_BT_PROTOCOL_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define HAKIOS_BT_MAX_PACKET 4101u
#define HAKIOS_BT_IBS_WAKE 0xfdu
#define HAKIOS_BT_IBS_ACK 0xfcu
#define HAKIOS_BT_IBS_SLEEP 0xfeu
#define HAKIOS_BT_TYPE(type) (1u << (type))
#define HAKIOS_BT_FROM_CONTROLLER (HAKIOS_BT_TYPE(2) | HAKIOS_BT_TYPE(3) | HAKIOS_BT_TYPE(4) | HAKIOS_BT_TYPE(5))
#define HAKIOS_BT_FROM_HOST (HAKIOS_BT_TYPE(1) | HAKIOS_BT_TYPE(2) | HAKIOS_BT_TYPE(3) | HAKIOS_BT_TYPE(5))

enum hakios_bt_parse_error {
	HAKIOS_BT_PARSE_OK,
	HAKIOS_BT_PARSE_TYPE,
	HAKIOS_BT_PARSE_LENGTH,
	HAKIOS_BT_PARSE_DELIVERY,
};

struct hakios_bt_parser {
	uint8_t packet[HAKIOS_BT_MAX_PACKET];
	size_t used, expected;
	unsigned allowed, ibs;
	enum hakios_bt_parse_error error;
};

typedef int (*hakios_bt_packet_fn)(void *, const uint8_t *, size_t);
typedef int (*hakios_bt_ibs_fn)(void *, uint8_t);

static inline uint16_t
hakios_bt_le16(const uint8_t *p)
{
	return (uint16_t)(p[0] | (uint16_t)p[1] << 8);
}

static inline uint32_t
hakios_bt_le32(const uint8_t *p)
{
	return hakios_bt_le16(p) | (uint32_t)hakios_bt_le16(p + 2) << 16;
}

static inline int
hakios_bt_legacy_le_host(const uint8_t *packet, size_t size, uint8_t corrected[6])
{
	if (size != 6 || packet[0] != 1 || hakios_bt_le16(packet + 1) != 0x0c6d ||
	    packet[3] != 2 || packet[4] > 1 || packet[5] != 1) {
		return 0;
	}
	for (size_t i = 0; i < size; i++) {
		corrected[i] = packet[i];
	}
	corrected[5] = 0;
	return 1;
}

static inline void
hakios_bt_parser_init(struct hakios_bt_parser *parser, unsigned allowed, unsigned ibs)
{
	parser->used = parser->expected = 0;
	parser->allowed = allowed;
	parser->ibs = ibs;
	parser->error = HAKIOS_BT_PARSE_OK;
}

static inline size_t
hakios_bt_header_size(uint8_t type)
{
	switch (type) {
	case 1: case 3: return 4;
	case 2: case 5: return 5;
	case 4: return 3;
	default: return 0;
	}
}

static inline size_t
hakios_bt_payload_size(const uint8_t *packet)
{
	switch (packet[0]) {
	case 1: case 3: return packet[3];
	case 2: return (size_t)packet[3] | (size_t)packet[4] << 8;
	case 4: return packet[2];
	case 5: return ((size_t)packet[3] | (size_t)packet[4] << 8) & 0x3fffu;
	default: return 0;
	}
}

static inline enum hakios_bt_parse_error
hakios_bt_parse(struct hakios_bt_parser *parser, const uint8_t *bytes, size_t size,
    hakios_bt_packet_fn packet, hakios_bt_ibs_fn ibs, void *context)
{
	if (parser->error != HAKIOS_BT_PARSE_OK) {
		return parser->error;
	}
	for (size_t i = 0; i < size; i++) {
		uint8_t byte = bytes[i];

		if (parser->used == 0) {
			if (parser->ibs && (byte == HAKIOS_BT_IBS_WAKE || byte == HAKIOS_BT_IBS_ACK || byte == HAKIOS_BT_IBS_SLEEP)) {
				if (ibs == NULL || ibs(context, byte) != 0) {
					return parser->error = HAKIOS_BT_PARSE_DELIVERY;
				}
				continue;
			}
			parser->expected = hakios_bt_header_size(byte);
			if (parser->expected == 0 || (parser->allowed & HAKIOS_BT_TYPE(byte)) == 0) {
				return parser->error = HAKIOS_BT_PARSE_TYPE;
			}
		}
		if (parser->used >= sizeof(parser->packet)) {
			return parser->error = HAKIOS_BT_PARSE_LENGTH;
		}
		parser->packet[parser->used++] = byte;
		if (parser->used == hakios_bt_header_size(parser->packet[0])) {
			size_t payload = hakios_bt_payload_size(parser->packet);

			if (payload > sizeof(parser->packet) - parser->used) {
				return parser->error = HAKIOS_BT_PARSE_LENGTH;
			}
			parser->expected = parser->used + payload;
		}
		if (parser->used == parser->expected) {
			if (packet == NULL || packet(context, parser->packet, parser->used) != 0) {
				return parser->error = HAKIOS_BT_PARSE_DELIVERY;
			}
			parser->used = parser->expected = 0;
		}
	}
	return HAKIOS_BT_PARSE_OK;
}

struct hakios_bt_version {
	uint32_t product, soc;
	uint16_t rom, patch;
};

static inline int
hakios_bt_read_version(const uint8_t *packet, size_t size, struct hakios_bt_version *version)
{
	const uint8_t *value = NULL;

	if (packet == NULL || version == NULL || size < 3 || packet[0] != 4 || size != (size_t)packet[2] + 3) {
		return 0;
	}
	if (size == 17 && packet[1] == 0xff && packet[3] == 0 && packet[4] == 2) {
		value = packet + 5;
	}
	if (size == 21 && packet[1] == 0x0e && hakios_bt_le16(packet + 4) == 0xfc00 &&
	    packet[6] == 0 && packet[7] == 0x19 && packet[8] == 12) {
		value = packet + 9;
	}
	if (value == NULL || hakios_bt_le16(value + 6) == 0 || hakios_bt_le32(value + 8) == 0) {
		return 0;
	}
	version->product = hakios_bt_le32(value);
	version->patch = hakios_bt_le16(value + 4);
	version->rom = hakios_bt_le16(value + 6);
	version->soc = hakios_bt_le32(value + 8);
	return 1;
}

static inline int
hakios_bt_command_complete(const uint8_t *packet, size_t size, unsigned *opcode, unsigned *subtype)
{
	if (packet == NULL || opcode == NULL || size < 7 || packet[0] != 4 || packet[1] != 0x0e ||
	    size != (size_t)packet[2] + 3) {
		return 0;
	}
	*opcode = hakios_bt_le16(packet + 4);
	if (subtype != NULL) {
		*subtype = size > 7 ? packet[7] : 256u;
	}
	return 1;
}

static inline int
hakios_bt_read_board(const uint8_t *packet, size_t size, unsigned *board)
{
	unsigned opcode, subtype;

	if (board == NULL || !hakios_bt_command_complete(packet, size, &opcode, &subtype) ||
	    opcode != 0xfc00 || subtype != 0x23 || size != 11 || packet[6] != 0 || packet[8] != 2) {
		return 0;
	}
	*board = (unsigned)packet[9] << 8 | packet[10];
	return 1;
}

static inline int
hakios_bt_read_address(const uint8_t *packet, size_t size, uint8_t address[6])
{
	unsigned opcode;

	if (address == NULL || !hakios_bt_command_complete(packet, size, &opcode, NULL) ||
	    opcode != 0x1009 || size != 13 || packet[6] != 0) {
		return 0;
	}
	memcpy(address, packet + 7, 6);
	return 1;
}

#endif
