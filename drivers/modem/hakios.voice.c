#include <kern/clock.h>
#include <kern/locks.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include <sys/errno.h>
#include <sys/hakios.qrtr.h>
#include <sys/hakios.voice.h>
#include <sys/param.h>
#include <sys/systm.h>

#define QMI_VOICE_SERVICE       0x09
#define QMI_IMS_SERVICE         0x12
#define QMI_IMSA_SERVICE        0x21

#define VOICE_GET_SUPPORTED_MESSAGES 0x001e
#define VOICE_GET_ALL_CALL_INFO      0x002f
#define VOICE_GET_CONFIG             0x0041
#define VOICE_INDICATION_REGISTER    0x0003
#define VOICE_ALL_CALL_STATUS        0x002e
#define VOICE_DIAL_CALL              0x0020
#define VOICE_END_CALL               0x0021
#define VOICE_ANSWER_CALL            0x0022
#define IMSA_GET_REGISTRATION_STATUS 0x0020
#define IMSA_GET_SERVICES_STATUS     0x0021
#define IMSA_INDICATION_REGISTER      0x0022
#define IMSA_BIND                     0x0033
#define IMS_SET_SERVICES_ENABLED     0x008f
#define IMS_GET_SERVICES_ENABLED     0x0090
#define IMS_BIND_SUBSCRIPTION        0x0098

struct voice_client {
	const char *name;
	uint32_t service;
	uint32_t node, remote_port;
	uint16_t transaction, pending, pending_transaction;
	uint64_t sent_at;
	unsigned next;
	bool status_sent;
};

static struct {
	struct voice_client clients[3];
} controller = {
	.clients = {
		{ .name = "voice", .service = QMI_VOICE_SERVICE },
		{ .name = "imsa", .service = QMI_IMSA_SERVICE },
		{ .name = "ims", .service = QMI_IMS_SERVICE },
	},
};
static LCK_GRP_DECLARE(voice_lock_group, "hakios-voice");
static LCK_MTX_DECLARE(voice_lock, &voice_lock_group);
static const struct hakios_qrtr_ops *transport;
static struct hakios_qrtr_port *voice_port;
static bool opened, status_enabled, control_enabled, indications_registered;
static bool bind_all; /* poll every service after binding both IMS and IMSA */
static bool provision_enabled; /* bind IMS, enable VoLTE/IMS services, then query status */
static bool ims_provision_attempted, ims_provisioned;
static uint32_t status_service, status_message;
static bool data_ready, ims_bind_attempted, ims_bound;
static bool imsa_bind_attempted, imsa_bound, imsa_indications_registered;
static hakios_voice_snapshot_fn snapshot_callback;
static uint8_t last_call_id, last_call_state;
static bool have_call;
static uint32_t ims_registration_state = ~0u;
static bool quiet_logging;
static uint64_t last_poll, last_report;

static uint64_t
now_ms(void)
{
	uint64_t now, ns;

	clock_get_uptime(&now);
	absolutetime_to_nanoseconds(now, &ns);
	return ns / NSEC_PER_MSEC;
}

/*
 * Keep periodic QMI chatter quiet, but preserve the complete call-state and
 * call-control packets.  The abbreviated TLV trace above intentionally shows
 * only the first few bytes; release causes live later in the call record.
 * Limit each packet so a noisy modem cannot monopolise the serial console.
 */
static void
voice_trace_call_message(const char *name, uint16_t message_id, const uint8_t *message, size_t length)
{
	size_t shown = length < 320 ? length : 320;

	printf("mpss: voice: call trace %s type=%u id=%#x len=%zu hex=", name, message[0], message_id, length);
	for (size_t n = 0; n < shown; n++)
		printf("%02x", message[n]);
	if (shown != length)
		printf("...truncated");
	printf("\n");
}

static struct voice_client *
voice_peer(uint32_t node, uint32_t port)
{
	for (unsigned n = 0; n < sizeof(controller.clients) / sizeof(controller.clients[0]); n++) {
		struct voice_client *client = &controller.clients[n];

		if (client->remote_port != 0 && client->node == node && client->remote_port == port) {
			return client;
		}
	}
	return NULL;
}

