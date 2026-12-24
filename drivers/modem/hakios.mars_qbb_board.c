/*
 * mars-baseband: replace the reference Coachz board callbacks with mars' raw
 * IP boundary over the existing HakiOS IPA entry points.  Nothing here
 * registers an IOKit service, opens QRTR, or programs hardware.
 */
#include "hakios.mars_qbb_board.h"
#include <stddef.h>

#ifdef KERNEL
#include <sys/errno.h>
#else
#include <errno.h>
#endif

#include "hakios.mars_qbb_hakios_data.h"

static struct mars_qbb_data mars_qbb_board_data;
static bool mars_qbb_board_owned;
static unsigned mars_qbb_board_receiver_rejections;

int
mars_qbb_board_init(void)
{
	const int error = mars_qbb_hakios_data_init(&mars_qbb_board_data);

	if (error == 0)
		mars_qbb_board_owned = true;
	return error;
}

void
mars_qbb_board_shutdown(void)
{
	if (!mars_qbb_board_owned)
		return;
	mars_qbb_hakios_data_shutdown(&mars_qbb_board_data);
	mars_qbb_board_owned = false;
}

bool
mars_qbb_board_active(void)
{
	return mars_qbb_board_owned;
}

const struct mars_qbb_data *
mars_qbb_board_state(void)
{
	return mars_qbb_board_owned ? &mars_qbb_board_data : NULL;
}

unsigned
mars_qbb_board_poll(void)
{
	if (!mars_qbb_board_owned)
		return 0;
	return mars_qbb_hakios_data_poll(&mars_qbb_board_data);
}

int
coachz_modem_data_send(uint32_t mux, const uint8_t *ip, uint32_t length)
{
	if (!mars_qbb_board_owned)
		return ENODEV;
	return mars_qbb_hakios_data_send(&mars_qbb_board_data, mux, ip, length);
}

void
coachz_modem_data_receiver(void (*receiver)(uint32_t mux, const uint8_t *ip,
    uint32_t length, uint32_t ip_version))
{
	if (!mars_qbb_board_owned) {
		mars_qbb_board_receiver_rejections++;
		return;
	}
	(void)mars_qbb_hakios_data_set_receiver(&mars_qbb_board_data, receiver);
}

unsigned
mars_qbb_board_rejected(void)
{
	return mars_qbb_board_receiver_rejections;
}
