// SPDX-License-Identifier: BSD-2-Clause
// The cellular bridge: the IOKit side of Apple's PCIe baseband (AppleBaseband, AppleBasebandPCIControl and one
// AppleBasebandPCIInterface per channel, with the user-client classes the sandbox knows them by) over this SoC's modem. ABM and
// BBUpdater talk to these as to an MHI modem; the QMUX channels go to the modem's QMI services over QRTR (coachz_bb_qmux.h), the
// sahara channel is answered by a device end that reads and drops the firmware it is offered (coachz_bb_sahara.h), and the board
// methods are answered by coachz_bb_control.h. mars variant: gated by the explicit hand-off latch.
//
// Threads: the Wi-Fi thread owns QRTR (bsd/dev/coachz_wifi.c): it hands modem messages to coachz_baseband_qrtr and sends what
// coachz_baseband_poll gives it. User threads only queue. One lock covers the bridge state and the queues; user memory is copied
// outside it, and asynchronous reads complete on a thread call.
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>
#include <kern/thread_call.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>

#include "hakios.mars_qbb_upstream_qmux.h"
#include "hakios.mars_qbb_upstream_sahara.h"
#include "hakios.mars_qbb_upstream_control.h"
#include "hakios.mars_qbb_upstream_channels.h"
#include "hakios.mars_qbb_upstream_data.h"
#include "hakios.mars_qbb_upstream_pdp.h"
#include "hakios.mars_qbb_upstream_esim.h"

#define BB_FRAME_MAX (64u * 1024u)       // one read or write: a QMUX frame, a SAHARA packet or a READ_DATA answer
// Frames waiting for ABM, per channel. At boot the 53 clients' registrations and indications arrive faster than ABM reads; with 64 the
// queue overflowed every boot (5 to 22 frames), a lost VOICE answer made CommCenter reset the baseband (ATCS_TIMEOUT) and lost UIM and
// NAS frames left the SIM and registration state stale until the SIM was reinserted. A dropped frame is a lost answer: keep room.
#define BB_QUEUE 1024u
#define BB_READS 8u                      // asynchronous reads waiting for a frame, per channel
#define BB_TX 64u                        // QMI messages waiting for the Wi-Fi thread
#define BB_SYNC_READ_SECONDS 30u

// Which SAHARA images the device end asks for. SBL1 (Qualcomm image id 0x15) is the first image a boot loader requests; the rest of
// a Mav16 boot (rpm, tz, apps, acdb, mba, qdsp6sw in the bbfw) follow once BBUpdater's log shows how it takes this one.
static const uint32_t bb_sahara_images[] = { 0x15 };

namespace {
struct bb_frame { uint32_t len; uint8_t *data; };
struct bb_read { OSAsyncReference64 reference; IOMemoryDescriptor *memory; uint32_t len; void *owner; };
struct bb_channel {
  bb_frame frames[BB_QUEUE];
  uint32_t head, count;
  bb_read reads[BB_READS];
  uint32_t reads_waiting;
  void *owner;
  uint32_t opens, frames_in, frames_out, frames_dropped, bytes_in, bytes_out;
};
struct bb_tx { uint32_t local_port, node, port, len; uint8_t *data; };
}

static IOLock *bb_lock;
static thread_call_t bb_complete_call;
static struct cbq_bridge bb_qmux;
static struct cbs_device bb_sahara;
static struct cbc_state bb_control;
static bb_channel bb_ch[CBH_PUBLISHED];
static bb_tx bb_txq[BB_TX];
static uint32_t bb_tx_head, bb_tx_count, bb_tx_dropped;
static void (*bb_send)(uint32_t local_port, uint32_t node, uint32_t port, const void *message, uint32_t length);
static void (*bb_del_client)(uint32_t local_port);
static int bb_published;
static uint32_t bb_private_seen[64], bb_private_count, bb_ctl_logged;
static uint8_t bb_out[BB_FRAME_MAX];     // answers built under the lock
static struct cbp_client bb_pdp_clients[CBQ_MAX_CLIENTS];
static uint32_t bb_pdp_owners[CBQ_MAX_CLIENTS];
static struct cbd_setup bb_data;         // the data port setup ModemManager runs for IPA (coachz_bb_data.h)
static int bb_data_slot[2] = { -1, -1 }; // the bridge's own DPM and WDA clients
static uint32_t bb_endpoint_fixes, bb_activations;
static uint8_t bb_fix[2048];
static struct cbe bb_esim;
static int bb_esim_slot = -1;
static bb_tx bb_uim_held[BB_TX];
static uint32_t bb_uim_head, bb_uim_count;
static uint8_t bb_uim_cid[BB_TX];
static uint8_t *bb_esim_in, *bb_esim_resp;
#define BB_ESIM_BYTES (1024u * 1024u)

static uint32_t bb_now_ms(void)
{
  uint64_t ticks, ns;
  clock_get_uptime(&ticks);
  absolutetime_to_nanoseconds(ticks, &ns);
  return (uint32_t)(ns / 1000000u);
}

extern "C" {
int coachz_baseband_enabled(void);
int coachz_baseband_configure(void (*send)(uint32_t, uint32_t, uint32_t, const void *, uint32_t), void (*del_client)(uint32_t));
void coachz_baseband_new_server(uint32_t service, uint32_t version_instance, uint32_t node, uint32_t port);
void coachz_baseband_del_server(uint32_t service, uint32_t node, uint32_t port);
int coachz_baseband_qrtr(uint32_t dst_port, uint32_t src_node, uint32_t src_port, const void *body, uint32_t size);
void coachz_baseband_poll(void);
void coachz_baseband_report(unsigned second);
}

// mars variant: no reference device-tree lookup. Only the explicit hand-off
// latch can make the bridge eligible; enabling is a separate integration act.
extern "C" int mars_qbb_gate_enabled(void);
extern "C" int coachz_baseband_enabled(void)
{
  return mars_qbb_gate_enabled() ? 1 : 0;
}

// ------------------------------------------------------------------ queues (bb_lock held)
static void bb_complete(thread_call_param_t, thread_call_param_t);

#include <stdarg.h>
extern "C" void loader_log_putc(char c);
static void
bb_ring(const char *format, ...)
{
  char line[256];
  va_list ap;
  va_start(ap, format);
  vsnprintf(line, sizeof(line), format, ap);
  va_end(ap);
  for (const char *c = line; *c; c++) loader_log_putc(*c);
}

struct bb_call_rec {
  uint32_t sel;
  int res;
  uint64_t in0;
  uint64_t in1;
  uint64_t out0;
  uint8_t nin;
  uint8_t nout;
};
#define BB_HIST_MAX 96u
static struct bb_call_rec bb_hist[BB_HIST_MAX];
static uint32_t bb_hist_n;
static uint32_t bb_hist_last_reported;
static uint32_t bb_uc_mask;
static uint32_t bb_ch_match_n;

static void bb_init(void)
{
  if (bb_lock) return;
  bb_lock = IOLockAlloc();
  bb_complete_call = thread_call_allocate(bb_complete, nullptr);
  cbq_init(&bb_qmux);
  bb_esim_in = static_cast<uint8_t *>(IOMallocData(BB_ESIM_BYTES));
  bb_esim_resp = static_cast<uint8_t *>(IOMallocData(BB_ESIM_BYTES));
  cbe_init(&bb_esim, bb_esim_in, bb_esim_in ? BB_ESIM_BYTES : 0,
           bb_esim_resp, bb_esim_resp ? BB_ESIM_BYTES : 0);
  // Read-only eUICC answers (coachz_bb_esim.h): preserve 16 KiB per entry.
  const uint32_t cache_bytes = CBE_CACHE_ENTRIES * 16384u;
  uint8_t *cache = static_cast<uint8_t *>(IOMallocData(cache_bytes));
  cbe_set_cache(&bb_esim, cache, cache ? cache_bytes : 0);
  cbc_init(&bb_control);
  cbs_init(&bb_sahara, bb_sahara_images, sizeof bb_sahara_images / sizeof bb_sahara_images[0], 0x10000);
}

// Probe: QMI header fields of each message (service, type, message, transaction, length, QMI error), never TLV contents, so no APN,
// ICCID, APDU or address reaches the log. UIM, VINYL and WDS print every message; other services the first 6 of a kind, then each
// power of two. A budget keeps the log ring from filling; the periodic report says how many lines it held back.
#define BB_TRACE_KINDS 512u
#define BB_TRACE_BUDGET 6000u
static uint64_t bb_trace_key[BB_TRACE_KINDS];
static uint32_t bb_trace_count[BB_TRACE_KINDS], bb_trace_lines, bb_trace_held;



struct bb_dms_ev { uint16_t sec, msg, txn, err; uint8_t dir, type; int8_t mode; };
static struct bb_dms_ev bb_dms_evs[24];
static uint32_t bb_dms_ev_n;
static uint32_t bb_dms_reset_blk;

struct bb_wds_ev { uint16_t sec, msg, txn, err; uint8_t dir, svc, type; };
static struct bb_wds_ev bb_wds_evs[32];
static char bb_wds_prof_log[256];
static uint32_t bb_wds_prof_at, bb_wds_prof_n;
static uint32_t bb_wds_ev_n;
static uint32_t bb_wds_start_n, bb_wds_bind_n, bb_wda_n, bb_dpm_n;

#define BB_WDS_PROBE_PORT (CBQ_PORT_BASE + CBQ_MAX_CLIENTS - 3u)
static volatile uint32_t bb_wds_cmd; /* 1=bind_mux, 2=set_fam4, 3=start_net4, 4=get_settings, 5=stop_net */
static int bb_wp_step_sent;
static uint32_t bb_wp_rx_n;
static int bb_wp_bind_e = -1, bb_wp_fam_e = -1, bb_wp_start_e = -1, bb_wp_set_e = -1, bb_wp_stop_e = -1;
static uint32_t bb_wp_hdl;
static int bb_wp_rsn = -1, bb_wp_vty = -1, bb_wp_vcd = 0;
static int bb_wp_ip4_ok, bb_wp_gw4_ok, bb_wp_dns4_ok, bb_wp_dns4_2_ok, bb_wp_mask4_ok, bb_wp_ip6_ok, bb_wp_apn_len;
static uint32_t bb_wp_ip4, bb_wp_gw4, bb_wp_dns4, bb_wp_dns4_2, bb_wp_mask4, bb_wp_mtu;
static int bb_wp_icmp_sent, bb_wp_tx_ok, bb_wp_tx_n;
static int bb_wp_reasserted, bb_wp_diag_done;
static volatile uint32_t bb_icmp_cmd;
extern "C" bool hakios_ipa_data_ready(void);
extern "C" void hakios_ipa_status(char *to, size_t size);
extern "C" void hakios_ipa_diag_ul(uint32_t out[8]);
extern "C" void hakios_ipa_diag_rings(uint32_t out[8]);
extern "C" int hakios_ipa_diag_rx_snap(uint32_t idx, uint32_t *len, uint32_t *code, uint8_t b[16]);
extern "C" void hakios_ipa_diag_ep_cfg(uint32_t ep, uint32_t out[10]);
extern "C" void hakios_ipa_diag_sram10(uint64_t out[10]);
extern "C" void hakios_ipa_diag_meta(uint32_t out[4]);
extern "C" void hakios_ipa_reassert_uplink(void);
extern "C" void hakios_ipa_reassert_defaults(void);
extern "C" void hakios_mpss_set_native_data(int up, uint32_t ip, uint32_t gw, uint32_t dns1, uint32_t dns2, uint32_t mtu);
extern "C" void hakios_mpss_get_ims_rtp_stats(uint32_t *port, uint32_t *req, uint32_t *rsp, uint32_t *ind, uint32_t *last_msg, uint32_t *last_txn);
extern "C" int coachz_modem_data_send(uint32_t mux, const uint8_t *ip, uint32_t length);
static uint16_t bb_cksum16(const uint8_t *b, uint32_t len)
{
  uint32_t sum = 0;
  for (uint32_t i = 0; i + 1u < len; i += 2u)
    sum += ((uint32_t)b[i] << 8) | b[i + 1u];
  if (len & 1u) sum += ((uint32_t)b[len - 1u] << 8);
  while (sum >> 16) sum = (sum & 0xffffu) + (sum >> 16);
  return (uint16_t)~sum;
}
static int bb_send_icmp_echo(uint32_t src_ip, uint32_t dst_ip, uint16_t id, uint16_t seq)
{
  uint8_t pkt[28];
  bzero(pkt, sizeof pkt);
  pkt[0] = 0x45; pkt[2] = 0; pkt[3] = 28;
  pkt[4] = (uint8_t)(seq >> 8); pkt[5] = (uint8_t)seq;
  pkt[8] = 64; pkt[9] = 1; /* TTL=64, ICMP */
  pkt[12] = (uint8_t)(src_ip >> 24); pkt[13] = (uint8_t)(src_ip >> 16);
  pkt[14] = (uint8_t)(src_ip >> 8);  pkt[15] = (uint8_t)src_ip;
  pkt[16] = (uint8_t)(dst_ip >> 24); pkt[17] = (uint8_t)(dst_ip >> 16);
  pkt[18] = (uint8_t)(dst_ip >> 8);  pkt[19] = (uint8_t)dst_ip;
  uint16_t ipcs = bb_cksum16(pkt, 20u);
  pkt[10] = (uint8_t)(ipcs >> 8); pkt[11] = (uint8_t)ipcs;
  pkt[20] = 8; pkt[21] = 0; /* ICMP Echo Request */
  pkt[24] = (uint8_t)(id >> 8); pkt[25] = (uint8_t)id;
  pkt[26] = (uint8_t)(seq >> 8); pkt[27] = (uint8_t)seq;
  uint16_t iccs = bb_cksum16(pkt + 20, 8u);
  pkt[22] = (uint8_t)(iccs >> 8); pkt[23] = (uint8_t)iccs;
  return coachz_modem_data_send(1u, pkt, sizeof pkt);
}
static int bb_send_udp_dns(uint32_t src_ip, uint32_t dst_ip)
{
  /* 20B IPv4 + 8B UDP (53123 -> 53, cksum 0 per RFC 768) + 29B DNS A query for example.com */
  uint8_t pkt[57];
  bzero(pkt, sizeof pkt);
  pkt[0] = 0x45; pkt[2] = 0; pkt[3] = 57;
  pkt[4] = 0x71; pkt[5] = 0x53;
  pkt[8] = 64; pkt[9] = 17; /* TTL=64, UDP */
  pkt[12] = (uint8_t)(src_ip >> 24); pkt[13] = (uint8_t)(src_ip >> 16);
  pkt[14] = (uint8_t)(src_ip >> 8);  pkt[15] = (uint8_t)src_ip;
  pkt[16] = (uint8_t)(dst_ip >> 24); pkt[17] = (uint8_t)(dst_ip >> 16);
  pkt[18] = (uint8_t)(dst_ip >> 8);  pkt[19] = (uint8_t)dst_ip;
  uint16_t ipcs = bb_cksum16(pkt, 20u);
  pkt[10] = (uint8_t)(ipcs >> 8); pkt[11] = (uint8_t)ipcs;
  pkt[20] = (uint8_t)(53123u >> 8); pkt[21] = (uint8_t)(53123u & 0xffu);
  pkt[22] = 0; pkt[23] = 53;
  pkt[24] = 0; pkt[25] = 37; /* UDP len = 8 + 29 */
  /* DNS header: txid=0x7153, flags=0x0100 (RD), qdcount=1 */
  pkt[28] = 0x71; pkt[29] = 0x53;
  pkt[30] = 0x01; pkt[31] = 0x00;
  pkt[33] = 0x01;
  static const uint8_t qname[17] = {
    7, 'e', 'x', 'a', 'm', 'p', 'l', 'e', 3, 'c', 'o', 'm', 0, 0, 1, 0, 1
  };
  memcpy(pkt + 40, qname, sizeof qname);
  return coachz_modem_data_send(1u, pkt, sizeof pkt);
}
static uint32_t bb_wp_ind_n;


/* Optional gated IMS PDN bring-up (modem_ims_pdn=1): mux=2, APN="ims", IPv6; default off. */
#define BB_WDS_IMS_PORT (CBQ_PORT_BASE + CBQ_MAX_CLIENTS - 8u)
static volatile uint32_t bb_wi_cmd; /* 1=bind_mux2, 2=set_fam6, 3=start_ims, 4=get_set, 5=stop_ims */
static int bb_wi_step;
static uint32_t bb_wi_hdl;
static int bb_wi_bind_e = -1, bb_wi_fam_e = -1, bb_wi_start_e = -1, bb_wi_set_e = -1, bb_wi_stop_e = -1;
static int bb_wi_ip4, bb_wi_ip6, bb_wi_pcscf, bb_wi_mtu;
static int bb_wi_rsn = -1, bb_wi_vty = -1, bb_wi_vcd = 0;
static uint8_t bb_wi_ip6_addr[16];
static volatile uint32_t bb_wi_ip6_notify;
extern "C" void hakios_imsd_dcm_set_bearer_ipv6(const uint8_t ipv6[16]);
#define BB_IMSA_PORT (CBQ_PORT_BASE + CBQ_MAX_CLIENTS - 4u)
#define BB_IMSC_PORT (CBQ_PORT_BASE + CBQ_MAX_CLIENTS - 7u)
static volatile uint32_t bb_ia_cmd; /* 1=bind(0x33), 2=ind_reg(0x22), 3=get_reg(0x20), 4=get_svc(0x21) */
static volatile uint32_t bb_ic_cmd; /* 1=bind(0x98) */
static int bb_ia_step, bb_ic_step;
static int bb_ic_b = -1, bb_ia_b = -1, bb_ia_ind_e = -1, bb_ia_r_e = -1, bb_ia_r_st = -1, bb_ia_s_e = -1;
static uint32_t bb_ia_s16, bb_ia_s17, bb_ia_ind_n, bb_ia_ind_m;
static uint32_t bb_ia_tx, bb_ia_rx, bb_ic_rx;

extern "C" void
hakios_qbb_get_ims_summary(int *ic_b, int *ia_b, int *ind_e,
    uint32_t *ind_n, uint32_t *ind_m, int *r_e, int *r_st, int *s_e,
    uint32_t *s16, uint32_t *s17)
{
  if (ic_b) *ic_b = bb_ic_b;
  if (ia_b) *ia_b = bb_ia_b;
  if (ind_e) *ind_e = bb_ia_ind_e;
  if (ind_n) *ind_n = bb_ia_ind_n;
  if (ind_m) *ind_m = bb_ia_ind_m;
  if (r_e) *r_e = bb_ia_r_e;
  if (r_st) *r_st = bb_ia_r_st;
  if (s_e) *s_e = bb_ia_s_e;
  if (s16) *s16 = bb_ia_s16;
  if (s17) *s17 = bb_ia_s17;
}

#define BB_NAS_PROBE_PORT (CBQ_PORT_BASE + CBQ_MAX_CLIENTS - 2u)
static int bb_early_lte_sent = 0;
static volatile uint32_t bb_nas_cmd; /* 1=get1, 2=set(0x001c,dur=0), 3=get2, 4=set(0x0010,dur=0), 5=get3 */
static int bb_np_step_sent;
static int bb_np_rx_n;
static int bb_np_g1_e = -1, bb_np_mp1 = -1, bb_np_s1_e = -1;
static int bb_np_g2_e = -1, bb_np_mp2 = -1, bb_np_s2_e = -1;
static int bb_np_g3_e = -1, bb_np_mp3 = -1;
#define BB_DMS_PROBE_PORT (CBQ_PORT_BASE + CBQ_MAX_CLIENTS - 1u)
static volatile uint32_t bb_dms_cmd; /* 1=get1, 2=set0a, 3=get2, 4=set1(LPM), 5=set0b(ONLINE), 6=get3, 7=get_final */
static int bb_dp_step_sent;
static int bb_dp_g1_m = -1, bb_dp_g1_e = -1, bb_dp_reason = -1, bb_dp_hw = -1;
static int bb_dp_s0a_e = -1, bb_dp_g2_m = -1;
static int bb_dp_s1_e = -1, bb_dp_s0b_e = -1, bb_dp_g3_m = -1, bb_dp_gf_m = -1;
extern "C" void hakios_mpss_set_native_nas(int reg, uint16_t mcc, uint16_t mnc,
    const char *name, int radio, int dbm, int bars);
