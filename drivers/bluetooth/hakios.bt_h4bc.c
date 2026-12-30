/*
 * Bluetooth H4BC / Skywalk bridge for stock iOS bluetoothd.
 *
 * Adapted from oosexgang/hakios-xnu-kernel (drivers/board/bt_host.c), after HakiOS's MediaTek
 * port (hakios-mt6768) and frxncyyy/ios-denniz piece 0721, all Apple Public Source License 2.0.
 *
 * What iOS bluetoothd opens (verified on iOS 16.5 and Darwin 26/27):
 *   - IORegistry service "bluetooth" (hakios.bt_identity.cpp): local-mac-address,
 *     transport-encoding = 3 ("H4BC"), transport-speed = 3000000
 *   - kernel control com.apple.uart.sk.bluetooth (PF_SYSTEM, SOCK_STREAM): getsockopt
 *     0x40105412 returns the UUID of a Skywalk kernel pipe (whole H4 packets, one per slot),
 *     plus 72-byte arm64 termios TIOCGETA/TIOCSETA*
 *   - /dev/btwake, /dev/btreset, /dev/btpoweroff (stub character nodes; first writes logged)
 *
 * Single-threaded UART integration: hakios.bt.c keeps exclusive ownership of the GENI UART and
 * calls hakios_bt_h4bc_step() / hakios_bt_h4bc_rx() from its existing poll loop.
 */
#include <kern/clock.h>
#include <kern/locks.h>
#include <libkern/libkern.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/ioctl.h>
#include <sys/kern_control.h>
#include <sys/kpi_mbuf.h>
#include <sys/proc.h>
#include <sys/random.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <sys/ttycom.h>
#include <sys/uio.h>
#include <skywalk/os_skywalk_private.h>

#include "hakios.bt_hci.h"
#include "hakios.bt_queue.h"

extern bool HakiosBluetoothIdentityH4BC(const uint8_t *address, bool ready);
extern int hakios_bt_h4bc_start(const char *name, const uint8_t address[6]);
extern void hakios_bt_h4bc_stop(void);
extern int hakios_bt_h4bc_rx(const uint8_t *packet, size_t size);
extern int hakios_bt_h4bc_step(int (*send_fn)(const uint8_t *packet, size_t size));

#define h4bc_say(fmt, ...) printf("bt: h4bc: " fmt, ##__VA_ARGS__)

static bool h4bc_active;
static uint32_t quirks = BT_Q_DEFAULT;
static uint32_t trace;
static uint32_t said;
static uint32_t trace_some;

static int
bt_h4bc_trace_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2, oidp)
	uint32_t left = trace > said ? trace - said : 0;
	int error = sysctl_handle_int(oidp, &left, 0, req);

	if (error == 0 && req->newptr != USER_ADDR_NULL) {
		trace_some = 1;
		said = 0;
		trace = left;
	}
	return error;
}
SYSCTL_DECL(_kern_hakios);
SYSCTL_PROC(_kern_hakios, OID_AUTO, bt_trace, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, bt_h4bc_trace_sysctl, "I",
    "Bluetooth H4BC: next N HCI packets logged (advertising reports omitted)");

static void
trace_packet(char way, const uint8_t *p, unsigned n)
{
	char line[3 * 24 + 1];
	unsigned at = 0;

	if (said >= trace) {
		return;
	}
	if (trace_some && n >= 4 && p[0] == BT_H4_EVENT && p[1] == 0x3e && (p[3] == 0x02 || p[3] == 0x0d)) {
		return;
	}
	said++;
	for (unsigned i = 0; i < n && i < 24; i++) {
		at += (unsigned)snprintf(line + at, sizeof(line) - at, "%02x ", p[i]);
	}
	h4bc_say("%c#%u %u bytes: %s%s\n", way, said, n, line, n > 24 ? "..." : "");
}

static LCK_GRP_DECLARE(bt_h4bc_lck_grp, "hakios-bt-h4bc");
static LCK_MTX_DECLARE(bt_h4bc_lock, &bt_h4bc_lck_grp);

static uint8_t tx_bytes[16384], rx_bytes[32768];
static struct bt_line tx_line = { tx_bytes, sizeof(tx_bytes), 0 };
static struct bt_ring rx_ring_queue = { rx_bytes, sizeof(rx_bytes), 0, 0 };
static uint32_t tx_dropped, rx_dropped, answered_here, sent, received, acl_tx, acl_rx;
static uint32_t bt_h4bc_control_id;

SYSCTL_UINT(_kern_hakios, OID_AUTO, bt_h4bc_control_id, CTLFLAG_RD | CTLFLAG_LOCKED,
    &bt_h4bc_control_id, 0, "registered com.apple.uart.sk.bluetooth controller id");

static char bt_status_str[384] = "idle";
SYSCTL_STRING(_kern_hakios, OID_AUTO, bt_status, CTLFLAG_RD | CTLFLAG_LOCKED,
    bt_status_str, 0, "BT H4BC counters and sanitized recent link/pairing events");

#define BT_PAIR_RING 14
static struct {
	char dir;
	uint16_t code;
	uint8_t status;
	uint8_t extra;
	uint8_t d0, d1, d2;
	uint32_t dt_ms;
} bt_pair_ring[BT_PAIR_RING];
static uint32_t bt_pair_idx;
static uint32_t bt_pair_logged;
static uint64_t bt_pair_last_at;

