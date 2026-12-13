#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/hakios.qrtr.h>
#include <sys/hakios.voice.h>

struct hakios_qrtr_port { int unused; };
static uint64_t fake_ms;
static bool status_enabled, control_enabled;
static uint32_t service_filter, message_filter;
static unsigned snapshots;
static char snapshot_reason[80];
static hakios_qrtr_receive_t receive_callback;
static hakios_qrtr_server_t server_callback;
static void *callback_context;
static struct hakios_qrtr_port port;
static unsigned opens, closes, lookups;
static uint32_t looked[21];
static unsigned sends;
static struct {
	uint8_t bytes[7 + 3 + 80];
	size_t length;
	uint32_t node, peer;
} sent[24];

void clock_get_uptime(uint64_t *value) { *value = fake_ms; }
void absolutetime_to_nanoseconds(uint64_t value, uint64_t *nanoseconds) { *nanoseconds = value * 1000000ull; }
int PE_parse_boot_argn(const char *name, void *value, size_t size)
{
	if (strcmp(name, "modem_voice_status") == 0 && size == sizeof(status_enabled)) {
		*(bool *)value = status_enabled;
		return 1;
	}
	if (strcmp(name, "modem_voice_control") == 0 && size == sizeof(control_enabled)) {
		*(bool *)value = control_enabled;
		return 1;
	}
	if (strcmp(name, "modem_voice_service") == 0 && size == sizeof(service_filter)) {
		*(uint32_t *)value = service_filter;
		return 1;
	}
	if (strcmp(name, "modem_voice_message") == 0 && size == sizeof(message_filter)) {
		*(uint32_t *)value = message_filter;
		return 1;
	}
	return 0;
}

static struct hakios_qrtr_port *open_port(hakios_qrtr_receive_t receive, hakios_qrtr_server_t server, void *context)
{
	memset(&port, 0, sizeof(port));
	receive_callback = receive;
	server_callback = server;
	callback_context = context;
	opens++;
	return &port;
}

static int send_packet(struct hakios_qrtr_port *p, uint32_t node, uint32_t peer, const void *data, size_t length)
{
	assert(p == &port && node == 7 && length <= sizeof(sent[0].bytes) && sends < sizeof(sent) / sizeof(sent[0]));
	memcpy(sent[sends].bytes, data, length);
	sent[sends].length = length;
	sent[sends].node = node;
	sent[sends].peer = peer;
	sends++;
	return 0;
}

static int lookup_port(struct hakios_qrtr_port *p, uint32_t service, uint32_t version, uint32_t instance)
{
	assert(p == &port && version == 0 && instance == 0 && lookups < 21);
	looked[lookups++] = service;
	return 0;
}

static void close_port(struct hakios_qrtr_port *p) { assert(p == &port); closes++; }

static void snapshot(const char *reason)
{
	snapshots++;
	snprintf(snapshot_reason, sizeof(snapshot_reason), "%s", reason);
}

static const struct hakios_qrtr_ops ops = { open_port, send_packet, lookup_port, close_port };

static void announce(uint32_t service, uint32_t peer)
{
	server_callback(callback_context, true, service, 1, 0, 7, peer);
}

static void reply(unsigned index)
{
	uint8_t response[14] = { 2, sent[index].bytes[1], sent[index].bytes[2], sent[index].bytes[3], sent[index].bytes[4], 7, 0,
		2, 4, 0, 0, 0, 0, 0 };
	receive_callback(callback_context, sent[index].node, sent[index].peer, response, sizeof(response));
}

