/*
 * mars-baseband raw IP boundary.  No hardware or kernel calls live here.
 */
#include "hakios.mars_qbb_data.h"

#ifdef KERNEL
#include <sys/errno.h>
#else
#include <errno.h>
#endif
#include <string.h>

static bool
mars_qbb_valid_packet(const uint8_t *ip, uint32_t length)
{
	if (ip == NULL || length == 0 || length > MARS_QBB_DATA_MTU)
		return false;
	const uint8_t version = ip[0] >> 4;
	return version == 4 || version == 6;
}

static void
mars_qbb_data_deliver(void *context, uint32_t mux, const uint8_t *ip,
    uint32_t length, uint32_t ip_version)
{
	struct mars_qbb_data *data = context;

	(void)ip_version;
	if (mux < 1 || mux > MARS_QBB_DATA_INTERFACES ||
	    !mars_qbb_valid_packet(ip, length)) {
		data->stats.invalid_receive++;
		return;
	}
	if (data->receiver == NULL) {
		data->stats.no_receiver++;
		return;
	}
	data->stats.delivered++;
	data->receiver(mux, ip, length, ip[0] >> 4);
}

int
mars_qbb_data_init(struct mars_qbb_data *data,
    const struct mars_qbb_data_ops *ops, void *ops_context)
{
	if (data == NULL || ops == NULL || ops->transmit == NULL ||
	    ops->poll == NULL)
		return EINVAL;
	if (data->attached)
		return EALREADY;
	memset(data, 0, sizeof(*data));
	data->ops = *ops;
	data->ops_context = ops_context;
	data->attached = true;
	return 0;
}

void
mars_qbb_data_shutdown(struct mars_qbb_data *data)
{
	if (data == NULL)
		return;
	data->attached = false;
	data->receiver = NULL;
	data->ops_context = NULL;
	memset(&data->ops, 0, sizeof(data->ops));
}

int
mars_qbb_data_set_receiver(struct mars_qbb_data *data,
    void (*receiver)(uint32_t mux, const uint8_t *ip, uint32_t length,
    uint32_t ip_version))
{
	if (data == NULL)
		return EINVAL;
	if (receiver == NULL) {
		data->receiver = NULL;
		return 0;
	}
	if (!data->attached)
		return ENODEV;
	data->receiver = receiver;
	return 0;
}

int
mars_qbb_data_send(struct mars_qbb_data *data, uint32_t mux,
    const uint8_t *ip, uint32_t length)
{
	if (data == NULL || !data->attached || data->ops.transmit == NULL)
		return ENODEV;
	if (mux < 1 || mux > MARS_QBB_DATA_INTERFACES ||
	    !mars_qbb_valid_packet(ip, length)) {
		data->stats.invalid_send++;
		return EINVAL;
	}
	int error = data->ops.transmit(data->ops_context, mux, ip, length);
	if (error < 0)
		error = -error;
	if (error != 0) {
		data->stats.backend_errors++;
		return error;
	}
	data->stats.handed_to_backend++;
	return 0;
}

unsigned
mars_qbb_data_poll(struct mars_qbb_data *data)
{
	if (data == NULL || !data->attached || data->ops.poll == NULL)
		return 0;
	return data->ops.poll(data->ops_context, mars_qbb_data_deliver, data);
}