static bool channel_open;
static void
bt_status_format(void)
{
	int off = snprintf(bt_status_str, sizeof(bt_status_str),
	    "tx=%u rx=%u acl=%u/%u local=%u td=%u rd=%u open=%u pair=[",
	    sent, received, acl_tx, acl_rx, answered_here, tx_dropped, rx_dropped, channel_open ? 1u : 0u);
	uint32_t n = bt_pair_idx < BT_PAIR_RING ? bt_pair_idx : BT_PAIR_RING;
	uint32_t start = bt_pair_idx > BT_PAIR_RING ? bt_pair_idx - BT_PAIR_RING : 0;
	for (uint32_t i = 0; i < n && off < (int)sizeof(bt_status_str) - 32; i++) {
		unsigned k = (start + i) % BT_PAIR_RING;
		if (bt_pair_ring[k].extra) {
			off += snprintf(bt_status_str + off, sizeof(bt_status_str) - (size_t)off,
			    "%s%c%x(%u,%u,%u)+%u", i ? " " : "", bt_pair_ring[k].dir, bt_pair_ring[k].code,
			    bt_pair_ring[k].d0, bt_pair_ring[k].d1, bt_pair_ring[k].d2, bt_pair_ring[k].dt_ms);
		} else {
			off += snprintf(bt_status_str + off, sizeof(bt_status_str) - (size_t)off,
			    "%s%c%x:%x+%u", i ? " " : "", bt_pair_ring[k].dir, bt_pair_ring[k].code,
			    bt_pair_ring[k].status, bt_pair_ring[k].dt_ms);
		}
	}
	if (off < (int)sizeof(bt_status_str) - 2) {
		bt_status_str[off++] = ']';
		bt_status_str[off] = '\0';
	}
}

/* Record only opcode/event/status/IO-cap/delta-ms for link & SSP events (zero MACs, keys, passkeys, or names). */
static void
bt_note_event(char dir, const uint8_t *pkt, unsigned len)
{
	uint16_t code = 0;
	uint8_t st = 0xff, extra = 0, d0 = 0, d1 = 0, d2 = 0;
	bool keep = false;

	if (pkt == NULL || len < 3) {
		return;
	}
	if (dir == '>' && pkt[0] == 1 && len >= 4) {
		code = (uint16_t)(pkt[1] | (pkt[2] << 8));
		switch (code) {
		case 0x0405: case 0x0406: case 0x0409: case 0x040a: case 0x040b: case 0x040c:
		case 0x0411: case 0x0413: case 0x042c: case 0x042d: case 0x042e: case 0x042f:
		case 0x0430: case 0x0431: case 0x0433: case 0x0434:
			keep = true; st = 0; break;
		case 0x042b:
			/* IO Capability Request Reply: BD_ADDR[6], io, oob, auth */
			keep = true; st = 0;
			if (len >= 13) {
				extra = 1; d0 = pkt[10]; d1 = pkt[11]; d2 = pkt[12];
			}
			break;
		default:
			break;
		}
	} else if (dir == '<' && pkt[0] == 4 && len >= 3) {
		code = pkt[1];
		switch (code) {
		case 0x03: case 0x06: case 0x07: case 0x08: case 0x30: case 0x36:
			keep = true; st = len >= 4 ? pkt[3] : 0xff; break;
		case 0x04: case 0x05: case 0x16: case 0x17: case 0x18:
		case 0x31: case 0x33: case 0x34: case 0x35:
			keep = true;
			st = (code == 0x05 && len >= 7) ? pkt[6] : ((code == 0x18 && len >= 26) ? pkt[25] : 0);
			break;
		case 0x32:
			/* IO Capability Response: BD_ADDR[6], io, oob, auth */
			keep = true; st = 0;
			if (len >= 12) {
				extra = 1; d0 = pkt[9]; d1 = pkt[10]; d2 = pkt[11];
			}
			break;
		case 0x0e:
			/* Record any Command Complete with non-zero error status */
			if (len >= 7 && pkt[6] != 0) {
				keep = true; extra = 1;
				d0 = pkt[5]; d1 = pkt[4]; d2 = pkt[6]; st = pkt[6];
			}
			break;
		case 0x0f:
			if (len >= 7) {
				uint16_t op = (uint16_t)(pkt[5] | (pkt[6] << 8));
				if (pkt[3] != 0 || op == 0x0405 || op == 0x0411 ||
				    (op >= 0x042b && op <= 0x0434)) {
					keep = true;
					st = pkt[3];
					extra = 1; d0 = (uint8_t)(op >> 8); d1 = (uint8_t)(op & 0xff); d2 = pkt[3];
				}
			}
			break;
		default:
			break;
		}
	}
	if (!keep) {
		return;
	}
	uint64_t now = mach_absolute_time(), ns = 0;
	uint32_t dt_ms = 0;
	if (bt_pair_last_at != 0) {
		absolutetime_to_nanoseconds(now - bt_pair_last_at, &ns);
		uint64_t ms = ns / 1000000ull;
		dt_ms = ms > 99999ull ? 99999u : (uint32_t)ms;
	}
	bt_pair_last_at = now;
	unsigned slot = bt_pair_idx % BT_PAIR_RING;
	bt_pair_ring[slot].dir = dir;
	bt_pair_ring[slot].code = code;
	bt_pair_ring[slot].status = st;
	bt_pair_ring[slot].extra = extra;
	bt_pair_ring[slot].d0 = d0;
	bt_pair_ring[slot].d1 = d1;
	bt_pair_ring[slot].d2 = d2;
	bt_pair_ring[slot].dt_ms = dt_ms;
	bt_pair_idx++;
	bt_status_format();
	if (bt_pair_logged < 64) {
		bt_pair_logged++;
		if (extra && (code == 0x0f || code == 0x0e)) {
			h4bc_say("pair: <%02x op=0x%02x%02x st=%#x +%ums\n", code, d0, d1, d2, dt_ms);
		} else if (extra) {
			h4bc_say("pair: %c0x%x io=%u oob=%u auth=%#x +%ums\n", dir, code, d0, d1, d2, dt_ms);
		} else {
			h4bc_say("pair: %c0x%x st=%#x +%ums\n", dir, code, st, dt_ms);
		}
	}
}