static struct voice_client *
voice_service(uint32_t service)
{
	for (unsigned n = 0; n < sizeof(controller.clients) / sizeof(controller.clients[0]); n++) {
		if (controller.clients[n].service == service) {
			return &controller.clients[n];
		}
	}
	return NULL;
}

static void
voice_receive(__unused void *context, uint32_t node, uint32_t port, const void *data, size_t length)
{
	const uint8_t *message = data;
	const char *name;
	struct voice_client *client;
	uint16_t size, message_id, transaction;
	const uint8_t *value;
	uint32_t result = ~0u, error = ~0u;
	uint32_t imsa_reg_status = ~0u, imsa_reg_tech = ~0u, imsa_voice_status = ~0u, imsa_sms_status = ~0u;
	uint16_t imsa_reg_error = 0;
	size_t at = 7, end;
	unsigned shown = 0;

	if (length < 7 || (message[0] != 2 && message[0] != 4)) {
		return;
	}
	lck_mtx_lock(&voice_lock);
	client = voice_peer(node, port);
	if (client == NULL) {
		lck_mtx_unlock(&voice_lock);
		return;
	}
	name = client->name;
	message_id = (uint16_t)(message[3] | message[4] << 8);
	transaction = (uint16_t)(message[1] | message[2] << 8);
	if (message[0] == 2 && client->pending == message_id && client->pending_transaction == transaction) {
		client->pending = 0;
		client->pending_transaction = 0;
	}
	lck_mtx_unlock(&voice_lock);
	size = (uint16_t)(message[5] | message[6] << 8);
	if (size > length - 7) {
		size = (uint16_t)(length - 7);
	}
	if ((message[0] == 2 && client->service == QMI_VOICE_SERVICE &&
	    (message_id == VOICE_DIAL_CALL || message_id == VOICE_END_CALL)) ||
	    (message[0] == 4 && client->service == QMI_VOICE_SERVICE &&
	    message_id == VOICE_ALL_CALL_STATUS)) {
		voice_trace_call_message(name, message_id, message, length);
	}
	end = 7 + (size_t)size;
	while (at + 3 <= end) {
		uint8_t type = message[at];
		uint16_t bytes = (uint16_t)(message[at + 1] | message[at + 2] << 8);

		if (at + 3 + bytes > end) {
			break;
		}
		value = message + at + 3;
		if (type == 2 && bytes >= 4) {
			result = (uint32_t)(value[0] | value[1] << 8);
			error = (uint32_t)(value[2] | value[3] << 8);
		}
		if (message[0] == 2 && client->service == QMI_IMSA_SERVICE && message_id == IMSA_GET_REGISTRATION_STATUS) {
			if (type == 0x11 && bytes >= 2)
				imsa_reg_error = (uint16_t)(value[0] | value[1] << 8);
			if (type == 0x12 && bytes >= 4)
				imsa_reg_status = (uint32_t)(value[0] | value[1] << 8 | value[2] << 16 | value[3] << 24);
			if (type == 0x14 && bytes >= 4)
				imsa_reg_tech = (uint32_t)(value[0] | value[1] << 8 | value[2] << 16 | value[3] << 24);
		}
		if (message[0] == 2 && client->service == QMI_IMSA_SERVICE && message_id == IMSA_GET_SERVICES_STATUS) {
			if (type == 0x10 && bytes >= 4)
				imsa_sms_status = (uint32_t)(value[0] | value[1] << 8 | value[2] << 16 | value[3] << 24);
			if (type == 0x11 && bytes >= 4)
				imsa_voice_status = (uint32_t)(value[0] | value[1] << 8 | value[2] << 16 | value[3] << 24);
		}
		if (message[0] == 4 && message_id == VOICE_ALL_CALL_STATUS && type == 1 && bytes >= 8 && value[0] != 0) {
			uint8_t id = value[1], call_state = value[2];

			lck_mtx_lock(&voice_lock);
			last_call_id = id;
			last_call_state = call_state;
			have_call = true;
			lck_mtx_unlock(&voice_lock);
			printf("mpss: voice: call indication id=%u state=%u\n", id, call_state);
		}
		if (shown++ < 8 && !quiet_logging) {
			unsigned hex = bytes < 8 ? bytes : 8;

			printf("mpss: voice: %s %#x: TLV %#x[%u] =", name, message_id, type, bytes);
			for (unsigned n = 0; n < hex; n++) {
				printf(" %02x", value[n]);
			}
			printf("\n");
		}
		at += 3 + bytes;
	}
	if (message[0] == 2 && message_id == IMS_BIND_SUBSCRIPTION && client->service == QMI_IMS_SERVICE) {
		lck_mtx_lock(&voice_lock);
		ims_bound = result == 0 && error == 0;
		if (!ims_bound) {
			ims_provision_attempted = ims_provisioned = false;
		}
		lck_mtx_unlock(&voice_lock);
		printf("mpss: voice: IMS Bind result=%u error=%u bound=%u\n", result, error, ims_bound);
	}
	if (message[0] == 2 && message_id == IMS_SET_SERVICES_ENABLED && client->service == QMI_IMS_SERVICE) {
		lck_mtx_lock(&voice_lock);
		ims_provisioned = result == 0 && error == 0;
		lck_mtx_unlock(&voice_lock);
		printf("mpss: voice: IMS Set Services Enabled result=%u error=%u provisioned=%u\n", result, error, ims_provisioned);
	}
	if (message[0] == 2 && client->service == QMI_IMSA_SERVICE && message_id == IMSA_BIND) {
		lck_mtx_lock(&voice_lock);
		imsa_bound = result == 0 && error == 0;
		if (!imsa_bound) {
			imsa_bind_attempted = false;
			imsa_indications_registered = false;
		}
		lck_mtx_unlock(&voice_lock);
		printf("mpss: voice: IMSA Bind result=%u error=%u bound=%u\n", result, error, imsa_bound);
	}
	if (message[0] == 2 && client->service == QMI_IMSA_SERVICE && message_id == IMSA_INDICATION_REGISTER) {
		if (result != 0 || error != 0) {
			lck_mtx_lock(&voice_lock);
			imsa_indications_registered = false;
			lck_mtx_unlock(&voice_lock);
		}
		printf("mpss: voice: IMSA Register Indications result=%u error=%u\n", result, error);
	}
	if (message[0] == 2 && client->service == QMI_IMSA_SERVICE && message_id == IMSA_GET_REGISTRATION_STATUS && result == 0 && error == 0) {
		lck_mtx_lock(&voice_lock);
		ims_registration_state = imsa_reg_status;
		lck_mtx_unlock(&voice_lock);
		printf("mpss: voice: IMSA registration status=%u tech=%u error-code=%u (0 none, 1 registering, 2 registered, 3 limited)\n", imsa_reg_status, imsa_reg_tech, imsa_reg_error);
	}
	if (message[0] == 2 && client->service == QMI_IMSA_SERVICE && message_id == IMSA_GET_SERVICES_STATUS && result == 0 && error == 0) {
		if (!quiet_logging)
			printf("mpss: voice: IMSA services voice=%u sms=%u (0 unavailable, 1 limited, 2 available)\n", imsa_voice_status, imsa_sms_status);
	}
	if (!quiet_logging || message[0] != 2 || result != 0 || error != 0) {
		printf("mpss: voice: %s %#x: result %u error %u%s\n", name, message_id, result, error,
		    result == ~0u ? " (no result TLV)" : "");
	}
}