static int bb_ns_cnt, bb_ns_reg = -1, bb_ns_cs = -1, bb_ns_ps = -1, bb_ns_net = -1, bb_ns_r0 = -1;
static uint16_t bb_ns_mcc, bb_ns_mnc;
static char bb_ns_op[32];
static int bb_ns_dbm, bb_ns_sig_radio, bb_ns_bars;
static int bb_ns_pub_reg = -2, bb_ns_pub_dbm, bb_ns_pub_radio, bb_ns_pub_bars;
static uint16_t bb_ns_pub_mcc, bb_ns_pub_mnc;
static char bb_ns_pub_op[32];
static int bb_ns_bars_for(int dbm)
{
  if (dbm < -150 || dbm > -30) return 0;
  if (dbm < -120) return 1;
  if (dbm < -110) return 2;
  if (dbm < -100) return 3;
  return 4;
}
static uint32_t bb_dms_probe_rx_n;
static int bb_qmi_tlv(const uint8_t *sdu, uint32_t n, uint8_t want, const uint8_t **val, uint16_t *vlen)
{
  if (n < 7u) return 0;
  uint32_t total = cbd_rd16(sdu + 5);
  uint32_t end = (7u + total < n) ? (7u + total) : n;
  for (uint32_t off = 7u; off + 3u <= end;) {
    uint8_t t = sdu[off];
    uint16_t l = cbd_rd16(sdu + off + 1);
    off += 3u;
    if (off + l > end) break;
    if (t == want) { *val = sdu + off; *vlen = l; return 1; }
    off += l;
  }
  return 0;
}

static void bb_trace(const char *dir, uint32_t channel, uint32_t service, uint32_t cid, const uint8_t *sdu, uint32_t n)
{
  if (!service || n < 7u) return;   // CTL has its own SDU layout and its own lines
  const uint32_t type = sdu[0], txn = cbd_rd16(sdu + 1), message = cbd_rd16(sdu + 3);
  const uint32_t error = type == 2u ? (cbd_sdu_ok(sdu, n) ? cbd_error(sdu, n) : 0xfffeu) : 0u;
  const uint64_t key = 1u + ((uint64_t)((uint32_t)dir[0] << 8 | (uint32_t)dir[4]) << 48 |(uint64_t)service << 40 | (uint64_t)type << 32 |
    (uint64_t)message << 16 | error);
  uint32_t count = 0;
  for (uint32_t i = 0, at = (uint32_t)(key * 0x9e3779b97f4a7c15ull >> 55) % BB_TRACE_KINDS; i < BB_TRACE_KINDS; i++, at = (at + 1) % BB_TRACE_KINDS) {
    if (bb_trace_key[at] != key && bb_trace_key[at]) continue;
    bb_trace_key[at] = key;
    count = ++bb_trace_count[at];
    break;
  }
  const bool always = service == CBE_SVC_UIM || service == CBE_SVC_VINYL || service == CBD_SVC_WDS;
  if (!always && count > 6u && (count & (count - 1u))) return;
  if (bb_trace_lines >= BB_TRACE_BUDGET) { bb_trace_held++; return; }
  bb_trace_lines++;
  if (service == 2u && (message == 0x2du || message == 0x2eu || message == 0x01u || message == 0x04u)) {
    const uint8_t *dv = nullptr; uint16_t dvl = 0;
    int8_t dmode = (bb_qmi_tlv(sdu, n, 0x01u, &dv, &dvl) && dvl >= 1u) ? (int8_t)dv[0] : (int8_t)-1;
    uint32_t idx = bb_dms_ev_n;
    if (idx < 24u) {
      bb_dms_evs[idx].sec = (uint16_t)(bb_now_ms() / 1000u);
      bb_dms_evs[idx].msg = (uint16_t)message;
      bb_dms_evs[idx].txn = (uint16_t)txn;
      bb_dms_evs[idx].err = (uint16_t)error;
      bb_dms_evs[idx].dir = (uint8_t)dir[0];
      bb_dms_evs[idx].type = (uint8_t)type;
      bb_dms_evs[idx].mode = dmode;
    }
    bb_dms_ev_n++;
  }
  if ((service == 1u && (message == 0x20u || message == 0x21u || message == 0x22u || message == 0xa2u || message == 0x42u || message == 0x43u || message == 0x2du)) ||
      (service == 0x1au && message == 0x20u) ||
      (service == 0x2fu && message == 0x20u)) {
    if (service == 1u && message == 0x20u) bb_wds_start_n++;
    else if (service == 1u && message == 0xa2u) bb_wds_bind_n++;
    else if (service == 0x1au && message == 0x20u) bb_wda_n++;
    else if (service == 0x2fu && message == 0x20u) bb_dpm_n++;
    uint32_t wi = bb_wds_ev_n;
    if (wi < 32u) {
      bb_wds_evs[wi].sec = (uint16_t)(bb_now_ms() / 1000u);
      bb_wds_evs[wi].msg = (uint16_t)message;
      bb_wds_evs[wi].txn = (uint16_t)txn;
      bb_wds_evs[wi].err = (uint16_t)error;
      bb_wds_evs[wi].dir = (uint8_t)dir[0];
      bb_wds_evs[wi].svc = (uint8_t)service;
      bb_wds_evs[wi].type = (uint8_t)type;
    }
    bb_wds_ev_n++;
  }
  if (service == 3u && (type == 2u || type == 4u) && message == 0x24u) {
    const uint8_t *v = nullptr; uint16_t vl = 0;
    if (bb_qmi_tlv(sdu, n, 0x01u, &v, &vl) && vl >= 5u) {
      bb_ns_cnt++;
      bb_ns_reg = v[0]; bb_ns_cs = v[1]; bb_ns_ps = v[2]; bb_ns_net = v[3];
      bb_ns_r0 = (v[4] > 0 && vl >= 6u) ? (int)v[5] : -1;
      bb_ns_bars = (bb_ns_reg == 1 && bb_ns_dbm != 0) ? bb_ns_bars_for(bb_ns_dbm) : 0;
    }
    if (bb_qmi_tlv(sdu, n, 0x12u, &v, &vl) && vl >= 5u && vl >= (uint16_t)(5u + v[4])) {
      bb_ns_mcc = cbd_rd16(v);
      bb_ns_mnc = cbd_rd16(v + 2);
      unsigned olen = (v[4] < sizeof(bb_ns_op) - 1u) ? v[4] : (unsigned)(sizeof(bb_ns_op) - 1u);
      memcpy(bb_ns_op, v + 5, olen);
      bb_ns_op[olen] = 0;
    }
  } else if (service == 3u && (type == 2u || type == 4u) && (message == 0x4fu || message == 0x51u)) {
    const uint8_t *v = nullptr; uint16_t vl = 0;
    int best_dbm = 0, best_radio = 0;
    if (bb_qmi_tlv(sdu, n, 0x17u, &v, &vl) && vl >= 4u) {
      int c = (int)(int16_t)cbd_rd16(v);
      if (c >= -150 && c <= -30) { best_dbm = c; best_radio = 12; }
    }
    if (best_radio == 0 && bb_qmi_tlv(sdu, n, 0x14u, &v, &vl) && vl >= 6u) {
      int c = (int)(int16_t)cbd_rd16(v + 2);
      if (c >= -150 && c <= -30) { best_dbm = c; best_radio = 8; }
    }
    if (best_radio == 0 && bb_qmi_tlv(sdu, n, 0x13u, &v, &vl) && vl >= 3u) {
      int c = (int)(int8_t)v[0];
      if (c >= -150 && c <= -30) { best_dbm = c; best_radio = 5; }
    }
    if (best_radio == 0 && bb_qmi_tlv(sdu, n, 0x12u, &v, &vl) && vl >= 1u) {
      int c = (int)(int8_t)v[0];
      if (c >= -150 && c <= -30) { best_dbm = c; best_radio = 4; }
    }
    if (best_radio != 0) {
      bb_ns_dbm = best_dbm;
      bb_ns_sig_radio = best_radio;
      bb_ns_bars = (bb_ns_reg == 1) ? bb_ns_bars_for(best_dbm) : 0;
    }
  }
  if (service == 1u && (message == 0x27u || message == 0x28u || message == 0x30u) &&
      (type == 0u || type == 2u) && bb_wds_prof_n < 12u && bb_wds_prof_at + 28u < sizeof(bb_wds_prof_log)) {
    const uint8_t *v = nullptr; uint16_t vl = 0;
    int pt = -1, pi = -1;
    char apn[20] = "";
    if (bb_qmi_tlv(sdu, n, 0x01u, &v, &vl) && vl >= 2u) { pt = (int)v[0]; pi = (int)v[1]; }
    if (bb_qmi_tlv(sdu, n, 0x14u, &v, &vl) && vl > 0u && vl < sizeof(apn)) {
      memcpy(apn, v, vl); apn[vl] = 0;
    }
    int w = snprintf(bb_wds_prof_log + bb_wds_prof_at, sizeof(bb_wds_prof_log) - bb_wds_prof_at,
        "%s%c%x:p%d/%d:e%x:%s", bb_wds_prof_n ? "," : "", type == 0u ? 'H' : 'R',
        message, pt, pi, error, apn[0] ? apn : "-");
    if (w > 0) bb_wds_prof_at += (uint32_t)w;
    bb_wds_prof_n++;
  }
  printf("COACHZ qmi: %s ch %u svc 0x%x cid %u type %u msg 0x%x txn %u len %u err 0x%x n %u t %u\n",
         dir, channel, service, cid, type, message, txn, n, error, count, bb_now_ms());
}
// A QMUX frame (I/F type 1, length, flags, service, client id, then the SDU).
static void bb_trace_frame(const char *dir, uint32_t channel, const uint8_t *frame, uint32_t len)
{
  if (len >= CBQ_HDR + 7u && frame[0] == 1u) bb_trace(dir, channel, frame[4], frame[5], frame + CBQ_HDR, len - CBQ_HDR);
}

static void bb_push(uint32_t channel, const uint8_t *data, uint32_t len)
{
  if (channel == CBH_QMUX1 || channel == CBH_QMUX2) bb_trace_frame("to-host", channel == CBH_QMUX1 ? 1u : 2u, data, len);
  bb_channel *c = &bb_ch[channel];
  uint8_t *copy = len && len <= BB_FRAME_MAX ? static_cast<uint8_t *>(IOMallocData(len)) : nullptr;
  if (!copy || c->count == BB_QUEUE) {
    if (copy) IOFreeData(copy, len);
    // Probe: which answer was lost (header fields only).
    if (c->frames_dropped < 32u)
      printf("COACHZ baseband: dropped frame for ABM on channel %u (%s, %u queued, %u bytes) svc 0x%x type %u msg 0x%x\n", channel,
             copy ? "queue full" : "no memory", c->count, len, len > 4 ? data[4] : 0u, len > CBQ_HDR ? data[CBQ_HDR] : 0u,
             len > CBQ_HDR + 4 ? (uint32_t)(data[CBQ_HDR + 3] | data[CBQ_HDR + 4] << 8) : 0u);
    c->frames_dropped++;
    return;
  }
  memcpy(copy, data, len);
  c->frames[(c->head + c->count++) % BB_QUEUE] = { len, copy };
  c->frames_out++;
  c->bytes_out += len;
  IOLockWakeup(bb_lock, c, false);
  if (c->reads_waiting && bb_complete_call) thread_call_enter(bb_complete_call);
}

static bb_frame bb_pop(uint32_t channel)
{
  bb_channel *c = &bb_ch[channel];
  bb_frame f = { 0, nullptr };
  if (!c->count) return f;
  f = c->frames[c->head];
  c->head = (c->head + 1) % BB_QUEUE;
  c->count--;
  return f;
}

static void bb_flush(uint32_t channel)
{
  for (bb_frame f = bb_pop(channel); f.data; f = bb_pop(channel)) IOFreeData(f.data, f.len);
}

// A QMI message for the modem, sent by the Wi-Fi thread from coachz_baseband_poll.
static void bb_queue_tx(uint32_t local_port, uint32_t node, uint32_t port, const uint8_t *data, uint32_t len)
{
  uint8_t *copy = len ? static_cast<uint8_t *>(IOMallocData(len)) : nullptr;
  if (!copy || bb_tx_count == BB_TX) {
    if (copy) IOFreeData(copy, len);
    bb_tx_dropped++;
    return;
  }
  memcpy(copy, data, len);
  const uint32_t slot = local_port - CBQ_PORT_BASE;
  if (slot < CBQ_MAX_CLIENTS && bb_qmux.client[slot].used && bb_qmux.client[slot].service == 2u &&
      len >= 11u && copy[0] == 0u && cbd_rd16(copy + 3) == 0x2eu) {
    uint32_t total = cbd_rd16(copy + 5);
    uint32_t end = (7u + total < len) ? (7u + total) : len;
    for (uint32_t off = 7u; off + 3u <= end;) {
      uint8_t t = copy[off];
      uint16_t l = cbd_rd16(copy + off + 1);
      off += 3u;
      if (off + l > end) break;
      if (t == 0x01u && l >= 1u && copy[off] == 0x04u) {
        copy[off] = 0x00u; /* RESET(4) -> ONLINE(0) */
        bb_dms_reset_blk++;
        break;
      }
      off += l;
    }
  }
  bb_txq[(bb_tx_head + bb_tx_count++) % BB_TX] = { local_port, node, port, len, copy };
  if (slot < CBQ_MAX_CLIENTS && bb_qmux.client[slot].used && bb_qmux.client[slot].channel == CBQ_INTERNAL)
    bb_trace("int-tx", 0, bb_qmux.client[slot].service, bb_qmux.client[slot].cid, data, len);
}

// BBUEUR13Loader pushes the SBL with SendImage on pbl, frees that transport, opens sahara and waits 40 s for the loaded SBL's HELLO there. So the
// HELLO goes out when sahara opens after a SendImage.
static bool bb_boot_image_sent;

static void bb_sahara_restart(void)
{
  struct cbs_out o;
  bb_flush(CBH_SAHARA);
  cbs_init(&bb_sahara, bb_sahara_images, sizeof bb_sahara_images / sizeof bb_sahara_images[0], 0x10000);
  cbs_start(&bb_sahara, &o);
  for (uint32_t i = 0; i < o.count; i++) bb_push(CBH_SAHARA, o.data[i], o.len[i]);
  printf("COACHZ baseband: sahara hello\n");
}

static void bb_private_note(uint32_t service, uint32_t message)
{
  const uint32_t key = service << 16 | (message & 0xffff);
  for (uint32_t i = 0; i < bb_private_count; i++)
    if (bb_private_seen[i] == key) return;
  if (bb_private_count < 64) bb_private_seen[bb_private_count++] = key;
  printf("COACHZ baseband: private QMI service 0x%x message 0x%x answered not supported\n", service, message);
}

// ------------------------------------------------------------------ data port setup (bb_lock held)
static void bb_data_step(void)
{
  uint8_t sdu[128];
  uint32_t service = 0;
  const uint32_t n = cbd_next(&bb_data, sdu, sizeof sdu, &service);
  if (!n) {
    printf("COACHZ baseband: data port: DPM open %s 0x%x; WDA set data format error 0x%x, link %d, uplink %d, downlink %d (asked %u), %d datagrams, %d bytes\n",
           bb_data.has_dpm ? "error" : "skipped, no service,", bb_data.dpm_error, bb_data.wda_error, (int)bb_data.llp, (int)bb_data.ul_dap,
           (int)bb_data.dl_dap, cbd_daps[bb_data.dap_index], (int)bb_data.dl_datagrams, (int)bb_data.dl_size);
    return;
  }
  int *slot = &bb_data_slot[service == CBD_SVC_DPM ? 0 : 1];
  if (*slot < 0) *slot = cbq_client_alloc(&bb_qmux, CBQ_INTERNAL, service);
  const struct cbq_server *server = cbq_server_find(&bb_qmux, service);
  if (*slot < 0 || !server) {
    printf("COACHZ baseband: data port: no client for service %u\n", service);
    bb_data.step = CBD_DONE;
    return;
  }
  bb_queue_tx(CBQ_PORT_BASE + (uint32_t)*slot, server->node, server->port, sdu, n);
}

static void bb_data_start(void)
{
  if (bb_data.step != CBD_IDLE) return;
  bb_data.has_dpm = cbq_server_find(&bb_qmux, CBD_SVC_DPM) != nullptr;
  bb_data.has_wda = cbq_server_find(&bb_qmux, CBD_SVC_WDA) != nullptr;
  bb_data_step();
}

// WDS is still entirely owned by CommCenter. Observe only wire lifecycle facts, never credentials or addresses.
static void bb_pdp_note(uint32_t local_port, uint32_t cid, uint32_t channel, const uint8_t *sdu, uint32_t n)
{
  const uint32_t slot = local_port - CBQ_PORT_BASE;
  if (slot >= CBQ_MAX_CLIENTS || !cbd_sdu_ok(sdu, n)) return;
  const uint32_t owner = 1u + cid + (channel << 8);
  if (bb_pdp_owners[slot] != owner) {
    bzero(&bb_pdp_clients[slot], sizeof bb_pdp_clients[slot]);
    bb_pdp_clients[slot].family = 4; // WDS default family, overridden by Set IP Family or Start Network
    bb_pdp_owners[slot] = owner;
  }
  cbp_client &c = bb_pdp_clients[slot];
  if (cbp_observe(&c, sdu, n))
    printf("COACHZ pdp: WDS type %u message 0x%x txn %u mux %u family %u active %u error %u address-fields %u\n",
      sdu[0], cbd_rd16(sdu + 3), cbd_rd16(sdu + 1), c.mux, c.family, c.active,
      sdu[0] == 2 ? cbd_error(sdu, n) : 0, c.settings);
  const bool start_failed = sdu[0] == 2 && cbd_rd16(sdu + 3) == CBP_START && cbd_error(sdu, n);
  if (start_failed || (sdu[0] == 4 && cbd_rd16(sdu + 3) == CBP_STATUS && !c.active)) {
    // libqmi WDS 0x20 responses and 0x22 indications use the same call-end TLVs.
    uint32_t reason_size = 0, verbose_size = 0;
    const uint8_t *reason = cbd_find(sdu, n, 0x10, &reason_size);
    const uint8_t *verbose = cbd_find(sdu, n, 0x11, &verbose_size);
    printf("COACHZ pdp: %s cid %u channel %u mux %u family %u reason-present %u reason %u verbose-present %u type %u code %d\n",
      start_failed ? "start failed" : "disconnected", cid, channel, c.mux, c.family, reason && reason_size == 2u,
      reason && reason_size == 2u ? cbd_rd16(reason) : 0u, verbose && verbose_size == 4u,
      verbose && verbose_size == 4u ? cbd_rd16(verbose) : 0u,
      verbose && verbose_size == 4u ? static_cast<int16_t>(cbd_rd16(verbose + 2)) : 0);
  }
}

static void bb_sim_request(const struct cbq_result &r, const uint8_t *sdu);

// A request for the modem, with the data port named as this modem has it.
static void bb_to_modem(const struct cbq_result &r, const uint8_t *sdu)
{
  if (r.service == CBD_SVC_WDS) bb_pdp_note(r.local_port, r.cid, r.channel, sdu, r.len);
  bb_sim_request(r, sdu);
  if (r.service == CBE_SVC_UIM && bb_esim.route_failed) {
    const uint32_t n = cbq_private_answer(sdu, r.service, r.cid, CBE_ERR_INTERNAL, nullptr, 0, bb_out, sizeof bb_out);
    if (n) bb_push(r.channel ? CBH_QMUX2 : CBH_QMUX1, bb_out, n);
    return;
  }
  if (r.service == CBE_SVC_UIM && bb_esim_in && bb_esim_resp &&
      (bb_esim.freeze || (!bb_esim.slots.known && r.len >= 7 && cbd_rd16(sdu + 3) == CBE_UIM_GET_CARD_STATUS))) {
    uint8_t *copy = bb_uim_count < BB_TX ? static_cast<uint8_t *>(IOMallocData(r.len)) : nullptr;
    if (copy) {
      memcpy(copy, sdu, r.len);
      const uint32_t slot = (bb_uim_head + bb_uim_count++) % BB_TX;
      bb_uim_held[slot] = { r.local_port, r.node, r.port, r.len, copy };
      bb_uim_cid[slot] = r.cid;
    } else {
      const uint32_t n = cbq_private_answer(sdu, r.service, r.cid, CBE_ERR_DEVICE_IN_USE, nullptr, 0, bb_out, sizeof bb_out);
      if (n) bb_push(r.channel ? CBH_QMUX2 : CBH_QMUX1, bb_out, n);
    }
    return;
  }
  const struct cbd_fix f = cbd_endpoint_fix(r.service, sdu, r.len, bb_fix, sizeof bb_fix);
  if (!f.len) {
    bb_queue_tx(r.local_port, r.node, r.port, sdu, r.len);
    return;
  }
  if (bb_endpoint_fixes++ < 8)
    printf("COACHZ baseband: data port: service %u message 0x%x endpoint %u/%u %s %u/%u\n", r.service, (uint32_t)(sdu[3] | sdu[4] << 8),
           f.before_type, f.before_interface, f.inserted ? "added as" : "now", CBD_EP_EMBEDDED, CBD_EP_INTERFACE);
  bb_queue_tx(r.local_port, r.node, r.port, bb_fix, f.len);
}