/* ---- Skywalk kernel pipe -------------------------------------------------- */

static nexus_controller_t pipe_controller;
static uuid_t pipe_domain, pipe_provider, pipe_instance;
static bool pipe_ready;
static uintptr_t pipe_context;
static kern_channel_ring_t tx_ring, rx_ring;
static kern_pbufpool_t tx_pool, rx_pool;
static bool channel_open;
static bool tx_waiting;

static errno_t pipe_domain_init(__unused kern_nexus_domain_provider_t d) { return 0; }
static void pipe_domain_fini(__unused kern_nexus_domain_provider_t d) { }

static errno_t
pipe_pre_connect(__unused kern_nexus_provider_t p, proc_t who, kern_nexus_t nexus,
    __unused nexus_port_t port, kern_channel_t channel, void **context)
{
	errno_t error = kern_nexus_get_pbufpool(nexus, &tx_pool, &rx_pool);

	*context = channel;
	h4bc_say("channel opened by pid %d (err=%d)\n", proc_pid(who), error);
	return error != 0 ? error : (tx_pool == NULL || rx_pool == NULL) ? ENOMEM : 0;
}

static errno_t
pipe_connected(__unused kern_nexus_provider_t p, __unused kern_nexus_t n, __unused kern_channel_t c)
{
	lck_mtx_lock(&bt_h4bc_lock);
	rx_ring_queue.head = rx_ring_queue.count = 0;
	tx_line.count = 0;
	channel_open = true;
	lck_mtx_unlock(&bt_h4bc_lock);
	return 0;
}

static void pipe_pre_disconnect(__unused kern_nexus_provider_t p, __unused kern_nexus_t n, __unused kern_channel_t c) { }

static void
pipe_disconnected(__unused kern_nexus_provider_t p, __unused kern_nexus_t n, __unused kern_channel_t c)
{
	lck_mtx_lock(&bt_h4bc_lock);
	channel_open = false;
	lck_mtx_unlock(&bt_h4bc_lock);
	h4bc_say("channel closed\n");
}

static errno_t
pipe_ring_init(__unused kern_nexus_provider_t p, __unused kern_nexus_t n, __unused kern_channel_t c,
    kern_channel_ring_t ring, boolean_t is_tx, void **context)
{
	lck_mtx_lock(&bt_h4bc_lock);
	if (is_tx) {
		tx_ring = ring;
	} else {
		rx_ring = ring;
	}
	lck_mtx_unlock(&bt_h4bc_lock);
	*context = ring;
	return 0;
}

static void
pipe_ring_fini(__unused kern_nexus_provider_t p, __unused kern_nexus_t n, kern_channel_ring_t ring)
{
	lck_mtx_lock(&bt_h4bc_lock);
	if (ring == tx_ring) {
		tx_ring = NULL;
	} else if (ring == rx_ring) {
		rx_ring = NULL;
	}
	lck_mtx_unlock(&bt_h4bc_lock);
}

static errno_t
pipe_slot_init(__unused kern_nexus_provider_t p, __unused kern_nexus_t n, __unused kern_channel_ring_t r,
    channel_slot_t slot, __unused uint32_t index, struct kern_slot_prop **properties, void **context)
{
	*properties = NULL;
	*context = slot;
	return 0;
}

static void
pipe_slot_fini(__unused kern_nexus_provider_t p, __unused kern_nexus_t n, __unused kern_channel_ring_t r,
    __unused channel_slot_t s, __unused uint32_t index) { }

static bool
tx_put_locked(const uint8_t *bytes, size_t length)
{
	if (length > tx_line.size || !bt_line_put(&tx_line, bytes, (unsigned)length)) {
		tx_dropped += (uint32_t)length;
		return false;
	}
	return true;
}