static void
voice_server(__unused void *context, bool arrived, uint32_t service, __unused uint32_t version, __unused uint32_t instance,
    uint32_t node, uint32_t port)
{
	const char *name = NULL;
	struct voice_client *client;
	bool changed = false;

	lck_mtx_lock(&voice_lock);
	client = voice_service(service);
	if (client != NULL) {
		if (client->service == QMI_VOICE_SERVICE) {
			indications_registered = false;
			have_call = false;
		}
		if (client->service == QMI_IMSA_SERVICE) {
			client->status_sent = false;
			imsa_bind_attempted = imsa_bound = imsa_indications_registered = false;
		}
		if (client->service == QMI_IMS_SERVICE) {
			client->status_sent = false;
			ims_bind_attempted = ims_bound = false;
			ims_provision_attempted = ims_provisioned = false;
		}
		if (arrived) {
			client->node = node;
			client->remote_port = port;
			client->pending = 0;
			client->pending_transaction = 0;
			name = client->name;
			changed = true;
		} else if (node == client->node && port == client->remote_port) {
			client->node = client->remote_port = 0;
			client->pending = 0;
			client->pending_transaction = 0;
			name = client->name;
			changed = true;
		}
	}
	lck_mtx_unlock(&voice_lock);
	if (changed) {
		printf("mpss: voice: %s service is %s at node %u port %u\n", name, arrived ? "there" : "gone", node, port);
	}
}