// eSIM control runs on the same QRTR owner as the other QMI traffic (bb_lock held).
// Only explicit VINYL commands may switch slots or send an APDU. Idle discovery reads slot status.
static void bb_esim_step(void)
{
  if (!bb_esim_in || !bb_esim_resp) return;
  const struct cbq_server *server = cbq_server_find(&bb_qmux, CBE_SVC_UIM);
  if (!server) return;
  if (bb_esim_slot < 0) bb_esim_slot = cbq_client_alloc(&bb_qmux, CBQ_INTERNAL, CBE_SVC_UIM);
  if (bb_esim_slot < 0) return;
  const uint32_t now = bb_now_ms();
  while (!bb_esim.freeze && !bb_esim.route_failed && (bb_esim.slots.known || (bb_esim.step == CBE_S_IDLE && bb_esim.txn)) &&
         bb_uim_count && bb_tx_count < BB_TX) {
    bb_tx &held = bb_uim_held[bb_uim_head];
    const uint32_t index = held.local_port - CBQ_PORT_BASE;
    if (index < CBQ_MAX_CLIENTS && bb_qmux.client[index].used && bb_qmux.client[index].service == CBE_SVC_UIM &&
        bb_qmux.client[index].cid == bb_uim_cid[bb_uim_head]) {
      bb_txq[(bb_tx_head + bb_tx_count++) % BB_TX] = held;
    } else IOFreeData(held.data, held.len);
    bb_uim_head = (bb_uim_head + 1) % BB_TX; bb_uim_count--;
  }
  for (uint32_t i = 0; i < CBE_JOBS; i++) {
    struct cbe_job *j = &bb_esim.job[i];
    if (j->state && cbq_client_find(&bb_qmux, j->channel, CBE_SVC_VINYL, j->cid) < 0) {
      if ((int)i == bb_esim.active) cbe_finish(&bb_esim, 1, CBE_R_INACTIVE, 0, now);
      else j->state = CBE_J_FREE;
    }
  }
  if (bb_esim.session && bb_esim.active < 0 &&
      cbq_client_find(&bb_qmux, bb_esim.session_channel, CBE_SVC_VINYL, bb_esim.session_cid) < 0)
    cbe_session_release(&bb_esim, now, 2);
  cbe_tick(&bb_esim, now);
  if (bb_esim.req_len) {
    const uint32_t queued = bb_tx_count;
    bb_queue_tx(CBQ_PORT_BASE + (uint32_t)bb_esim_slot, server->node, server->port, bb_esim.req, bb_esim.req_len);
    if (bb_tx_count != queued) bb_esim.req_len = 0;
  }
  for (uint32_t i = 0; i < 4 && bb_esim.done_pending; i++) {
    const struct cbe_job *done = &bb_esim.done;
    if (cbq_client_find(&bb_qmux, done->channel, CBE_SVC_VINYL, done->cid) < 0) {
      if (bb_esim.step == CBE_S_IDLE) bb_esim.done_pending = 0;
      break;
    }
    const uint32_t channel = done->channel ? CBH_QMUX2 : CBH_QMUX1;
    if (bb_ch[channel].count == BB_QUEUE) break;
    const uint32_t chunk = bb_esim.done_chunk, pending = bb_esim.done_pending, queued = bb_ch[channel].count;
    uint8_t qmux = 0;
    const uint32_t n = cbe_output(&bb_esim, &qmux, bb_out, sizeof bb_out);
    if (!n) break;
    bb_push(channel, bb_out, n);
    if (bb_ch[channel].count == queued) { bb_esim.done_chunk = chunk; bb_esim.done_pending = (uint8_t)pending; break; }
  }
  struct cbe_event event;
  while (cbe_take_event(&bb_esim, &event))
    printf("COACHZ baseband: esim event %u a%u b%u c%u d%u e%u\n", event.kind, event.a, event.b, event.c, event.d, event.e);
}

// The activation indication (coachz_bb_data.h) to the BSP client that registered, with slot one's ICCID and IMSI once the card gave them.
static uint8_t bb_iccid[CBD_ICCID_BYTES], bb_imsi[CBD_IMSI_BYTES], bb_iccid_known, bb_imsi_known, bb_act_known, bb_act_channel, bb_act_cid;
static void bb_activation_indicate(void)
{
  if (!bb_act_known) return;
  uint8_t tlvs[CBD_ACTIVATION_SIM_TLVS];
  const uint32_t t = cbd_activation_state(tlvs, sizeof tlvs, bb_iccid_known ? bb_iccid : nullptr, bb_imsi_known ? bb_imsi : nullptr);
  const uint32_t n = cbq_private_indication(CBD_BSP_ACTIVATION_REGISTER, CBD_SVC_BSP, bb_act_cid, tlvs, t, bb_out, sizeof bb_out);
  if (n) bb_push(bb_act_channel, bb_out, n);
}

// CommCenter's own EF_ICCID and EF_IMSI reads: the request's client, transaction and file, so the answer can be recognized. Never logged.
struct bb_sim_read { uint8_t used, channel, cid; uint16_t txn, file; };
static bb_sim_read bb_sim_reads[8];
static uint32_t bb_sim_next;
static void bb_sim_request(const struct cbq_result &r, const uint8_t *sdu)
{
  if (r.service != CBD_SVC_UIM) return;
  const uint32_t file = cbd_uim_read_file(sdu, r.len);
  if (file != CBD_EF_ICCID && file != CBD_EF_IMSI) return;
  bb_sim_reads[bb_sim_next++ % 8] = { 1, r.channel, r.cid, cbd_rd16(sdu + 1), (uint16_t)file };
}
static void bb_sim_answer(const struct cbq_result &r, const uint8_t *sdu, uint32_t n)
{
  if (r.service != CBD_SVC_UIM || n < 7u || sdu[0] != 2u || cbd_rd16(sdu + 3) != CBD_UIM_READ_TRANSPARENT) return;
  for (auto &q : bb_sim_reads) {
    if (!q.used || q.channel != r.channel || q.cid != r.cid || q.txn != cbd_rd16(sdu + 1)) continue;
    q.used = 0;
    uint8_t ef[16], value[CBD_ICCID_BYTES];
    const uint32_t len = cbd_uim_read_content(sdu, n, ef, sizeof ef);
    const bool iccid = q.file == CBD_EF_ICCID;
    if (iccid ? !cbd_iccid_from_ef(ef, len, value) : !cbd_imsi_from_ef(ef, len, value)) return;
    uint8_t *have = iccid ? bb_iccid : bb_imsi, *known = iccid ? &bb_iccid_known : &bb_imsi_known;
    const uint32_t size = iccid ? CBD_ICCID_BYTES : CBD_IMSI_BYTES;
    if (*known && !memcmp(value, have, size)) return;
    memcpy(have, value, size); *known = 1;
    printf("COACHZ baseband: slot one %s read from the card, activation indication %s\n", iccid ? "ICCID" : "IMSI",
           bb_act_known ? "sent again with it" : "waits for registration");
    bb_activation_indicate();
    return;
  }
}

// A private request the bridge answers itself: 1 when it did.

// ------------------------------------------------------------------ QMI_PDS (0x06) <-> QMI_LOC (0x10) bridge for iOS locationd
#define HAKIOS_PDS_FIX_UTC       (1u << 0)
#define HAKIOS_PDS_FIX_LEAP      (1u << 1)
#define HAKIOS_PDS_FIX_TIME_UNC  (1u << 2)
#define HAKIOS_PDS_FIX_LATLON    (1u << 3)
#define HAKIOS_PDS_FIX_H_ALT     (1u << 4)
#define HAKIOS_PDS_FIX_MSL_ALT   (1u << 5)
#define HAKIOS_PDS_FIX_H_SPEED   (1u << 6)
#define HAKIOS_PDS_FIX_V_SPEED   (1u << 7)
#define HAKIOS_PDS_FIX_HEADING   (1u << 8)
#define HAKIOS_PDS_FIX_H_UNC     (1u << 9)
#define HAKIOS_PDS_FIX_V_UNC     (1u << 10)
#define HAKIOS_PDS_FIX_HVEL_UNC  (1u << 11)
#define HAKIOS_PDS_FIX_H_CONF    (1u << 12)
#define HAKIOS_PDS_FIX_DOP       (1u << 13)
#define HAKIOS_PDS_FIX_MODE      (1u << 14)

struct hakios_pds_fix {
  uint32_t present, seq, time_unc_ms;
  uint64_t utc_ms, lat_bits, lon_bits;
  uint32_t h_unc_bits, ellip_alt_bits, msl_alt_bits;
  uint32_t h_speed_bits, v_speed_bits, heading_bits;
  uint32_t v_unc_bits, hvel_unc_bits, pdop_bits, hdop_bits, vdop_bits;
  uint8_t leap_seconds, h_conf, mode;
};

static uint32_t bb_pds_req_cnt, bb_pds_pub_cnt, bb_pds_last_msg;
extern "C" void hakios_gps_pds_want(int active);