static errno_t
pipe_sync_tx(__unused kern_nexus_provider_t p, __unused kern_nexus_t n, kern_channel_ring_t ring, __unused uint32_t flags)
{
	kern_channel_slot_t slot = kern_channel_get_next_slot(ring, NULL, NULL), last = NULL;

	while (slot != NULL) {
		kern_packet_t packet = kern_channel_slot_get_packet(ring, slot);

		if (packet != 0) {
			kern_buflet_t buflet = kern_packet_get_next_buflet(packet, NULL);
			uint8_t *base = buflet != NULL ? kern_buflet_get_data_address(buflet) : NULL;
			uint32_t length = base != NULL ? kern_buflet_get_data_length(buflet) : 0;
			bool room = true;

			if (length > 0) {
				lck_mtx_lock(&bt_h4bc_lock);
				if (length <= tx_line.size && length > tx_line.size - tx_line.count) {
					room = false;
					tx_waiting = true;
				} else {
					(void)tx_put_locked(base + kern_buflet_get_data_offset(buflet), length);
				}
				lck_mtx_unlock(&bt_h4bc_lock);
			}
			if (!room) {
				break;
			}
			(void)kern_channel_slot_detach_packet(ring, slot, packet);
			if (tx_pool != NULL) {
				kern_pbufpool_free(tx_pool, packet);
			}
		}
		last = slot;
		slot = kern_channel_get_next_slot(ring, slot, NULL);
	}
	if (last != NULL) {
		kern_channel_advance_slot(ring, last);
	}
	(void)kern_channel_reclaim(ring);
	return 0;
}

static errno_t
pipe_sync_rx(__unused kern_nexus_provider_t p, __unused kern_nexus_t n, kern_channel_ring_t ring, __unused uint32_t flags)
{
	kern_channel_slot_t slot, last = NULL;

	(void)kern_channel_reclaim(ring);
	slot = kern_channel_get_next_slot(ring, NULL, NULL);
	lck_mtx_lock(&bt_h4bc_lock);
	while (slot != NULL && rx_ring_queue.count > 0 && rx_pool != NULL) {
		kern_packet_t packet = 0;
		kern_buflet_t buflet;
		uint8_t *base;
		unsigned length = bt_ring_next(&rx_ring_queue);

		if (length == 0) {
			(void)bt_ring_take(&rx_ring_queue, NULL);
			break;
		}
		if (kern_pbufpool_alloc_nosleep(rx_pool, 1, &packet) != 0 || packet == 0) {
			break;
		}
		buflet = kern_packet_get_next_buflet(packet, NULL);
		base = buflet != NULL ? kern_buflet_get_data_address(buflet) : NULL;
		if (base == NULL || kern_buflet_get_data_limit(buflet) < length) {
			kern_pbufpool_free(rx_pool, packet);
			(void)bt_ring_take(&rx_ring_queue, NULL);
			rx_dropped++;
			continue;
		}
		(void)bt_ring_take(&rx_ring_queue, base);
		(void)kern_buflet_set_data_offset(buflet, 0);
		(void)kern_buflet_set_data_length(buflet, (uint16_t)length);
		(void)kern_packet_finalize(packet);
		if (kern_channel_slot_attach_packet(ring, slot, packet) != 0) {
			kern_pbufpool_free(rx_pool, packet);
			break;
		}
		last = slot;
		slot = kern_channel_get_next_slot(ring, slot, NULL);
	}
	lck_mtx_unlock(&bt_h4bc_lock);
	if (last != NULL) {
		kern_channel_advance_slot(ring, last);
	}
	return 0;
}

static void
deliver(const uint8_t *packet, unsigned length)
{
	lck_mtx_lock(&bt_h4bc_lock);
	if (!channel_open || !bt_ring_put(&rx_ring_queue, packet, length)) {
		rx_dropped++;
	} else if (rx_ring != NULL) {
		(void)kern_channel_notify(rx_ring, 0);
	}
	lck_mtx_unlock(&bt_h4bc_lock);
}

static void
pipe_unmake(void)
{
	lck_mtx_lock(&bt_h4bc_lock);
	pipe_ready = false;
	lck_mtx_unlock(&bt_h4bc_lock);
	if (pipe_controller != NULL) {
		if (!uuid_is_null(pipe_instance)) {
			(void)kern_nexus_controller_free_provider_instance(pipe_controller, pipe_instance);
			uuid_clear(pipe_instance);
		}
		if (!uuid_is_null(pipe_provider)) {
			(void)kern_nexus_controller_deregister_provider(pipe_controller, pipe_provider);
			uuid_clear(pipe_provider);
		}
		kern_nexus_controller_destroy(pipe_controller);
		pipe_controller = NULL;
	}
	if (!uuid_is_null(pipe_domain)) {
		(void)kern_nexus_deregister_domain_provider(pipe_domain);
		uuid_clear(pipe_domain);
	}
}