static int
voice_send(struct voice_client *client, uint16_t message_id, const uint8_t *tlv, size_t tlv_length)
{
	uint8_t request[7 + 3 + 80];
	uint32_t node, port;
	const char *name;
	struct hakios_qrtr_port *local_port;
	int error;

	if (tlv_length > sizeof(request) - 7 || (tlv_length != 0 && tlv == NULL)) {
		return EINVAL;
	}
	lck_mtx_lock(&voice_lock);
	if (!opened || voice_port == NULL || client->remote_port == 0) {
		lck_mtx_unlock(&voice_lock);
		return ENOENT;
	}
	if (client->pending != 0) {
		lck_mtx_unlock(&voice_lock);
		return EBUSY;
	}
	node = client->node;
	port = client->remote_port;
	local_port = voice_port;
	name = client->name;
	request[0] = 0;
	request[1] = (uint8_t)client->transaction;
	request[2] = (uint8_t)(client->transaction >> 8);
	request[3] = (uint8_t)message_id;
	request[4] = (uint8_t)(message_id >> 8);
	request[5] = (uint8_t)tlv_length;
	request[6] = (uint8_t)(tlv_length >> 8);
	if (tlv_length != 0) {
		memcpy(request + 7, tlv, tlv_length);
	}
	client->transaction = (uint16_t)(client->transaction + 1 == 0 ? 1 : client->transaction + 1);
	client->pending = message_id;
	client->pending_transaction = (uint16_t)(request[1] | request[2] << 8);
	client->sent_at = now_ms();
	lck_mtx_unlock(&voice_lock);
	error = transport->send(local_port, node, port, request, 7 + tlv_length);
	if (error != 0) {
		lck_mtx_lock(&voice_lock);
		if (client->pending == message_id && client->pending_transaction == (uint16_t)(request[1] | request[2] << 8)) {
			client->pending = 0;
			client->pending_transaction = 0;
		}
		lck_mtx_unlock(&voice_lock);
		printf("mpss: voice: %s %#x send failed: %d\n", name, message_id, error);
	}
	return error;
}

static int
voice_request(struct voice_client *client, uint16_t message_id)
{
	return voice_send(client, message_id, NULL, 0);
}

static int
voice_control_send(uint16_t message_id, const uint8_t *tlv, size_t tlv_length)
{
	struct voice_client *client = voice_service(QMI_VOICE_SERVICE);
	bool enabled;

	lck_mtx_lock(&voice_lock);
	enabled = opened && control_enabled;
	lck_mtx_unlock(&voice_lock);
	if (!enabled) {
		return EACCES;
	}
	return voice_send(client, message_id, tlv, tlv_length);
}

bool
hakios_voice_ims_registered(void)
{
	uint32_t state;

	lck_mtx_lock(&voice_lock);
	state = opened ? ims_registration_state : ~0u;
	lck_mtx_unlock(&voice_lock);
	return state == 2;
}

int
hakios_voice_dial(const char *number)
{
	uint8_t tlv[3 + 80];
	size_t length = 0;

	if (number == NULL) {
		return EINVAL;
	}
	while (length < sizeof(tlv) - 3 && number[length] != 0) {
		uint8_t c = (uint8_t)number[length];

		if ((c < '0' || c > '9') && c != '+') {
			return EINVAL;
		}
		length++;
	}
	if (length == 0 || number[length] != 0) {
		return EINVAL;
	}
	tlv[0] = 0x01;
	tlv[1] = (uint8_t)length;
	tlv[2] = 0;
	memcpy(tlv + 3, number, length);
	return voice_control_send(VOICE_DIAL_CALL, tlv, length + 3);
}