static inline void bb_pds_wr32(uint8_t *p, uint32_t v)
{
  p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static inline void bb_pds_wr64(uint8_t *p, uint64_t v)
{
  bb_pds_wr32(p, (uint32_t)v); bb_pds_wr32(p + 4, (uint32_t)(v >> 32));
}

static bool bb_pds_client_active(const struct cbq_client *c)
{
  return c->used && c->service == CBQ_SVC_PDS && c->pds_service && !c->pds_force_off &&
    (c->pds_auto || (c->pds_events & (1u << 2)) != 0);
}

static int bb_pds_handle(uint32_t channel, const struct cbq_result &r, const uint8_t *sdu)
{
  const int slot = cbq_client_find(&bb_qmux, r.channel, CBQ_SVC_PDS, r.cid);
  if (slot < 0) return 0;
  struct cbq_client *c = &bb_qmux.client[slot];
  const uint32_t msg = (uint32_t)(sdu[3] | (sdu[4] << 8));
  const uint32_t tlen = cbq_rd16(sdu + 5);
  const uint8_t *tlvs = sdu + CBQ_SDU_HDR;
  uint32_t vlen = 0, err = 0, extra_len = 0;
  uint8_t extra[8];

  bb_pds_req_cnt++;
  bb_pds_last_msg = msg;
  switch (msg) {
  case 0x0000u:
    c->pds_service = 1; c->pds_force_off = 0; c->pds_auto = 0; c->pds_events = 0; c->pds_interval_ms = 1000u;
    break;
  case 0x0001u: {
    for (uint32_t off = 0; off + 4u <= tlen; ) {
      uint32_t l = cbq_rd16(tlvs + off + 1);
      if (off + 3u + l > tlen) break;
      if (l == 1u && tlvs[off] >= 0x10u && tlvs[off] <= 0x24u) {
        uint32_t bit = 1u << (tlvs[off] - 0x10u);
        if (tlvs[off + 3]) c->pds_events |= bit; else c->pds_events &= ~bit;
      }
      off += 3u + l;
    }
    break;
  }
  case 0x0020u:
    extra[0] = 0x01u; cbq_wr16(extra + 1, 2);
    extra[3] = c->pds_service;
    extra[4] = bb_pds_client_active(c) ? 2 : 1;
    extra_len = 5;
    break;
  case 0x0021u: {
    const uint8_t *v = cbq_tlv(tlvs, tlen, 0x01u, &vlen);
    if (v && vlen >= 1) { c->pds_service = v[0] != 0; if (c->pds_service) c->pds_force_off = 0; }
    break;
  }
  case 0x002au: {
    const uint8_t *v = cbq_tlv(tlvs, tlen, 0x01u, &vlen);
    if (v && vlen >= 10) {
      uint32_t sec = (uint32_t)v[2] | ((uint32_t)v[3] << 8) | ((uint32_t)v[4] << 16) | ((uint32_t)v[5] << 24);
      if (sec > 0 && sec <= 3600) c->pds_interval_ms = sec * 1000u;
    }
    break;
  }
  case 0x0031u: {
    const uint8_t *v = cbq_tlv(tlvs, tlen, 0x01u, &vlen);
    if (v && vlen >= 1) c->pds_auto = v[0] != 0;
    break;
  }
  case 0x0049u: {
    const uint8_t *v = cbq_tlv(tlvs, tlen, 0x01u, &vlen);
    if (v && vlen >= 1) c->pds_force_off = v[0] != 0;
    break;
  }
  default:
    break;
  }
  if (bb_pds_req_cnt <= 32u) {
    printf("COACHZ baseband: PDS ch %u cid %u msg 0x%x tlen %u svc=%u auto=%u ev=0x%x\n",
           r.channel + 1u, r.cid, msg, tlen, c->pds_service, c->pds_auto, c->pds_events);
  }
  hakios_gps_pds_want(bb_pds_client_active(c) ? 1 : 0);
  const uint32_t n = cbq_private_answer(sdu, CBQ_SVC_PDS, r.cid, err, extra_len ? extra : nullptr, extra_len, bb_out, sizeof bb_out);
  if (n) bb_push(channel, bb_out, n);
  return 1;
}

extern "C" void hakios_bb_pds_publish(const struct hakios_pds_fix *fix)
{
  if (!bb_lock || !fix || (fix->present & HAKIOS_PDS_FIX_LATLON) == 0) return;
  uint8_t pos[105], tlvs[112];
  uint32_t valid = (1u << 4) | (1u << 5);
  bzero(pos, sizeof(pos));
  if (fix->present & HAKIOS_PDS_FIX_UTC)      { valid |= 1u << 1; bb_pds_wr64(pos + 0x0f, fix->utc_ms); }
  if (fix->present & HAKIOS_PDS_FIX_LEAP)     { valid |= 1u << 2; pos[0x0e] = fix->leap_seconds; }
  if (fix->present & HAKIOS_PDS_FIX_TIME_UNC) { valid |= 1u << 3; bb_pds_wr32(pos + 0x17, fix->time_unc_ms); }
  bb_pds_wr64(pos + 0x1b, fix->lat_bits);
  bb_pds_wr64(pos + 0x23, fix->lon_bits);
  if (fix->present & HAKIOS_PDS_FIX_H_ALT)    { valid |= 1u << 6; bb_pds_wr32(pos + 0x2b, fix->ellip_alt_bits); }
  if (fix->present & HAKIOS_PDS_FIX_MSL_ALT)  { valid |= 1u << 7; bb_pds_wr32(pos + 0x2f, fix->msl_alt_bits); }
  if (fix->present & HAKIOS_PDS_FIX_H_SPEED)  { valid |= 1u << 8; bb_pds_wr32(pos + 0x33, fix->h_speed_bits); }
  if (fix->present & HAKIOS_PDS_FIX_V_SPEED)  { valid |= 1u << 9; bb_pds_wr32(pos + 0x37, fix->v_speed_bits); }
  if (fix->present & HAKIOS_PDS_FIX_HEADING)  { valid |= 1u << 10; bb_pds_wr32(pos + 0x3b, fix->heading_bits); }
  if (fix->present & HAKIOS_PDS_FIX_H_UNC)    { valid |= 1u << 11; bb_pds_wr32(pos + 0x3f, fix->h_unc_bits); }
  if (fix->present & HAKIOS_PDS_FIX_V_UNC)    { valid |= 1u << 15; bb_pds_wr32(pos + 0x4f, fix->v_unc_bits); }
  if (fix->present & HAKIOS_PDS_FIX_HVEL_UNC) { valid |= 1u << 16; bb_pds_wr32(pos + 0x53, fix->hvel_unc_bits); }
  if (fix->present & HAKIOS_PDS_FIX_H_CONF)   { valid |= 1u << 18; pos[0x5b] = fix->h_conf; }
  if (fix->present & HAKIOS_PDS_FIX_DOP) {
    valid |= (1u << 19) | (1u << 20) | (1u << 21);
    bb_pds_wr32(pos + 0x5c, fix->pdop_bits);
    bb_pds_wr32(pos + 0x60, fix->hdop_bits);
    bb_pds_wr32(pos + 0x64, fix->vdop_bits);
  }
  if (fix->present & HAKIOS_PDS_FIX_MODE)     { valid |= 1u << 22; pos[0x68] = fix->mode; }
  bb_pds_wr32(pos, valid);

  tlvs[0] = 0x12u; cbq_wr16(tlvs + 1, 1); tlvs[3] = 0;
  tlvs[4] = 0x13u; cbq_wr16(tlvs + 5, 105); memcpy(tlvs + 7, pos, 105);

  uint32_t queued = 0;
  IOLockLock(bb_lock);
  for (unsigned i = 0; i < CBQ_MAX_CLIENTS; i++) {
    const struct cbq_client *c = &bb_qmux.client[i];
    if (!bb_pds_client_active(c) || (c->pds_events & (1u << 2)) == 0) continue;
    const uint32_t n = cbq_private_indication(0x0001u, CBQ_SVC_PDS, c->cid, tlvs, sizeof(tlvs), bb_out, sizeof(bb_out));
    if (n) { bb_push(c->channel ? CBH_QMUX2 : CBH_QMUX1, bb_out, n); bb_pds_pub_cnt++; queued++; }
  }
  IOLockUnlock(bb_lock);
  if (queued > 0 && (bb_pds_pub_cnt <= 3u || (bb_pds_pub_cnt % 15u) == 0u)) {
    printf("COACHZ baseband: PDS fix indication #%u queued=%u valid=0x%x\n", bb_pds_pub_cnt, queued, valid);
  }
}

extern "C" void hakios_bb_pds_stats(uint32_t *req, uint32_t *pub, uint32_t *last_msg)
{
  if (req) *req = bb_pds_req_cnt;
  if (pub) *pub = bb_pds_pub_cnt;
  if (last_msg) *last_msg = bb_pds_last_msg;
}

static int bb_private_answer(uint32_t channel, const struct cbq_result &r, const uint8_t *sdu)
{
  const uint32_t message = (uint32_t)(sdu[3] | sdu[4] << 8);
  if (r.service == CBQ_SVC_PDS) return bb_pds_handle(channel, r, sdu);
  if (r.service == CBE_SVC_VINYL) {
    const uint32_t n = bb_esim_in && bb_esim_resp ?
      cbe_host(&bb_esim, r.channel, r.cid, sdu, r.len, bb_out, sizeof bb_out, bb_now_ms()) :
      cbq_private_answer(sdu, r.service, r.cid, CBE_ERR_NO_MEMORY, nullptr, 0, bb_out, sizeof bb_out);
    if (!n) return 0;
    if (n != CBE_DEFERRED) bb_push(channel, bb_out, n);
    return 1;
  }
  // Carrier bundle files (coachz_bb_data.h): accepted and dropped, each segment acknowledged with the next segment number.
  if (r.service == CBD_SVC_BSP && message == CBD_BSP_SEND_FILE) {
    struct cbd_file_segment f;
    if (!cbd_bsp_file_segment(sdu, r.len, &f)) return 0;
    uint8_t tlvs[8];
    const uint32_t t = cbd_bsp_file_answer(&f, tlvs, sizeof tlvs);
    const uint32_t n = cbq_private_answer(sdu, r.service, r.cid, 0, tlvs, t, bb_out, sizeof bb_out);
    if (n) bb_push(channel, bb_out, n);
    if (f.segment + 1u == f.count) {
      // The file is complete: report it received as an Apple modem does (FileTransferStatus), or CommCenter times out after 22 s.
      uint8_t done[12];
      const uint32_t d = cbd_bsp_file_done(&f, done, sizeof done);
      const uint32_t m = cbq_private_indication(CBD_BSP_FILE_TRANSFER_STATUS, r.service, r.cid, done, d, bb_out, sizeof bb_out);
      if (m) bb_push(channel, bb_out, m);
      printf("COACHZ baseband: carrier file type %u taken (%u segments, last %u bytes), dropped, transfer status sent\n", f.type, f.count, f.bytes);
    }
    return 1;
  }
  if (r.service == CBD_SVC_BSP && message == CBD_BSP_CHIP_INFO) {
    uint8_t tlvs[12];
    const uint32_t t = cbd_bsp_chip_info(CBS_CHIP_ID, CBS_SERIAL, tlvs, sizeof tlvs);
    const uint32_t n = cbq_private_answer(sdu, r.service, r.cid, 0, tlvs, t, bb_out, sizeof bb_out);
    if (n) bb_push(channel, bb_out, n);
    return 1;
  }
  if (r.service == CBD_SVC_BSP && message == CBD_BSP_SET_CONFIG) {
    const uint32_t n = cbq_private_answer(sdu, r.service, r.cid, 0, nullptr, 0, bb_out, sizeof bb_out);
    if (n) bb_push(channel, bb_out, n);
    printf("COACHZ baseband: baseband config (SetConfig) taken\n");
    return 1;
  }
  if (r.service == CBD_SVC_BSP && message == CBD_BSP_ACTIVATION_REGISTER) {
    const uint32_t n = cbq_private_answer(sdu, r.service, r.cid, 0, 0, 0, bb_out, sizeof bb_out);
    if (n) bb_push(channel, bb_out, n);
    bb_act_known = 1; bb_act_channel = (uint8_t)channel; bb_act_cid = r.cid;
    bb_activation_indicate();
    if (bb_activations++ < 4)
      printf("COACHZ baseband: activation register answered, state activated, slot one ICCID %s, IMSI %s\n", bb_iccid_known ? "included" : "not read yet",
             bb_imsi_known ? "included" : "not read yet");
    return 1;
  }
  return 0;
}

// One write from ABM on a channel, after its bytes were copied in.
static void bb_host_write(uint32_t channel, const uint8_t *data, uint32_t len)
{
  bb_channel *c = &bb_ch[channel];
  c->frames_in++;
  c->bytes_in += len;
  if (channel == CBH_SAHARA) {
    const enum cbs_state before = bb_sahara.state;
    for (uint32_t at = 0; at < len && bb_sahara.state != CBS_FAILED;) {
      struct cbs_out o;
      const uint32_t used = cbs_receive(&bb_sahara, data + at, len - at, &o);
      for (uint32_t i = 0; i < o.count; i++) bb_push(CBH_SAHARA, o.data[i], o.len[i]);
      if (!used) break;
      at += used;
    }
    if (bb_sahara.state != before && bb_sahara.state == CBS_COMMAND)
      printf("COACHZ baseband: sahara command mode\n");
    if (bb_sahara.state != before && (bb_sahara.state == CBS_FINISHED || bb_sahara.state == CBS_FAILED || bb_sahara.state == CBS_WAIT_DONE))
      printf("COACHZ baseband: sahara %s, image %u of %u (id 0x%x), host mode %u status %u, last command %u, %u requests, %llu bytes\n",
             bb_sahara.state == CBS_FINISHED ? "finished" : bb_sahara.state == CBS_FAILED ? "failed" : "image read",
             bb_sahara.image_index + 1, bb_sahara.image_count, bb_sahara.images[bb_sahara.image_index], bb_sahara.host_mode,
             bb_sahara.host_status, bb_sahara.last_command, bb_sahara.requests, bb_sahara.bytes);
    return;
  }
  if (channel != CBH_QMUX1 && channel != CBH_QMUX2) return;   // counted above, nothing behind it yet
  const uint32_t qmux = channel == CBH_QMUX1 ? 0 : 1;
  bb_trace_frame("host", qmux + 1u, data, len);
  const struct cbq_result r = cbq_from_host(&bb_qmux, qmux, data, len, bb_out, sizeof bb_out);
  switch (r.kind) {
  case CBQ_TO_HOST:
    bb_push(channel, bb_out, r.len);
    // The first WDS client ABM takes: set the data port up as ModemManager does before its first bind.
    if (r.service == CBD_SVC_WDS && r.local_port && cbq_rd16(data + CBQ_HDR + 2) == CBQ_CTL_GET_CLIENT_ID) bb_data_start();
    if (bb_qmux.ctl_other != bb_ctl_logged) {
      bb_ctl_logged = bb_qmux.ctl_other;
      printf("COACHZ baseband: CTL message 0x%x accepted without action\n", (uint32_t)(data[CBQ_HDR + 2] | data[CBQ_HDR + 3] << 8));
    }
    break;
  case CBQ_TO_MODEM:
    // Apple's report configuration this modem's firmware does not know (coachz_bb_data.h): accepted here, not forwarded.
    if (cbd_vendor_reporting(r.service, data + CBQ_HDR, r.len)) {
      const uint32_t n = cbq_private_answer(data + CBQ_HDR, r.service, r.cid, 0, nullptr, 0, bb_out, sizeof bb_out);
      if (n) bb_push(channel, bb_out, n);
      break;
    }
    if (r.len >= 7u) {
      const uint32_t _m = (uint32_t)(data[CBQ_HDR + 3] | (data[CBQ_HDR + 4] << 8));
      bool _w28_3gpp2_255 = false;
      if (r.service == 0x01u && _m == 0x28u) {
        const uint8_t *_tv = nullptr; uint16_t _tl = 0;
        if (bb_qmi_tlv(data + CBQ_HDR, r.len, 0x01u, &_tv, &_tl) && _tl >= 2u && _tv[0] == 1u && _tv[1] == 255u) {
          _w28_3gpp2_255 = true;
        }
      }
      if ((r.service == 0x03u && (_m == 0x5556u || _m == 0x5557u || _m == 0x5562u || _m == 0x5566u || _m == 0x5567u)) ||
          (r.service == 0x01u && (_m == 0x5564u || _m == 0x30u || _w28_3gpp2_255)) ||
          (r.service == 0x02u && (_m == 0x5557u || _m == 0x555cu))) {
        const uint32_t n = cbq_private_answer(data + CBQ_HDR, r.service, r.cid, 0, nullptr, 0, bb_out, sizeof bb_out);
        if (n) bb_push(channel, bb_out, n);
        break;
      }
    }
    bb_to_modem(r, data + CBQ_HDR);
    break;
  case CBQ_PRIVATE: {
    const uint8_t *sdu = data + CBQ_HDR;
    if (bb_private_answer(channel, r, sdu)) break;
    bb_private_note(r.service, (uint32_t)(sdu[3] | sdu[4] << 8));
    const uint32_t n = cbq_private_unsupported(sdu, r.service, r.cid, bb_out, sizeof bb_out);
    if (n) bb_push(channel, bb_out, n);
    break;
  }
  case CBQ_DROP:
    break;
  }
}

// ------------------------------------------------------------------ asynchronous completions
// IOUserClient::sendAsyncResult64 is a protected static; this never-instantiated subclass only forwards to it.
class CoachzBasebandAsync : public IOUserClient {
public:
  static IOReturn send(OSAsyncReference64 reference, IOReturn result, io_user_reference_t *args, UInt32 count)
  {
    return sendAsyncResult64(reference, result, args, count);
  }
};

static void bb_finish_read(bb_read *read, IOReturn result, const uint8_t *data, uint32_t len)
{
  io_user_reference_t args[1] = { 0 };
  if (data && read->memory) {
    const uint32_t n = len < read->len ? len : read->len;
    args[0] = read->memory->writeBytes(0, data, n);
    if (len > read->len) result = kIOReturnOverrun;
  }
  if (read->memory) {
    read->memory->complete();
    read->memory->release();
    read->memory = nullptr;
  }
  CoachzBasebandAsync::send(read->reference, result, args, 1);
}

static void bb_complete(thread_call_param_t, thread_call_param_t)
{
  for (;;) {
    bb_read read;
    bb_frame frame = { 0, nullptr };
    bool found = false;
    IOLockLock(bb_lock);
    for (uint32_t c = 0; c < CBH_PUBLISHED && !found; c++) {
      bb_channel *ch = &bb_ch[c];
      if (!ch->reads_waiting || !ch->count) continue;
      read = ch->reads[0];
      memmove(&ch->reads[0], &ch->reads[1], (--ch->reads_waiting) * sizeof ch->reads[0]);
      frame = bb_pop(c);
      found = true;
    }
    IOLockUnlock(bb_lock);
    if (!found) return;
    bb_finish_read(&read, kIOReturnSuccess, frame.data, frame.len);
    IOFreeData(frame.data, frame.len);
  }
}

// Every read a client has waiting ends with `result` (close, abort).
static void bb_abort_reads(uint32_t channel, void *owner, IOReturn result)
{
  bb_read ended[BB_READS];
  uint32_t n = 0;
  IOLockLock(bb_lock);
  bb_channel *ch = &bb_ch[channel];
  for (uint32_t i = 0; i < ch->reads_waiting;) {
    if (!owner || ch->reads[i].owner == owner) {
      ended[n++] = ch->reads[i];
      memmove(&ch->reads[i], &ch->reads[i + 1], (--ch->reads_waiting - i) * sizeof ch->reads[0]);
    } else {
      i++;
    }
  }
  IOLockWakeup(bb_lock, ch, false);
  IOLockUnlock(bb_lock);
  for (uint32_t i = 0; i < n; i++) bb_finish_read(&ended[i], result, nullptr, 0);
}

// ------------------------------------------------------------------ user memory
static uint8_t *bb_copy_in(task_t task, mach_vm_address_t address, uint32_t len)
{
  if (!len || len > BB_FRAME_MAX) return nullptr;
  IOMemoryDescriptor *memory = IOMemoryDescriptor::withAddressRange(address, len, kIODirectionOut, task);
  uint8_t *copy = static_cast<uint8_t *>(IOMallocData(len));
  bool ok = memory && copy && memory->prepare() == kIOReturnSuccess;
  if (ok) {
    ok = memory->readBytes(0, copy, len) == len;
    memory->complete();
  }
  OSSafeReleaseNULL(memory);
  if (!ok && copy) {
    IOFreeData(copy, len);
    copy = nullptr;
  }
  return copy;
}

static bool bb_async(IOExternalMethodArguments *args) { return args->asyncWakePort != MACH_PORT_NULL && args->asyncReference; }

static void bb_reply(IOExternalMethodArguments *args, IOReturn result, uint32_t count, uint64_t a = 0, uint64_t b = 0)
{
  io_user_reference_t values[2] = { a, b };
  OSAsyncReference64 reference;
  memset(reference, 0, sizeof reference);
  memcpy(reference, args->asyncReference, sizeof(io_user_reference_t) *
         (args->asyncReferenceCount < kOSAsyncRef64Count ? args->asyncReferenceCount : kOSAsyncRef64Count));
  CoachzBasebandAsync::send(reference, result, values, count);
}

// ------------------------------------------------------------------ AppleBasebandPCIInterface
class AppleBasebandPCIUserClient : public IOUserClient {
  OSDeclareDefaultStructors(AppleBasebandPCIUserClient)
  task_t fTask;
  uint32_t fChannel;
public:
  bool initWithTask(task_t task, void *security, UInt32 type, OSDictionary *properties) override
  {
    fTask = task;
    return IOUserClient::initWithTask(task, security, type, properties);
  }
  void setChannel(uint32_t channel) { fChannel = channel; }
  IOReturn clientClose() override
  {
    closeChannel();
    terminate();
    return kIOReturnSuccess;
  }
  void closeChannel()
  {
    bb_abort_reads(fChannel, this, kIOReturnAborted);
    IOLockLock(bb_lock);
    if (bb_ch[fChannel].owner == this) bb_ch[fChannel].owner = nullptr;
    IOLockUnlock(bb_lock);
  }
  IOReturn write(IOExternalMethodArguments *args);
  IOReturn read(IOExternalMethodArguments *args);
  IOReturn readRegister(IOExternalMethodArguments *args);
  IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *) override;
};
OSDefineMetaClassAndStructors(AppleBasebandPCIUserClient, IOUserClient)

IOReturn AppleBasebandPCIUserClient::write(IOExternalMethodArguments *args)
{
  uint8_t *copy = nullptr;
  uint32_t len = 0;
  if (bb_async(args)) {
    if (args->scalarInputCount < 2) return kIOReturnBadArgument;
    len = (uint32_t)args->scalarInput[1];
    copy = bb_copy_in(fTask, args->scalarInput[0], len);
  } else if (args->structureInputDescriptor) {
    IOMemoryDescriptor *memory = args->structureInputDescriptor;
    len = (uint32_t)memory->getLength();
    copy = len && len <= BB_FRAME_MAX ? static_cast<uint8_t *>(IOMallocData(len)) : nullptr;
    bool ok = copy && memory->prepare() == kIOReturnSuccess;
    if (ok) {
      ok = memory->readBytes(0, copy, len) == len;
      memory->complete();
    }
    if (!ok && copy) {
      IOFreeData(copy, len);
      copy = nullptr;
    }
  } else if (args->structureInput && args->structureInputSize) {
    len = args->structureInputSize;
    copy = len <= BB_FRAME_MAX ? static_cast<uint8_t *>(IOMallocData(len)) : nullptr;
    if (copy) memcpy(copy, args->structureInput, len);
  }
  if (!copy) return kIOReturnBadArgument;
  IOLockLock(bb_lock);
  bb_host_write(fChannel, copy, len);
  IOLockUnlock(bb_lock);
  IOFreeData(copy, len);
  if (bb_async(args)) bb_reply(args, kIOReturnSuccess, 1, len);
  return kIOReturnSuccess;
}

IOReturn AppleBasebandPCIUserClient::read(IOExternalMethodArguments *args)
{
  if (bb_async(args)) {
    if (args->scalarInputCount < 2 || !args->scalarInput[1]) return kIOReturnBadArgument;
    bb_read r;
    memset(&r, 0, sizeof r);
    memcpy(r.reference, args->asyncReference, sizeof(io_user_reference_t) *
           (args->asyncReferenceCount < kOSAsyncRef64Count ? args->asyncReferenceCount : kOSAsyncRef64Count));
    r.len = (uint32_t)args->scalarInput[1];
    r.owner = this;
    r.memory = IOMemoryDescriptor::withAddressRange(args->scalarInput[0], r.len, kIODirectionIn, fTask);
    if (!r.memory || r.memory->prepare() != kIOReturnSuccess) {
      OSSafeReleaseNULL(r.memory);
      return kIOReturnVMError;
    }
    IOLockLock(bb_lock);
    bb_channel *ch = &bb_ch[fChannel];
    const bool queued = ch->reads_waiting < BB_READS;
    if (queued) ch->reads[ch->reads_waiting++] = r;
    if (queued && ch->count && bb_complete_call) thread_call_enter(bb_complete_call);
    IOLockUnlock(bb_lock);
    if (!queued) {
      r.memory->complete();
      r.memory->release();
      return kIOReturnNoResources;
    }
    return kIOReturnSuccess;
  }
  // synchronous: the next frame, waiting up to BB_SYNC_READ_SECONDS
  uint64_t deadline = 0;
  clock_interval_to_deadline(BB_SYNC_READ_SECONDS, kSecondScale, &deadline);
  IOLockLock(bb_lock);
  bb_channel *ch = &bb_ch[fChannel];
  int waited = THREAD_AWAKENED;
  while (!ch->count && ch->owner == this && waited == THREAD_AWAKENED)
    waited = IOLockSleepDeadline(bb_lock, ch, deadline, THREAD_INTERRUPTIBLE);
  bb_frame frame = bb_pop(fChannel);
  IOLockUnlock(bb_lock);
  if (!frame.data) return waited == THREAD_TIMED_OUT ? kIOReturnTimeout : kIOReturnAborted;
  IOReturn result = kIOReturnSuccess;
  if (args->structureOutputDescriptor) {
    IOMemoryDescriptor *memory = args->structureOutputDescriptor;
    const uint32_t room = (uint32_t)memory->getLength(), n = frame.len < room ? frame.len : room;
    if (memory->prepare() == kIOReturnSuccess) {
      memory->writeBytes(0, frame.data, n);
      memory->complete();
      args->structureOutputDescriptorSize = n;
    } else {
      result = kIOReturnVMError;
    }
    if (frame.len > room) result = kIOReturnOverrun;
  } else if (args->structureOutput) {
    const uint32_t n = frame.len < args->structureOutputSize ? frame.len : args->structureOutputSize;
    memcpy(args->structureOutput, frame.data, n);
    if (frame.len > args->structureOutputSize) result = kIOReturnOverrun;
    args->structureOutputSize = n;
  } else {
    result = kIOReturnBadArgument;
  }
  IOFreeData(frame.data, frame.len);
  return result;
}

// IOABPClass::readRegister: one scalar, the register, and a structure output of the size asked for.
IOReturn AppleBasebandPCIUserClient::readRegister(IOExternalMethodArguments *args)
{
  if (args->scalarInputCount < 1) return kIOReturnBadArgument;
  const uint32_t reg = (uint32_t)args->scalarInput[0];   // pbl
  static uint32_t seen;
  if (reg < 32 && !(__atomic_fetch_or(&seen, 1u << reg, __ATOMIC_RELAXED) & (1u << reg)))
    printf("COACHZ baseband: %s register %u read, %u bytes\n", cbh_published[fChannel], reg,
           args->structureOutputDescriptor ? (uint32_t)args->structureOutputDescriptor->getLength() : args->structureOutputSize);
  if (args->structureOutput && args->structureOutputSize) {
    cbs_read_register(reg, static_cast<uint8_t *>(args->structureOutput), args->structureOutputSize);
    return kIOReturnSuccess;
  }
  if (IOMemoryDescriptor *memory = args->structureOutputDescriptor) {
    const uint32_t size = (uint32_t)memory->getLength();
    if (!size || size > BB_FRAME_MAX) return kIOReturnBadArgument;
    uint8_t *data = static_cast<uint8_t *>(IOMallocData(size));
    if (!data) return kIOReturnNoMemory;
    cbs_read_register(reg, data, size);
    IOReturn result = memory->prepare();
    if (result == kIOReturnSuccess) {
      memory->writeBytes(0, data, size);
      memory->complete();
      args->structureOutputDescriptorSize = size;
    }
    IOFreeData(data, size);
    return result;
  }
  return kIOReturnBadArgument;
}

// Selectors and shapes: coachz_bb_channels.h (libIOABP's IOConnectCall* sites).
IOReturn AppleBasebandPCIUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *,
                                                    OSObject *, void *)
{
  if (!args) return kIOReturnBadArgument;
  switch (selector) {
  case 0: {   // open
    IOLockLock(bb_lock);
    bb_channel *ch = &bb_ch[fChannel];
    const bool free_channel = !ch->owner || ch->owner == this;
    if (free_channel) {
      ch->owner = this;
      if (!ch->opens++) { printf("COACHZ baseband: %s opened\n", cbh_published[fChannel]); bb_ring("[qbb-trace] ch=%s opened\n", cbh_published[fChannel]); }
      if (fChannel == CBH_SAHARA && bb_boot_image_sent) {
        bb_boot_image_sent = false;
        bb_sahara_restart();
      }
    }
    IOLockUnlock(bb_lock);
    return free_channel ? kIOReturnSuccess : kIOReturnExclusiveAccess;
  }
  case 1:     // close
    closeChannel();
    return kIOReturnSuccess;
  case 2:
    return write(args);
  case 3:
    return read(args);
  case 4:     // sendImage (BHI): the modem is already running; the image is accepted and dropped
    printf("COACHZ baseband: %s sendImage %llu bytes dropped\n", cbh_published[fChannel], args->scalarInputCount > 1 ? args->scalarInput[1] : 0ull); bb_ring("[qbb-trace] ch=%s sendImage bytes=%llu\n", cbh_published[fChannel], args->scalarInputCount > 1 ? args->scalarInput[1] : 0ull);
    IOLockLock(bb_lock);
    if (fChannel == CBH_PBL) bb_boot_image_sent = true;
    IOLockUnlock(bb_lock);
    if (bb_async(args)) bb_reply(args, kIOReturnSuccess, 2, args->scalarInputCount > 1 ? args->scalarInput[1] : 0, 0);
    return kIOReturnSuccess;
  case 5:
    return readRegister(args);
  case 6:     // abort channel: pending reads end
    bb_abort_reads(fChannel, this, kIOReturnAborted);
    if (bb_async(args)) bb_reply(args, kIOReturnSuccess, 0);
    return kIOReturnSuccess;
  case 7:     // start channel
  case 9:     // map shared memory: nothing here reads it
  case 10:    // unmap
  case 12:    // deregister time event
    if (bb_async(args)) bb_reply(args, kIOReturnSuccess, 0);
    return kIOReturnSuccess;
  case 11:    // register time event: none is ever sent
    return kIOReturnSuccess;
  default:    // 8 time sync: no time base behind this channel
    printf("COACHZ baseband: channel %s selector %u unsupported\n", cbh_published[fChannel], selector); bb_ring("[qbb-trace] ch=%s unsup sel=%u\n", cbh_published[fChannel], selector);
    return kIOReturnUnsupported;
  }
}

