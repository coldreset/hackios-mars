/*
 * OnePlus 9 / SM8350 PCIe Wi-Fi bring-up. Android identifies Qualcomm
 * 17cb:1103 (CNSS QCA6490), revision 1, on PCIe root complex 0.
 * Register locations: the device FDT and OnePlusOSS SM8350 sources at
 * 13ca08fdf0979fdd61d5e8991661874bb2d19150: gcc-lahaina.c, lahaina-pcie.dtsi,
 * pci-msm.c. No network identity, calibration or credentials belong here.
 * Stages 2..15 keep endpoint DMA off; 16 verifies an unmapped DMA guard;
 * 17 transfers the original BHI prefix; 18 adds MSI/MHI events; 19 loads the
 * complete image; 20/21 test IPCR/QRTR and QMI, without RF or networking.
 * hakiospcie_wifi=1 only reads; it never starts the redwood AHB/WPSS path.
 */
#include <kern/clock.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <mach/vm_param.h>
#include <pexpert/pexpert.h>
#include <pexpert/device_tree.h>
#include <sys/hakios.input.h>
#include <sys/errno.h>
#include <sys/hakios.wifi_pcie.h>
#include <sys/hakios.radio_pcie.h>
#include <sys/hakios.lx.h>
#include <sys/hakios.sta.h>
#include <sys/hakios.qrtr.h>
#include <sys/systm.h>
#include <sys/random.h>
#include <vm/memory_types.h>
#include <vm/vm_kern.h>
#include "hakiospcie_mhi_protocol.h"

/* ---- what this file uses before it defines it (see the end of the file) ---- */
bool hakios_qrtr_attach(int (*send)(const void *, unsigned));
void hakios_qrtr_deliver(const void *packet, unsigned length);
void hakios_qrtr_poll(void);
void hakios_qrtr_detach(void);
static int (*qrtr_send_saved)(const void *, unsigned);
static bool qrtr_keep_ports;
extern void hakios_qmi_adopt_peer(uint32_t node, uint32_t port);
int  hakiospcie_lx_os_thread(const char *name, void (*function)(void *), void *argument);

void hakiospcie_lx_os_wakeup(const void *address);
void hakiospcie_lx_os_unlock(void);


extern void hakiospcie_tl(const char *format, ...) __printflike(1, 2);
extern unsigned long gPhysBase;
extern bool hakios_wlan_service_present(void);
extern unsigned hakios_apple80211_requests(void);
static vm_offset_t gcc, pins, parf, dbi, phy, config, bar;
static bool phy_started, perst_saved, radio_started, link_started, bar_saved;
static unsigned iatu_count;
static uint32_t perst_cfg, perst_io;
static uint32_t radio_cfg, radio_io, clkreq_cfg, clkreq_io, iatu_values[2][7];
static uint32_t bar0_old, bar1_old, endpoint_command_old;
static bool sid_saved, bus_master_was_enabled, msi_saved;
static unsigned msi_offset, msi_data_offset, msi_mask_offset;
static uint32_t msi_old_control, msi_old_low, msi_old_high, msi_old_data, msi_old_mask;
static uint32_t sid_table_old[256], sid_cfg_old;
extern uint64_t kvtophys(vm_offset_t va);
/* These late BSD-init mappings must use kernel_map. The permanent io_submap
 * is only 8 MiB, and concurrent display/GPU/touch leave too little room for
 * WLAN's BAR and SMMU. Register mappings retain the existing kernel lifetime:
 * stop restores/quiesces hardware while they are valid, and this RAM kernel
 * is then discarded. DMA data aliases below still have explicit teardown. */
extern vm_offset_t ml_io_map_unmappable(vm_offset_t, vm_size_t, unsigned);
extern void ml_io_unmap(vm_offset_t, vm_size_t);
extern lck_mtx_t hakios_smmu_lock;
static void dma_restore(void);
static bool rddm_vec_prepare(void);
static void driver_quiesce(void);
static bool driver_receive(const uint8_t *, unsigned);
static void qrtr_grant(uint32_t node, uint32_t to_port, uint32_t from_port);
static unsigned driver_in_seq, driver_out_seq;
static LCK_GRP_DECLARE(hakiospcie_wifi_group, "lemonade-wifi");
static LCK_MTX_DECLARE(hakiospcie_mhi_lock, &hakiospcie_wifi_group);
static LCK_MTX_DECLARE(hakiospcie_window_lock, &hakiospcie_wifi_group);
static unsigned wifi_mode;
/* wifi_mem_empty: answer a memory request with an empty reply */
static unsigned wifi_mem_empty;
/* HAKIOS: put segment 0/1 at this address when non-zero. */
static unsigned wifi_seg0;
static unsigned wifi_seg1;
/* HAKIOS: microseconds to hold the memory reply before it leaves. */
static unsigned wifi_mem_wait;
/* HAKIOS: the radio stops answering after ten messages. QRTR hands out credit with
 * a resume packet; try granting a credit for every frame it sends us. */
static unsigned wifi_qrtr_resume;
/* HAKIOS: qrtr credit. The radio sends ten frames and then waits, which is
 * what qrtr does when its per-port window is full: it wants RESUME_TX. */
static unsigned wifi_grant;  /* send a proper RESUME_TX for the radio after every frame */
static unsigned wifi_credit;
/* HAKIOS: host_cap feature list (TLV 0x27). 0xffffffff leaves the TLV out. */
static unsigned wifi_feature_list = 2;
static unsigned wifi_mode_nowait;
static unsigned wifi_cal_first;
static unsigned wifi_cal_file;
static unsigned wifi_cal_delay;
static unsigned wifi_rereg_delay;
static unsigned wifi_full_restart;
static unsigned restart_keep;
static unsigned wifi_boot2_wait;
static unsigned wifi_boot2_bare;
static unsigned wifi_vendor_windows;
static unsigned wifi_cal_restore;
static unsigned wifi_off_before;
static unsigned wifi_mission_retry;
static unsigned wifi_boot2_cal;
static unsigned wifi_relaunch;
static unsigned wifi_keep_pool;
static unsigned wifi_rail_cycle;  /* drop the WLAN rails for a real power cycle */   /* MHICTRL 0x402 relaunch instead of PERST */
static unsigned wifi_pool_zero;  /* zero the firmware DDR windows before the second boot */
static unsigned wifi_mission_reinit;
static unsigned wifi_vendor_seq;
static unsigned wifi_vayu_seq;  /* hakios-vayu-seq: 1 their connect order, 2 their WMI_INIT body */
static unsigned wifi_vendor_init;  /* send the vendor's own WMI_INIT body */
static unsigned wifi_init_cmdid;   /* 0: ATH11K's own id, else this one */
static unsigned wifi_mode_after;
static unsigned wifi_wmi_init_first;
static unsigned wifi_wmi_nowait;
static unsigned wifi_relink;	/* allow the PCIe root to be re-initialised */
static unsigned wifi_forced_relink;	/* let the re-download raise PERST */
static unsigned wifi_m3_at;
static unsigned wifi_ceq40;
static unsigned wifi_mac_cal;
static uint8_t hakios_rm_frame[64];
static unsigned hakios_rm_len;
static unsigned mac_cal_done;
static int vs4[5] = { -999, -999, -999, -999, -999 };

void hakios_qmi_vs4_record(int cal, int cdl, int ini, int cfg, int mission)
{
	vs4[0] = cal;
	vs4[1] = cdl;
	vs4[2] = ini;
	vs4[3] = cfg;
	vs4[4] = mission;
}	/* where in the radio pool the M3 image goes */	/* ask for the wlan mode after the copy engines */
static unsigned wifi_bdf_elf;
static unsigned wifi_skip_bdf;
/* wifi_a24: also write the original board's 0xfd100000 into MHI register 0xa24 */
static unsigned wifi_a24;
static unsigned wifi_qdss;                      /* wifi_qdss: ask for the radio's own trace */
static unsigned wifi_qdss_at = 0xa2300000u;     /* wifi_qdss_at: where the trace buffer sits (pool IOVA) */
static unsigned wifi_qdss_size = 0x100000u;     /* wifi_qdss_size: and how big it is */
static int qdss_asked;
static vm_offset_t qdss_memory;                 /* the buffer the radio traces into, and where ... */
static uint64_t qdss_iova;                      /* ... it is on the bus (an address it may write) */
static unsigned qdss_bytes;
static void qmi_athdiag_read(uint32_t node, uint32_t to_port, uint32_t offset, uint32_t type, uint32_t length);
static void qmi_qdss_ask(uint32_t node, uint32_t to_port);
static void qmi_qdss_dump(void);
static unsigned wifi_cal_done = 1;
static bool qmi_second_boot;
static unsigned wifi_ind_extra = 1;
static unsigned wifi_revive;
static unsigned wifi_bdf_fixed;
static unsigned wifi_bdf_support = 1;
static unsigned wifi_ctxdump;
static unsigned wifi_skip_cap;
static unsigned wifi_skip_m3;
static unsigned wifi_dump_pool;
static unsigned wifi_board_chunk;
static unsigned wifi_txn_skip;
/* wifi_mem_align: round the addresses in a memory reply down to this boundary */
static unsigned wifi_mem_align;
/* wifi_mem_build: answer with a reply we compose, inside the window we mapped */
static unsigned wifi_mem_build;
/* wifi_mem_shift: undo the eight bit shift in the sizes of a memory reply */
static unsigned wifi_mem_shift;
/* wifi_mem_type: the type field to write into each segment of a memory reply */
static unsigned wifi_mem_type;
static unsigned wifi_board_type;
static unsigned wifi_board_strip;
static unsigned wifi_m3_info;
/* list the TLVs of the long QMI frames so we can compare shapes */
static unsigned wifi_tlv_report;
/* keep the file id the radio asked for instead of rewriting it to 0 */
static unsigned board_file_id_keep;
static unsigned wifi_skip_regdb;
static unsigned wifi_noregdb;
static unsigned wifi_noboard;
static unsigned wifi_ping;
static unsigned wifi_board_pace = 20;
static unsigned wifi_board_elf;
static unsigned board_total_constant;
static unsigned board_repeat_first;
static unsigned wifi_board_end;
static unsigned wifi_board_cap;   /* hand ath11k only this many bytes of board data */   /* tell ath11k to cut the board file short */   /* 1: claim the fourth piece is the last one */ /* 1: send the same first piece over and over */ /* 1: keep total_size at the size of the whole file */
static unsigned board_file_total; /* 1: hand out the vendor ELF, which ath11k sends as bdf type 1 */
/* wifi_mem_real: name memory we really allocated, not a spot in the window */
static unsigned wifi_mem_real = 1;
/* wifi_m3: kilobytes of host memory to offer the radio for its crash dump */
static unsigned wifi_m3;
/* wifi_fw: another firmware file in the image's fw/ directory, for trying a different
 * image of the same DSP; empty means the phone's own amss.bin with its identity check */
static char wifi_fw[32];
/* the two regions the radio asked for, mapped once before the conversation starts */
static uint64_t mem_host_iova[2];


static vm_offset_t mem_host_memory[2];
static bool mem_host_ready;
/* HAKIOS: one pool for the radio.  The SMMU maps exactly this window, so the
 * firmware's blocks are slices of it, not mappings of their own. */
static vm_offset_t radio_pool_memory;
static uint64_t radio_pool_iova;
static unsigned radio_pool_size;
static unsigned wifi_early;
static bool wifi_memory_reserved;
static bool wifi_dma_ready;
static bool wifi_early_attempted;
static bool wifi_early_call;
static const char *wifi_status_error;

/* ath11k asks (through qmi.c) for the two blocks the firmware should write into: they are the
 * ones this driver mapped before the driver thread started, at the addresses stock CNSS uses.
 * Returning NULL leaves ath11k with its own allocation. */
void *hakios_qmi_fw_mem(unsigned index, unsigned size, unsigned long long *address);
static void pause_us(unsigned microseconds);

/* HAKIOS: a busy wait the lx shim can call without taking its own lock. */
unsigned
hakios_qmi_mode_after(void)
{
    return (wifi_mode_after);
}

unsigned
hakios_qmi_cal_first(void)
{
    return (wifi_cal_first);
}

unsigned
hakios_qmi_cal_delay(void)
{
    return (wifi_cal_delay);
}

unsigned
hakios_qmi_rereg_delay(void)
{
    return (wifi_rereg_delay);
}

bool
hakios_qmi_mission_reinit(void)
{
    return (wifi_mission_reinit != 0);
}

bool
hakios_qmi_vendor_seq(void)
{
    return wifi_vendor_seq;
}

unsigned
hakios_qmi_vayu_seq(void)
{
    return (wifi_vayu_seq);
}

bool
hakios_qmi_vendor_init(void)
{
    return wifi_vendor_init != 0;
}

unsigned
hakios_qmi_init_cmdid(void)
{
    return wifi_init_cmdid;
}

bool
hakios_qmi_wmi_nowait(void)
{
	return wifi_wmi_nowait != 0;
}

bool
hakios_qmi_wmi_init_first(void)
{
    return wifi_wmi_init_first != 0;
}

bool
hakios_qmi_mode_nowait(void)
{
    return wifi_mode_nowait != 0;
}

unsigned
hakios_qmi_feature_list(void)
{
    return wifi_feature_list;
}

unsigned
hakios_qmi_ind_extra(void)
{
	return wifi_ind_extra;
}

unsigned
hakios_qmi_bdf_fixed_addr(void)
{
	return wifi_bdf_fixed;
}

unsigned
hakios_qmi_bdf_support(void)
{
	return wifi_bdf_support;
}

unsigned
hakios_qmi_skip_cap(void)
{
	return wifi_skip_cap;
}

unsigned
hakios_qmi_skip_m3(void)
{
	return wifi_skip_m3;
}


unsigned long
hakios_qmi_m3_offset(void)
{
	return ((unsigned long)wifi_m3_at);
}

int
hakios_qmi_m3_place(size_t length, void **vaddr, uint64_t *iova)
{
	uint64_t at = radio_pool_iova + (uint64_t)wifi_m3_at;

	if (!radio_pool_size || (uint64_t)wifi_m3_at + length > (uint64_t)radio_pool_size) {
		return (-1);
	}
	memset((void *)(radio_pool_memory + wifi_m3_at), 0, length);
	*vaddr = (void *)(radio_pool_memory + wifi_m3_at);
	*iova = at;
	hakiospcie_tl("QMI probe: the M3 image is placed at %#llx+%#x = %#llx\n",
	    radio_pool_iova, wifi_m3_at, at);
	return (0);
}

unsigned
hakios_qmi_cal_done(void)
{
	if (wifi_cal_done == 2u) {
		return qmi_second_boot ? 1u : 0u;
	}
	return wifi_cal_done;
}

void
hakios_qmi_pause(unsigned milliseconds)
{
    for (unsigned i = 0; i < milliseconds; i++) { pause_us(1000); }
}

int hakios_qmi_bdf_elf(void) { return wifi_bdf_elf != 0; }
int hakios_qmi_noregdb(void)
{
	return wifi_noregdb != 0;
}

int hakios_qmi_noboard(void)
{
	return wifi_noboard != 0;
}

unsigned hakios_qmi_txn_skip(void) {
        return wifi_txn_skip;
}
unsigned hakios_qmi_chunk(unsigned fallback) {
        return wifi_board_chunk ? wifi_board_chunk : fallback;
}
int hakios_qmi_skip_bdf(void) { return wifi_skip_bdf != 0; }

void *
hakios_qmi_fw_mem(unsigned index, unsigned size, unsigned long long *address)
{
	static const unsigned block[2] = { 6160384u, 3801088u };

	if (index >= 2 || !mem_host_ready || !mem_host_iova[index] || !mem_host_memory[index]) {
		return (NULL);
	}
	if (size > block[index]) {
		hakiospcie_tl("QMI probe: the radio asks %u bytes of block %u, which has %u\n",
		    size, index, block[index]);
		return (NULL);
	}
	*address = mem_host_iova[index];
	return ((void *)mem_host_memory[index]);
}
struct hakiospcie_packet { struct hakiospcie_packet *next; unsigned length; uint8_t data[]; };
static struct {
    volatile bool enabled, wanted, running, failed;
    bool attached, called;
    unsigned queued;
    struct hakiospcie_packet *first, *last;
} driver_runtime;

/* Qualcomm's hypervisor emulates some SMMU registers. Use simple register
 * operands, as the existing Adreno driver does; never STR WZR or indexed STR. */
static uint32_t __attribute__((noinline)) rd(vm_offset_t base, unsigned offset) {
    uint32_t value;
    __asm__ volatile("ldr %w0, [%1]" : "=r"(value) : "r"(base + offset) : "memory");
    return value;
}
static unsigned wifi_reglog;
static unsigned wifi_syserr;   /* hakios-syserr */   /* hakios-reglog-knob */
static int reg_log_all;                 /* hakios-reglog: log the restart's own register writes */
static unsigned reg_log_writes;
static void __attribute__((noinline)) wr(vm_offset_t address, uint32_t value) {
    if (reg_log_all && bar && address >= bar && (address - bar) < 0x80000u && reg_log_writes < 4000u) {
        hakiospcie_tl("bar write %#x = %#x (%u)\n", (unsigned)(address - bar), value, reg_log_writes++);
    }
    __asm__ volatile("str %w0, [%1]" : : "r"(value), "r"(address) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}
static void __attribute__((noinline)) wr16(vm_offset_t address, uint16_t value) {
    __asm__ volatile("strh %w0, [%1]" : : "r"(value), "r"(address) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}
static void __attribute__((noinline)) wr64(vm_offset_t address, uint64_t value) {
    __asm__ volatile("str %0, [%1]" : : "r"(value), "r"(address) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}
static uint64_t __attribute__((noinline)) rd64(vm_offset_t address) {
    uint64_t value;
    __asm__ volatile("ldr %0, [%1]" : "=r"(value) : "r"(address) : "memory");
    return value;
}
static void pause_us(unsigned us) { delay_for_interval(us, NSEC_PER_USEC); }
static bool wait_mask(vm_offset_t base, unsigned offset, uint32_t mask, uint32_t value) {
    for (unsigned i = 0; i < 1000; i++) {
        if ((rd(base, offset) & mask) == value) { return true; }
        pause_us(10);
    }
    hakiospcie_tl("wifi-pcie: wait failed offset %#x mask %#x value %#x actual %#x\n",
        offset, mask, value, rd(base, offset));
    return false;
}
/* Only our masked GCC bits are restored; unrelated USB/display votes survive. */
static struct { unsigned offset; uint32_t mask, value; } saved_gcc[16];
static unsigned saved_count;
static struct { unsigned offset; uint32_t value; } saved_parf[12];
static unsigned parf_count;
static struct { unsigned offset; uint32_t value; bool half; } saved_dbi[8];
static unsigned dbi_count;
static void change_dbi(unsigned offset, uint32_t value, bool half) {
    unsigned i;
    for (i = 0; i < dbi_count; i++) { if (saved_dbi[i].offset == offset) { break; } }
    if (i == dbi_count) {
        if (dbi_count == sizeof(saved_dbi) / sizeof(saved_dbi[0])) { panic("Wi-Fi DBI journal full"); }
        saved_dbi[i].offset = offset; saved_dbi[i].value = rd(dbi, offset); saved_dbi[i].half = half; dbi_count++;
    }
    if (half) { wr16(dbi + offset, value); } else { wr(dbi + offset, value); }
}
static void change_parf(unsigned offset, uint32_t value) {
    unsigned i;
    for (i = 0; i < parf_count; i++) { if (saved_parf[i].offset == offset) { break; } }
    if (i == parf_count) {
        if (parf_count == sizeof(saved_parf) / sizeof(saved_parf[0])) { panic("Wi-Fi PARF journal full"); }
        saved_parf[i].offset = offset; saved_parf[i].value = rd(parf, offset); parf_count++;
    }
    wr(parf + offset, value);
}
static void change_gcc(unsigned offset, uint32_t mask, uint32_t value) {
    unsigned i;
    for (i = 0; i < saved_count; i++) { if (saved_gcc[i].offset == offset) { break; } }
    if (i == saved_count) {
        if (saved_count == sizeof(saved_gcc) / sizeof(saved_gcc[0])) { panic("Wi-Fi register journal full"); }
        saved_gcc[i].offset = offset; saved_gcc[i].mask = 0; saved_gcc[i].value = rd(gcc, offset);
        saved_count++;
    }
    saved_gcc[i].mask |= mask;
    wr(gcc + offset, (rd(gcc, offset) & ~mask) | (value & mask));
}
/* Final, non-sleeping fallback after other CPUs have stopped. Normal return
 * calls hakiospcie_wifi_stop() while threads can still drain their queues. */
void hakiospcie_wifi_quiesce(void) {
    if (!bar_saved && !link_started && !radio_started) { return; }
    driver_runtime.wanted = false;
    driver_runtime.enabled = false;
    if (bar_saved && (rd(dbi, 0x80) & (1u << 29))) {
        if (msi_saved) { wr16(config + msi_offset + 2, msi_old_control & ~1u); }
        wr16(config + 4, endpoint_command_old & ~6u);
    }
    if (pins && perst_saved) {
        wr(pins + 94 * 0x1000 + 4, rd(pins, 94 * 0x1000 + 4) & ~2u);
    }
    if (pins && radio_started) {
        wr(pins + 64 * 0x1000 + 4, rd(pins, 64 * 0x1000 + 4) & ~2u);
    }
    __asm__ volatile("dsb sy" ::: "memory");
    hakiospcie_tl("wifi-pcie: emergency endpoint reset; DMA pages retained; Android reboot required\n");
}

/* ---- the firmware's own milestones, kept for the end of the run ---------------------------------- */

#define HAKIOS_STEPS 32

static struct {
	int ret;
	unsigned ee;
	unsigned long long ms;
	bool valid;
} qmi_steps[HAKIOS_STEPS];

static unsigned qmi_cal_done_frames;
static unsigned qmi_fw_ready_frames;
static uint16_t cfg_rd_pairs[48];
static unsigned cfg_rd_count;

unsigned
hakios_qmi_cal_done_frames(void)
{
	return (qmi_cal_done_frames);
}

unsigned
hakios_qmi_fw_ready_frames(void)
{
	return (qmi_fw_ready_frames);
}

unsigned
hakios_qmi_keep_pool(void)
{
	return (radio_pool_iova != 0 && wifi_keep_pool != 0);
}

unsigned
hakios_qmi_boot2_cal(void)
{
	return wifi_boot2_cal;
}
unsigned
hakios_qmi_mission_retry(void)
{
	return wifi_mission_retry;
}

unsigned
hakios_qmi_ceq40(void)
{
	return wifi_ceq40;
}

unsigned
hakios_qmi_off_before(void)
{
	return wifi_off_before;
}

unsigned
hakios_qmi_boot2_bare(void)
{
    return wifi_boot2_bare;
}

unsigned
hakios_qmi_ee(void)
{
	if (bar == 0) {
		return (0xffffffffu);
	}
	return ((unsigned)(rd(bar, 0x128) & 0x3fu));
}

void
hakios_qmi_step(int idx, int ret)
{
	uint64_t ns;

	if (idx < 0 || idx >= HAKIOS_STEPS) {
		return;
	}
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	qmi_steps[idx].ret = ret;
	qmi_steps[idx].ee = hakios_qmi_ee();
	qmi_steps[idx].ms = ns / 1000000ull;
	qmi_steps[idx].valid = true;
}

void
hakios_qmi_ce_survey(void)
{
	unsigned p;

	for (p = 0; p < 12; p++) {
		unsigned long base = 0x1b80000ul + p * 0x2000ul;
		uint32_t sl = hakiospcie_wifi_register_read(base + 0x00ul);
		uint32_t sh = hakiospcie_wifi_register_read(base + 0x04ul);
		uint32_t si = hakiospcie_wifi_register_read(base + 0x08ul);
		uint32_t dl = hakiospcie_wifi_register_read(base + 0x400ul);
		uint32_t dh = hakiospcie_wifi_register_read(base + 0x404ul);
		uint32_t di = hakiospcie_wifi_register_read(base + 0x408ul);

		if (!sl && !sh && !dl && !dh && !si && !di) {
			continue;
		}
		hakiospcie_tl("QMI probe: ce survey pipe %u src %#x%08x hp %u tp %u dst %#x%08x dhp %u dtp %u\n",
		    p, sh, sl, si & 0xffffu, (si >> 16) & 0xffffu,
		    dh, dl, di & 0xffffu, (di >> 16) & 0xffffu);
	}
}

void
hakios_qmi_cfg_dump(void)
{
	if (hakios_rm_len) {
		char line[256];
		unsigned k, at = 0;
		at += snprintf(line + at, sizeof(line) - at, "QMI probe: respond_mem %u:", hakios_rm_len);
		for (k = 0; k < hakios_rm_len && at + 4 < sizeof(line); k++)
			at += snprintf(line + at, sizeof(line) - at, " %02x", hakios_rm_frame[k]);
		hakiospcie_tl("%s\n", line);
	}

	unsigned i, at = 0;
	char line[160];

	if (!cfg_rd_count) {
		return;
	}
	for (i = 0; i < cfg_rd_count; i++) {
		at += snprintf(line + at, sizeof(line) - at, "%u ", (unsigned)cfg_rd_pairs[i]);
		if (at > 120 || i + 1 == cfg_rd_count) {
			hakiospcie_tl("QMI probe: cfg 0x14 ids (%u): %s\n", cfg_rd_count, line);
			at = 0;
		}
	}
}

void
hakios_qmi_step_dump(void)
{
	int i;

	for (i = 0; i < HAKIOS_STEPS; i++) {
		if (!qmi_steps[i].valid) {
			continue;
		}
		hakiospcie_tl("QMI probe: dp step %d ret %d EE %#x at %llu ms\n",
		    i, qmi_steps[i].ret, qmi_steps[i].ee, qmi_steps[i].ms);
	}
	hakiospcie_tl("QMI probe: dp end EE %#x\n", hakios_qmi_ee());
}

void hakiospcie_wifi_stop(void) {
    driver_quiesce();
    if (!saved_count && !parf_count && !perst_saved) { return; }
    if (bar_saved) {
        if (rd(dbi, 0x80) & (1u << 29)) {
            if (msi_saved) {
                wr16(config + msi_offset + 2, msi_old_control & ~1u);
                if (msi_old_control & 0x100) { wr(config + msi_mask_offset, msi_old_mask); }
                wr(config + msi_offset + 4, msi_old_low);
                if (msi_old_control & 0x80) { wr(config + msi_offset + 8, msi_old_high); }
                wr16(config + msi_data_offset, msi_old_data); wr16(config + msi_offset + 2, msi_old_control);
                bool restored = (rd(config, msi_offset) >> 16) == msi_old_control &&
                    rd(config, msi_offset + 4) == msi_old_low && (rd(config, msi_data_offset) & 0xffff) == msi_old_data &&
                    (!(msi_old_control & 0x80) || rd(config, msi_offset + 8) == msi_old_high) &&
                    (!(msi_old_control & 0x100) || rd(config, msi_mask_offset) == msi_old_mask);
                hakiospcie_tl("wifi-pcie: PCI MSI disabled and original configuration restored\n");
                hakiospcie_tl("wifi-pcie: PCI MSI restore readback %s\n", restored ? "verified" : "failed");
                msi_saved = false;
            }
            wr16(config + 4, endpoint_command_old & ~6u);
            if (bus_master_was_enabled) {
                hakiospcie_tl("wifi-pcie: endpoint bus master clear %s\n", (rd(config, 4) & 4) ? "failed" : "verified");
            }
            wr(config + 0x14, bar1_old); wr(config + 0x10, bar0_old);
            wr16(config + 4, endpoint_command_old);
            hakiospcie_tl("wifi-pcie: endpoint BAR and memory decode restored\n");
        } else { hakiospcie_tl("wifi-pcie: endpoint link lost during cleanup; PERST reset required\n"); }
        bar_saved = false;
    }
    while (iatu_count) {
        unsigned n = --iatu_count;
        vm_offset_t at = dbi + 0x1000 + 0x200 * n;
        wr(at + 4, 0);
        for (unsigned i = 0; i < 7; i++) { if (i != 1) { wr(at + 4 * i, iatu_values[n][i]); } }
        wr(at + 4, iatu_values[n][1]);
    }
    if (link_started) {
        wr(parf + 0x1b0, rd(parf, 0x1b0) & ~(1u << 8));
        wr(pins + 94 * 0x1000 + 4, rd(pins, 94 * 0x1000 + 4) & ~2u);
        pause_us(1000);
        link_started = false;
    }
    dma_restore(); /* endpoint is in reset before any translation is removed */
    if (sid_saved) {
        for (unsigned i = 0; i < 256; i++) { wr(parf + 0x2000 + 4 * i, sid_table_old[i]); }
        wr(parf + 0x2c00, sid_cfg_old);
        sid_saved = false;
        hakiospcie_tl("wifi-pcie: BDF/SID table restored after endpoint reset\n");
    }
    while (dbi_count) {
        unsigned i = --dbi_count;
        if (saved_dbi[i].half) { wr16(dbi + saved_dbi[i].offset, saved_dbi[i].value); }
        else { wr(dbi + saved_dbi[i].offset, saved_dbi[i].value); }
    }
    if (radio_started) {
        wr(pins + 64 * 0x1000 + 4, rd(pins, 64 * 0x1000 + 4) & ~2u);
        pause_us(1000);
    }
    if (phy_started) {
        wr(phy + 0x200, 1); /* PCS software reset */
        wr(phy + 0x244, 0); /* PCS stop */
        wr(phy + 0x240, 0); /* vendor PHY power-down */
        change_gcc(0x52008, 1u << 4, 0);
        phy_started = false;
    }
    /* The vendor switches PIPE back to XO before collapsing this domain. */
    if (parf_count) { change_gcc(0x6b054, 3, 2); }
    while (parf_count) {
        unsigned i = --parf_count;
        wr(parf + saved_parf[i].offset, saved_parf[i].value);
    }
    while (saved_count) {
        unsigned i = --saved_count;
        wr(gcc + saved_gcc[i].offset,
            (rd(gcc, saved_gcc[i].offset) & ~saved_gcc[i].mask) |
            (saved_gcc[i].value & saved_gcc[i].mask));
        if (saved_gcc[i].offset == 0x6b05c) {
            wr(gcc + 0x6b058, rd(gcc, 0x6b058) | 1);
            (void)wait_mask(gcc, 0x6b058, 1, 0);
        }
    }
    if (perst_saved) {
        wr(pins + 94 * 0x1000 + 4, perst_io);
        wr(pins + 94 * 0x1000, perst_cfg);
        perst_saved = false;
    }
    if (radio_started) {
        wr(pins + 64 * 0x1000 + 4, radio_io); wr(pins + 64 * 0x1000, radio_cfg);
        wr(pins + 95 * 0x1000 + 4, clkreq_io); wr(pins + 95 * 0x1000, clkreq_cfg);
        radio_started = false;
        hakiospcie_tl("wifi-pcie: WLAN_EN/CLKREQ restored; endpoint held off\n");
    }
    hakiospcie_tl("wifi-pcie: GCC votes restored; RPMh supply votes retained until reboot; %s\n",
        bus_master_was_enabled ? "endpoint DMA stopped before unmap" : "DMA never enabled");
}
static bool platform_is_lemonade(void) {
    DTEntry entry;
    const void *value;
    unsigned size;
    /*
     * mars hands the kernel the vendor's Linux-shaped tree: there is no /arm-io and nothing
     * names the machine (the CNSS node is there, at /soc/qcom,cnss-qca6490@b0000000).  The
     * boot argument hakiospcie_wifi= is the opt-in, so a tree that says nothing is not a
     * refusal; only a tree that names a different machine is.
     */
    if (SecureDTLookupEntry(NULL, "/arm-io", &entry) != kSuccess) {
        hakiospcie_tl("wifi-pcie: no /arm-io here (vendor-shaped tree); the boot argument is the opt-in\n");
        return true;
    }
    if (SecureDTGetProperty(entry, "device_type", &value, &size) != kSuccess) {
        hakiospcie_tl("wifi-pcie: /arm-io names no machine; the boot argument is the opt-in\n");
        return true;
    }
    hakiospcie_tl("wifi-pcie: /arm-io device_type is \"%.*s\" (%u bytes)\n",
        (int)(size > 0 && ((const char *)value)[size - 1] == 0 ? size - 1 : size),
        (const char *)value, size);
    /* The OnePlus 9 says "lemonade"; this tree runs on mars (Mi 11 Pro), the same SM8350. */
    return (size == sizeof("lemonade") && !memcmp(value, "lemonade", size)) ||
        (size == sizeof("mars") && !memcmp(value, "mars", size));
}

static bool inspect(void) {
    static const struct { const char *name; unsigned offset; } clocks[] = {
        {"gdsc", 0x6b004}, {"core_reset", 0x6b000}, {"phy_reset", 0x6c01c},
        {"vote0", 0x52000}, {"vote1", 0x52008}, {"collapse_vote", 0x52128},
        {"cfg_ahb", 0x6b024}, {"aux", 0x6b028}, {"mstr_axi", 0x6b01c},
        {"slv_axi", 0x6b014}, {"q2a_axi", 0x6b010}, {"pipe", 0x6b030},
        {"clkref", 0x8c004}, {"rchng", 0x6b038}, {"tbu", 0x9000c},
        {"ddrss", 0x8d080}, {"aggre0", 0x6b080}, {"aggre1", 0x8d084},
        {"aux_src", 0x6b058}, {"aux_cfg", 0x6b05c}, {"pipe_src", 0x6b054},
        {"rchng_src", 0x6b03c}, {"rchng_cfg", 0x6b040}
    };
    static const unsigned gpio[] = {64, 65, 94, 95, 96, 153};
    gcc = ml_io_map_unmappable(0x100000, 0x100000, VM_WIMG_IO);
    pins = ml_io_map_unmappable(0xf100000, 0x100000, VM_WIMG_IO);
    if (!gcc || !pins) { return false; }
    for (unsigned i = 0; i < sizeof(clocks) / sizeof(clocks[0]); i++) {
        hakiospcie_tl("wifi-pcie: GCC %s %#x = %#x\n", clocks[i].name,
            clocks[i].offset, rd(gcc, clocks[i].offset));
    }
    for (unsigned i = 0; i < sizeof(gpio) / sizeof(gpio[0]); i++) {
        hakiospcie_tl("wifi-pcie: GPIO%u cfg %#x io %#x irq %#x\n", gpio[i],
            rd(pins, gpio[i] * 0x1000), rd(pins, gpio[i] * 0x1000 + 4),
            rd(pins, gpio[i] * 0x1000 + 8));
    }
    /* A read of an unpowered interconnect can abort the CPU. */
    if (!(rd(gcc, 0x6b004) & (1u << 31)) || (rd(gcc, 0x6b000) & 1) ||
        ((rd(gcc, 0x6b024) | rd(gcc, 0x6b01c) | rd(gcc, 0x6b014)) & (1u << 31))) {
        hakiospcie_tl("wifi-pcie: PCIe power/clocks not ready; PARF/DBI/endpoint not accessed\n");
        return true;
    }
    parf = ml_io_map_unmappable(0x1c00000, 0x3000, VM_WIMG_IO);
    if (!parf) { return false; }
    hakiospcie_tl("wifi-pcie: PARF sys %#x pm %#x phy %#x ltssm %#x device_type %#x\n",
        rd(parf, 0), rd(parf, 0x20), rd(parf, 0x40), rd(parf, 0x1b0), rd(parf, 0x1000));
    hakiospcie_tl("wifi-pcie: inspection leaves DBI/endpoint untouched\n");
    return true;
}
/* SM8350 QMP PCIe v3: board DT revision 21101, not the generic 10100 table.
 * Only non-unique controller initialization constants; no radio calibration. */
static const struct { unsigned offset; uint32_t value; } hakiospcie_pcie_phy[] = {
    {0x0240, 0x03},
    {0x0094, 0x08},
    {0x0154, 0x34},
    {0x016c, 0x08},
    {0x0058, 0x0f},
    {0x00a4, 0x42},
    {0x0110, 0x24},
    {0x011c, 0x03},
    {0x0118, 0xb4},
    {0x010c, 0x02},
    {0x01bc, 0x11},
    {0x00bc, 0x82},
    {0x00d4, 0x03},
    {0x00d0, 0x55},
    {0x00cc, 0x55},
    {0x00b0, 0x1a},
    {0x00ac, 0x0a},
    {0x00c4, 0x68},
    {0x00e0, 0x02},
    {0x00dc, 0xaa},
    {0x00d8, 0xab},
    {0x00b8, 0x34},
    {0x00b4, 0x14},
    {0x0158, 0x01},
    {0x0074, 0x06},
    {0x007c, 0x16},
    {0x0084, 0x36},
    {0x0078, 0x06},
    {0x0080, 0x16},
    {0x0088, 0x36},
    {0x01b0, 0x1e},
    {0x01ac, 0xca},
    {0x01b8, 0x18},
    {0x01b4, 0xa2},
    {0x0050, 0x07},
    {0x0010, 0x01},
    {0x001c, 0x31},
    {0x0020, 0x01},
    {0x0024, 0xde},
    {0x0028, 0x07},
    {0x0030, 0x4c},
    {0x0034, 0x06},
    {0x0ee4, 0x20},
    {0x0e84, 0x75},
    {0x0e90, 0x3f},
    {0x115c, 0x7f},
    {0x1160, 0xff},
    {0x1164, 0xbf},
    {0x1168, 0x3f},
    {0x116c, 0xd8},
    {0x1170, 0xdc},
    {0x1174, 0xdc},
    {0x1178, 0x5c},
    {0x117c, 0x34},
    {0x1180, 0xa6},
    {0x1190, 0x34},
    {0x10d8, 0x07},
    {0x0e3c, 0x1d},
    {0x0e40, 0x0c},
    {0x10dc, 0x00},
    {0x104c, 0x08},
    {0x1050, 0x08},
    {0x1044, 0xf0},
    {0x11a4, 0x38},
    {0x10cc, 0xf0},
    {0x0694, 0x00},
    {0x0654, 0x00},
    {0x06a8, 0x0f},
    {0x0048, 0x90},
    {0x0620, 0xc1},
    {0x0388, 0x77},
    {0x0398, 0x0b},
    {0x02dc, 0x05},
    {0x0200, 0x00},
    {0x0244, 0x03},
};
/* CRC-8, polynomial 0x07, over the requester ID in network byte order. */
static uint8_t requester_hash(uint16_t requester) {
    uint8_t crc = 0;
    for (unsigned byte = 0; byte < 2; byte++) {
        crc ^= (requester >> (byte == 0 ? 8 : 0)) & 255;
        for (unsigned bit = 0; bit < 8; bit++) {
            crc = (crc << 1) ^ ((crc & 0x80) ? 0x07 : 0);
        }
    }
    return crc;
}
static bool route_endpoint(void) {
    if ((rd(config, 4) | rd(dbi, 4)) & 4) { return false; }
    unsigned hash = requester_hash(0x0100);
    if (!hash) { return false; } /* root BDF zero occupies hash zero */
    sid_cfg_old = rd(parf, 0x2c00);
    for (unsigned i = 0; i < 256; i++) { sid_table_old[i] = rd(parf, 0x2000 + 4 * i); }
    sid_saved = true;
    /* This root was reset and has just one endpoint, still unable to master. */
    for (unsigned i = 0; i < 256; i++) { wr(parf + 0x2000 + 4 * i, 0); }
    wr(parf + 0x2000 + 4 * hash, 0x01000100); /* BDF 01:00.0 -> relative SID 1 */
    wr(parf + 0x2c00, sid_cfg_old & ~1u);
    for (unsigned i = 0; i < 256; i++) {
        if (rd(parf, 0x2000 + 4 * i) != (i == hash ? 0x01000100u : 0)) { return false; }
    }
    if (rd(parf, 0x2c00) & 1) { return false; }
    hakiospcie_tl("wifi-pcie: stage 14 BDF 0x100 -> SID 0x1c01 hash %#x table verified; bus master disabled\n", hash);
    return true;
}

/* A privately owned stage-1 address space, with no identity mapping or
 * firmware-owned context. The first probe leaves PCI bus mastering
 * off. IDR0.ATOSNS means standard translation requests are NOT supported;
 * software table validation is kept distinct from a real endpoint DMA test. */
#define WIFI_DMA_IOVA 0xa0004000ull
#define WIFI_DMA_SIZE 0x80000u
#define WIFI_PHYS_MASK 0x0000fffffffff000ull
#define WIFI_FSR_FAULT 0xc00001feu /* excludes read-only translation-format bits [10:9] */
#define WIFI_MHI_IOVA 0xa0200000ull
#define WIFI_MHI_SIZE (8u * 1024 * 1024)
/* Everything handed out for rings and buffers starts here. The radio's two
 * windows are the first slices of this pool, at the addresses stock CNSS hands
 * them: its DDR heap at 0xa1000000 and its calibration memory at 0xa1600000.
 * Only pool allocations are held below WIFI_DATA_LIMIT; a caller that names its
 * own address, as the radio's two windows do, may sit anywhere this address
 * space reaches, which is why the ceiling is not applied to those.
 */
#define WIFI_ALLOC_IOVA 0xa1000000ull
#define WIFI_DATA_LIMIT 0xb0000000ull
#define WIFI_RADIO_POOL_SIZE 47185920u
#define WIFI_MHI_RESERVE_SIZE 0x00800000ull
/* Page 0 is the level-1 table; page 1 is the level-2 table for the 0x80000000
 * gigabyte that holds the transport, the MHI arena and the pool; page 2 is the
 * transport leaf and pages 3-6 the four MHI leaves; page 7 is the level-2
 * table for the 0xc0000000 gigabyte, where the radio's own windows are; pages
 * 8-127 are spare leaves, one per 2 MB slot, handed out as slots are used.
 * 120 leaves is 240 MB of ring and buffer address space.
 */
#define WIFI_L2_HIGH_GB 3u
#define WIFI_L2_HIGH_PAGE 7u
#define WIFI_LEAF_FIRST 8u
/* Page-number ceilings tried for the two host-memory windows, smallest first: 0x40000 is
 * 4 GB if the kernel counts 16 KB pages, 0x100000 is 4 GB if it counts 4 KB ones. The radio
 * is the only reader of these pages, so a failed attempt costs nothing. */
static const unsigned wifi_window_ceilings[] = { 0x40000u, 0x100000u, 0x400000u };
#define WIFI_TABLE_PAGES (WIFI_LEAF_FIRST + 120u)
#define WIFI_TABLE_SIZE (WIFI_TABLE_PAGES * 4096)
static const unsigned dma_cb_offsets[] = {0, 0x10, 0x20, 0x24, 0x28, 0x2c, 0x30, 0x38, 0x3c};
static struct {
    vm_offset_t mmio, cb, tables, data, extra, control;
    unsigned match, context;
    uint32_t smr, s2cr, cbar, cba2r, cb_old[9];
    bool owned, retain_pages;
    unsigned allocation_count;
    uint64_t next_iova;
    uint64_t extra_physical;
    unsigned leaf_next;
    struct { vm_offset_t cached, uncached; unsigned size; uint64_t iova, physical; bool coherent; } allocations[32];
} dma_space;

static uint64_t
mhi_extra_pa(vm_offset_t address)
{
    return dma_space.extra_physical != 0 ? dma_space.extra_physical + (address - dma_space.extra) : kvtophys(address);
}

static void scan_radio_words(unsigned limit);

static void dma_flush(vm_offset_t start, unsigned size) {
    for (vm_offset_t line = start; line < start + size; line += 64) {
        __asm__ volatile("dc civac, %0" : : "r"(line) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
}
static bool dma_tlb_sync(void) {
    wr(dma_space.cb + 0x610, dma_space.context);
    wr(dma_space.cb + 0x7f0, 0);
    return wait_mask(dma_space.cb, 0x7f4, 1, 0);
}
static unsigned wifi_rddm = 1;
#define WIFI_RDDM_VECTORS 9u
#define WIFI_RDDM_SEGMENT_SIZE 0x80000u
#define WIFI_RDDM_LAST_SIZE 0x20000u
#define WIFI_RDDM_IOVA 0xa5000000ull
static unsigned wifi_rddm_vec = 1;
static unsigned wifi_rddm_etb;
static vm_offset_t rddm_memory;
static uint64_t rddm_iova;
static unsigned rddm_size;
static vm_offset_t rddm_vec_memory[WIFI_RDDM_VECTORS];
static uint64_t rddm_vec_iova[WIFI_RDDM_VECTORS];
static unsigned rddm_vec_count;
static bool rddm_vec_ready;
static void dma_restore(void) {
    if (dma_space.retain_pages) { return; }
    wifi_dma_ready = false;
    wifi_memory_reserved = false;
    if (dma_space.owned) {
        lck_mtx_lock(&hakios_smmu_lock);
        /* Keep the stream faulting while its context is dismantled. */
        wr(dma_space.mmio + 0xc00 + 4 * dma_space.match, 2u << 16);
        wr(dma_space.cb, 0);
        if (!dma_tlb_sync()) {
            dma_space.retain_pages = true;
            lck_mtx_unlock(&hakios_smmu_lock);
            hakiospcie_tl("wifi-pcie: DMA cleanup failed; tables retained with endpoint reset\n");
            return;
        }
        if (rd(dma_space.cb, 0x58) & WIFI_FSR_FAULT) { wr(dma_space.cb + 0x58, rd(dma_space.cb, 0x58) & WIFI_FSR_FAULT); }
        for (unsigned i = 1; i < 9; i++) { wr(dma_space.cb + dma_cb_offsets[i], dma_space.cb_old[i]); }
        wr(dma_space.mmio + 0x1000 + 4 * dma_space.context, dma_space.cbar);
        wr(dma_space.mmio + 0x1800 + 4 * dma_space.context, dma_space.cba2r);
        wr(dma_space.cb, dma_space.cb_old[0]);
        wr(dma_space.mmio + 0x800 + 4 * dma_space.match, dma_space.smr);
        wr(dma_space.mmio + 0xc00 + 4 * dma_space.match, dma_space.s2cr);
        uint32_t cbar_after = rd(dma_space.mmio, 0x1000 + 4 * dma_space.context);
        bool cbar_ok = cbar_after == dma_space.cbar;
        /* The hypervisor refuses a return to the unused stage-2 reset type.
         * Linux teardown also leaves CBAR: with no stream, SCTLR.M=0 and the
         * old TTBRs restored, this inactive stage-1 type owns no memory. */
        if (!cbar_ok && dma_space.cbar == 0 && cbar_after == 0x1f300 &&
            !(rd(dma_space.cb, 0) & 1) && !(dma_space.smr & (1u << 31))) {
            cbar_ok = true;
            hakiospcie_tl("wifi-pcie: inactive CBAR stage-1 type retained until reboot; stream invalid and context disabled\n");
        }
        bool restored = cbar_ok && rd(dma_space.mmio, 0x800 + 4 * dma_space.match) == dma_space.smr &&
            rd(dma_space.mmio, 0xc00 + 4 * dma_space.match) == dma_space.s2cr &&
            rd(dma_space.mmio, 0x1800 + 4 * dma_space.context) == dma_space.cba2r;
        for (unsigned i = 0; i < 9; i++) {
            uint32_t actual = rd(dma_space.cb, dma_cb_offsets[i]);
            if (actual != dma_space.cb_old[i]) {
                hakiospcie_tl("wifi-pcie: restore CB offset %#x expected %#x actual %#x\n", dma_cb_offsets[i], dma_space.cb_old[i], actual);
                restored = false;
            }
        }
        if (!restored) {
            hakiospcie_tl("wifi-pcie: restore globals SMR %#x/%#x S2CR %#x/%#x CBAR %#x/%#x CBA2R %#x/%#x (actual/old)\n",
                rd(dma_space.mmio, 0x800 + 4 * dma_space.match), dma_space.smr,
                rd(dma_space.mmio, 0xc00 + 4 * dma_space.match), dma_space.s2cr,
                rd(dma_space.mmio, 0x1000 + 4 * dma_space.context), dma_space.cbar,
                rd(dma_space.mmio, 0x1800 + 4 * dma_space.context), dma_space.cba2r);
        }
        dma_space.owned = false;
        lck_mtx_unlock(&hakios_smmu_lock);
        hakiospcie_tl("wifi-pcie: DMA context/stream release %s; translation registers restored after endpoint reset\n", restored ? "verified" : "failed");
        if (!restored) { dma_space.retain_pages = true; return; }
    }
    if (dma_space.control && !(wifi_full_restart || restart_keep)) { ml_io_unmap(dma_space.control, PAGE_SIZE); dma_space.control = 0; }
    unsigned kept = 0;
    for (unsigned i = 0; i < dma_space.allocation_count; i++) {
        if (wifi_keep_pool && radio_pool_iova &&
            dma_space.allocations[i].iova == radio_pool_iova) {
            dma_space.allocations[kept++] = dma_space.allocations[i];
            continue;
        }
        if (dma_space.allocations[i].uncached) { ml_io_unmap(dma_space.allocations[i].uncached, dma_space.allocations[i].size); }
        if (dma_space.allocations[i].cached) { kmem_free(kernel_map, dma_space.allocations[i].cached, dma_space.allocations[i].size); }
    }
    dma_space.allocation_count = kept;
    rddm_memory = 0; rddm_iova = 0; rddm_size = 0;
    memset(rddm_vec_memory, 0, sizeof(rddm_vec_memory));
    memset(rddm_vec_iova, 0, sizeof(rddm_vec_iova));
    rddm_vec_count = 0; rddm_vec_ready = false;
    if (kept) {
        hakiospcie_tl("wifi-pcie: the radio pool stays at %#llx across the re-attach\n",
            (unsigned long long)dma_space.allocations[0].iova);
    }
    if (dma_space.extra && !(wifi_full_restart || restart_keep)) {
        if (dma_space.extra_physical) { ml_io_unmap(dma_space.extra, round_page(WIFI_MHI_SIZE)); }
        else { kmem_free(kernel_map, dma_space.extra, round_page(WIFI_MHI_SIZE)); }
        dma_space.extra = 0; dma_space.extra_physical = 0;
    } else if (dma_space.extra) {
        hakiospcie_tl("wifi-pcie: MHI arena kept for the re-attach at %#llx\n", mhi_extra_pa(dma_space.extra));
    }
    if (dma_space.tables) { kmem_free(kernel_map, dma_space.tables, round_page(WIFI_TABLE_SIZE)); dma_space.tables = 0; }
    if (dma_space.data) { kmem_free(kernel_map, dma_space.data, round_page(WIFI_DMA_SIZE)); dma_space.data = 0; }
}
static bool dma_translate(uint64_t address, uint64_t *result) {
    wr64(dma_space.cb + 0x800, address);
    if (!wait_mask(dma_space.cb, 0x8f0, 1, 0)) { return false; }
    *result = rd64(dma_space.cb + 0x50);
    return true;
}
/* Table pages come from one allocation but are not physically contiguous, so a
 * physical address found in an entry is mapped back to the page it came from
 * by comparison, never by arithmetic on the physical difference. Anything that
 * does not name a page of our own table fails, which is what makes an unmapped
 * guard address an answer rather than a guess. */
static int dma_table_page(uint64_t physical) {
    if (!physical) { return -1; }
    for (unsigned page = 0; page < WIFI_TABLE_PAGES; page++) {
        if (kvtophys(dma_space.tables + page * 4096) == physical) { return (int)page; }
    }
    return -1;
}
static uint64_t *dma_l2(uint64_t address) {
    if (!dma_space.tables || address >> 39) { return NULL; }
    uint64_t *l1 = (void *)dma_space.tables;
    uint64_t entry = l1[(address >> 30) & 511];
    if ((entry & 3) != 3) { return NULL; }
    int page = dma_table_page(entry & WIFI_PHYS_MASK);
    if (page < 0) { return NULL; }
    return (void *)(dma_space.tables + page * 4096);
}
static bool dma_walk(uint64_t address, uint64_t *physical) {
    uint64_t *l2 = dma_l2(address);
    if (!l2) { return false; }
    uint64_t entry = l2[(address >> 21) & 511];
    if ((entry & 3) != 3) { return false; }
    int page = dma_table_page(entry & WIFI_PHYS_MASK);
    if (page < 0) { return false; }
    uint64_t pte = ((uint64_t *)(dma_space.tables + page * 4096))[(address >> 12) & 511];
    if ((pte & 3) != 3) { return false; }
    *physical = (pte & WIFI_PHYS_MASK) | (address & 4095);
    return true;
}
/* The leaf page for the 2 MB slot that holds address: the one already
 * published there when it is ours (two allocations can share a slot, because a
 * pool allocation may start on the page after the previous one), otherwise a
 * fresh one from the spare pages. An entry that is not one of our pages is
 * refused rather than overwritten. */
static uint64_t *dma_leaf(uint64_t address) {
    uint64_t *l2 = dma_l2(address);
    if (!l2) { return NULL; }
    unsigned index = (address >> 21) & 511;
    if (l2[index]) {
        if ((l2[index] & 3) != 3) { return NULL; }
        int page = dma_table_page(l2[index] & WIFI_PHYS_MASK);
        if (page < (int)WIFI_LEAF_FIRST || page >= (int)WIFI_TABLE_PAGES) { return NULL; }
        return (void *)(dma_space.tables + page * 4096);
    }
    if (dma_space.leaf_next >= WIFI_TABLE_PAGES) { return NULL; }
    vm_offset_t leaf = dma_space.tables + dma_space.leaf_next++ * 4096;
    l2[index] = kvtophys(leaf) | 3;
    return (void *)leaf;
}
/* Only allocated pages are published, separated by a native-page guard. The
 * mapping stays owned until endpoint reset; a failure never frees live DMA.
 * Every refusal names the step it stopped at: a bare no costs a phone cycle. */
static bool dma_allocate_at(unsigned requested, bool coherent, uint64_t at, vm_offset_t *memory, uint64_t *address) {
    if (!dma_space.owned || !requested || requested > 64u * 1024 * 1024 ||
        dma_space.allocation_count == 32) {
        hakiospcie_tl("QMI probe: DMA allocation refused: %s\n",
            !dma_space.owned ? "the address space is not owned" : !requested ? "nothing was asked for" :
            requested > 64u * 1024 * 1024 ? "more than 64 MB was asked for" : "all 32 slots are used");
        return false;
    }
    unsigned size = round_page(requested);
    uint64_t iova = at ? at : (dma_space.next_iova ? dma_space.next_iova : WIFI_ALLOC_IOVA);
    if ((iova >> 39) || (!at && iova > WIFI_DATA_LIMIT - size - PAGE_SIZE)) {
        hakiospcie_tl("QMI probe: DMA allocation refused: %#llx + %u bytes is outside the window\n", iova, size);
        return false;
    }
    vm_offset_t cached = 0, uncached = 0;
    kern_return_t result = KERN_FAILURE;
    uint64_t physical_base = 0;
    if (!coherent) {
        result = kmem_alloc(kernel_map, &cached, size, KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT);
    } else if (!physical_base && at) {
        for (unsigned attempt = 0; attempt < 3; attempt++) {
            result = kmem_alloc_contig(kernel_map, &cached, size, 0, wifi_window_ceilings[attempt], 0,
                KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT);
            if (result == KERN_SUCCESS) {
                hakiospcie_tl("QMI probe: the window at %#llx took ceiling %#x on attempt %u\n",
                    iova, wifi_window_ceilings[attempt], attempt);
                break;
            }
        }
    } else if (!physical_base) {
        for (unsigned attempt = 0; attempt < 4; attempt++) {
            ppnum_t ceiling = attempt < 3 ? wifi_window_ceilings[attempt] : 0;
            result = kmem_alloc_contig(kernel_map, &cached, size, 0, ceiling, 0,
                KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT);
            if (result == KERN_SUCCESS) {
                hakiospcie_tl("QMI probe: the pool memory for %#llx took ceiling %#x on attempt %u\n",
                    iova, ceiling, attempt);
                break;
            }
        }
    }
    if (result != KERN_SUCCESS) {
        hakiospcie_tl("QMI probe: DMA allocation refused: %u bytes of memory could not be had\n", size);
        return false;
    }
    unsigned allocation = dma_space.allocation_count++;
    dma_space.allocations[allocation].cached = cached;
    dma_space.allocations[allocation].size = size;
    dma_space.allocations[allocation].iova = iova;
    dma_space.allocations[allocation].physical = physical_base;
    dma_space.allocations[allocation].coherent = coherent;
    if (!at) { dma_space.next_iova = iova + size + PAGE_SIZE; }
    hakiospcie_tl("QMI probe: DMA allocation %u: %u bytes asked, %u mapped, at %#llx\n",
        allocation, requested, size, iova);
    hakiospcie_tl("QMI probe: DMA allocation %u: its memory is at %#llx, %u bytes\n",
        allocation, (unsigned long long)(physical_base != 0 ? physical_base : kvtophys(cached)), size);
    if (cached) { dma_flush(cached, size); }
    if (coherent && !physical_base) {
        uncached = ml_io_map_unmappable(kvtophys(cached), size, VM_WIMG_WCOMB);
        if (!uncached) {
            hakiospcie_tl("QMI probe: DMA allocation %u refused: it has no uncached alias\n", allocation);
            return false;
        }
        dma_space.allocations[allocation].uncached = uncached;
    }
    const char *why = NULL;
    lck_mtx_lock(&hakios_smmu_lock);
    for (unsigned offset = 0; !why && offset < size; offset += 4096) {
        uint64_t iova_page = iova + offset;
        uint64_t physical = physical_base != 0 ? physical_base + offset : kvtophys(cached + offset);
        uint64_t *leaf = dma_leaf(iova_page);
        if (!leaf) { why = "no leaf page is left for its 2 MB slot"; break; }
        if (!physical || physical >> 36 || physical & 4095) { why = "its memory is not 36-bit addressable"; break; }
        if (coherent && physical_base == 0 && physical != kvtophys(cached) + offset) { why = "its memory is not physically contiguous"; break; }
        if (leaf[(iova_page >> 12) & 511]) { why = "its 4 KB entry is already in use"; break; }
        leaf[(iova_page >> 12) & 511] = physical | 3ull | (1ull << 6) | (2ull << 8) | (1ull << 10) |
            (1ull << 11) | (1ull << 53) | (1ull << 54);
    }
    dma_flush(dma_space.tables, WIFI_TABLE_SIZE);
    if (!why && !dma_tlb_sync()) { why = "the table invalidation never completed"; }
    lck_mtx_unlock(&hakios_smmu_lock);
    for (unsigned offset = 0; !why && offset < size; offset += 4096) {
        uint64_t physical = 0;
        uint64_t expected = physical_base != 0 ? physical_base + offset : kvtophys(cached + offset);
        if (!dma_walk(iova + offset, &physical) || physical != expected) {
            why = "the table did not read back what was written";
        }
    }
    if (!why) {
        uint64_t unused = 0;
        if (dma_walk(iova - 4096, &unused)) { why = "the guard page below it is mapped"; }
        else if (dma_walk(iova + size, &unused)) { why = "the guard page above it is mapped"; }
    }
    if (why) {
        hakiospcie_tl("QMI probe: DMA allocation %u refused: %s (at %#llx, %u bytes)\n",
            allocation, why, iova, size);
        return false;
    }
    *memory = coherent ? uncached : cached; *address = iova;
    hakiospcie_tl("wifi-pcie: owned DMA allocation %u requested %u mapped %u pages %u guards verified\n",
        allocation, requested, size, size / 4096);
    return true;
}
static bool dma_map_allocation(unsigned allocation) {
    if (!dma_space.owned || allocation >= dma_space.allocation_count) { return false; }
    vm_offset_t cached = dma_space.allocations[allocation].cached;
    vm_offset_t uncached = dma_space.allocations[allocation].uncached;
    unsigned size = dma_space.allocations[allocation].size;
    uint64_t iova = dma_space.allocations[allocation].iova;
    uint64_t physical_base = dma_space.allocations[allocation].physical;
    bool coherent = dma_space.allocations[allocation].coherent;
    const char *why = NULL;

    lck_mtx_lock(&hakios_smmu_lock);
    for (unsigned offset = 0; !why && offset < size; offset += 4096) {
        uint64_t physical = physical_base != 0 ? physical_base + offset : kvtophys(cached + offset);
        uint64_t *leaf = dma_leaf(iova + offset);
        if (!leaf) { why = "no leaf page is left"; break; }
        if (!physical || physical >> 36 || physical & 4095) { why = "its memory is not 36-bit addressable"; break; }
        if (coherent && physical_base == 0 && physical != kvtophys(cached) + offset) { why = "its memory is not physically contiguous"; break; }
        if (leaf[((iova + offset) >> 12) & 511]) { why = "its 4 KB entry is already in use"; break; }
        leaf[((iova + offset) >> 12) & 511] = physical | 3ull | (1ull << 6) | (2ull << 8) |
            (1ull << 10) | (1ull << 11) | (1ull << 53) | (1ull << 54);
    }
    dma_flush(dma_space.tables, WIFI_TABLE_SIZE);
    if (!why && !dma_tlb_sync()) { why = "the table invalidation never completed"; }
    lck_mtx_unlock(&hakios_smmu_lock);
    for (unsigned offset = 0; !why && offset < size; offset += 4096) {
        uint64_t physical = 0;
        uint64_t expected = physical_base != 0 ? physical_base + offset : kvtophys(cached + offset);
        if (!dma_walk(iova + offset, &physical) || physical != expected) {
            why = "the table did not read back what was written";
        }
    }
    if (!why && coherent && !uncached) { why = "it has no uncached alias"; }
    if (why) {
        hakiospcie_tl("QMI probe: DMA allocation %u refused: %s\n", allocation, why);
        return false;
    }
    hakiospcie_tl("QMI probe: DMA allocation %u remapped: %u bytes at %#llx\n",
        allocation, size, (unsigned long long)iova);
    return true;
}

static bool dma_allocate(unsigned requested, bool coherent, vm_offset_t *memory, uint64_t *address) {
    return dma_allocate_at(requested, coherent, 0, memory, address);
}
/* The radio cannot be given memory above its own reach.  On this board the
 * loader hands the kernel a window that starts at 0xf4000000, so the whole
 * first four gigabytes is a 192 MB strip; measure what is left of it before the
 * driver asks for its own buffers. */
extern unsigned int vm_page_free_count;

static void dma_low_probe(void) {
	static const unsigned sizes[] = { 1u << 20, 2u << 20, 4u << 20, 6160384u, 8u << 20 };
	hakiospcie_tl("wifi-pcie: low memory: %u pages free\n", vm_page_free_count);
	for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
		vm_offset_t got = 0;
		kern_return_t r = kmem_alloc_contig(kernel_map, &got, sizes[i], 0, 0x40000u, 0,
		    KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT);
		if (r != KERN_SUCCESS) {
			hakiospcie_tl("wifi-pcie: low memory: %u bytes below 4 GB no\n", sizes[i]);
			continue;
		}
		hakiospcie_tl("wifi-pcie: low memory: %u bytes below 4 GB yes, at %#llx\n",
		    sizes[i], kvtophys(got));
		kmem_free(kernel_map, got, sizes[i]);
	}
}

static bool dma_prepare(bool extended) {
    dma_low_probe();
    if ((rd(config, 4) | rd(dbi, 4)) & 4) {
        hakiospcie_tl("wifi-pcie: dma_prepare refused: bus master %#x/%#x\n", rd(config, 4), rd(dbi, 4));
        return false; }
    dma_space.mmio = ml_io_map_unmappable(0x15000000, 0x100000, VM_WIMG_IO);
    if (!dma_space.mmio) { hakiospcie_tl("wifi-pcie: dma_prepare refused: no SMMU mapping\n"); return false; }
    uint32_t scr = rd(dma_space.mmio, 0), id0 = rd(dma_space.mmio, 0x20), id1 = rd(dma_space.mmio, 0x24);
    unsigned matches = id0 & 255, contexts = id1 & 255, s2contexts = (id1 >> 16) & 255;
    /* This probe supports only the exact MMU-500 register geometry observed. */
    if ((scr & 9) || !(scr & (1u << 10)) || !(id0 & (1u << 30)) ||
        (id1 & 0xf0000000u) != 0x60000000u || matches > 255 || !matches || contexts > 128 || !contexts ||
        rd(dma_space.mmio, 0x48)) {
        hakiospcie_tl("wifi-pcie: dma_prepare refused: geometry scr %#x id0 %#x id1 %#x gfsr %#x\n",
            scr, id0, id1, rd(dma_space.mmio, 0x48));
        return false; }
    if (kmem_alloc(kernel_map, &dma_space.tables, round_page(WIFI_TABLE_SIZE), KMA_KOBJECT | KMA_ZERO | KMA_DATA,
        VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS ||
        kmem_alloc(kernel_map, &dma_space.data, round_page(WIFI_DMA_SIZE), KMA_KOBJECT | KMA_ZERO | KMA_DATA,
        VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
        hakiospcie_tl("wifi-pcie: dma_prepare refused: tables %#lx data %#lx\n", (unsigned long)dma_space.tables, (unsigned long)dma_space.data);
        return false; }
    uint64_t *l1 = (void *)dma_space.tables, *l2 = (void *)(dma_space.tables + 4096), *l3 = (void *)(dma_space.tables + 8192);
    dma_space.leaf_next = WIFI_LEAF_FIRST;
    l1[WIFI_L2_HIGH_GB] = kvtophys((vm_offset_t)(dma_space.tables + WIFI_L2_HIGH_PAGE * 4096)) | 3;
    l1[(WIFI_DMA_IOVA >> 30) & 511] = kvtophys((vm_offset_t)l2) | 3;
    l2[(WIFI_DMA_IOVA >> 21) & 511] = kvtophys((vm_offset_t)l3) | 3;
    for (unsigned offset = 0; offset < WIFI_DMA_SIZE; offset += 4096) {
        uint64_t physical = kvtophys(dma_space.data + offset);
        if (!physical || physical >> 36 || physical & 4095) { return false; }
        l3[((WIFI_DMA_IOVA + offset) >> 12) & 511] = physical |
            3ull | (1ull << 6) | (2ull << 8) | (1ull << 10) | (1ull << 11) | (1ull << 53) | (1ull << 54);
    }
    if (extended) {
        if (PAGE_SIZE != 16384) { return false; }
        /* The device only reaches this arena below 4 GB: when a re-attach
         * allocates it above 4 GB the MHI event ring reads back as zeroes and
         * the transport never reaches M0.  Retry until it lands low. */
        if (dma_space.extra && mhi_extra_pa(dma_space.extra) + WIFI_MHI_SIZE < 0x100000000ull) {
            hakiospcie_tl("wifi-pcie: reusing the MHI arena kept at %#llx\n", mhi_extra_pa(dma_space.extra));
        } else {
            dma_space.extra = 0;
            dma_space.extra_physical = 0;
            if (gPhysBase >= WIFI_MHI_RESERVE_SIZE) {
                dma_space.extra_physical = gPhysBase - WIFI_MHI_RESERVE_SIZE;
                dma_space.extra = ml_io_map_unmappable(dma_space.extra_physical, WIFI_MHI_SIZE, VM_WIMG_WCOMB);
                if (dma_space.extra) { memset((void *)dma_space.extra, 0, WIFI_MHI_SIZE); }
            }
            if (!dma_space.extra) {
                dma_space.extra_physical = 0;
                for (unsigned attempt = 0; attempt < 8; attempt++) {
                    vm_offset_t mem = 0;
                    if (kmem_alloc(kernel_map, &mem, round_page(WIFI_MHI_SIZE),
                        KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) { return false; }
                    uint64_t phys = kvtophys(mem);
                    if (phys && phys + WIFI_MHI_SIZE < 0x100000000ull) { dma_space.extra = mem; break; }
                    hakiospcie_tl("wifi-pcie: MHI arena landed above 4 GB at %#llx; retrying\n", phys);
                    kmem_free(kernel_map, mem, round_page(WIFI_MHI_SIZE));
                }
            }
            if (!dma_space.extra) { hakiospcie_tl("wifi-pcie: dma_prepare refused: no MHI arena below 4 GB\n"); return false; }
            hakiospcie_tl("wifi-pcie: MHI arena chosen at %#llx\n", mhi_extra_pa(dma_space.extra));
        }
        for (unsigned n = 0; n < 4; n++) {
            uint64_t *leaf = (void *)(dma_space.tables + (3 + n) * 4096);
            l2[((WIFI_MHI_IOVA >> 21) & 511) + n] = kvtophys((vm_offset_t)leaf) | 3;
            for (unsigned page = 0; page < 512; page++) {
                unsigned offset = n * 0x200000 + page * 4096;
                uint64_t physical = mhi_extra_pa(dma_space.extra + offset);
                if (!physical || physical >> 36 || physical & 4095) { return false; }
                leaf[page] = physical | 3ull | (1ull << 6) | (2ull << 8) | (1ull << 10) |
                    (1ull << 11) | (1ull << 53) | (1ull << 54);
            }
        }
        /* Only the first native 16K page holds shared contexts/rings. After
         * this flush use its uncached alias exclusively until endpoint reset. */
        if (!dma_space.extra_physical) { dma_flush(dma_space.extra, WIFI_MHI_SIZE); }
        if (!dma_space.control) {
            dma_space.control = ml_io_map_unmappable(mhi_extra_pa(dma_space.extra), PAGE_SIZE, VM_WIMG_WCOMB);
        }
        if (!dma_space.control) { return false; }
        for (unsigned offset = 0; offset < WIFI_MHI_SIZE; offset += 4096) {
            uint64_t physical = 0;
            if (!dma_walk(WIFI_MHI_IOVA + offset, &physical) || physical != mhi_extra_pa(dma_space.extra + offset)) { return false; }
        }
        uint64_t unused = 0;
        if (dma_walk(WIFI_MHI_IOVA - 4096, &unused) || dma_walk(WIFI_MHI_IOVA + WIFI_MHI_SIZE, &unused)) { return false; }
        hakiospcie_tl("wifi-pcie: MHI DMA arena verified 2048 pages with outer guards; control uses uncached alias\n");
    }
    dma_flush(dma_space.tables, WIFI_TABLE_SIZE);
    dma_flush(dma_space.data, WIFI_DMA_SIZE);
    lck_mtx_lock(&hakios_smmu_lock);
    bool used[128] = {false}, collision = false;
    dma_space.match = matches; dma_space.context = contexts;
    for (unsigned i = 0; i < matches; i++) {
        uint32_t smr = rd(dma_space.mmio, 0x800 + 4 * i), s2cr = rd(dma_space.mmio, 0xc00 + 4 * i);
        if (!(smr & (1u << 31))) { if (dma_space.match == matches) { dma_space.match = i; } continue; }
        if (((smr ^ 0x1c01) & ~((smr >> 16) & 0x7fff) & 0x7fff) == 0) { collision = true; }
        if (((s2cr >> 16) & 3) == 0 && (s2cr & 255) < 128) { used[s2cr & 255] = true; }
    }
    for (unsigned i = s2contexts; i < contexts; i++) {
        vm_offset_t cb = dma_space.mmio + 0x80000 + 4096 * i;
        if (!used[i] && !(rd(cb, 0) & 1) && !(rd(cb, 0x58) & WIFI_FSR_FAULT)) { dma_space.context = i; dma_space.cb = cb; break; }
    }
    if (collision || dma_space.match == matches || dma_space.context == contexts) {
        hakiospcie_tl("wifi-pcie: SMMU claim refused: collision %d match %u/%u context %u/%u s2contexts %u\n",
            (int)collision, dma_space.match, matches, dma_space.context, contexts, s2contexts);
        lck_mtx_unlock(&hakios_smmu_lock); return false;
    }
    unsigned match = dma_space.match, context = dma_space.context;
    dma_space.smr = rd(dma_space.mmio, 0x800 + 4 * match); dma_space.s2cr = rd(dma_space.mmio, 0xc00 + 4 * match);
    dma_space.cbar = rd(dma_space.mmio, 0x1000 + 4 * context); dma_space.cba2r = rd(dma_space.mmio, 0x1800 + 4 * context);
    for (unsigned i = 0; i < 9; i++) { dma_space.cb_old[i] = rd(dma_space.cb, dma_cb_offsets[i]); }
    dma_space.owned = true; /* journal is complete before the first write */
    hakiospcie_tl("wifi-pcie: claiming SMMU match %u context %u for SID 0x1c01 only\n", match, context);
    wr(dma_space.cb, 0);
    wr(dma_space.mmio + 0x1800 + 4 * context, 1);
    wr(dma_space.mmio + 0x1000 + 4 * context, (1u << 16) | (3u << 8) | (15u << 12));
    wr(dma_space.cb + 0x10, 1u | (1u << 4) | (7u << 15));
    wr(dma_space.cb + 0x30, 25u | (1u << 8) | (1u << 10) | (3u << 12) | (1u << 23));
    uint64_t root = kvtophys(dma_space.tables) | ((uint64_t)context << 48);
    wr(dma_space.cb + 0x20, root); wr(dma_space.cb + 0x24, root >> 32);
    wr(dma_space.cb + 0x28, 0); wr(dma_space.cb + 0x2c, 0);
    wr(dma_space.cb + 0x38, 0xf404ff44); wr(dma_space.cb + 0x3c, 0);
    bool ok = dma_tlb_sync();
    if (ok) {
        wr(dma_space.cb, 0x1127);
        wr(dma_space.mmio + 0xc00 + 4 * match, context);
        wr(dma_space.mmio + 0x800 + 4 * match, 0x80001c01);
        ok = rd(dma_space.mmio, 0x800 + 4 * match) == 0x80001c01 &&
            (rd(dma_space.mmio, 0xc00 + 4 * match) & 0x300ff) == context &&
            (rd(dma_space.cb, 0) & 1) && rd(dma_space.cb, 0x20) == (uint32_t)root &&
            rd(dma_space.cb, 0x24) == (uint32_t)(root >> 32);
    }
    lck_mtx_unlock(&hakios_smmu_lock);
    hakiospcie_tl("wifi-pcie: SMMU readback SMR %#x S2CR %#x CBAR %#x CBA2R %#x SCTLR %#x TCR %#x TCR2 %#x TTBR %#x:%#x expected %#llx\n",
        rd(dma_space.mmio, 0x800 + 4 * match), rd(dma_space.mmio, 0xc00 + 4 * match),
        rd(dma_space.mmio, 0x1000 + 4 * context), rd(dma_space.mmio, 0x1800 + 4 * context),
        rd(dma_space.cb, 0), rd(dma_space.cb, 0x30), rd(dma_space.cb, 0x10),
        rd(dma_space.cb, 0x24), rd(dma_space.cb, 0x20), root);
    if (!ok) { return false; }
    unsigned verified = 0;
    for (unsigned offset = 0; offset < WIFI_DMA_SIZE; offset += 4096) {
        uint64_t translated = 0;
        if (!dma_walk(WIFI_DMA_IOVA + offset, &translated) || translated != kvtophys(dma_space.data + offset)) {
            hakiospcie_tl("wifi-pcie: table page %u failed\n", offset / 4096);
            return false;
        }
        verified++;
    }
    uint64_t before = 0, after = 0;
    if (dma_walk(WIFI_DMA_IOVA - 4096, &before) || dma_walk(WIFI_DMA_IOVA + WIFI_DMA_SIZE, &after)) { return false; }
    if (!(id0 & (1u << 26))) {
        for (unsigned offset = 0; offset < WIFI_DMA_SIZE; offset += 4096) {
            uint64_t translated = 0;
            if (!dma_translate(WIFI_DMA_IOVA + offset, &translated) || (translated & 1) ||
                (translated & WIFI_PHYS_MASK) != kvtophys(dma_space.data + offset)) { return false; }
        }
        if (!dma_translate(WIFI_DMA_IOVA - 4096, &before) || !dma_translate(WIFI_DMA_IOVA + WIFI_DMA_SIZE, &after) ||
            !(before & 1) || !(after & 1)) { return false; }
        hakiospcie_tl("wifi-pcie: optional ATOS hardware translation checks passed\n");
    } else {
        hakiospcie_tl("wifi-pcie: ATOS unsupported (IDR0.ATOSNS=1); table walk is software validation only\n");
    }
    hakiospcie_tl("wifi-pcie: SMMU pre-DMA raw FSR %#x global %#x\n", rd(dma_space.cb, 0x58), rd(dma_space.mmio, 0x48));
    if ((rd(dma_space.cb, 0x58) & WIFI_FSR_FAULT) || rd(dma_space.mmio, 0x48)) { return false; }
    dma_space.next_iova = 0;
    for (unsigned i = 0; i < dma_space.allocation_count; i++) {
        if (!dma_map_allocation(i)) { return false; }
        uint64_t end = dma_space.allocations[i].iova + dma_space.allocations[i].size + PAGE_SIZE;
        if (end > dma_space.next_iova) { dma_space.next_iova = end; }
    }
    hakiospcie_tl("wifi-pcie: stage 15 SMMU configured; table walk verified %u pages and unmapped guards; bus master disabled\n", verified);
    return true;
}
static bool bhi_request(uint64_t address, unsigned size) {
    if (!dma_space.owned || rd(bar, 0x224) != 0x400c0110 || rd(bar, 0x28) != 0x100 ||
        rd(bar, 0x128) != 0 || (rd(dma_space.cb, 0x58) & WIFI_FSR_FAULT) || rd(dma_space.mmio, 0x48)) { return false; }
    bus_master_was_enabled = true;
    change_dbi(4, rd(dbi, 4) | 6, true);
    wr16(config + 4, (rd(config, 4) & 0xffff) | 6);
    if (!(rd(config, 4) & 4) || !(rd(dbi, 4) & 4)) { return false; }
    wr(bar + 0x12c, 0);
    wr(bar + 0x10c, address >> 32); wr(bar + 0x108, address); wr(bar + 0x110, size);
    wr(bar + 0x118, 1);
    return true;
}
static bool dma_fault_probe(void) {
    /* No firmware is supplied: ask PBL to read an unmapped guard page, then
     * require a translation fault from this exact SID before any real image. */
    uint64_t guard = WIFI_DMA_IOVA + WIFI_DMA_SIZE;
    hakiospcie_tl("wifi-pcie: stage 16 requesting PBL read of unmapped guard %#llx, 4096 bytes; no firmware supplied\n", guard);
    if (!bhi_request(guard, 4096)) { return false; }
    for (unsigned i = 0; i < 2000; i++) {
        if ((rd(dma_space.cb, 0x58) & WIFI_FSR_FAULT) || rd(dma_space.mmio, 0x48)) { break; }
        pause_us(1000);
    }
    uint32_t fsr = rd(dma_space.cb, 0x58), global = rd(dma_space.mmio, 0x48);
    uint64_t far = rd64(dma_space.cb + 0x60);
    uint32_t sid = rd(dma_space.mmio, 0x1400 + 4 * dma_space.context) & 0xffff;
    hakiospcie_tl("wifi-pcie: DMA guard result FSR %#x FAR %#llx SID %#x global %#x BHI %#x EE %u\n",
        fsr, far, sid, global, rd(bar, 0x12c), rd(bar, 0x128));
    if (!(fsr & 2) || (far & ~4095ull) != guard || sid != 0x1c01 || global) { return false; }
    hakiospcie_tl("wifi-pcie: stage 16 endpoint DMA guard blocked by owned SMMU context; SID 0x1c01 confirmed\n");
    return true;
}
static uint32_t wifi_crc32(const uint8_t *data, unsigned count) {
    uint32_t crc = ~0u;
    for (unsigned i = 0; i < count; i++) {
        crc ^= data[i];
        for (unsigned bit = 0; bit < 8; bit++) { crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1))); }
    }
    return ~crc;
}
extern const uint8_t *hakios_image_file(const char *, const char *, uint64_t *, int *);
static bool firmware_probe(void) {
    uint64_t size = 0;
    const char *name = wifi_fw[0] ? wifi_fw : "amss.bin";
    const uint8_t *firmware = hakios_image_file("fw", name, &size, NULL);
    /*
     * The size and the checksum are this phone's own image, not the OnePlus 9's: the driver
     * arrived with the lemonade firmware's fingerprint (5,178,848 bytes, CRC 0xaf54a935) and
     * mars ships a different build of the same QCA6490 firmware.  This image was extracted
     * from the phone's own NON-HLOS.bin (image/amss.bin, sha256
     * 7c2b2a98265da095...); the check is still an identity check, it just names the right file.
     */
    uint32_t given = firmware ? wifi_crc32(firmware, WIFI_DMA_SIZE) : 0;
    if (!firmware || size < WIFI_DMA_SIZE || size > (32u << 20) || memcmp(firmware, "\177ELF", 4)) {
        hakiospcie_tl("wifi-pcie: firmware %s is missing, too small, or not an ELF image\n", name);
        return false;
    }
    if (!wifi_fw[0] && (size != 5236304 || given != 0xb163aa48u)) {
        hakiospcie_tl("wifi-pcie: original-device firmware missing or BHI prefix checksum mismatch\n");
        return false;
    }
    if (wifi_fw[0]) {
        hakiospcie_tl("wifi-pcie: firmware %s: %llu bytes, BHI prefix crc %#x, identity not checked\n",
            name, (unsigned long long)size, given);
    }
    memcpy((void *)dma_space.data, firmware, WIFI_DMA_SIZE);
    if (wifi_crc32((const uint8_t *)dma_space.data, WIFI_DMA_SIZE) != given) {
        hakiospcie_tl("wifi-pcie: the copy in the DMA buffer is not the image we were given\n");
        return false;
    }
    dma_flush(dma_space.data, WIFI_DMA_SIZE);
    hakiospcie_tl("wifi-pcie: stage 17 transferring verified original-device BHI prefix, 524288 bytes\n");
    if (!bhi_request(WIFI_DMA_IOVA, WIFI_DMA_SIZE)) { return false; }
    uint32_t status = 0, ee = 0, fsr = 0, global = 0;
    bool ready = false;
    for (unsigned i = 0; i < 1000; i++) {
        status = rd(bar, 0x12c); ee = rd(bar, 0x128);
        fsr = rd(dma_space.cb, 0x58); global = rd(dma_space.mmio, 0x48);
        if ((fsr & WIFI_FSR_FAULT) || global || (status >> 30) == 3) { break; }
        if ((status >> 30) == 2 && ee == 1) { ready = true; break; }
        pause_us(10000);
    }
    hakiospcie_tl("wifi-pcie: BHI result status %#x EE %u MHI %#x FSR %#x global %#x error %#x\n",
        status, ee, rd(bar, 0x48), fsr, global, rd(bar, 0x130));
    if (!ready) { return false; }
    hakiospcie_tl("wifi-pcie: stage 17 BHI transfer complete; execution environment SBL; no SMMU fault\n");
    return true;
}
/* Polling first: PCI MSI targets an owned mailbox, without a CPU IRQ handler.
 * Device-written ring pointers and
 * records live in the uncached control alias; MMIO doors use high-then-low. */
static struct {
    unsigned channel_db, event_db, consumed[3], returned[3], events, m0_events, ee_events;
    bool m0_seen, mission_seen;
} mhi;
static const unsigned mhi_ring_offset[3] = {0x3000, 0x2000, 0x3200};
/* HAKIOS: the firmware stops driving its receive channel after 10 messages while
 * the host still has buffers free. Its event ring may be the smaller legacy size,
 * so try 32 entries for every ring instead of 256 for the middle one. */
static const unsigned mhi_ring_count[3] = {32, 32, 32};
static void mhi_write_address(unsigned offset, uint64_t value) {
    wr(bar + offset + 4, value >> 32); wr(bar + offset, value);
}
static bool mhi_dma_ok(void) {
    uint32_t fsr = rd(dma_space.cb, 0x58), global = rd(dma_space.mmio, 0x48);
    if (!(fsr & WIFI_FSR_FAULT) && !global) { return true; }
    hakiospcie_tl("wifi-pcie: MHI DMA fault FSR %#x FAR %#llx global %#x\n", fsr, rd64(dma_space.cb + 0x60), global);
    return false;
}
#define MHI_IPCR_MTU 32768u
#define MHI_IPCR_RX 0x600000u
/* HAKIOS: the radio stops answering after 12 received frames with 32 x 32 KB
 * receive buffers. Publish more, smaller buffers and see whether that wall moves. */
#define MHI_IPCR_RX_MTU 16384u
#define MHI_IPCR_RX_SLOTS 64u
static unsigned wifi_m3dump = 0;  /* read the M3 dump buffer after a failure */
static unsigned wifi_no_return;  /* leak the receive slot instead of giving it back */
/* HAKIOS: the wlan config exactly as the vendor stack sends it (575
 * bytes): host version 2.0.8.24D, nine CE pipes (pipe 2 with a 3200
 * byte maximum), sixteen service entries, nine shadow registers and
 * thirty-three shadow v2 addresses. */
static const unsigned char vendor_wlan_cfg[575] = {
	0x00, 0x15, 0x00, 0x23, 0x00, 0x38, 0x02, 0x10, 0x09, 0x00, 0x32, 0x2e, 0x30, 0x2e, 0x38, 0x2e,
	0x32, 0x34, 0x44, 0x11, 0xb5, 0x00, 0x09, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x20,
	0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
	0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02,
	0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x80, 0x0c, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00,
	0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00,
	0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x01,
	0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x06,
	0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x20,
	0x00, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x12, 0xc1, 0x00, 0x10, 0x04,
	0x01, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x04, 0x01, 0x00, 0x00, 0x01,
	0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02, 0x01, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x03,
	0x00, 0x00, 0x00, 0x02, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01,
	0x01, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x01, 0x01, 0x00, 0x00, 0x01,
	0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x03, 0x01, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x03,
	0x00, 0x00, 0x00, 0x03, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00,
	0x01, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x01,
	0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00,
	0x03, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x01,
	0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x05,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x13,
	0x25, 0x00, 0x09, 0x00, 0x00, 0x3c, 0x00, 0x03, 0x00, 0x3c, 0x00, 0x04, 0x00, 0x3c, 0x00, 0x05,
	0x00, 0x3c, 0x00, 0x07, 0x00, 0x3c, 0x00, 0x01, 0x00, 0x40, 0x00, 0x02, 0x00, 0x40, 0x00, 0x07,
	0x00, 0x40, 0x00, 0x08, 0x00, 0x40, 0x00, 0x14, 0x85, 0x00, 0x21, 0x34, 0xb0, 0xa3, 0x00, 0x3c,
	0xb0, 0xa3, 0x00, 0x44, 0xb0, 0xa3, 0x00, 0x4c, 0xb0, 0xa3, 0x00, 0x64, 0xb0, 0xa3, 0x00, 0x28,
	0xb0, 0xa3, 0x00, 0x20, 0xb0, 0xa3, 0x00, 0x7c, 0xb0, 0xa3, 0x00, 0x00, 0x60, 0xa4, 0x00, 0x08,
	0x60, 0xa4, 0x00, 0x10, 0x60, 0xa4, 0x00, 0x18, 0x60, 0xa4, 0x00, 0x34, 0x60, 0xa4, 0x00, 0xb0,
	0x70, 0xa3, 0x00, 0x18, 0x70, 0xa3, 0x00, 0xc4, 0x70, 0xa3, 0x00, 0xcc, 0x70, 0xa3, 0x00, 0xd4,
	0x70, 0xa3, 0x00, 0xdc, 0x70, 0xa3, 0x00, 0x00, 0x04, 0xb8, 0x01, 0x00, 0x34, 0xb8, 0x01, 0x0c,
	0x34, 0xb8, 0x01, 0x00, 0x54, 0xb8, 0x01, 0x0c, 0x54, 0xb8, 0x01, 0x00, 0x64, 0xb8, 0x01, 0x00,
	0x84, 0xb8, 0x01, 0x00, 0xb4, 0xb8, 0x01, 0x0c, 0xb4, 0xb8, 0x01, 0x04, 0x80, 0xa3, 0x00, 0x08,
	0x80, 0xa3, 0x00, 0x0c, 0x80, 0xa3, 0x00, 0x10, 0x80, 0xa3, 0x00, 0xd0, 0x70, 0xa3, 0x00, 0x00,
};
static unsigned wifi_cfg_vendor;
static unsigned cfg_vendor_done;
static unsigned wifi_cfg_shadow;
static int cfg_shadow_done;

static const uint8_t hakios_vendor_shadow[176] = {
	0x13, 0x25, 0x00, 0x09, 0x00, 0x00, 0x3c, 0x00, 0x03, 0x00, 0x3c, 0x00,
	0x04, 0x00, 0x3c, 0x00, 0x05, 0x00, 0x3c, 0x00, 0x07, 0x00, 0x3c, 0x00,
	0x01, 0x00, 0x40, 0x00, 0x02, 0x00, 0x40, 0x00, 0x07, 0x00, 0x40, 0x00,
	0x08, 0x00, 0x40, 0x00, 0x14, 0x85, 0x00, 0x21, 0x34, 0xb0, 0xa3, 0x00,
	0x3c, 0xb0, 0xa3, 0x00, 0x44, 0xb0, 0xa3, 0x00, 0x4c, 0xb0, 0xa3, 0x00,
	0x64, 0xb0, 0xa3, 0x00, 0x28, 0xb0, 0xa3, 0x00, 0x20, 0xb0, 0xa3, 0x00,
	0x7c, 0xb0, 0xa3, 0x00, 0x00, 0x60, 0xa4, 0x00, 0x08, 0x60, 0xa4, 0x00,
	0x10, 0x60, 0xa4, 0x00, 0x18, 0x60, 0xa4, 0x00, 0x34, 0x60, 0xa4, 0x00,
	0xb0, 0x70, 0xa3, 0x00, 0x18, 0x70, 0xa3, 0x00, 0xc4, 0x70, 0xa3, 0x00,
	0xcc, 0x70, 0xa3, 0x00, 0xd4, 0x70, 0xa3, 0x00, 0xdc, 0x70, 0xa3, 0x00,
	0x00, 0x04, 0xb8, 0x01, 0x00, 0x34, 0xb8, 0x01, 0x0c, 0x34, 0xb8, 0x01,
	0x00, 0x54, 0xb8, 0x01, 0x0c, 0x54, 0xb8, 0x01, 0x00, 0x64, 0xb8, 0x01,
	0x00, 0x84, 0xb8, 0x01, 0x00, 0xb4, 0xb8, 0x01, 0x0c, 0xb4, 0xb8, 0x01,
	0x04, 0x80, 0xa3, 0x00, 0x08, 0x80, 0xa3, 0x00, 0x0c, 0x80, 0xa3, 0x00,
	0x10, 0x80, 0xa3, 0x00, 0xd0, 0x70, 0xa3, 0x00,
};

static unsigned wifi_mac = 1;  /* send the mac address request before the ini */
static unsigned wifi_msa_ready;
static unsigned wifi_msa_post;
static unsigned wifi_scan_kb = 2048;
static unsigned msa_post_done;
static unsigned last_qmi_port;  /* declare MSA ready before the mode request */
static unsigned wifi_tail;         /* hakios-tail: the vendor's three extra frames of the second boot */
static unsigned wifi_msa_first;  /* declare MSA ready before ind_register */
unsigned hakios_qmi_tail(void)
{
	return (wifi_tail);
}

static unsigned wifi_msa_info;   /* send QMI 0x2d MSA info before the mode request */
static unsigned wifi_daemon_client;
static struct hakios_qrtr_port *daemon_port;
static unsigned daemon_stage;
static uint32_t daemon_node, daemon_peer;
static uint16_t daemon_txn;
static const uint8_t topaz_cfg[571] = { 0x00,0x00,0x00,0x23,0x00,0x34,0x02,0x10,0x09,0x00,0x32,0x2e,0x30,0x2e,0x38,0x2e,0x32,0x34,0x44,0x11,0xf1,0x00,0x0c,0x00,0x00,0x00,0x00,0x02,0x00,0x00,0x00,0x20,0x00,0x00,0x00,0x00,0x08,0x00,0x00,0x00,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x20,0x00,0x00,0x00,0x00,0x08,0x00,0x00,0x00,0x00,0x00,0x00,0x02,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x40,0x00,0x00,0x00,0x00,0x08,0x00,0x00,0x00,0x00,0x00,0x00,0x03,0x00,0x00,0x00,0x02,0x00,0x00,0x00,0x20,0x00,0x00,0x00,0x00,0x08,0x00,0x00,0x00,0x00,0x00,0x00,0x04,0x00,0x00,0x00,0x02,0x00,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x01,0x00,0x00,0x08,0x00,0x00,0x00,0x05,0x00,0x00,0x00,0x02,0x00,0x00,0x00,0x00,0x04,0x00,0x00,0x40,0x00,0x00,0x00,0x08,0x00,0x00,0x00,0x06,0x00,0x00,0x00,0x03,0x00,0x00,0x00,0x20,0x00,0x00,0x00,0x00,0x40,0x00,0x00,0x00,0x00,0x00,0x00,0x07,0x00,0x00,0x00,0x04,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x08,0x00,0x00,0x00,0x08,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x20,0x00,0x00,0x00,0x00,0x08,0x00,0x00,0x00,0x00,0x00,0x00,0x09,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x20,0x00,0x00,0x00,0x00,0x08,0x00,0x00,0x00,0x00,0x00,0x00,0x0a,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x20,0x00,0x00,0x00,0x00,0x08,0x00,0x00,0x00,0x00,0x00,0x00,0x0b,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x20,0x00,0x00,0x00,0x00,0x08,0x00,0x00,0x00,0x00,0x00,0x00,0x12,0xfd,0x00,0x15,0x04,0x01,0x00,0x00,0x02,0x00,0x00,0x00,0x03,0x00,0x00,0x00,0x04,0x01,0x00,0x00,0x01,0x00,0x00,0x00,0x02,0x00,0x00,0x00,0x02,0x01,0x00,0x00,0x02,0x00,0x00,0x00,0x03,0x00,0x00,0x00,0x02,0x01,0x00,0x00,0x01,0x00,0x00,0x00,0x02,0x00,0x00,0x00,0x01,0x01,0x00,0x00,0x02,0x00,0x00,0x00,0x03,0x00,0x00,0x00,0x01,0x01,0x00,0x00,0x01,0x00,0x00,0x00,0x02,0x00,0x00,0x00,0x03,0x01,0x00,0x00,0x02,0x00,0x00,0x00,0x03,0x00,0x00,0x00,0x03,0x01,0x00,0x00,0x01,0x00,0x00,0x00,0x02,0x00,0x00,0x00,0x00,0x01,0x00,0x00,0x02,0x00,0x00,0x00,0x03,0x00,0x00,0x00,0x00,0x01,0x00,0x00,0x01,0x00,0x00,0x00,0x02,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x02,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x02,0x00,0x00,0x00,0x00,0xfe,0x00,0x00,0x02,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xfe,0x00,0x00,0x01,0x00,0x00,0x00,0x02,0x00,0x00,0x00,0x00,0x03,0x00,0x00,0x02,0x00,0x00,0x00,0x04,0x00,0x00,0x00,0x00,0x03,0x00,0x00,0x01,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x00,0xfe,0x00,0x00,0x02,0x00,0x00,0x00,0x05,0x00,0x00,0x00,0x01,0x03,0x00,0x00,0x01,0x00,0x00,0x00,0x09,0x00,0x00,0x00,0x02,0x03,0x00,0x00,0x01,0x00,0x00,0x00,0x0a,0x00,0x00,0x00,0x00,0x06,0x00,0x00,0x01,0x00,0x00,0x00,0x0b,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x13,0x31,0x00,0x0c,0x00,0x00,0x3c,0x00,0x03,0x00,0x3c,0x00,0x04,0x00,0x3c,0x00,0x05,0x00,0x3c,0x00,0x07,0x00,0x3c,0x00,0x01,0x00,0x40,0x00,0x02,0x00,0x40,0x00,0x07,0x00,0x40,0x00,0x08,0x00,0x40,0x00,0x09,0x00,0x40,0x00,0x0a,0x00,0x40,0x00,0x0b,0x00,0x40,0x00 };
static unsigned wifi_msa_try;    /* topaz-style MSA flow: 0x2d after the host cap answers */
static unsigned msa_try_done, msa_try_sent;
static unsigned wifi_cfg_topaz, cfg_topaz_done;
static unsigned wifi_cfg_noshadow, cfg_noshadow_done;
static unsigned wifi_cfg_add13, cfg_add13_done;
static unsigned wifi_cfg_dumprd, cfg_dumprd_done;
static unsigned wifi_cal_download;   /* send QMI 0x27 cal download once a mode answer lands */
static int cal_download_done;
static unsigned wifi_cal_report;  /* ask for the cal report before the mode request */
static unsigned wifi_mode_raw;		/* send wlan mode <n> by hand (1 = FTM) */
static unsigned mode_raw_done;
static int calrep_done;
static int msa_done;
static int tail_done;
static int msa_first_done;
static int msa_info_done;
static int mac_done;
static unsigned wifi_pings;  /* empty capability requests sent before the board data */
static int pings_done;
static unsigned wifi_db127;  /* pulse the channel-127 doorbell before every channel doorbell */
static unsigned mhi_rx_slots = MHI_IPCR_RX_SLOTS;	/* wifi_rx_slots, for the ring-size question */
#define MHI_IPCR_TX 0x700000u
#define QRTR_CONTROL_PORT 0xfffffffeu
struct hakiospcie_qrtr_header { uint32_t version, type, source_node, source_port, confirm, size, dest_node, dest_port; };
struct hakiospcie_qrtr_control { uint32_t command, words[4]; };
static struct {
    unsigned command_next, command_code, tx_write, tx_read, rx_write, rx_read;
    unsigned tx_packets, tx_completed, rx_packets, hellos, services;
    uint64_t pending_command;
    uint32_t service_node, service_port, service_instance;
    bool channels, hello_sent, capability_seen, capability_ok;
    unsigned capability_count;
    uint8_t announcement[128];
    unsigned announcement_length;
    unsigned transaction, message, response_result, response_error, memory_count;
    bool response_seen, memory_ready;
    struct { uint32_t size, type, configs; uint64_t address; } memory[16];
} ipcr;
static bool ipcr_transfer_event(unsigned channel, unsigned code, uint64_t pointer, unsigned length);
static void mhi_context_address(vm_offset_t context, unsigned offset, uint64_t address) {
    wr(context + offset, address); wr(context + offset + 4, address >> 32);
}
static void mhi_wake_pulse(void)
{
    if (!wifi_db127) { return; }
    mhi_write_address(mhi.channel_db + 127 * 8, 1);
    mhi_write_address(mhi.channel_db + 127 * 8, 0);
    mhi_write_address(mhi.channel_db + 127 * 8, 1);
}


static void dump_m3(uint64_t at, unsigned size)
{
    if (!wifi_m3dump) { return; }
    vm_offset_t map = ml_io_map_unmappable(at, size, VM_WIMG_IO);
    if (!map) { hakiospcie_tl("QMI probe: the dump at %#llx cannot be mapped\n", at); return; }
    const volatile uint32_t *w = (const volatile uint32_t *)map;
    unsigned non_zero = 0, printable = 0;
    for (unsigned i = 0; i < size / 4; i++) { if (w[i]) { non_zero++; } }
    hakiospcie_tl("QMI probe: the dump at %#llx holds %u non-zero words of %u\n", at, non_zero, size / 4);
    for (unsigned i = 0; i + 4 <= size / 4; i++) {
        const volatile uint8_t *c = (const volatile uint8_t *)(w + i);
        unsigned run = 0, ok = 1;
        for (unsigned j = 0; j < 24; j++) {
            uint8_t ch = c[j];
            if (ch == 0) { break; }
            if (ch < 0x20 || ch > 0x7e) { ok = 0; break; }
            run++;
        }
        if (ok && run >= 8) {
            hakiospcie_tl("QMI probe: the dump says \"%.*s\"\n", (int)run, (const char *)c);
            printable++;
            if (printable >= 24) { return; }
        }
    }
}

static bool ipcr_send_parts(const void *head, unsigned head_length, const void *body,
    unsigned body_length, unsigned length) {
    unsigned next = hakiospcie_mhi_next(ipcr.tx_write, 32);
    if (!ipcr.channels || !length || length > MHI_IPCR_MTU || length < head_length + body_length ||
        next == ipcr.tx_read) {
        hakiospcie_tl("wifi-pcie: send_parts refused: channels %d len %u mtu %u tx_write %u tx_read %u next %u extra %#llx\n",
            ipcr.channels ? 1 : 0, length, (unsigned)MHI_IPCR_MTU, ipcr.tx_write, ipcr.tx_read, next,
            (unsigned long long)mhi_extra_pa(dma_space.extra));
        return false;
    }
    unsigned index = ipcr.tx_write;
    vm_offset_t buffer = dma_space.extra + MHI_IPCR_TX + index * MHI_IPCR_MTU;
    memcpy((void *)buffer, head, head_length);
    if (body_length) { memcpy((void *)(buffer + head_length), body, body_length); }
    if (length > head_length + body_length) {
        memset((void *)(buffer + head_length + body_length), 0, length - head_length - body_length);
    }
    dma_flush(buffer, length);
    volatile struct hakiospcie_mhi_element *tre = (void *)(dma_space.control + 0x3600 + index * 16);
    tre->pointer = WIFI_MHI_IOVA + MHI_IPCR_TX + index * MHI_IPCR_MTU;
    tre->word0 = length; tre->word1 = (2u << 16) | (1u << 9);
    __asm__ volatile("dsb sy" ::: "memory");
    ipcr.tx_write = next; ipcr.tx_packets++;
    uint64_t write = WIFI_MHI_IOVA + 0x3600 + next * 16;
    mhi_context_address(dma_space.control + 20 * 44, 36, write);
    mhi_wake_pulse();
    mhi_write_address(mhi.channel_db + 20 * 8, write);
    return true;
}

static bool ipcr_send(const void *packet, unsigned length) {
    return ipcr_send_parts(packet, length, NULL, 0, length);
}
/*
 * The firmware starts its MAC only after the host has told it that the MSA is
 * ready, and the vendor sends those messages after mission mode is accepted.
 * ath11k never sends them, so do it here, once, when the mission reply lands.
 */
static bool ipcr_qrtr_send(uint32_t type, uint32_t source_port, uint32_t node, uint32_t port, const void *payload, unsigned size);

/* HAKIOS: the calibration data the firmware writes into its second DDR window.
 * The vendor keeps that window at the same address across its power cycle, so
 * its firmware finds its calibration again on the second boot. Copy it aside
 * when the firmware reports CAL DONE and put it back before the second boot. */
static vm_offset_t cal_snapshot;
static unsigned cal_snapshot_state;

static vm_offset_t
radio_pool_kva(void)
{
	unsigned i;

	for (i = 0; i < dma_space.allocation_count; i++) {
		if (radio_pool_iova && dma_space.allocations[i].iova == radio_pool_iova) {
			return dma_space.allocations[i].cached != 0 ?
			    dma_space.allocations[i].cached : dma_space.allocations[i].uncached;
		}
	}
	return 0;
}

static uint32_t
cal_window_hash(const void *base, unsigned size)
{
	const uint8_t *bytes = base;
	uint32_t hash = 2166136261u;

	for (unsigned i = 0; i < size; i++) {
		hash ^= bytes[i];
		hash *= 16777619u;
	}
	return hash;
}

static void
cal_snapshot_take(void)
{
	if (cal_snapshot_state || !wifi_cal_restore || !radio_pool_memory ||
	    radio_pool_size < (unsigned)(8388608 + 3801088)) {
		return;
	}
	if (kmem_alloc(kernel_map, &cal_snapshot, 3801088, KMA_KOBJECT | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		hakiospcie_tl("QMI probe: the calibration window could not be copied aside\n");
		cal_snapshot_state = 2;
		return;
	}
	memcpy((void *)cal_snapshot, (void *)(radio_pool_memory + 8388608), 3801088);
	cal_snapshot_state = 1;
	hakiospcie_tl("QMI probe: the calibration window is copied aside (3801088 bytes, hash %#x)\n",
	    cal_window_hash((void *)cal_snapshot, 3801088));
}

bool
hakios_qmi_cal_restore(void)
{
	if (cal_snapshot_state != 1 || !radio_pool_memory ||
	    radio_pool_size < (unsigned)(8388608 + 3801088)) {
		return false;
	}
	memcpy((void *)(radio_pool_memory + 8388608), (void *)cal_snapshot, 3801088);
	__asm__ volatile("dsb sy" ::: "memory");
	cal_snapshot_state = 2;
	hakiospcie_tl("QMI probe: the calibration window is put back before the second firmware boot (hash %#x)\n",
	    cal_window_hash((void *)(radio_pool_memory + 8388608), 3801088));
	return true;
}

void
hakiospcie_qmi_after_response(const uint8_t *qmi, unsigned length, unsigned node, unsigned port)
{
	static const uint8_t ready[11] = { 0x00, 0x51, 0x00, 0x2e, 0x00, 0x04, 0x00,
		0x01, 0x01, 0x00, 0x01 };
	static const uint8_t info[25] = { 0x00, 0x52, 0x00, 0x2d, 0x00, 0x12, 0x00,
		0x01, 0x08, 0x00, 0x04, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
		0x10, 0x04, 0x00, 0xff, 0xff, 0xff, 0x7f };

	if ((wifi_qdss & 8u) && length >= 7 && qmi[0] == 2 && qmi[3] == 0x22) {
		qmi_athdiag_read(node, port, 0, 3, 1024);
	}

	if ((wifi_qdss & 4u) && !qdss_asked && length >= 7 && qmi[0] == 2 && qmi[3] == 0x22) {
		hakiospcie_tl("QMI probe: the mode request is answered, so QDSS is armed now\n");
		qmi_qdss_ask(node, port);
	}

	if ((wifi_qdss & 2u) && !qdss_asked && length >= 7) {
		hakiospcie_tl("QMI probe: an answer came from node %u port %u, so QDSS is armed there\n",
		    node, port);
		qmi_qdss_ask(node, port);
	}

	if (length >= 7 && qmi[0] == 4 && qmi[3] == 0x21) {
		qmi_fw_ready_frames++;
		hakiospcie_tl("QMI probe: the firmware is ready (%u so far)\n",
		    qmi_fw_ready_frames);
	}

	if (length >= 7 && qmi[0] == 4 && qmi[3] == 0x3e) {
		cal_snapshot_take();
		qmi_cal_done_frames++;
		hakiospcie_tl("QMI probe: the firmware reports CAL DONE (%u so far)\n",
		    qmi_cal_done_frames);
	}

	if (wifi_mac_cal && !mac_cal_done && length >= 7 && qmi[0] == 2 &&
	    qmi[3] == 0x22 && port != 0) {
		static const uint8_t mac[16] = { 0x00, 0x40, 0x00, 0x33, 0x00, 0x09, 0x00,
			0x10, 0x06, 0x00, 0x8c, 0xaa, 0xce, 0xb0, 0x93, 0x1c };
		mac_cal_done = 1;
		hakios_qmi_step(32, 1);
		if (ipcr.channels &&
		    ipcr_qrtr_send(1, last_qmi_port ? last_qmi_port : 0x4000, node, port,
			mac, sizeof(mac))) {
			hakiospcie_tl("QMI probe: the mac address request went out right after the calibration answer\n");
		} else {
			hakiospcie_tl("QMI probe: the mac address request did not leave\n");
		}
	}
	if (wifi_msa_try && length >= 7 && qmi[0] == 2 && qmi[3] == 0x34 && !msa_try_done) {
		static const uint8_t msa_info[25] = {
			0x00, 0x19, 0x00, 0x2d, 0x00, 0x12, 0x00,
			0x01, 0x08, 0x00, 0x00, 0x00, 0x71, 0x8e, 0x00, 0x00, 0x00, 0x00,
			0x02, 0x04, 0x00, 0x00, 0x00, 0x10, 0x00 };
		msa_try_done = 1;
		hakios_qmi_step(20, 1);
		if (ipcr.channels && port != 0 &&
		    ipcr_qrtr_send(1, last_qmi_port ? last_qmi_port : 0x4000, node, port,
			msa_info, sizeof(msa_info))) {
			hakiospcie_tl("QMI probe: the MSA info request (0x2d, addr %#x size %#x) went out\n",
			    0x8e710000u, 0x100000u);
		}
	}
	if (wifi_msa_try && length >= 7 && qmi[0] == 2 && qmi[3] == 0x2d) {
		unsigned at;
		hakiospcie_tl("QMI probe: MSA info answered: result %u error %u in %u bytes\n",
		    length > 10 ? qmi[10] : 0xffu, length > 12 ? qmi[12] : 0xffu, length);
		hakios_qmi_step(21,
		    (length > 12 ? (int)qmi[12] : 0xff) * 10 + (length > 10 ? (int)qmi[10] : 0xff));
		for (at = 0; at + 16 <= length && at < 48; at += 16) {
			hakiospcie_tl("QMI probe:   %02x %02x %02x %02x %02x %02x %02x %02x  %02x %02x %02x %02x %02x %02x %02x %02x\n",
			    qmi[at], qmi[at + 1], qmi[at + 2], qmi[at + 3],
			    qmi[at + 4], qmi[at + 5], qmi[at + 6], qmi[at + 7],
			    qmi[at + 8], qmi[at + 9], qmi[at + 10], qmi[at + 11],
			    qmi[at + 12], qmi[at + 13], qmi[at + 14], qmi[at + 15]);
		}
		if (!msa_try_sent && length > 10 && qmi[10] == 0 && ipcr.channels && port != 0) {
			msa_try_sent = 1;
			hakios_qmi_step(22, 1);
			if (ipcr_qrtr_send(1, last_qmi_port ? last_qmi_port : 0x4000, node, port,
			    ready, sizeof(ready))) {
				hakiospcie_tl("QMI probe: the MSA ready request (0x2e) went out\n");
			}
		}
	}
	if (wifi_msa_try && length >= 7 && (qmi[0] == 2 || qmi[0] == 4) &&
	    (qmi[3] == 0x2e || qmi[3] == 0x2b)) {
		hakios_qmi_step(qmi[3] == 0x2e ? 23 : 19,
		    (qmi[0] == 2 && length > 12 ? (int)qmi[12] : 0) * 100 +
		    (qmi[0] == 2 && length > 10 ? (int)qmi[10] : 200) * 10 + (qmi[0] == 4 ? 1 : 0));
		hakiospcie_tl("QMI probe: MSA %s type %u result %u error %u\n",
		    qmi[3] == 0x2e ? "ready answer" : "READY indication", qmi[0],
		    length > 10 ? qmi[10] : 0xffu, length > 12 ? qmi[12] : 0xffu);
	}
	if (wifi_cal_download) {
		hakiospcie_tl("QMI probe: cal triage len %u type %u id %#x port %#x node %#x done %d\n",
		    length, length > 0 ? qmi[0] : 0u,
		    length >= 5 ? (unsigned)(qmi[3] | (qmi[4] << 8)) : 0u,
		    port, node, cal_download_done);
	}
	if (wifi_cal_download && !cal_download_done && length >= 7 && qmi[0] == 2 && qmi[3] == 0x22) {
		/* the IDL's own TLV ids: 01 valid, 10 file_id, 11 total_size,
		 * 12 seg_id, 13 data (u16 count + bytes), 14 end */
		static const uint8_t cal[41] = {
			0x00, 0x01, 0x00, 0x27, 0x00, 0x22, 0x00,
			0x01, 0x01, 0x00, 0x01,
			0x10, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00,
			0x11, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00,
			0x12, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00,
			0x13, 0x02, 0x00, 0x00, 0x00,
			0x14, 0x01, 0x00, 0x01 };
		if (ipcr.channels && port && ipcr_qrtr_send(1, last_qmi_port ? last_qmi_port : 0x4000,
		    node, port, cal, sizeof(cal))) {
			cal_download_done = 1;
			hakiospcie_tl("QMI probe: the calibration download (%u bytes) went out after the mode answer\n",
			    (unsigned)sizeof(cal));
		}
	}
	if (!wifi_msa_post || msa_post_done) { return; }
	if (length < 7 || qmi[0] != 2 || qmi[3] != 0x22) { return; }
	msa_post_done = 1;
	if (!ipcr.channels || !port) { return; }
	if (!ipcr_qrtr_send(1, last_qmi_port ? last_qmi_port : 0x4000, node, port,
	    ready, sizeof(ready))) {
		hakiospcie_tl("QMI probe: the MSA ready after the mission answer did not leave\n");
		return;
	}
	hakiospcie_tl("QMI probe: the MSA ready went out after the mission answer\n");
	delay(20000);
	if (ipcr_qrtr_send(1, last_qmi_port ? last_qmi_port : 0x4000, node, port,
	    info, sizeof(info))) {
		hakiospcie_tl("QMI probe: the MSA info went out after the mission answer\n");
	}
}
static bool ipcr_qrtr_send(uint32_t type, uint32_t source_port, uint32_t node, uint32_t port,
    const void *payload, unsigned size) {
    struct hakiospcie_qrtr_header header = {1, type, 1, source_port, 0, size, node, port};
    unsigned length = sizeof(header) + ((size + 3) & ~3u);
    if (!size || length > MHI_IPCR_MTU) { return false; }
    /* the firmware download sends thousands of bytes at once: no stack copy, no 256 byte cap */
    return ipcr_send_parts(&header, sizeof(header), payload, size, length);
}
/*
 * ath11k only tells the firmware where to put a crash dump after the memory
 * reply has been answered (ATH11K_QMI_EVENT_FW_MEM_READY), which never happens
 * here.  Say it before the reply instead, so a firmware that dies on the reply
 * still has somewhere to write its last words: QMI_WLANFW_M3_INFO_REQ_V01
 * (0x3C), TLV 1 the address (u64), TLV 2 the size (u32).
 */
/*
 * When the firmware gives up it is supposed to write its last words into the
 * area the host announced in the M3 message. That memory is the radio pool, so
 * read it back and print the printable runs: the image itself holds few strings,
 * a crash record stands out.
 */
/*
 * The firmware's crash record: after it gives up (EE 3) the BHI block still
 * accepts an image request, and what it writes into that buffer is the RAM dump
 * that holds the assert text. Try it, then print what came back as text.
 */
static void
scan_buffer_text(const uint8_t *base, unsigned limit, const char *what)
{
	unsigned printed = 0;

	for (unsigned i = 0; i + 8 < limit && printed < 60; ) {
		unsigned n = 0;
		while (i + n < limit && n < 96) {
			uint8_t c = base[i + n];
			if (c < 0x20 || c > 0x7e) { break; }
			n++;
		}
		if (n >= 8) {
			char line[97];
			memcpy(line, base + i, n); line[n] = 0;
			hakiospcie_tl("QMI probe: %s text %#x: %s\n", what, i, line);
			printed++;
			i += n;
		} else {
			i++;
		}
	}
	hakiospcie_tl("QMI probe: %s: %u lines of text\n", what, printed);
}

static void
dump_buffer_words(const uint8_t *base, unsigned offset, unsigned words, const char *what)
{
	const uint32_t *w = (const uint32_t *)base;
	for (unsigned row = 0; row < words; row += 8) {
		hakiospcie_tl("QMI probe: %s %#x: %08x %08x %08x %08x %08x %08x %08x %08x\n",
			what, offset + row * 4,
			w[(offset >> 2) + row], w[(offset >> 2) + row + 1],
			w[(offset >> 2) + row + 2], w[(offset >> 2) + row + 3],
			w[(offset >> 2) + row + 4], w[(offset >> 2) + row + 5],
			w[(offset >> 2) + row + 6], w[(offset >> 2) + row + 7]);
	}
}

static void
dump_buffer_compact(const uint8_t *base, unsigned offset, unsigned words, const char *what)
{
	const uint32_t *w = (const uint32_t *)base;
	for (unsigned row = 0; row < words; row += 16) {
		hakiospcie_tl("QMI probe: %s %#x: %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x\n",
			what, offset + row * 4,
			w[(offset >> 2) + row], w[(offset >> 2) + row + 1],
			w[(offset >> 2) + row + 2], w[(offset >> 2) + row + 3],
			w[(offset >> 2) + row + 4], w[(offset >> 2) + row + 5],
			w[(offset >> 2) + row + 6], w[(offset >> 2) + row + 7],
			w[(offset >> 2) + row + 8], w[(offset >> 2) + row + 9],
			w[(offset >> 2) + row + 10], w[(offset >> 2) + row + 11],
			w[(offset >> 2) + row + 12], w[(offset >> 2) + row + 13],
			w[(offset >> 2) + row + 14], w[(offset >> 2) + row + 15]);
	}
}

static void
scan_rddm_keywords(const uint8_t *base, unsigned limit, unsigned vector)
{
	static const char *const runtime_needles[] = {
		"Thread create", "Err:", "wdog or kernel", "mission mode"
	};
	static const char *const fault_needles[] = { "wdog or kernel" };
	const char *const *needles;
	unsigned needle_count;

	if (vector == 0) {
		needles = runtime_needles;
		needle_count = sizeof(runtime_needles) / sizeof(runtime_needles[0]);
	} else if (vector + 1 == WIFI_RDDM_VECTORS) {
		needles = fault_needles;
		needle_count = sizeof(fault_needles) / sizeof(fault_needles[0]);
	} else {
		return;
	}
	for (unsigned n = 0; n < needle_count; n++) {
		unsigned length = 0, found = 0;
		const char *needle = needles[n];
		while (needle[length]) { length++; }
		for (unsigned i = 0; i + length <= limit && found < 6; i++) {
			if (memcmp(base + i, needle, length)) { continue; }
			unsigned start = (i > 0x60 ? i - 0x60 : 0) & ~31u;
			unsigned end = (i + length + 0x80 + 31) & ~31u;
			if (end > limit) { end = limit; }
			unsigned words = (end - start) >> 2;
			hakiospcie_tl("QMI probe: RDDM vector %u keyword '%s' at %#x\n", vector, needle, i);
			dump_buffer_words(base, start, words, "RDDM context");
			found++;
			i += length;
		}
	}
	if (vector + 1 == WIFI_RDDM_VECTORS) {
		unsigned printed = 0;
		for (unsigned i = 0; i + 4 <= limit && printed < 128; i += 4) {
			uint32_t value = *(const uint32_t *)(base + i);
			if (value >= 0x1400000u && value < 0x1900000u) {
				hakiospcie_tl("QMI probe: RDDM vector %u code-word %#x: %#x\n", vector, i, value);
				printed++;
			}
		}
	}
}

int
hakiospcie_wifi_rddm_dump(void)
{
	unsigned want = 2u << 20;

	if (!wifi_rddm || !dma_space.owned || !bar) { return -1; }
	if ((rd(bar, 0x128) & 0x3fu) != 3u) {
		hakiospcie_tl("QMI probe: no dump: the execution environment is %#x, not the error state\n", rd(bar, 0x128));
		return -2;
	}
	if (rddm_vec_ready) {
		unsigned total = 0, nonzero_total = 0;
		hakiospcie_tl("QMI probe: starting RDDM through the published RX vectors (BHI %#x %#x %#x)\n",
		    rd(bar, 0x12c), rd(bar, 0x100), rd(bar, 0x118));
		wr(bar + 0x12c, 0);
		wr(bar + 0x100, rd(bar, 0x100) | 2u);
		wr(bar + 0x118, 1);
		for (unsigned i = 0; i < 300; i++) {
			if (!(rd(bar, 0x100) & 2u)) { break; }
			pause_us(10000);
		}
		hakiospcie_tl("QMI probe: RDDM vector request returned: BHI %#x %#x %#x EE %#x\n",
		    rd(bar, 0x12c), rd(bar, 0x100), rd(bar, 0x118), rd(bar, 0x128));
		for (unsigned i = 0; i < rddm_vec_count; i++) {
			unsigned size = i + 1 == WIFI_RDDM_VECTORS ? WIFI_RDDM_LAST_SIZE :
				WIFI_RDDM_SEGMENT_SIZE;
			const uint32_t *w = (const uint32_t *)rddm_vec_memory[i];
			unsigned nonzero = 0;
			dma_flush(rddm_vec_memory[i], size);
			for (unsigned word = 0; word < size / 4; word++) {
				if (w[word]) { nonzero++; }
			}
			total += size; nonzero_total += nonzero;
			hakiospcie_tl("QMI probe: RDDM vector %u at %#llx size %#x: head %08x %08x %08x %08x %08x %08x %08x %08x\n",
				i, (unsigned long long)rddm_vec_iova[i], size,
				w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
			hakiospcie_tl("QMI probe: RDDM vector %u: tail %08x %08x %08x %08x, nonzero %u/%u, hash %#x\n",
				i, w[(size >> 2) - 1], w[(size >> 2) - 2], w[(size >> 2) - 3],
				w[(size >> 2) - 4], nonzero, size / 4,
				cal_window_hash((const void *)rddm_vec_memory[i], size));
			if (i == 0 || i + 1 == WIFI_RDDM_VECTORS) {
				dump_buffer_words((const uint8_t *)rddm_vec_memory[i], 0, 32, "RDDM head");
				if (i == 0) {
					dump_buffer_words((const uint8_t *)rddm_vec_memory[i], 0, 128, "RDDM metadata");
				}
				if (!wifi_rddm_etb) {
					scan_buffer_text((const uint8_t *)rddm_vec_memory[i], size, "RDDM vector");
					scan_rddm_keywords((const uint8_t *)rddm_vec_memory[i], size, i);
				}
			}
			if (i == 0) {
				dump_buffer_words((const uint8_t *)rddm_vec_memory[i], 0x1b000, 256, "RDDM assert log");
			}
			if (i == 6) {
				dump_buffer_words((const uint8_t *)rddm_vec_memory[i], 0x16a00, 256, "RDDM assert stack");
			}
			if (i == 5) {
				dump_buffer_words((const uint8_t *)rddm_vec_memory[i], 0x48000, 384, "RDDM memory map");
			}
			if (i == 7 && wifi_rddm_etb) {
				hakiospcie_tl("QMI probe: RDDM ETB_WCSS valid dump begins at vector offset %#x length %#x\n", 0x41c0, 0x1c00);
				dump_buffer_compact((const uint8_t *)rddm_vec_memory[i], 0x41c0, 0x1c00 / 4, "RDDM ETB");
				hakiospcie_tl("QMI probe: RDDM ETB_WCSS valid dump complete\n");
			}
		}
		hakiospcie_tl("QMI probe: RDDM RX capture: %u bytes, %u nonzero words\n", total, nonzero_total);
		return 0;
	}
	if (!rddm_memory && !dma_allocate(want, true, &rddm_memory, &rddm_iova)) {
		hakiospcie_tl("QMI probe: no memory for the crash record\n");
		return -3;
	}
	rddm_size = want;
	memset((void *)rddm_memory, 0, want);
	dma_flush(rddm_memory, want);
	hakiospcie_tl("QMI probe: asking for the crash record at %#llx, %u bytes (BHI %#x %#x %#x)\n",
	    rddm_iova, want, rd(bar, 0x12c), rd(bar, 0x100), rd(bar, 0x118));
	wr(bar + 0x12c, 0);
	wr(bar + 0x10c, rddm_iova >> 32);
	wr(bar + 0x108, rddm_iova);
	wr(bar + 0x110, want);
	/* BHICR bit 1 is the RDDM session bit in the MHI boot interface. */
	wr(bar + 0x100, rd(bar, 0x100) | 2u);
	wr(bar + 0x118, 1);
	for (unsigned i = 0; i < 300; i++) {
		if (!(rd(bar, 0x100) & 2u)) { break; }
		pause_us(10000);
	}
	hakiospcie_tl("QMI probe: after the request: BHI %#x %#x %#x EE %#x\n",
	    rd(bar, 0x12c), rd(bar, 0x100), rd(bar, 0x118), rd(bar, 0x128));
	{
		const uint32_t *w = (const uint32_t *)rddm_memory;
		hakiospcie_tl("QMI probe: crash record head: %08x %08x %08x %08x %08x %08x %08x %08x\n",
		    w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
		hakiospcie_tl("QMI probe: crash record tail: %08x %08x %08x %08x\n",
		    w[(want >> 2) - 1], w[(want >> 2) - 2], w[(want >> 2) - 3], w[(want >> 2) - 4]);
	}
	scan_buffer_text((const uint8_t *)rddm_memory, want, "crash record");
	return 0;
}
static void
scan_pool_text(const char *why)
{
	const uint8_t *base = (const uint8_t *)radio_pool_memory;
	unsigned limit = wifi_scan_kb << 10, printed = 0;

	if (!base || !radio_pool_size) { return; }
	if (limit > radio_pool_size) { limit = radio_pool_size; }
	hakiospcie_tl("QMI probe: reading the radio's first %u KB after %s\n", limit >> 10, why);
	for (unsigned i = 0; i + 4 < limit && printed < 40; ) {
		unsigned n = 0;
		while (i + n < limit && n < 96) {
			uint8_t c = base[i + n];
			if (c < 0x20 || c > 0x7e) { break; }
			n++;
		}
		if (n >= 8) {
			char line[97];
			memcpy(line, base + i, n); line[n] = 0;
			hakiospcie_tl("QMI probe: radio text %#x: %s\n", i, line);
			printed++;
			i += n;
		} else {
			i++;
		}
	}
	hakiospcie_tl("QMI probe: %u lines of text in that window\n", printed);
}
static vm_offset_t wifi_m3_memory;
static uint64_t wifi_m3_address;
static unsigned wifi_m3_size;
static unsigned wifi_m3_transaction;
static void wifi_m3_tell(void) {
    uint8_t request[7 + 18] = {0};
    unsigned transaction;

    if (!wifi_m3 || wifi_m3_address) { return; }
    if (!dma_allocate(wifi_m3 << 10, true, &wifi_m3_memory, &wifi_m3_address)) {
        hakiospcie_tl("QMI probe: no dump area for the radio (%u KB)\n", wifi_m3);
        return;
    }
    wifi_m3_size = wifi_m3 << 10;
    transaction = ++wifi_m3_transaction + 0x800;
    request[1] = transaction; request[2] = transaction >> 8;
    request[3] = 0x3c; request[4] = 0;
    request[5] = 18; request[6] = 0;
    request[7] = 1; request[8] = 8; request[9] = 0;
    memcpy(request + 10, &wifi_m3_address, 8);
    request[18] = 2; request[19] = 4; request[20] = 0;
    memcpy(request + 21, &wifi_m3_size, 4);
    if (!ipcr_qrtr_send(1, 0x4000, ipcr.service_node, ipcr.service_port, request, sizeof(request))) {
        hakiospcie_tl("QMI probe: the dump area could not be announced\n");
        return;
    }
    hakiospcie_tl("QMI probe: told the radio its dump area is %#llx, %u bytes\n",
        wifi_m3_address, wifi_m3_size);
}
/*
 * The memory request has to be understood here, not further down: once ath11k is running
 * every packet goes straight to driver_receive() and never reaches the TLV walk in
 * ipcr_receive(), so ipcr.memory[] stayed empty and the reply was built from ath11k's
 * one-byte-off decode of the request.
 */
void
hakiospcie_note_memory_request(const uint8_t *data, unsigned size)
{
    unsigned at = 0, found = 0;

    if (ipcr.memory_count || size < 22) { return; }

    /* Do not guess the QRTR framing: look for the QMI indication itself. Its size field
     * must agree with the bytes that follow, which is what makes the match safe. */
    for (unsigned i = 0; i + 7 <= size; i++) {
        if (data[i] != 4 || data[i + 3] != 0x35 || data[i + 4] != 0) { continue; }
        if ((unsigned)(data[i + 5] | (data[i + 6] << 8)) == size - i - 7) { at = i; found = 1; break; }
    }
    if (!found) {
        return;
    }

    const uint8_t *qmi = data + at;
    unsigned end_all = size - at, pos = 7;
    hakiospcie_tl("QMI probe: 0x35 found at %u, %u bytes of body\n", at, end_all - 7);
    for (unsigned o = 0; o < end_all && o < 40; o += 8) {
        hakiospcie_tl("QMI probe: 0x35 %02u: %02x %02x %02x %02x %02x %02x %02x %02x\n",
            o, o + 0 < end_all ? qmi[o + 0] : 0, o + 1 < end_all ? qmi[o + 1] : 0,
            o + 2 < end_all ? qmi[o + 2] : 0, o + 3 < end_all ? qmi[o + 3] : 0,
            o + 4 < end_all ? qmi[o + 4] : 0, o + 5 < end_all ? qmi[o + 5] : 0,
            o + 6 < end_all ? qmi[o + 6] : 0, o + 7 < end_all ? qmi[o + 7] : 0);
    }
    while (pos + 3 <= end_all) {
        unsigned type = qmi[pos], length = qmi[pos + 1] | (qmi[pos + 2] << 8); pos += 3;
        if (length > end_all - pos) { hakiospcie_tl("QMI probe: 0x35 tlv overruns\n"); return; }
        if (type == 1 && length && qmi[pos] && qmi[pos] <= 16) {
            unsigned count = qmi[pos], at2 = pos + 1, end = pos + length;
            for (unsigned i = 0; i < count; i++) {
                if (end - at2 < 9) { return; }
                memcpy(&ipcr.memory[i].size, qmi + at2, 4);
                memcpy(&ipcr.memory[i].type, qmi + at2 + 4, 4);
                unsigned configs = qmi[at2 + 8]; at2 += 9;
                if (configs > 2 || configs * 13 > end - at2) { return; }
                ipcr.memory[i].configs = configs; at2 += configs * 13;
                hakiospcie_tl("QMI probe: the radio asks for type %u, %u bytes, %u configs\n",
                    ipcr.memory[i].type, ipcr.memory[i].size, configs);
            }
            if (at2 != end) { return; }
            ipcr.memory_count = count;
            hakiospcie_tl("QMI probe: the request is understood, %u segments\n", count);
            wifi_m3_tell();
        }
        pos += length;
    }
}

/* A QRTR control packet is cmd + a union; RESUME_TX uses the 12-byte client form
 * (cmd, node, port).  The radio is node 7 port 1, so that is the square we grant. */
/* The firmware's flow-control entry is keyed on the destination square of its data
 * packets (node << 32 | port), so the RESUME_TX must echo that square back.  The packet
 * is the kernel's 20-byte qrtr_ctrl_pkt: cmd, then client.node, client.port, padding. */
static void qrtr_grant_for(const uint8_t *data, unsigned size)
{
	struct __attribute__((packed)) { uint32_t cmd; uint32_t node; uint32_t port; uint32_t pad[2]; } pkt;
	const uint32_t *words = (const uint32_t *)data;
	if (!wifi_grant || size < 32) { return; }
	pkt.cmd = 7;
	pkt.node = words[6];
	pkt.port = words[7];
	pkt.pad[0] = 0;
	pkt.pad[1] = 0;
	if (!ipcr_qrtr_send(7, QRTR_CONTROL_PORT, 7, QRTR_CONTROL_PORT, &pkt, sizeof(pkt))) {
		hakiospcie_tl("QMI probe: the resume for %u:%#x did not leave\n", pkt.node, pkt.port);
	} else if (wifi_grant > 1) {
		hakiospcie_tl("QMI probe: granted %u:%#x\n", pkt.node, pkt.port);
	}
}

static bool ipcr_receive(const uint8_t *data, unsigned size) {
	if (wifi_grant) { qrtr_grant_for(data, size); }
    hakiospcie_note_memory_request(data, size);
    if (driver_runtime.enabled) {
        ipcr.rx_packets++;
        if (ipcr.rx_packets <= 40) {
            static const char hex[] = "0123456789abcdef";
            char line[3 * 32 + 1];
            unsigned shown = size < 32 ? size : 32;
            unsigned n = 0;
            for (unsigned i = 0; i < shown; i++) {
                line[n++] = hex[(data[i] >> 4) & 0xf];
                line[n++] = hex[data[i] & 0xf];
                line[n++] = ' ';
            }
            line[n] = '\0';
            hakiospcie_tl("wifi-pcie: runtime inbound %u bytes (packet %u): %s\n", size, ipcr.rx_packets, line);
        }
        return driver_receive(data, size);
    }
    struct hakiospcie_qrtr_header header = {0};
    unsigned offset;
    if (size >= sizeof(header) && data[0] == 1) {
        memcpy(&header, data, sizeof(header)); offset = sizeof(header);
    } else if (size >= 16 && data[0] == 3) {
        header.type = data[1]; header.confirm = data[2] & 1;
        memcpy(&header.size, data + 4, 4);
        header.source_node = data[8] | (data[9] << 8); header.source_port = data[10] | (data[11] << 8);
        header.dest_node = data[12] | (data[13] << 8); header.dest_port = data[14] | (data[15] << 8);
        if (header.source_port == 0xfffe) { header.source_port = QRTR_CONTROL_PORT; }
        if (header.dest_port == 0xfffe) { header.dest_port = QRTR_CONTROL_PORT; }
        offset = 16 + data[3];
    } else { hakiospcie_tl("wifi-pcie: IPCR packet has unsupported QRTR version/length\n"); return false; }
    if (offset > size || !header.size || header.size > size - offset) { return false; }
    ipcr.rx_packets++;
    if (ipcr.rx_packets <= 40) {
        hakiospcie_tl("wifi-pcie: QRTR packet type %u payload %u bytes from node %u port %#x to node %u port %#x\n",
            header.type, header.size, header.source_node, header.source_port,
            header.dest_node, header.dest_port);
    }
    if (wifi_qrtr_resume && header.type == 1 && header.dest_port != QRTR_CONTROL_PORT) {
        struct hakiospcie_qrtr_control grant = {7, {header.source_node, header.source_port, 0, 0}};
        hakiospcie_tl("QMI probe: granting the radio a qrtr credit for frame %u\n", ipcr.rx_packets);
        if (!ipcr_qrtr_send(7, header.dest_port, header.source_node, header.source_port,
            &grant, sizeof(grant))) { return false; }
    }
    if (header.confirm) {
        struct hakiospcie_qrtr_control resume = {7, {header.dest_node, header.dest_port, 0, 0}};
        if (!ipcr_qrtr_send(7, header.dest_port, header.source_node, header.source_port, &resume, sizeof(resume))) { return false; }
    }
    if (header.dest_port == QRTR_CONTROL_PORT && header.size >= 4) {
        struct hakiospcie_qrtr_control control = {0};
        memcpy(&control, data + offset, header.size < sizeof(control) ? header.size : sizeof(control));
        if (control.command == 2) {
            ipcr.hellos++;
            if (!ipcr.hello_sent) {
                struct hakiospcie_qrtr_control hello = {2, {0}};
                if (!ipcr_qrtr_send(2, QRTR_CONTROL_PORT, header.source_node, QRTR_CONTROL_PORT, &hello, sizeof(hello))) { return false; }
                ipcr.hello_sent = true;
            }
        } else if (control.command == 4 && header.size >= sizeof(control)) {
            ipcr.services++;
            hakiospcie_tl("wifi-pcie: QRTR service %#x version %u instance %u announced at node %u port %#x\n",
                control.words[0], control.words[1] & 255, control.words[1] >> 8,
                control.words[2], control.words[3]);
            if (control.words[0] == 0x45 && (control.words[1] & 255) == 1) {
                ipcr.service_node = control.words[2]; ipcr.service_port = control.words[3];
                ipcr.service_instance = control.words[1] >> 8;
                if (size <= sizeof(ipcr.announcement)) {
                    memcpy(ipcr.announcement, data, size); ipcr.announcement_length = size;
                }
            }
        }
    } else if (header.type == 1) {
        /* The radio re-announces its ports on every boot; follow the address its
         * answers actually come from instead of dropping the frame. */
        if (header.source_node != ipcr.service_node || header.source_port != ipcr.service_port) {
            hakiospcie_tl("wifi-pcie: QMI reply from node %u port %#x (adopted; was node %u port %#x)\n",
                header.source_node, header.source_port, ipcr.service_node, ipcr.service_port);
            ipcr.service_node = header.source_node;
            ipcr.service_port = header.source_port;
        }
        const uint8_t *qmi = data + offset;
        if (header.size < 7) { return false; }
        unsigned transaction = qmi[1] | (qmi[2] << 8), message = qmi[3] | (qmi[4] << 8);
        unsigned payload = qmi[5] | (qmi[6] << 8);
        if (payload != header.size - 7) { return false; }
        hakiospcie_tl("wifi-pcie: QMI packet type %u transaction %u message %#x payload %u bytes\n", qmi[0], transaction, message, payload);
        if (qmi[0] == 2 && transaction == ipcr.transaction && message == ipcr.message) {
            unsigned at = 7;
            while (at + 3 <= header.size) {
                unsigned type = qmi[at], length = qmi[at + 1] | (qmi[at + 2] << 8); at += 3;
                if (length > header.size - at) { return false; }
                if (type == 2 && length == 4) {
                    unsigned result = qmi[at] | (qmi[at + 1] << 8), error = qmi[at + 2] | (qmi[at + 3] << 8);
                    ipcr.response_seen = true; ipcr.response_result = result; ipcr.response_error = error;
                    hakiospcie_tl("wifi-pcie: WLFW response message %#x result %u error %u\n", message, result, error);
                    if (message == 0x24) {
                        ipcr.capability_seen = true; ipcr.capability_ok = result == 0 && error == 0;
                        ipcr.capability_count++;
                        hakiospcie_tl("wifi-pcie: WLFW capability response result %u error %u\n", result, error);
                    }
                }
                at += length;
            }
            if (at != header.size) { return false; }
        } else if (qmi[0] == 4 && message == 0x35) {
            unsigned at = 7;
            hakiospcie_tl("QMI probe: 0x35 in, %u bytes: %02x %02x %02x %02x %02x %02x %02x %02x\n",
                header.size, qmi[0], qmi[1], qmi[2], qmi[3], qmi[4], qmi[5], qmi[6], qmi[7]);
            while (at + 3 <= header.size) {
                unsigned type = qmi[at], length = qmi[at + 1] | (qmi[at + 2] << 8); at += 3;
                hakiospcie_tl("QMI probe: tlv type %u length %u\n", type, length);
                if (length > header.size - at) { hakiospcie_tl("QMI probe: tlv overruns\n"); return false; }
                if (type == 1) {
                    if (!length || !qmi[at] || qmi[at] > 16 || ipcr.memory_count) {
                        hakiospcie_tl("QMI probe: count %u length %u refused\n", qmi[at], length);
                        return false;
                    }
                    unsigned count = qmi[at], pos = at + 1, end = at + length;
                    for (unsigned i = 0; i < count; i++) {
                        if (end - pos < 9) { hakiospcie_tl("QMI probe: segment %u short\n", i); return false; }
                        memcpy(&ipcr.memory[i].size, qmi + pos, 4);
                        memcpy(&ipcr.memory[i].type, qmi + pos + 4, 4);
                        unsigned configs = qmi[pos + 8]; pos += 9;
                        if (configs > 2 || configs * 13 > end - pos) {
                            hakiospcie_tl("QMI probe: segment %u configs %u bad\n", i, configs);
                            return false;
                        }
                        ipcr.memory[i].configs = configs; pos += configs * 13;
                        hakiospcie_tl("wifi-pcie: WLFW memory request %u type %u bytes %u configs %u\n",
                            i, ipcr.memory[i].type, ipcr.memory[i].size, configs);
                    }
                    if (pos != end) { hakiospcie_tl("QMI probe: %u bytes left over\n", end - pos); return false; }
                    ipcr.memory_count = count;
                    hakiospcie_tl("QMI probe: the request is understood, %u segments\n", count);
                }
                at += length;
            }
            if (at != header.size) { hakiospcie_tl("QMI probe: ended at %u of %u\n", at, header.size); return false; }
        } else if (qmi[0] == 4 && message == 0x37) {
            ipcr.memory_ready = true;
            hakiospcie_tl("wifi-pcie: WLFW firmware memory ready indication\n");
        }
    }
    /* The worker that normally routes packets is gone after a cold re-attach;
     * hand the frame to the router here so the QMI session sees it. */
    hakios_qrtr_deliver(data, size);
    return true;
}
static bool ipcr_transfer_event(unsigned channel, unsigned code, uint64_t pointer, unsigned length) {
    if (!ipcr.channels || (channel != 20 && channel != 21)) { return false; }
    unsigned ring_offset = channel == 20 ? 0x3600 : 0x3800;
    uint64_t base = WIFI_MHI_IOVA + ring_offset;
    if (code == 6) {
        unsigned index = channel == 20 ? ipcr.tx_write : ipcr.rx_write;
        mhi_write_address(mhi.channel_db + channel * 8, base + index * 16);
        return true;
    }
    unsigned slots = channel == 20 ? 32u : mhi_rx_slots;
    if ((code != 2 && code != 4) || !hakiospcie_mhi_pointer_valid(pointer, base, slots)) {
        hakiospcie_tl("QMI probe: RX rejected ch %u code %u length %u pointer %#llx\n",
            channel, code, length, (unsigned long long)pointer);
        return false;
    }
    unsigned index = (unsigned)((pointer - base) / 16);
    if (channel == 20) {
        unsigned outstanding = (ipcr.tx_write - ipcr.tx_read) & 31;
        unsigned done = ((index - ipcr.tx_read) & 31) + 1;
        if (!outstanding || done > outstanding) { return false; }
        ipcr.tx_read = hakiospcie_mhi_next(index, 32); ipcr.tx_completed += done;
        return true;
    }
    if (index != ipcr.rx_read || !length || length > MHI_IPCR_RX_MTU) {
        hakiospcie_tl("QMI probe: RX out of order ch %u index %u rx_read %u length %u\n",
            channel, index, ipcr.rx_read, length);
        return false;
    }
    vm_offset_t buffer = dma_space.extra + MHI_IPCR_RX + index * MHI_IPCR_RX_MTU;
    /* RX buffers are never written by the CPU after initial zero/flush. */
    dma_flush(buffer, MHI_IPCR_RX_MTU);
    bool ok = ipcr_receive((const uint8_t *)buffer, length);
    dma_flush(buffer, MHI_IPCR_RX_MTU);
    if (!ok) { return false; }
    if (wifi_credit) {
        uint32_t cnode = ipcr.service_node ? ipcr.service_node : 7u;
        uint32_t cport = ipcr.service_node ? ipcr.service_port : 1u;
        struct hakiospcie_qrtr_control resume = {5, {cnode, cport, 0, 0}};
        if (!ipcr_qrtr_send(5, QRTR_CONTROL_PORT, cnode, QRTR_CONTROL_PORT,
            &resume, sizeof(resume))) {
            hakiospcie_tl("QMI probe: the credit for frame %u did not leave\n", ipcr.rx_packets);
        }
    }
    if (wifi_no_return) {
        hakiospcie_tl("QMI probe: the slot %u is left as the radio left it; nothing is handed back\n", index);
        ipcr.rx_packets++;
        return true;
    }
    /* HAKIOS: rewrite the slot the radio just used before giving it back.  A transfer element the radio
     * has written into does not describe a buffer any more (word 0 holds the bytes it sent, word 1 a
     * completion status), so leaving it as it is slowly drains the ring of usable slots. */
    {
        volatile struct hakiospcie_mhi_element *slot = (void *)(dma_space.control + ring_offset + index * 16);
        slot->pointer = WIFI_MHI_IOVA + MHI_IPCR_RX + index * MHI_IPCR_RX_MTU;
        slot->word0 = MHI_IPCR_RX_MTU;
        slot->word1 = (2u << 16) | (1u << 9);
        dma_flush((vm_offset_t)slot, 16);
        if (ipcr.rx_packets <= 12) {
            hakiospcie_tl("QMI probe: the buffer is handed back: slot %u now %#llx %#x %#x\n",
                index, (unsigned long long)slot->pointer, slot->word0, slot->word1);
        }
    }
    ipcr.rx_read = hakiospcie_mhi_next(ipcr.rx_read, mhi_rx_slots);
    ipcr.rx_write = hakiospcie_mhi_next(ipcr.rx_write, mhi_rx_slots);
    if (ipcr.rx_packets <= 40) {
        /* HAKIOS: the radio goes quiet partway through a download; these are
         * the four numbers that say whether the host gave its buffers back. */
        uint64_t ev = ((uint64_t)rd(dma_space.control + 0x800 + 1 * 44, 32) << 32) |
            rd(dma_space.control + 0x800 + 1 * 44, 28);
        hakiospcie_tl("QMI ring: in %u of %u bytes at index %u; rx read %u write %u; "
            "event read %#llx consumed %u returned %u; rx packets %u\n",
            length, MHI_IPCR_RX_MTU, index, ipcr.rx_read, ipcr.rx_write,
            (unsigned long long)ev, mhi.consumed[1], mhi.returned[1], ipcr.rx_packets);
    }
    uint64_t write = base + ipcr.rx_write * 16;
    mhi_context_address(dma_space.control + 21 * 44, 28, write);
    mhi_wake_pulse();
    mhi_write_address(mhi.channel_db + 21 * 8, write);
    return true;
}

static bool mhi_events(void) {

    if (!mhi_dma_ok()) { return false; }
    for (unsigned n = 0; n < 3; n++) {
        uint64_t base = WIFI_MHI_IOVA + mhi_ring_offset[n];
        unsigned budget = mhi_ring_count[n];
        bool recycled = false;
        while (budget--) {
            __asm__ volatile("dmb oshld" ::: "memory");
            vm_offset_t context = dma_space.control + 0x800 + n * 44;
            uint64_t pointer = ((uint64_t)rd(context, 32) << 32) | rd(context, 28);
            if (!hakiospcie_mhi_pointer_valid(pointer, base, mhi_ring_count[n])) {
                hakiospcie_tl("wifi-pcie: MHI event ring %u invalid read pointer %#llx\n", n, pointer);
                for (unsigned word = 0; word < 11; word++) {
                    hakiospcie_tl("wifi-pcie: MHI context %u word %u = %#x\n", n, word, rd(context, 4 * word));
                }
                vm_offset_t event_base = dma_space.control + mhi_ring_offset[n];
                hakiospcie_tl("wifi-pcie: MHI first event words %#x %#x %#x %#x next %#x %#x %#x %#x\n",
                    rd(event_base, 0), rd(event_base, 4), rd(event_base, 8), rd(event_base, 12),
                    rd(event_base, 16), rd(event_base, 20), rd(event_base, 24), rd(event_base, 28));
                return false;
            }
            if (pointer == base + mhi.consumed[n] * 16) { break; }
            volatile struct hakiospcie_mhi_element *event = (void *)(dma_space.control +
                mhi_ring_offset[n] + mhi.consumed[n] * 16);
            uint32_t word0 = event->word0, word1 = event->word1;
            unsigned type = (word1 >> 16) & 255, value = word0 >> 24;
            if (n == 0) {
                hakiospcie_tl("wifi-pcie: MHI event ring 0 raw word0 %#x word1 %#x at %#llx\n",
                    word0, word1, (unsigned long long)(base + mhi.consumed[n] * 16));
            }
            if (mhi.events < 32) {
                hakiospcie_tl("wifi-pcie: MHI event ring %u type %#x value %u channel %u\n", n, type, value, word1 >> 24);
            }
            mhi.events++;
            if (type == 0x20) {
                if (value == 2) { mhi.m0_seen = true; mhi.m0_events++; }
                else if (value == 0xff) {
                    /* HAKIOS: the radio reports 0xff here right after it is handed its
                     * memory. Nobody made it say that on 15 November, so keep reading
                     * events and log what the entry really held. */
                    hakiospcie_tl("wifi-pcie: MHI event ring %u says 0xff: word0 %#x word1 %#x "
                        "read %#llx consumed %u returned %u; carrying on\n", n, word0, word1,
                        (unsigned long long)(base + mhi.consumed[n] * 16), mhi.consumed[n],
                        mhi.returned[n]);
                }
            } else if (type == 0x40) {
                mhi.ee_events++;
                if (value == 2 || value == 4) { mhi.mission_seen = true; }
                if (value == 3) { return false; } /* crash-dump environment */
            } else if (type == 0x21) {
                if (!ipcr.pending_command || event->pointer != ipcr.pending_command || value != 1) {
                    hakiospcie_tl("wifi-pcie: IPCR command completion mismatch code %u\n", value);
                    return false;
                }
                ipcr.command_code = value;
            } else if (type == 0x22) {
                if (!ipcr_transfer_event(word1 >> 24, value, event->pointer, word0 & 0xffff)) { return false; }
            } else if (type != 0x50) {
                hakiospcie_tl("wifi-pcie: unsupported MHI event type %#x\n", type);
                return false;
            }
            mhi.consumed[n] = hakiospcie_mhi_next(mhi.consumed[n], mhi_ring_count[n]);
            mhi.returned[n] = hakiospcie_mhi_next(mhi.returned[n], mhi_ring_count[n]);
            wr(context + 36, (uint32_t)(base + mhi.returned[n] * 16));
            wr(context + 40, 0);
            recycled = true;
        }
        if (recycled) {
            __asm__ volatile("dsb sy" ::: "memory");
            mhi_write_address(mhi.event_db + n * 8, base + mhi.returned[n] * 16);
        }
    }
    return mhi_dma_ok();
}
/* Give MHI's interrupt writes a valid owned destination even while polling.
 * This is a DMA mailbox, not a GIC interrupt: SMMU protects it like the rings. */
static bool mhi_msi_prepare(void) {
    unsigned next = rd(config, 0x34) & 255;
    for (unsigned count = 0; count < 32 && next; count++) {
        if (next < 0x40 || next > 0xe8 || (next & 3)) { return false; }
        uint32_t cap = rd(config, next);
        if ((cap & 255) != 5) { next = (cap >> 8) & 255; continue; }
        uint32_t control = cap >> 16;
        hakiospcie_tl("wifi-pcie: PCI MSI capability %#x control %#x\n", next, control);
        if ((control & 1) || ((control >> 1) & 7) < 2) { return false; }
        msi_offset = next; msi_old_control = control;
        msi_data_offset = next + ((control & 0x80) ? 12 : 8);
        msi_mask_offset = msi_data_offset + 4;
        msi_old_low = rd(config, next + 4); msi_old_high = (control & 0x80) ? rd(config, next + 8) : 0;
        msi_old_data = rd(config, msi_data_offset) & 0xffff;
        if (control & 0x100) { msi_old_mask = rd(config, msi_mask_offset); }
        msi_saved = true;
        wr(dma_space.control + 0x1800, 0xfeed0000);
        wr(config + next + 4, (uint32_t)(WIFI_MHI_IOVA + 0x1800));
        if (control & 0x80) { wr(config + next + 8, 0); }
        wr16(config + msi_data_offset, 0x100);
        if (control & 0x100) { wr(config + msi_mask_offset, msi_old_mask & ~15u); }
        wr16(config + next + 2, (control & ~0x70u) | 0x21u); /* four messages */
        bool ok = ((rd(config, next) >> 16) & 0x71) == 0x21 &&
            rd(config, next + 4) == WIFI_MHI_IOVA + 0x1800 &&
            (!(control & 0x80) || !rd(config, next + 8));
        hakiospcie_tl("wifi-pcie: PCI MSI owned-mailbox configuration %s; four vectors, CPU IRQ disabled\n", ok ? "verified" : "failed");
        return ok;
    }
    return false;
}

static bool mhi_ready(void) {
    if (!dma_space.control || (rd(bar, 0x38) & 2) || !(rd(bar, 0x48) & 1) ||
        rd(bar, 0x128) != 1) { return false; }
    if (!mhi_msi_prepare()) { return false; }
    mhi.channel_db = rd(bar, 0x18); mhi.event_db = rd(bar, 0x20);
    if (mhi.channel_db < 0x100 || mhi.channel_db > 0x1ff000 || (mhi.channel_db & 7) ||
        mhi.event_db < 0x100 || mhi.event_db > 0x1ff000 || (mhi.event_db & 7)) { return false; }
    hakiospcie_tl("wifi-pcie: MHI control alias physical %#llx cached physical %#llx next %#llx\n",
        kvtophys(dma_space.control), mhi_extra_pa(dma_space.extra), mhi_extra_pa(dma_space.extra + 0x3000));
    volatile struct hakiospcie_mhi_context *channels = (void *)dma_space.control;
    volatile struct hakiospcie_mhi_context *events = (void *)(dma_space.control + 0x800);
    volatile struct hakiospcie_mhi_context *command = (void *)(dma_space.control + 0xc00);
    /* IPCR is channel pair 20/21 in this board's original MHI configuration.
     * Leave all channels disabled until a later explicit START command. */
    channels[20].type = 1; channels[20].index = 1;
    channels[21].type = 2; channels[21].index = 1;
    for (unsigned i = 0; i < 3; i++) {
        uint64_t base = WIFI_MHI_IOVA + mhi_ring_offset[i];
        events[i].type = 1;
        events[i].index = i == 2 ? 0 : i + 1;
        events[i].base = base; events[i].length = mhi_ring_count[i] * 16;
        events[i].read = base; events[i].write = base + (mhi_ring_count[i] - 1) * 16;
        mhi.returned[i] = mhi_ring_count[i] - 1;
        /* a re-attach reuses the arena, so the host-side cursors of the
         * previous session would read zeroed records; start them over */
        mhi.consumed[i] = 0;
    }
    command->base = WIFI_MHI_IOVA + 0x3400; command->length = 32 * 16;
    command->read = command->write = command->base;
    mhi.events = 0; mhi.m0_events = 0; mhi.ee_events = 0;
    __asm__ volatile("dsb sy" ::: "memory");
    for (unsigned n = 0; n < 3; n++) {
        vm_offset_t context = dma_space.control + 0x800 + n * 44;
        hakiospcie_tl("wifi-pcie: MHI context %u before publish cfg/type/index %#x/%#x/%#x base %#x:%#x len %#x:%#x rp %#x:%#x wp %#x:%#x\n",
            n, rd(context, 0), rd(context, 4), rd(context, 8), rd(context, 16), rd(context, 12),
            rd(context, 24), rd(context, 20), rd(context, 32), rd(context, 28), rd(context, 40), rd(context, 36));
        if (rd(context, 12) != WIFI_MHI_IOVA + mhi_ring_offset[n] || rd(context, 16) != 0 ||
            rd(context, 28) != WIFI_MHI_IOVA + mhi_ring_offset[n] || rd(context, 32) != 0) {
            hakiospcie_tl("wifi-pcie: MHI context readback before publish failed\n");
            return false;
        }
    }
    mhi_write_address(mhi.channel_db + 127 * 8, 0);
    mhi_write_address(0x58, WIFI_MHI_IOVA);
    mhi_write_address(0x60, WIFI_MHI_IOVA + 0x800);
    mhi_write_address(0x68, WIFI_MHI_IOVA + 0xc00);
    wr(bar + 0x10, (rd(bar, 0x10) & 0xffff) | (3u << 16));
    /* Match the original board's advertised MHI window. This advertises
     * addresses only: SMMU still maps just our two bounded allocations. */
    mhi_write_address(0x80, 0xa0000000ull);
    mhi_write_address(0x88, 0xb0000000ull);
    mhi_write_address(0x98, 0xa0000000ull);
    mhi_write_address(0xa0, 0xb0000000ull);
    if (wifi_a24) { wr(bar + 0xa24, 0xfd100000u); }
    /* The original board writes the same four window words and one more at
     * 0xa24 (0xfd100000); read every one of them back, because the firmware
     * is the party that trusts them. */
    hakiospcie_tl("wifi-pcie: MHI window readback %#x:%#x %#x:%#x cfg %#x ctrl %#x a24 %#x bhi %#x bhie %#x\n",
        rd(bar, 0x80), rd(bar, 0x88), rd(bar, 0x98), rd(bar, 0xa0),
        rd(bar, 0x10), rd(bar, 0x38), rd(bar, 0xa24), rd(bar, 0x100), rd(bar, 0x224));
    if (rd(bar, 0x58) != WIFI_MHI_IOVA || rd(bar, 0x60) != WIFI_MHI_IOVA + 0x800 ||
        ((rd(bar, 0x10) >> 16) & 0xffff) != 3) { return false; }
    for (unsigned i = 0; i < 3; i++) { mhi_write_address(mhi.event_db + i * 8, events[i].write); }
    hakiospcie_tl("wifi-pcie: MHI contexts published NER 3 CHDB %#x ERDB %#x CFG %#x VER %#x; requesting M0\n", mhi.channel_db, mhi.event_db, rd(bar, 0x10), rd(bar, 8));
    wr(bar + 0x38, 2u << 8);
    mhi_write_address(mhi.channel_db + 127 * 8, 1); /* keep firmware awake */
    bool ready = false;
    for (unsigned i = 0; i < 5000; i++) {
        if (!mhi_events()) { break; }
        uint32_t status = rd(bar, 0x48);
        if ((status & 4) || ((status >> 8) & 255) == 0xff) { break; }
        if (((status >> 8) & 255) == 2 && mhi.m0_seen) { ready = true; break; }
        pause_us(1000);
    }
    hakiospcie_tl("wifi-pcie: MHI ready result status %#x EE %u events %u M0events %u EEevents %u FSR %#x global %#x\n",
        rd(bar, 0x48), rd(bar, 0x128), mhi.events, mhi.m0_events, mhi.ee_events,
        rd(dma_space.cb, 0x58), rd(dma_space.mmio, 0x48));
    hakiospcie_tl("wifi-pcie: MHI MSI mailbox %#x\n", rd(dma_space.control, 0x1800));
    if (!ready || !mhi_dma_ok()) { return false; }
    hakiospcie_tl("wifi-pcie: stage 18 MHI M0 confirmed by device-written event; polling transport ready\n");
    return true;
}
static bool rddm_vec_prepare(void) {
    static const uint32_t sequence = 0x1a2b3c4du;
    unsigned bhie;

    if (!wifi_rddm_vec) { return true; }
    if (rddm_vec_ready) { return true; }
    if (!dma_space.owned || !dma_space.control) { return false; }
    bhie = rd(bar, 0x2c);
    if (bhie < 0x100 || bhie > 0x1fff00 || bhie & 3) { return false; }
    volatile struct hakiospcie_bhie_vector *vectors =
        (void *)(dma_space.control + 0x1400);
    memset((void *)vectors, 0, WIFI_RDDM_VECTORS * sizeof(*vectors));
    uint64_t at = WIFI_RDDM_IOVA;
    for (unsigned i = 0; i < WIFI_RDDM_VECTORS; i++) {
        unsigned size = i + 1 == WIFI_RDDM_VECTORS ? WIFI_RDDM_LAST_SIZE :
            WIFI_RDDM_SEGMENT_SIZE;
        if (!dma_allocate_at(size, true, at, &rddm_vec_memory[i], &rddm_vec_iova[i])) {
            hakiospcie_tl("wifi-pcie: RDDM vector %u could not allocate %#x bytes at %#llx\n",
                i, size, (unsigned long long)at);
            return false;
        }
        memset((void *)rddm_vec_memory[i], 0, size);
        vectors[i].address = rddm_vec_iova[i];
        vectors[i].length = size;
        rddm_vec_count++;
        at += size + PAGE_SIZE;
    }
    __asm__ volatile("dsb sy" ::: "memory");
    mhi_write_address(bhie + 0x60, WIFI_MHI_IOVA + 0x1400);
    wr(bar + bhie + 0x68, WIFI_RDDM_VECTORS * sizeof(*vectors));
    wr(bar + bhie + 0x70, rd(bar, bhie + 0x70) & 0xc0000000u);
    wr(bar + bhie + 0x70, (rd(bar, bhie + 0x70) & 0xc0000000u) | sequence);
    if (rd(bar, bhie + 0x60) != (uint32_t)(WIFI_MHI_IOVA + 0x1400) ||
        rd(bar, bhie + 0x64) != 0 || rd(bar, bhie + 0x68) != 0x90 ||
        (rd(bar, bhie + 0x70) & 0x3fffffffu) != sequence) {
        hakiospcie_tl("wifi-pcie: RDDM vector register readback failed: %#x:%#x %#x %#x\n",
            rd(bar, bhie + 0x64), rd(bar, bhie + 0x60), rd(bar, bhie + 0x68),
            rd(bar, bhie + 0x70));
        return false;
    }
    rddm_vec_ready = true;
    hakiospcie_tl("wifi-pcie: RDDM RX vectors published: table %#llx size %#x, %u buffers, %#x bytes\n",
        (unsigned long long)(WIFI_MHI_IOVA + 0x1400), WIFI_RDDM_VECTORS * 16,
        rddm_vec_count, 8u * WIFI_RDDM_SEGMENT_SIZE + WIFI_RDDM_LAST_SIZE);
    return true;
}

static bool mhi_full_firmware(void) {
    uint64_t size = 0;
    const char *name = wifi_fw[0] ? wifi_fw : "amss.bin";
    const uint8_t *image = hakios_image_file("fw", name, &size, NULL);
    /* mars's own build of the same QCA6490 firmware (see firmware_probe above). */
    uint32_t crc = image ? wifi_crc32(image, size) : 0;
    if (!image || !size || size > (32u << 20) ||
        (!wifi_fw[0] && (size != 5236304 || crc != 0xb4376a2au))) { return false; }
    if (wifi_fw[0]) {
        hakiospcie_tl("wifi-pcie: firmware %s: %llu bytes, crc %#x, identity not checked\n",
            name, (unsigned long long)size, crc);
    }
    unsigned bhie = rd(bar, 0x2c);
    if (bhie < 0x100 || bhie > 0x1fff00 || bhie & 3) { return false; }
    if (!rddm_vec_prepare()) {
        hakiospcie_tl("wifi-pcie: continuing without the RDDM receive vectors\n");
    }
    vm_offset_t copy = dma_space.extra + 0x20000;
    memcpy((void *)copy, image, size);
    if (wifi_crc32((const uint8_t *)copy, size) != crc) { return false; }
    dma_flush(copy, size);
    volatile struct hakiospcie_bhie_vector *vectors = (void *)(dma_space.control + 0x1000);
    unsigned count = 0;
    for (unsigned offset = 0; offset < size; offset += WIFI_DMA_SIZE) {
        vectors[count].address = WIFI_MHI_IOVA + 0x20000 + offset;
        vectors[count].length = size - offset < WIFI_DMA_SIZE ? size - offset : WIFI_DMA_SIZE;
        count++;
    }
    __asm__ volatile("dsb sy" ::: "memory");
    hakiospcie_tl("wifi-pcie: stage 19 BHIE original firmware %u bytes, %u vectors, offset %#x\n", (unsigned)size, count, bhie);
    mhi_write_address(bhie + 0x2c, WIFI_MHI_IOVA + 0x1000);
    wr(bar + bhie + 0x34, count * sizeof(*vectors));
    wr(bar + bhie + 0x3c, (rd(bar, bhie + 0x3c) & 0xc0000000u) | 2);
    bool complete = false;
    for (unsigned i = 0; i < 15000; i++) {
        if (!mhi_events()) { break; }
        uint32_t status = rd(bar, bhie + 0x44), ee = rd(bar, 0x128), state = rd(bar, 0x48);
        if ((status >> 30) == 3 || ee == 3 || (state & 4)) { break; }
        if ((status >> 30) == 2 && (ee == 2 || ee == 4) && mhi.mission_seen) { complete = true; break; }
        pause_us(1000);
    }
    hakiospcie_tl("wifi-pcie: BHIE result status %#x EE %u MHI %#x events %u mission_event %u FSR %#x global %#x\n",
        rd(bar, bhie + 0x44), rd(bar, 0x128), rd(bar, 0x48), mhi.events, mhi.mission_seen,
        rd(dma_space.cb, 0x58), rd(dma_space.mmio, 0x48));
    if (!complete || !mhi_dma_ok()) { return false; }
    hakiospcie_tl("wifi-pcie: stage 19 full firmware running; mission environment confirmed by event; no SMMU fault\n");
    return true;
}
static bool ipcr_stop_command(unsigned channel) {
    unsigned index = ipcr.command_next;
    uint64_t address = WIFI_MHI_IOVA + 0x3400 + index * 16;
    volatile struct hakiospcie_mhi_element *command = (void *)(dma_space.control + 0x3400 + index * 16);
    command->pointer = 0; command->word0 = 0; command->word1 = (channel << 24) | (0x13u << 16);
    ipcr.pending_command = address; ipcr.command_code = 0;
    ipcr.command_next = hakiospcie_mhi_next(index, 32);
    uint64_t write = WIFI_MHI_IOVA + 0x3400 + ipcr.command_next * 16;
    mhi_context_address(dma_space.control + 0xc00, 36, write);
    __asm__ volatile("dsb sy" ::: "memory");
    mhi_write_address(0x70, write);
    for (unsigned i = 0; i < 3000 && !ipcr.command_code; i++) {
        if (!mhi_events()) { return false; }
        pause_us(1000);
    }
    hakiospcie_tl("wifi-pcie: IPCR channel %u STOP completion %u\n", channel, ipcr.command_code);
    ipcr.pending_command = 0;
    return ipcr.command_code == 1;
}
static bool ipcr_start_command(unsigned channel) {
    unsigned index = ipcr.command_next;
    uint64_t address = WIFI_MHI_IOVA + 0x3400 + index * 16;
    volatile struct hakiospcie_mhi_element *command = (void *)(dma_space.control + 0x3400 + index * 16);
    command->pointer = 0; command->word0 = 0; command->word1 = (channel << 24) | (0x12u << 16);
    ipcr.pending_command = address; ipcr.command_code = 0;
    ipcr.command_next = hakiospcie_mhi_next(index, 32);
    uint64_t write = WIFI_MHI_IOVA + 0x3400 + ipcr.command_next * 16;
    mhi_context_address(dma_space.control + 0xc00, 36, write);
    __asm__ volatile("dsb sy" ::: "memory");
    mhi_write_address(0x70, write);
    for (unsigned i = 0; i < 3000 && !ipcr.command_code; i++) {
        if (!mhi_events()) { return false; }
        pause_us(1000);
    }
    hakiospcie_tl("wifi-pcie: IPCR channel %u START completion %u\n", channel, ipcr.command_code);
    ipcr.pending_command = 0;
    return ipcr.command_code == 1;
}
static bool ipcr_qmi_request(unsigned message, const void *payload, unsigned length) {
    uint8_t request[192] = {0};
    if (length > sizeof(request) - 7 || ipcr.transaction == 0xffff) { return false; }
    unsigned transaction = ++ipcr.transaction;
    ipcr.message = message; ipcr.response_seen = false;
    request[1] = transaction; request[2] = transaction >> 8;
    request[3] = message; request[4] = message >> 8;
    request[5] = length; request[6] = length >> 8;
    if (length) { memcpy(request + 7, payload, length); }
    if (!ipcr_qrtr_send(1, 0x4000, ipcr.service_node, ipcr.service_port, request, length + 7)) { return false; }
    for (unsigned i = 0; i < 5000 && !ipcr.response_seen; i++) {
        if (!mhi_events()) { return false; }
        pause_us(1000);
    }
    if (!ipcr.response_seen) {
        /* HAKIOS: no answer came; say what the rings looked like when it stopped. */
        uint64_t ev = ((uint64_t)rd(dma_space.control + 0x800 + 1 * 44, 32) << 32) |
            rd(dma_space.control + 0x800 + 1 * 44, 28);
        hakiospcie_tl("QMI wait: no answer to 0x%x; rx read %u write %u packets %u; "
            "event read %#llx consumed %u returned %u; events %u; FSR %#x global %#x\n",
            message, ipcr.rx_read, ipcr.rx_write, ipcr.rx_packets,
            (unsigned long long)ev, mhi.consumed[1], mhi.returned[1], mhi.events,
            rd(dma_space.cb, 0x58), rd(dma_space.mmio, 0x48));
    }
    return ipcr.response_seen && !ipcr.response_result && !ipcr.response_error;
}
/* HAKIOS: the firmware accepts the off mode and then stops answering QMI for
 * good, while the vendor stack never sees its own off acknowledged. Put the
 * link back together the way the cold boot does -- M0 again, both IPCR channels
 * stopped and rebuilt, a fresh QRTR hello -- so a second host registration and
 * a mission request have somewhere to go. */
int
hakios_qmi_link_revive(void)
{
	if (!link_started || !bar || !ipcr.channels) { return 0; }
	uint32_t ee = rd(bar, 0x128);
	hakiospcie_tl("QMI probe: reviving the link: EE %#x MHI status %#x events %u\n",
	    ee, rd(bar, 0x48), mhi.events);
	if (ee != 2 && ee != 4) { return 0; }
	wr(bar + 0x38, 2u << 8);
	mhi_write_address(mhi.channel_db + 127 * 8, 1);
	mhi.m0_seen = false;
	for (unsigned i = 0; i < 500; i++) {
		if (!mhi_events()) { break; }
		if (mhi.m0_seen) { break; }
		pause_us(1000);
	}
	(void)ipcr_stop_command(20);
	(void)ipcr_stop_command(21);
	ipcr.tx_write = 0; ipcr.tx_read = 0; ipcr.rx_write = 0; ipcr.rx_read = 0;
	ipcr.tx_packets = 0; ipcr.tx_completed = 0; ipcr.rx_packets = 0;
	ipcr.hellos = 0; ipcr.services = 0;
	ipcr.service_node = 0; ipcr.service_port = 0; ipcr.service_instance = 0;
	ipcr.tx_completed = 0;
	for (unsigned channel = 20; channel <= 21; channel++) {
		vm_offset_t context = dma_space.control + channel * 44;
		uint64_t base = WIFI_MHI_IOVA + (channel == 20 ? 0x3600 : 0x3800);
		wr(context, 1u | (2u << 8)); wr(context + 4, channel == 20 ? 1 : 2); wr(context + 8, 1);
		mhi_context_address(context, 12, base);
		mhi_context_address(context, 20, (channel == 20 ? 32u : mhi_rx_slots) * 16);
		mhi_context_address(context, 28, base); mhi_context_address(context, 36, base);
	}
	for (unsigned i = 0; i < mhi_rx_slots; i++) {
		volatile struct hakiospcie_mhi_element *tre = (void *)(dma_space.control + 0x3800 + i * 16);
		tre->pointer = WIFI_MHI_IOVA + MHI_IPCR_RX + i * MHI_IPCR_RX_MTU;
		tre->word0 = MHI_IPCR_RX_MTU; tre->word1 = (2u << 16) | (1u << 9);
	}
	__asm__ volatile("dsb sy" ::: "memory");
	if (!ipcr_start_command(20) || !ipcr_start_command(21)) {
		hakiospcie_tl("QMI probe: the revive could not start the channels\n");
		return 0;
	}
	ipcr.rx_write = mhi_rx_slots - 1;
	mhi_context_address(dma_space.control + 21 * 44, 28,
	    WIFI_MHI_IOVA + 0x3800 + (mhi_rx_slots - 1) * 16);
	mhi_write_address(mhi.channel_db + 21 * 8,
	    WIFI_MHI_IOVA + 0x3800 + (mhi_rx_slots - 1) * 16);
	struct hakiospcie_qrtr_control hello = {2, {0}};
	if (!ipcr_qrtr_send(2, QRTR_CONTROL_PORT, 0xffffffffu, QRTR_CONTROL_PORT,
	    &hello, sizeof(hello))) {
		hakiospcie_tl("QMI probe: the revive could not send the hello\n");
		return 0;
	}
	bool ready = false;
	for (unsigned i = 0; i < 3000; i++) {
		if (!mhi_events()) { break; }
		if (ipcr.service_port && ipcr.rx_packets) { ready = true; break; }
		pause_us(1000);
	}
	hakiospcie_tl("QMI probe: the revive result rx %u hellos %u services %u WLFW %u "
	    "ch20 %u/%u ch21 %u/%u EE %#x MHI %#x\n",
	    ipcr.rx_packets, ipcr.hellos, ipcr.services, ipcr.service_port != 0,
	    rd(dma_space.control + 20 * 44, 32), rd(dma_space.control + 20 * 44, 36),
	    rd(dma_space.control + 21 * 44, 32), rd(dma_space.control + 21 * 44, 36),
	    rd(bar, 0x128), rd(bar, 0x48));
	return ready ? 1 : 0;
}

static bool ipcr_probe(unsigned step) {
    if (!mhi.mission_seen || (rd(bar, 0x128) != 2 && rd(bar, 0x128) != 4)) { return false; }
    for (unsigned channel = 20; channel <= 21; channel++) {
        vm_offset_t context = dma_space.control + channel * 44;
        uint64_t base = WIFI_MHI_IOVA + (channel == 20 ? 0x3600 : 0x3800);
        wr(context, 1u | (2u << 8)); wr(context + 4, channel == 20 ? 1 : 2); wr(context + 8, 1);
        mhi_context_address(context, 12, base); mhi_context_address(context, 20, (channel == 20 ? 32u : mhi_rx_slots) * 16);
        mhi_context_address(context, 28, base); mhi_context_address(context, 36, base);
    }
    for (unsigned i = 0; i < mhi_rx_slots; i++) {
        volatile struct hakiospcie_mhi_element *tre = (void *)(dma_space.control + 0x3800 + i * 16);
        tre->pointer = WIFI_MHI_IOVA + MHI_IPCR_RX + i * MHI_IPCR_RX_MTU;
        tre->word0 = MHI_IPCR_RX_MTU; tre->word1 = (2u << 16) | (1u << 9);
    }
    __asm__ volatile("dsb sy" ::: "memory");
    ipcr.channels = true;
    if (!ipcr_start_command(20) || !ipcr_start_command(21)) { return false; }

    if (wifi_ctxdump) {
        for (unsigned c = 20; c <= 21; c++) {
            volatile uint32_t *ctx = (void *)(dma_space.control + c * 44);

            hakiospcie_tl("ctxdump early ch%u: %#x %#x %#x %#x %#x %#x %#x %#x %#x %#x %#x\n",
                          c, ctx[0], ctx[1], ctx[2], ctx[3], ctx[4], ctx[5],
                          ctx[6], ctx[7], ctx[8], ctx[9], ctx[10]);
        }
    }
    ipcr.rx_write = mhi_rx_slots - 1;
    mhi_context_address(dma_space.control + 21 * 44, 28,
        WIFI_MHI_IOVA + 0x3800 + (mhi_rx_slots - 1) * 16);
    mhi_write_address(mhi.channel_db + 21 * 8,
        WIFI_MHI_IOVA + 0x3800 + (mhi_rx_slots - 1) * 16);
    struct hakiospcie_qrtr_control hello = {2, {0}};
    if (!ipcr_qrtr_send(2, QRTR_CONTROL_PORT, 0xffffffffu, QRTR_CONTROL_PORT, &hello, sizeof(hello))) { return false; }
    bool ready = false;
    for (unsigned i = 0; i < 5000; i++) {
        if (!mhi_events()) { return false; }
        if (ipcr.service_port && ipcr.tx_completed && ipcr.rx_packets) { ready = true; break; }
        pause_us(1000);
    }
    hakiospcie_tl("wifi-pcie: IPCR result tx %u completed %u rx %u hellos %u services %u WLFW %u instance %u FSR %#x global %#x\n",
        ipcr.tx_packets, ipcr.tx_completed, ipcr.rx_packets, ipcr.hellos, ipcr.services,
        ipcr.service_port != 0, ipcr.service_instance, rd(dma_space.cb, 0x58), rd(dma_space.mmio, 0x48));
    if (!ready || !mhi_dma_ok()) { return false; }
    hakiospcie_tl("wifi-pcie: stage 20 IPCR channels 20/21 active; QRTR bidirectional and WLFW service found\n");
    if (step == 20 || step >= 22) { return true; }
    /* WLFW requires the client registration and host capabilities before a
     * target capability query. Subscribe to the PCIe memory handshake. */
    static const uint8_t registration[] = {
        0x15,4,0, 0x4c,0x45,0x4e,0x4b, /* kernel client */
        0x16,1,0,1, 0x17,1,0,1, 0x18,1,0,1, 0x1b,1,0,1
    };
    /* The vendor stack tells the radio which host addresses are its own before
     * it asks for memory: the SMMU window as a ddr_range (tlv 0x1f, one entry of
     * start and size) and the wake MSI it may raise (tlv 0x11).  Without the
     * window the radio is handed addresses it has no way to place. */
    static const uint8_t host[] = {
        0x10,4,0,1,0,0,0, /* one client */
        0x11,4,0, 0x00,0x08,0x00,0x00, /* wake MSI base data 0x800 */
        0x14,1,0,1, /* board data */
        0x16,1,0,1, 0x17,1,0,1, /* original M3 image/cache */
        0x1a,1,0,0, /* calibration not yet done */
        /* HAKIOS: ddr_range is a STATIC_ARRAY of three in the vendor IDL
         * (wlan_firmware_service_v01.h), so the tlv carries 48 bytes even when
         * only the first range is used. */
        0x1f,48,0, /* the host window: the 45 MB radio window we map */
        0x00,0x00,0x00,0xa6, 0x00,0x00,0x00,0x00,
        0x00,0x00,0xd0,0x02, 0x00,0x00,0x00,0x00,  /* 0x02d00000 = 45 MB */
        0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0,
        0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0,
        0x20,4,0,1,0,0,0  /* host_build_type: primary (1) */
    };
    if (!ipcr_qmi_request(0x20, registration, sizeof(registration)) ||
        !ipcr_qmi_request(0x34, host, sizeof(host))) { return false; }
    for (unsigned i = 0; i < 2000 && !ipcr.memory_count && !ipcr.memory_ready; i++) {
        if (!mhi_events()) { return false; }
        pause_us(1000);
    }
    if (ipcr.memory_count) {
        /* HAKIOS: the authoritative IDL is cnss2's wlan_firmware_service_v01.h:
         * wlfw_mem_seg_resp_s_v01 is addr, size, type, restore (17 bytes), and
         * the vendor leaves restore at 0. */
        uint8_t response[4 + 17 * 8] = {1, 0, 0, 0};
        if (ipcr.memory_count > 8) { return false; }
        unsigned length = 1 + 17 * ipcr.memory_count;
        response[1] = length; response[2] = length >> 8; response[3] = ipcr.memory_count;
        for (unsigned i = 0; i < ipcr.memory_count; i++) {
            vm_offset_t memory = 0;
            if (ipcr.memory[i].configs || (ipcr.memory[i].type != 1 && ipcr.memory[i].type != 4) ||
                !dma_allocate(ipcr.memory[i].size, false, &memory, &ipcr.memory[i].address)) { return false; }
            /* HAKIOS A/B: the vendor's radio is given the physical address of its
             * reserved pool, not an IOVA; try ours the same way. */
            memcpy(response + 4 + 17 * i, &memory, 8);
            memcpy(response + 12 + 17 * i, &ipcr.memory[i].size, 4);
            memcpy(response + 16 + 17 * i, &ipcr.memory[i].type, 4);
            response[20 + 17 * i] = 0;
        }
        if (!ipcr_qmi_request(0x36, response, length + 3)) { return false; }
        for (unsigned i = 0; i < 10000 && !ipcr.memory_ready; i++) {
            if (!mhi_events()) { return false; }
            pause_us(1000);
        }
        if (!ipcr.memory_ready) { return false; }
    }
    if (!ipcr_qmi_request(0x24, NULL, 0)) { return false; }
    hakiospcie_tl("wifi-pcie: QMI result response %u success %u tx_completed %u rx %u FSR %#x global %#x\n",
        ipcr.capability_seen, ipcr.capability_ok, ipcr.tx_completed, ipcr.rx_packets,
        rd(dma_space.cb, 0x58), rd(dma_space.mmio, 0x48));
    if (!ipcr.capability_seen || !ipcr.capability_ok || !mhi_dma_ok()) { return false; }
    hakiospcie_tl("wifi-pcie: stage 21 WLFW capability request/response successful over QMI; no SMMU fault\n");
    for (unsigned n = 0; n < 8; n++) {
        unsigned before = ipcr.capability_count;
        if (!ipcr_qmi_request(0x24, NULL, 0)) {
            hakiospcie_tl("QMI probe: ping %u could not be sent\n", n);
            break;
        }
        for (unsigned i = 0; i < 3000 && ipcr.capability_count == before; i++) {
            if (!mhi_events()) { break; }
            pause_us(1000);
        }
        hakiospcie_tl("QMI probe: ping %u answered %u (count %u, rx %u)\n", n,
            ipcr.capability_count != before, ipcr.capability_count, ipcr.rx_packets);
        if (ipcr.capability_count == before) { break; }
    }
    return true;
}

unsigned hakiospcie_wifi_driver_mode(void) {
    return driver_runtime.enabled ? wifi_mode : 0;
}
void *hakiospcie_wifi_driver_memory(unsigned long size, unsigned long long *iova) {
    vm_offset_t memory = 0; uint64_t address = 0;
    if (wifi_mem_real == 4) { hakiospcie_tl("wifi-pcie: radio memory: skipped by the wifi_mem_real=4 argument\n"); return NULL; }
    if (!hakiospcie_wifi_driver_mode()) { hakiospcie_tl("wifi-pcie: radio memory: not in driver mode\n"); return NULL; }
    if (driver_runtime.failed) { hakiospcie_tl("wifi-pcie: radio memory: the driver has already failed\n"); return NULL; }
    if (size > 64u * 1024 * 1024) { hakiospcie_tl("wifi-pcie: radio memory: %lu bytes is over the 64 MB this path gives\n", size); return NULL; }
    if (radio_pool_size && size <= radio_pool_size) {
        hakiospcie_tl("wifi-pcie: radio memory: %lu bytes, the window already mapped for the radio at %#llx\n", size, radio_pool_iova);
        /* The IOVA is the whole point of this call: without it the caller keeps a 0-based
         * address and hands the radio a piece of memory it cannot reach through its SMMU. */
        if (iova != NULL) { *iova = radio_pool_iova; }
        return ((void *)radio_pool_memory);
    }
    if (!dma_allocate(size, true, &memory, &address)) {
        hakiospcie_tl("wifi-pcie: radio memory: %lu bytes could not be had (dma_allocate said no)\n", size);
        return NULL;
    }
    hakiospcie_tl("wifi-pcie: radio memory: %lu bytes at %#llx\n", size, address);
    *iova = address; return (void *)memory;
}
/* the fallback path asks this before handing out the regulatory database */
int
hakiospcie_wifi_regdb_skipped(const char *bare_name)
{
	return wifi_skip_regdb && bare_name != NULL && !strcmp(bare_name, "regdb.bin");
}

const uint8_t *hakiospcie_wifi_driver_file(const char *name, uint64_t *size) {
    hakiospcie_tl("wifi-pcie: file request \"%s\"\n", name);
    /* The driver asks both ways: "ath11k/QCA6490/hw1.0/board.bin" and "QCA6490/hw1.0/firmware-2.bin". */
    static const char prefix[] = "ath11k/";
    if (!hakiospcie_wifi_driver_mode()) { hakiospcie_tl("wifi-pcie:   not in driver mode\n"); return NULL; }
    if (!strncmp(name, prefix, sizeof(prefix) - 1)) { name += sizeof(prefix) - 1; }
    if (strncmp(name, "QCA6490/hw1.0/", 14)) { hakiospcie_tl("wifi-pcie:   not under QCA6490/hw1.0/: %s\n", name); return NULL; }
    const char *file = name + 14;
    /* wifi_cal_file: the phone's driver uploads the calibration segment on every
     * boot, before the board file, and ath11k's ELF branch never asks for one.
     * Answer ath11k's cal request with the same bytes the phone sends. */
    if (wifi_cal_file && (!strcmp(file, "caldata.bin") || !strncmp(file, "cal-pci-", 8))) {
        const uint8_t *cal = hakios_image_file("fw", "cal-pci-wifi.bin", size, NULL);

        if (!cal || !*size) {
            hakiospcie_tl("wifi-pcie:   fw/cal-pci-wifi.bin: %s\n", cal ? "empty" : "not in the image");
            return NULL;
        }
        hakiospcie_tl("wifi-pcie: ath11k asks for %s and gets cal-pci-wifi.bin, %u bytes "
                      "(wifi_cal_file: the calibration segment the phone sends)\n",
                      name, (unsigned)*size);
        return cal;
    }
    /* wifi_skip_regdb: let the board data go first, to see whether the radio
     * only takes one board file before it stops answering. */
    if (wifi_skip_regdb && !strcmp(file, "regdb.bin")) {
        hakiospcie_tl("wifi-pcie:   regdb is skipped on purpose, so the board data goes first\n");
        return NULL;
    }
    /* firmware-2.bin is ath11k's own container (magic "QCOM-ATH11K-FW"): the AMSS and M3 images in one file. */
    if (strcmp(file, "board.bin") && strcmp(file, "board-2.bin") && strcmp(file, "regdb.bin") &&
        strcmp(file, "m3.bin") && strcmp(file, "bdwlan.bin") && strcmp(file, "amss.bin") &&
        strcmp(file, "firmware-2.bin")) {
        hakiospcie_tl("wifi-pcie:   %s is not one of the files we hand out\n", file);
        return NULL;
    }
    /* ath11k asks for the board data under its own name; the card's BDF is the same bytes. */
    /*
     * The vendor ships the board data as an ELF container, and this radio's
     * firmware takes it that way: ath11k picks the BDF type from the first four
     * bytes (qmi.c:2436), so an ELF here means type 1, ten chunks, and no cal
     * data afterwards. A bare .data section is what the radio ignored.
     */
    const char *stored = !strcmp(file, "board-2.bin") ? "board-2.bin" :
        !strcmp(file, "board.bin") ? (wifi_board_elf ? "bdwlan.elf" : "bdwlan.bin") : file;
    const uint8_t *data = hakios_image_file("fw", stored, size, NULL);
    if (!data || !*size || *size > 8u * 1024 * 1024) {
        hakiospcie_tl("wifi-pcie:   fw/%s: %s (%llu bytes)\n", file, data ? "too big or empty" : "not in the image",
            (unsigned long long)(size ? *size : 0));
        return NULL;
    }
    /* wifi_board_cap: hand ath11k only part of the board file, so its last
     * piece carries end=1 and the radio sees a complete transfer. */
    if (wifi_board_cap && (!strcmp(file, "board.bin") || !strcmp(file, "board-2.bin")) &&
        *size > wifi_board_cap) {
        hakiospcie_tl("wifi-pcie: ath11k gets only the first %u of %u bytes of %s\n",
            wifi_board_cap, (unsigned)*size, file);
        *size = wifi_board_cap;
    }
    hakiospcie_tl("wifi-pcie: ath11k asks for %s and gets %s, %u bytes\n", name, file, (unsigned)*size);
    return data;
}
void *hakiospcie_wifi_driver_bar(void) { return hakiospcie_wifi_driver_mode() ? (void *)bar : NULL; }
static bool driver_window(uint32_t offset, unsigned *windowed) {
    if (!hakiospcie_wifi_driver_mode() || driver_runtime.failed || !bar || (offset & 3) || offset >= 0x2000000) { return false; }
    if (offset < 0x80000) { *windowed = offset; return true; }
    uint32_t value = 0x40000000u | ((offset >> 19) & 0x3f);
    if (rd(bar, 0x310c) != value) {
        wr(bar + 0x310c, value);
        if (rd(bar, 0x310c) != value) { driver_runtime.failed = true; return false; }
    }
    *windowed = 0x80000 + (offset & 0x7ffff);
    return true;
}
static unsigned reg_read_calls, reg_write_calls;

uint32_t hakiospcie_wifi_register_read(uint32_t offset) {
    unsigned at; uint32_t value = 0;
    if (reg_read_calls < 32) {
        hakiospcie_tl("wifi-pcie: read %#x (call %u, thread %p)\n", offset, reg_read_calls, current_thread());
        reg_read_calls++;
    }
    lck_mtx_lock(&hakiospcie_window_lock);
    if (driver_window(offset, &at)) { value = rd(bar, at); }
    lck_mtx_unlock(&hakiospcie_window_lock);
    return value;
}
void hakiospcie_wifi_register_write(uint32_t offset, uint32_t value) {
    unsigned at;
    if (reg_write_calls < 32) {
        hakiospcie_tl("wifi-pcie: write %#x = %#x (call %u, thread %p)\n", offset, value, reg_write_calls,
            current_thread());
        reg_write_calls++;
    }
    lck_mtx_lock(&hakiospcie_window_lock);
    if (driver_window(offset, &at)) { wr(bar + at, value); }
    lck_mtx_unlock(&hakiospcie_window_lock);
}
static bool driver_receive(const uint8_t *data, unsigned length) {
    if (!length || length > 8192 + 32 || driver_runtime.queued >= 32) { return false; }
    hakiospcie_tl("QMI seq: in %u, %u bytes, head %02x %02x %02x %02x (queued %u)\n",
        ++driver_in_seq, length, length > 0 ? data[0] : 0, length > 1 ? data[1] : 0,
        length > 2 ? data[2] : 0, length > 3 ? data[3] : 0, driver_runtime.queued);
    struct hakiospcie_packet *packet = kalloc_data(sizeof(*packet) + length, Z_WAITOK | Z_ZERO);
    if (!packet) { return false; }
    packet->length = length; memcpy(packet->data, data, length);
    if (driver_runtime.last) { driver_runtime.last->next = packet; }
    else { driver_runtime.first = packet; }
    driver_runtime.last = packet; driver_runtime.queued++;
    return true;
}
static int driver_send(const void *packet, unsigned length) {
    uint8_t empty[7];
    const uint8_t *bytes = packet;
    if (wifi_mem_empty && length >= 7 && bytes[0] == 0 && bytes[3] == 0x36 && bytes[4] == 0) {
        memcpy(empty, bytes, 5);
        empty[5] = 0; empty[6] = 0;
        hakiospcie_tl("QMI probe: answering the memory request with an empty reply, not %u bytes\n", length);
        packet = empty; length = sizeof(empty);
    }
    lck_mtx_lock(&hakiospcie_mhi_lock);
    int error = !driver_runtime.enabled || driver_runtime.failed ? ENXIO : ipcr_send(packet, length) ? 0 : ENOBUFS;
    hakiospcie_tl("QMI seq: out %u, %u bytes, head %02x %02x %02x %02x, error %d\n",
        ++driver_out_seq, length, length > 0 ? bytes[0] : 0, length > 1 ? bytes[1] : 0,
        length > 2 ? bytes[2] : 0, length > 3 ? bytes[3] : 0, error);
    lck_mtx_unlock(&hakiospcie_mhi_lock);
    return error;
}
static void driver_wait(void) {
    lx_os_lock(); lx_os_sleep(&driver_runtime.wanted, 1000000); hakiospcie_lx_os_unlock();
}
static void driver_worker(void *unused) {
    (void)unused;
    hakios_qrtr_deliver(ipcr.announcement, ipcr.announcement_length);
    while (driver_runtime.wanted) {
        lck_mtx_lock(&hakiospcie_mhi_lock);
        bool ok = mhi_events();
        lck_mtx_unlock(&hakiospcie_mhi_lock);
        if (!ok) { driver_runtime.failed = true; break; }
        /* QRTR callbacks can send QMI replies and take sleeping locks. Never
         * call them under the transport lock or while an RX slot is owned. */
        while (driver_runtime.first) {
            struct hakiospcie_packet *packet = driver_runtime.first;
            driver_runtime.first = packet->next;
            if (!driver_runtime.first) { driver_runtime.last = NULL; }
            driver_runtime.queued--;
            hakios_qrtr_deliver(packet->data, packet->length);
            kfree_data(packet, sizeof(*packet) + packet->length);
        }
        hakios_qrtr_poll();
        driver_wait();
    }
    driver_runtime.running = false;
}
static void driver_quiesce(void) {
    if (driver_runtime.called) { hakios_lx_stop(); driver_runtime.called = false; }
    /* the worker is gone once the lx runtime stops; say so, otherwise a */
    /* cold re-attach believes it is still pumping the event ring. */
    driver_runtime.wanted = false;
    driver_runtime.running = false;
    driver_runtime.wanted = false;
    hakiospcie_lx_os_wakeup(&driver_runtime.wanted);
    for (unsigned n = 0; driver_runtime.running && n < 2000; n++) { driver_wait(); }
    lck_mtx_lock(&hakiospcie_mhi_lock);
    driver_runtime.enabled = false;
    lck_mtx_unlock(&hakiospcie_mhi_lock);
    if (driver_runtime.running) {
        /* An unjoined worker must not lose its mappings. The caller still
         * resets the endpoint; RAM is reclaimed by the next kernel boot. */
        dma_space.retain_pages = true;
        hakiospcie_tl("wifi-pcie: driver worker stop timed out; DMA pages retained\n");
        return;
    }
    if (driver_runtime.attached) { hakios_qrtr_detach(); driver_runtime.attached = false; }
    while (driver_runtime.first) {
        struct hakiospcie_packet *packet = driver_runtime.first;
        driver_runtime.first = packet->next;
        kfree_data(packet, sizeof(*packet) + packet->length);
    }
    driver_runtime.last = NULL; driver_runtime.queued = 0;
}
/* Whether the ath11k object was linked in: its lx_start() is the strong one; this weak one is only the fallback. */
bool
hakios_lx_built_in(void)
{
	extern int lx_start(void);
	return lx_start != NULL;
}

static volatile int driver_start_result = -1;

static void
driver_start_thread(void *unused)
{
	(void)unused;
	hakiospcie_tl("wifi-pcie: the ath11k thread is in lx_start()\n");
	driver_start_result = hakios_lx_start();
	hakiospcie_tl("wifi-pcie: lx_start() came back with %d\n", driver_start_result);
	wakeup((event_t)&driver_start_result);
}

static bool radio_windows_prepare(void) {
    static const unsigned off[2] = { 0u, 0x800000u };
    static const unsigned size[2] = { 6160384u, 3801088u };
    bool all = false;
    if (!radio_pool_size &&
        !(wifi_vendor_windows ?
          dma_allocate_at(WIFI_RADIO_POOL_SIZE, true, 0xa1000000ull, &radio_pool_memory, &radio_pool_iova) :
          dma_allocate(WIFI_RADIO_POOL_SIZE, true, &radio_pool_memory, &radio_pool_iova))) {
        hakiospcie_tl("QMI probe: the radio window could not be had\n");
    } else {
        if (!radio_pool_size) { radio_pool_size = WIFI_RADIO_POOL_SIZE; }
        all = true;
        for (unsigned i = 0; i < 2; i++) {
            if (off[i] + size[i] > radio_pool_size) { all = false; break; }
            mem_host_iova[i] = radio_pool_iova + off[i];
            mem_host_memory[i] = radio_pool_memory + off[i];
        }
    }
    mem_host_ready = all;
    hakiospcie_tl("QMI probe: host memory for the radio: %s %#llx and %#llx (pool %#llx)\n",
        all ? "mapped" : "not all mapped", (unsigned long long)mem_host_iova[0],
        (unsigned long long)mem_host_iova[1], (unsigned long long)radio_pool_iova);
    return all;
}

static bool driver_probe(void) {
    /* A line that names this build, so a screenshot cannot be of an older kernel. */
    hakiospcie_tl("wifi-pcie: stage 22 of the kernel built %s %s (ath11k %s)\n", __DATE__, __TIME__,
        hakios_lx_built_in() ? "linked in" : "NOT linked in");
    if (!ipcr.announcement_length || !hakios_qrtr_attach(driver_send)) { return false; }
    /* The radio asks for host memory in the middle of the handshake; handing it
       addresses we own means mapping them here, before any QMI traffic, not
       while a reply is on its way out. */
    /* wifi_mem_real is 1 (map and hand over), 2 (map but hand over the unmapped
       fallback, which separates a bad mapping from the radio writing into it) or
       0 (do not map at all). */
    if (wifi_mem_real && !mem_host_ready) { radio_windows_prepare(); }
    driver_runtime.attached = driver_runtime.enabled = driver_runtime.wanted = driver_runtime.running = true;
    if (hakiospcie_lx_os_thread("lemonade-mhi", driver_worker, NULL)) {
        driver_runtime.running = false; return false;
    }
    driver_runtime.called = true;
    /* ath11k waits for the firmware inside lx_start(); on this machine that wait can be endless, and the boot thread
       must not go with it. Ninety seconds is more than the driver's own sixty-second deadline. */
    driver_start_result = -1;
    /* HAKIOS: ask the radio to trace before the driver runs.  Whatever it says about the WMI that
       never starts is then in the buffer by the time this stage gives up at 40 s, which is the only
       place it can be heard: its HTC accepts our frames and its WMI never answers. */
    if (wifi_qdss) {
        hakiospcie_tl("wifi-pcie: QDSS is wanted (%u): the WLFW service is at node %u port %u\n",
            wifi_qdss, ipcr.service_node, ipcr.service_port);
        if (wifi_qdss & 1u) { qmi_qdss_ask(ipcr.service_node, ipcr.service_port); }
    }
    hakiospcie_tl("wifi-pcie: starting ath11k on a thread of its own\n");
    if (hakiospcie_lx_os_thread("ath11k-start", driver_start_thread, NULL)) {
        hakiospcie_tl("wifi-pcie: the thread could not be made; the stage stops here\n");
        return false;
    }
    /* lx_os_sleep() here came back at once (its clock is not running this early), so the wait is a plain delay. */
    for (unsigned i = 0; i < 900 && driver_start_result < 0; i++) {
        delay(100000);
    }
    int result = driver_start_result;
    if (result < 0) {
        scan_radio_words(200);
        hakiospcie_tl("wifi-pcie: ath11k has not come back from its start after 90 s; the stage stops here\n");
        return false;
    }
    bool ok = result == 0 && !driver_runtime.failed && mhi_dma_ok();
    hakiospcie_tl("wifi-pcie: ath11k driver result %d transport_failed %u FSR %#x global %#x\n",
        result, driver_runtime.failed, rd(dma_space.cb, 0x58), rd(dma_space.mmio, 0x48));
    if (!ok) {
        /* A capability request is the cheapest thing the firmware answers:
           an empty body, no transaction state on our side. If this comes back
           the radio is alive and it is the memory reply it objected to. */
        hakiospcie_tl("QMI probe: the memory handshake failed; asking the firmware whether it still speaks\n");
        scan_radio_words(200);
        dump_m3(0x1d00000ull, 0x4000);
        dump_m3(0xa1d00000ull, 0x4000);
        qmi_qdss_dump();
        static const uint8_t ping[] = {0x00, 0x77, 0x00, 0x24, 0x00, 0x00, 0x00};
        hakiospcie_tl("QMI probe: sending a capability request, the cheapest thing it always answers\n");
        int sent = ipcr_send(ping, sizeof(ping)) ? 0 : ENOBUFS;
        hakiospcie_tl("QMI probe: it left with %d; waiting three seconds for any answer\n", sent);
        for (unsigned waited = 0; waited < 30; waited++) {
                delay(100000);
                if ((waited % 5) == 4) {
                        hakiospcie_tl("QMI probe: %u.%u s after the question: BHI %#x BHIE %#x EE %#x\n",
                            (waited + 1) / 10, (waited + 1) % 10, rd(bar, 0x28), rd(bar, 0x224), rd(bar, 0x128));
                }
        }
        hakiospcie_tl("QMI probe: after the wait, MHI BHI %#x BHIE %#x EE %#x\n",
            rd(bar, 0x28), rd(bar, 0x224), rd(bar, 0x128));
        if (wifi_revive) {
            /* HAKIOS: does the radio come back if the transport is started over?
               If it does, the ten-frame stop is per-session state, not a dead task. */
            hakiospcie_tl("QMI probe: revive: stopping both channels first\n");
            bool stopped21 = ipcr_stop_command(21);
            bool stopped20 = ipcr_stop_command(20);
            hakiospcie_tl("QMI probe: revive: stop21 %d stop20 %d\n", stopped21, stopped20);
            hakiospcie_tl("QMI probe: revive: reprogramming and restarting both channels\n");
            for (unsigned channel = 20; channel <= 21; channel++) {
                vm_offset_t context = dma_space.control + channel * 44;
                uint64_t base = WIFI_MHI_IOVA + (channel == 20 ? 0x3600 : 0x3800);
                wr(context, 1u | (2u << 8)); wr(context + 4, channel == 20 ? 1 : 2); wr(context + 8, 1);
                mhi_context_address(context, 12, base);
                mhi_context_address(context, 20, (channel == 20 ? 32u : mhi_rx_slots) * 16);
                mhi_context_address(context, 28, base);
                mhi_context_address(context, 36, base);
            }
            for (unsigned i = 0; i < mhi_rx_slots; i++) {
                volatile struct hakiospcie_mhi_element *tre = (void *)(dma_space.control + 0x3800 + i * 16);
                tre->pointer = WIFI_MHI_IOVA + MHI_IPCR_RX + i * MHI_IPCR_RX_MTU;
                tre->word0 = MHI_IPCR_RX_MTU; tre->word1 = (2u << 16) | (1u << 9);
            }
            __asm__ volatile("dsb sy" ::: "memory");
            ipcr.rx_read = 0; ipcr.rx_write = mhi_rx_slots - 1;
            ipcr.command_next = 0; ipcr.tx_write = 0; ipcr.tx_read = 0;
            bool started20 = ipcr_start_command(20);
            bool started21 = ipcr_start_command(21);
            mhi_context_address(dma_space.control + 21 * 44, 28,
                WIFI_MHI_IOVA + 0x3800 + (mhi_rx_slots - 1) * 16);
            mhi_write_address(mhi.channel_db + 21 * 8,
                WIFI_MHI_IOVA + 0x3800 + (mhi_rx_slots - 1) * 16);
            struct hakiospcie_qrtr_control hello = {2, {0}};
            bool helloed = ipcr_qrtr_send(2, QRTR_CONTROL_PORT, 0xffffffffu,
                QRTR_CONTROL_PORT, &hello, sizeof(hello));
            hakiospcie_tl("QMI probe: revive: start20 %d start21 %d hello %d\n",
                started20, started21, helloed);
            unsigned before = ipcr.rx_packets;
            for (unsigned i = 0; i < 20; i++) { if (!mhi_events()) { break; } pause_us(100000); }
            hakiospcie_tl("QMI probe: revive: after two seconds rx %u (was %u) services %u WLFW %u\n",
                ipcr.rx_packets, before, ipcr.services, ipcr.service_port != 0);
            bool answered = ipcr_qmi_request(0x24, NULL, 0);
            hakiospcie_tl("QMI probe: revive: capability answered %d result %u error %u\n",
                answered, ipcr.response_result, ipcr.response_error);
        }
        /* Did the radio write anything into the buffer it was told to use, and
           did the SMMU see a translation fault on the way?  The two addresses
           are the ones ath11k's own reply named (0xa6000000 + 0x11b00 and
           0xa6000000 + 0x5f1b00), which is where the firmware keeps its DDR
           heap and its calibration data when it accepts the host memory. */
        {
            static const uint64_t asked[2] = { 0xa6011b00ull, 0xa65f1b00ull };
            for (unsigned n = 0; n < dma_space.allocation_count; n++) {
                vm_offset_t cached = dma_space.allocations[n].cached != 0 ?
                    dma_space.allocations[n].cached : dma_space.allocations[n].uncached;
                unsigned size = dma_space.allocations[n].size;
                uint64_t iova = dma_space.allocations[n].iova;
                if (!cached || !size || size < 8 * 4) { continue; }
                for (unsigned i = 0; i < 2; i++) {
                    if (asked[i] < iova || asked[i] >= iova + size) { continue; }
                    volatile const uint32_t *w =
                        (volatile const uint32_t *)(cached + (vm_offset_t)(asked[i] - iova));
                    hakiospcie_tl("QMI probe: the buffer at %#llx holds %08x %08x %08x %08x %08x %08x %08x %08x\n",
                        asked[i], w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
                }
                if (size >= 45u << 20) {
                    volatile const uint32_t *base = (volatile const uint32_t *)cached;
    dump_m3(0x1d00000ull, 0x4000);
    dump_m3(0xa1d00000ull, 0x4000);
                    hakiospcie_tl("QMI probe: the whole buffer %#llx starts %08x %08x %08x %08x\n",
                        iova, base[0], base[1], base[2], base[3]);
                    if (wifi_dump_pool) {
                        unsigned hits = 0;
                        for (unsigned off = 0; off + 4 <= (8u << 20) && hits < 4; off += 4) {
                            if (base[off / 4] == 0x464c457fu) {
                                hakiospcie_tl("QMI probe: the pool holds an ELF header at %#llx\n",
                                    iova + off);
                                hits++;
                            }
                        }
                        hakiospcie_tl("QMI probe: the pool scan found %u ELF headers in its first 8 MB\n", hits);
                        {
                            unsigned pages = 0, first = 0, last = 0;
                            for (unsigned page = 0; page < (8u << 20) / 4096; page++) {
                                unsigned seen = 0;
                                for (unsigned w = 0; w < 4096 / 4 && !seen; w += 8) {
                                    if (base[page * 1024 + w]) { seen = 1; }
                                }
                                if (seen) {
                                    if (!first) { first = page; }
                                    last = page; pages++;
                                }
                            }
                            hakiospcie_tl("QMI probe: pool pages %u of %u dirty, first %u last %u\n",
                                pages, (8u << 20) / 4096, first, last);
                            hakiospcie_tl("QMI probe: pool head %08x %08x %08x %08x %08x %08x %08x %08x"
                                " | %08x %08x %08x %08x %08x %08x %08x %08x\n",
                                base[0], base[1], base[2], base[3], base[4], base[5], base[6], base[7],
                                base[8], base[9], base[10], base[11], base[12], base[13], base[14], base[15]);
                        }
                        if (size >= (8u << 20) + 16) {
                            volatile const uint32_t *cal =
                                (volatile const uint32_t *)(cached + (8u << 20));
                            hakiospcie_tl("QMI probe: the calibration window %#llx starts %08x %08x %08x %08x\n",
                                iova + (8u << 20), cal[0], cal[1], cal[2], cal[3]);
                            for (unsigned off = 0; off + 4 <= (4u << 20); off += 4) {
                                if (cal[off / 4] == 0x464c457fu) {
                                    hakiospcie_tl("QMI probe: the calibration window holds an ELF header at %#llx\n",
                                        iova + (8u << 20) + off);
                                    break;
                                }
                            }
                        }
                    }
                }
            }
            if (wifi_m3_memory && wifi_m3_size) {
                volatile const uint32_t *dump = (volatile const uint32_t *)wifi_m3_memory;
                unsigned non_zero = 0, words = wifi_m3_size / 4u;
                hakiospcie_tl("QMI probe: the dump area %#llx starts %08x %08x %08x %08x %08x %08x %08x %08x\n",
                    wifi_m3_address, dump[0], dump[1], dump[2], dump[3], dump[4], dump[5], dump[6], dump[7]);
                for (unsigned w = 0; w < words; w++) { if (dump[w]) { non_zero++; } }
                hakiospcie_tl("QMI probe: the dump area holds %u non-zero words of %u\n", non_zero, words);
            }
            {
                vm_offset_t c20 = dma_space.control + 20 * 44;
                vm_offset_t c21 = dma_space.control + 21 * 44;
                hakiospcie_tl("QMI probe: IPCR ledger ch20 rp %#llx wp %#llx len %u | "
                    "ch21 rp %#llx wp %#llx len %u | host tx write %u read %u rx read %u write %u\n",
                    rd64(c20 + 28), rd64(c20 + 36), rd(c20, 20),
                    rd64(c21 + 28), rd64(c21 + 36), rd(c21, 20),
                    ipcr.tx_write, ipcr.tx_read, ipcr.rx_read, ipcr.rx_write);
            }
            hakiospcie_tl("QMI probe: SMMU fault status %#x far %#llx, MHI status %#x EE %#x\n",
                rd(dma_space.cb, 0x58), rd64(dma_space.cb + 0x60), rd(bar, 0x12c), rd(bar, 0x128));
            for (unsigned i = 8; i < 20; i++) {
                volatile struct hakiospcie_mhi_element *tre = (void *)(dma_space.control + 0x3800 + i * 16);
                hakiospcie_tl("QMI probe: rx ring slot %u word0 %#x word1 %#x pointer %#llx\n",
                    i, tre->word0, tre->word1, (unsigned long long)tre->pointer);
            }
            hakiospcie_tl("QMI probe: rx ring later slot 20 word0 %#x word1 %#x pointer %#llx, "
                "slot 40 word0 %#x pointer %#llx\n",
                ((volatile struct hakiospcie_mhi_element *)(void *)(dma_space.control + 0x3800 + 20 * 16))->word0,
                ((volatile struct hakiospcie_mhi_element *)(void *)(dma_space.control + 0x3800 + 20 * 16))->word1,
                (unsigned long long)((volatile struct hakiospcie_mhi_element *)(void *)(dma_space.control + 0x3800 + 20 * 16))->pointer,
                ((volatile struct hakiospcie_mhi_element *)(void *)(dma_space.control + 0x3800 + 40 * 16))->word0,
                (unsigned long long)((volatile struct hakiospcie_mhi_element *)(void *)(dma_space.control + 0x3800 + 40 * 16))->pointer);

        }
    }
    if (ok) { hakiospcie_tl("wifi-pcie: stage 22 QCA6490 major-1 ath11k startup completed\n"); }
    return ok;
}
/* HAKIOS: after the off the firmware stops servicing MHI as well as QMI, so a
 * channel rebuild cannot bring it back. Do what the cold boot does in stages
 * 17-20, without touching PCIe, PHY or power: MHI reset, BHI prefix transfer,
 * MHI contexts and M0, BHIE full image, then the IPCR handshake. */
static bool power_root(unsigned step);

static bool mhi_probe(unsigned step);
static bool power_root(unsigned step);

unsigned
hakios_qmi_full_restart_wanted(void)
{
    return (wifi_full_restart);
}

/* Cold re-attach: stop restores every register we saved and drops WLAN_EN, so
 * the endpoint loses power; power_root(16) then brings rails, clocks, resets,
 * PARF, the PHY, the link, the endpoint config, the SMMU and the windows back
 * from scratch, and mhi_probe(20) loads the firmware and opens IPCR. */
int
hakios_qmi_full_restart(void)
{
    restart_keep = 1;
    if (wifi_reglog) { reg_log_all = 1; reg_log_writes = 0; }   /* hakios-reglog-knob */
    hakiospcie_tl("QMI probe: the second boot's register log begins (EE %#x)\n", rd(bar, 0x128));
    if (!dma_space.owned) { return 0; }
    qmi_second_boot = true;
    hakiospcie_tl("QMI probe: second boot host_cap cal_done %u\n", hakios_qmi_cal_done());
    /* The vendor requests an MHI reset before cutting endpoint power. Waiting
     * for READY and clearing BHI_INTVEC prevents the old DMA state surviving. */
    if (wifi_syserr) {
        hakiospcie_tl("QMI probe: MHI reset before the power cycle: ctrl %#x status %#x ee %#x BHI %#x\n",
            rd(bar, 0x38), rd(bar, 0x48), rd(bar, 0x128), rd(bar, 0x12c));
        wr(bar + 0x38, rd(bar, 0x38) | 2u);
        unsigned reset_waits = 0;
        while ((rd(bar, 0x38) & 2u) && reset_waits < 1000) {
            pause_us(1000);
            reset_waits++;
        }
        wr(bar + 0x120, 0);
        unsigned ready_waits = 0;
        uint32_t ee = rd(bar, 0x128);
        if (ee != 0u && ee != 5u && ee != 6u) {
            while (!(rd(bar, 0x48) & 1u) && ready_waits < 1000) {
                pause_us(1000);
                ready_waits++;
            }
        }
        hakiospcie_tl("QMI probe: MHI reset complete: reset_waits %u ready_waits %u ctrl %#x status %#x ee %#x BHI %#x intvec %#x\n",
            reset_waits, ready_waits, rd(bar, 0x38), rd(bar, 0x48), rd(bar, 0x128),
            rd(bar, 0x12c), rd(bar, 0x120));
    }
    if (wifi_relaunch) {
        /* The vendor stack never touches PERST between its two firmware boots:
         * it writes MHICTRL 0x402 (bit 10 | bit 1), drains the doorbells and
         * clears BHICTRL, then sends the prefix over the still-live link. */
        hakiospcie_tl("QMI probe: relaunching the firmware over the live link: ctrl %#x status %#x ee %#x BHI %#x\n",
            rd(bar, 0x38), rd(bar, 0x48), rd(bar, 0x128), rd(bar, 0x100));
        mhi_write_address(mhi.channel_db + 20 * 8, 0);
        mhi_write_address(mhi.channel_db + 21 * 8, 0);
        mhi_write_address(mhi.channel_db + 127 * 8, 0);
        pause_us(1000);
        wr(bar + 0x38, 0x402u);
        /* The vendor's relaunch writes 0x402 and then goes on to the BHI prefix
         * 400 ms later, so the device has to reach PBL (EE 0) on its own. Poll
         * for it instead of sampling once after 5 ms. */
        for (unsigned i = 0; i < 100; i++) {
            hakiospcie_tl("QMI probe: relaunch +%u ms: ctrl %#x status %#x ee %#x BHI %#x\n",
                i * 10, rd(bar, 0x38), rd(bar, 0x48), rd(bar, 0x128), rd(bar, 0x100));
            if ((rd(bar, 0x128) & 0x3fu) == 0u) { break; }
            pause_us(10000);
        }
        wr(bar + 0x100, 0);
        pause_us(1000);
        hakiospcie_tl("QMI probe: after the BHICTRL clear: ctrl %#x status %#x ee %#x BHI %#x\n",
            rd(bar, 0x38), rd(bar, 0x48), rd(bar, 0x128), rd(bar, 0x100));
        /* The reset bit written above must be released, otherwise the device
         * never leaves the reset state: the vendor's own trace ends its
         * relaunch by writing 0x200 into MHICTRL. */
        wr(bar + 0x38, 0x200u);
        for (unsigned r = 0; r < 300; r++) {
            if (rd(bar, 0x48) & 1u) { break; }
            pause_us(1000);
        }
        hakiospcie_tl("QMI probe: after the reset release: ctrl %#x status %#x ee %#x BHI %#x\n",
            rd(bar, 0x38), rd(bar, 0x48), rd(bar, 0x128), rd(bar, 0x100));
        goto after_power;
    }
    if (wifi_keep_pool) {
        hakiospcie_tl("QMI probe: the pool and its two windows are kept across the re-attach\n");
    }
    hakiospcie_tl("QMI probe: taking the station down for a cold re-attach\n");
    qrtr_keep_ports = true;
    hakiospcie_wifi_stop();
    /* The SoC core is not power cycled by PERST. WLAN_EN on GPIO 64 is what
     * gates its own supply switch, so drive it low explicitly (stop only
     * restored the pin, which leaves the net to its pull) and hold the station
     * dark long enough for the switch to discharge. */
    wr(pins + 64 * 0x1000, (rd(pins, 64 * 0x1000) & ~0x3ffu) | 0x303);
    wr(pins + 64 * 0x1000 + 4, rd(pins, 64 * 0x1000 + 4) & ~2u);
    pause_us(3000000);
    hakiospcie_tl("QMI probe: WLAN_EN held low for 3000 ms (level %#x)\n",
        rd(pins, 64 * 0x1000 + 4) & 2u);
    if (wifi_rail_cycle) {
        /* The SoC core only resets when its own rails fall; PERST and WLAN_EN
         * do not touch it, which is why the second firmware boot aborted into
         * EE 3. Drop the six stage-9 rails and the two PCIe rails for a second,
         * then let power_root() vote them back up. */
        static const struct { const char *name; unsigned mv; } cycle[] = {
            { "smpc1", 1880 }, { "smpb12", 1350 }, { "smpe2", 950 }, { "smpb11", 950 },
            { "smpb10", 1800 }, { "ldoe7", 2800 }, { "ldob5", 880 }, { "ldob6", 1200 },
        };
        unsigned off = 0;
        for (unsigned i = 0; i < sizeof(cycle) / sizeof(cycle[0]); i++) {
            if (hakiospcie_radio_supply_off(cycle[i].name, cycle[i].mv)) { off++; }
        }
        hakiospcie_tl("QMI probe: %u of 8 WLAN rails dropped for the power cycle\n", off);
        pause_us(1000000);
    }
    wifi_forced_relink = 1;
    /* stage 16 is the deliberate guard-page probe: it leaves the BHI engine in
     * a failed-transfer state, after which it refuses a real image (EE stays 0).
     * The SMMU ownership was already proven at cold boot, so stop at 15. */
    bool up = power_root(15);
    wifi_forced_relink = 0;
    hakiospcie_tl("QMI probe: the cold re-attach came back %u\n", up);
    if (!up) { return 0; }
    restart_keep = 0;
after_power:
    /* The vendor's second cycle runs a fresh QMI session: the one-shot
     * injections must be armed again, otherwise the firmware never sees
     * its 0x33 before the wlan config (mission was refused without it on
     * the first boot). */
    mac_done = 0;   /* re-armed for the second boot */
/* the second boot must not inherit the first session's cursors */
memset(&ipcr, 0, sizeof(ipcr));
hakiospcie_tl("wifi-pcie: ipcr state cleared for the second boot\n");
	/* Every one-shot extra below fired on the first boot; the second boot needs
	 * its own copy (the vendor sends MSA ready/info again on its second cycle). */
	tail_done = 0;
	msa_first_done = 0;
	msa_info_done = 0;
	msa_done = 0;
	calrep_done = 0;
	cal_download_done = 0;
	hakiospcie_tl("wifi-pcie: the one-shot QMI extras are armed again for the second boot\n");

    /* a freshly powered endpoint is at EE 0; the 512 KB BHI prefix is what
     * moves it to EE 1 (SBL), which mhi_ready() insists on */
    /* stage 16's guard probe leaves a deliberate translation fault recorded
     * in this context; clear it (write one to the fault bits) so the BHI
     * transfer is not refused by the stale fault. */
    uint32_t fsr = rd(dma_space.cb, 0x58);
    if (fsr & WIFI_FSR_FAULT) {
        hakiospcie_tl("QMI probe: clearing the stale context fault %#x before the BHI prefix\n", fsr);
        wr(dma_space.cb + 0x58, fsr & WIFI_FSR_FAULT);
    }
    uint32_t gfsr = rd(dma_space.mmio, 0x48);
    if (gfsr) {
        hakiospcie_tl("QMI probe: clearing the stale SMMU global fault %#x\n", gfsr);
        wr(dma_space.mmio + 0x48, gfsr);
    }
    /* The stop freed every DMA allocation, the 45 MB radio pool included, so
     * the firmware's DDR windows are unmapped and the pool pointer dangles.
     * Give the second boot its own fresh pool at the same two windows. */
    bool windows = true;
    if (wifi_keep_pool) {
        hakiospcie_tl("QMI probe: the radio windows after the re-attach: kept at %#llx\n",
            (unsigned long long)radio_pool_iova);
    } else {
        radio_pool_size = 0; mem_host_ready = 0;
        radio_pool_memory = 0; radio_pool_iova = 0;
        windows = radio_windows_prepare();
        hakiospcie_tl("QMI probe: the radio windows after the re-attach: %s\n",
            windows ? "fresh" : "failed");
    }
    if (dma_space.extra) {
        memset((void *)dma_space.extra, 0, WIFI_MHI_SIZE);
        if (!dma_space.extra_physical) { dma_flush(dma_space.extra, WIFI_MHI_SIZE); }
        hakiospcie_tl("QMI probe: the kept arena is zeroed again (%u bytes)\n", (unsigned)WIFI_MHI_SIZE);
    }
    if (wifi_pool_zero && radio_pool_memory != 0) {
        /* The firmware keeps its BDF, its heap and its own runtime state in the
         * two DDR windows respond_mem hands it. A second boot that sees the
         * previous run's state aborts into RDDM, so give it a fresh DDR. */
        memset((void *)radio_pool_memory, 0, 0x980000);
        hakiospcie_tl("QMI probe: the radio's first %u bytes are zeroed for a fresh DDR\n", 0x980000u);
    }
    if (windows) {
        hakios_qmi_cal_restore();
    }
    hakiospcie_tl("QMI probe: re-sending the BHI prefix after the re-attach: EE %#x\n",
        rd(bar, 0x128));
    if (!firmware_probe()) {
        hakiospcie_tl("QMI probe: the BHI prefix did not take after the re-attach: EE %#x\n",
            rd(bar, 0x128));
        return 0;
    }
    hakiospcie_tl("QMI probe: the BHI prefix is in: EE %#x status %#x; loading the full image\n",
        rd(bar, 0x128), rd(bar, 0x12c));
    hakiospcie_tl("QMI probe: MHI preconditions: ctrl 0x38 %#x status 0x48 %#x ee 0x128 %#x dma %u\n",
        rd(bar, 0x38), rd(bar, 0x48), rd(bar, 0x128), dma_space.control != 0);
    bool reattached = mhi_probe(20);
    /* Watch the second boot settle: a firmware that aborts here reports it
     * through the execution environment and the BHI status word. */
    for (unsigned i = 0; i < 20; i++) {
        hakiospcie_tl("QMI probe: second boot +%u ms: EE %#x MHISTATUS %#x BHISTATUS %#x BHIEXEC %#x BHICTRL %#x FSR %#x\n",
            i * 100, rd(bar, 0x128), rd(bar, 0x48), rd(bar, 0x12c), rd(bar, 0x224),
            rd(bar, 0x100), rd(dma_space.cb, 0x58));
        pause_us(100000);
    }
    if (!reattached) {
        hakiospcie_tl("QMI probe: the firmware load or the IPCR handshake failed\n");
        return 0;
    }
    /* start a pump thread unconditionally: the teardown leaves the flag set. */
    {
        driver_runtime.wanted = true;
        driver_runtime.failed = false;
        driver_runtime.running = true;
        if (hakiospcie_lx_os_thread("wifi-mhi-again", driver_worker, NULL)) {
            hakiospcie_tl("wifi-pcie: the MHI event pump runs again for the second boot\n");
        }
    }
    /* The stop path detaches the QRTR router and the QMI transport; the second
     * boot needs them back before anything can be sent. */
    if (qrtr_send_saved != NULL && hakios_qrtr_attach(qrtr_send_saved)) {
        hakiospcie_tl("wifi-pcie: the QRTR router is attached again for the second boot\n");
    }
    if (ipcr.service_port != 0) {
        hakios_qmi_adopt_peer(ipcr.service_node, ipcr.service_port);
        hakiospcie_tl("wifi-pcie: the QMI session follows the radio to node %u port %#x\n",
            ipcr.service_node, ipcr.service_port);
    }
    qrtr_keep_ports = false;
    hakiospcie_tl("QMI probe: the station is up again: EE %#x WLFW %u rx %u\n",
        rd(bar, 0x128), ipcr.service_port != 0, ipcr.rx_packets);
    return 1;
}

int
hakios_qmi_redownload(void)
{
	if (!dma_space.owned || !bar) { return 0; }
#define REVIVE_STATE(tag) hakiospcie_tl("QMI probe: %s: EE %#x MHIstatus %#x MHICTRL %#x BHICTRL %#x BHISTATUS %#x BHIEXEC %#x\n", \
	tag, rd(bar, 0x128), rd(bar, 0x48), rd(bar, 0x38), rd(bar, 0x100), rd(bar, 0x12c), rd(bar, 0x128))
	REVIVE_STATE("before the re-download");
	uint32_t bhic = rd(bar, 0x100);
	wr(bar + 0x100, bhic & ~1u);
	pause_us(1000);
	REVIVE_STATE("BHICTRL low");
	wr(bar + 0x38, rd(bar, 0x38) | 2u);
	pause_us(1000);
	REVIVE_STATE("MHICTRL reset");
	wr(bar + 0x100, bhic | 1u);
	pause_us(1000);
	REVIVE_STATE("BHICTRL high");
	wr(bar + 0x100, bhic & ~1u);
	wr(bar + 0x38, rd(bar, 0x38) & ~2u);
	pause_us(2000);
	REVIVE_STATE("after the resets");
	if (rd(bar, 0x128) != 0 && wifi_relink && perst_saved) {
		/* The execution environment only clears on a PERST, and after a PERST
		 * the root complex has to be brought up again from stage 5. Replay
		 * the root bring-up with the two safety guards lifted, stop at
		 * stage 10 (link up), then redo the firmware load as stages 17-20 do. */
		hakiospcie_tl("QMI probe: raising PERST and replaying the root bring-up\n");
		wr(pins + 94 * 0x1000 + 4, perst_io & ~2u);
		pause_us(20000);
		wifi_forced_relink = 1;
		bool relinked = power_root(10);
		if (!relinked) {
			/* Stage 10 only waits half a second for the link. Give the
			 * endpoint longer and nudge the LTSSM enable as we go. */
			for (unsigned i = 0; i < 200; i++) {
				change_parf(0x1b0, rd(parf, 0x1b0) | (1u << 8));
				pause_us(10000);
				if ((rd(dbi, 0xf28) & (1u << 10)) && (rd(dbi, 0x80) & (1u << 29))) {
					relinked = true; break;
				}
			}
			hakiospcie_tl("QMI probe: the long link wait came back %u ELBI %#x status %#x\n",
			    relinked, rd(dbi, 0xf28), rd(dbi, 0x80));
		}
		hakiospcie_tl("QMI probe: the root bring-up came back %u: EE %#x chip %#x link %#x\n",
		    relinked, rd(bar, 0x128), rd(bar, 0x224), rd(dbi, 0x80));
		wifi_forced_relink = 0;
		if (!relinked) {
			hakiospcie_tl("QMI probe: the root did not come back after the PERST\n");
			return 0;
		}
	}
	if (rd(bar, 0x128) != 0) {
		hakiospcie_tl("QMI probe: the firmware did not fall back into the boot loader\n");
		return 0;
	}
#undef REVIVE_STATE
	if (!firmware_probe()) {
		hakiospcie_tl("QMI probe: the BHI prefix transfer failed\n");
		return 0;
	}
	if (!mhi_ready()) {
		hakiospcie_tl("QMI probe: the MHI contexts did not come up\n");
		return 0;
	}
	if (!mhi_full_firmware()) {
		hakiospcie_tl("QMI probe: the full firmware image failed\n");
		return 0;
	}
	if (!ipcr_probe(20)) {
		hakiospcie_tl("QMI probe: the IPCR handshake failed after the re-download\n");
		return 0;
	}
	hakiospcie_tl("QMI probe: the firmware is back: EE %#x WLFW %u instance %u rx %u\n",
	    rd(bar, 0x128), ipcr.service_port != 0, ipcr.service_instance, ipcr.rx_packets);
	return 1;
}

static bool mhi_probe(unsigned step) {
    if (!mhi_ready()) { return false; }
    if (step == 18) { return true; }
    if (!mhi_full_firmware()) { return false; }
    if (step == 19) { return true; }
    if (wifi_boot2_wait) {
        unsigned waited = 0;
        while (waited <= wifi_boot2_wait) {
            hakiospcie_tl("wifi-pcie: second boot settle +%u ms: EE %#x MHI %#x BHIE %#x\n",
                waited, rd(bar, 0x128), rd(bar, 0x48), rd(bar, 0x224));
            if ((rd(bar, 0x128) & 0x3fu) != 2u) { break; }
            hakios_qmi_pause(100);
            waited += 100;
        }
    }

    if (!ipcr_probe(step)) { return false; }
    return step < 22 || driver_probe();
}

static bool power_root(unsigned step) {
    printf("wifi-pcie: POWERROOT step %u forced %u\n", step, wifi_forced_relink);
    /* Do not reset a root complex inherited in use, unless a warm restart
     * after the calibration off asked for exactly that. */
    if (!(rd(gcc, 0x6b024) & (1u << 31)) && !wifi_forced_relink) {
        wifi_status_error = "root-clocked";
        hakiospcie_tl("wifi-pcie: root already clocked; refusing reset/power experiment\n");
        return false;
    }
    if (!hakiospcie_radio_supply_on("ldob6", 1200)) {
        hakiospcie_tl("wifi-pcie: stage 2 rail ldob6 1200 mV was refused\n");
        return false;
    }
    if (!hakiospcie_radio_supply_on("ldob5", 880)) {
        hakiospcie_tl("wifi-pcie: stage 2 rail ldob5 880 mV was refused\n");
        return false;
    }
    hakiospcie_tl("wifi-pcie: stage 2 rails complete\n");
    if (step == 2) { return true; }
    change_gcc(0x52128, 1, 0); /* PCIe0's votable power domain */
    if (!wait_mask(gcc, 0x6b004, 1u << 31, 1u << 31)) { return false; }
    change_gcc(0x6b004, 1u << 11, 1u << 11); /* retain flip-flops */
    hakiospcie_tl("wifi-pcie: stage 3 power-domain complete\n");
    if (step == 3) { return true; }
    change_gcc(0x6b054, 3, 0); /* gcc_parent_map_4: external PHY PIPE */
    /* AUX = XO / 1, no M/N mode; preserve other RCG fields. */
    change_gcc(0x6b05c, 0x371f, 1);
    wr(gcc + 0x6b058, rd(gcc, 0x6b058) | 1);
    if (!wait_mask(gcc, 0x6b058, 1, 0)) { return false; }
    change_gcc(0x52000, (1u << 11) | (1u << 12) | (1u << 18) | (1u << 19) | (1u << 22),
        (1u << 11) | (1u << 12) | (1u << 18) | (1u << 19) | (1u << 22));
    change_gcc(0x8c004, 1, 1); /* root refclk, present in device clock list */
    change_gcc(0x52008, 0x2f, 0x2f); /* cfg, master, slave, aux, q2a; no PIPE */
    if (!wait_mask(gcc, 0x6b024, 1u << 31, 0) || !wait_mask(gcc, 0x6b014, 1u << 31, 0) ||
        !wait_mask(gcc, 0x6b028, 1u << 31, 0) || !wait_mask(gcc, 0x6b038, 1u << 31, 0)) { return false; }
    hakiospcie_tl("wifi-pcie: stage 4 clocks complete M/S/CFG %#x/%#x/%#x\n",
        rd(gcc, 0x6b01c), rd(gcc, 0x6b014), rd(gcc, 0x6b024));
    if (step == 4) { return true; }
    perst_cfg = rd(pins, 94 * 0x1000); perst_io = rd(pins, 94 * 0x1000 + 4);
    perst_saved = true;
    wr(pins + 94 * 0x1000 + 4, perst_io & ~2u);
    wr(pins + 94 * 0x1000, (perst_cfg & ~0x3fcu) | (1u << 9));
    pause_us(1000); /* hold the endpoint in reset throughout these probes */
    change_gcc(0x6b000, 1, 1); pause_us(1000); change_gcc(0x6b000, 1, 0);
    change_gcc(0x6c01c, 1, 1); pause_us(1000); change_gcc(0x6c01c, 1, 0);
    hakiospcie_tl("wifi-pcie: stage 5 resets complete\n");
    if (step == 5) { return true; }
    parf = ml_io_map_unmappable(0x1c00000, 0x3000, VM_WIMG_IO);
    dbi = ml_io_map_unmappable(0x60000000, 0x2000, VM_WIMG_IO);
    if (!parf || !dbi) { return false; }
    hakiospcie_tl("wifi-pcie: stage 6 reading PARF first %#x\n", rd(parf, 0));
    /* pci-msm.c initializes PARF routing BEFORE any DesignWare DBI access. */
    change_parf(0x1000, 4); /* root complex mode */
    change_parf(0x40, rd(parf, 0x40) & ~1u); /* PCIe clocks/reset path */
    change_parf(0x350, 0); /* DBI base */
    change_parf(0, 0x365e);
    change_parf(0x174, rd(parf, 0x174) | (1u << 4));
    change_parf(0x358, 0x4000000);
    change_parf(0x1a8, rd(parf, 0x1a8) | (1u << 31));
    hakiospcie_tl("wifi-pcie: stage 6 controller routing complete; DBI not yet read\n");
    if (step == 6) { return true; }
    phy = ml_io_map_unmappable(0x1c06000, 0x2000, VM_WIMG_IO);
    if (!phy) { return false; }
    hakiospcie_tl("wifi-pcie: stage 7 programming board PHY sequence\n");
    phy_started = true;
    for (unsigned i = 0; i < sizeof(hakiospcie_pcie_phy) / sizeof(hakiospcie_pcie_phy[0]); i++) {
        wr(phy + hakiospcie_pcie_phy[i].offset, hakiospcie_pcie_phy[i].value);
    }
    pause_us(1000);
    change_gcc(0x52008, 1u << 4, 1u << 4);
    if (!wait_mask(phy, 0x214, 1u << 6, 0)) { return false; }
    hakiospcie_tl("wifi-pcie: stage 7 PHY ready status %#x PIPE %#x; PERST held low\n", rd(phy, 0x214), rd(gcc, 0x6b030));
    if (step == 7) { return true; }
    uint32_t id = rd(dbi, 0);
    hakiospcie_tl("wifi-pcie: powered root id %#x command %#x link %#x PARF %#x\n",
        id, rd(dbi, 4), rd(dbi, 0x80), rd(parf, 0));
    if (id != 0x010c17cb) { return false; }
    if (step == 8) { return true; }
    /* CNSS QCA6490: keep BT unchanged; refuse to disturb an enabled radio. */
    if (((rd(pins, 64 * 0x1000 + 4) | rd(pins, 65 * 0x1000 + 4)) & 1) && !wifi_forced_relink) {
        hakiospcie_tl("wifi-pcie: radio already enabled; refusing shared power experiment\n");
        return false;
    }
    /* Board supply phandles -> RPMh resource names, from its regulator nodes. */
    if (!hakiospcie_radio_supply_on("smpb10", 1800) || !hakiospcie_radio_supply_on("ldoe7", 2800) ||
        !hakiospcie_radio_supply_on("smpe2", 950) || !hakiospcie_radio_supply_on("smpb11", 950) ||
        !hakiospcie_radio_supply_on("smpc1", 1880) || !hakiospcie_radio_supply_on("smpb12", 1350)) { return false; }
    radio_cfg = rd(pins, 64 * 0x1000); radio_io = rd(pins, 64 * 0x1000 + 4);
    clkreq_cfg = rd(pins, 95 * 0x1000); clkreq_io = rd(pins, 95 * 0x1000 + 4);
    radio_started = true;
    wr(pins + 95 * 0x1000, (clkreq_cfg & ~0x3ffu) | 7); /* alt1, pull-up, 2 mA input */
    pause_us(100000); /* required after BT_EN is observed low */
    wr(pins + 64 * 0x1000 + 4, radio_io | 2);
    wr(pins + 64 * 0x1000, (radio_cfg & ~0x3ffu) | 0x303); /* GPIO, pull-up, 10 mA output */
    pause_us(1000);
    if (!(rd(pins, 64 * 0x1000 + 4) & 1)) { return false; }
    hakiospcie_tl("wifi-pcie: stage 9 radio rails and WLAN_EN ready; PERST held low\n");
    if (step == 9) { return true; }
    /* Gen1 bring-up first. Status bits use W1C: modify only the low control half. */
    change_dbi(0xa0, (rd(dbi, 0xa0) & ~0xfu) | 1, true);
    change_dbi(0x80, rd(dbi, 0x80) & ~3u, true); /* no ASPM until power management exists */
    pause_us(10000);
    wr(pins + 94 * 0x1000 + 4, rd(pins, 94 * 0x1000 + 4) | 2);
    pause_us(1000);
    link_started = true;
    change_parf(0x1b0, rd(parf, 0x1b0) | (1u << 8));
    bool linked = false;
    for (unsigned i = 0; i < 100; i++) {
        if ((rd(dbi, 0xf28) & (1u << 10)) && (rd(dbi, 0x80) & (1u << 29))) { linked = true; break; }
        pause_us(5000);
    }
    hakiospcie_tl("wifi-pcie: link %s ELBI %#x status %#x LTSSM %#x\n",
        linked ? "up" : "timeout", rd(dbi, 0xf28), rd(dbi, 0x80), rd(parf, 0x1b0));
    if (!linked) { return false; }
    hakiospcie_tl("wifi-pcie: stage 10 PCIe link ready; DMA disabled\n");
    if (step == 10) { return true; }
    config = ml_io_map_unmappable(0x60100000, 0x1000, VM_WIMG_IO);
    if (!config || (rd(dbi, 0x1004) & (1u << 31))) { return false; }
    change_dbi(0x18, (rd(dbi, 0x18) & 0xff000000u) | 0x010100, false);
    for (unsigned i = 0; i < 7; i++) { iatu_values[0][i] = rd(dbi, 0x1000 + 4 * i); }
    iatu_count = 1;
    wr(dbi + 0x1004, 0);
    wr(dbi + 0x1000, 4); /* outbound CFG0, bus 1/device 0/function 0 */
    wr(dbi + 0x1008, 0x60100000); wr(dbi + 0x100c, 0);
    wr(dbi + 0x1010, 0x60100fff); wr(dbi + 0x1014, 0x01000000); wr(dbi + 0x1018, 0);
    wr(dbi + 0x1004, 1u << 31);
    if (!wait_mask(dbi, 0x1004, 1u << 31, 1u << 31)) { return false; }
    pause_us(1000);
    uint32_t endpoint = rd(config, 0), command = rd(config, 4), revision = rd(config, 8);
    hakiospcie_tl("wifi-pcie: endpoint id %#x command %#x class/revision %#x\n", endpoint, command, revision);
    if (endpoint != 0x110317cb || (command & 4)) { return false; }
    if (step == 11) { return true; }
    if (rd(dbi, 0x1204) & (1u << 31)) { return false; }
    bar = ml_io_map_unmappable(0x60400000, 0x200000, VM_WIMG_IO);
    if (!bar) { return false; }
    bar0_old = rd(config, 0x10); bar1_old = rd(config, 0x14); endpoint_command_old = command & 0xffff;
    if ((bar0_old & 7) != 4) { /* Known board BAR0 is 64-bit memory. */
        hakiospcie_tl("wifi-pcie: unexpected BAR type %#x; mapping refused\n", bar0_old & 15);
        return false;
    }
    bar_saved = true;
    wr(config + 0x10, 0x60400000 | (bar0_old & 15)); wr(config + 0x14, 0);
    change_dbi(0x20, 0x60506040, false); /* bridge window 0x60400000..0x605fffff */
    change_dbi(4, (rd(dbi, 4) & ~4u) | 2, true); /* memory decode, no bus master */
    for (unsigned i = 0; i < 7; i++) { iatu_values[1][i] = rd(dbi, 0x1200 + 4 * i); }
    iatu_count = 2;
    wr(dbi + 0x1204, 0); wr(dbi + 0x1200, 0); /* outbound MEM */
    wr(dbi + 0x1208, 0x60400000); wr(dbi + 0x120c, 0); wr(dbi + 0x1210, 0x605fffff);
    wr(dbi + 0x1214, 0x60400000); wr(dbi + 0x1218, 0); wr(dbi + 0x1204, 1u << 31);
    if (!wait_mask(dbi, 0x1204, 1u << 31, 1u << 31)) { return false; }
    wr16(config + 4, (endpoint_command_old & ~4u) | 2);
    pause_us(1000);
    if (rd(config, 4) & 4) { return false; }
    uint32_t hw = rd(bar, 0x224), length = rd(bar, 0), version = rd(bar, 8);
    uint32_t bhi = rd(bar, 0x28), bhie = rd(bar, 0x2c), status = rd(bar, 0x48);
    hakiospcie_tl("wifi-pcie: BAR TCSR version %#x (major %u minor %#x) MHI len %#x version %#x status %#x BHI %#x BHIE %#x\n",
        hw, (hw >> 8) & 15, hw & 255, length, version, status, bhi, bhie);
    if (hw == 0 || hw == ~0u || !length || length == ~0u || !bhi || bhi > 0x1fff80 || (bhi & 3)) { return false; }
    /* Read only non-identifying boot state, never BHI serial/key-hash registers. */
    uint32_t ee = rd(bar, bhi + 0x28), boot_status = rd(bar, bhi + 0x2c);
    hakiospcie_tl("wifi-pcie: BHI execution environment %u status %#x; no firmware transfer\n", ee, boot_status);
    if (ee > 6) { return false; }
    hakiospcie_tl("wifi-pcie: stage 12 BAR/MHI registers readable; endpoint bus master disabled\n");
    if (step == 12) { return true; }
    vm_offset_t smmu = ml_io_map_unmappable(0x15000000, 0x2000, VM_WIMG_IO);
    if (!smmu) { return false; }
    uint32_t scr0 = rd(smmu, 0), idr0 = rd(smmu, 0x20), idr1 = rd(smmu, 0x24);
    unsigned matches = idr0 & 255, valid = 0, covering = 0;
    if (scr0 == ~0u || !matches || matches > 255) { return false; }
    hakiospcie_tl("wifi-pcie: Apps SMMU control %#x idr0 %#x idr1 %#x\n", scr0, idr0, idr1);
    for (unsigned i = 0; i < matches; i++) {
        uint32_t smr = rd(smmu, 0x800 + 4 * i), s2cr = rd(smmu, 0xc00 + 4 * i);
        bool wide = (scr0 & (1u << 3)) != 0;
        if (!(wide ? s2cr & (1u << 10) : smr & (1u << 31))) { continue; }
        valid++;
        uint32_t stream = smr & (wide ? 0xffff : 0x7fff), mask = (smr >> 16) & (wide ? 0xffff : 0x7fff);
        if (((stream ^ 0x1c01) & ~mask) == 0) {
            covering++;
            hakiospcie_tl("wifi-pcie: SMMU match %u stream %#x mask %#x s2cr %#x\n", i, stream, mask, s2cr);
        }
    }
    hakiospcie_tl("wifi-pcie: stage 13 SMMU survey complete; %u/%u matches used, %u cover endpoint; SMMU writes=0\n", valid, matches, covering);
    if (step == 13) { return true; }
    if (covering || !route_endpoint()) { return false; }
    hakiospcie_tl("wifi-pcie: power_root step %u at the SMMU decision (covering %u)\n", step, covering);
    if (step == 14) { return true; }
    /* a re-attach needs the extended (MHI arena + uncached control alias) DMA
     * setup even though it stops at stage 15, because the stop released it */
    wifi_status_error = "dma-prepare";
    bool dma_ok = dma_prepare(step >= 18 || wifi_forced_relink != 0);
    hakiospcie_tl("wifi-pcie: power_root step %u dma_prepare %d (extended %d)\n",
        step, (int)dma_ok, (int)(step >= 18 || wifi_forced_relink != 0));
    if (!dma_ok) { return false; }
    wifi_dma_ready = true;
    if (step == 15) { return true; }
    if (step == 16) { return dma_fault_probe(); }
    wifi_status_error = "rddm-vectors";
    if (!rddm_vec_prepare()) {
        hakiospcie_tl("wifi-pcie: continuing without the early RDDM receive vectors\n");
    }
    if (wifi_early && !wifi_memory_reserved) {
        wifi_status_error = "radio-pool";
        if (!radio_windows_prepare()) { return false; }
        wifi_memory_reserved = true;
        wifi_status_error = NULL;
        hakiospcie_tl("wifi-pcie: early low-memory DMA and radio pool reserved\n");
        return true;
    }
    if (!firmware_probe()) { return false; }
    return step == 17 || mhi_probe(step);
}
void
hakiospcie_wifi_init_early(void)
{
    unsigned early = 0;

    if (!PE_parse_boot_argn("wifi_early", &early, sizeof(early)) || !early) { return; }
    wifi_early_call = true;
    hakiospcie_wifi_init();
    wifi_early_call = false;
}

void hakiospcie_wifi_init(void) {
    unsigned mode = 0;
    bool have = PE_parse_boot_argn("hakiospcie_wifi", &mode, sizeof(mode));
    PE_parse_boot_argn("wifi_early", &wifi_early, sizeof(wifi_early));
    printf("wifi-pcie: init entered; the argument says %s %u\n", have ? "yes" : "no", mode);
    if (!have || !mode) { return; }
    if (!platform_is_lemonade()) {
        hakiospcie_tl("wifi-pcie: refused on another platform\n");
        return;
    }
    if (mode < 1 || mode > 24) {
        hakiospcie_tl("wifi-pcie: mode %u unsupported; no hardware access\n", mode);
        return;
    }
    if (mode >= 17) {
        unsigned guard_verified = 0;
        PE_parse_boot_argn("hakiospcie_dma_verified", &guard_verified, sizeof(guard_verified));
        if (guard_verified != 1) {
            hakiospcie_tl("wifi-pcie: firmware probe requires verified endpoint guard evidence\n");
            return;
        }
    }
    if (mode >= 2) {
        unsigned touch = 0, gpu = 0, cpu = 0, runtime = 0;
        PE_parse_boot_argn("touchscreen", &touch, sizeof(touch));
        PE_parse_boot_argn("gpu", &gpu, sizeof(gpu));
        PE_parse_boot_argn("cpufreq", &cpu, sizeof(cpu));
        PE_parse_boot_argn("hakiospcie_runtime", &runtime, sizeof(runtime));
        /* Component probes retain their isolation requirement. Only the full
         * station lifecycle in the explicit integrated runtime may coexist
         * with graphics and input; it still requires the DMA guard above. */
        if ((touch || gpu || cpu) && !(mode == 24 && runtime == 1)) {
            hakiospcie_tl("wifi-pcie: power probe refused alongside touch/GPU/CPU-policy work\n");
            return;
        }
        if (mode == 24 && runtime == 1)
            hakiospcie_tl("wifi-pcie: integrated station runtime enabled\n");
    }
    PE_parse_boot_argn("wifi_mem_empty", &wifi_mem_empty, sizeof(wifi_mem_empty));
    PE_parse_boot_argn("wifi_seg0", &wifi_seg0, sizeof(wifi_seg0));
    PE_parse_boot_argn("wifi_seg1", &wifi_seg1, sizeof(wifi_seg1));
    PE_parse_boot_argn("wifi_mem_wait", &wifi_mem_wait, sizeof(wifi_mem_wait));
    PE_parse_boot_argn("wifi_qrtr_resume", &wifi_qrtr_resume, sizeof(wifi_qrtr_resume));
	PE_parse_boot_argn("wifi_credit", &wifi_credit, sizeof(wifi_credit));
	PE_parse_boot_argn("wifi_grant", &wifi_grant, sizeof(wifi_grant));
    PE_parse_boot_argn("wifi_feature_list", &wifi_feature_list, sizeof(wifi_feature_list));
    PE_parse_boot_argn("wifi_mode_nowait", &wifi_mode_nowait, sizeof(wifi_mode_nowait));
    PE_parse_boot_argn("wifi_cal_first", &wifi_cal_first, sizeof(wifi_cal_first));
    PE_parse_boot_argn("wifi_boot2_wait", &wifi_boot2_wait, sizeof(wifi_boot2_wait));
    PE_parse_boot_argn("wifi_boot2_bare", &wifi_boot2_bare, sizeof(wifi_boot2_bare));
    PE_parse_boot_argn("wifi_vendor_windows", &wifi_vendor_windows, sizeof(wifi_vendor_windows));
    PE_parse_boot_argn("wifi_cal_restore", &wifi_cal_restore, sizeof(wifi_cal_restore));
    PE_parse_boot_argn("wifi_off_before", &wifi_off_before, sizeof(wifi_off_before));
    PE_parse_boot_argn("wifi_mission_retry", &wifi_mission_retry, sizeof(wifi_mission_retry));
    PE_parse_boot_argn("wifi_ceq40", &wifi_ceq40, sizeof(wifi_ceq40));
    PE_parse_boot_argn("wifi_mode_raw", &wifi_mode_raw, sizeof(wifi_mode_raw));
    PE_parse_boot_argn("wifi_mac_cal", &wifi_mac_cal, sizeof(wifi_mac_cal));
    PE_parse_boot_argn("wifi_boot2_cal", &wifi_boot2_cal, sizeof(wifi_boot2_cal));
	PE_parse_boot_argn("wifi_cal_delay", &wifi_cal_delay, sizeof(wifi_cal_delay));
	PE_parse_boot_argn("wifi_rereg_delay", &wifi_rereg_delay, sizeof(wifi_rereg_delay));
	PE_parse_boot_argn("wifi_full_restart", &wifi_full_restart, sizeof(wifi_full_restart));
    PE_parse_boot_argn("wifi_relaunch", &wifi_relaunch, sizeof(wifi_relaunch));
    PE_parse_boot_argn("wifi_keep_pool", &wifi_keep_pool, sizeof(wifi_keep_pool));
    PE_parse_boot_argn("wifi_rail_cycle", &wifi_rail_cycle, sizeof(wifi_rail_cycle));
	PE_parse_boot_argn("wifi_pool_zero", &wifi_pool_zero, sizeof(wifi_pool_zero));
	PE_parse_boot_argn("wifi_mission_reinit", &wifi_mission_reinit, sizeof(wifi_mission_reinit));
    PE_parse_boot_argn("wifi_vendor_seq", &wifi_vendor_seq, sizeof(wifi_vendor_seq));
    PE_parse_boot_argn("wifi_vayu_seq", &wifi_vayu_seq, sizeof(wifi_vayu_seq));
	PE_parse_boot_argn("wifi_vendor_init", &wifi_vendor_init, sizeof(wifi_vendor_init));
	PE_parse_boot_argn("wifi_init_cmdid", &wifi_init_cmdid, sizeof(wifi_init_cmdid));
    PE_parse_boot_argn("wifi_mode_after", &wifi_mode_after, sizeof(wifi_mode_after));
	PE_parse_boot_argn("wifi_wmi_init_first", &wifi_wmi_init_first, sizeof(wifi_wmi_init_first));
	PE_parse_boot_argn("wifi_wmi_nowait", &wifi_wmi_nowait, sizeof(wifi_wmi_nowait));
	PE_parse_boot_argn("wifi_m3_at", &wifi_m3_at, sizeof(wifi_m3_at));
    PE_parse_boot_argn("wifi_relink", &wifi_relink, sizeof(wifi_relink));
    PE_parse_boot_argn("wifi_forced_relink", &wifi_forced_relink, sizeof(wifi_forced_relink));
    PE_parse_boot_argn("wifi_bdf_elf", &wifi_bdf_elf, sizeof(wifi_bdf_elf));
    PE_parse_boot_argn("wifi_skip_bdf", &wifi_skip_bdf, sizeof(wifi_skip_bdf));
    PE_parse_boot_argn("wifi_mem_align", &wifi_mem_align, sizeof(wifi_mem_align));
    PE_parse_boot_argn("wifi_qdss", &wifi_qdss, sizeof(wifi_qdss));
    PE_parse_boot_argn("wifi_qdss_at", &wifi_qdss_at, sizeof(wifi_qdss_at));
    PE_parse_boot_argn("wifi_qdss_size", &wifi_qdss_size, sizeof(wifi_qdss_size));
    if (wifi_qdss_size < 0x10000u) { wifi_qdss_size = 0x10000u; }
    PE_parse_boot_argn("wifi_rx_slots", &mhi_rx_slots, sizeof(mhi_rx_slots));
    PE_parse_boot_argn("wifi_db127", &wifi_db127, sizeof(wifi_db127));
	PE_parse_boot_argn("wifi_pings", &wifi_pings, sizeof(wifi_pings));
	PE_parse_boot_argn("wifi_mac", &wifi_mac, sizeof(wifi_mac));
	PE_parse_boot_argn("wifi_msa_ready", &wifi_msa_ready, sizeof(wifi_msa_ready));
    PE_parse_boot_argn("wifi_msa_post", &wifi_msa_post, sizeof(wifi_msa_post));
    PE_parse_boot_argn("wifi_scan_kb", &wifi_scan_kb, sizeof(wifi_scan_kb));
    PE_parse_boot_argn("wifi_rddm", &wifi_rddm, sizeof(wifi_rddm));
    PE_parse_boot_argn("wifi_rddm_vec", &wifi_rddm_vec, sizeof(wifi_rddm_vec));
    PE_parse_boot_argn("wifi_rddm_etb", &wifi_rddm_etb, sizeof(wifi_rddm_etb));
	PE_parse_boot_argn("wifi_msa_first", &wifi_msa_first, sizeof(wifi_msa_first));
	PE_parse_boot_argn("wifi_tail", &wifi_tail, sizeof(wifi_tail));
	PE_parse_boot_argn("wifi_msa_info", &wifi_msa_info, sizeof(wifi_msa_info));
	PE_parse_boot_argn("wifi_daemon_client", &wifi_daemon_client, sizeof(wifi_daemon_client));
	PE_parse_boot_argn("wifi_msa_try", &wifi_msa_try, sizeof(wifi_msa_try));
	PE_parse_boot_argn("wifi_cfg_topaz", &wifi_cfg_topaz, sizeof(wifi_cfg_topaz));
	PE_parse_boot_argn("wifi_cfg_noshadow", &wifi_cfg_noshadow, sizeof(wifi_cfg_noshadow));
	PE_parse_boot_argn("wifi_cfg_add13", &wifi_cfg_add13, sizeof(wifi_cfg_add13));
	PE_parse_boot_argn("wifi_cfg_dumprd", &wifi_cfg_dumprd, sizeof(wifi_cfg_dumprd));
	PE_parse_boot_argn("wifi_cal_download", &wifi_cal_download, sizeof(wifi_cal_download));
    PE_parse_boot_argn("wifi_cal_file", &wifi_cal_file, sizeof(wifi_cal_file));
    PE_parse_boot_argn("wifi_reglog", &wifi_reglog, sizeof(wifi_reglog));
    PE_parse_boot_argn("wifi_syserr", &wifi_syserr, sizeof(wifi_syserr));
	PE_parse_boot_argn("wifi_cal_report", &wifi_cal_report, sizeof(wifi_cal_report));
	PE_parse_boot_argn("wifi_cfg_vendor", &wifi_cfg_vendor, sizeof(wifi_cfg_vendor));
	PE_parse_boot_argn("wifi_cfg_shadow", &wifi_cfg_shadow, sizeof(wifi_cfg_shadow));
    PE_parse_boot_argn("wifi_no_return", &wifi_no_return, sizeof(wifi_no_return));
    PE_parse_boot_argn("wifi_m3dump", &wifi_m3dump, sizeof(wifi_m3dump));
    if (mhi_rx_slots < 8u || mhi_rx_slots > mhi_rx_slots) {
        mhi_rx_slots = mhi_rx_slots;
    }
    PE_parse_boot_argn("wifi_mem_build", &wifi_mem_build, sizeof(wifi_mem_build));
    PE_parse_boot_argn("wifi_mem_shift", &wifi_mem_shift, sizeof(wifi_mem_shift));
    PE_parse_boot_argn("wifi_mem_type", &wifi_mem_type, sizeof(wifi_mem_type));
    PE_parse_boot_argn("wifi_board_type", &wifi_board_type, sizeof(wifi_board_type));
    PE_parse_boot_argn("board_file_id_keep", &board_file_id_keep, sizeof(board_file_id_keep));
    PE_parse_boot_argn("wifi_board_strip", &wifi_board_strip, sizeof(wifi_board_strip));
    PE_parse_boot_argn("wifi_m3_info", &wifi_m3_info, sizeof(wifi_m3_info));
    PE_parse_boot_argn("wifi_tlv_report", &wifi_tlv_report, sizeof(wifi_tlv_report));
    PE_parse_boot_argn("wifi_skip_regdb", &wifi_skip_regdb, sizeof(wifi_skip_regdb));
    PE_parse_boot_argn("wifi_noregdb", &wifi_noregdb, sizeof(wifi_noregdb));
    PE_parse_boot_argn("wifi_noboard", &wifi_noboard, sizeof(wifi_noboard));
    PE_parse_boot_argn("wifi_ping", &wifi_ping, sizeof(wifi_ping));
    PE_parse_boot_argn("wifi_board_pace", &wifi_board_pace, sizeof(wifi_board_pace));
    PE_parse_boot_argn("wifi_board_elf", &wifi_board_elf, sizeof(wifi_board_elf));
    PE_parse_boot_argn("wifi_board_end", &wifi_board_end, sizeof(wifi_board_end));
    PE_parse_boot_argn("wifi_board_cap", &wifi_board_cap, sizeof(wifi_board_cap));
    PE_parse_boot_argn("board_total_constant", &board_total_constant, sizeof(board_total_constant));
    PE_parse_boot_argn("board_repeat_first", &board_repeat_first, sizeof(board_repeat_first));
    PE_parse_boot_argn("wifi_mem_real", &wifi_mem_real, sizeof(wifi_mem_real));
    PE_parse_boot_argn("wifi_a24", &wifi_a24, sizeof(wifi_a24));
	PE_parse_boot_argn("wifi_cal_done", &wifi_cal_done, sizeof(wifi_cal_done));
	PE_parse_boot_argn("wifi_ind_extra", &wifi_ind_extra, sizeof(wifi_ind_extra));
	PE_parse_boot_argn("wifi_revive", &wifi_revive, sizeof(wifi_revive));
	PE_parse_boot_argn("wifi_bdf_fixed", &wifi_bdf_fixed, sizeof(wifi_bdf_fixed));
	PE_parse_boot_argn("wifi_bdf_support", &wifi_bdf_support, sizeof(wifi_bdf_support));
	PE_parse_boot_argn("wifi_ctxdump", &wifi_ctxdump, sizeof(wifi_ctxdump));
	PE_parse_boot_argn("wifi_skip_cap", &wifi_skip_cap, sizeof(wifi_skip_cap));
	PE_parse_boot_argn("wifi_skip_m3", &wifi_skip_m3, sizeof(wifi_skip_m3));
        PE_parse_boot_argn("wifi_dump_pool", &wifi_dump_pool, sizeof(wifi_dump_pool));
        PE_parse_boot_argn("wifi_board_chunk", &wifi_board_chunk, sizeof(wifi_board_chunk));
        PE_parse_boot_argn("wifi_txn_skip", &wifi_txn_skip, sizeof(wifi_txn_skip));
    PE_parse_boot_argn("wifi_m3", &wifi_m3, sizeof(wifi_m3));
    PE_parse_boot_argn("wifi_fw", wifi_fw, sizeof(wifi_fw));
    hakiospcie_tl("wifi-pcie: begin PCIe/CNSS survey mode %u\n", mode);
    wifi_mode = mode;
    bool ok;
    if (wifi_early && !wifi_memory_reserved) {
        bool retry = wifi_early_attempted;

        wifi_early_attempted = true;
        if (wifi_dma_ready) {
            wifi_status_error = "rddm-vectors";
            if (!rddm_vec_prepare()) {
                hakiospcie_tl("wifi-pcie: continuing without the early RDDM receive vectors\n");
            }
            wifi_status_error = "radio-pool";
            ok = radio_windows_prepare();
            if (ok) {
                wifi_memory_reserved = true;
                wifi_status_error = NULL;
            }
        } else {
            wifi_status_error = "inspect";
            wifi_forced_relink = retry;
            ok = inspect();
            if (ok) { wifi_status_error = "power-root"; ok = power_root(mode); }
            wifi_forced_relink = 0;
        }
        if (!ok) {
            hakiospcie_tl("wifi-pcie: early low-memory reservation failed at %s\n",
                wifi_status_error != NULL ? wifi_status_error : "unknown");
            if (wifi_early_call) { return; }
        } else {
            hakiospcie_tl("wifi-pcie: early reservation complete; firmware waits for root\n");
            if (wifi_early_call) { return; }
        }
    }
    if (!wifi_early_call) {
        hakiospcie_tl("wifi-pcie: post-root status error %s reserved %u dma %u\n",
            wifi_status_error != NULL ? wifi_status_error : "none", wifi_memory_reserved, wifi_dma_ready);
    }
    if (wifi_memory_reserved) {
        wifi_status_error = "firmware";
        ok = firmware_probe();
        if (ok) { wifi_status_error = "mhi"; ok = mhi_probe(mode); }
        if (ok) { wifi_status_error = NULL; }
    } else if (!wifi_early) {
        ok = inspect();
        if (ok) { ok = power_root(mode); }
    }
    if (mode >= 2) {
        hakiospcie_tl("wifi-pcie: stage %u %s; networking not yet verified\n", mode, ok ? "passed" : "failed");
	hakiospcie_tl("QMI probe: vendor four record: cal %d calibration download %d ini %d cfg %d mission %d\n",
	    vs4[0], vs4[1], vs4[2], vs4[3], vs4[4]);
	hakios_qmi_step_dump();
	hakios_qmi_cfg_dump();
	hakios_qmi_ce_survey();
        if (!ok && mem_host_ready && mem_host_memory[0]) {
            /* The heap was handed over, so name the two windows rather than read
               them: a read through an uncached alias of live device memory is the
               one access that can take the machine with it, and it told us
               nothing the addresses do not. */
    if (wifi_ctxdump) {
        for (unsigned c = 20; c <= 21; c++) {
            volatile uint32_t *ctx = (void *)(dma_space.control + c * 44);

            hakiospcie_tl("ctxdump late ch%u: %#x %#x %#x %#x %#x %#x %#x %#x %#x %#x %#x\n",
                          c, ctx[0], ctx[1], ctx[2], ctx[3], ctx[4], ctx[5],
                          ctx[6], ctx[7], ctx[8], ctx[9], ctx[10]);
        }
        hakiospcie_tl("ctxdump ipcr tx %u/%u rx %u/%u con %u/%u/%u ret %u/%u/%u\n",
                      ipcr.tx_write, ipcr.tx_read, ipcr.rx_write, ipcr.rx_read,
                      mhi.consumed[0], mhi.consumed[1], mhi.consumed[2],
                      mhi.returned[0], mhi.returned[1], mhi.returned[2]);
    }

            hakiospcie_tl("QMI probe: the heap was at %#llx and the calibration window at %#llx\n",
                mem_host_iova[0], mem_host_iova[1]);
        }
        if (ok && mode == 24) {
            hakiospcie_tl("wifi-pcie: station offered to iOS; runtime kept until normal stop\n");
        } else {
            hakiospcie_wifi_stop();
        }
    }
}


/* ---- what this first step stands in for ---------------------------------------------------------------
 * The OnePlus 9 port carries its own QRTR router inside its Wi-Fi driver, and the Linux shim its ath11k
 * object links against. This tree's QRTR is the ops interface the modem offers (sys/hakios.qrtr.h) and the
 * ath11k object is not linked in yet, so these say what they are instead of failing silently.
 */

static lck_grp_t *pcie_group;
static lck_mtx_t *pcie_lock;

static void
pcie_lock_once(void)
{
	if (pcie_lock == NULL) {
		pcie_group = lck_grp_alloc_init("wifi-pcie", LCK_GRP_ATTR_NULL);
		pcie_lock = lck_mtx_alloc_init(pcie_group, LCK_ATTR_NULL);
	}
}

void
lx_os_lock(void)
{
	pcie_lock_once();
	if (pcie_lock != NULL) {
		lck_mtx_lock(pcie_lock);
	}
}

void
hakiospcie_lx_os_unlock(void)
{
	if (pcie_lock != NULL) {
		lck_mtx_unlock(pcie_lock);
	}
}

int
lx_os_sleep(const void *address, unsigned long long nanoseconds)
{
	uint64_t interval, deadline;

	if (pcie_lock == NULL) {
		return 0;
	}
	nanoseconds_to_absolutetime(nanoseconds, &interval);
	clock_absolutetime_interval_to_deadline(interval, &deadline);
	return lck_mtx_sleep_deadline(pcie_lock, LCK_SLEEP_DEFAULT, (event_t)address, THREAD_UNINT, deadline);
}

void
hakiospcie_tl(const char *format, ...)
{
	va_list list;

	va_start(list, format);
	printf("wifi-pcie: ");
	vprintf(format, list);
	va_end(list);
}



/*
 * The QMI helpers (sys/hakios.qmi.h) talk to the firmware through these four calls: a port of our own node of the
 * IPC router, datagrams to and from it, and the question "where is that service". The router's packets travel over
 * the IPCR channels stage 20 brought up (hakiospcie_qrtr_header in front of the payload), which is what this is.
 */
struct qrtr_lookup {
	uint32_t service, version, instance;
	struct qrtr_lookup *next;
};
struct qrtr_port {
	hakios_qrtr_receive_t receive;
	hakios_qrtr_server_t server;
	void *context;
	uint32_t id;                    /* our port number on this node */
	struct qrtr_lookup *lookups;    /* what this port asked to be told about */
	struct qrtr_port *next;
};

static struct qrtr_port *qrtr_ports;
static uint32_t qrtr_next_port = 0x4100;
static int (*qrtr_send_raw)(const void *, unsigned);

/* HAKIOS: QRTR hands the sender credit back with a RESUME_TX control packet.
 * The radio stops after a fixed number of frames, so try returning a credit for
 * every frame it sends us. */
static void
qrtr_grant(uint32_t node, uint32_t to_port, uint32_t from_port)
{
    uint8_t packet[sizeof(struct hakiospcie_qrtr_header) + sizeof(struct hakiospcie_qrtr_control)];
    struct hakiospcie_qrtr_header *head = (void *)packet;
    struct hakiospcie_qrtr_control *control = (void *)(packet + sizeof(*head));

    if (qrtr_send_raw == NULL) { return; }
    memset(packet, 0, sizeof(packet));
    head->version = 1;
    head->type = 7;                       /* QRTR_TYPE_RESUME_TX */
    head->source_node = 1;
    head->source_port = from_port;
    head->size = sizeof(*control);
    head->dest_node = node;
    head->dest_port = to_port;
    control->command = 7;
    control->words[0] = node;
    control->words[1] = to_port;
    qrtr_send_raw(packet, (unsigned)sizeof(packet));
}


static struct hakios_qrtr_port *
qrtr_open(hakios_qrtr_receive_t receive, hakios_qrtr_server_t server, void *context)
{
	struct qrtr_port *port = kalloc_type(struct qrtr_port, Z_WAITOK | Z_ZERO);

	if (port == NULL) {
		return NULL;
	}
	port->receive = receive;
	port->server = server;
	port->context = context;
	port->id = qrtr_next_port++;
	port->next = qrtr_ports;
	qrtr_ports = port;
	return (struct hakios_qrtr_port *)port;
}

/* HAKIOS: the board download carries file id 0xff on this machine because the
 * radio never told us a board id.  A real one is a small number, so rewrite it
 * to 0: 0xff may send the radio looking for a window that does not exist.
 */
static void
qmi_board_type_claim(uint8_t *data, unsigned length)
{
	unsigned i;

	if (wifi_board_type == 0 || length < 18) { return; }
	if (data[3] != 0x25 || data[4] != 0x00) { return; }
	for (i = 7; i + 4 <= length; i++) {
		if (data[i] == 0x15 && data[i + 1] == 0x01 && data[i + 2] == 0x00) {
			if (data[i + 3] != wifi_board_type) {
				hakiospcie_tl("QMI probe: the board data is claimed to be type %u, not %u\n",
				    wifi_board_type, data[i + 3]);
			}
			data[i + 3] = (uint8_t)wifi_board_type;
			return;
		}
	}
}

static void
qmi_board_file_id_zero(uint8_t *data, unsigned length)
{
	unsigned i;

	if (length < 18) { return; }
	if (data[3] != 0x25 || data[4] != 0x00) { return; }
	for (i = 7; i + 7 <= length; i++) {
		if (data[i] == 0x10 && data[i + 1] == 0x04 && data[i + 2] == 0x00) {
			if (data[i + 3] != 0 || data[i + 4] != 0) {
				hakiospcie_tl("QMI probe: the board data is asked for as file 0, not %02x\n", data[i + 3]);
			}
			data[i + 3] = 0; data[i + 4] = 0; data[i + 5] = 0; data[i + 6] = 0;
			return;
		}
	}
}

/* HAKIOS: the vendor's board download says nothing about the end of the file and
 * nothing about the bdf type: the radio works out the end from the byte count it
 * was given.  Our driver adds 0x14 (end) and 0x15 (bdf type) to every piece, and
 * the radio stops answering right after the piece that sets end=1.  Rebuild the
 * frame with only the TLVs the vendor sends.
 */
static unsigned
qmi_board_strip(uint8_t *data, unsigned length)
{
    unsigned in = 7;
    unsigned out = 7;

    while (in + 3 <= length) {
        unsigned len = (unsigned)data[in + 1] | ((unsigned)data[in + 2] << 8);
        unsigned whole = 3 + len;

        if (in + whole > length) { return length; }   /* not a clean walk: leave it */
        if (data[in] != 0x14 && data[in] != 0x15) {
            if (out != in) { memmove(data + out, data + in, whole); }
            out += whole;
        }
        in += whole;
    }
    if (in != length) { return length; }
    data[5] = (uint8_t)((out - 7) & 0xff);
    data[6] = (uint8_t)(((out - 7) >> 8) & 0xff);
    return out;
}

/* HAKIOS: one QMI request built by hand, straight onto the wire.  Used for the QDSS messages, which the
 * radio answers (or not) on its own; nothing waits for them. */
static void
qmi_probe_send(uint32_t node, uint32_t to_port, uint8_t transaction, uint8_t message,
    const uint8_t *body, unsigned body_length)
{
    uint8_t packet[64];
    struct hakiospcie_qrtr_header *head = (void *)packet;
    uint8_t *qmi = packet + sizeof(*head);
    unsigned total;

    if (qrtr_send_raw == NULL || body_length > sizeof(packet) - sizeof(*head) - 7) { return; }
    total = (unsigned)sizeof(*head) + 7 + body_length;
    memset(packet, 0, sizeof(packet));
    head->version = 1;
    head->type = 1;
    head->source_node = 1;
    head->source_port = 0x4100;
    head->size = (uint32_t)(7 + body_length);
    head->dest_node = node;
    head->dest_port = to_port;
    qmi[0] = 0x00;                              /* request */
    qmi[1] = (uint8_t)(transaction & 0xff);
    qmi[2] = (uint8_t)((transaction >> 8) & 0xff);
    qmi[3] = message;
    qmi[4] = (uint8_t)(body_length & 0xff);
    qmi[5] = (uint8_t)((body_length >> 8) & 0xff);
    qmi[6] = 0x00;
    if (body_length) { memcpy(qmi + 7, body, body_length); }
    qrtr_send_raw(packet, total);
}

/* HAKIOS: non-zero when the firmware's own trace (QDSS) is wanted.  It is the only place the firmware
 * says anything in its own words once its WMI never starts, so it is what a stage asks for when it
 * wants reasons: wifi_qdss=1 arms it before ath11k runs, wifi_qdss=2 also answers the firmware's own
 * request for trace memory (0x3f) if it makes one, wifi_qdss=3 does both. */
unsigned
hakios_qmi_qdss(void)
{
    return wifi_qdss;
}

/* HAKIOS: the memory the radio traces into.  It has to be memory the radio can write to, so an
 * allocation with a bus address of its own -- not a window of the pool: the pool is what the memory
 * exchange hands the firmware as its heap, and its tail is the firmware's to use as it likes. */
bool
hakios_qdss_memory(uint64_t *address, uint32_t *size)
{
    if (qdss_memory == 0 && (wifi_qdss & 16u)) {
        unsigned want = wifi_qdss_size;
        vm_offset_t kva;

        if (want < 0x10000u) { want = 0x10000u; }
        kva = radio_pool_kva();
        if (kva != 0 && radio_pool_iova != 0 && wifi_qdss_at >= radio_pool_iova &&
            (uint64_t)(wifi_qdss_at - radio_pool_iova) + want <= (uint64_t)radio_pool_size) {
            qdss_memory = kva + (wifi_qdss_at - radio_pool_iova);
            qdss_iova = wifi_qdss_at;
            qdss_bytes = want;
            memset((void *)qdss_memory, 0, want);
            dma_flush(qdss_memory, want);
            hakiospcie_tl("QMI probe: QDSS: %u bytes taken from the radio's own pool at %#llx "
                "(the window the radio can reach)\n", want, (unsigned long long)qdss_iova);
        } else {
            hakiospcie_tl("QMI probe: QDSS: %#x is not inside the radio's pool (base %#llx, %u bytes)\n",
                wifi_qdss_at, (unsigned long long)radio_pool_iova, radio_pool_size);
        }
    }
    if (qdss_memory == 0) {
        unsigned want = wifi_qdss_size;

        if (want < 0x10000u) { want = 0x10000u; }
        if (!dma_allocate(want, true, &qdss_memory, &qdss_iova)) {
            hakiospcie_tl("QMI probe: QDSS: no %u bytes of trace memory could be had\n", want);
            return false;
        }
        qdss_bytes = want;
        hakiospcie_tl("QMI probe: QDSS: %u bytes of trace memory of our own at %#llx (the old window "
            "was %#x, a piece of the pool)\n", want, (unsigned long long)qdss_iova, wifi_qdss_at);
    }
    if (address != NULL) { *address = qdss_iova; }
    if (size != NULL) { *size = qdss_bytes; }
    return true;
}

/* HAKIOS: the firmware's request for trace memory (QDSS 0x3f).  Its request names a size and a type
 * for each segment and never an address: the host is the one that knows where the memory is.  Said
 * out loud, because what it asks for is itself a word from the firmware, then answered. */
void
hakios_qdss_request(uint32_t node, uint32_t to_port, const uint8_t *body, unsigned length)
{
    unsigned at = 3, count = 0, tlv = 0;

    if (!wifi_qdss || body == NULL || length < 7) { return; }
    if (body[0] == 0x01) {                      /* TLV 1: the segments, with no _valid field */
        tlv = (unsigned)body[1] | ((unsigned)body[2] << 8);
        if (3 + tlv > length) { tlv = length - 3; }
        if (tlv >= 4) {
            count = (unsigned)body[at] | ((unsigned)body[at + 1] << 8) |
                ((unsigned)body[at + 2] << 16) | ((unsigned)body[at + 3] << 24);
            at += 4;
        }
        hakiospcie_tl("QMI probe: THE FIRMWARE ASKS FOR TRACE MEMORY (0x3f): %u segments\n", count);
        for (unsigned n = 0; n < count && n < 8 && at + 12 <= 3 + tlv; n++) {
            unsigned size = (unsigned)body[at] | ((unsigned)body[at + 1] << 8) |
                ((unsigned)body[at + 2] << 16) | ((unsigned)body[at + 3] << 24);
            unsigned type = (unsigned)body[at + 4] | ((unsigned)body[at + 5] << 8) |
                ((unsigned)body[at + 6] << 16) | ((unsigned)body[at + 7] << 24);
            unsigned cfg = (unsigned)body[at + 8] | ((unsigned)body[at + 9] << 8) |
                ((unsigned)body[at + 10] << 16) | ((unsigned)body[at + 11] << 24);
            hakiospcie_tl("QMI probe:   segment %u: type %u, %u bytes, %u configuration words\n",
                n, type, size, cfg);
            at += 12 + (cfg < 16 ? cfg * 8 : 0);
        }
    }
    qmi_qdss_ask(node, to_port);
}

/* HAKIOS: hand the radio a trace buffer, an empty configuration, and the order to start tracing. */
/* WLFW athdiag: read the firmware's own memory.  The request is one mandatory TLV holding
   offset, memory type (1 io, 2 ahb, 3 ddr) and length; the answer carries the bytes. */
static void
qmi_athdiag_read(uint32_t node, uint32_t to_port, uint32_t offset, uint32_t type, uint32_t length)
{
	uint8_t body[24];
	unsigned at = 0;
	static unsigned athdiag_asked;

	if (athdiag_asked) { return; }
	athdiag_asked = 1;
	body[at++] = 0x01; body[at++] = 12; body[at++] = 0x00;
	for (unsigned i = 0; i < 4; i++) { body[at++] = (uint8_t)((offset >> (8 * i)) & 0xff); }
	for (unsigned i = 0; i < 4; i++) { body[at++] = (uint8_t)((type >> (8 * i)) & 0xff); }
	for (unsigned i = 0; i < 4; i++) { body[at++] = (uint8_t)((length >> (8 * i)) & 0xff); }
	qmi_probe_send(node, to_port, 0x30, 0x30, body, at);
	hakiospcie_tl("QMI probe: athdiag read asked: %u bytes at %#x, memory type %u, node %u port %u\n",
	    length, offset, type, node, to_port);
}

static void
qmi_qdss_ask(uint32_t node, uint32_t to_port)
{
    uint8_t body[64];
    uint64_t address = 0;
    uint32_t size = 0;
    unsigned at = 0;

    if (qdss_asked || !wifi_qdss) { return; }
    if (!hakios_qdss_memory(&address, &size)) { return; }
    qdss_asked = 1;
    /* 0x40 qdss trace mem info: TLV 1 = a four-byte count, then 17-byte records of {address, size,
       type, restore}.  The firmware asked for a size; the address is the host's to name. */
    body[at++] = 0x01; body[at++] = 21; body[at++] = 0x00;
    body[at++] = 1; body[at++] = 0; body[at++] = 0; body[at++] = 0;          /* one segment */
    for (unsigned i = 0; i < 8; i++) { body[at++] = (uint8_t)((address >> (8 * i)) & 0xff); }
    for (unsigned i = 0; i < 4; i++) { body[at++] = (uint8_t)((size >> (8 * i)) & 0xff); }
    for (unsigned i = 0; i < 4; i++) { body[at++] = (uint8_t)((6u >> (8 * i)) & 0xff); }   /* type 6: QDSS */
    body[at++] = 0;                             /* restore: no */
    qmi_probe_send(node, to_port, 0x40, 0x40, body, at);
    hakiospcie_tl("QMI probe: QDSS memory offered: %#llx, %u bytes, to node %u port %u\n",
        (unsigned long long)address, size, node, to_port);

    /* 0x44 qdss trace config download: total size 0, segment 0, no data, end.  There is no
       configuration file here, so one segment that says it is the end: the firmware then traces with
       its own defaults, which is what a trace of "why did WMI not start" wants anyway. */
    at = 0;
    body[at++] = 0x01; body[at++] = 4; body[at++] = 0; body[at++] = 0; body[at++] = 0; body[at++] = 0; body[at++] = 0;
    body[at++] = 0x02; body[at++] = 4; body[at++] = 0; body[at++] = 0; body[at++] = 0; body[at++] = 0; body[at++] = 0;
    body[at++] = 0x03; body[at++] = 4; body[at++] = 0; body[at++] = 0; body[at++] = 0; body[at++] = 0; body[at++] = 0;
    body[at++] = 0x04; body[at++] = 1; body[at++] = 0; body[at++] = 1;
    qmi_probe_send(node, to_port, 0x41, 0x44, body, at);
    hakiospcie_tl("QMI probe: QDSS configuration sent empty, marked end\n");

    /* 0x45 qdss trace mode: on */
    at = 0;
    body[at++] = 0x01; body[at++] = 4; body[at++] = 0; body[at++] = 1; body[at++] = 0; body[at++] = 0; body[at++] = 0;
    qmi_probe_send(node, to_port, 0x42, 0x45, body, at);
    hakiospcie_tl("QMI probe: QDSS tracing asked to start\n");
}

/* HAKIOS: dump what the radio wrote into the trace buffer - count, first words, and any printable runs. */
static void
qmi_qdss_dump(void)
{
    unsigned words = 0, shown = 0;
    volatile const uint32_t *base;

    if (!wifi_qdss) { return; }
    if (qdss_memory == 0) {
        hakiospcie_tl("QMI probe: the trace buffer never reached the radio (nothing was asked)\n");
        return;
    }
    base = (volatile const uint32_t *)qdss_memory;
    dma_flush(qdss_memory, qdss_bytes);
    for (unsigned i = 0; i < qdss_bytes / 4; i++) { if (base[i]) { words++; } }
    hakiospcie_tl("QMI probe: the trace buffer at %#llx holds %u non-zero words of %u\n",
        (unsigned long long)qdss_iova, words, qdss_bytes / 4);
    for (unsigned i = 0; i < qdss_bytes / 4 && shown < 8; i += 4) {
        if (base[i] || base[i + 1] || base[i + 2] || base[i + 3]) {
            hakiospcie_tl("QMI probe: tracing %#llx: %08x %08x %08x %08x\n",
                (unsigned long long)qdss_iova + i * 4, base[i], base[i + 1], base[i + 2], base[i + 3]);
            shown++;
        }
    }
    /* printable runs, so a plain text log is readable without a decoder */
    {
        const char *text = (const char *)base;
        unsigned run = 0, at_start = 0, printed = 0;
        for (unsigned i = 0; i < qdss_bytes && printed < 12; i++) {
            char c = text[i];
            bool ok = (c >= 0x20 && c < 0x7f) || c == '\n' || c == '\r' || c == '\t';
            if (ok) {
                if (run == 0) { at_start = i; }
                run++;
            } else {
                if (run >= 8) {
                    hakiospcie_tl("QMI probe: trace text at %#llx: %.*s\n",
                        (unsigned long long)qdss_iova + at_start, run > 120 ? 120 : (int)run, text + at_start);
                    printed++;
                }
                run = 0;
            }
        }
        if (run >= 8 && printed < 12) {
            hakiospcie_tl("QMI probe: trace text at %#llx: %.*s\n",
                (unsigned long long)qdss_iova + at_start, run > 120 ? 120 : (int)run, text + at_start);
        }
    }
}

/* HAKIOS: list the TLVs of a QMI frame on one line, so the whole shape of a
 * long frame (the 575-byte wlan config, the 106-byte host cap) is visible in a
 * log line instead of the first twelve bytes. */
static void
qmi_tlv_report(const uint8_t *data, unsigned length, const char *what)
{
	char line[300];
	unsigned at = 7, used = 0;

	if (length < 7) { return; }
	for (unsigned i = 0; i < 40 && at + 3 <= length; i++) {
		unsigned len = (unsigned)data[at + 1] | ((unsigned)data[at + 2] << 8);
		int n = snprintf(line + used, sizeof(line) - used, "%02x:%u ",
		    data[at], len);
		if (n <= 0 || used + (unsigned)n >= sizeof(line)) { break; }
		used += (unsigned)n;
		at += 3 + len;
		if (at > length) { break; }
	}
	hakiospcie_tl("QMI probe: %s %u bytes: %s\n", what, length, line);
}

unsigned hakios_qmi_cal_file(void) { return (wifi_cal_file); }

bool
hakios_qmi_cal_download(void)
{
	/* HAKIOS: the phone's own second boot sends no calibration download at all
	 * (the trace carries only the three 0x22 frames and no 0x27), so this frame
	 * is ours alone.  It goes out a millisecond before the mission request and
	 * the mission is then never answered, so it is off by default and can be
	 * asked for with wifi_cal_download=1.  (hakios-nocaldl) */
	if (!wifi_cal_download) {
		return (false);
	}
	/* the vendor's calibration upload: valid, sizes zero, end */
	/* the IDL's own ids: 01 valid, 10 file_id, 11 total_size, 12 seg_id,
	 * 13 data (u16 count + bytes), 14 end */
	static const uint8_t cal[41] = {
		0x00, 0x01, 0x00, 0x27, 0x00, 0x22, 0x00,
		0x01, 0x01, 0x00, 0x01,
		0x10, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x11, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x12, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x13, 0x02, 0x00, 0x00, 0x00,
		0x14, 0x01, 0x00, 0x01 };
	if (!ipcr.channels || !ipcr.service_port) {
		return (false);
	}
	return (ipcr_qrtr_send(1, 0x4000, ipcr.service_node, ipcr.service_port, cal, sizeof(cal)));
}

static bool
daemon_qmi_send(unsigned message, const void *body, unsigned body_length)
{
	uint8_t packet[64];
	struct hakiospcie_qrtr_header *head = (void *)packet;
	uint8_t *qmi = packet + sizeof(*head);
	struct qrtr_port *mine = (struct qrtr_port *)daemon_port;

	if (mine == NULL || !ipcr.channels || body_length > sizeof(packet) - sizeof(*head) - 7) {
		return false;
	}
	memset(packet, 0, sizeof(packet));
	head->version = 1;
	head->type = 1;
	head->source_node = 1;
	head->source_port = mine->id;
	head->size = 7 + body_length;
	head->dest_node = daemon_node;
	head->dest_port = daemon_peer;
	daemon_txn++;
	qmi[0] = 0;
	qmi[1] = (uint8_t)daemon_txn;
	qmi[2] = (uint8_t)(daemon_txn >> 8);
	qmi[3] = (uint8_t)message;
	qmi[4] = (uint8_t)(message >> 8);
	qmi[5] = (uint8_t)body_length;
	qmi[6] = (uint8_t)(body_length >> 8);
	if (body_length) { memcpy(qmi + 7, body, body_length); }
	hakiospcie_tl("QMI probe: daemon %#x txn %u leaves on port %#x\n", message, daemon_txn, mine->id);
	return ipcr_qrtr_send(1, mine->id, daemon_node, daemon_peer,
	    packet + sizeof(*head), 7 + body_length);
}

static void
daemon_receive(void *context, uint32_t node, uint32_t port, const void *data, size_t length)
{
	const uint8_t *qmi = data;
	unsigned message, result = 0xffu, error = 0xffu, at, declared;

	(void)context;
	if (length < 7 || node != daemon_node || port != daemon_peer) { return; }
	message = (unsigned)qmi[3] | ((unsigned)qmi[4] << 8);
	declared = (unsigned)qmi[5] | ((unsigned)qmi[6] << 8);
	if (declared + 7 != length) { return; }
	hakiospcie_tl("QMI probe: daemon in %#x type %u len %u stage %u bytes: "
	    "%02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n",
	    message, qmi[0], length, daemon_stage,
	    qmi[0], qmi[1], qmi[2], qmi[3], qmi[4], qmi[5], qmi[6],
	    length > 7 ? qmi[7] : 0, length > 8 ? qmi[8] : 0,
	    length > 9 ? qmi[9] : 0, length > 10 ? qmi[10] : 0,
	    length > 11 ? qmi[11] : 0, length > 12 ? qmi[12] : 0,
	    length > 13 ? qmi[13] : 0);
	if (qmi[0] == 4 && message == 0x37 && daemon_stage == 2) {
		daemon_stage = 3;
		hakiospcie_tl("QMI probe: daemon firmware memory ready; requesting capabilities\n");
		daemon_qmi_send(0x24, NULL, 0);
		return;
	}
	if (qmi[0] != 2) { return; }
	at = 7;
	while (at + 3 <= length) {
		unsigned type = qmi[at], tlv_length = (unsigned)qmi[at + 1] | ((unsigned)qmi[at + 2] << 8);
		at += 3;
		if (tlv_length > length - at) { return; }
		if (type == 2 && tlv_length == 4) {
			result = (unsigned)qmi[at] | ((unsigned)qmi[at + 1] << 8);
			error = (unsigned)qmi[at + 2] | ((unsigned)qmi[at + 3] << 8);
		}
		at += tlv_length;
	}
	if (at != length) { return; }
	hakiospcie_tl("QMI probe: daemon response %#x result %u error %u stage %u\n",
	    message, result, error, daemon_stage);
	if (daemon_stage == 1 && message == 0x20 && result == 0 && error == 0) {
		daemon_stage = 2;
		hakiospcie_tl("QMI probe: daemon registered; waiting for firmware memory ready\n");
	} else if (daemon_stage == 3 && message == 0x24 && result == 0 && error == 0) {
		static const uint8_t report[8] = { 0x01, 0x01, 0x00, 0x00, 0x11, 0x01, 0x00, 0x00 };

		daemon_stage = 4;
		daemon_qmi_send(0x26, report, sizeof(report));
	} else if (daemon_stage == 4 && message == 0x26 && result == 0 && error == 0) {
		daemon_stage = 5;
		hakiospcie_tl("QMI probe: daemon WLFW registration complete\n");
	}
}

static void
daemon_start(uint32_t node, uint32_t peer)
{
	static const uint8_t registration[23] = {
		0x10, 0x01, 0x00, 0x01,
		0x11, 0x01, 0x00, 0x01,
		0x12, 0x01, 0x00, 0x01,
		0x15, 0x04, 0x00, 0x4e, 0x4f, 0x4d, 0x44,
		0x17, 0x01, 0x00, 0x01
	};

	if (!wifi_daemon_client || !qmi_second_boot || daemon_port != NULL) { return; }
	daemon_port = qrtr_open(daemon_receive, NULL, NULL);
	if (daemon_port == NULL) {
		hakiospcie_tl("QMI probe: daemon port allocation failed\n");
		return;
	}
	daemon_node = node;
	daemon_peer = peer;
	daemon_stage = 1;
	daemon_txn = 0;
	if (!daemon_qmi_send(0x20, registration, sizeof(registration))) {
		hakiospcie_tl("QMI probe: daemon registration did not leave\n");
	}
}

static int
qrtr_send(struct hakios_qrtr_port *port, uint32_t node, uint32_t to_port, const void *data, size_t length)
{
	hakiospcie_tl("wifi-pcie: QMI send %u bytes to node %u port %#x\n", (unsigned)length, node, to_port);
	hakiospcie_tl("QMI probe: qrtr_send entry %u bytes id %#x caldl %u done %d\n", (unsigned)length, length >= 7 ? ((const uint8_t *)data)[3] : 0u, wifi_cal_download, (int)cal_download_done);
	if (wifi_cal_download && length >= 7 &&
	    ((const uint8_t *)data)[3] == 0x22) {
		static const uint8_t cal[41] = {
			0x00, 0x01, 0x00, 0x27, 0x00, 0x22, 0x00,
			0x01, 0x01, 0x00, 0x01,
			0x10, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00,
			0x11, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00,
			0x12, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00,
			0x13, 0x02, 0x00, 0x00, 0x00,
			0x14, 0x01, 0x00, 0x01 };
		struct qrtr_port *mine0 = (struct qrtr_port *)port;
		cal_download_done = 1;
		hakiospcie_tl("QMI probe: cal download gate passed; mine %p channels %d\n", (void *)mine0, ipcr.channels ? 1 : 0);
		if (mine0 != NULL &&
		    ipcr_qrtr_send(1, mine0->id, node, to_port, cal, sizeof(cal)))
			hakiospcie_tl("QMI probe: the calibration download (%u bytes) went out to node %u port %#x\n", (unsigned)sizeof(cal), node, to_port);
		else {
			cal_download_done = 0;
			hakiospcie_tl("QMI probe: the calibration download did not leave\n");
		}
	}
	struct qrtr_port *mine = (struct qrtr_port *)port;

	if (mine == NULL || qrtr_send_raw == NULL || length == 0 || length > MHI_IPCR_MTU) {
		hakiospcie_tl("wifi-pcie: qrtr_send refused after the re-attach: mine %p raw %p len %u mtu %u\n",
		    (void *)mine, (void *)qrtr_send_raw, (unsigned)length, (unsigned)MHI_IPCR_MTU);
		return -EINVAL;
	}
	if (wifi_tlv_report && length >= 7 &&
	    (((const uint8_t *)data)[3] == 0x23 || ((const uint8_t *)data)[3] == 0x34 ||
	     ((const uint8_t *)data)[3] == 0x2f)) {
		qmi_tlv_report((const uint8_t *)data, (unsigned)length,
		    ((const uint8_t *)data)[3] == 0x23 ? "wlan config" :
		    (((const uint8_t *)data)[3] == 0x34 ? "host cap" : "ini sync"));
	}

	if (wifi_cfg_dumprd && !cfg_dumprd_done && length >= 7 &&
	    ((const uint8_t *)data)[3] == 0x23) {
		const uint8_t *in = (const uint8_t *)data;
		unsigned at = 7, i;

		cfg_dumprd_done = 1;
		while (at + 3 <= (unsigned)length) {
			unsigned tag = in[at], len = in[at + 1] | (in[at + 2] << 8);

			if (at + 3 + len > (unsigned)length) { break; }
			if (tag == 0x13 || tag == 0x14) {
				unsigned n = (len >= 1) ? in[at + 3] : 0;
				hakiospcie_tl("QMI probe: cfg tlv %#x count %u\n", tag, n);
				for (i = 0; i < n && 4 + 4 * i + 3 < len; i++) {
					const uint8_t *e = in + at + 4 + 4 * i;
					hakiospcie_tl("QMI probe: cfg %#x entry %u id %u addr %#x\n",
					    tag, i, e[0] | (e[1] << 8), e[2] | (e[3] << 8));
					if (tag == 0x14 && cfg_rd_count < 48) {
						cfg_rd_pairs[cfg_rd_count++] = (uint16_t)
						    ((e[0] | (e[1] << 8)) << 0);
					}
				}
			}
			at += 3 + len;
		}
	}
	if (wifi_cfg_add13 && !cfg_add13_done && length >= 7 &&
	    ((const uint8_t *)data)[3] == 0x23) {
		/* the vendor's configuration carries a list of nine target registers
		 * (TLV 0x13) that ours has never sent; the firmware may find the WMI
		 * pipe's doorbell through it */
		static const uint32_t targets[9] = {
			0x003c0000u, 0x003c0003u, 0x003c0004u, 0x003c0005u, 0x003c0007u,
			0x00400001u, 0x00400002u, 0x00400007u, 0x00400008u };
		static uint8_t out[1024];
		const uint8_t *in = (const uint8_t *)data;
		unsigned at = 7, used = 7, inserted = 0, i;

		memcpy(out, in, 7);
		while (at + 3 <= (unsigned)length) {
			unsigned tag = in[at], len = in[at + 1] | (in[at + 2] << 8);

			if (at + 3 + len > (unsigned)length) { break; }
			if (!inserted && tag >= 0x14) {
				unsigned k;
				out[used++] = 0x13;
				out[used++] = 37;
				out[used++] = 0;
				out[used++] = 9;
				for (k = 0; k < 9; k++) {
					out[used++] = (uint8_t)(targets[k] & 0xff);
					out[used++] = (uint8_t)((targets[k] >> 8) & 0xff);
					out[used++] = (uint8_t)((targets[k] >> 16) & 0xff);
					out[used++] = (uint8_t)((targets[k] >> 24) & 0xff);
				}
				inserted = 1;
			}
			memcpy(out + used, in + at, 3 + len);
			used += 3 + len;
			at += 3 + len;
		}
		if (!inserted) {
			unsigned k;
			out[used++] = 0x13;
			out[used++] = 37;
			out[used++] = 0;
			out[used++] = 9;
			for (k = 0; k < 9; k++) {
				out[used++] = (uint8_t)(targets[k] & 0xff);
				out[used++] = (uint8_t)((targets[k] >> 8) & 0xff);
				out[used++] = (uint8_t)((targets[k] >> 16) & 0xff);
				out[used++] = (uint8_t)((targets[k] >> 24) & 0xff);
			}
		}
		out[5] = (uint8_t)((used - 7) & 0xff);
		out[6] = (uint8_t)(((used - 7) >> 8) & 0xff);
		cfg_add13_done = 1;
		hakios_qmi_step(26, (int)used);
		hakiospcie_tl("QMI probe: the wlan config with the nine target registers (%u bytes) went out\n",
		    used);
		if (ipcr_qrtr_send(1, mine->id, node, to_port, out, used)) {
			return 0;
		}
		hakiospcie_tl("QMI probe: the config with 0x13 did not leave\n");
	}
	if (wifi_cfg_noshadow && !cfg_noshadow_done && length >= 7 &&
	    ((const uint8_t *)data)[3] == 0x23) {
		/* munch's finding: this firmware takes the configuration WITHOUT a list of
		 * shadow registers (0x13/0x14), and then takes the mode "mission" */
		static uint8_t out[1024];
		const uint8_t *in = (const uint8_t *)data;
		unsigned at = 7, used = 7;

		memcpy(out, in, 7);
		while (at + 3 <= (unsigned)length) {
			unsigned tag = in[at], len = in[at + 1] | (in[at + 2] << 8);
			if (at + 3 + len > (unsigned)length) { break; }
			if (tag == 0x10 || tag == 0x11 || tag == 0x12) {
				memcpy(out + used, in + at, 3 + len);
				used += 3 + len;
			}
			at += 3 + len;
		}
		out[5] = (uint8_t)((used - 7) & 0xff);
		out[6] = (uint8_t)(((used - 7) >> 8) & 0xff);
		cfg_noshadow_done = 1;
		hakios_qmi_step(25, (int)used);
		hakiospcie_tl("QMI probe: the wlan config without shadow registers (%u bytes) went out\n", used);
		if (ipcr_qrtr_send(1, mine->id, node, to_port, out, used)) {
			return 0;
		}
		hakiospcie_tl("QMI probe: the shadow-less wlan config did not leave\n");
	}
	if (wifi_cfg_topaz && !cfg_topaz_done && length >= 7 &&
	    ((const uint8_t *)data)[3] == 0x23) {
		/* topaz's own wlan config: version string, 12 CE pipes, 21 service
		 * entries and 12 shadow-register pairs (571 bytes) */
		static uint8_t out[sizeof(topaz_cfg)];
		memcpy(out, topaz_cfg, sizeof(out));
		out[1] = ((const uint8_t *)data)[1];
		out[2] = ((const uint8_t *)data)[2];
		out[3] = 0x23;
		out[4] = 0x00;
		out[5] = (uint8_t)((sizeof(out) - 7) & 0xff);
		out[6] = (uint8_t)(((sizeof(out) - 7) >> 8) & 0xff);
		cfg_topaz_done = 1;
		hakios_qmi_step(24, (int)sizeof(out));
		hakiospcie_tl("QMI probe: the topaz wlan config (%u bytes, 12 CE pipes) went out\n",
		    (unsigned)sizeof(out));
		if (ipcr_qrtr_send(1, mine->id, node, to_port, out, sizeof(out))) {
			return 0;
		}
		hakiospcie_tl("QMI probe: the topaz wlan config did not leave\n");
	}
	if (wifi_cfg_shadow && !cfg_shadow_done && length >= 7 &&
	    ((const uint8_t *)data)[3] == 0x23) {
		/* our own TLVs (they describe the rings we really allocated), then the
		 * vendor's shadow-register tables verbatim */
		static uint8_t out[1024];
		const uint8_t *in = (const uint8_t *)data;
		unsigned at = 7, used = 7;

		memcpy(out, in, 7);
		while (at + 3 <= (unsigned)length) {
			unsigned tag = in[at], len = in[at + 1] | (in[at + 2] << 8);
			if (at + 3 + len > (unsigned)length) { break; }
			if (tag == 0x10 || tag == 0x11 || tag == 0x12) {
				memcpy(out + used, in + at, 3 + len);
				used += 3 + len;
			}
			at += 3 + len;
		}
		memcpy(out + used, hakios_vendor_shadow, sizeof(hakios_vendor_shadow));
		used += (unsigned)sizeof(hakios_vendor_shadow);
		out[5] = (uint8_t)((used - 7) & 0xff);
		out[6] = (uint8_t)(((used - 7) >> 8) & 0xff);
		cfg_shadow_done = 1;
		hakiospcie_tl("QMI probe: wlan config rebuilt with the vendor's shadow tables (%u bytes)\n", used);
		if (ipcr_qrtr_send(1, mine->id, node, to_port, out, used)) {
			return 0;
		}
		hakiospcie_tl("QMI probe: the rebuilt wlan config did not leave\n");
	}
	if (wifi_cfg_vendor && !cfg_vendor_done && length >= 7 &&
	    ((const uint8_t *)data)[3] == 0x23) {
		/* the vendor's own config, with our transaction id in it */
		static uint8_t cfg[575];
		memcpy(cfg, vendor_wlan_cfg, sizeof(cfg));
		cfg[1] = ((const uint8_t *)data)[1];
		cfg[2] = ((const uint8_t *)data)[2];
		cfg_vendor_done = 1;
		if (ipcr_qrtr_send(1, mine->id, node, to_port, cfg, sizeof(cfg))) {
			hakiospcie_tl("QMI probe: the vendor's wlan config went out (%u bytes)\n",
			    (unsigned)sizeof(cfg));
		} else {
			hakiospcie_tl("QMI probe: the vendor's wlan config did not leave\n");
			cfg_vendor_done = 0;
			return -EIO;
		}
		return 0;
	}
	if (wifi_m3_info && length >= 18 && ((const uint8_t *)data)[3] == 0x3c) {
		/* TLV 0x01 len 8: the address the radio should dump its M3 into */
		uint8_t *edited = (uint8_t *)data;
		if (edited[7] == 0x01 && edited[8] == 0x08 && edited[9] == 0x00) {
			edited[10] = (uint8_t)(wifi_m3_info & 0xff);
			edited[11] = (uint8_t)((wifi_m3_info >> 8) & 0xff);
			edited[12] = (uint8_t)((wifi_m3_info >> 16) & 0xff);
			edited[13] = (uint8_t)((wifi_m3_info >> 24) & 0xff);
			hakiospcie_tl("QMI probe: M3 information points at %#x\n", wifi_m3_info);
		}
	}
	if (length >= 7 && ((const uint8_t *)data)[3] == 0x22) { last_qmi_port = mine->id; }

	if (wifi_mode_raw && mode_raw_done == 0 && length >= 18 && ((const uint8_t *)data)[3] == 0x22
	    && ((const uint8_t *)data)[10] == 0x00) {
		mode_raw_done = 1;
		if (hakios_qmi_mode_send(wifi_mode_raw) == 0)
			hakiospcie_tl("QMI probe: the FTM frame went out before the mission frame\n");
	}

	if (wifi_cal_report && !calrep_done && length >= 7 && ((const uint8_t *)data)[3] == 0x22) {
		static const uint8_t calreq[7] = { 0x00, 0x42, 0x00, 0x26, 0x00, 0x04, 0x00, 0x01, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00 };
		calrep_done = 1;
		if (ipcr_qrtr_send(1, mine->id, node, to_port, calreq, sizeof(calreq)))
			hakiospcie_tl("QMI probe: the calibration report request went out\n");
		else
			hakiospcie_tl("QMI probe: the calibration report request did not leave\n");
		delay(40000);
	}
	if (wifi_tail && !tail_done && length >= 7 && ((const uint8_t *)data)[3] == 0x3c) {
		/* hakios-tail: the phone's second boot sends these two frames between the m3
		 * information and the ini, and we never have.  Straight out of the
		 * capture, so they are the vendor's own bytes.
		 */
		static const uint8_t tail5c[14] = { 0x00, 0x00, 0x00, 0x5c, 0x00, 0x07, 0x00,
			0x01, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00 };
		static const uint8_t tail33[16] = { 0x00, 0x13, 0x00, 0x33, 0x00, 0x09, 0x00,
			0x10, 0x06, 0x00, 0x8c, 0xaa, 0xce, 0xb0, 0x93, 0x1c };
		tail_done = 1;
		if (ipcr_qrtr_send(1, mine->id, node, to_port, tail5c, sizeof(tail5c)))
			hakiospcie_tl("QMI probe: the vendor's 0x5c frame went out before the ini\n");
		else
			hakiospcie_tl("QMI probe: the 0x5c frame did not leave\n");
		delay(5000);
		if (ipcr_qrtr_send(1, mine->id, node, to_port, tail33, sizeof(tail33)))
			hakiospcie_tl("QMI probe: the vendor's 0x33 mac frame went out before the ini\n");
		else
			hakiospcie_tl("QMI probe: the 0x33 frame did not leave\n");
		delay(5000);
	}
	if (wifi_msa_first && !msa_first_done && length >= 7 && ((const uint8_t *)data)[3] == 0x20) {
		/* the vendor sends nine of these before ind_register, TLV 1 alternating */
		static const uint8_t msa_on[11] = { 0x00, 0x41, 0x00, 0x2e, 0x00, 0x04, 0x00,
			0x01, 0x01, 0x00, 0x01 };
		static const uint8_t msa_off[11] = { 0x00, 0x42, 0x00, 0x2e, 0x00, 0x04, 0x00,
			0x01, 0x01, 0x00, 0x00 };
		msa_first_done = 1;
		for (unsigned n = 0; n < 3; n++) {
			if (ipcr_qrtr_send(1, mine->id, node, to_port,
			    (n & 1) ? msa_off : msa_on, sizeof(msa_on)))
				hakiospcie_tl("QMI probe: MSA ready %u went out before ind_register\n", n);
			else
				hakiospcie_tl("QMI probe: MSA ready %u did not leave\n", n);
			delay(20000);
		}
	}
	if (wifi_msa_info && !msa_info_done && length >= 7 && ((const uint8_t *)data)[3] == 0x22) {
		/* the vendor's own MSA info request, captured from its stack */
		static const uint8_t info[25] = { 0x00, 0x43, 0x00, 0x2d, 0x00, 0x12, 0x00,
			0x01, 0x08, 0x00, 0x04, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
			0x10, 0x04, 0x00, 0xff, 0xff, 0xff, 0x7f };
		msa_info_done = 1;
		if (ipcr_qrtr_send(1, mine->id, node, to_port, info, sizeof(info)))
			hakiospcie_tl("QMI probe: the MSA info request went out before the mode request\n");
		else
			hakiospcie_tl("QMI probe: the MSA info request did not leave\n");
		delay(30000);
	}
	if (wifi_msa_ready && !msa_done && length >= 7 && ((const uint8_t *)data)[3] == 0x22) {
		static const uint8_t msa[11] = { 0x00, 0x41, 0x00, 0x2e, 0x00, 0x04, 0x00,
			0x01, 0x01, 0x00, 0x01 };
		msa_done = 1;
		if (ipcr_qrtr_send(1, mine->id, node, to_port, msa, sizeof(msa)))
			hakiospcie_tl("QMI probe: the MSA ready went out before the mode request\n");
		else
			hakiospcie_tl("QMI probe: the MSA ready did not leave\n");
		delay(20000);
	}
	if (length >= 7 && length <= sizeof(hakios_rm_frame) &&
	    ((const uint8_t *)data)[3] == 0x36) {
		memcpy(hakios_rm_frame, data, length);
		hakios_rm_len = length;
	}
	if (wifi_mac && !mac_done && length >= 7 && ((const uint8_t *)data)[3] == 0x2f) {
		static const uint8_t mac[16] = { 0x00, 0x40, 0x00, 0x33, 0x00, 0x09, 0x00,
			0x10, 0x06, 0x00, 0x8c, 0xaa, 0xce, 0xb0, 0x93, 0x1c };
		mac_done = 1;
		if (ipcr_qrtr_send(1, mine->id, node, to_port, mac, sizeof(mac))) {
			hakiospcie_tl("QMI probe: the mac address request went out before the ini\n");
		} else {
			hakiospcie_tl("QMI probe: the mac address request did not leave\n");
		}
		delay(20000);
	}
	if (length >= 18 && ((const uint8_t *)data)[3] == 0x25) {
		uint8_t *edited = (uint8_t *)data;
		if (length >= 24) {
			const uint8_t *t = edited + length - 24;
			hakiospcie_tl("QMI probe: board tail %u:%02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x\n",
			    (unsigned)length, t[0], t[1], t[2], t[3], t[4], t[5], t[6], t[7],
			    t[8], t[9], t[10], t[11], t[12], t[13], t[14], t[15],
			    t[16], t[17], t[18], t[19], t[20], t[21], t[22], t[23]);
		if (wifi_pings && !pings_done) {
			uint8_t ping[7] = { 0x00, 0x41, 0x00, 0x24, 0x00, 0x00, 0x00 };
			pings_done = 1;
			for (unsigned p = 0; p < wifi_pings; p++) {
				ping[1] = (uint8_t)(0x41u + p);
				if (!ipcr_qrtr_send(1, mine->id, node, to_port, ping, sizeof(ping))) {
					hakiospcie_tl("QMI probe: empty capability %u did not leave\n", p);
					break;
				}
				delay(20000);
			}
			hakiospcie_tl("QMI probe: %u empty capability requests sent before the board data\n", wifi_pings);
		}
		}
		if (wifi_qdss && !qdss_asked) { qmi_qdss_ask(node, to_port); }
		if (!board_file_id_keep) { qmi_board_file_id_zero(edited, (unsigned)length); }
		qmi_board_type_claim(edited, (unsigned)length);
		if (wifi_board_strip) {
			unsigned was = (unsigned)length;
			length = qmi_board_strip(edited, was);
			hakiospcie_tl("QMI probe: board frame stripped %u -> %u bytes\n", was, (unsigned)length);
		}
		/* The radio stops answering partway through the board file. Give it
		 * a moment between pieces: the copy is done by its own firmware, and
		 * a burst of six kilobyte messages may be more than it can take. */
		if (wifi_board_pace != 0 && edited[15] != 0x04) {
			unsigned seg = 0, total = 0;
			for (unsigned i = 7; i + 7 <= length; i++) {
				if (edited[i] == 0x11 && edited[i + 1] == 0x04 && edited[i + 2] == 0x00) {
					total = (unsigned)edited[i + 3] | ((unsigned)edited[i + 4] << 8) |
					    ((unsigned)edited[i + 5] << 16) | ((unsigned)edited[i + 6] << 24);
				}
				if (edited[i] == 0x12 && edited[i + 1] == 0x04 && edited[i + 2] == 0x00) {
					seg = (unsigned)edited[i + 3];
				}
			}
			if (board_file_total == 0) {
				board_file_total = total;
			} else if (board_total_constant && total != board_file_total) {
				for (unsigned i = 7; i + 7 <= length; i++) {
					if (edited[i] == 0x11 && edited[i + 1] == 0x04 &&
					    edited[i + 2] == 0x00) {
						edited[i + 3] = (uint8_t)(board_file_total & 0xff);
						edited[i + 4] = (uint8_t)((board_file_total >> 8) & 0xff);
						edited[i + 5] = (uint8_t)((board_file_total >> 16) & 0xff);
						edited[i + 6] = (uint8_t)((board_file_total >> 24) & 0xff);
						total = board_file_total;
						break;
					}
				}
			}
			hakiospcie_tl("QMI probe: board piece %u, total %u (%u left), %u ms apart\n",
			    seg, total, total, wifi_board_pace);
			if (board_repeat_first) {
				for (unsigned i = 7; i + 7 <= length; i++) {
					if (edited[i] == 0x12 && edited[i + 1] == 0x04 &&
					    edited[i + 2] == 0x00) {
						edited[i + 3] = 0; edited[i + 4] = 0;
						edited[i + 5] = 0; edited[i + 6] = 0;
						break;
					}
				}
				seg = 0;  /* the wire says segment zero; say so here too */
			}
			if (wifi_board_end && seg == 3) {
				for (unsigned i = length >= 8 ? length - 8 : 7; i + 7 <= length; i++) {
					if (edited[i] == 0x14 && edited[i + 1] == 0x01 &&
					    edited[i + 2] == 0x00) {
						edited[i + 3] = 1;
						hakiospcie_tl("QMI probe: calling piece %u the last one\n", seg);
						break;
					}
				}
			}
			{
				unsigned wire = 0;
				for (unsigned i = 7; i + 7 <= length; i++) {
					if (edited[i] == 0x12 && edited[i + 1] == 0x04 &&
					    edited[i + 2] == 0x00) { wire = (unsigned)edited[i + 3]; break; }
				}
				hakiospcie_tl("QMI probe: wire piece %u\n", wire);
			}
			delay(wifi_board_pace * 1000);
		}
	}
	/* wifi_mem_empty: hand the radio an empty respond-mem, the way Linux'
	 * delayed path does, to see whether it is the payload that silences it. */
	if (wifi_mem_empty && length >= 7 && ((const uint8_t *)data)[0] == 0 &&
	    ((const uint8_t *)data)[3] == 0x36 && ((const uint8_t *)data)[4] == 0) {
		uint8_t empty[7];
		memcpy(empty, data, 5);
		empty[5] = 0; empty[6] = 0;
		hakiospcie_tl("QMI probe: answering the memory request with an empty reply, not %u bytes\n", (unsigned)length);
		data = empty; length = sizeof(empty);
	} else if (wifi_mem_shift && length >= 27 && ((const uint8_t *)data)[3] == 0x36 && ((const uint8_t *)data)[4] == 0) {
		/* The size of each segment comes out eight bits too high: 0x01005e00
		 * where the radio asked for 0x0001005e. Find each segment by its
		 * address and divide the size that follows it back down. */
		/* From the dump: each segment is eight bytes of address, one pad
		 * byte, four bytes of size, then four bytes of type. */
		uint8_t *editable = (uint8_t *)data;
		for (unsigned at = 7; at + 17 <= length; at++) {
			uint64_t address = 0;
			memcpy(&address, editable + at, sizeof(address));
			if (address < WIFI_ALLOC_IOVA || address >= WIFI_DATA_LIMIT) { continue; }
			uint32_t size = 0;
			memcpy(&size, editable + at + 9, sizeof(size));
			uint32_t fixed = size >> 8;
			if ((size & 0xff) || fixed < 1024 || fixed > 8u * 1024 * 1024) { continue; }
				memcpy(editable + at + 9, &fixed, sizeof(fixed));
			hakiospcie_tl("QMI probe: segment at %#llx says %u bytes, corrected to %u\n",
			    address, size, fixed);
			if (wifi_mem_type) {
				uint32_t wanted = wifi_mem_type;
				memcpy(editable + at + 13, &wanted, sizeof(wanted));
				hakiospcie_tl("QMI probe: its type is now %u, not the zero that was there\n",
				    wifi_mem_type);
			}
			if (wifi_mem_align) {
				uint64_t mask = (uint64_t)wifi_mem_align - 1;
				uint64_t rounded = address & ~mask;
				if (rounded != address) {
					memcpy(editable + at, &rounded, sizeof(rounded));
					hakiospcie_tl("QMI probe: that segment moved from %#llx to %#llx\n",
					    address, rounded);
				}
			}
		}
		for (unsigned at = 0; at < length; at += 8) {
			char line[80];
			int used = 0;
			used += snprintf(line + used, sizeof(line) - used, "QMI probe: final +%u:", at);
			for (unsigned b = at; b < length && b < at + 8; b++) {
				used += snprintf(line + used, sizeof(line) - used, " %02x", ((const uint8_t *)data)[b]);
			}
			hakiospcie_tl("%s\n", line);
		}
	} else if (wifi_mem_real != 6 && ipcr.memory_count && length >= 7 && ((const uint8_t *)data)[3] == 0x36 &&
	    ((const uint8_t *)data)[4] == 0) {
		/*
		 * Answer from our own reading of the request, not from ath11k's decode of it:
		 * the radio wants each segment handed back with the type and size it asked for
		 * (Linux echoes type verbatim, qmi.c:1900), and ath11k's decoder reads those
		 * fields one byte off. addr, size, type, restore: seventeen bytes a segment.
		 */
		static uint8_t answered[11 + 17 * 16];
		static uint64_t seg_iova[16];
		static uint32_t seg_size[16];
		hakiospcie_tl("QMI probe: answering from our own table, %u segments\n", ipcr.memory_count);
		unsigned count = ipcr.memory_count > 16 ? 16 : ipcr.memory_count;
		unsigned at = 11;

		/* the QMI header stays what ath11k wrote: type, transaction, message */
		memcpy(answered, data, 7);
		answered[7] = 0x01;
		/* mem_seg_len is ONE byte on the wire: the vendor's 45-byte reply has
		 * "01 23 00" then "02", and its first record starts at offset 11. */
		answered[10] = (uint8_t)(count & 0xff);
		for (unsigned i = 0; i < count; i++) {
			uint32_t size = ipcr.memory[i].size;
			uint32_t type = ipcr.memory[i].type;
			uint64_t addr = 0;

			/* real host memory, published in the card's own stage one table: the
			 * radio writes the board data and the calibration straight into it */
			if (wifi_mem_real != 2 && mem_host_ready && i < 2 && mem_host_iova[i]) {
				addr = mem_host_iova[i];
			} else if (wifi_mem_real != 1) {
				addr = 0xa3000000ull + (uint64_t)i * 0x2000000ull;
			} else if (seg_iova[i] && seg_size[i] >= size) {
				addr = seg_iova[i];
			} else if (size && size <= 64u * 1024 * 1024) {
				vm_offset_t memory = 0;
				uint64_t fresh = 0;
				if (dma_allocate(size, true, &memory, &fresh)) {
					seg_iova[i] = fresh;
					seg_size[i] = size;
					addr = fresh;
					hakiospcie_tl("QMI probe: %u bytes of host memory for type %u at %#llx\n",
					    size, type, addr);
				}
			}
			if (!addr) {
				addr = 0xa3000000ull + (uint64_t)i * 0x2000000ull;
				hakiospcie_tl("QMI probe: no host memory for type %u, falling back to %#llx\n",
				    type, addr);
			}

			if (i == 0 && wifi_seg0) { addr = wifi_seg0; }
			if (i == 1 && wifi_seg1) { addr = wifi_seg1; }
			memcpy(answered + at, &addr, 8);
			memcpy(answered + at + 8, &size, 4);
			memcpy(answered + at + 12, &type, 4);
			answered[at + 16] = 0x00;
			hakiospcie_tl("QMI probe: echoing type %u, %u bytes at %#llx\n", type, size, addr);
			at += 17;
		}
		{
			unsigned body = at - 7;
			unsigned tlv = body - 3;
			/* both lengths follow from at, which now starts at 14 */

			answered[5] = (uint8_t)(body & 0xff);
			answered[6] = (uint8_t)((body >> 8) & 0xff);
			answered[8] = (uint8_t)(tlv & 0xff);
			answered[9] = (uint8_t)((tlv >> 8) & 0xff);
		}
		data = answered;
		length = at;
		hakiospcie_tl("QMI probe: answering from the request itself: %u bytes, %u segments\n", at, count);
	} else if (length >= 7 && ((const uint8_t *)data)[3] == 0x4c) {
		hakiospcie_tl("QMI probe: device info out, %u bytes\n", length);
	} else if (length >= 12 && ((const uint8_t *)data)[3] == 0x25) {
		/* the board file download: one segment at a time, and the radio answers each */
		const uint8_t *b = (const uint8_t *)data;
		unsigned at;
		hakiospcie_tl("QMI probe: 0x25 out, %u bytes\n", length);
		for (at = 0; at + 8 <= 32 && at < length; at += 8)
			hakiospcie_tl("QMI probe: 0x25 %02u: %02x %02x %02x %02x %02x %02x %02x %02x\n",
			    at, b[at], b[at+1], b[at+2], b[at+3], b[at+4], b[at+5], b[at+6], b[at+7]);
		if (length >= 16) {
			at = length - 16;
			hakiospcie_tl("QMI probe: 0x25 tail %u: %02x %02x %02x %02x %02x %02x %02x %02x\n",
			    at, b[at], b[at+1], b[at+2], b[at+3], b[at+4], b[at+5], b[at+6], b[at+7]);
			hakiospcie_tl("QMI probe: 0x25 tail %u: %02x %02x %02x %02x %02x %02x %02x %02x\n",
			    at + 8, b[at+8], b[at+9], b[at+10], b[at+11], b[at+12], b[at+13], b[at+14], b[at+15]);
		}
	} else if (wifi_mem_build && length >= 7 && ((const uint8_t *)data)[3] == 0x36 && ((const uint8_t *)data)[4] == 0) {
		/* The two regions are inside the 45 MB window dma_prepare() mapped; the
		 * firmware windows stay below the CE rings and skb slots, and page aligned. */
		uint8_t built[47];
		uint64_t first = 0xa3000000ull, second = 0xa3200000ull;
		uint32_t first_size = 65530, second_size = 262202, zero = 0;
		unsigned found = 0;
		for (unsigned at = 7; at + 8 <= length && found < 2; at++) {
			uint64_t value = 0;
			memcpy(&value, (const uint8_t *)data + at, sizeof(value));
			if (value < WIFI_ALLOC_IOVA || value >= WIFI_DATA_LIMIT || (value & 4095)) { continue; }
			if (found == 0) { first = value; } else { second = value; }
			found++;
		}
		memcpy(built, data, 5);
		built[5] = 0x28; built[6] = 0x00;
		built[7] = 0x01; built[8] = 0x25; built[9] = 0x00;
		built[10] = 0x02;
		memcpy(built + 11, &first, 8);
		built[19] = 0x00;
		memcpy(built + 20, &first_size, 4);
		memcpy(built + 24, &zero, 4);
		built[28] = 0x00;
		memcpy(built + 29, &second, 8);
		built[37] = 0x00;
		memcpy(built + 38, &second_size, 4);
		memcpy(built + 42, &zero, 4);
		built[46] = 0x00;
		hakiospcie_tl("QMI probe: composing a 47 byte reply, eighteen bytes a segment: %#llx/%u and %#llx/%u\n",
		    first, first_size, second, second_size);
		data = built;
		length = sizeof(built);
	} else if (wifi_mem_align && length >= 12 && ((const uint8_t *)data)[3] == 0x36 && ((const uint8_t *)data)[4] == 0) {
		uint8_t *editable = (uint8_t *)data;
		uint64_t mask = (uint64_t)wifi_mem_align - 1;
		for (unsigned at = 7; at + 8 <= length; at++) {
			uint64_t value = 0;
			memcpy(&value, editable + at, sizeof(value));
			if (value < WIFI_ALLOC_IOVA || value >= WIFI_DATA_LIMIT || (value & mask) == 0) { continue; }
			uint64_t fixed = value & ~mask;
			memcpy(editable + at, &fixed, sizeof(fixed));
			hakiospcie_tl("QMI probe: segment address %#llx aligned down to %#llx\n",
			    value, fixed);
		}
	} else if (length >= 12 && ((const uint8_t *)data)[3] == 0x36 && ((const uint8_t *)data)[4] == 0) {
		const uint8_t *body = (const uint8_t *)data + 7;
		unsigned reported = body[0];
		hakiospcie_tl("QMI probe: the reply carries %u segments\n", reported);
		for (unsigned i = 0; i < reported && i < 4; i++) {
			uint64_t addr = 0; uint32_t size = 0, type = 0;
			memcpy(&addr, body + 1 + i * 17, sizeof(addr));
			memcpy(&size, body + 9 + i * 17, sizeof(size));
			memcpy(&type, body + 13 + i * 17, sizeof(type));
			hakiospcie_tl("QMI probe: segment %u: %#llx for %u bytes, type %u\n", i, addr, size, type);
		}
	}
	{
		/*
		 * The last piece of a file has to carry end = 1, or the radio keeps
		 * waiting for more pieces and never looks at what follows.  Our QMI
		 * encoder writes that byte as zero, so set it here: a piece whose
		 * total_size is no larger than one piece is the last one.
		 */
		uint8_t *b = (uint8_t *)(uintptr_t)data;

		if (length >= 24 && b[3] == 0x25) {
			/* total_size is the fourth TLV, at a fixed place in this message */
			unsigned at, total = 0xffffffffu, end_at = 0;

			for (at = 7; at + 7 <= 40 && at + 7 <= (unsigned)length; at++) {
				if (b[at] == 0x11 && b[at + 1] == 0x04 && b[at + 2] == 0x00) {
					total = b[at + 3] | (b[at + 4] << 8) | ((unsigned)b[at + 5] << 16) | ((unsigned)b[at + 6] << 24);
					break;
				}
			}
			/* end and bdf_type are the last eight bytes: end, then bdf type */
			if (b[length - 8] == 0x14 && b[length - 7] == 0x01 && b[length - 6] == 0x00) {
				end_at = (unsigned)length - 5;
			}
			if (end_at != 0 && total <= 6144 && b[end_at] != 1) {
				b[end_at] = 1;
				hakiospcie_tl("QMI probe: last piece of %u bytes: end set to 1\n", total);
			}
		}
	}
	/* HAKIOS: the vendor's host takes 168 ms to build this reply; the firmware may need that
	 * time to arm its response handler, and refuse an answer that arrives in microseconds. */
	if (wifi_mem_wait && length >= 7 && ((const uint8_t *)data)[3] == 0x36 && ((const uint8_t *)data)[4] == 0) {
		hakiospcie_tl("QMI probe: holding the memory reply %u us before it leaves\n", wifi_mem_wait);
		delay(wifi_mem_wait);
	}
	if (wifi_qrtr_resume) {
		/* HAKIOS: the radio stops sending after a fixed number of frames. QRTR refills
		 * its send credit with a RESUME_TX; hand one back with every reply we send. */
		struct hakiospcie_qrtr_control grant = {7, {node, to_port, 0, 0}};

		if (!ipcr_qrtr_send(7, mine->id, node, to_port, &grant, sizeof(grant))) {
			hakiospcie_tl("QMI probe: the credit grant did not go out\n");
		} else {
			hakiospcie_tl("QMI probe: credit granted to node %u port %#x from port %#x\n",
			    node, to_port, mine->id);
		}
	}
	bool sent = ipcr_qrtr_send(1, mine->id, node, to_port, data, (unsigned)length);
	if (sent && length >= 7 && ((const uint8_t *)data)[3] == 0x20) {
		daemon_start(node, to_port);
	}
	return sent ? 0 : -EIO;
}

/* what the radio has already told us about, so a lookup can be answered from memory */
struct qrtr_known {
	uint32_t service, version, instance, node, port;
	struct qrtr_known *next;
};

static struct qrtr_known *qrtr_known;

static void
qrtr_remember(bool found, uint32_t service, uint32_t version, uint32_t instance, uint32_t node, uint32_t port)
{
	struct qrtr_known *known = qrtr_known, **at = &qrtr_known;

	while (known != NULL) {
		if (known->service == service && known->version == version && known->instance == instance) {
			break;
		}
		known = known->next;
	}
	if (!found) {
		if (known != NULL) {
			*at = known->next;
			kfree_type(struct qrtr_known, known);
		}
		return;
	}
	if (known == NULL) {
		known = kalloc_type(struct qrtr_known, Z_WAITOK | Z_ZERO);
		if (known == NULL) {
			return;
		}
		known->service = service; known->version = version; known->instance = instance;
		known->next = qrtr_known; qrtr_known = known;
	}
	known->node = node; known->port = port;
}

static int
qrtr_lookup(struct hakios_qrtr_port *port, uint32_t service, uint32_t version, uint32_t instance)
{
	struct qrtr_port *mine = (struct qrtr_port *)port;
	struct qrtr_lookup *ask;
	/* QRTR_TYPE_NEW_LOOKUP is 8, its body (service, version, instance); the router answers with NEW_SERVER. */
	struct hakiospcie_qrtr_control control = {0};

	if (mine == NULL) {
		return -EINVAL;
	}
	for (ask = mine->lookups; ask != NULL; ask = ask->next) {
		if (ask->service == service && ask->version == version && ask->instance == instance) {
			break;
		}
	}
	if (ask == NULL) {
		ask = kalloc_type(struct qrtr_lookup, Z_WAITOK | Z_ZERO);
		if (ask == NULL) {
			return -ENOMEM;
		}
		ask->service = service; ask->version = version; ask->instance = instance;
		ask->next = mine->lookups; mine->lookups = ask;
	}
	for (struct qrtr_known *known = qrtr_known; known != NULL; known = known->next) {
		if (known->service != service ||
		    (version != 0xffffffffu && known->version != version) ||
		    (instance != 0xffffffffu && known->instance != instance)) {
			continue;
		}
		hakiospcie_tl("wifi-pcie: service %#x version %u instance %u is already known: node %u port %#x\n",
		    service, version, instance, known->node, known->port);
		if (((struct qrtr_port *)port)->server != NULL) {
			((struct qrtr_port *)port)->server(((struct qrtr_port *)port)->context, true, service, version, instance, known->node, known->port);
		}
		return 0;
	}
	control.command = 8;
	control.words[0] = service;
	control.words[1] = version;
	control.words[2] = instance;
	if (!ipcr_qrtr_send(8, mine->id, 0xffffffffu, QRTR_CONTROL_PORT, &control, sizeof(control))) {
		return -EIO;
	}
	hakiospcie_tl("wifi-pcie: asked the router where service %#x version %u instance %u is\n",
	    service, version, instance);
	return 0;
}

static void
qrtr_close(struct hakios_qrtr_port *port)
{
	struct qrtr_port *mine = (struct qrtr_port *)port, **at = &qrtr_ports;

	if (mine == NULL) {
		return;
	}
	while (mine->lookups != NULL) {
		struct qrtr_lookup *ask = mine->lookups;

		mine->lookups = ask->next;
		kfree_type(struct qrtr_lookup, ask);
	}
	while (*at != NULL && *at != mine) {
		at = &(*at)->next;
	}
	if (*at == mine) {
		*at = mine->next;
	}
	kfree_type(struct qrtr_port, mine);
}

static const struct hakios_qrtr_ops qrtr_ops = {
	.open = qrtr_open,
	.send = qrtr_send,
	.lookup = qrtr_lookup,
	.close = qrtr_close,
};

bool
hakios_qrtr_attach(int (*send)(const void *, unsigned))
{
	qrtr_send_raw = send;
	qrtr_send_saved = send;
	hakios_qmi_set_transport(&qrtr_ops);
	hakiospcie_tl("wifi-pcie: the QRTR router is up (one node of our own, ports 0x%x and up)\n", qrtr_next_port);
	return true;
}

/* One whole QRTR packet, as it came off the IPCR channel. */
void
hakios_qrtr_deliver(const void *packet, unsigned length)
{
	struct hakiospcie_qrtr_header header = {0};
	const uint8_t *data = (const uint8_t *)packet;
	unsigned offset;

	if (length < sizeof(header) || data[0] != 1) {
		return;
	}
	memcpy(&header, data, sizeof(header));
	offset = sizeof(header);
	if (offset > length || header.size > length - offset) {
		return;
	}
	if (header.dest_port != QRTR_CONTROL_PORT) {
		hakiospcie_tl("wifi-pcie: QMI receive %u bytes for port %#x from node %u port %#x\n",
		    header.size, header.dest_port, header.source_node, header.source_port);
	}
	if (header.dest_port == QRTR_CONTROL_PORT && header.size >= 8) {
		/* NEW_SERVER (4) and DEL_SERVER (5): (service, instance << 8 | version, node, port). */
		struct hakiospcie_qrtr_control control = {0};

		memcpy(&control, data + offset, header.size < sizeof(control) ? header.size : sizeof(control));
		if (control.command == 4 || control.command == 5) {
			uint32_t service = control.words[0];
			uint32_t version = control.words[1] & 255;
			uint32_t instance = control.words[1] >> 8;

			qrtr_remember(control.command == 4, service, version, instance, control.words[2], control.words[3]);
			hakiospcie_tl("wifi-pcie: the router says service %#x version %u instance %u is %s (node %u port %#x)\n",
			    service, version, instance, control.command == 4 ? "there" : "gone",
			    control.words[2], control.words[3]);
			for (struct qrtr_port *port = qrtr_ports; port != NULL; port = port->next) {
				if (port->server == NULL) {
					continue;
				}
				for (struct qrtr_lookup *ask = port->lookups; ask != NULL; ask = ask->next) {
					if (ask->service != service ||
					    (ask->version != 0xffffffffu && ask->version != version) ||
					    (ask->instance != 0xffffffffu && ask->instance != instance)) {
						continue;
					}
					port->server(port->context, control.command == 4, service, version, instance,
					    control.words[2], control.words[3]);
				}
			}
		}
		return;
	}
	for (struct qrtr_port *port = qrtr_ports; port != NULL; port = port->next) {
		if (port->id == header.dest_port && port->receive != NULL) {
			port->receive(port->context, header.source_node, header.source_port, data + offset, header.size);
			return;
		}
	}
}

void
hakios_qrtr_poll(void)
{
}

void
hakios_qrtr_detach(void)
{
	if (qrtr_keep_ports) {
		/* A cold re-attach is coming: keep the ports (the QMI session holds
		 * one) and only drop the transport. */
		qrtr_send_raw = NULL;
		hakios_qmi_set_transport(NULL);
		hakiospcie_tl("wifi-pcie: the QRTR ports are kept for the second boot\n");
		return;
	}
	while (qrtr_ports != NULL) {
		qrtr_close((struct hakios_qrtr_port *)qrtr_ports);
	}
	qrtr_send_raw = NULL;
	hakios_qmi_set_transport(NULL);
}

int
hakiospcie_lx_os_thread(const char *name, void (*function)(void *), void *argument)
{
	thread_t thread;

	if (kernel_thread_start((thread_continue_t)function, argument, &thread) != KERN_SUCCESS) {
		return EAGAIN;
	}
	thread_set_thread_name(thread, name);
	thread_deallocate(thread);
	return 0;
}

void
hakiospcie_lx_os_wakeup(const void *address)
{
	wakeup((event_t)address);
}

/*
 * The object built by tools/mk-ath11k.sh has these: lx_start() brings the radio up (it is the entry point the
 * Linux driver's probe ends in), lx_stop() puts it down. This is what the stages call.
 */
extern int lx_start(void);
extern void lx_stop(void);

int
hakios_lx_start(void)
{
	int result = lx_start();

	hakiospcie_tl("wifi-pcie: the ath11k object returned %d\n", result);
	return result;
}

void
hakios_lx_stop(void)
{
	lx_stop();
}

/* The radio's MHI execution environment, for readers outside this file: 0x2 is mission mode, 0x3 is the
   system error the firmware raises when it gives up, and any other value names where it stopped. */
/* Walk what the radio owns and print runs that look like source references.  The memory is
   46 MB of firmware heap; a byte loop was still running when the stage gave up, so the test
   is done a 32-bit word at a time (word scan: four printable bytes, then read the run). */
static void
scan_radio_words(unsigned limit)
{
    unsigned printed = 0, scanned = 0;

    hakiospcie_tl("QMI probe: searching what the radio owns: %u allocations\n", dma_space.allocation_count);
    for (unsigned a = 0; a < dma_space.allocation_count && printed < limit; a++) {
        const unsigned char *p = (const unsigned char *)(dma_space.allocations[a].cached != 0 ?
            dma_space.allocations[a].cached : dma_space.allocations[a].uncached);
        unsigned size = dma_space.allocations[a].size;
        unsigned words;

        if (p == NULL || size == 0 || (uintptr_t)p < 0x1000) {
            continue;
        }
        words = size / 4;
        scanned += size;
        for (unsigned i = 0; i + 1 < words && printed < limit; i++) {
            uint32_t v = ((const uint32_t *)p)[i];
            unsigned run = 0, has_dotc = 0, digits = 0;

            if (v & 0x80808080u) {
                continue;               /* high bit set in some byte: not text */
            }
            for (unsigned k = 0; k < 4; k++) {
                unsigned char c = (unsigned char)(v >> (8 * k));
                if (c < 0x20 || c > 0x7e) {
                    break;
                }
                run++;
            }
            if (run != 4) {
                continue;
            }
            /* Four printable bytes: extend to the end of the run and judge it. */
            {
                unsigned start = i * 4, n = 4;
                while (start + n < size && n < 96) {
                    unsigned char c = p[start + n];
                    if (c < 0x20 || c > 0x7e) {
                        break;
                    }
                    n++;
                }
                for (unsigned j = 0; j < n; j++) {
                    unsigned char c = p[start + j];
                    if (c == '.') {
                        has_dotc = 1;
                    }
                    if (c >= '0' && c <= '9') {
                        digits = 1;
                    }
                }
                if (n >= 8 && has_dotc && digits) {
                    char text[97];
                    for (unsigned j = 0; j < n; j++) {
                        text[j] = (char)p[start + j];
                    }
                    text[n] = '\0';
                    hakiospcie_tl("QMI probe: the radio says [%#x]: %s\n", start, text);
                    printed++;
                }
            }
        }
    }
    hakiospcie_tl("QMI probe: the radio's own words: %u lines out of %u bytes\n", printed, scanned);
}

void
hakiospcie_wifi_dump_fault(const char *why)
{
	if (rd(bar, 0x128) == 3) { hakiospcie_wifi_rddm_dump(); }
	scan_pool_text(why);
    if (!dma_space.owned) {
        return;
    }
    uint32_t fsr = rd(dma_space.cb, 0x58);
    uint64_t far = rd64(dma_space.cb + 0x60);
    uint32_t sctlr = rd(dma_space.cb, 0x00), ttbr0 = rd(dma_space.cb, 0x20);
    uint32_t global = rd(dma_space.mmio, 0x48);
    uint32_t sid = rd(dma_space.mmio, 0x1400 + 4 * dma_space.context) & 0xffff;
    hakiospcie_tl("QMI probe: fault %s: EE %#x MHISTATUS %#x BHI %#x BHIE %#x\n",
        why, rd(bar, 0x128), rd(bar, 0x12c), rd(bar, 0x28), rd(bar, 0x224));
    hakiospcie_tl("QMI probe: fault %s: SMMU CB FSR %#x FAR %#llx SCTLR %#x TTBR0 %#x, global %#x SID %#x\n",
        why, fsr, far, sctlr, ttbr0, global, sid);
    hakiospcie_tl("QMI probe: fault %s: windows mapped %#llx %#llx, control %#llx\n",
        why, (unsigned long long)WIFI_DMA_IOVA, (unsigned long long)(WIFI_DMA_IOVA + WIFI_DMA_SIZE),
        (unsigned long long)dma_space.control);
    if ((rd(bar, 0x128) & 0x3fu) == 3u) {
        scan_radio_words(400);            /* the firmware has crashed: ask it what it was doing */
    }
}

void
hakiospcie_wifi_mhi_state(unsigned *ee, unsigned *bhi, unsigned *bhie)
{
    if (bar == 0) {
        *ee = *bhi = *bhie = 0xffffffffu;   /* nothing mapped: say so rather than fault */
        return;
    }
    *ee = rd(bar, 0x128);           /* MHISTATUS: bits 5..0 are the execution environment */
    *bhi = rd(bar, 0x28);           /* BHI interrupt status */
    *bhie = rd(bar, 0x224);         /* BHI error status */
}

/*
 * Send a wlan-mode request ourselves.  ath11k's own path refuses mode 1 (FTM) with -EINVAL before the
 * frame reaches the QRTR link, and FTM is the one mode in which this firmware is expected to start the
 * WLAN MAC without a calibration.  Frame: 00 xx 00 22 00 0b 00 | 01 04 00 <mode> 00 00 00 | 10 01 00 00.
 */
int
hakios_qmi_mode_send(unsigned mode)
{
    uint8_t frame[18];
    static uint32_t txn = 0x40;

    if (qrtr_send_raw == 0 || ipcr.channels == 0 || ipcr.service_port == 0) {
        return -1;
    }
    txn = (txn + 1) & 0xffff;
    frame[0] = 0x00;
    frame[1] = (uint8_t)(txn & 0xff);
    frame[2] = (uint8_t)((txn >> 8) & 0xff);
    frame[3] = 0x22;
    frame[4] = 0x00;
    frame[5] = 0x0b;
    frame[6] = 0x00;
    frame[7] = 0x01; frame[8] = 0x04; frame[9] = 0x00;
    frame[10] = (uint8_t)mode; frame[11] = 0x00; frame[12] = 0x00; frame[13] = 0x00;
    frame[14] = 0x10; frame[15] = 0x01; frame[16] = 0x00; frame[17] = 0x00;
    hakiospcie_tl("QMI probe: the mode %u frame goes out by hand\n", mode);
    return ipcr_qrtr_send(1, 0x4000u, ipcr.service_node, ipcr.service_port, frame, sizeof(frame)) > 0 ? 0 : -1;
}
