#ifndef HAKIOS_IMS_PROTOCOL_H
#define HAKIOS_IMS_PROTOCOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define HAKIOS_IMS_MUX 2u
#define HAKIOS_IMS_BIND 0x0098u
#define HAKIOS_IMS_GET_ENABLED 0x0090u
#define HAKIOS_WDS_BIND_MUX 0x00a2u
#define HAKIOS_WDS_SET_FAMILY 0x004du
#define HAKIOS_WDS_START 0x0020u
#define HAKIOS_WDS_MODIFY_PROFILE 0x0028u
#define HAKIOS_WDS_SETTINGS 0x002du
#define HAKIOS_WDS_STOP 0x0021u
#define HAKIOS_WDS_ABORT 0x0002u
/* Get Current Settings: bit n asks for TLV 0x10+n. Request IPv4 (0x1E), P-CSCF PCO flag (0x22),
 * P-CSCF IPv4 list (0x23), P-CSCF FQDN list (0x24), IPv6 address (0x25), IP family (0x2B) and the
 * operator-reserved PCO (0x2F), which is where CT delivers the IPv6 P-CSCF container. */
#define HAKIOS_IMS_SETTINGS_MASK 0x883c4000u

struct hakios_ims_response {
	uint16_t message, transaction;
	uint32_t result, error, handle, ipv4;
	bool ipv6, has_pcscf;
	uint8_t ipv6_address[16];
	uint16_t call_end_reason, verbose_type, verbose_reason;
	uint8_t family;
	char pcscf[256];
	uint8_t pco[192];
	uint8_t pco_length;
	uint16_t extended_error;
};

static inline uint16_t
hakios_ims_le16(const uint8_t *p)
{
	return (uint16_t)(p[0] | (uint16_t)p[1] << 8);
}

static inline uint32_t
hakios_ims_le32(const uint8_t *p)
{
	return hakios_ims_le16(p) | (uint32_t)hakios_ims_le16(p + 2) << 16;
}

static inline void
hakios_ims_put16(uint8_t *p, uint16_t value)
{
	p[0] = (uint8_t)value;
	p[1] = (uint8_t)(value >> 8);
}

static inline void
hakios_ims_put32(uint8_t *p, uint32_t value)
{
	hakios_ims_put16(p, (uint16_t)value);
	hakios_ims_put16(p + 2, (uint16_t)(value >> 16));
}

static inline size_t
hakios_ims_header(uint8_t *packet, size_t capacity, uint16_t transaction, uint16_t message)
{
	if (packet == NULL || capacity < 7) {
		return 0;
	}
	memset(packet, 0, 7);
	hakios_ims_put16(packet + 1, transaction);
	hakios_ims_put16(packet + 3, message);
	return 7;
}

static inline size_t
hakios_ims_tlv(uint8_t *packet, size_t at, size_t capacity, uint8_t type, const void *data, uint16_t length)
{
	if (packet == NULL || at > capacity || capacity - at < 3 + (size_t)length || (length != 0 && data == NULL)) {
		return 0;
	}
	packet[at++] = type;
	hakios_ims_put16(packet + at, length);
	at += 2;
	if (length != 0) {
		memcpy(packet + at, data, length);
	}
	return at + length;
}

static inline size_t
hakios_ims_finish(uint8_t *packet, size_t at, size_t capacity)
{
	if (packet == NULL || at < 7 || at > capacity || at - 7 > UINT16_MAX) {
		return 0;
	}
	hakios_ims_put16(packet + 5, (uint16_t)(at - 7));
	return at;
}

static inline size_t
hakios_ims_bind_request(uint8_t *packet, size_t capacity, uint16_t transaction)
{
	size_t at = hakios_ims_header(packet, capacity, transaction, HAKIOS_WDS_BIND_MUX);
	uint8_t endpoint[8] = { 4, 0, 0, 0, 1, 0, 0, 0 };
	uint8_t mux = HAKIOS_IMS_MUX;

	if (at == 0 || (at = hakios_ims_tlv(packet, at, capacity, 0x10, endpoint, sizeof(endpoint))) == 0 ||
	    (at = hakios_ims_tlv(packet, at, capacity, 0x11, &mux, 1)) == 0) {
		return 0;
	}
	return hakios_ims_finish(packet, at, capacity);
}