class AppleBasebandPCIInterface : public IOService {
  OSDeclareDefaultStructors(AppleBasebandPCIInterface)
  uint32_t fChannel;
public:
  bool setup(uint32_t channel)
  {
    fChannel = channel;
    return setProperty(CBH_PROTOCOL_KEY, cbh_published[channel]);
  }
  // IOABPClass::start_nl puts ABPInterfaceProtocol straight in the IOServiceMatching dictionary. IOKit does not compare a key it does not know: the
  // family's matchPropertyTable does, and without it every client gets whichever channel comes first.
  bool matchPropertyTable(OSDictionary *table, SInt32 *score) override
  {
    return IOService::matchPropertyTable(table, score) && matchProtocol(table);
  }
  bool matchPropertyTable(OSDictionary *table) override
  {
    return IOService::matchPropertyTable(table) && matchProtocol(table);
  }
  bool matchProtocol(OSDictionary *table) const
  {
    OSString *wanted = OSDynamicCast(OSString, table->getObject(CBH_PROTOCOL_KEY));
    __atomic_fetch_add(&bb_ch_match_n, 1, __ATOMIC_RELAXED);
    return !wanted || wanted->isEqualTo(cbh_published[fChannel]);
  }
  IOReturn newUserClient(task_t task, void *security, UInt32 type, OSDictionary *properties, IOUserClient **out) override
  {
    if (!out) return kIOReturnBadArgument;
    *out = nullptr;
    static uint32_t seen;
    if (!(__atomic_fetch_or(&seen, 1u << fChannel, __ATOMIC_RELAXED) & (1u << fChannel)))
      __atomic_fetch_or(&bb_uc_mask, 4u, __ATOMIC_RELAXED); printf("COACHZ baseband: first user client on %s\n", cbh_published[fChannel]); bb_ring("[qbb-trace] first uc ch=%s\n", cbh_published[fChannel]);
    AppleBasebandPCIUserClient *client = OSTypeAlloc(AppleBasebandPCIUserClient);
    if (!client) return kIOReturnNoMemory;
    client->setChannel(fChannel);
    if (!client->initWithTask(task, security, type, properties) || !client->attach(this)) {
      client->release();
      return kIOReturnError;
    }
    if (!client->start(this)) {
      client->detach(this);
      client->release();
      return kIOReturnError;
    }
    *out = client;
    return kIOReturnSuccess;
  }
  IOReturn newUserClient(task_t task, void *security, UInt32 type, IOUserClient **out) override
  {
    return newUserClient(task, security, type, nullptr, out);
  }
};
OSDefineMetaClassAndStructors(AppleBasebandPCIInterface, IOService)

// ------------------------------------------------------------------ AppleBasebandPCIControl
class AppleBasebandPCIControlUserClient : public IOUserClient {
  OSDeclareDefaultStructors(AppleBasebandPCIControlUserClient)
  OSAsyncReference64 fLogs;
  bool fLogsPending;
public:
  void endLogs()
  {
    if (!fLogsPending) return;
    fLogsPending = false;
    io_user_reference_t none[1] = { 0 };
    CoachzBasebandAsync::send(fLogs, kIOReturnAborted, none, 1);
  }
  IOReturn clientClose() override
  {
    endLogs();
    terminate();
    return kIOReturnSuccess;
  }
  IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *) override
  {
    if (!args) return kIOReturnBadArgument;
    switch (selector) {
    case 0:   // open
    case 3:   // logger tune
      return kIOReturnSuccess;
    case 1:   // close
      endLogs();
      return kIOReturnSuccess;
    case 2:   // read logs: there are none; the request waits until close
      if (!bb_async(args) || fLogsPending) return kIOReturnBadArgument;
      memset(fLogs, 0, sizeof fLogs);
      memcpy(fLogs, args->asyncReference, sizeof(io_user_reference_t) *
             (args->asyncReferenceCount < kOSAsyncRef64Count ? args->asyncReferenceCount : kOSAsyncRef64Count));
      fLogsPending = true;
      return kIOReturnSuccess;
    default:
      return kIOReturnUnsupported;
    }
  }
};
OSDefineMetaClassAndStructors(AppleBasebandPCIControlUserClient, IOUserClient)

template <class Client>
static IOReturn bb_open(IOService *service, task_t task, void *security, UInt32 type, OSDictionary *properties, IOUserClient **out)
{
  if (!out) return kIOReturnBadArgument;
  *out = nullptr;
  Client *client = OSTypeAlloc(Client);
  if (!client) return kIOReturnNoMemory;
  if (!client->initWithTask(task, security, type, properties) || !client->attach(service)) {
    client->release();
    return kIOReturnError;
  }
  if (!client->start(service)) {
    client->detach(service);
    client->release();
    return kIOReturnError;
  }
  *out = client;
  return kIOReturnSuccess;
}

class AppleBasebandPCIControl : public IOService {
  OSDeclareDefaultStructors(AppleBasebandPCIControl)
public:
  IOReturn newUserClient(task_t t, void *s, UInt32 type, OSDictionary *p, IOUserClient **out) override
  {
    static uint32_t seen;
    if (!__atomic_exchange_n(&seen, 1, __ATOMIC_RELAXED)) { __atomic_fetch_or(&bb_uc_mask, 2u, __ATOMIC_RELAXED); printf("COACHZ baseband: first user client on AppleBasebandPCIControl\n"); bb_ring("[qbb-trace] first uc AppleBasebandPCIControl\n"); }
    return bb_open<AppleBasebandPCIControlUserClient>(this, t, s, type, p, out);
  }
  IOReturn newUserClient(task_t t, void *s, UInt32 type, IOUserClient **out) override { return newUserClient(t, s, type, nullptr, out); }
};
OSDefineMetaClassAndStructors(AppleBasebandPCIControl, IOService)

// ------------------------------------------------------------------ AppleBaseband
class AppleBasebandUserClient : public IOUserClient {
  OSDeclareDefaultStructors(AppleBasebandUserClient)
public:
  IOReturn clientClose() override
  {
    terminate();
    return kIOReturnSuccess;
  }
  IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *) override
  {
    if (!args) return kIOReturnBadArgument;
    uint64_t out[4] = { 0 };
    uint32_t nout = args->scalarOutputCount < 4 ? args->scalarOutputCount : 4;
    IOLockLock(bb_lock);
    const int result = cbc_call(&bb_control, selector, args->scalarInput, args->scalarInputCount, out, &nout);
    // A reset or power-on goes back to before SendImage: nothing greets until the next one.
    if (!result && (selector == CBC_RESET_MODEM || selector == CBC_POWERCYCLE || (selector == CBC_POWER && args->scalarInputCount && args->scalarInput[0]))) {
      bb_boot_image_sent = false;
      bb_flush(CBH_SAHARA);
    }
    IOLockUnlock(bb_lock);
    {
      uint32_t idx = __atomic_fetch_add(&bb_hist_n, 1, __ATOMIC_RELAXED);
      if (idx < BB_HIST_MAX) {
        bb_hist[idx].sel = selector;
        bb_hist[idx].res = result;
        bb_hist[idx].in0 = args->scalarInputCount ? args->scalarInput[0] : 0ull;
        bb_hist[idx].in1 = args->scalarInputCount > 1 ? args->scalarInput[1] : 0ull;
        bb_hist[idx].out0 = nout ? out[0] : 0ull;
        bb_hist[idx].nin = (uint8_t)(args->scalarInputCount < 255 ? args->scalarInputCount : 255);
        bb_hist[idx].nout = (uint8_t)nout;
      }
    }
    if (result == CBC_UNSUPPORTED) printf("COACHZ baseband: AppleBaseband selector %u unsupported\n", selector);
    for (uint32_t i = 0; i < nout; i++) args->scalarOutput[i] = out[i];
    args->scalarOutputCount = nout;
    return result;
  }
};
OSDefineMetaClassAndStructors(AppleBasebandUserClient, IOUserClient)

class AppleBaseband : public IOService {
  OSDeclareDefaultStructors(AppleBaseband)
public:
  IOReturn newUserClient(task_t t, void *s, UInt32 type, OSDictionary *p, IOUserClient **out) override
  {
    if (!(__atomic_fetch_or(&bb_uc_mask, 1u, __ATOMIC_RELAXED) & 1u)) bb_ring("[qbb-trace] first uc AppleBaseband\n");
    return bb_open<AppleBasebandUserClient>(this, t, s, type, p, out);
  }
  IOReturn newUserClient(task_t t, void *s, UInt32 type, IOUserClient **out) override { return newUserClient(t, s, type, nullptr, out); }
};
OSDefineMetaClassAndStructors(AppleBaseband, IOService)

#include "hakios.mars_qbb_upstream_pdp.inc"

// ------------------------------------------------------------------ the data plane's kernel services
// ABM's data::TransportService calls ApplePDPHelperInterface::getInstance()->enableMetadataTrailer() without a null check, and getInstance
// is null without an AppleIPAppender service to open. ApplePDPHelper picks its variant by which PDP manager is registered; this is the Mav
// one. Nothing is behind them until pdp_ip exists: every AppleIPAppender method (0 addFlow ... 20 registerFilterRuleCallBack, libApplePDPHelper)
// succeeds with zeroed outputs, and the first use of each selector is logged.
class AppleIPAppenderUserClient : public IOUserClient {
  OSDeclareDefaultStructors(AppleIPAppenderUserClient)
public:
  IOReturn clientClose() override
  {
    terminate();
    return kIOReturnSuccess;
  }
  IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *) override
  {
    if (!args) return kIOReturnBadArgument;
    // Capture the first call shape for each helper operation, including the traffic gate.
    // Payloads can contain network identities. Record only sizes and counts.
    static uint32_t shapes_seen;
    if (selector < 32 && !(__atomic_fetch_or(&shapes_seen, 1u << selector, __ATOMIC_RELAXED) & (1u << selector)))
      printf("COACHZ pdp: appender selector %u scalar-in %u scalar-out %u struct-in %llu struct-out %llu descriptor-in %llu descriptor-out %llu\n",
        selector, args->scalarInputCount, args->scalarOutputCount,
        static_cast<unsigned long long>(args->structureInputSize), static_cast<unsigned long long>(args->structureOutputSize),
        static_cast<unsigned long long>(args->structureInputDescriptor ? args->structureInputDescriptor->getLength() : 0),
        static_cast<unsigned long long>(args->structureOutputDescriptor ? args->structureOutputDescriptor->getLength() : 0));
    if (selector == 16) {
      if (args->scalarInputCount != 2) return kIOReturnBadArgument;
      return bb_pdp_block(static_cast<uint32_t>(args->scalarInput[0]), static_cast<uint32_t>(args->scalarInput[1]));
    }
    static uint32_t seen;
    if (selector < 32 && !(__atomic_fetch_or(&seen, 1u << selector, __ATOMIC_RELAXED) & (1u << selector)))
      printf("COACHZ baseband: AppleIPAppender selector %u answered with zeros\n", selector);
    for (uint32_t i = 0; i < args->scalarOutputCount; i++) args->scalarOutput[i] = 0;
    if (args->structureOutput && args->structureOutputSize) bzero(args->structureOutput, args->structureOutputSize);
    if (args->structureOutputDescriptor) args->structureOutputDescriptorSize = 0;
    return kIOReturnSuccess;
  }
};
OSDefineMetaClassAndStructors(AppleIPAppenderUserClient, IOUserClient)

class AppleIPAppender : public IOService {
  OSDeclareDefaultStructors(AppleIPAppender)
public:
  IOReturn newUserClient(task_t t, void *s, UInt32 type, OSDictionary *p, IOUserClient **out) override
  {
    if (!(__atomic_fetch_or(&bb_uc_mask, 8u, __ATOMIC_RELAXED) & 8u)) bb_ring("[qbb-trace] first uc AppleIPAppender\n");
    return bb_open<AppleIPAppenderUserClient>(this, t, s, type, p, out);
  }
  IOReturn newUserClient(task_t t, void *s, UInt32 type, IOUserClient **out) override { return newUserClient(t, s, type, nullptr, out); }
};
OSDefineMetaClassAndStructors(AppleIPAppender, IOService)

// libPCITransport's pci::event::PDPListener matches the base class, ApplePDPHelper the leaf and AppleBasebandPCIPDPManager.
class AppleBasebandPCIPDPManagerBase : public IOService {
  OSDeclareDefaultStructors(AppleBasebandPCIPDPManagerBase)
};
OSDefineMetaClassAndStructors(AppleBasebandPCIPDPManagerBase, IOService)

class AppleBasebandPCIPDPManager : public AppleBasebandPCIPDPManagerBase {
  OSDeclareDefaultStructors(AppleBasebandPCIPDPManager)
};
OSDefineMetaClassAndStructors(AppleBasebandPCIPDPManager, AppleBasebandPCIPDPManagerBase)

class AppleBasebandPCIMAVPDPManager : public AppleBasebandPCIPDPManager {
  OSDeclareDefaultStructors(AppleBasebandPCIMAVPDPManager)
};
OSDefineMetaClassAndStructors(AppleBasebandPCIMAVPDPManager, AppleBasebandPCIPDPManager)

// ------------------------------------------------------------------ publication and the Wi-Fi thread's entry points
template <class Service>
static Service *bb_publish(IOService *provider, uint32_t channel = ~0u)
{
  Service *service = OSTypeAlloc(Service);
  bool ok = service && service->init();
  if (ok && channel != ~0u) {
    AppleBasebandPCIInterface *interface = OSDynamicCast(AppleBasebandPCIInterface, service);
    ok = interface && interface->setup(channel);
  }
  ok = ok && service->attach(provider);
  if (ok && !service->start(provider)) {
    service->detach(provider);
    ok = false;
  }
  if (!ok) {
    OSSafeReleaseNULL(service);
    return nullptr;
  }
  service->registerService();
  return service;
}

// The modem's QRTR is up (GLINK started): publish the services ABM looks for. `send` and `del_client` run on the Wi-Fi thread only.
extern "C" int coachz_baseband_configure(void (*send)(uint32_t, uint32_t, uint32_t, const void *, uint32_t), void (*del_client)(uint32_t))
{
  if (!coachz_baseband_enabled() || bb_published) return -1;
  bb_init();
  bb_pdp_init();
  bb_send = send;
  bb_del_client = del_client;
  IOService *provider = IOService::getResourceService();
  int made = 0;
  made += provider && bb_publish<AppleBaseband>(provider);
  made += provider && bb_publish<AppleBasebandPCIControl>(provider);
  for (uint32_t c = 0; c < CBH_PUBLISHED; c++) made += provider && bb_publish<AppleBasebandPCIInterface>(provider, c);
  made += provider && bb_publish<AppleBasebandPCIMAVPDPManager>(provider);
  made += provider && bb_publish<AppleIPAppender>(provider);
  bb_published = 1;
  const int expected = (int)(4u + CBH_PUBLISHED);
  printf("COACHZ baseband: %d of %d services published (AppleBaseband, AppleBasebandPCIControl, %u channels, the PDP manager, AppleIPAppender)\n", made, expected, CBH_PUBLISHED);
  bb_ring("[qbb-trace] published=%d/%d\n", made, expected);
  return made == expected ? 0 : -1;
}

extern "C" void coachz_baseband_new_server(uint32_t service, uint32_t version_instance, uint32_t node, uint32_t port)
{
  if (!coachz_baseband_enabled()) return;
  bb_init();
  IOLockLock(bb_lock);
  cbq_server_new(&bb_qmux, service, version_instance, node, port);
  if (service == 3u && !bb_early_lte_sent) {
    uint32_t lte_only = 0;
    PE_parse_boot_argn("modem_nas_lte_only", &lte_only, sizeof(lte_only));
    if (lte_only != 0) {
      bb_early_lte_sent = 1;
      __atomic_store_n(&bb_nas_cmd, 4u, __ATOMIC_RELEASE);
      bb_ring("[nas-p] early LTE-only mode_pref=0x10 (temporary) queued on NAS server up\n");
    }
  }
  IOLockUnlock(bb_lock);
}

extern "C" void coachz_baseband_del_server(uint32_t service, uint32_t node, uint32_t port)
{
  if (!bb_lock) return;
  IOLockLock(bb_lock);
  cbq_server_del(&bb_qmux, service, node, port);
  if (service == CBD_SVC_WDS) bzero(bb_pdp_clients, sizeof bb_pdp_clients);
  IOLockUnlock(bb_lock);
}