static int
pipe_make(void)
{
	nexus_attr_t attributes = NULL;
	errno_t error;
	struct kern_nexus_domain_provider_init domain = {
		.nxdpi_version = KERN_NEXUS_DOMAIN_PROVIDER_CURRENT_VERSION,
		.nxdpi_flags = 0,
		.nxdpi_init = pipe_domain_init,
		.nxdpi_fini = pipe_domain_fini,
	};
	struct kern_nexus_provider_init provider = {
		.nxpi_version = KERN_NEXUS_DOMAIN_PROVIDER_CURRENT_VERSION,
		.nxpi_flags = NXPIF_VIRTUAL_DEVICE,
		.nxpi_pre_connect = pipe_pre_connect,
		.nxpi_connected = pipe_connected,
		.nxpi_pre_disconnect = pipe_pre_disconnect,
		.nxpi_disconnected = pipe_disconnected,
		.nxpi_ring_init = pipe_ring_init,
		.nxpi_ring_fini = pipe_ring_fini,
		.nxpi_slot_init = pipe_slot_init,
		.nxpi_slot_fini = pipe_slot_fini,
		.nxpi_sync_tx = pipe_sync_tx,
		.nxpi_sync_rx = pipe_sync_rx,
		.nxpi_tx_doorbell = NULL,
	};
	struct kern_nexus_init instance = {
		.nxi_version = KERN_NEXUS_CURRENT_VERSION,
		.nxi_flags = 0,
	};

	read_random(&pipe_context, sizeof(pipe_context));
	if ((error = kern_nexus_register_domain_provider(NEXUS_TYPE_KERNEL_PIPE,
	    (const uint8_t *)"board_bt", &domain, sizeof(domain), &pipe_domain)) != 0 ||
	    (error = kern_nexus_controller_create(&pipe_controller)) != 0 ||
	    (error = kern_nexus_attr_create(&attributes)) != 0) {
		h4bc_say("Skywalk pipe create failed (%d)\n", error);
		pipe_unmake();
		return error;
	}
	(void)kern_nexus_attr_set(attributes, NEXUS_ATTR_ANONYMOUS, 1);
	(void)kern_nexus_attr_set(attributes, NEXUS_ATTR_TX_RINGS, 1);
	(void)kern_nexus_attr_set(attributes, NEXUS_ATTR_RX_RINGS, 1);
	(void)kern_nexus_attr_set(attributes, NEXUS_ATTR_TX_SLOTS, 64);
	(void)kern_nexus_attr_set(attributes, NEXUS_ATTR_RX_SLOTS, 128);
	(void)kern_nexus_attr_set(attributes, NEXUS_ATTR_SLOT_BUF_SIZE, 2048);
	error = kern_nexus_controller_register_provider(pipe_controller, pipe_domain,
	    (const uint8_t *)"com.apple.nexus.board_bt", &provider, sizeof(provider), attributes, &pipe_provider);
	kern_nexus_attr_destroy(attributes);
	if (error == 0) {
		error = kern_nexus_controller_alloc_provider_instance(pipe_controller, pipe_provider,
		    (const void *)pipe_context, NULL, &pipe_instance, &instance);
	}
	if (error != 0) {
		h4bc_say("Skywalk pipe register/alloc failed (%d)\n", error);
		pipe_unmake();
		return error;
	}
	lck_mtx_lock(&bt_h4bc_lock);
	pipe_ready = true;
	lck_mtx_unlock(&bt_h4bc_lock);
	return 0;
}

/* ---- kernel control com.apple.uart.sk.bluetooth --------------------------- */

struct program_termios {
	uint64_t c_iflag, c_oflag, c_cflag, c_lflag;
	uint8_t c_cc[20];
	uint8_t padding[4];
	uint64_t c_ispeed, c_ospeed;
};
_Static_assert(sizeof(struct program_termios) == 72, "arm64 program termios size");

#define OPTION_CHANNEL_UUID     0x40105412u
#define OPTION_TIOCGETA         0x40487413u
#define OPTION_TIOCSETA         0x80487414u
#define OPTION_TIOCSETAW        0x80487415u
#define OPTION_TIOCSETAF        0x80487416u

static struct program_termios bt_termios = {
	.c_cflag = CS8 | CREAD | CLOCAL,
	.c_ispeed = 3000000,
	.c_ospeed = 3000000,
};
static kern_ctl_ref control;
static bool client_connected;
static u_int32_t client_unit;

static bool
is_client_locked(u_int32_t unit)
{
	return client_connected && client_unit == unit;
}

static errno_t
control_connect(__unused kern_ctl_ref r, struct sockaddr_ctl *address, __unused void **context)
{
	char name[32] = "";
	u_int32_t had = 0;
	bool busy;

	lck_mtx_lock(&bt_h4bc_lock);
	if (!(busy = client_connected)) {
		client_connected = true;
		client_unit = address->sc_unit;
		tx_line.count = 0;
	} else {
		had = client_unit;
	}
	lck_mtx_unlock(&bt_h4bc_lock);
	proc_selfname(name, sizeof(name));
	if (busy) {
		h4bc_say("com.apple.uart.sk.bluetooth: %s (pid %d, unit %u) refused; unit %u holds it\n",
		    name, proc_selfpid(), address->sc_unit, had);
		return EBUSY;
	}
	h4bc_say("com.apple.uart.sk.bluetooth connected by %s (pid %d, unit %u)\n",
	    name, proc_selfpid(), address->sc_unit);
	return 0;
}

static errno_t
control_disconnect(__unused kern_ctl_ref r, u_int32_t unit, __unused void *context)
{
	bool was;

	lck_mtx_lock(&bt_h4bc_lock);
	if ((was = is_client_locked(unit))) {
		client_connected = false;
	}
	lck_mtx_unlock(&bt_h4bc_lock);
	if (was) {
		h4bc_say("unit %u disconnected (tx=%u rx=%u local=%u)\n",
		    unit, sent, received, answered_here);
	}
	return 0;
}