int main(void)
{
	status_enabled = true;
	hakios_voice_open(&ops);
	hakios_voice_data_ready(true);
	assert(opens == 1 && lookups == 3 && sends == 0);
	assert(hakios_voice_dial("10086") == EACCES && sends == 0);
	assert(hakios_voice_dial("12A3") == EINVAL && sends == 0);
	assert(looked[0] == 0x09 && looked[1] == 0x21 && looked[2] == 0x12);
	{
		uint8_t unknown[14] = { 2, 1, 0, 0x1e, 0, 7, 0, 2, 4, 0, 0, 0, 0, 0 };

		receive_callback(callback_context, 7, 0x7777, unknown, sizeof(unknown));
		server_callback(callback_context, true, 0x55, 1, 0, 7, 0x7777);
	}
	hakios_voice_poll();
	assert(sends == 0);
	announce(0x09, 0x1001);
	announce(0x21, 0x1002);
	announce(0x12, 0x1003);
	fake_ms = 2001;
	hakios_voice_poll();
	assert(sends == 3);
	assert(sent[0].bytes[3] == 0x1e && sent[1].bytes[3] == 0x20 && sent[2].bytes[3] == 0x90);
	{
		uint8_t truncated[3] = { 2, sent[0].bytes[1], sent[0].bytes[2] };

		receive_callback(callback_context, sent[0].node, sent[0].peer, truncated, sizeof(truncated));
	}
	fake_ms = 2500;
	hakios_voice_poll();
	assert(sends == 3);
	reply(0);
	fake_ms = 4501;
	hakios_voice_poll();
	assert(sends == 4 && sent[3].bytes[3] == 0x2f);
	fake_ms = 10001;
	hakios_voice_poll();
	assert(sends == 7);
	hakios_voice_close();
	assert(closes == 1);

	status_enabled = false;
	control_enabled = true;
	hakios_voice_open(&ops);
	assert(opens == 2 && lookups == 6);
	announce(0x09, 0x1001);
	announce(0x21, 0x1002);
	announce(0x12, 0x1003);
	fake_ms += 2001;
	hakios_voice_poll();
	assert(sends == 8 && sent[7].length == 11 && sent[7].bytes[3] == 0x03 && sent[7].bytes[4] == 0);
	assert(sent[7].bytes[5] == 4 && sent[7].bytes[6] == 0 && sent[7].bytes[7] == 0x13);
	assert(sent[7].bytes[8] == 1 && sent[7].bytes[9] == 0 && sent[7].bytes[10] == 1);
	reply(7);
	assert(hakios_voice_dial("10086") == 0 && sends == 9);
	assert(sent[8].length == 15 && sent[8].bytes[3] == 0x20 && sent[8].bytes[4] == 0);
	assert(sent[8].bytes[5] == 8 && sent[8].bytes[6] == 0 && sent[8].bytes[7] == 1);
	assert(sent[8].bytes[8] == 5 && sent[8].bytes[9] == 0);
	assert(memcmp(sent[8].bytes + 10, "10086", 5) == 0);
	assert(hakios_voice_answer(1) == EBUSY && sends == 9);
	reply(8);
	assert(hakios_voice_answer(1) == 0 && sends == 10);
	assert(sent[9].length == 11 && sent[9].bytes[3] == 0x22 && sent[9].bytes[4] == 0);
	assert(sent[9].bytes[5] == 4 && sent[9].bytes[6] == 0 && sent[9].bytes[7] == 1);
	assert(sent[9].bytes[8] == 1 && sent[9].bytes[9] == 0 && sent[9].bytes[10] == 1);
	fake_ms += 5000;
	hakios_voice_poll();
	assert(hakios_voice_answer(1) == 0 && sends == 11);
	assert(sent[10].bytes[1] != sent[9].bytes[1] || sent[10].bytes[2] != sent[9].bytes[2]);
	reply(9);
	assert(hakios_voice_end(1) == EBUSY && sends == 11);
	reply(10);
	assert(hakios_voice_end(1) == 0 && sends == 12);
	assert(sent[11].length == 11 && sent[11].bytes[3] == 0x21 && sent[11].bytes[4] == 0);
	assert(sent[11].bytes[5] == 4 && sent[11].bytes[6] == 0 && sent[11].bytes[7] == 1);
	assert(sent[11].bytes[8] == 1 && sent[11].bytes[9] == 0 && sent[11].bytes[10] == 1);
	reply(11);
	{
		uint8_t indication[18] = { 4, 0, 0, 0x2e, 0, 11, 0, 1, 8, 0, 1, 1, 2, 3, 4, 5, 0, 6 };
		uint8_t id = 0, state = 0;

		assert(!hakios_voice_call_info(&id, &state));
		receive_callback(callback_context, 7, 0x1001, indication, sizeof(indication));
		assert(hakios_voice_call_info(&id, &state) && id == 1 && state == 2);
	}
	hakios_voice_close();
	assert(closes == 2);

	status_enabled = true;
	control_enabled = false;
	service_filter = 0;
	message_filter = 0x1e;
	hakios_voice_open(&ops);
	announce(0x09, 0x1001);
	announce(0x21, 0x1002);
	announce(0x12, 0x1003);
	hakios_voice_poll();
	assert(sends == 12);
	hakios_voice_close();
	assert(closes == 3);

	service_filter = 0x09;
	hakios_voice_open(&ops);
	announce(0x09, 0x1001);
	announce(0x21, 0x1002);
	announce(0x12, 0x1003);
	hakios_voice_poll();
	assert(sends == 13 && sent[12].peer == 0x1001);
	assert(sent[12].bytes[3] == 0x1e && sent[12].bytes[4] == 0 && sent[12].length == 7);
	reply(12);
	hakios_voice_close();
	assert(closes == 4);

	status_enabled = true;
	control_enabled = false;
	service_filter = 0x21;
	message_filter = 0x20;
	hakios_voice_set_snapshot(snapshot);
	hakios_voice_open(&ops);
	announce(0x09, 0x1001);
	announce(0x21, 0x1002);
	announce(0x12, 0x1003);
	hakios_voice_poll();
	assert(sends == 13 && snapshots == 0);
	fake_ms += 2001;
	hakios_voice_data_ready(true);
	hakios_voice_poll();
	assert(sends == 14 && sent[13].peer == 0x1002 && snapshots == 1);
	assert(sent[13].bytes[3] == 0x20 && sent[13].bytes[4] == 0 && sent[13].length == 7);
	assert(strcmp(snapshot_reason, "before IMSA registration query") == 0);
	fake_ms += 2001;
	hakios_voice_poll();
	assert(sends == 14 && snapshots == 1);
	reply(13);
	hakios_voice_close();
	hakios_voice_set_snapshot(NULL);
	assert(closes == 5);

	status_enabled = true;
	control_enabled = false;
	service_filter = 0x12;
	message_filter = 0x90;
	hakios_voice_set_snapshot(snapshot);
	hakios_voice_open(&ops);
	announce(0x09, 0x1001);
	announce(0x21, 0x1002);
	announce(0x12, 0x1003);
	hakios_voice_poll();
	assert(sends == 14 && snapshots == 1);
	fake_ms += 2001;
	hakios_voice_data_ready(true);
	hakios_voice_poll();
	assert(sends == 15 && snapshots == 2);
	assert(sent[14].length == 14 && sent[14].bytes[3] == 0x98 && sent[14].bytes[4] == 0);
	assert(sent[14].bytes[5] == 7 && sent[14].bytes[6] == 0 && sent[14].bytes[7] == 1);
	assert(sent[14].bytes[8] == 4 && sent[14].bytes[9] == 0);
	assert(memcmp(sent[14].bytes + 10, (const uint8_t[]){ 0, 0, 0, 0 }, 4) == 0);
	assert(strcmp(snapshot_reason, "before IMS Bind") == 0);
	reply(14);
	fake_ms += 2001;
	hakios_voice_poll();
	assert(sends == 16 && snapshots == 3);
	assert(sent[15].length == 7 && sent[15].bytes[3] == 0x90 && sent[15].bytes[4] == 0);
	assert(strcmp(snapshot_reason, "before IMS query") == 0);
	reply(15);
	fake_ms += 2001;
	hakios_voice_poll();
	assert(sends == 16 && snapshots == 3);
	hakios_voice_close();
	hakios_voice_set_snapshot(NULL);
	assert(closes == 6);

	service_filter = 0x12;
	message_filter = 0x98;
	hakios_voice_set_snapshot(snapshot);
	hakios_voice_open(&ops);
	announce(0x09, 0x1001);
	announce(0x21, 0x1002);
	announce(0x12, 0x1003);
	hakios_voice_data_ready(true);
	hakios_voice_poll();
	assert(sends == 17 && snapshots == 4);
	assert(sent[16].length == 14 && sent[16].bytes[3] == 0x98 && sent[16].bytes[4] == 0);
	reply(16);
	fake_ms += 2001;
	hakios_voice_poll();
	assert(sends == 17 && snapshots == 4);
	hakios_voice_close();
	hakios_voice_set_snapshot(NULL);
	assert(closes == 7);
	puts("voice-test: discovery, control, indications, stale responses, filters, readiness, snapshots, one-shot IMSA, IMS Bind-before-query and Bind-only mode verified");
	return 0;
}