// QRTR data for one of the bridge's client ports: 1 when the port is the bridge's.
extern "C" int coachz_baseband_qrtr(uint32_t dst_port, uint32_t src_node, uint32_t, const void *body, uint32_t size)
{
  if (dst_port < CBQ_PORT_BASE || dst_port >= CBQ_PORT_BASE + CBQ_MAX_CLIENTS) return 0;
  if (!bb_lock) return 1;
  if (dst_port == BB_IMSC_PORT) {
    const uint8_t *sdu = static_cast<const uint8_t *>(body);
    if (size >= 7u) {
      uint32_t type = sdu[0], msg = cbd_rd16(sdu + 3);
      uint32_t err = (type == 2u && cbd_sdu_ok(sdu, size)) ? cbd_error(sdu, size) : 0xfffeu;
      bb_ic_rx++;
      if (type == 2u && msg == 0x98u) bb_ic_b = (int)err;
    }
    return 1;
  }
  if (dst_port == BB_IMSA_PORT) {
    const uint8_t *sdu = static_cast<const uint8_t *>(body);
    if (size >= 7u) {
      uint32_t type = sdu[0], msg = cbd_rd16(sdu + 3);
      uint32_t err = (type == 2u && cbd_sdu_ok(sdu, size)) ? cbd_error(sdu, size) : 0xfffeu;
      const uint8_t *v = nullptr; uint16_t vl = 0;
      bb_ia_rx++;
      if (type == 4u) {
        bb_ia_ind_n++;
        bb_ia_ind_m = msg;
        char tlvs[64]; int tp = 0; tlvs[0] = 0;
        uint32_t total = cbd_rd16(sdu + 5);
        uint32_t end = (7u + total < size) ? (7u + total) : size;
        for (uint32_t off = 7u; off + 3u <= end && tp < (int)sizeof(tlvs) - 10;) {
          uint8_t tid = sdu[off]; uint16_t tlen = cbd_rd16(sdu + off + 1);
          off += 3u; if (off + tlen > end) break;
          tp += snprintf(tlvs + tp, sizeof(tlvs) - (size_t)tp, "%s%x:%u", tp ? "," : "", tid, (unsigned)tlen);
          off += tlen;
        }
        int r01 = -1, e10 = -1; uint32_t s11 = 0, n13 = 0; char s12[48]; s12[0] = 0;
        if (bb_qmi_tlv(sdu, size, 0x01u, &v, &vl) && vl >= 1u) r01 = (int)v[0];
        if (bb_qmi_tlv(sdu, size, 0x10u, &v, &vl) && vl >= 2u) e10 = (int)cbd_rd16(v);
        if (bb_qmi_tlv(sdu, size, 0x11u, &v, &vl) && vl >= 4u) s11 = cbd_rd32(v);
        if (bb_qmi_tlv(sdu, size, 0x13u, &v, &vl) && vl >= 4u) n13 = cbd_rd32(v);
        if (msg == 0x23u && bb_qmi_tlv(sdu, size, 0x12u, &v, &vl) && vl >= 2u) {
          uint16_t sl = cbd_rd16(v);
          if (sl > (uint16_t)(vl - 2u)) sl = (uint16_t)(vl - 2u);
          if (sl > sizeof(s12) - 1u) sl = sizeof(s12) - 1u;
          for (uint16_t k = 0; k < sl; k++) {
            uint8_t ch = v[2 + k];
            s12[k] = (ch >= 0x20 && ch <= 0x7e) ? (char)ch : '.';
          }
          s12[sl] = 0;
        }
        bb_ring("[imsa-ind] n=%u m=0x%x tlv=(%s) 01=%d 10=%d 11=%u 13=%u s12=[%s]\n",
                bb_ia_ind_n, msg, tlvs, r01, e10, s11, n13, s12);
        if (msg == 0x23u && r01 >= 0) bb_ia_r_st = r01;
        if (msg == 0x24u && bb_qmi_tlv(sdu, size, 0x10u, &v, &vl) && vl >= 1u) bb_ia_r_st = (int)v[0];
        if (msg == 0x24u && bb_qmi_tlv(sdu, size, 0x12u, &v, &vl) && vl >= 4u) bb_ia_r_st = (int)cbd_rd32(v);
      } else if (type == 2u && msg == 0x33u) {
        bb_ia_b = (int)err;
      } else if (type == 2u && msg == 0x22u) {
        bb_ia_ind_e = (int)err;
      } else if (type == 2u && msg == 0x20u) {
        bb_ia_r_e = (int)err;
        int t10 = -1, t11 = -1; uint32_t t12 = 0; char tlvs[48]; int tp = 0; tlvs[0] = 0;
        uint32_t total = cbd_rd16(sdu + 5);
        uint32_t end = (7u + total < size) ? (7u + total) : size;
        for (uint32_t off = 7u; off + 3u <= end && tp < (int)sizeof(tlvs) - 10;) {
          uint8_t tid = sdu[off]; uint16_t tlen = cbd_rd16(sdu + off + 1);
          off += 3u; if (off + tlen > end) break;
          tp += snprintf(tlvs + tp, sizeof(tlvs) - (size_t)tp, "%s%x:%u", tp ? "," : "", tid, (unsigned)tlen);
          off += tlen;
        }
        if (bb_qmi_tlv(sdu, size, 0x10u, &v, &vl) && vl >= 1u) { t10 = (int)v[0]; bb_ia_r_st = t10; }
        if (bb_qmi_tlv(sdu, size, 0x11u, &v, &vl) && vl >= 2u) t11 = (int)cbd_rd16(v);
        if (bb_qmi_tlv(sdu, size, 0x12u, &v, &vl) && vl >= 4u) t12 = cbd_rd32(v);
        bb_ring("[imsa-rsp] m=0x20 e=%x tlv=(%s) 10=%d 11=%d 12=%u\n", err, tlvs, t10, t11, t12);
      } else if (type == 2u && msg == 0x21u) {
        bb_ia_s_e = (int)err;
        if (bb_qmi_tlv(sdu, size, 0x16u, &v, &vl) && vl >= 4u) bb_ia_s16 = cbd_rd32(v);
        if (bb_qmi_tlv(sdu, size, 0x17u, &v, &vl) && vl >= 4u) bb_ia_s17 = cbd_rd32(v);
      }
    }
    return 1;
  }
  if (dst_port == BB_WDS_IMS_PORT) {
    const uint8_t *sdu = static_cast<const uint8_t *>(body);
    if (size >= 7u) {
      uint32_t type = sdu[0], msg = cbd_rd16(sdu + 3);
      uint32_t err = (type == 2u && cbd_sdu_ok(sdu, size)) ? cbd_error(sdu, size) : 0xfffeu;
      const uint8_t *v = nullptr; uint16_t vl = 0;
      if (type == 2u && msg == 0xa2u) {
        bb_wi_bind_e = (int)err;
      } else if (type == 2u && msg == 0x4du) {
        bb_wi_fam_e = (int)err;
      } else if (type == 2u && msg == 0x20u) {
        bb_wi_start_e = (int)err;
        if (err == 0u && bb_qmi_tlv(sdu, size, 0x01u, &v, &vl) && vl >= 4u)
          bb_wi_hdl = (uint32_t)v[0] | ((uint32_t)v[1] << 8) | ((uint32_t)v[2] << 16) | ((uint32_t)v[3] << 24);
        if (bb_qmi_tlv(sdu, size, 0x10u, &v, &vl) && vl >= 2u) bb_wi_rsn = (int)cbd_rd16(v);
        if (bb_qmi_tlv(sdu, size, 0x11u, &v, &vl) && vl >= 4u) {
          bb_wi_vty = (int)cbd_rd16(v);
          bb_wi_vcd = (int)(int16_t)cbd_rd16(v + 2);
        }
      } else if (type == 2u && msg == 0x2du) {
        bb_wi_set_e = (int)err;
        if (bb_qmi_tlv(sdu, size, 0x1eu, &v, &vl) && vl >= 4u) bb_wi_ip4 = 1;
        if (bb_qmi_tlv(sdu, size, 0x25u, &v, &vl) && vl >= 17u) {
          bb_wi_ip6 = 1;
          memcpy(bb_wi_ip6_addr, v, 16);
          __atomic_store_n(&bb_wi_ip6_notify, 1u, __ATOMIC_RELEASE);
        }
        if (bb_qmi_tlv(sdu, size, 0x2bu, &v, &vl) && vl >= 1u) bb_wi_pcscf |= 1;
        if (bb_qmi_tlv(sdu, size, 0x2cu, &v, &vl) && vl >= 1u) bb_wi_pcscf |= 2;
        if (bb_qmi_tlv(sdu, size, 0x29u, &v, &vl) && vl >= 4u) bb_wi_mtu = (int)cbd_rd16(v);
      } else if (type == 2u && msg == 0x21u) {
        bb_wi_stop_e = (int)err;
      }
    }
    return 1;
  }
  if (dst_port == BB_NAS_PROBE_PORT) {
    const uint8_t *sdu = static_cast<const uint8_t *>(body);
    if (size >= 7u) {
      uint32_t txn = cbd_rd16(sdu + 1), type = sdu[0], msg = cbd_rd16(sdu + 3);
      uint32_t err = (type == 2u && cbd_sdu_ok(sdu, size)) ? cbd_error(sdu, size) : 0xfffeu;
      const uint8_t *mv = nullptr; uint16_t mvl = 0;
      int mp = (bb_qmi_tlv(sdu, size, 0x11u, &mv, &mvl) && mvl >= 2u) ? (int)cbd_rd16(mv) : -1;
      bb_np_rx_n++;
      if (type == 2u && msg == 0x34u) {
        if (txn == 1u) { bb_np_g1_e = (int)err; bb_np_mp1 = mp; }
        else if (txn == 3u) { bb_np_g2_e = (int)err; bb_np_mp2 = mp; }
        else if (txn == 5u) { bb_np_g3_e = (int)err; bb_np_mp3 = mp; }
      } else if (type == 2u && msg == 0x33u) {
        if (txn == 2u) bb_np_s1_e = (int)err;
        else if (txn == 4u) bb_np_s2_e = (int)err;
      }
    }
    return 1;
  }
  if (dst_port == BB_WDS_PROBE_PORT) {
    const uint8_t *sdu = static_cast<const uint8_t *>(body);
    if (size >= 7u) {
      uint32_t type = sdu[0], msg = cbd_rd16(sdu + 3);
      uint32_t err = (type == 2u && cbd_sdu_ok(sdu, size)) ? cbd_error(sdu, size) : 0xfffeu;
      bb_wp_rx_n++;
      if (type == 4u && msg == 0x22u) {
        bb_wp_ind_n++;
      } else if (type == 2u && msg == 0xa2u) {
        bb_wp_bind_e = (int)err;
      } else if (type == 2u && msg == 0x4du) {
        bb_wp_fam_e = (int)err;
      } else if (type == 2u && msg == 0x20u) {
        bb_wp_start_e = (int)err;
        const uint8_t *v = nullptr; uint16_t vl = 0;
        if (bb_qmi_tlv(sdu, size, 0x01u, &v, &vl) && vl >= 4u) bb_wp_hdl = cbd_rd32(v);
        if (bb_qmi_tlv(sdu, size, 0x10u, &v, &vl) && vl >= 2u) bb_wp_rsn = (int)cbd_rd16(v);
        if (bb_qmi_tlv(sdu, size, 0x11u, &v, &vl) && vl >= 4u) {
          bb_wp_vty = (int)cbd_rd16(v);
          bb_wp_vcd = (int)(int16_t)cbd_rd16(v + 2);
        }
      } else if (type == 2u && msg == 0x2du) {
        bb_wp_set_e = (int)err;
        const uint8_t *v = nullptr; uint16_t vl = 0;
        if (bb_qmi_tlv(sdu, size, 0x1eu, &v, &vl) && vl == 4u) {
          bb_wp_ip4_ok = 1;
          bb_wp_ip4 = cbd_rd32(v);
        }
        if (bb_qmi_tlv(sdu, size, 0x20u, &v, &vl) && vl == 4u) { bb_wp_gw4_ok = 1; bb_wp_gw4 = cbd_rd32(v); }
        if (bb_qmi_tlv(sdu, size, 0x15u, &v, &vl) && vl == 4u) { bb_wp_dns4_ok = 1; bb_wp_dns4 = cbd_rd32(v); }
        if (bb_qmi_tlv(sdu, size, 0x16u, &v, &vl) && vl == 4u) { bb_wp_dns4_2_ok = 1; bb_wp_dns4_2 = cbd_rd32(v); }
        if (bb_qmi_tlv(sdu, size, 0x21u, &v, &vl) && vl == 4u) { bb_wp_mask4_ok = 1; bb_wp_mask4 = cbd_rd32(v); }
        if (bb_qmi_tlv(sdu, size, 0x25u, &v, &vl) && vl == 17u) bb_wp_ip6_ok = 1;
        if (bb_qmi_tlv(sdu, size, 0x29u, &v, &vl) && vl == 4u) bb_wp_mtu = cbd_rd32(v);
        if (bb_qmi_tlv(sdu, size, 0x14u, &v, &vl)) bb_wp_apn_len = (int)vl;
      } else if (type == 2u && msg == 0x21u) {
        bb_wp_stop_e = (int)err;
      }
    }
    return 1;
  }
  if (dst_port == BB_DMS_PROBE_PORT) {
    const uint8_t *sdu = static_cast<const uint8_t *>(body);
    if (size >= 7u) {
      uint32_t txn = cbd_rd16(sdu + 1), type = sdu[0], msg = cbd_rd16(sdu + 3);
      uint32_t err = (type == 2u && cbd_sdu_ok(sdu, size)) ? cbd_error(sdu, size) : 0xfffeu;
      const uint8_t *v = nullptr; uint16_t vl = 0;
      int mode = (bb_qmi_tlv(sdu, size, 0x01u, &v, &vl) && vl >= 1u) ? (int)v[0] : -1;
      bb_dms_probe_rx_n++;
      if (type == 2u && msg == 0x2du) {
        const uint8_t *rv = nullptr; uint16_t rvl = 0;
        if (bb_qmi_tlv(sdu, size, 0x10u, &rv, &rvl) && rvl >= 2u) bb_dp_reason = (int)cbd_rd16(rv);
        const uint8_t *hv = nullptr; uint16_t hvl = 0;
        if (bb_qmi_tlv(sdu, size, 0x11u, &hv, &hvl) && hvl >= 1u) bb_dp_hw = (int)hv[0];
        if (txn == 1u) { bb_dp_g1_e = (int)err; bb_dp_g1_m = mode; }
        else if (txn == 3u) { bb_dp_g2_m = mode; }
        else if (txn == 6u) { bb_dp_g3_m = mode; }
        else if (txn == 7u) { bb_dp_gf_m = mode; }
      } else if (type == 2u && msg == 0x2eu) {
        if (txn == 2u) bb_dp_s0a_e = (int)err;
        else if (txn == 4u) bb_dp_s1_e = (int)err;
        else if (txn == 5u) bb_dp_s0b_e = (int)err;
      }
    }
    return 1;
  }
  IOLockLock(bb_lock);
  const struct cbq_result r = cbq_from_modem(&bb_qmux, dst_port, src_node, static_cast<const uint8_t *>(body), size, bb_out, sizeof bb_out);
  if (r.kind == CBQ_TO_HOST && r.channel == CBQ_INTERNAL) {
    bb_trace("int-rx", 0, r.service, r.cid, static_cast<const uint8_t *>(body), size);
    if (bb_esim_slot >= 0 && dst_port == CBQ_PORT_BASE + (uint32_t)bb_esim_slot) {
      cbe_answer(&bb_esim, static_cast<const uint8_t *>(body), size, bb_now_ms());
    } else if (cbd_answer(&bb_data, r.service, static_cast<const uint8_t *>(body), size)) bb_data_step();
  } else if (r.kind == CBQ_TO_HOST) {
    if (r.service == CBD_SVC_WDS) bb_pdp_note(dst_port, r.cid, r.channel, static_cast<const uint8_t *>(body), size);
    // A temporary eUICC card-status indication is not the restored logical SIM.
    const uint8_t *sdu = static_cast<const uint8_t *>(body);
    if (bb_esim.freeze && r.service == CBE_SVC_UIM && size >= 7 &&
        sdu[0] == CBQ_QMI_INDICATION && cbd_rd16(sdu + 3) == 0x32u) {
      IOLockUnlock(bb_lock);
      return 1;
    }
    const uint32_t fixed = cbe_card_status_fix(&bb_esim, r.service,
      static_cast<const uint8_t *>(body), size, bb_fix, sizeof bb_fix);
    if (fixed) {
      cbq_frame_header(bb_out, fixed, r.service, r.cid);
      memcpy(bb_out + CBQ_HDR, bb_fix, fixed);
      bb_push(r.channel == 0 ? CBH_QMUX1 : CBH_QMUX2, bb_out, CBQ_HDR + fixed);
    } else bb_push(r.channel == 0 ? CBH_QMUX1 : CBH_QMUX2, bb_out, r.len);
    bb_sim_answer(r, sdu, size);   // after the answer itself: bb_activation_indicate reuses bb_out
  }
  IOLockUnlock(bb_lock);
  return 1;
}