int
hakios_voice_answer(uint8_t call_id)
{
	uint8_t tlv[4] = { 0x01, 1, 0, call_id };

	return voice_control_send(VOICE_ANSWER_CALL, tlv, sizeof(tlv));
}

int
hakios_voice_end(uint8_t call_id)
{
	uint8_t tlv[4] = { 0x01, 1, 0, call_id };

	return voice_control_send(VOICE_END_CALL, tlv, sizeof(tlv));
}

static int
voice_register_indications(void)
{
	static const uint8_t tlv[4] = { 0x13, 1, 0, 1 };
	struct voice_client *client = voice_service(QMI_VOICE_SERVICE);
	int error;

	lck_mtx_lock(&voice_lock);
	if (!opened || !control_enabled || indications_registered) {
		lck_mtx_unlock(&voice_lock);
		return 0;
	}
	lck_mtx_unlock(&voice_lock);
	error = voice_send(client, VOICE_INDICATION_REGISTER, tlv, sizeof(tlv));
	if (error == 0) {
		lck_mtx_lock(&voice_lock);
		indications_registered = true;
		lck_mtx_unlock(&voice_lock);
	}
	return error;
}

static int
voice_bind_ims(void)
{
	static const uint8_t tlv[7] = { 0x01, 4, 0, 0, 0, 0, 0 };
	struct voice_client *client = voice_service(QMI_IMS_SERVICE);
	hakios_voice_snapshot_fn snapshot;
	int error;

	lck_mtx_lock(&voice_lock);
	if (!opened || !data_ready || ims_bind_attempted || client->remote_port == 0) {
		lck_mtx_unlock(&voice_lock);
		return 0;
	}
	/* The snapshot callback arms an IPA crash latch; only use it for explicit one-shot diagnostics. */
	snapshot = (bind_all && status_message == 0) ? NULL : snapshot_callback;
	lck_mtx_unlock(&voice_lock);
	if (snapshot != NULL) {
		snapshot("before IMS Bind");
	}
	error = voice_send(client, IMS_BIND_SUBSCRIPTION, tlv, sizeof(tlv));
	if (error == 0) {
		lck_mtx_lock(&voice_lock);
		ims_bind_attempted = true;
		lck_mtx_unlock(&voice_lock);
	}
	return error;
}

static int
voice_provision_ims(void)
{
	static const uint8_t tlvs[] = {
		/* 0x10: 1 value byte(s) */ 0x10, 0x01, 0x00, 0x01,
		/* 0x11: 1 value byte(s) */ 0x11, 0x01, 0x00, 0x01,
		/* 0x12: 1 value byte(s) */ 0x12, 0x01, 0x00, 0x01,
		/* 0x13: 8 value byte(s) */ 0x13, 0x08, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		/* 0x14: 1 value byte(s) */ 0x14, 0x01, 0x00, 0x00,
		/* 0x18: 1 value byte(s) */ 0x18, 0x01, 0x00, 0x01,
		/* 0x19: 1 value byte(s) */ 0x19, 0x01, 0x00, 0x01,
		/* 0x1a: 1 value byte(s) */ 0x1a, 0x01, 0x00, 0x01,
		/* 0x1c: 1 value byte(s) */ 0x1c, 0x01, 0x00, 0x01,
		/* 0x1e: 1 value byte(s) */ 0x1e, 0x01, 0x00, 0x01,
		/* 0x1f: 1 value byte(s) */ 0x1f, 0x01, 0x00, 0x00,
		/* 0x20: 1 value byte(s) */ 0x20, 0x01, 0x00, 0x01,
		/* 0x21: 1 value byte(s) */ 0x21, 0x01, 0x00, 0x01,
	};
	struct voice_client *client = voice_service(QMI_IMS_SERVICE);
	int error;

	lck_mtx_lock(&voice_lock);
	if (!opened || !data_ready || !provision_enabled || !ims_bound || ims_provision_attempted ||
	    client->remote_port == 0 || client->pending != 0) {
		lck_mtx_unlock(&voice_lock);
		return 0;
	}
	lck_mtx_unlock(&voice_lock);
	error = voice_send(client, IMS_SET_SERVICES_ENABLED, tlvs, sizeof(tlvs));
	if (error == 0) {
		lck_mtx_lock(&voice_lock);
		ims_provision_attempted = true;
		lck_mtx_unlock(&voice_lock);
		printf("mpss: voice: enabling VoLTE and IMS services after subscription bind\n");
	}
	return error;
}