static inline size_t
hakios_ims_family_request(uint8_t *packet, size_t capacity, uint16_t transaction, uint8_t family)
{
	size_t at = hakios_ims_header(packet, capacity, transaction, HAKIOS_WDS_SET_FAMILY);

	if (at == 0 || (at = hakios_ims_tlv(packet, at, capacity, 0x01, &family, 1)) == 0) {
		return 0;
	}
	return hakios_ims_finish(packet, at, capacity);
}

static inline size_t
hakios_ims_start_request(uint8_t *packet, size_t capacity, uint16_t transaction, uint8_t profile)
{
	size_t at = hakios_ims_header(packet, capacity, transaction, HAKIOS_WDS_START);

	if (at == 0 || (at = hakios_ims_tlv(packet, at, capacity, 0x31, &profile, 1)) == 0) {
		return 0;
	}
	return hakios_ims_finish(packet, at, capacity);
}

/* 3GPP profile 2 for IMS: APN ims, IPv4v6, IMCN, APN type IMS (bit 5). */
static inline size_t
hakios_ims_modify_profile_request(uint8_t *packet, size_t capacity, uint16_t transaction)
{
	uint8_t identifier[2] = { 0, 2 };              /* 3GPP profile 2 */
	uint8_t name[3] = { 'I', 'M', 'S' };
	uint8_t pdp = 3;                               /* IPv4v6 */
	uint8_t apn[3] = { 'i', 'm', 's' };
	uint8_t imcn = 1;
	uint8_t apn_type[8] = { 0x02, 0, 0, 0, 0, 0, 0, 0 };  /* QMI_WDS_APN_TYPE_MASK_IMS = 1 << 1 */
	size_t at = hakios_ims_header(packet, capacity, transaction, HAKIOS_WDS_MODIFY_PROFILE);

	if (at == 0 ||
	    (at = hakios_ims_tlv(packet, at, capacity, 0x01, identifier, sizeof(identifier))) == 0 ||
	    (at = hakios_ims_tlv(packet, at, capacity, 0x10, name, sizeof(name))) == 0 ||
	    (at = hakios_ims_tlv(packet, at, capacity, 0x11, &pdp, 1)) == 0 ||
	    (at = hakios_ims_tlv(packet, at, capacity, 0x14, apn, sizeof(apn))) == 0 ||
	    (at = hakios_ims_tlv(packet, at, capacity, 0x22, &imcn, 1)) == 0 ||
	    (at = hakios_ims_tlv(packet, at, capacity, 0xDD, apn_type, sizeof(apn_type))) == 0) {
		return 0;
	}
	return hakios_ims_finish(packet, at, capacity);
}

/* The default data path starts with an explicit APN (0x14) and IP family (0x19), no profile. */
static inline size_t
hakios_ims_start_apn_request(uint8_t *packet, size_t capacity, uint16_t transaction,
    const char *apn, uint8_t family)
{
	size_t at = hakios_ims_header(packet, capacity, transaction, HAKIOS_WDS_START);

	if (at == 0 || apn == NULL || apn[0] == 0 ||
	    (at = hakios_ims_tlv(packet, at, capacity, 0x14, apn, (uint16_t)strlen(apn))) == 0) {
		return 0;
	}
	if (family != 0 && (at = hakios_ims_tlv(packet, at, capacity, 0x19, &family, 1)) == 0) {
		return 0;
	}
	return hakios_ims_finish(packet, at, capacity);
}