// On the Wi-Fi thread: QMI requests for the modem, then DEL_CLIENT for released clients.
extern "C" void coachz_baseband_poll(void)
{
  if (!bb_lock || !bb_send) return;
  bb_tx batch[16];
  uint32_t n = 0, released[16], r = 0, port;
  IOLockLock(bb_lock);
  bb_esim_step();
  while (bb_tx_count && n < 16) {
    batch[n++] = bb_txq[bb_tx_head];
    bb_tx_head = (bb_tx_head + 1) % BB_TX;
    bb_tx_count--;
  }
  while (r < 16 && (port = cbq_next_release(&bb_qmux))) released[r++] = port;
  uint32_t iccmd = __atomic_exchange_n(&bb_ic_cmd, 0u, __ATOMIC_ACQ_REL);
  uint32_t icnode = 0, icport = 0;
  if (iccmd) {
    const struct cbq_server *ics = cbq_server_find(&bb_qmux, 0x12u);
    if (ics) { icnode = ics->node; icport = ics->port; } else { iccmd = 0; }
  }
  uint32_t iacmd = __atomic_exchange_n(&bb_ia_cmd, 0u, __ATOMIC_ACQ_REL);
  uint32_t ianode = 0, iaport = 0;
  if (iacmd) {
    const struct cbq_server *ias = cbq_server_find(&bb_qmux, 0x21u);
    if (ias) { ianode = ias->node; iaport = ias->port; } else { iacmd = 0; }
  }
  uint32_t wicmd = __atomic_exchange_n(&bb_wi_cmd, 0u, __ATOMIC_ACQ_REL);
  uint32_t winode = 0, wiport = 0, wihdl = bb_wi_hdl;
  if (wicmd) {
    const struct cbq_server *ws2 = cbq_server_find(&bb_qmux, 1u);
    if (ws2) { winode = ws2->node; wiport = ws2->port; } else { wicmd = 0; }
  }
  uint32_t ncmd = __atomic_exchange_n(&bb_nas_cmd, 0u, __ATOMIC_ACQ_REL);
  uint32_t nnode = 0, nport = 0;
  if (ncmd) {
    const struct cbq_server *ns = cbq_server_find(&bb_qmux, 3u);
    if (ns) { nnode = ns->node; nport = ns->port; } else { ncmd = 0; }
  }
  uint32_t dcmd = __atomic_exchange_n(&bb_dms_cmd, 0u, __ATOMIC_ACQ_REL);
  uint32_t dnode = 0, dport = 0;
  if (dcmd) {
    const struct cbq_server *ds = cbq_server_find(&bb_qmux, 2u);
    if (ds) { dnode = ds->node; dport = ds->port; } else { dcmd = 0; }
  }
  uint32_t wcmd = __atomic_exchange_n(&bb_wds_cmd, 0u, __ATOMIC_ACQ_REL);
  uint32_t wnode = 0, wport = 0, whdl = bb_wp_hdl;
  if (wcmd) {
    const struct cbq_server *ws = cbq_server_find(&bb_qmux, 1u);
    if (ws) { wnode = ws->node; wport = ws->port; } else { wcmd = 0; }
  }
  uint32_t wi_ip6_go = __atomic_exchange_n(&bb_wi_ip6_notify, 0u, __ATOMIC_ACQ_REL);
  uint8_t wi_ip6_copy[16];
  if (wi_ip6_go) memcpy(wi_ip6_copy, bb_wi_ip6_addr, 16);
  IOLockUnlock(bb_lock);
  if (wi_ip6_go) {
    hakios_imsd_dcm_set_bearer_ipv6(wi_ip6_copy);
  }
  if (iccmd == 1u) {
    /* QMI_IMS_BIND_SUBSCRIPTION (0x12/0x98): TLV 0x01=0 (primary sub) */
    uint8_t req[14] = { 0x00, 0x01, 0x00, 0x98, 0x00, 0x07, 0x00, 0x01, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00 };
    bb_send(BB_IMSC_PORT, icnode, icport, req, sizeof req);
  } else if (iccmd == 2u) {
    /* QMI_IMS_SETTINGS_SET_SERVICE_ENABLE_CONFIG (0x12/0x8f), mirroring ios-hyper-gsi */
    uint8_t s26[7 + 18] = { 0x00, 0x02, 0x00, 0x8f, 0x00, 18, 0,
      0x13, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x26, 4, 0, 2, 0, 0, 0 };
    uint8_t s27[7 + 18] = { 0x00, 0x03, 0x00, 0x8f, 0x00, 18, 0,
      0x13, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x27, 4, 0, 2, 0, 0, 0 };
    uint8_t s2c[7 + 8] = { 0x00, 0x04, 0x00, 0x8f, 0x00, 8, 0,
      0x2c, 1, 0, 1, 0x2d, 1, 0, 0 };
    uint8_t svc[7 + 12] = { 0x00, 0x05, 0x00, 0x8f, 0x00, 12, 0,
      0x10, 1, 0, 1, 0x11, 1, 0, 0, 0x14, 1, 0, 1 };
    uint8_t s23[7 + 15] = { 0x00, 0x06, 0x00, 0x8f, 0x00, 15, 0,
      0x13, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x23, 1, 0, 0 };
    bb_send(BB_IMSC_PORT, icnode, icport, s26, sizeof s26);
    bb_send(BB_IMSC_PORT, icnode, icport, s27, sizeof s27);
    bb_send(BB_IMSC_PORT, icnode, icport, s2c, sizeof s2c);
    bb_send(BB_IMSC_PORT, icnode, icport, svc, sizeof svc);
    bb_send(BB_IMSC_PORT, icnode, icport, s23, sizeof s23);
  } else if (iccmd == 3u) {
    /* Re-assert IMSS 0x8f with 26/27=5 once LTE/IMS is ready */
    uint8_t s26[7 + 18] = { 0x00, 0x07, 0x00, 0x8f, 0x00, 18, 0,
      0x13, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x26, 4, 0, 5, 0, 0, 0 };
    uint8_t s27[7 + 18] = { 0x00, 0x08, 0x00, 0x8f, 0x00, 18, 0,
      0x13, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x27, 4, 0, 5, 0, 0, 0 };
    uint8_t svc[7 + 12] = { 0x00, 0x09, 0x00, 0x8f, 0x00, 12, 0,
      0x10, 1, 0, 1, 0x11, 1, 0, 0, 0x14, 1, 0, 1 };
    bb_send(BB_IMSC_PORT, icnode, icport, s26, sizeof s26);
    bb_send(BB_IMSC_PORT, icnode, icport, s27, sizeof s27);
    bb_send(BB_IMSC_PORT, icnode, icport, svc, sizeof svc);
  }
  if (iacmd == 1u) {
    /* QMI_IMSA_BIND_SUBSCRIPTION (0x21/0x33): TLV 0x10=0 (primary sub) */
    uint8_t req[14] = { 0x00, 0x01, 0x00, 0x33, 0x00, 0x07, 0x00, 0x10, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00 };
    bb_ia_tx++;
    bb_send(BB_IMSA_PORT, ianode, iaport, req, sizeof req);
  } else if (iacmd == 2u) {
    /* QMI_IMSA_IND_REG (0x21/0x22): reg/svc/rat handover=1 */
    uint8_t req[19] = {
      0x00, 0x02, 0x00, 0x22, 0x00, 0x0c, 0x00,
      0x10, 0x01, 0x00, 0x01,
      0x11, 0x01, 0x00, 0x01,
      0x12, 0x01, 0x00, 0x01
    };
    bb_ia_tx++;
    bb_send(BB_IMSA_PORT, ianode, iaport, req, sizeof req);
  } else if (iacmd == 3u) {
    uint8_t req[7] = { 0x00, 0x03, 0x00, 0x20, 0x00, 0x00, 0x00 };
    bb_ia_tx++;
    bb_send(BB_IMSA_PORT, ianode, iaport, req, sizeof req);
  } else if (iacmd == 4u) {
    uint8_t req[7] = { 0x00, 0x04, 0x00, 0x21, 0x00, 0x00, 0x00 };
    bb_ia_tx++;
    bb_send(BB_IMSA_PORT, ianode, iaport, req, sizeof req);
  }
  if (wicmd == 1u) {
    uint8_t req[22] = {
      0x00, 0x01, 0x00, 0xa2, 0x00, 0x0f, 0x00,
      0x10, 0x08, 0x00, 0x04, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
      0x11, 0x01, 0x00, 0x02
    };
    bb_send(BB_WDS_IMS_PORT, winode, wiport, req, sizeof req);
  } else if (wicmd == 6u) {
    /* WDS_BIND_SUBSCRIPTION (0x00af): TLV 0x01 = u32 1 (primary SIM), separate step */
    uint8_t sub[14] = {
      0x00, 0x06, 0x00, 0xaf, 0x00, 0x07, 0x00,
      0x01, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00
    };
    bb_send(BB_WDS_IMS_PORT, winode, wiport, sub, sizeof sub);
  } else if (wicmd == 2u) {
    uint8_t req[11] = {
      0x00, 0x02, 0x00, 0x4d, 0x00, 0x04, 0x00,
      0x01, 0x01, 0x00, 0x06
    };
    bb_send(BB_WDS_IMS_PORT, winode, wiport, req, sizeof req);
  } else if (wicmd == 3u) {
    /* WDS_START_NETWORK_INTERFACE (0x20): IPv6 + APN "ims" + 0x32=0xff + 0x35=1, matching ios-hyper-gsi */
    uint8_t req[25] = {
      0x00, 0x03, 0x00, 0x20, 0x00, 0x12, 0x00,
      0x19, 0x01, 0x00, 0x06,
      0x14, 0x03, 0x00, 'i', 'm', 's',
      0x32, 0x01, 0x00, 0xff,
      0x35, 0x01, 0x00, 0x01
    };
    bb_send(BB_WDS_IMS_PORT, winode, wiport, req, sizeof req);
  } else if (wicmd == 4u) {
    uint8_t req[14] = {
      0x00, 0x04, 0x00, 0x2d, 0x00, 0x07, 0x00,
      0x10, 0x04, 0x00, 0xff, 0xff, 0x03, 0x00
    };
    bb_send(BB_WDS_IMS_PORT, winode, wiport, req, sizeof req);
  } else if (wicmd == 5u && wihdl != 0u && wihdl != 0xffffffffu) {
    uint8_t req[14] = {
      0x00, 0x05, 0x00, 0x21, 0x00, 0x07, 0x00,
      0x01, 0x04, 0x00,
      (uint8_t)(wihdl & 0xffu), (uint8_t)((wihdl >> 8) & 0xffu),
      (uint8_t)((wihdl >> 16) & 0xffu), (uint8_t)((wihdl >> 24) & 0xffu)
    };
    bb_send(BB_WDS_IMS_PORT, winode, wiport, req, sizeof req);
  }
  if (ncmd == 1u || ncmd == 3u || ncmd == 5u) {
    uint8_t req[7] = { 0x00, (uint8_t)ncmd, 0x00, 0x34, 0x00, 0x00, 0x00 };
    bb_send(BB_NAS_PROBE_PORT, nnode, nport, req, sizeof req);
  } else if (ncmd == 2u || ncmd == 4u) {
    /* Temporary change (TLV 0x17 = 0x00 power-cycle only, safe for Android NV!)
     * ncmd=2 -> mode_pref 0x001c (GSM|UMTS|LTE, no NR5G)
     * ncmd=4 -> mode_pref 0x0010 (LTE only) */
    uint8_t mp_lo = (ncmd == 4u) ? 0x10u : 0x1cu;
    uint8_t req[16] = {
      0x00, (uint8_t)ncmd, 0x00, 0x33, 0x00, 0x09, 0x00,
      0x11, 0x02, 0x00, mp_lo, 0x00,
      0x17, 0x01, 0x00, 0x00
    };
    bb_send(BB_NAS_PROBE_PORT, nnode, nport, req, sizeof req);
  }
  if (dcmd == 1u || dcmd == 3u || dcmd == 6u || dcmd == 7u) {
    uint8_t req[7] = { 0x00, (uint8_t)dcmd, 0x00, 0x2d, 0x00, 0x00, 0x00 };
    bb_send(BB_DMS_PROBE_PORT, dnode, dport, req, sizeof req);
  } else if (dcmd == 2u || dcmd == 4u || dcmd == 5u) {
    uint8_t mode_val = (dcmd == 4u) ? 0x01u : 0x00u; /* 1=LPM, 0=ONLINE */
    uint8_t req[11] = { 0x00, (uint8_t)dcmd, 0x00, 0x2e, 0x00, 0x04, 0x00, 0x01, 0x01, 0x00, mode_val };
    bb_send(BB_DMS_PROBE_PORT, dnode, dport, req, sizeof req);
  }
  if (wcmd == 1u) {
    /* WDS BindMuxDataPort (0x01/0xa2): EP embedded(4)/iface(1), mux=1 */
    uint8_t req[22] = {
      0x00, 0x01, 0x00, 0xa2, 0x00, 0x0f, 0x00,
      0x10, 0x08, 0x00, 0x04, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
      0x11, 0x01, 0x00, 0x01
    };
    bb_send(BB_WDS_PROBE_PORT, wnode, wport, req, sizeof req);
  } else if (wcmd == 2u) {
    /* WDS SetClientIPFamilyPref (0x01/0x4d): IPv4 (4) */
    uint8_t req[11] = {
      0x00, 0x02, 0x00, 0x4d, 0x00, 0x04, 0x00,
      0x01, 0x01, 0x00, 0x04
    };
    bb_send(BB_WDS_PROBE_PORT, wnode, wport, req, sizeof req);
  } else if (wcmd == 3u) {
    /* WDS StartNetworkInterface (0x01/0x20): default carrier attach APN, IPv4 (TLV 0x19=4) */
    uint8_t req[11] = {
      0x00, 0x03, 0x00, 0x20, 0x00, 0x04, 0x00,
      0x19, 0x01, 0x00, 0x04
    };
    bb_send(BB_WDS_PROBE_PORT, wnode, wport, req, sizeof req);
  } else if (wcmd == 4u) {
    /* WDS GetCurrentSettings (0x01/0x2d): include APN(0x0008), DNS(0x0010), IP_FAMILY(0x8000) */
    uint8_t req[14] = {
      0x00, 0x04, 0x00, 0x2d, 0x00, 0x07, 0x00,
      0x10, 0x04, 0x00, 0x1f, 0xbf, 0x00, 0x00
    };
    bb_send(BB_WDS_PROBE_PORT, wnode, wport, req, sizeof req);
  }
  uint32_t icmd = __atomic_exchange_n(&bb_icmp_cmd, 0u, __ATOMIC_ACQ_REL);
  if (icmd && bb_wp_ip4_ok) {
    if (!bb_wp_reasserted) {
      bb_wp_reasserted = 1;
      hakios_ipa_reassert_uplink();
      hakios_ipa_reassert_defaults();
    }
    int r = -1;
    if (icmd == 1u) {
      __atomic_store_n(&bb_pdp_probe_active, 1u, __ATOMIC_RELEASE);
      hakios_mpss_set_native_data(1, bb_wp_ip4, bb_wp_gw4_ok ? bb_wp_gw4 : 0u,
          bb_wp_dns4_ok ? bb_wp_dns4 : 0u, bb_wp_dns4_2_ok ? bb_wp_dns4_2 : 0u, bb_wp_mtu);
      r = bb_send_icmp_echo(bb_wp_ip4, 0xdf050505u, 0x7101u, 1u);
    } else if (icmd == 2u) {
      r = bb_wp_dns4_ok ? bb_send_udp_dns(bb_wp_ip4, bb_wp_dns4) : -1;
    } else if (icmd == 3u) {
      r = bb_send_udp_dns(bb_wp_ip4, 0xdf050505u);
    }
    if (r == 0) {
      bb_wp_tx_n++;
      bb_wp_tx_ok |= (1 << (icmd - 1u));
    }
  }
  if (wcmd == 5u && whdl != 0u && whdl != 0xffffffffu) {
    __atomic_store_n(&bb_pdp_probe_active, 0u, __ATOMIC_RELEASE);
    hakios_mpss_set_native_data(0, 0, 0, 0, 0, 0);
    /* WDS StopNetworkInterface (0x01/0x21): clean release */
    uint8_t req[14] = {
      0x00, 0x05, 0x00, 0x21, 0x00, 0x07, 0x00,
      0x01, 0x04, 0x00,
      (uint8_t)(whdl & 0xffu), (uint8_t)((whdl >> 8) & 0xffu),
      (uint8_t)((whdl >> 16) & 0xffu), (uint8_t)((whdl >> 24) & 0xffu)
    };
    bb_send(BB_WDS_PROBE_PORT, wnode, wport, req, sizeof req);
  }
  for (uint32_t i = 0; i < n; i++) {
    bb_send(batch[i].local_port, batch[i].node, batch[i].port, batch[i].data, batch[i].len);
    IOFreeData(batch[i].data, batch[i].len);
  }
  for (uint32_t i = 0; i < r; i++)
    if (bb_del_client) bb_del_client(released[i]);
  bb_pdp_poll();
}