static errno_t
control_send(__unused kern_ctl_ref r, u_int32_t unit, __unused void *context, mbuf_t m, __unused int flags)
{
	errno_t error = 0;
	size_t total = 0;

	for (mbuf_t part = m; part != NULL; part = mbuf_next(part)) {
		total += mbuf_len(part);
	}
	lck_mtx_lock(&bt_h4bc_lock);
	if (!is_client_locked(unit)) {
		error = ENOTCONN;
	} else if (total > tx_line.size - tx_line.count) {
		tx_dropped += (uint32_t)total;
		error = ENOBUFS;
	} else {
		for (mbuf_t part = m; part != NULL; part = mbuf_next(part)) {
			(void)bt_line_put(&tx_line, mbuf_data(part), (unsigned)mbuf_len(part));
		}
	}
	lck_mtx_unlock(&bt_h4bc_lock);
	mbuf_freem(m);
	return error;
}

static errno_t
control_setopt(__unused kern_ctl_ref r, u_int32_t unit, __unused void *context, int option, void *data, size_t length)
{
	uint32_t o = (uint32_t)option;
	errno_t error = 0;

	lck_mtx_lock(&bt_h4bc_lock);
	if (!is_client_locked(unit)) {
		error = ENOTCONN;
	} else if ((o == OPTION_TIOCSETA || o == OPTION_TIOCSETAW || o == OPTION_TIOCSETAF) &&
	    data != NULL && length == sizeof(bt_termios)) {
		memcpy(&bt_termios, data, sizeof(bt_termios));
	}
	lck_mtx_unlock(&bt_h4bc_lock);
	return error;
}

static errno_t
control_getopt(__unused kern_ctl_ref r, u_int32_t unit, __unused void *context, int option, void *data, size_t *length)
{
	uint32_t o = (uint32_t)option;
	errno_t error = 0;

	lck_mtx_lock(&bt_h4bc_lock);
	if (!is_client_locked(unit)) {
		error = ENOTCONN;
		*length = 0;
	} else if (o == OPTION_CHANNEL_UUID && data != NULL && *length >= sizeof(uuid_t) && pipe_ready) {
		memcpy(data, pipe_instance, sizeof(uuid_t));
		*length = sizeof(uuid_t);
	} else if (o == OPTION_TIOCGETA && data != NULL && *length >= sizeof(bt_termios)) {
		memcpy(data, &bt_termios, sizeof(bt_termios));
		*length = sizeof(bt_termios);
	} else {
		*length = 0;
	}
	lck_mtx_unlock(&bt_h4bc_lock);
	return error;
}

static int
control_register(void)
{
	struct kern_ctl_reg reg;
	errno_t error;

	bzero(&reg, sizeof(reg));
	strlcpy(reg.ctl_name, "com.apple.uart.sk.bluetooth", sizeof(reg.ctl_name));
	reg.ctl_flags = CTL_FLAG_REG_SOCK_STREAM;
	reg.ctl_sendsize = 65536;
	reg.ctl_recvsize = 65536;
	reg.ctl_connect = control_connect;
	reg.ctl_disconnect = control_disconnect;
	reg.ctl_send = control_send;
	reg.ctl_setopt = control_setopt;
	reg.ctl_getopt = control_getopt;
	if ((error = ctl_register(&reg, &control)) != 0) {
		h4bc_say("ctl_register com.apple.uart.sk.bluetooth failed (%d)\n", error);
		control = NULL;
		return error;
	}
	bt_h4bc_control_id = reg.ctl_id;
	return 0;
}

/* ---- /dev/btwake, /dev/btreset, /dev/btpoweroff --------------------------- */

static int node_open(__unused dev_t d, __unused int f, __unused int t, __unused struct proc *p) { return 0; }
static int node_close(__unused dev_t d, __unused int f, __unused int t, __unused struct proc *p) { return 0; }
static int node_read(__unused dev_t d, __unused struct uio *u, __unused int f) { return 0; }
static const char *const node_names[] = { "btwake", "btreset", "btpoweroff" };

static int
node_write(dev_t dev, struct uio *uio, __unused int f)
{
	static unsigned node_said;
	uint8_t bytes[8];
	user_ssize_t length = uio_resid(uio);
	int error = 0;

	if (length > 0 && node_said < 40) {
		size_t n = length < (user_ssize_t)sizeof(bytes) ? (size_t)length : sizeof(bytes);

		if ((error = uiomove((caddr_t)bytes, (int)n, uio)) == 0) {
			node_said++;
			h4bc_say("bluetoothd wrote %lld bytes to /dev/%s (first=%02x)\n",
			    (long long)length, minor(dev) < 3 ? node_names[minor(dev)] : "?", bytes[0]);
		}
	}
	uio_setresid(uio, 0);
	return error;
}

static int node_select(__unused dev_t d, __unused int w, __unused void *wql, __unused struct proc *p) { return 1; }

