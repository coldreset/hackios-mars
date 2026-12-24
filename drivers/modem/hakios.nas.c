/*
 * Small QMI NAS parser. Wire IDs and TLVs follow libqmi's qmi-service-nas.json:
 * Serving System (0x24), Get Signal Info (0x4f), Signal Info indication (0x51).
 * It only consumes reports. It never changes modem registration or radio power.
 */
#include <sys/hakios.nas.h>
#include <sys/systm.h>
#include <sys/hakios.qrtr.h>

static uint16_t
le16(const uint8_t *p)
{
	return (uint16_t)(p[0] | p[1] << 8);
}

static uint32_t
le32(const uint8_t *p)
{
	return (uint32_t)(p[0] | p[1] << 8 | p[2] << 16 | p[3] << 24);
}

static uint8_t
bars_for(int16_t dbm)
{
	if (dbm < -120) return 1;
	if (dbm < -110) return 2;
	if (dbm < -100) return 3;
	return 4;
}

int
hakios_nas_apply(struct hakios_nas_state *state, const void *frame, size_t length)
{
	const uint8_t *data = frame;
	struct hakios_nas_state next;
	uint16_t message, payload_size;
	size_t at;
	bool serving = false, signal = false, success = false, result_seen = false, systeminfo = false;
	int16_t level = 0;
	uint8_t radio = 0;

	if (state == NULL || data == NULL || length < 7) return -1;
	if (data[0] != 2 && data[0] != 4) return 0;
	message = le16(data + 3);
	if (message != 0x24 && message != 0x4f && message != 0x51 && message != 0x4d) return 0;
	if ((message == 0x4f && data[0] != 2) || (message == 0x51 && data[0] != 4) || (message == 0x4d && data[0] != 2)) return 0;
	payload_size = le16(data + 5);
	if ((size_t)payload_size != length - 7) return -1;
	next = *state;
	for (at = 7; at < length;) {
		uint8_t type;
		uint16_t size;
		const uint8_t *value;
		if (length - at < 3) return -1;
		type = data[at];
		size = le16(data + at + 1);
		at += 3;
		if (size > length - at) return -1;
		value = data + at;
		at += size;
		if (type == 2 && data[0] == 2) {
			if (size != 4) return -1;
			result_seen = true;
			success = le16(value) == 0;
		} else if (message == 0x24 && type == 1) {
			static unsigned shown;

			if (size < 5 || size < (size_t)5 + value[4]) return -1;
			if (shown++ < 4) {
				printf("nas: serving system: registration %u (0 none, 1 registered, 2 searching, 3 denied, 4 unknown), "
				    "CS %u, PS %u, network %u, %u radios%s%u\n", value[0], value[1], value[2], value[3], value[4],
				    value[4] ? ", the first " : "", value[4] ? value[5] : 0);
			}
			/*
			 * The modem answers the serving system and the signal strength in separate messages, and
			 * on this phone the two alternate ("registered, no reading" / "not registered, -86 dBm",
			 * cycles 39 to 41). The last reading is kept across a "not registered" sample, so that
			 * the bars come back with the registration instead of waiting for the next reading:
			 * bars only while registered, from the last reading there is.
			 */
			next.registered = value[0] == 1;
			next.bars = next.registered && next.has_signal ? bars_for(next.dbm) : 0;
			serving = true;
		} else if (message == 0x24 && type == 0x12 && size >= 5 &&
		    size >= (size_t)5 + value[4] && next.operator_name[0] == 0) {
			/* hakios-nasplmn: this modem's serving-system frames carry the PLMN and its name in
			 * TLV 0x12 (MCC, MNC, the length of the name, the name), not in 0x10. */
			/* the current PLMN: MCC, MNC (16 bits each), the description's length and bytes */
			unsigned n = value[4] < sizeof(next.operator_name) - 1 ? value[4] : sizeof(next.operator_name) - 1;

			next.mcc = le16(value);
			next.mnc = le16(value + 2);
			memcpy(next.operator_name, value + 5, n);
			next.operator_name[n] = 0;
		} else if (message == 0x4f || message == 0x51) {
			/* hakios-nasfix: the modem sends -32768 (0x8000) for a radio it has no reading for, and
			 * the newer radios come after the older ones, so NR5G's "unavailable" used to overwrite
			 * the real LTE RSRP in the same frame and the reading was thrown away. Keep the valid
			 * reading of the most modern radio that has one. */
			int16_t candidate = 0;
			uint8_t candidate_radio = 0;

			if (type == 0x17 && size >= 4) {                /* NR5G: RSRP, 1 dBm */
				candidate = (int16_t)le16(value);
				candidate_radio = 12;
			} else if (type == 0x14 && size >= 6) {         /* LTE: RSSI, RSRQ, RSRP, SNR */
				candidate = (int16_t)le16(value + 2);
				candidate_radio = 8;
			} else if (type == 0x13 && size >= 3) {         /* WCDMA: RSSI, 1 dBm */
				candidate = (int8_t)value[0];
				candidate_radio = 5;
			} else if (type == 0x12 && size >= 1) {         /* GSM: RSSI, 1 dBm */
				candidate = (int8_t)value[0];
				candidate_radio = 4;
			}
			if (candidate_radio != 0 && candidate >= -150 && candidate <= -30 &&
			    (!signal || candidate_radio > radio)) {
				level = candidate;
				radio = candidate_radio;
				signal = true;
			}
		} else if (message == 0x4d && type == 0x29 && size >= 1) {
			next.ims_voice_support = value[0] ? 1 : 0;
			systeminfo = true;
		} else if (message == 0x4d && type == 0x2a && size >= 4) {
			next.lte_voice_domain = (int32_t)le32(value);
			systeminfo = true;
		}
	}
	if (data[0] == 2 && (!result_seen || !success)) return 0;
	if (signal && level >= -150 && level <= -30) {
		next.has_signal = true;
		next.dbm = level;
		next.radio_interface = radio;
		next.bars = next.registered ? bars_for(level) : 0;
	}
	if (!serving && !signal && !systeminfo) return 0;
	if (next.registered == state->registered && next.has_signal == state->has_signal && next.mcc == state->mcc && next.mnc == state->mnc &&
	    strcmp(next.operator_name, state->operator_name) == 0 &&
	    next.radio_interface == state->radio_interface && next.dbm == state->dbm && next.bars == state->bars &&
	    next.ims_voice_support == state->ims_voice_support && next.lte_voice_domain == state->lte_voice_domain) return 0;
	*state = next;
	return 1;
}