static inline size_t
hakios_ims_settings_request(uint8_t *packet, size_t capacity, uint16_t transaction)
{
	uint8_t mask[4];
	size_t at = hakios_ims_header(packet, capacity, transaction, HAKIOS_WDS_SETTINGS);

	hakios_ims_put32(mask, HAKIOS_IMS_SETTINGS_MASK);
	if (at == 0 || (at = hakios_ims_tlv(packet, at, capacity, 0x10, mask, sizeof(mask))) == 0) {
		return 0;
	}
	return hakios_ims_finish(packet, at, capacity);
}

static inline size_t
hakios_ims_stop_request(uint8_t *packet, size_t capacity, uint16_t transaction, uint32_t handle)
{
	uint8_t value[4];
	size_t at = hakios_ims_header(packet, capacity, transaction, HAKIOS_WDS_STOP);

	hakios_ims_put32(value, handle);
	if (at == 0 || (at = hakios_ims_tlv(packet, at, capacity, 0x01, value, sizeof(value))) == 0) {
		return 0;
	}
	return hakios_ims_finish(packet, at, capacity);
}

static inline size_t
hakios_ims_abort_request(uint8_t *packet, size_t capacity, uint16_t transaction, uint16_t aborted_transaction)
{
	uint8_t value[2];
	size_t at = hakios_ims_header(packet, capacity, transaction, HAKIOS_WDS_ABORT);

	hakios_ims_put16(value, aborted_transaction);
	if (at == 0 || (at = hakios_ims_tlv(packet, at, capacity, 0x01, value, sizeof(value))) == 0) {
		return 0;
	}
	return hakios_ims_finish(packet, at, capacity);
}

static inline uint16_t
hakios_ims_be16(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] << 8 | p[1]);
}

static inline void
hakios_ims_ip6_string(char *to, size_t size, const uint8_t address[16])
{
	if (to == NULL || size == 0 || address == NULL) {
		return;
	}
	snprintf(to, size, "%x:%x:%x:%x:%x:%x:%x:%x",
	    (unsigned)hakios_ims_be16(address) , (unsigned)hakios_ims_be16(address + 2),
	    (unsigned)hakios_ims_be16(address + 4), (unsigned)hakios_ims_be16(address + 6),
	    (unsigned)hakios_ims_be16(address + 8), (unsigned)hakios_ims_be16(address + 10),
	    (unsigned)hakios_ims_be16(address + 12), (unsigned)hakios_ims_be16(address + 14));
}

/* The operator PCO (TLV 0x2f) is MCC, MNC, PCS-digit flag, then a length-prefixed app-specific
 * blob holding the 3GPP PCO information elements, then the container id. Protocol 0x0001 carries
 * P-CSCF IPv6 addresses, 0x000c P-CSCF IPv4 addresses. */
static inline bool
hakios_ims_pco_pcscf(const uint8_t *pco, size_t length, struct hakios_ims_response *response)
{
	const uint8_t *app = pco;
	size_t app_length = length, offset = 0;

	if (length >= 6) {
		size_t declared = pco[5];

		if (declared != 0 && declared <= length - 6) {
			app = pco + 6;
			app_length = declared;
		}
	}
	while (offset + 3 <= app_length) {
		uint16_t protocol = hakios_ims_be16(app + offset);
		size_t bytes = app[offset + 2];
		const uint8_t *value = app + offset + 3;

		if (bytes > app_length - offset - 3) {
			break;
		}
		if (protocol == 0x0001 && bytes >= 16) {
			for (size_t i = 0; i + 16 <= bytes; i += 16) {
				unsigned nonzero = 0;

				for (unsigned j = 0; j < 16; j++) {
					nonzero |= value[i + j];
				}
				if (nonzero != 0) {
					hakios_ims_ip6_string(response->pcscf, sizeof(response->pcscf), value + i);
					response->has_pcscf = true;
					return true;
				}
			}
		} else if (protocol == 0x000c && bytes >= 4) {
			snprintf(response->pcscf, sizeof(response->pcscf), "%u.%u.%u.%u",
			    value[0], value[1], value[2], value[3]);
			response->has_pcscf = true;
			return true;
		}
		offset += 3 + bytes;
	}
	return false;
}

