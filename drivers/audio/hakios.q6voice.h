#ifndef HAKIOS_Q6VOICE_H
#define HAKIOS_Q6VOICE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define HAKIOS_Q6VOICE_DOMAIN_ADSP        4u
#define HAKIOS_Q6VOICE_SERVICE_MVM        9u
#define HAKIOS_Q6VOICE_SERVICE_CVS        10u
#define HAKIOS_Q6VOICE_SERVICE_CVP        11u
#define HAKIOS_Q6VOICE_VOLTE_INDEX        2u
#define HAKIOS_Q6VOICE_NAME_LEN           20u

#define HAKIOS_Q6VOICE_MVM_VERSION_GET    0x00011378u
#define HAKIOS_Q6VOICE_MVM_CREATE_PASSIVE 0x000110ffu
#define HAKIOS_Q6VOICE_MVM_DUAL_CONTROL   0x00011327u
#define HAKIOS_Q6VOICE_MVM_ATTACH_VOCPROC 0x0001123eu
#define HAKIOS_Q6VOICE_MVM_DETACH_VOCPROC 0x0001123fu
#define HAKIOS_Q6VOICE_MVM_START_VOICE    0x00011190u
#define HAKIOS_Q6VOICE_MVM_STOP_VOICE     0x00011192u
#define HAKIOS_Q6VOICE_CVS_CREATE_PASSIVE 0x00011140u
#define HAKIOS_Q6VOICE_CVP_CREATE_V2      0x000112bfu
#define HAKIOS_Q6VOICE_CVP_CREATE_V3      0x00013169u
#define HAKIOS_Q6VOICE_CVP_SET_DEVICE_V2  0x000112c6u
#define HAKIOS_Q6VOICE_CVP_SET_DEVICE_V3  0x0001316au
#define HAKIOS_Q6VOICE_CVP_TOPOLOGY_COMMIT 0x00013198u
#define HAKIOS_Q6VOICE_CVP_ENABLE         0x000100c6u
#define HAKIOS_Q6VOICE_CVP_DISABLE        0x000110e1u
#define HAKIOS_Q6VOICE_CVP_REGISTER_DEVICE 0x00011371u
#define HAKIOS_Q6VOICE_CVP_DEREGISTER_DEVICE 0x00011372u
#define HAKIOS_Q6VOICE_DESTROY_SESSION    0x0001003cu

#define HAKIOS_Q6VOICE_DIRECTION_RX_TX    2u
#define HAKIOS_Q6VOICE_PROFILE_NONE       0x0001135eu
#define HAKIOS_Q6VOICE_MODE_EC_INTERNAL   0x00010f7cu
#define HAKIOS_Q6VOICE_MODE_EC_EXTERNAL   0x00010f7du
#define HAKIOS_Q6VOICE_PORT_NONE          0xffffu
#define HAKIOS_Q6VOICE_PORT_WSA_RX0       0xb000u
#define HAKIOS_Q6VOICE_PORT_RX_CODEC_RX0  0xb030u
#define HAKIOS_Q6VOICE_PORT_TX_CODEC_TX3  0xb037u
#define HAKIOS_Q6VOICE_TOPOLOGY_NONE      0x00010f70u
#define HAKIOS_Q6VOICE_TOPOLOGY_RX_DEFAULT 0x00010f77u

static inline void
hakios_q6voice_put16(uint8_t *p, uint16_t value)
{
	p[0] = (uint8_t)value;
	p[1] = (uint8_t)(value >> 8);
}

static inline void
hakios_q6voice_put32(uint8_t *p, uint32_t value)
{
	p[0] = (uint8_t)value;
	p[1] = (uint8_t)(value >> 8);
	p[2] = (uint8_t)(value >> 16);
	p[3] = (uint8_t)(value >> 24);
}

static inline size_t
hakios_q6voice_session_name(uint8_t *payload, size_t capacity, const char *name)
{
	size_t length;

	if (payload == NULL || name == NULL || capacity < HAKIOS_Q6VOICE_NAME_LEN) {
		return 0;
	}
	length = strnlen(name, HAKIOS_Q6VOICE_NAME_LEN - 1);
	memset(payload, 0, HAKIOS_Q6VOICE_NAME_LEN);
	memcpy(payload, name, length);
	return HAKIOS_Q6VOICE_NAME_LEN;
}

static inline size_t
hakios_q6voice_dual_control(uint8_t *payload, size_t capacity)
{
	if (payload == NULL || capacity < 1) {
		return 0;
	}
	payload[0] = 1;
	return 1;
}

static inline size_t
hakios_q6voice_cvp_create(uint8_t *payload, size_t capacity, uint16_t tx_port, uint32_t tx_topology,
    uint16_t rx_port, uint32_t rx_topology, uint32_t profile, uint32_t mode, uint16_t ec_ref_port, const char *name)
{
	if (capacity < 44) {
		return 0;
	}
	hakios_q6voice_put16(payload, HAKIOS_Q6VOICE_DIRECTION_RX_TX);
	hakios_q6voice_put16(payload + 2, tx_port);
	hakios_q6voice_put32(payload + 4, tx_topology);
	hakios_q6voice_put16(payload + 8, rx_port);
	hakios_q6voice_put32(payload + 10, rx_topology);
	hakios_q6voice_put32(payload + 14, profile);
	hakios_q6voice_put32(payload + 18, mode);
	hakios_q6voice_put16(payload + 22, ec_ref_port);
	return hakios_q6voice_session_name(payload + 24, capacity - 24, name) != 0 ? 44 : 0;
}

static inline size_t
hakios_q6voice_cvp_set_device(uint8_t *payload, size_t capacity, uint16_t tx_port, uint32_t tx_topology,
    uint16_t rx_port, uint32_t rx_topology, uint32_t mode, uint16_t ec_ref_port)
{
	if (payload == NULL || capacity < 18) {
		return 0;
	}
	hakios_q6voice_put16(payload, tx_port);
	hakios_q6voice_put32(payload + 2, tx_topology);
	hakios_q6voice_put16(payload + 6, rx_port);
	hakios_q6voice_put32(payload + 8, rx_topology);
	hakios_q6voice_put32(payload + 12, mode);
	hakios_q6voice_put16(payload + 16, ec_ref_port);
	return 18;
}

static inline size_t
hakios_q6voice_attach_vocproc(uint8_t *payload, size_t capacity, uint16_t handle)
{
	if (payload == NULL || capacity < 2) {
		return 0;
	}
	hakios_q6voice_put16(payload, handle);
	return 2;
}

static inline size_t
hakios_q6voice_register_device(uint8_t *payload, size_t capacity, uint32_t mem_handle,
    uint32_t address_low, uint32_t address_high, uint32_t size)
{
	if (payload == NULL || capacity < 16) {
		return 0;
	}
	hakios_q6voice_put32(payload, mem_handle);
	hakios_q6voice_put32(payload + 4, address_low);
	hakios_q6voice_put32(payload + 8, address_high);
	hakios_q6voice_put32(payload + 12, size);
	return 16;
}

#endif