static int
voice_bind_imsa(void)
{
	static const uint8_t tlv[7] = { 0x10, 4, 0, 0, 0, 0, 0 };
	struct voice_client *client = voice_service(QMI_IMSA_SERVICE);
	int error;

	lck_mtx_lock(&voice_lock);
	if (!opened || !data_ready || imsa_bind_attempted ||
	    (!bind_all && status_service != QMI_IMSA_SERVICE) ||
	    client->remote_port == 0 || client->pending != 0) {
		lck_mtx_unlock(&voice_lock);
		return 0;
	}
	lck_mtx_unlock(&voice_lock);
	error = voice_send(client, IMSA_BIND, tlv, sizeof(tlv));
	if (error == 0) {
		lck_mtx_lock(&voice_lock);
		imsa_bind_attempted = true;
		lck_mtx_unlock(&voice_lock);
	}
	return error;
}

static int
voice_register_imsa_indications(void)
{
	static const uint8_t tlv[8] = { 0x10, 1, 0, 1, 0x11, 1, 0, 1 };
	static const uint8_t legacy_tlv[10] = { 0x10, 1, 0, 1, 0x11, 1, 0, 1 };
	struct voice_client *client = voice_service(QMI_IMSA_SERVICE);
	int error;

	lck_mtx_lock(&voice_lock);
	if (!opened || !data_ready || !imsa_bound || imsa_indications_registered ||
	    client->remote_port == 0 || client->pending != 0) {
		lck_mtx_unlock(&voice_lock);
		return 0;
	}
	lck_mtx_unlock(&voice_lock);
	error = voice_send(client, IMSA_INDICATION_REGISTER,
	    bind_all ? tlv : legacy_tlv, bind_all ? sizeof(tlv) : sizeof(legacy_tlv));
	if (error == 0) {
		lck_mtx_lock(&voice_lock);
		imsa_indications_registered = true;
		lck_mtx_unlock(&voice_lock);
	}
	return error;
}

bool
hakios_voice_call_info(uint8_t *call_id, uint8_t *state)
{
	bool present;

	lck_mtx_lock(&voice_lock);
	present = opened && have_call;
	if (present) {
		if (call_id != NULL) {
			*call_id = last_call_id;
		}
		if (state != NULL) {
			*state = last_call_state;
		}
	}
	lck_mtx_unlock(&voice_lock);
	return present;
}

void
hakios_voice_set_snapshot(hakios_voice_snapshot_fn snapshot)
{
	lck_mtx_lock(&voice_lock);
	snapshot_callback = snapshot;
	lck_mtx_unlock(&voice_lock);
}

void
hakios_voice_data_ready(bool ready)
{
	lck_mtx_lock(&voice_lock);
	data_ready = ready;
	if (!ready) {
		ims_registration_state = ~0u;
		controller.clients[1].status_sent = false;
		ims_bind_attempted = ims_bound = false;
		imsa_bind_attempted = imsa_bound = imsa_indications_registered = false;
	}
	lck_mtx_unlock(&voice_lock);
}