static int
node_ioctl(__unused dev_t dev, u_long command, caddr_t data, __unused int flag, __unused struct proc *p)
{
	switch (command) {
	case TIOCGETA: {
		struct termios *t = (struct termios *)(void *)data;

		bzero(t, sizeof(*t));
		t->c_cflag = CS8 | CREAD | CLOCAL | HUPCL;
		t->c_ispeed = t->c_ospeed = 3000000;
		return 0;
	}
	case TIOCSETA: case TIOCSETAW: case TIOCSETAF: case TIOCEXCL: case TIOCNXCL: case TIOCSDTR: case TIOCCDTR:
	case TIOCMBIS: case TIOCMBIC: case TIOCMSET: case TIOCFLUSH: case TIOCSBRK: case TIOCCBRK: case TIOCDRAIN:
	case FIONBIO: case FIOASYNC:
		return 0;
	case TIOCMGET:
		*(int *)(void *)data = TIOCM_CTS | TIOCM_DSR | TIOCM_CAR | TIOCM_RTS | TIOCM_DTR;
		return 0;
	case FIONREAD:
		*(int *)(void *)data = 0;
		return 0;
	default:
		return ENOTTY;
	}
}

static const struct cdevsw node_cdevsw = {
	.d_open = node_open, .d_close = node_close, .d_read = node_read, .d_write = node_write,
	.d_ioctl = node_ioctl, .d_stop = eno_stop, .d_reset = eno_reset, .d_select = node_select,
	.d_mmap = eno_mmap, .d_strategy = eno_strat, .d_type = 0,
};

static int node_major = -1;
static void *node_handles[3];

static void
nodes_remove(void)
{
	for (unsigned i = 0; i < 3; i++) {
		if (node_handles[i] != NULL) {
			devfs_remove(node_handles[i]);
			node_handles[i] = NULL;
		}
	}
	if (node_major >= 0) {
		(void)cdevsw_remove(node_major, &node_cdevsw);
		node_major = -1;
	}
}

static int
nodes_make(void)
{
	if ((node_major = cdevsw_add(-1, &node_cdevsw)) < 0) {
		h4bc_say("cdevsw_add for /dev/btwake failed\n");
		return ENXIO;
	}
	for (unsigned i = 0; i < 3; i++) {
		node_handles[i] = devfs_make_node(makedev(node_major, i), DEVFS_CHAR,
		    UID_ROOT, GID_WHEEL, 0666, "%s", node_names[i]);
		if (node_handles[i] == NULL) {
			h4bc_say("devfs_make_node /dev/%s failed\n", node_names[i]);
			nodes_remove();
			return ENXIO;
		}
	}
	return 0;
}

/* ---- packet translation & single-threaded UART pump ----------------------- */

static uint8_t to_controller[BT_H4_MOST], rx_scratch[BT_H4_MOST], answer[300], translated[300];
#define PENDING 4
static struct { uint16_t sent, asked; } pending[PENDING];
static uint32_t translations;

static struct bt_adv adv;
static uint8_t adv_command[16], adv_held[64];
static unsigned adv_command_len, adv_held_length;
static bool adv_command_pending;
static uint64_t last_stats_at;
static uint32_t last_sent, last_received;

int
hakios_bt_h4bc_start(const char *name, const uint8_t address[6])
{
	int error;

	if (h4bc_active) {
		return EBUSY;
	}
	PE_parse_boot_argn("bt_quirks", &quirks, sizeof(quirks));
	PE_parse_boot_argn("bt_trace", &trace, sizeof(trace));
	if ((error = nodes_make()) != 0) {
		return error;
	}
	if ((error = pipe_make()) != 0) {
		nodes_remove();
		return error;
	}
	if ((error = control_register()) != 0) {
		pipe_unmake();
		nodes_remove();
		return error;
	}
	if (!HakiosBluetoothIdentityH4BC(address, true)) {
		(void)ctl_deregister(control);
		control = NULL;
		bt_h4bc_control_id = 0;
		pipe_unmake();
		nodes_remove();
		return ENXIO;
	}
	bzero(pending, sizeof(pending));
	bzero(&adv, sizeof(adv));
	adv_command_len = adv_held_length = 0;
	adv_command_pending = false;
	sent = received = acl_tx = acl_rx = answered_here = tx_dropped = rx_dropped = translations = 0;
	bt_pair_idx = bt_pair_logged = 0;
	bt_pair_last_at = 0;
	bzero(bt_pair_ring, sizeof(bt_pair_ring));
	bt_status_format();
	last_sent = last_received = 0;
	last_stats_at = mach_absolute_time();
	h4bc_active = true;
	h4bc_say("%s exposed as H4BC: service \"bluetooth\" (encoding=3), /dev/btwake, Skywalk pipe, "
	    "com.apple.uart.sk.bluetooth (id=%u, bt_quirks=%#x)\n", name, bt_h4bc_control_id, quirks);
	return 0;
}

void
hakios_bt_h4bc_stop(void)
{
	if (!h4bc_active) {
		return;
	}
	h4bc_active = false;
	if (control != NULL) {
		(void)ctl_deregister(control);
		control = NULL;
		bt_h4bc_control_id = 0;
	}
	pipe_unmake();
	nodes_remove();
	bt_status_format();
	h4bc_say("stopped (%s)\n", bt_status_str);
}

