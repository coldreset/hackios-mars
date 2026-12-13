#ifndef HAKIOS_PDC_PROTOCOL_H
#define HAKIOS_PDC_PROTOCOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define HAKIOS_PDC_GET_SELECTED 0x0022u
#define HAKIOS_PDC_GET_INFO 0x0028u
#define HAKIOS_PDC_SOFTWARE_CONFIG 1u

struct hakios_pdc_result {
	uint16_t message, transaction, result;
	uint32_t token, total_size, version;
	bool indication, has_active, has_description;
	uint8_t active[64];
	unsigned active_size;
	char description[128];
};

static inline uint16_t
hakios_pdc_le16(const uint8_t *p)
{
	return (uint16_t)(p[0] | (uint16_t)p[1] << 8);
}

static inline uint32_t
hakios_pdc_le32(const uint8_t *p)
{
	return hakios_pdc_le16(p) | (uint32_t)hakios_pdc_le16(p + 2) << 16;
}

static inline void
hakios_pdc_put16(uint8_t *p, uint16_t value)
{
	p[0] = (uint8_t)value;
	p[1] = (uint8_t)(value >> 8);
}

static inline void
hakios_pdc_put32(uint8_t *p, uint32_t value)
{
	hakios_pdc_put16(p, (uint16_t)value);
	hakios_pdc_put16(p + 2, (uint16_t)(value >> 16));
}

static inline size_t
hakios_pdc_tlv(uint8_t *packet, size_t at, size_t capacity, uint8_t type, const void *data, uint16_t length)
{
	if (packet == NULL || at > capacity || capacity - at < 3 + (size_t)length || (length != 0 && data == NULL)) {
		return 0;
	}
	packet[at++] = type;
	hakios_pdc_put16(packet + at, length);
	at += 2;
	if (length != 0) {
		memcpy(packet + at, data, length);
	}
	return at + length;
}

static inline size_t
hakios_pdc_header(uint8_t *packet, size_t capacity, uint16_t transaction, uint16_t message)
{
	if (packet == NULL || capacity < 7) {
		return 0;
	}
	memset(packet, 0, 7);
	hakios_pdc_put16(packet + 1, transaction);
	hakios_pdc_put16(packet + 3, message);
	return 7;
}

static inline size_t
hakios_pdc_finish(uint8_t *packet, size_t at, size_t capacity)
{
	if (packet == NULL || at < 7 || at > capacity || at - 7 > UINT16_MAX) {
		return 0;
	}
	hakios_pdc_put16(packet + 5, (uint16_t)(at - 7));
	return at;
}

static inline size_t
hakios_pdc_selected_request(uint8_t *packet, size_t capacity, uint16_t transaction, uint32_t token)
{
	uint8_t type[4];
	size_t at = hakios_pdc_header(packet, capacity, transaction, HAKIOS_PDC_GET_SELECTED);

	hakios_pdc_put32(type, HAKIOS_PDC_SOFTWARE_CONFIG);
	if (at == 0 || (at = hakios_pdc_tlv(packet, at, capacity, 0x01, type, sizeof(type))) == 0 ||
	    (at = hakios_pdc_tlv(packet, at, capacity, 0x10, &token, sizeof(token))) == 0) {
		return 0;
	}
	return hakios_pdc_finish(packet, at, capacity);
}

static inline size_t
hakios_pdc_info_request(uint8_t *packet, size_t capacity, uint16_t transaction, uint32_t token,
    const uint8_t *id, unsigned id_size)
{
	uint8_t type_and_id[1 + sizeof(uint32_t) + 1 + 64];
	size_t at = hakios_pdc_header(packet, capacity, transaction, HAKIOS_PDC_GET_INFO);

	if (id == NULL || id_size == 0 || id_size > 64) {
		return 0;
	}
	hakios_pdc_put32(type_and_id, HAKIOS_PDC_SOFTWARE_CONFIG);
	type_and_id[4] = (uint8_t)id_size;
	memcpy(type_and_id + 5, id, id_size);
	if (at == 0 || (at = hakios_pdc_tlv(packet, at, capacity, 0x01, type_and_id, (uint16_t)(5 + id_size))) == 0 ||
	    (at = hakios_pdc_tlv(packet, at, capacity, 0x10, &token, sizeof(token))) == 0) {
		return 0;
	}
	return hakios_pdc_finish(packet, at, capacity);
}

static inline int
hakios_pdc_parse_response(const uint8_t *packet, size_t length, struct hakios_pdc_result *result)
{
	size_t at, end;
	uint16_t tlvs;

	if (packet == NULL || result == NULL || length < 7 || (packet[0] != 2 && packet[0] != 4)) {
		return 0;
	}
	memset(result, 0, sizeof(*result));
	result->message = hakios_pdc_le16(packet + 3);
	result->transaction = hakios_pdc_le16(packet + 1);
	result->indication = packet[0] == 4;
	result->result = UINT16_MAX;
	tlvs = hakios_pdc_le16(packet + 5);
	if (tlvs > length - 7) {
		return 0;
	}
	at = 7;
	end = at + tlvs;
	while (at + 3 <= end) {
		uint8_t type = packet[at];
		uint16_t bytes = hakios_pdc_le16(packet + at + 1);
		const uint8_t *value = packet + at + 3;

		if (bytes > end - at - 3) {
			return 0;
		}
		if (type == 2 && bytes >= 4) {
			result->result = hakios_pdc_le16(value);
		} else if (type == 1 && bytes >= 2) {
			result->result = hakios_pdc_le16(value);
		} else if (type == 0x10 && bytes >= 4) {
			result->token = hakios_pdc_le32(value);
		} else if (type == 0x11 && result->message == HAKIOS_PDC_GET_SELECTED && bytes >= 1 &&
		    value[0] <= bytes - 1 && value[0] <= sizeof(result->active)) {
			result->active_size = value[0];
			memcpy(result->active, value + 1, result->active_size);
			result->has_active = result->active_size != 0;
		} else if (type == 0x11 && result->message == HAKIOS_PDC_GET_INFO && bytes >= 4) {
			result->total_size = hakios_pdc_le32(value);
		} else if (type == 0x12 && result->message == HAKIOS_PDC_GET_INFO && bytes >= 1 &&
		    value[0] <= bytes - 1 && value[0] < sizeof(result->description)) {
			memcpy(result->description, value + 1, value[0]);
			result->description[value[0]] = 0;
			result->has_description = result->description[0] != 0;
		} else if (type == 0x13 && result->message == HAKIOS_PDC_GET_INFO && bytes >= 4) {
			result->version = hakios_pdc_le32(value);
		}
		at += 3 + bytes;
	}
	return at == end;
}

#endif