static void
nas_receive(void *context, uint32_t node, uint32_t port, const void *data, size_t length)
{
	struct hakios_nas_client *client = context;

	if (!client->connected || node != client->peer_node || port != client->peer_port) return;
	client->answers++;
	/* hakios-nasprobe: show every signal reading that arrives, and the serving-system frames */
	{
		static unsigned seen_signal, seen_serving;
		const uint8_t *f = data;
		unsigned message = length >= 7 ? ((unsigned)f[3] | (unsigned)f[4] << 8) : 0;

		if (message == 0x4f || message == 0x51) {
			if (seen_signal++ < 6) {
				/* hakios-nasprobe2: the whole frame, so the TLVs can be read off */
				char line[4 * 40 + 1];
				static const char hex[] = "0123456789abcdef";
				size_t n = length < 40 ? length : 40, i;

				for (i = 0; i < n; i++) {
					line[3 * i] = hex[f[i] >> 4];
					line[3 * i + 1] = hex[f[i] & 15];
					line[3 * i + 2] = ' ';
				}
				line[3 * n] = 0;
				printf("nas-probe2: signal frame type %u message %#x, %zu bytes: %s\n",
				    f[0], message, length, line);
			}
		} else if (message == 0x24 && seen_serving++ < 6) {
			/* hakios-nasprobe3: the serving-system frame whole, to read its PLMN TLV off */
			char line[4 * 80 + 1];
			static const char hex[] = "0123456789abcdef";
			size_t n = length < 80 ? length : 80, i;

			for (i = 0; i < n; i++) {
				line[3 * i] = hex[f[i] >> 4];
				line[3 * i + 1] = hex[f[i] & 15];
				line[3 * i + 2] = ' ';
			}
			line[3 * n] = 0;
			printf("nas-probe3: serving frame %zu bytes: %s\n", length, line);
		}
	}
	if (hakios_nas_apply(&client->state, data, length) == 1 && client->changed != NULL)
		client->changed(client->context, &client->state);
}

static void
nas_server(void *context, bool arrived, uint32_t service, uint32_t version, uint32_t instance,
    uint32_t node, uint32_t port)
{
	struct hakios_nas_client *client = context;
	(void)version;
	(void)instance;
	if (service != 3) return; /* QMI NAS */
	if (arrived && !client->connected) {
		client->connected = true;
		client->peer_node = node;
		client->peer_port = port;
		if (client->port != NULL) (void)hakios_nas_client_poll(client);
	} else if (!arrived && client->connected && node == client->peer_node && port == client->peer_port) {
		client->connected = false;
		client->state = (struct hakios_nas_state){0};
		client->state.ims_voice_support = -1;
		client->state.lte_voice_domain = -1;
		if (client->changed != NULL) client->changed(client->context, &client->state);
	}
}

int
hakios_nas_client_open(struct hakios_nas_client *client, const struct hakios_qrtr_ops *transport,
    void (*changed)(void *, const struct hakios_nas_state *), void *context)
{
	int error;
	if (client == NULL || transport == NULL || transport->open == NULL || transport->lookup == NULL ||
	    transport->send == NULL || transport->close == NULL) return -1;
	*client = (struct hakios_nas_client){0};
	client->state.ims_voice_support = -1;
	client->state.lte_voice_domain = -1;
	client->transport = transport;
	client->changed = changed;
	client->context = context;
	client->port = transport->open(nas_receive, nas_server, client);
	if (client->port == NULL) return -1;
	error = transport->lookup(client->port, 3, 0, 0);
	if (error != 0) {
		hakios_nas_client_close(client);
		return error;
	}
	return 0;
}

int
hakios_nas_client_poll(struct hakios_nas_client *client)
{
	uint8_t request[7] = {0};
	const uint16_t messages[3] = {0x24, 0x4f, 0x4d};
	int error;
	if (client == NULL || client->port == NULL || !client->connected) return -1;
	for (unsigned i = 0; i < 3; i++) {
		client->transaction++;
		if (client->transaction == 0) client->transaction++;
		request[1] = (uint8_t)client->transaction;
		request[2] = (uint8_t)(client->transaction >> 8);
		request[3] = (uint8_t)messages[i];
		request[4] = (uint8_t)(messages[i] >> 8);
		error = client->transport->send(client->port, client->peer_node, client->peer_port, request, sizeof(request));
		if (error != 0) return error;
	}
	return 0;
}

void
hakios_nas_client_close(struct hakios_nas_client *client)
{
	if (client != NULL && client->port != NULL) {
		client->transport->close(client->port);
		client->port = NULL;
		client->connected = false;
	}
}