int
hakios_bt_h4bc_rx(const uint8_t *packet, size_t size)
{
	unsigned len;

	if (!h4bc_active || packet == NULL || size == 0 || size > sizeof(rx_scratch)) {
		return -1;
	}
	memcpy(rx_scratch, packet, size);
	len = (unsigned)size;
	received++;
	if (rx_scratch[0] == BT_H4_ACL) acl_rx++;
	trace_packet('<', rx_scratch, len);
	bt_note_event('<', rx_scratch, len);
	for (unsigned slot = 0; slot < PENDING; slot++) {
		if (pending[slot].sent != 0 && bt_untranslate(rx_scratch, len, pending[slot].sent, pending[slot].asked)) {
			pending[slot].sent = 0;
			break;
		}
	}
	if (quirks & BT_Q_ADV_ADDRESS) {
		unsigned c = 0;
		int what = bt_adv_answer(&adv, rx_scratch, len, adv_command, sizeof(adv_command), &c);

		if (what == BT_ADV_HOLD && len <= sizeof(adv_held)) {
			memcpy(adv_held, rx_scratch, len);
			adv_held_length = len;
			adv_command_len = c;
			adv_command_pending = true;
			if (adv.given <= 8) {
				h4bc_say("adv set %u created; deferring random address write\n", adv_command[4]);
			}
			return 0;
		} else if (what == BT_ADV_HOLD) {
			adv.giving = false;
		} else if (what == BT_ADV_RELEASE) {
			if (rx_scratch[6] != 0) {
				h4bc_say("adv set %u refused address: status %#x\n", adv_command[4], rx_scratch[6]);
			}
			if (adv_held_length != 0) {
				deliver(adv_held, adv_held_length);
				adv_held_length = 0;
			}
			return 0;
		}
	}
	len = bt_rewrite(rx_scratch, len, quirks);
	if (len > 0) {
		deliver(rx_scratch, len);
	}
	return 0;
}

int
hakios_bt_h4bc_step(int (*send_fn)(const uint8_t *packet, size_t size))
{
	uint64_t now, ns;

	if (!h4bc_active || send_fn == NULL) {
		return 0;
	}
	/* Periodic stats every 10s when active. */
	now = mach_absolute_time();
	absolutetime_to_nanoseconds(now - last_stats_at, &ns);
	if (ns >= 10 * NSEC_PER_SEC && (sent != last_sent || received != last_received)) {
		bt_status_format();
		h4bc_say("tx=%u rx=%u local=%u tx_drop=%u rx_drop=%u channel=%s\n",
		    sent, received, answered_here, tx_dropped, rx_dropped, channel_open ? "open" : "closed");
		last_stats_at = now;
		last_sent = sent;
		last_received = received;
	}
	/* Send deferred advertising-set random address command first. */
	if (adv_command_pending) {
		adv_command_pending = false;
		trace_packet('~', adv_command, adv_command_len);
		if (send_fn(adv_command, adv_command_len) == 0) {
			sent++;
		} else {
			adv.giving = false;
			if (adv_held_length != 0) {
				deliver(adv_held, adv_held_length);
				adv_held_length = 0;
			}
		}
		return 1;
	}
	/* Process one packet per call so the caller interleaves RX polling between TX bursts. */
	{
		unsigned have;
		uint8_t first;
		int n, length;

		lck_mtx_lock(&bt_h4bc_lock);
		have = tx_line.count;
		first = tx_bytes[0];
		n = bt_line_take(&tx_line, to_controller, sizeof(to_controller), &tx_dropped);
		if (n != 0 && tx_waiting && tx_ring != NULL) {
			tx_waiting = false;
			(void)kern_channel_notify(tx_ring, 0);
		}
		lck_mtx_unlock(&bt_h4bc_lock);
		if (n < 0) {
			h4bc_say("dropped %u host bytes starting with %#x\n", have, first);
			return 1;
		}
		if (n == 0) {
			return 0;
		}
		trace_packet('>', to_controller, (unsigned)n);
		bt_note_event('>', to_controller, (unsigned)n);
		{
			uint16_t asked = 0;
			unsigned t = bt_translate(to_controller, (unsigned)n, quirks, translated, sizeof(translated), &asked);

			if (t > 0) {
				unsigned slot = 0;

				while (slot < PENDING && pending[slot].sent != 0) {
					slot++;
				}
				if (slot == PENDING) {
					slot = translations % PENDING;
				}
				pending[slot].sent = (uint16_t)(translated[1] | translated[2] << 8);
				pending[slot].asked = asked;
				if (translations++ < 4) {
					h4bc_say("translated 0x%04x -> HCI 0x%04x\n", asked, pending[slot].sent);
				}
				trace_packet('~', translated, t);
				if (send_fn(translated, t) == 0) {
					sent++;
				} else {
					pending[slot].sent = 0;
				}
				return 1;
			}
		}
		if ((length = (int)bt_answer_here(to_controller, (unsigned)n, quirks, answer, sizeof(answer))) > 0) {
			answered_here++;
			trace_packet('=', answer, (unsigned)length);
			deliver(answer, (unsigned)length);
		} else if (send_fn(to_controller, (unsigned)n) == 0) {
			sent++;
			if (to_controller[0] == BT_H4_ACL) acl_tx++;
			if (quirks & BT_Q_ADV_ADDRESS) {
				bt_adv_sent(&adv, to_controller, (unsigned)n);
			}
		} else {
			lck_mtx_lock(&bt_h4bc_lock);
			tx_dropped += (unsigned)n;
			lck_mtx_unlock(&bt_h4bc_lock);
		}
		return 1;
	}
}