extern "C" void coachz_baseband_report(unsigned second)
{
  if (!bb_lock || !bb_published) return;
  bb_pdp_report(second);
  IOLockLock(bb_lock);
  uint32_t clients = 0, servers = 0;
  for (uint32_t i = 0; i < CBQ_MAX_CLIENTS; i++) clients += bb_qmux.client[i].used;
  for (uint32_t i = 0; i < CBQ_MAX_SERVERS; i++) servers += bb_qmux.server[i].present;
  printf("COACHZ baseband: %u s: %u QMI services, %u clients, dropped %u/%u; sahara state %u, %u executes, %u requests; board calls %u (%u unsupported); data port step %u, %u endpoints named, %u activations\n",
         second, servers, clients, bb_qmux.dropped, bb_tx_dropped, bb_sahara.state, bb_sahara.executes, bb_sahara.requests, bb_control.calls, bb_control.unsupported,
         bb_data.step, bb_endpoint_fixes, bb_activations);
  printf("COACHZ qmi: %u s: %u trace lines, %u held back by the budget\n", second, bb_trace_lines, bb_trace_held);
  uint32_t sum_opens = 0, sum_in = 0, sum_out = 0;
  for (uint32_t i = 0; i < CBH_PUBLISHED; i++) { sum_opens += bb_ch[i].opens; sum_in += bb_ch[i].frames_in; sum_out += bb_ch[i].frames_out; }
  bb_ring("[qbb-trace] t=%us uc=0x%x chm=%u svc=%u cli=%u calls=%u unsup=%u opens=%u in=%u out=%u qmi=%u\n", second, bb_uc_mask, bb_ch_match_n, servers, clients, bb_control.calls, bb_control.unsupported, sum_opens, sum_in, sum_out, bb_trace_lines);
  if (second == 10u && bb_dp_step_sent == 0) { bb_dp_step_sent = 1; __atomic_store_n(&bb_dms_cmd, 1u, __ATOMIC_RELEASE); }
  else if (second == 20u && bb_dp_step_sent == 1) { bb_dp_step_sent = 2; __atomic_store_n(&bb_dms_cmd, 2u, __ATOMIC_RELEASE); }
  else if (second == 30u && bb_dp_step_sent == 2) { bb_dp_step_sent = 3; __atomic_store_n(&bb_dms_cmd, 3u, __ATOMIC_RELEASE); }
  else if (second == 40u && bb_dp_step_sent == 3 && bb_dp_g2_m != 0) { bb_dp_step_sent = 4; __atomic_store_n(&bb_dms_cmd, 4u, __ATOMIC_RELEASE); }
  else if (second == 50u && bb_dp_step_sent == 4) { bb_dp_step_sent = 5; __atomic_store_n(&bb_dms_cmd, 5u, __ATOMIC_RELEASE); }
  else if (second == 60u && bb_dp_step_sent == 5) { bb_dp_step_sent = 6; __atomic_store_n(&bb_dms_cmd, 6u, __ATOMIC_RELEASE); }
  else if (second == 90u && bb_dp_step_sent < 7) { bb_dp_step_sent = 7; __atomic_store_n(&bb_dms_cmd, 7u, __ATOMIC_RELEASE); }
  bb_ring("[dms-st] t=%u rx=%u g1=%d(e%x) rsn=0x%x hw=%d s0a=e%x g2=%d s1=e%x s0b=e%x g3=%d gf=%d\n",
          second, bb_dms_probe_rx_n, bb_dp_g1_m, bb_dp_g1_e, bb_dp_reason, bb_dp_hw,
          bb_dp_s0a_e, bb_dp_g2_m, bb_dp_s1_e, bb_dp_s0b_e, bb_dp_g3_m, bb_dp_gf_m);
  {
    uint32_t ims_pdn = 0;
    PE_parse_boot_argn("modem_ims_pdn", &ims_pdn, sizeof(ims_pdn));
    if (ims_pdn != 0 && bb_ns_reg == 1) {
      if (second >= 20u && bb_ic_step == 0) { bb_ic_step = 1; __atomic_store_n(&bb_ic_cmd, 1u, __ATOMIC_RELEASE); }
      else if (second >= 30u && bb_ic_step == 1 && bb_ic_b == 0) { bb_ic_step = 2; __atomic_store_n(&bb_ic_cmd, 2u, __ATOMIC_RELEASE); }
      else if (second >= 70u && bb_ic_step == 2 && bb_ns_r0 == 8) { bb_ic_step = 3; __atomic_store_n(&bb_ic_cmd, 3u, __ATOMIC_RELEASE); }
      if (second == 40u && bb_ia_step == 0) { bb_ia_step = 1; __atomic_store_n(&bb_ia_cmd, 1u, __ATOMIC_RELEASE); }
      else if (second == 50u && bb_ia_step == 1) { bb_ia_step = 2; __atomic_store_n(&bb_ia_cmd, 2u, __ATOMIC_RELEASE); }
      else if (second == 60u && bb_ia_step == 2) { bb_ia_step = 3; __atomic_store_n(&bb_ia_cmd, 3u, __ATOMIC_RELEASE); }
      else if (second == 80u && bb_ia_step == 3) { bb_ia_step = 4; __atomic_store_n(&bb_ia_cmd, 4u, __ATOMIC_RELEASE); }
      else if (second == 100u && bb_ia_step == 4) { bb_ia_step = 5; __atomic_store_n(&bb_ia_cmd, 3u, __ATOMIC_RELEASE); }
      else if (second == 120u && bb_ia_step == 5) { bb_ia_step = 6; __atomic_store_n(&bb_ia_cmd, 4u, __ATOMIC_RELEASE); }
      else if (second == 140u && bb_ia_step == 6) { bb_ia_step = 7; __atomic_store_n(&bb_ia_cmd, 3u, __ATOMIC_RELEASE); }
      else if (second == 160u && bb_ia_step == 7) { bb_ia_step = 8; __atomic_store_n(&bb_ia_cmd, 3u, __ATOMIC_RELEASE); }
      else if (second == 180u && bb_ia_step == 8) { bb_ia_step = 9; __atomic_store_n(&bb_ia_cmd, 3u, __ATOMIC_RELEASE); }
      else if (second == 200u && bb_ia_step == 9) { bb_ia_step = 10; __atomic_store_n(&bb_ia_cmd, 3u, __ATOMIC_RELEASE); }
      else if (second == 220u && bb_ia_step == 10) { bb_ia_step = 11; __atomic_store_n(&bb_ia_cmd, 3u, __ATOMIC_RELEASE); }
      else if (second == 240u && bb_ia_step == 11) { bb_ia_step = 12; __atomic_store_n(&bb_ia_cmd, 3u, __ATOMIC_RELEASE); }
      if (second >= 40u && bb_wi_step == 0) { bb_wi_step = 1; __atomic_store_n(&bb_wi_cmd, 1u, __ATOMIC_RELEASE); }
      else if (second >= 45u && bb_wi_step == 1) { bb_wi_step = 10; __atomic_store_n(&bb_wi_cmd, 6u, __ATOMIC_RELEASE); }
      else if (second >= 50u && bb_wi_step == 10) { bb_wi_step = 2; __atomic_store_n(&bb_wi_cmd, 2u, __ATOMIC_RELEASE); }
      else if (bb_wi_step == 2 && bb_ns_r0 == 8 && bb_ia_b == 0) { bb_wi_step = 3; __atomic_store_n(&bb_wi_cmd, 3u, __ATOMIC_RELEASE); }
      else if (bb_wi_step == 3 && bb_wi_hdl != 0u) { bb_wi_step = 4; __atomic_store_n(&bb_wi_cmd, 4u, __ATOMIC_RELEASE); }
      else if (second >= 250u && bb_wi_step == 4 && bb_wi_hdl != 0u) { bb_wi_step = 5; __atomic_store_n(&bb_wi_cmd, 5u, __ATOMIC_RELEASE); }
      if (second == 70u || second == 90u || second == 110u || second == 130u || second == 150u || second == 170u || second == 190u || second == 210u || second == 230u || second == 245u) {
        uint32_t rtp_p = 0, rtp_req = 0, rtp_rsp = 0, rtp_ind = 0, rtp_msg = 0, rtp_txn = 0;
        hakios_mpss_get_ims_rtp_stats(&rtp_p, &rtp_req, &rtp_rsp, &rtp_ind, &rtp_msg, &rtp_txn);
        bb_ring("[ims-p] t=%u tx=%u rx=(c%u/a%u) imsc=e%x imsa=(b=e%x ind=e%x n=%u m=0x%x r=e%x st=%d s=e%x 16=%u 17=%u) rtp=(p=%u req=%u rsp=%u ind=%u msg=0x%x txn=0x%x)\n",
                second, bb_ia_tx, bb_ic_rx, bb_ia_rx, bb_ic_b,
                bb_ia_b, bb_ia_ind_e, bb_ia_ind_n, bb_ia_ind_m,
                bb_ia_r_e, bb_ia_r_st, bb_ia_s_e, bb_ia_s16, bb_ia_s17,
                rtp_p, rtp_req, rtp_rsp, rtp_ind, rtp_msg, rtp_txn);
        bb_ring("[wds-ims] t=%u r0=%d srad=%d b=e%x f=e%x s=e%x h=%x rsn=%d vt=%d vc=%d gs=e%x ip4=%d ip6=%d pc=%d mtu=%d st=e%x\n",
                second, bb_ns_r0, bb_ns_sig_radio,
                bb_wi_bind_e, bb_wi_fam_e, bb_wi_start_e, bb_wi_hdl,
                bb_wi_rsn, bb_wi_vty, bb_wi_vcd,
                bb_wi_set_e, bb_wi_ip4, bb_wi_ip6, bb_wi_pcscf, bb_wi_mtu, bb_wi_stop_e);
      }
    }
  }
  if (second == 10u && bb_np_step_sent == 0) { bb_np_step_sent = 1; __atomic_store_n(&bb_nas_cmd, 1u, __ATOMIC_RELEASE); }
  else if (second == 20u && bb_np_step_sent == 1) {
    if (bb_early_lte_sent || (bb_ns_reg == 1 && bb_ns_r0 == 8)) {
      bb_np_step_sent = 2;
      bb_ring("[nas-p] t=%u skip ncmd=2 0x1c (already LTE reg=1 r0=8)\n", second);
    } else {
      bb_np_step_sent = 2;
      __atomic_store_n(&bb_nas_cmd, 2u, __ATOMIC_RELEASE);
    }
  }
  else if (second == 30u && bb_np_step_sent == 2) { bb_np_step_sent = 3; __atomic_store_n(&bb_nas_cmd, 3u, __ATOMIC_RELEASE); }
  else if (second == 40u && bb_np_step_sent == 3 && bb_ns_r0 == 12) {
    uint32_t lte_only = 0;
    PE_parse_boot_argn("modem_nas_lte_only", &lte_only, sizeof(lte_only));
    if (lte_only != 0) {
      bb_np_step_sent = 4;
      __atomic_store_n(&bb_nas_cmd, 4u, __ATOMIC_RELEASE);
    } else {
      bb_ring("[nas-p] t=%u skip ncmd=4 LTE-only (modem_nas_lte_only=0)\n", second);
    }
  }
  else if (second == 50u && (bb_np_step_sent == 3 || bb_np_step_sent == 4)) { bb_np_step_sent = 5; __atomic_store_n(&bb_nas_cmd, 5u, __ATOMIC_RELEASE); }
  bb_ring("[nas-p] t=%u rx=%d g1=e%x mp1=0x%x s1=e%x g2=e%x mp2=0x%x s2=e%x g3=e%x mp3=0x%x\n",
          second, bb_np_rx_n, bb_np_g1_e, bb_np_mp1, bb_np_s1_e,
          bb_np_g2_e, bb_np_mp2, bb_np_s2_e, bb_np_g3_e, bb_np_mp3);
  if (second == 30u || second == 60u || second == 90u || second == 120u || second == 150u) {
    uint32_t lim = bb_dms_ev_n < 24u ? bb_dms_ev_n : 24u;
    bb_ring("[dms-tr] t=%u total=%u shown=%u blk=%u\n", second, bb_dms_ev_n, lim, bb_dms_reset_blk);
    for (uint32_t i = 0; i < lim; i++) {
      const struct bb_dms_ev *e = &bb_dms_evs[i];
      bb_ring("[dms-e] #%u s=%u %c t%u m%x x%u e%x md=%d\n",
              i, (unsigned)e->sec, (char)e->dir, (unsigned)e->type,
              (unsigned)e->msg, (unsigned)e->txn, (unsigned)e->err, (int)e->mode);
    }
  }
  if (second == 30u || second == 60u || second == 90u || second == 120u || second == 150u) {
    uint32_t wlim = bb_wds_ev_n < 32u ? bb_wds_ev_n : 32u;
    bb_ring("[wds-tr] t=%u total=%u shown=%u start=%u bind=%u wda=%u dpm=%u\n",
            second, bb_wds_ev_n, wlim, bb_wds_start_n, bb_wds_bind_n, bb_wda_n, bb_dpm_n);
    if (second == 60u || second == 150u) {
      for (uint32_t i = 0; i < wlim; i++) {
        const struct bb_wds_ev *e = &bb_wds_evs[i];
        bb_ring("[wds-e] #%u s=%u %c sv%x t%u m%x x%u e%x\n",
                i, (unsigned)e->sec, (char)e->dir, (unsigned)e->svc,
                (unsigned)e->type, (unsigned)e->msg, (unsigned)e->txn, (unsigned)e->err);
      }
    }
  }
  if (second == 100u && bb_wp_step_sent == 0 && bb_ns_reg == 1) { bb_wp_step_sent = 1; __atomic_store_n(&bb_wds_cmd, 1u, __ATOMIC_RELEASE); }
  else if (second == 110u && bb_wp_step_sent == 1) { bb_wp_step_sent = 2; __atomic_store_n(&bb_wds_cmd, 2u, __ATOMIC_RELEASE); }
  else if (second == 120u && bb_wp_step_sent == 2) { bb_wp_step_sent = 3; __atomic_store_n(&bb_wds_cmd, 3u, __ATOMIC_RELEASE); }
  else if (second == 130u && bb_wp_step_sent == 3) { bb_wp_step_sent = 4; __atomic_store_n(&bb_wds_cmd, 4u, __ATOMIC_RELEASE); }
  else if (second == 140u && bb_wp_step_sent == 4 && bb_wp_ip4_ok && bb_wp_icmp_sent == 0) { bb_wp_icmp_sent = 1; __atomic_store_n(&bb_icmp_cmd, 1u, __ATOMIC_RELEASE); }
  else if (second == 150u && bb_wp_step_sent == 4 && bb_wp_ip4_ok && bb_wp_icmp_sent == 1) { bb_wp_icmp_sent = 2; __atomic_store_n(&bb_icmp_cmd, 2u, __ATOMIC_RELEASE); }
  else if (second == 160u && bb_wp_step_sent == 4 && bb_wp_ip4_ok && bb_wp_icmp_sent == 2) { bb_wp_icmp_sent = 3; __atomic_store_n(&bb_icmp_cmd, 3u, __ATOMIC_RELEASE); }
  else if (second == 170u && bb_wp_step_sent == 4 && bb_wp_hdl != 0u) {
    uint32_t keep = 0;
    PE_parse_boot_argn("modem_pdp_keep", &keep, sizeof(keep));
    if (keep == 0) {
      bb_wp_step_sent = 5;
      __atomic_store_n(&bb_wds_cmd, 5u, __ATOMIC_RELEASE);
    } else {
      bb_wp_step_sent = 6;
      bb_ring("[wds-p] t=%u keep pdp_ip0 active (modem_pdp_keep=1)\n", second);
    }
  } else if (bb_wp_step_sent == 6 && bb_wp_hdl != 0u) {
    uint32_t ret_s = 0;
    PE_parse_boot_argn("loader_return_after", &ret_s, sizeof(ret_s));
    if (ret_s > 40u && second >= (ret_s - 25u)) {
      bb_wp_step_sent = 5;
      __atomic_store_n(&bb_wds_cmd, 5u, __ATOMIC_RELEASE);
      bb_ring("[wds-p] t=%u pre-shutdown WDS 0x21 stop (ret=%u)\n", second, ret_s);
    }
  }
  if (second >= 100u) {
    bb_ring("[wds-p] t=%u step=%d rx=%u ind=%u b=e%x f=e%x s=e%x h=%x rsn=%d vt=%d vc=%d gs=e%x st=e%x\n",
            second, bb_wp_step_sent, bb_wp_rx_n, bb_wp_ind_n,
            bb_wp_bind_e, bb_wp_fam_e, bb_wp_start_e, bb_wp_hdl,
            bb_wp_rsn, bb_wp_vty, bb_wp_vcd, bb_wp_set_e, bb_wp_stop_e);
    bb_ring("[ipa-d] t=%u step=%u dpm=e%x wda=e%x llp=%d ul=%d dl=%d ready=%d\n",
            second, bb_data.step, bb_data.dpm_error, bb_data.wda_error,
            (int)bb_data.llp, (int)bb_data.ul_dap, (int)bb_data.dl_dap,
            hakios_ipa_data_ready() ? 1 : 0);
    bb_ring("[ipa-p] t=%u tx=%d(m%x) rx=%u rb=%u irep=%u iid=0x%x iseq=%u fv=%u lp=%u lsrc=%u.%u.%u.%u gw=%u.%u.%u.%u dns=%u.%u.%u.%u\n",
            second, bb_wp_tx_n, bb_wp_tx_ok,
            bb_ipa_rx_n, bb_ipa_rx_bytes, bb_ipa_rx_icmp_rep, bb_ipa_rx_icmp_id, bb_ipa_rx_icmp_seq,
            bb_ipa_rx_first_ver, bb_ipa_rx_last_proto,
            (unsigned)((bb_ipa_rx_last_src >> 24) & 0xffu), (unsigned)((bb_ipa_rx_last_src >> 16) & 0xffu),
            (unsigned)((bb_ipa_rx_last_src >> 8) & 0xffu), (unsigned)(bb_ipa_rx_last_src & 0xffu),
            (unsigned)((bb_wp_gw4 >> 24) & 0xffu), (unsigned)((bb_wp_gw4 >> 16) & 0xffu),
            (unsigned)((bb_wp_gw4 >> 8) & 0xffu), (unsigned)(bb_wp_gw4 & 0xffu),
            (unsigned)((bb_wp_dns4 >> 24) & 0xffu), (unsigned)((bb_wp_dns4 >> 16) & 0xffu),
            (unsigned)((bb_wp_dns4 >> 8) & 0xffu), (unsigned)(bb_wp_dns4 & 0xffu));
    if (second == 150u || second == 160u || second == 170u || second == 180u) {
      char ist[220]; ist[0] = 0;
      hakios_ipa_status(ist, sizeof ist);
      bb_ring("[ipa-st] t=%u %s\n", second, ist);
      uint32_t u[8] = {0}, r[8] = {0};
      hakios_ipa_diag_ul(u);
      hakios_ipa_diag_rings(r);
      bb_ring("[ipa-ul] t=%u calls=%u ok=%u tot=%u v4=%u v6=%u skip=%u d0=%x d1=%x\n",
              second, u[0], u[1], u[2], u[3], u[4], u[5], u[6], u[7]);
      bb_ring("[ipa-tx] t=%u tn=%u td=%u te=%u rn=%u rd=%u rxe=%u gerr=0x%x gst=0x%x\n",
              second, r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7]);
      for (uint32_t si = 0; si < 4u; si++) {
        uint32_t slen = 0, scode = 0; uint8_t sb[16] = {0};
        if (hakios_ipa_diag_rx_snap(si, &slen, &scode, sb)) {
          bb_ring("[ipa-rx] #%u len=%u c=%u %02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x\n",
                  si, slen, scode,
                  sb[0], sb[1], sb[2], sb[3], sb[4], sb[5], sb[6], sb[7],
                  sb[8], sb[9], sb[10], sb[11], sb[12], sb[13], sb[14], sb[15]);
        }
      }
      if (!bb_wp_diag_done) {
        bb_wp_diag_done = 1;
        uint32_t ec2[10] = {0}, ec20[10] = {0}, mt[4] = {0}; uint64_t sr[10] = {0};
        hakios_ipa_diag_ep_cfg(2u, ec2);
        hakios_ipa_diag_ep_cfg(20u, ec20);
        hakios_ipa_diag_sram10(sr);
        hakios_ipa_diag_meta(mt);
        bb_ring("[ipa-meta] rxraw=%u txnodeag=%u init=%x re=%x\n", mt[0], mt[1], mt[2], mt[3]);
        bb_ring("[ipa-cfg] ep2 cfg=%x hdr=%x ext=%x msk=%x met=%x md=%x ag=%x sq=%x st=%x lan=%u\n",
                ec2[0], ec2[1], ec2[2], ec2[3], ec2[4], ec2[5], ec2[6], ec2[7], ec2[8], ec2[9]);
        bb_ring("[ipa-cfg] ep20 cfg=%x hdr=%x ext=%x msk=%x met=%x md=%x ag=%x sq=%x st=%x lan=%u\n",
                ec20[0], ec20[1], ec20[2], ec20[3], ec20[4], ec20[5], ec20[6], ec20[7], ec20[8], ec20[9]);
        bb_ring("[ipa-sram] 310=%llx 318=%llx 410=%llx 418=%llx\n",
                (unsigned long long)sr[0], (unsigned long long)sr[1], (unsigned long long)sr[2], (unsigned long long)sr[3]);
        bb_ring("[ipa-rt] 508=%llx 510=%llx 518=%llx 520=%llx 528=%llx 548=%llx\n",
                (unsigned long long)sr[4], (unsigned long long)sr[5], (unsigned long long)sr[6],
                (unsigned long long)sr[7], (unsigned long long)sr[8], (unsigned long long)sr[9]);
      }
    }
    bb_ring("[dns-p] t=%u pdp=%u ok=%u len=%u an=%u\n",
            second, __atomic_load_n(&bb_pdp_probe_active, __ATOMIC_RELAXED),
            __atomic_load_n(&bb_ipa_rx_dns_ok, __ATOMIC_RELAXED), bb_ipa_rx_dns_len, bb_ipa_rx_dns_an);
    bb_ring("[wds-s] t=%u ip4=%d(%u.%u.%u.%u) gw4=%d dns4=%d dns2=%d mk=%d ip6=%d mtu=%u apnl=%d\n",
            second, bb_wp_ip4_ok,
            (unsigned)((bb_wp_ip4 >> 24) & 0xffu), (unsigned)((bb_wp_ip4 >> 16) & 0xffu),
            (unsigned)((bb_wp_ip4 >> 8) & 0xffu), (unsigned)(bb_wp_ip4 & 0xffu),
            bb_wp_gw4_ok, bb_wp_dns4_ok, bb_wp_dns4_2_ok,
            bb_wp_mask4_ok, bb_wp_ip6_ok, bb_wp_mtu, bb_wp_apn_len);
  }
  if (second == 30u || second == 60u || second == 90u) {
    bb_ring("[ipa-d] t=%u step=%u dpm=e%x wda=e%x llp=%d ul=%d dl=%d ready=%d\n",
            second, bb_data.step, bb_data.dpm_error, bb_data.wda_error,
            (int)bb_data.llp, (int)bb_data.ul_dap, (int)bb_data.dl_dap,
            hakios_ipa_data_ready() ? 1 : 0);
  }
  bb_ring("[nas-st] t=%u n=%d reg=%d cs=%d ps=%d net=%d r0=%d\n",
          second, bb_ns_cnt, bb_ns_reg, bb_ns_cs, bb_ns_ps, bb_ns_net, bb_ns_r0);
  uint32_t hn = bb_hist_n < BB_HIST_MAX ? bb_hist_n : BB_HIST_MAX;
  uint32_t start = (second == 30 || second == 120) ? 0 : bb_hist_last_reported;
  if (start > hn) start = 0;
  for (uint32_t i = start; i < hn; i += 4) {
    uint32_t end = (i + 4 < hn) ? i + 4 : hn;
    char buf[240]; int pos = snprintf(buf, sizeof(buf), "[qbb-h96] t=%us ", second);
    for (uint32_t j = i; j < end && pos < (int)sizeof(buf) - 56; j++) {
      if (bb_hist[j].nin >= 2)
        pos += snprintf(buf + pos, sizeof(buf) - pos, "#%u:s%u(%u:%llx,%llx->%u:%llx,r%d) ", j, bb_hist[j].sel, bb_hist[j].nin, (unsigned long long)bb_hist[j].in0, (unsigned long long)bb_hist[j].in1, bb_hist[j].nout, (unsigned long long)bb_hist[j].out0, bb_hist[j].res);
      else
        pos += snprintf(buf + pos, sizeof(buf) - pos, "#%u:s%u(%u:%llx->%u:%llx,r%d) ", j, bb_hist[j].sel, bb_hist[j].nin, (unsigned long long)bb_hist[j].in0, bb_hist[j].nout, (unsigned long long)bb_hist[j].out0, bb_hist[j].res);
    }
    buf[pos++] = '\n'; buf[pos] = 0;
    bb_ring("%s", buf);
  }
  bb_hist_last_reported = hn;
  for (uint32_t c = 0; c < CBH_PUBLISHED; c++) {
    const bb_channel *ch = &bb_ch[c];
    if (ch->opens)
      printf("COACHZ baseband: %s: opens %u, in %u frames %u bytes, out %u frames %u bytes, dropped %u, queued %u, reads waiting %u\n",
             cbh_published[c], ch->opens, ch->frames_in, ch->bytes_in, ch->frames_out, ch->bytes_out, ch->frames_dropped, ch->count,
             ch->reads_waiting);
  }
  int pub_nas = 0, p_reg = -1, p_dbm = 0, p_radio = 0, p_bars = 0;
  uint16_t p_mcc = 0, p_mnc = 0;
  char p_op[32];
  p_op[0] = 0;
  if (bb_ns_cnt > 0 && (bb_ns_reg != bb_ns_pub_reg || bb_ns_dbm != bb_ns_pub_dbm ||
      bb_ns_sig_radio != bb_ns_pub_radio || bb_ns_bars != bb_ns_pub_bars ||
      bb_ns_mcc != bb_ns_pub_mcc || bb_ns_mnc != bb_ns_pub_mnc ||
      strncmp(bb_ns_op, bb_ns_pub_op, sizeof(bb_ns_pub_op)) != 0)) {
    p_reg = bb_ns_pub_reg = bb_ns_reg;
    p_mcc = bb_ns_pub_mcc = bb_ns_mcc;
    p_mnc = bb_ns_pub_mnc = bb_ns_mnc;
    p_dbm = bb_ns_pub_dbm = bb_ns_dbm;
    p_radio = bb_ns_pub_radio = bb_ns_sig_radio ? bb_ns_sig_radio : (bb_ns_r0 > 0 ? bb_ns_r0 : 0);
    p_bars = bb_ns_pub_bars = bb_ns_bars;
    memcpy(p_op, bb_ns_op, sizeof(p_op));
    p_op[sizeof(p_op) - 1] = 0;
    memcpy(bb_ns_pub_op, p_op, sizeof(bb_ns_pub_op));
    pub_nas = 1;
    bb_ring("[nas-sys] t=%u reg=%d cs=%d ps=%d plmn=%u:%u radio=%d dbm=%d bars=%d\n",
            second, p_reg, bb_ns_cs, bb_ns_ps, (unsigned)p_mcc, (unsigned)p_mnc, p_radio, p_dbm, p_bars);
  }
    IOLockUnlock(bb_lock);
  if (pub_nas) hakios_mpss_set_native_nas(p_reg, p_mcc, p_mnc, p_op, p_radio, p_dbm, p_bars);
}


extern "C" void
hakios_qbb_get_reset_stats(uint32_t *reset_blk, uint32_t *activations)
{
  if (reset_blk) *reset_blk = bb_dms_reset_blk;
  if (activations) *activations = bb_activations;
}

extern "C" const char *
hakios_qbb_get_wds_prof_log(void)
{
  return bb_wds_prof_log[0] ? bb_wds_prof_log : "none";
}

extern "C" void
hakios_qbb_get_wds_ims_summary(int *r0, int *srad, int *b, int *f, int *s,
    uint32_t *h, int *rsn, int *vt, int *vc, int *gs, int *ip4, int *ip6, int *pc, int *mtu)
{
  if (r0) *r0 = bb_ns_r0;
  if (srad) *srad = bb_ns_sig_radio;
  if (b) *b = bb_wi_bind_e;
  if (f) *f = bb_wi_fam_e;
  if (s) *s = bb_wi_start_e;
  if (h) *h = bb_wi_hdl;
  if (rsn) *rsn = bb_wi_rsn;
  if (vt) *vt = bb_wi_vty;
  if (vc) *vc = bb_wi_vcd;
  if (gs) *gs = bb_wi_set_e;
  if (ip4) *ip4 = bb_wi_ip4;
  if (ip6) *ip6 = bb_wi_ip6;
  if (pc) *pc = bb_wi_pcscf;
  if (mtu) *mtu = bb_wi_mtu;
}
