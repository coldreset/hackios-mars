/*
 * Use mars' measured GSI/IPA implementation as the data plane behind the
 * native telephony bridge.  Built only as a target object so far.
 */
#include "hakios.mars_qbb_hakios_data.h"

#ifdef KERNEL
#include <sys/errno.h>
#else
#include <errno.h>
#endif
#include <stddef.h>
#include <sys/hakios.ipa.h>

/*
 * hakios_ipa_poll predates the callback context convention and invokes its
 * receiver without one.  The ownership contract admits one IPA owner thread
 * and forbids recursive polling, so that thread publishes this handoff for
 * exactly the duration of the synchronous poll call.
 */
static struct {
	void (*deliver)(void *context, uint32_t mux, const uint8_t *ip,
	    uint32_t length, uint32_t ip_version);
	void *deliver_context;
} mars_qbb_hakios_pending;
static bool mars_qbb_hakios_poll_active;

static int
mars_qbb_hakios_transmit(void *context, uint32_t mux, const uint8_t *ip,
    uint32_t length)
{
	(void)context;
	if (!hakios_ipa_data_ready())
		return ENETDOWN;
	if (!hakios_ipa_transmit((uint8_t)mux, ip, (size_t)length))
		return EBUSY;
	return 0;
}

#ifdef KERNEL
extern void hakios_mpss_ims_packet(const uint8_t *p, size_t length);
extern void hakios_mpss_ims_after_poll(void);
#endif

static void
mars_qbb_hakios_receive(uint8_t mux, const uint8_t *ip, size_t length)
{
#ifdef KERNEL
	if (mux == 2 && ip != NULL && length != 0)
		hakios_mpss_ims_packet(ip, length);
#endif
	if (mars_qbb_hakios_pending.deliver == NULL ||
	    length > UINT32_MAX)
		return;
	mars_qbb_hakios_pending.deliver(mars_qbb_hakios_pending.deliver_context,
	    mux, ip, (uint32_t)length, ip != NULL && length != 0 ?
	    (uint32_t)(ip[0] >> 4) : 0u);
}

static unsigned
mars_qbb_hakios_poll(void *context,
    void (*deliver)(void *deliver_context, uint32_t mux, const uint8_t *ip,
    uint32_t length, uint32_t ip_version), void *deliver_context)
{
	if (context == NULL || deliver == NULL || mars_qbb_hakios_poll_active)
		return 0;
	mars_qbb_hakios_poll_active = true;
	mars_qbb_hakios_pending.deliver = deliver;
	mars_qbb_hakios_pending.deliver_context = deliver_context;
	const unsigned received = hakios_ipa_poll(mars_qbb_hakios_receive);
	mars_qbb_hakios_pending.deliver = NULL;
	mars_qbb_hakios_pending.deliver_context = NULL;
	mars_qbb_hakios_poll_active = false;
#ifdef KERNEL
	hakios_mpss_ims_after_poll();
#endif
	return received;
}

int
mars_qbb_hakios_data_init(struct mars_qbb_data *data)
{
	const struct mars_qbb_data_ops ops = {
		.transmit = mars_qbb_hakios_transmit,
		.poll = mars_qbb_hakios_poll,
	};
	/*
	 * The non-null context marks the one backend whose poll callbacks use
	 * the synchronous, context-free HakiOS bridge.
	 */
	return mars_qbb_data_init(data, &ops, &mars_qbb_hakios_poll_active);
}

void
mars_qbb_hakios_data_shutdown(struct mars_qbb_data *data)
{
	mars_qbb_data_shutdown(data);
}

int
mars_qbb_hakios_data_set_receiver(struct mars_qbb_data *data,
    void (*receiver)(uint32_t mux, const uint8_t *ip, uint32_t length,
    uint32_t ip_version))
{
	return mars_qbb_data_set_receiver(data, receiver);
}

int
mars_qbb_hakios_data_send(struct mars_qbb_data *data, uint32_t mux,
    const uint8_t *ip, uint32_t length)
{
	return mars_qbb_data_send(data, mux, ip, length);
}

unsigned
mars_qbb_hakios_data_poll(struct mars_qbb_data *data)
{
	return mars_qbb_data_poll(data);
}