void
hakios_voice_open(const struct hakios_qrtr_ops *ops)
{
	bool status = false, control = false, all = false, provision = false, quiet = false;
	uint32_t service = 0, message = 0;
	struct hakios_qrtr_port *port;

	if (ops == NULL) {
		return;
	}
	PE_parse_boot_argn("modem_voice_status", &status, sizeof(status));
	PE_parse_boot_argn("modem_voice_control", &control, sizeof(control));
	PE_parse_boot_argn("modem_voice_service", &service, sizeof(service));
	PE_parse_boot_argn("modem_voice_message", &message, sizeof(message));
	PE_parse_boot_argn("modem_voice_bind_all", &all, sizeof(all));
	PE_parse_boot_argn("modem_voice_provision", &provision, sizeof(provision));
	PE_parse_boot_argn("modem_voice_quiet", &quiet, sizeof(quiet));
	if (message != 0 && service == 0) {
		printf("mpss: voice: modem_voice_message requires modem_voice_service; status requests disabled\n");
		status = false;
	}
	lck_mtx_lock(&voice_lock);
	if (opened) {
		lck_mtx_unlock(&voice_lock);
		return;
	}
	bind_all = all;
	provision_enabled = all && provision;
	transport = ops;
	status_enabled = status;
	control_enabled = control;
	quiet_logging = quiet;
	status_service = service;
	status_message = message;
	lck_mtx_unlock(&voice_lock);
	port = transport->open(voice_receive, voice_server, &controller);
	if (port == NULL) {
		printf("mpss: voice: no QRTR port\n");
		return;
	}
	lck_mtx_lock(&voice_lock);
	voice_port = port;
	for (unsigned n = 0; n < sizeof(controller.clients) / sizeof(controller.clients[0]); n++) {
		struct voice_client *client = &controller.clients[n];

		client->node = client->remote_port = 0;
		client->pending = 0;
		client->pending_transaction = 0;
		client->status_sent = false;
	}
	opened = true;
	indications_registered = false;
	data_ready = false;
	ims_bind_attempted = ims_bound = false;
	ims_provision_attempted = ims_provisioned = false;
	imsa_bind_attempted = imsa_bound = imsa_indications_registered = false;
	ims_registration_state = ~0u;
	have_call = false;
	last_poll = last_report = 0;
	lck_mtx_unlock(&voice_lock);
	for (unsigned n = 0; n < sizeof(controller.clients) / sizeof(controller.clients[0]); n++) {
		struct voice_client *client = &controller.clients[n];

		transport->lookup(port, client->service, 0, 0);
		printf("mpss: voice: %s lookup requested on shared port\n", client->name);
	}
}