static inline int
hakios_ims_parse_response(const uint8_t *packet, size_t length, struct hakios_ims_response *response)
{
	size_t at, end;
	uint16_t tlvs;

	if (packet == NULL || response == NULL || length < 7 || packet[0] != 2) {
		return 0;
	}
	memset(response, 0, sizeof(*response));
	response->message = hakios_ims_le16(packet + 3);
	response->transaction = hakios_ims_le16(packet + 1);
	response->result = response->error = ~0u;
	tlvs = hakios_ims_le16(packet + 5);
	if (tlvs > length - 7) {
		return 0;
	}
	at = 7;
	end = at + tlvs;
	while (at + 3 <= end) {
		uint8_t type = packet[at];
		uint16_t bytes = hakios_ims_le16(packet + at + 1);
		const uint8_t *value = packet + at + 3;

		if (bytes > end - at - 3) {
			return 0;
		}
		if (type == 2 && bytes >= 4) {
			response->result = hakios_ims_le16(value);
			response->error = hakios_ims_le16(value + 2);
		} else if (type == 1 && bytes >= 4) {
			response->handle = hakios_ims_le32(value);
		} else if (type == 0x1e && bytes >= 4) {
			response->ipv4 = hakios_ims_le32(value);
		} else if (type == 0x10 && bytes >= 2) {
			response->call_end_reason = hakios_ims_le16(value);
		} else if (type == 0x11 && bytes >= 4) {
			response->verbose_type = hakios_ims_le16(value);
			response->verbose_reason = hakios_ims_le16(value + 2);
		} else if (type == 0x25 && bytes >= 17) {
			unsigned nonzero = 0;

			for (unsigned i = 0; i < 16; i++) {
				response->ipv6_address[i] = value[i];
				nonzero |= value[i];
			}
			response->ipv6 = nonzero != 0;
		} else if (type == 0x2b && bytes >= 1) {
			response->family = value[0];
		} else if (type == 0xe0 && bytes >= 2) {
			response->extended_error = hakios_ims_le16(value);
		} else if (type == 0x2f) {
			response->pco_length = (uint8_t)(bytes < sizeof(response->pco) ? bytes : sizeof(response->pco));
			memcpy(response->pco, value, response->pco_length);
			if (!response->has_pcscf) {
				(void)hakios_ims_pco_pcscf(value, bytes, response);
			}
		} else if (type == 0x23) {
			unsigned count;

			if (bytes < 1) {
				return 0;
			}
			count = value[0];
			if ((size_t)count > (size_t)(bytes - 1) / 4) {
				return 0;
			}
			if (count != 0) {
				uint32_t address = hakios_ims_le32(value + 1);

				if (address != 0) {
					snprintf(response->pcscf, sizeof(response->pcscf), "%u.%u.%u.%u",
					    address >> 24, (address >> 16) & 0xff, (address >> 8) & 0xff, address & 0xff);
					response->has_pcscf = true;
				}
			}
		} else if (type == 0x24) {
			unsigned count;
			size_t offset = 1;

			if (bytes < 1) {
				return 0;
			}
			count = value[0];
			for (unsigned i = 0; i < count; i++) {
				uint16_t name_length;

				if (offset + 2 > bytes) {
					return 0;
				}
				name_length = hakios_ims_le16(value + offset);
				offset += 2;
				if ((size_t)name_length > bytes - offset) {
					return 0;
				}
				if (i == 0 && name_length != 0 && name_length < sizeof(response->pcscf)) {
					memcpy(response->pcscf, value + offset, name_length);
					response->pcscf[name_length] = 0;
					response->has_pcscf = true;
				}
				offset += name_length;
			}
			if (offset != bytes) {
				return 0;
			}
		}
		at += 3 + bytes;
	}
	return at == end;
}

#endif