void
hakios_voice_poll(void)
{
	static const uint16_t voice_messages[] = { VOICE_GET_SUPPORTED_MESSAGES, VOICE_GET_ALL_CALL_INFO, VOICE_GET_CONFIG };
	static const uint16_t imsa_messages[] = { IMSA_GET_REGISTRATION_STATUS, IMSA_GET_SERVICES_STATUS };
	static const uint16_t ims_messages[] = { IMS_GET_SERVICES_ENABLED };
	uint64_t now = now_ms();
	unsigned connected = 0;
	bool enabled, control, report;

	lck_mtx_lock(&voice_lock);
	if (!opened || now - last_poll < 2000) {
		lck_mtx_unlock(&voice_lock);
		return;
	}
	last_poll = now;
	if (control_enabled) {
		struct voice_client *voice = &controller.clients[0];

		if (voice->pending != 0 && now - voice->sent_at >= 5000) {
			printf("mpss: voice: control %#x timed out\n", voice->pending);
			voice->pending = 0;
			voice->pending_transaction = 0;
		}
	}
	for (unsigned n = 0; n < sizeof(controller.clients) / sizeof(controller.clients[0]); n++) {
		connected += controller.clients[n].remote_port != 0;
	}
	enabled = status_enabled;
	control = control_enabled;
	report = now - last_report >= 30000;
	if (report) {
		last_report = now;
	}
	lck_mtx_unlock(&voice_lock);
	if (report) {
		printf("mpss: voice: %u of 3 services connected; status requests %s\n", connected,
		    enabled ? "enabled" : "disabled");
	}
	if (!enabled && !control) {
		return;
	}
	if (control) {
		(void)voice_register_indications();
	}
	if (!enabled) {
		return;
	}
	/* Provisioning binds IMS first and enables its services; the legacy mode is unchanged. */
	if (provision_enabled) {
		(void)voice_bind_ims();
		(void)voice_provision_ims();
	} else if (!bind_all && status_service == QMI_IMS_SERVICE) {
		(void)voice_bind_ims();
		if (status_service == QMI_IMS_SERVICE && status_message == IMS_BIND_SUBSCRIPTION) {
			return;
		}
	}
	if (bind_all || status_service == QMI_IMSA_SERVICE) {
		(void)voice_bind_imsa();
		(void)voice_register_imsa_indications();
	}
	for (unsigned n = 0; n < sizeof(controller.clients) / sizeof(controller.clients[0]); n++) {
		struct voice_client *client = &controller.clients[n];
		const uint16_t *messages;
		unsigned count;
		uint16_t message_id;
		bool send = false, ready, bound, imsa_ready;
		hakios_voice_snapshot_fn snapshot = NULL;

		lck_mtx_lock(&voice_lock);
		ready = data_ready;
		bound = ims_bound;
		imsa_ready = imsa_bound;
		if (client->remote_port != 0 && (status_service == 0 || client->service == status_service) &&
		    (status_message == 0 || !client->status_sent) &&
		    (client->service == QMI_VOICE_SERVICE ||
		     (ready && (client->service != QMI_IMS_SERVICE || (bind_all ? bound : (status_service != QMI_IMS_SERVICE || bound))) &&
		      (client->service != QMI_IMSA_SERVICE || (bind_all ? imsa_ready : (status_service != QMI_IMSA_SERVICE || imsa_ready)))))) {
			if (client->pending != 0) {
				if (now - client->sent_at >= 5000) {
					printf("mpss: voice: %s %#x timed out\n", client->name, client->pending);
					if (client->service == QMI_IMSA_SERVICE && client->pending == IMSA_BIND)
						imsa_bind_attempted = false;
					if (client->service == QMI_IMSA_SERVICE && client->pending == IMSA_INDICATION_REGISTER)
						imsa_indications_registered = false;
					client->pending = 0;
					client->pending_transaction = 0;
				} else {
					lck_mtx_unlock(&voice_lock);
					continue;
				}
			}
			if (client->service == QMI_VOICE_SERVICE) {
				messages = voice_messages;
				count = sizeof(voice_messages) / sizeof(voice_messages[0]);
			} else if (client->service == QMI_IMSA_SERVICE) {
				messages = imsa_messages;
				count = sizeof(imsa_messages) / sizeof(imsa_messages[0]);
			} else {
				messages = ims_messages;
				count = sizeof(ims_messages) / sizeof(ims_messages[0]);
			}
			message_id = status_message != 0 ? (uint16_t)status_message : messages[client->next++ % count];
			if (client->service != QMI_VOICE_SERVICE && status_message != 0) {
				snapshot = snapshot_callback;
			}
			send = true;
		}
		lck_mtx_unlock(&voice_lock);
		if (send) {
			int error;

			if (snapshot != NULL) {
				snapshot(message_id == IMSA_GET_REGISTRATION_STATUS ? "before IMSA registration query" :
				    client->service == QMI_IMSA_SERVICE ? "before IMSA query" : "before IMS query");
			}
			error = voice_request(client, message_id);
			if (error == 0 && status_message != 0) {
				lck_mtx_lock(&voice_lock);
				client->status_sent = true;
				lck_mtx_unlock(&voice_lock);
			}
		}
	}
}

void
hakios_voice_close(void)
{
	struct hakios_qrtr_port *port;

	lck_mtx_lock(&voice_lock);
	if (!opened) {
		lck_mtx_unlock(&voice_lock);
		return;
	}
	opened = false;
	status_enabled = false;
	control_enabled = false;
	status_service = status_message = 0;
	indications_registered = false;
	data_ready = false;
	ims_bind_attempted = ims_bound = false;
	ims_provision_attempted = ims_provisioned = false;
	imsa_bind_attempted = imsa_bound = imsa_indications_registered = false;
	have_call = false;
	port = voice_port;
	voice_port = NULL;
	for (unsigned n = 0; n < sizeof(controller.clients) / sizeof(controller.clients[0]); n++) {
		struct voice_client *client = &controller.clients[n];

		client->node = client->remote_port = 0;
		client->pending = 0;
		client->pending_transaction = 0;
		client->status_sent = false;
	}
	lck_mtx_unlock(&voice_lock);
	if (port != NULL) {
		transport->close(port);
	}
}
