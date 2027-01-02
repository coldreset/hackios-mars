/*
 * The IPA's data path for this processor: GSI rings, the IPA's endpoints for the application
 * processor, and the immediate commands that give the IPA its tables.
 *
 * The IPA (Qualcomm's "IP accelerator", here IPA 4.9 with GSI 2.9) moves packets between the
 * modem and this processor. Each side has "endpoints" (pipes) in the IPA and "channels" in the
 * GSI (the DMA engine beside it): a channel is a ring of transfer elements (TREs: address, length,
 * flags; 16 bytes) that this processor fills and the hardware consumes, and an event ring the
 * hardware fills with one event per finished TRE. Writing a doorbell register tells the hardware
 * how far the ring is filled; the event ring's write pointer, read from a register, tells us how
 * far the hardware got. No interrupt is used: the interface's thread polls (hakios.cell.c).
 *
 * The WAN GSI mapping below was measured from this phone's live Android driver:
 * IPA_CLIENT_APPS_WAN_PROD is GSI channel 2, event ring 0;
 * IPA_CLIENT_APPS_WAN_CONS is GSI channel 12, event ring 4.
 * Those IPA client IDs (34 and 35) are not hardware endpoint register indices. The SM8350
 * vendor v4.9 table maps the producer to endpoint 2 and the AP WAN consumer to endpoint 20;
 * endpoint 12 belongs to the modem's Q6 LAN consumer.
 * IPA v4.9's remaining AP mapping is command endpoint 7/channel 6 and LAN endpoint 11/channel 7.
 * What this processor needs, as Linux's driver sets them up for IPA 4.11 (drivers/net/ipa,
 * ipa_data-v4.11.c, gsi.c, ipa_endpoint.c, ipa_cmd.c, ipa_table.c; the register layout from
 * reg/gsi_reg-v4.11.c and reg/ipa_reg-v4.11.c):
 *   - the command endpoint (7, channel 6): immediate commands to the IPA itself, which is how it
 *     is told where its filter and route tables and its header table are;
 *   - the "LAN" receive endpoint (11, channel 7): the IPA's default route (what matches no rule)
 *     and its exceptions end here; it is looked at and dropped;
 *   - the WAN producer endpoint (2, channel 2): IP packets to the modem, each behind a QMAP
 *     header (4 bytes: pad length, mux id, packet length, big-endian);
 *   - the WAN consumer endpoint (20, channel 12): IP packets from the modem, QMAP-framed, several
 *     per buffer (the IPA aggregates them until 12 KB or 500 us).
 * No checksum offload, no status packets: the network stack computes its checksums itself and
 * the modem is told QMAP without checksum (hakios.mpss.c, WDA Set Data Format).
 *
 * All of this is done before the modem starts (Linux does the same): the tables the commands
 * write hold pointers to one "zero rule", and the modem then writes its own rules into its part
 * of them. The IPA reaches this memory through the SMMU context the modem driver gave it, which
 * shows DDR as it is (physical addresses). The memory is cached for us, so every buffer is
 * written back and dropped from the cache (dc civac) before the hardware looks at it and before
 * we look at what the hardware wrote.
 *
 * modem_ipa_data_off=1: none of this. modem_ipa_data_trace=1: a line per packet.
 */
#include <kern/clock.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <mach/vm_param.h>
#include <pexpert/pexpert.h>
#include <sys/systm.h>
#include <vm/vm_kern.h>
#include <sys/hakios.ipa.h>

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern uint64_t kvtophys(vm_offset_t va);
extern void FlushPoC_DcacheRegion(vm_offset_t va, size_t length);

static LCK_GRP_DECLARE(ipa_lock_group, "hakios-ipa");
static LCK_MTX_DECLARE(ipa_lock, &ipa_lock_group);

/* ---- the registers ---------------------------------------------------------------------------- */

/*
 * Where the IPA and the GSI are. These are the values of the first phone (POCO X5 Pro, SM7325),
 * which another Qualcomm phone overrides from its own device tree: the "reg" of the node whose
 * compatible is "qcom,ipa" (reg-names "ipa-base" and "gsi-base"), passed as boot-args soc_ipa_base
 * and soc_gsi_base (tools/soc-args.py reads them off the phone's fdt). The IPA driver has one
 * execution environment's worth of GSI registers mapped, from the inter-EE masks to the scratch.
 */
#define IPA_REGS_PHYS_DEFAULT   0x01e40000ull
#define GSI_PHYS_DEFAULT        0x01e04000ull
#define IPA_REGS_SIZE           0x1000
#define GSI_FROM                0xc000          /* what is used of the GSI's registers: from the inter-EE masks (0xc020) to the scratch (0x12400) */
#define GSI_SIZE                0x7000

static uint64_t ipa_regs_phys = IPA_REGS_PHYS_DEFAULT, gsi_phys = GSI_PHYS_DEFAULT;
static uint64_t ipa_sram_phys = 0x01e50000ull;
static vm_offset_t ipa_regs, gsi_regs, ipa_sram;         /* gsi_regs maps gsi_phys + GSI_FROM */
static uint32_t mem_offset;                     /* the local memory's offset within the IPA's shared memory */
static bool low_dma;

static inline uint32_t
ipa_rd(uint32_t offset)
{
	return *(volatile uint32_t *)(ipa_regs + offset);
}

static inline void
ipa_wr(uint32_t offset, uint32_t value)
{
	*(volatile uint32_t *)(ipa_regs + offset) = value;
	__asm__ volatile ("dsb sy" ::: "memory");
}

static inline void
sram_wr64(uint32_t offset, uint64_t value)
{
	*(volatile uint64_t *)(ipa_sram + mem_offset + offset) = value;
	__asm__ volatile ("dsb sy" ::: "memory");
}

static inline uint64_t
sram_rd64(uint32_t offset)
{
	return *(volatile uint64_t *)(ipa_sram + mem_offset + offset);
}

static inline uint32_t
gsi_rd(uint32_t offset)
{
	return *(volatile uint32_t *)(gsi_regs + (offset - GSI_FROM));
}

static inline void
gsi_wr(uint32_t offset, uint32_t value)
{
	*(volatile uint32_t *)(gsi_regs + (offset - GSI_FROM)) = value;
	__asm__ volatile ("dsb sy" ::: "memory");
}

/* The GSI's registers for our execution environment (EE 0; another EE's are 0x4000 further) */
#define CH_CNTXT(c, n)          (0xf000 + 0x80 * (c) + 4 * (n))        /* n 0..3: type/dir/event ring/state, length, address */
#define CH_QOS(c)               (0xf05c + 0x80 * (c))
#define CH_SCRATCH(c, n)        (0xf060 + 0x80 * (c) + 4 * (n))
#define EV_CNTXT(e, n)          (0x10000 + 0x80 * (e) + 4 * (n))       /* n 0..13: type/state, length, address, read/write pointers, moderation, MSI */
#define CH_DOORBELL(c)          (0x11000 + 8 * (c))
#define EV_DOORBELL(e)          (0x11100 + 8 * (e))
#define GSI_STATUS              0x12000
#define CH_CMD                  0x12008
#define EV_CH_CMD               0x12010
#define CNTXT_TYPE_IRQ          0x12080
#define CNTXT_TYPE_IRQ_MSK      0x12088
#define CNTXT_SRC_CH_IRQ        0x12090
#define CNTXT_SRC_EV_CH_IRQ     0x12094
#define CNTXT_SRC_CH_IRQ_MSK    0x12098
#define CNTXT_SRC_EV_CH_IRQ_MSK 0x1209c
#define CNTXT_SRC_CH_IRQ_CLR    0x120a0
#define CNTXT_SRC_EV_CH_IRQ_CLR 0x120a4
#define CNTXT_SRC_IEOB_IRQ      0x120b0
#define CNTXT_SRC_IEOB_IRQ_MSK  0x120b8
#define CNTXT_SRC_IEOB_IRQ_CLR  0x120c0
#define CNTXT_GLOB_IRQ_STTS     0x12100
#define CNTXT_GLOB_IRQ_EN       0x12108
#define CNTXT_GLOB_IRQ_CLR      0x12110
#define CNTXT_GSI_IRQ_STTS      0x12118
#define CNTXT_GSI_IRQ_EN        0x12120
#define CNTXT_GSI_IRQ_CLR       0x12128
#define CNTXT_INTSET            0x12180
#define ERROR_LOG               0x12200
#define ERROR_LOG_CLR           0x12210
#define INTER_EE_SRC_CH_IRQ_MSK 0xc020
#define INTER_EE_SRC_EV_CH_IRQ_MSK 0xc024

#define GSI_CH_ALLOCATE         0x0     /* channel commands (CH_CMD bits 31:24; the channel in 7:0) */
#define GSI_CH_START            0x1
#define GSI_CH_STOP             0x2
#define GSI_CH_RESET            0x9
#define GSI_CH_DE_ALLOC         0xa
#define GSI_EVT_ALLOCATE        0x0     /* event ring commands (EV_CH_CMD, the same layout) */
#define GSI_EVT_RESET           0x9
#define GSI_EVT_DE_ALLOC        0xa
#define CH_STATE_NOT_ALLOCATED  0       /* CH_CNTXT 0 bits 23:20 */
#define CH_STATE_ALLOCATED      1
#define CH_STATE_STARTED        2
#define CH_STATE_STOPPED        3
#define EV_STATE_NOT_ALLOCATED  0       /* EV_CNTXT 0 bits 23:20 */
#define EV_STATE_ALLOCATED      1
#define GSI_CHANNEL_TYPE_GPI    2
#define ELEMENT_SIZE            16

/* The IPA's endpoint registers (0x70 apart) */
#define ENDP_INIT_CFG(ep)       (0x808 + 0x70 * (ep))
#define ENDP_INIT_NAT(ep)       (0x80c + 0x70 * (ep))
#define ENDP_INIT_HDR(ep)       (0x810 + 0x70 * (ep))
#define ENDP_INIT_HDR_EXT(ep)   (0x814 + 0x70 * (ep))
#define ENDP_INIT_HDR_METADATA_MASK(ep) (0x818 + 0x70 * (ep))
#define ENDP_INIT_HDR_METADATA(ep)   (0x81c + 0x70 * (ep))
#define ENDP_INIT_MODE(ep)      (0x820 + 0x70 * (ep))
#define ENDP_INIT_AGGR(ep)      (0x824 + 0x70 * (ep))
#define ENDP_INIT_HOL_BLOCK_EN(ep) (0x82c + 0x70 * (ep))
#define ENDP_INIT_HOL_BLOCK_TIMER(ep) (0x830 + 0x70 * (ep))
#define ENDP_INIT_DEAGGR(ep)    (0x834 + 0x70 * (ep))
#define ENDP_INIT_RSRC_GRP(ep)  (0x838 + 0x70 * (ep))
#define ENDP_INIT_SEQ(ep)       (0x83c + 0x70 * (ep))
#define ENDP_INIT_CONN_TRACK(ep) (0x850 + 0x70 * (ep))
#define ENDP_STATUS(ep)         (0x840 + 0x70 * (ep))
#define IPA_ENABLED_PIPES       0x38
#define IPA_SHARED_MEM_SIZE     0x54            /* bits 31:16: the local memory's offset in 8-byte units */
#define IPA_FILT_ROUT_HASH_FLUSH 0x14c

/* ---- memory the hardware reads and writes ------------------------------------------------------ */

struct dma {
	vm_offset_t     virt;
	uint64_t        phys;
};
static uint64_t command_dma_base, command_dma_next;
static uint32_t command_dma_size;
static struct { vm_offset_t base, end; } command_dma_ranges[16];
static unsigned command_dma_range_count;

/* One page (16 KB), zeroed, written out of the cache; false if there is none. */
static bool
dma_page(struct dma *d)
{
	vm_offset_t virt = 0;

	/* The IPA SMMU window is 0x80000000..0x280000000; other allocations are unreachable. */
	for (unsigned attempt = 0; attempt < 64; attempt++) {
		if (low_dma) {
			if (kmem_alloc_contig(kernel_map, &virt, PAGE_SIZE, PAGE_MASK, 0x3fffffu, 0,
			    KMA_KOBJECT | KMA_ZERO | KMA_DATA | KMA_LOMEM, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
				return false;
			}
		} else if (kmem_alloc(kernel_map, &virt, PAGE_SIZE, KMA_KOBJECT | KMA_ZERO | KMA_DATA,
		    VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
			return false;
		}
		uint64_t phys = kvtophys(virt);

		if (phys >= 0x80000000ull && phys < 0x280000000ull) {
			d->virt = virt;
			d->phys = phys;
			FlushPoC_DcacheRegion(virt, PAGE_SIZE);
			return true;
		}
		kmem_free(kernel_map, virt, PAGE_SIZE);
		virt = 0;
	}
	return false;
}

static bool
dma_page_command(struct dma *d)
{
	if (command_dma_next + PAGE_SIZE > command_dma_base + command_dma_size) {
		return false;
	}
	d->phys = command_dma_next;
	command_dma_next += PAGE_SIZE;
	d->virt = ml_io_map(d->phys, PAGE_SIZE);
	if (d->virt == 0) {
		return false;
	}
	if (command_dma_range_count < sizeof(command_dma_ranges) / sizeof(command_dma_ranges[0])) {
		command_dma_ranges[command_dma_range_count].base = d->virt;
		command_dma_ranges[command_dma_range_count].end = d->virt + PAGE_SIZE;
		command_dma_range_count++;
	}
	for (uint32_t at = 0; at < PAGE_SIZE; at++) {
		((volatile uint8_t *)d->virt)[at] = 0;
	}
	__asm__ volatile ("dsb sy" ::: "memory");
	return true;
}

/* Written back and dropped from the cache: before the hardware reads it, and before we read what the hardware wrote. */
static inline void
dma_sync(vm_offset_t virt, size_t size)
{
	for (unsigned n = 0; n < command_dma_range_count; n++) {
		if (virt >= command_dma_ranges[n].base && virt < command_dma_ranges[n].end) {
			__asm__ volatile ("dsb sy" ::: "memory");
			return;
		}
	}
	vm_offset_t from = virt & ~63ul;

	FlushPoC_DcacheRegion(from, ((virt + size + 63) & ~63ul) - from);
	__asm__ volatile ("dsb sy" ::: "memory");
}

/* ---- the channels ------------------------------------------------------------------------------ */

struct tre {
	uint64_t        addr;
	uint16_t        len_opcode;     /* bytes to transfer, or the immediate command's opcode */
	uint16_t        reserved;
	uint32_t        flags;          /* TRE_* */
};
#define TRE_CHAIN               (1u << 0)
#define TRE_IEOT                (1u << 9)       /* an event when done */
#define TRE_BEI                 (1u << 10)      /* ... but no interrupt for it */
#define TRE_TYPE_XFER           (2u << 16)
#define TRE_TYPE_COMMAND        (3u << 16)

struct event {
	uint64_t        xfer;           /* the address of the TRE that finished */
	uint16_t        len;            /* bytes moved (what a receive buffer got) */
	uint8_t         reserved1;
	uint8_t         code;
	uint16_t        reserved2;
	uint8_t         type;
	uint8_t         chid;
};

struct channel {
	const char *    name;
	uint8_t         id, ring_id, endpoint;  /* the channel, its event ring, the IPA's endpoint */
	bool            to_ipa, command, qmap, aggregate, close_eof;
	uint32_t        slots;          /* TREs in the ring, and buffers (a power of two; they fit one page: at most 1024) */
	uint32_t        tlv;            /* the endpoint's TLV FIFO: how many TREs may be outstanding */
	uint32_t        buffer_size;    /* bytes per slot (a divisor or a multiple of the page size) */
	struct dma      tre_ring, event_ring;
	struct dma *    pages;          /* the buffers, slot by slot */
	uint32_t        page_count;
	uint32_t        next;           /* the next TRE to fill (counts up; the slot is next % slots) */
	uint32_t        done;           /* the next TRE whose completion is awaited (transmit) */
	uint32_t        events;         /* the next event to read (counts up) */
	bool            started;
	uint64_t        packets, bytes, dropped, errors;
};

/*
 * IPA v4.9 channel/endpoint numbers from the SM8350 vendor table. Rings here are smaller than
 * Android's; receive slots are a page and transmit slots hold one packet and its QMAP header.
 */
static struct channel command = { "command", 6, 0, 7, true, true, false, false, false, 64, 20, 64 };
#define RECEIVE_BUFFER          16384           /* a page: the IPA aggregates into it */
static struct channel lan_rx = { "lan-rx", 7, 2, 11, false, false, false, true, false, 16, 9, RECEIVE_BUFFER };
static struct channel modem_tx = { "modem-tx", 2, 0, 2, true, false, true, false, false, 64, 16, 2048 };
static struct channel modem_rx = { "modem-rx", 12, 4, 20, false, false, true, true, true, 64, 9, RECEIVE_BUFFER };
static struct channel *channels[] = { &modem_tx, &modem_rx, &command, &lan_rx };
#define AGGR_LIMIT_KB           12              /* the IPA closes a receive buffer once this much is in it (a page holds another 4 KB packet) */
#define AGGR_TIME_TICKS         5               /* ... or after 5 ticks of the first pulse generator: 500 us (TIMERS_PULSE_GRAN_CFG gran 0 = 100 us) */

static bool ready, trace, command_probe, probe_only, rp_ddr;
struct ipa_rx_snap { uint32_t len, code; uint8_t b[16]; };
static struct ipa_rx_snap ipa_rx_snaps[4];
static uint32_t ipa_rx_snap_n;
static uint32_t ipa_ul_calls, ipa_ul_ok, ipa_ul_total, ipa_ul_v4, ipa_ul_v6, ipa_ul_skip, ipa_ul_def0, ipa_ul_def1;
static uint32_t ipa_met_init_rd, ipa_met_re_rd, ipa_rx_raw_active, ipa_tx_nodeag_active;
struct ipa_ul_snap { uint8_t fam, act, rt, hash, e2, e4, e148, ok; uint16_t id, eq; };
static struct ipa_ul_snap ipa_ul_snaps[16];
static uint32_t ipa_ul_snap_n;

static struct dma table, zero;                  /* the tables' page (below) and a page of zeros */

static inline vm_offset_t
slot_virt(const struct channel *ch, uint32_t slot)
{
	uint64_t at = (uint64_t)slot * ch->buffer_size;

	return ch->pages[at / PAGE_SIZE].virt + at % PAGE_SIZE;
}

static inline uint64_t
slot_phys(const struct channel *ch, uint32_t slot)
{
	uint64_t at = (uint64_t)slot * ch->buffer_size;

	return ch->pages[at / PAGE_SIZE].phys + at % PAGE_SIZE;
}

static inline struct tre *
tre_at(const struct channel *ch, uint32_t index)
{
	return (struct tre *)(ch->tre_ring.virt + (index % ch->slots) * ELEMENT_SIZE);
}

static bool
channel_memory(struct channel *ch)
{
	uint64_t bytes = (uint64_t)ch->slots * ch->buffer_size;

	ch->page_count = (uint32_t)((bytes + PAGE_SIZE - 1) / PAGE_SIZE);
	ch->pages = kalloc_type(struct dma, ch->page_count, Z_WAITOK | Z_ZERO);
	bool external = command_dma_size != 0 && ch->command;

	if (ch->pages == NULL ||
	    !(external ? dma_page_command(&ch->tre_ring) : dma_page(&ch->tre_ring)) ||
	    !(external ? dma_page_command(&ch->event_ring) : dma_page(&ch->event_ring))) {
		return false;
	}
	for (uint32_t p = 0; p < ch->page_count; p++) {
		if (!(external ? dma_page_command(&ch->pages[p]) : dma_page(&ch->pages[p]))) {
			return false;
		}
	}
	return true;
}

static void
gsi_error(const char *what)
{
	uint32_t log = gsi_rd(ERROR_LOG);

	printf("ipa: %s: GSI status %#x, error log %#x (code %u, type %u, EE %u, index %u, args %#x), global %#x, general %#x, enabled pipes %#x\n", what,
	    gsi_rd(GSI_STATUS), log, (log >> 12) & 0xf, (log >> 24) & 0xf, log >> 28, (log >> 19) & 0x1f, log & 0xfff,
	    gsi_rd(CNTXT_GLOB_IRQ_STTS), gsi_rd(CNTXT_GSI_IRQ_STTS), ipa_rd(0x38));
	if (log != 0) {
		gsi_wr(ERROR_LOG, 0);
		gsi_wr(ERROR_LOG_CLR, ~0u);
	}
}

static inline uint32_t channel_state(const struct channel *ch);

void
hakios_ipa_crash_latch(const char *reason)
{
	uint32_t status, log;

	if (!ready || gsi_regs == 0 || ipa_regs == 0) {
		printf("ipa: crash latch skipped (%s): data path not ready\n", reason);
		return;
	}
	status = gsi_rd(GSI_STATUS);
	log = gsi_rd(ERROR_LOG);
	printf("ipa: crash latch (%s): GSI status %#x error log %#x (code %u type %u EE %u index %u args %#x), global %#x general %#x pipes %#x\n",
	    reason, status, log, (log >> 12) & 0xf, (log >> 24) & 0xf, log >> 28, (log >> 19) & 0x1f, log & 0xfff,
	    gsi_rd(CNTXT_GLOB_IRQ_STTS), gsi_rd(CNTXT_GSI_IRQ_STTS), ipa_rd(IPA_ENABLED_PIPES));
	for (unsigned n = 0; n < sizeof(channels) / sizeof(channels[0]); n++) {
		struct channel *ch = channels[n];

		printf("ipa: crash latch: CH%u %s state=%u ctx %#x %#x %#x %#x %#x %#x %#x %#x; EV%u %#x %#x %#x %#x %#x %#x %#x %#x\n",
		    ch->id, ch->name, channel_state(ch), gsi_rd(CH_CNTXT(ch->id, 0)), gsi_rd(CH_CNTXT(ch->id, 1)),
		    gsi_rd(CH_CNTXT(ch->id, 2)), gsi_rd(CH_CNTXT(ch->id, 3)), gsi_rd(CH_CNTXT(ch->id, 4)),
		    gsi_rd(CH_CNTXT(ch->id, 5)), gsi_rd(CH_CNTXT(ch->id, 6)), gsi_rd(CH_CNTXT(ch->id, 7)),
		    ch->ring_id, gsi_rd(EV_CNTXT(ch->ring_id, 0)), gsi_rd(EV_CNTXT(ch->ring_id, 1)),
		    gsi_rd(EV_CNTXT(ch->ring_id, 2)), gsi_rd(EV_CNTXT(ch->ring_id, 3)), gsi_rd(EV_CNTXT(ch->ring_id, 4)),
		    gsi_rd(EV_CNTXT(ch->ring_id, 5)), gsi_rd(EV_CNTXT(ch->ring_id, 6)), gsi_rd(EV_CNTXT(ch->ring_id, 7)));
	}
}

static inline uint32_t
channel_state(const struct channel *ch)
{
	return (gsi_rd(CH_CNTXT(ch->id, 0)) >> 20) & 0xf;
}

static inline uint32_t
event_ring_state(const struct channel *ch)
{
	return (gsi_rd(EV_CNTXT(ch->ring_id, 0)) >> 20) & 0xf;
}

/* A command to the GSI about a channel or an event ring; true once the state is `wanted` (within 50 ms). */
static bool
gsi_command(struct channel *ch, bool event, uint32_t opcode, uint32_t wanted)
{
	uint32_t state = 0, number = event ? ch->ring_id : ch->id;

	gsi_wr(event ? EV_CH_CMD : CH_CMD, number | opcode << 24);
	for (unsigned us = 0; us < 50000; us += 100) {
		state = event ? event_ring_state(ch) : channel_state(ch);
		if (state == wanted) {
			break;
		}
		delay_for_interval(100, NSEC_PER_USEC);
	}
	/* (the completion is also flagged as an interrupt source, masked: cleared) */
	gsi_wr(event ? CNTXT_SRC_EV_CH_IRQ_CLR : CNTXT_SRC_CH_IRQ_CLR, 1u << number);
	if (state != wanted) {
		printf("ipa: %s: command %#x on %s %u leaves it in state %u, not %u\n", ch->name, opcode, event ? "event ring" : "channel", number,
		    state, wanted);
		gsi_error(ch->name);
		return false;
	}
	return true;
}

/* As Linux's gsi_irq_setup(): interrupts, not MSIs; every source masked (nothing is handled here: the rings are polled). */
static void
gsi_interrupts_off(void)
{
	gsi_wr(CNTXT_INTSET, 1);
	gsi_wr(CNTXT_TYPE_IRQ_MSK, 0);
	gsi_wr(CNTXT_SRC_CH_IRQ_MSK, 0);
	gsi_wr(CNTXT_SRC_EV_CH_IRQ_MSK, 0);
	gsi_wr(CNTXT_SRC_CH_IRQ_CLR, ~0u);
	gsi_wr(CNTXT_SRC_EV_CH_IRQ_CLR, ~0u);
	gsi_wr(CNTXT_SRC_IEOB_IRQ_CLR, ~0u);
	gsi_wr(CNTXT_GLOB_IRQ_CLR, ~0u);
	gsi_wr(CNTXT_GSI_IRQ_CLR, ~0u);
	gsi_wr(CNTXT_GLOB_IRQ_EN, 0);
	gsi_wr(CNTXT_SRC_IEOB_IRQ_MSK, 0);
	gsi_wr(INTER_EE_SRC_CH_IRQ_MSK, 0);
	gsi_wr(INTER_EE_SRC_EV_CH_IRQ_MSK, 0);
	gsi_wr(CNTXT_GSI_IRQ_EN, 0);
}

/* As Linux's gsi_evt_ring_program() and gsi_channel_program(), for the GPI protocol. */
static bool
channel_setup(struct channel *ch)
{
	uint32_t e = ch->ring_id, c = ch->id, value;

	if (ch->command && e == modem_tx.ring_id) {
		ch->event_ring = modem_tx.event_ring;
	} else {
		if (!gsi_command(ch, true, GSI_EVT_ALLOCATE, EV_STATE_ALLOCATED)) {
			return false;
		}
		gsi_wr(EV_CNTXT(e, 0), GSI_CHANNEL_TYPE_GPI | 1u << 16 /* INTYPE: interrupt, not MSI */ | ELEMENT_SIZE << 24);
		gsi_wr(EV_CNTXT(e, 1), ch->slots * ELEMENT_SIZE);
		gsi_wr(EV_CNTXT(e, 2), (uint32_t)ch->event_ring.phys);
		gsi_wr(EV_CNTXT(e, 3), (uint32_t)(ch->event_ring.phys >> 32));
		gsi_wr(EV_CNTXT(e, 8), 32 /* moderation: 1 ms at 32 kHz */ | 1u << 16 /* MODC */);
		for (unsigned n = 9; n <= 11; n++) {
			gsi_wr(EV_CNTXT(e, n), 0);              /* no MSI */
		}
		if (rp_ddr) {
			uint64_t rp_address = ch->event_ring.phys + 0x800;

			*(uint64_t *)(ch->event_ring.virt + 0x800) = ch->event_ring.phys;
			dma_sync(ch->event_ring.virt + 0x800, 8);
			gsi_wr(EV_CNTXT(e, 12), (uint32_t)rp_address);
			gsi_wr(EV_CNTXT(e, 13), (uint32_t)(rp_address >> 32));
		} else {
			gsi_wr(EV_CNTXT(e, 12), 0);
			gsi_wr(EV_CNTXT(e, 13), 0);
		}
		/* "the last processed event": the ring's last entry, as nothing has been processed */
		gsi_wr(EV_DOORBELL(e) + 4, (uint32_t)(ch->event_ring.phys >> 32));
		gsi_wr(EV_DOORBELL(e), (uint32_t)(ch->event_ring.phys + (ch->slots - 1) * ELEMENT_SIZE));
	}

	if (!gsi_command(ch, false, GSI_CH_ALLOCATE, CH_STATE_ALLOCATED)) {
		return false;
	}
	gsi_wr(CH_CNTXT(c, 0), GSI_CHANNEL_TYPE_GPI | (ch->to_ipa ? 1u << 3 : 0) | e << 14 | ELEMENT_SIZE << 24);
	gsi_wr(CH_CNTXT(c, 1), ch->slots * ELEMENT_SIZE);
	gsi_wr(CH_CNTXT(c, 2), (uint32_t)ch->tre_ring.phys);
	gsi_wr(CH_CNTXT(c, 3), (uint32_t)(ch->tre_ring.phys >> 32));
	/* IPA v4.9: command uses escape-only prefetch; WAN TX uses smart prefetch at threshold 8. */
	if (ch->command) {
		value = 15 | 1u << 10 | 1u << 24;
	} else if (ch == &modem_tx) {
		value = 1 | 2u << 10 | 8u << 16 | 1u << 24;
	} else {
		value = 1 | 1u << 10 | 1u << 24;
	}
	gsi_wr(CH_QOS(c), value);
	/* The vendor command path leaves all four GPI scratch words at zero. */
	gsi_wr(CH_SCRATCH(c, 0), 0);
	gsi_wr(CH_SCRATCH(c, 1), 0);
	gsi_wr(CH_SCRATCH(c, 2), 0);
	gsi_wr(CH_SCRATCH(c, 3), 0);
	return true;
}

/* As Linux's ipa_endpoint_program() for IPA 4.9, with no checksum offload. */
static void
endpoint_program(const struct channel *ch)
{
	uint32_t ep = ch->endpoint, value, no_aggr = 0, rx_raw = 0, tx_nodeag = 0;

	PE_parse_boot_argn("modem_ipa_no_aggr", &no_aggr, sizeof(no_aggr));
	PE_parse_boot_argn("modem_ipa_rx_raw", &rx_raw, sizeof(rx_raw));
	PE_parse_boot_argn("modem_ipa_tx_no_deaggr", &tx_nodeag, sizeof(tx_nodeag));
	if (ch == &modem_rx) ipa_rx_raw_active = rx_raw ? 1u : 0u;
	if (ch == &modem_tx) ipa_tx_nodeag_active = tx_nodeag ? 1u : 0u;
	ipa_wr(ENDP_INIT_CFG(ep), 0);                   /* no fragment or checksum offload */
	ipa_wr(ENDP_INIT_NAT(ep), 0);                   /* NAT bypassed */
	value = 0;
	if (ch->qmap && !(ch == &modem_rx && rx_raw)) {
		value = 4 /* HDR_LEN */ | 1u << 6 /* HDR_OFST_METADATA_VALID, at 0 */;
		if (!ch->to_ipa) {
			/* where the IPA writes the mux id (byte 1) and the packet's length (bytes 2-3) of the header it makes */
			value |= 1u << 7 /* HDR_OFST_METADATA */ | 1u << 19 /* HDR_OFST_PKT_SIZE_VALID */ | 2u << 20 /* HDR_OFST_PKT_SIZE */;
		}
	}
	ipa_wr(ENDP_INIT_HDR(ep), value);
	value = 0;
	if (ch->qmap && !(ch == &modem_rx && rx_raw)) {
		value = 1 /* HDR_ENDIANNESS: big */;
		if (!ch->to_ipa) {
			value |= 1u << 1 /* HDR_TOTAL_LEN_OR_PAD_VALID (pad) */ | 1u << 3 /* HDR_PAYLOAD_LEN_INC_PADDING */;
		} else {
			uint32_t tx_he = 0;
			PE_parse_boot_argn("modem_ipa_tx_hdr_ext", &tx_he, sizeof(tx_he));
			if (!tx_he) {
				value |= 1u << 1 | 1u << 3 | 2u << 10 /* align to 4 bytes */;
			}
		}
	}
	ipa_wr(ENDP_INIT_HDR_EXT(ep), value);
	if (!ch->to_ipa) {
		bool use_qmap_hdr = ch->qmap && !(ch == &modem_rx && rx_raw);
		ipa_wr(ENDP_INIT_HDR_METADATA_MASK(ep), use_qmap_hdr ? 0xff000000u : 0u);
		if (use_qmap_hdr) {
			uint32_t no_meta = 0;
			PE_parse_boot_argn("modem_ipa_no_meta_init", &no_meta, sizeof(no_meta));
			ipa_wr(ENDP_INIT_HDR_METADATA(ep), no_meta ? 0u : 0x01000000u);
			if (ch == &modem_rx) ipa_met_init_rd = ipa_rd(ENDP_INIT_HDR_METADATA(ep));
		} else if (ch == &modem_rx) {
			ipa_wr(ENDP_INIT_HDR_METADATA(ep), 0u);
			ipa_met_init_rd = ipa_rd(ENDP_INIT_HDR_METADATA(ep));
		}
	} else {
		/* the command endpoint moves its data to the LAN receive endpoint (DMA mode); the rest is basic */
		ipa_wr(ENDP_INIT_MODE(ep), ch->command ? 3 | (uint32_t)lan_rx.endpoint << 4 : 0);
	}
	if (!ch->to_ipa && ch->aggregate && !no_aggr) {
		value = 1 /* AGGR_EN: aggregate */ | 4u << 2 /* AGGR_TYPE: generic */ | AGGR_LIMIT_KB << 5 | AGGR_TIME_TICKS << 12 |
		    (ch->close_eof ? 1u << 23 /* SW_EOF_ACTIVE */ : 0);
	} else if (ch->to_ipa && ch->qmap && !tx_nodeag) {
		value = 2 /* AGGR_EN: deaggregate */ | 6u << 2 /* AGGR_TYPE: QCMAP */;
	} else {
		value = 0;
	}
	ipa_wr(ENDP_INIT_AGGR(ep), value);
	if (!ch->to_ipa) {
		ipa_wr(ENDP_INIT_HOL_BLOCK_TIMER(ep), 0);
		ipa_wr(ENDP_INIT_HOL_BLOCK_EN(ep), 0);
		ipa_wr(ENDP_INIT_HOL_BLOCK_EN(ep), 0);  /* IPA v4.0+ requires the enable write twice */
	} else {
		ipa_wr(ENDP_INIT_DEAGGR(ep), 0);
	}
	ipa_wr(ENDP_INIT_RSRC_GRP(ep), 0);              /* resource group 0: UL/DL (the only one with limits) */
	if (ch->to_ipa) {
		ipa_wr(ENDP_INIT_SEQ(ep), ch->command ? 0 /* DMA */ : 4 /* 2_PASS_SKIP_LAST_UC */);
		ipa_wr(ENDP_INIT_CONN_TRACK(ep), 0);
	}
	{
		uint32_t status_off = 0;

		PE_parse_boot_argn("modem_ipa_no_status", &status_off, sizeof(status_off));
		if (ch == &modem_tx && !status_off) {
			/* Exception/QMAP status goes to the modem's WAN consumer; normal packet status is suppressed. */
			ipa_wr(ENDP_STATUS(ep), 1 | 12u << 1 | 1u << 9);
		} else {
			ipa_wr(ENDP_STATUS(ep), 0);
		}
	}
}

/* The TRE at `index` of the channel's ring, filled and written out; the doorbell is rung separately. */
static void
tre_fill(struct channel *ch, uint32_t index, uint64_t addr, uint16_t len_opcode, uint32_t flags)
{
	struct tre *t = tre_at(ch, index);

	t->addr = addr;
	t->len_opcode = len_opcode;
	t->reserved = 0;
	t->flags = flags;
	dma_sync((vm_offset_t)t, sizeof(*t));
}

static inline void
channel_doorbell(struct channel *ch)
{
	uint64_t at = ch->tre_ring.phys + (ch->next % ch->slots) * ELEMENT_SIZE;

	gsi_wr(CH_DOORBELL(ch->id) + 4, (uint32_t)(at >> 32));
	gsi_wr(CH_DOORBELL(ch->id), (uint32_t)at);
}

/*
 * The events the hardware has written since last time, each to `each`. The event ring's producer
 * pointer is in its context register 4; the doorbell afterwards tells the hardware the last event
 * read, which makes room.
 */
static unsigned
channel_events(struct channel *ch, void (*each)(struct channel *, const struct event *, void *), void *context)
{
	struct channel *owner = ch->command ? &modem_tx : ch;
	uint32_t wp = gsi_rd(EV_CNTXT(ch->ring_id, 4)), base = (uint32_t)ch->event_ring.phys, index;
	unsigned n = 0;

	if (wp < base || wp >= base + owner->slots * ELEMENT_SIZE) {
		if (ch->errors++ == 0) {
			printf("ipa: %s: the event ring's write pointer %#x is outside the ring at %#x\n", ch->name, wp, base);
		}
		return 0;
	}
	index = (wp - base) / ELEMENT_SIZE;
	while (owner->events % owner->slots != index) {
		struct event *e = (struct event *)(ch->event_ring.virt + (owner->events % owner->slots) * ELEMENT_SIZE);

		dma_sync((vm_offset_t)e, sizeof(*e));
		each(ch, e, context);
		owner->events++;
		n++;
	}
	if (n != 0) {
		uint64_t at = ch->event_ring.phys + ((owner->events - 1) % owner->slots) * ELEMENT_SIZE;

		gsi_wr(EV_DOORBELL(ch->ring_id) + 4, (uint32_t)(at >> 32));
		gsi_wr(EV_DOORBELL(ch->ring_id), (uint32_t)at);
	}
	return n;
}

/* ---- immediate commands ------------------------------------------------------------------------- */

#define IPA_CMD_IP_V4_FILTER_INIT 0x3
#define IPA_CMD_IP_V6_FILTER_INIT 0x4
#define IPA_CMD_IP_V4_ROUTING_INIT 0x7
#define IPA_CMD_IP_V6_ROUTING_INIT 0x8
#define IPA_CMD_HDR_INIT_LOCAL  0x9
#define IPA_CMD_HDR_INIT_SYSTEM 0xa
#define IPA_CMD_DMA_SHARED_MEM  0x13

struct command_done {
	uint64_t        tre;
	bool            done;
	uint8_t         code;
};

static void
command_event(__unused struct channel *ch, const struct event *e, void *context)
{
	struct command_done *waiting = context;

	if (e->xfer == waiting->tre) {
		waiting->done = true;
		waiting->code = e->code;
	}
	command.done++;
}

/* One immediate command, waited for (up to 200 ms). The payload is copied into the slot's buffer. */
static bool
ipa_command(const char *what, uint8_t opcode, const void *payload, size_t size)
{
	uint32_t slot = command.next % command.slots;
	struct command_done waiting = { .tre = command.tre_ring.phys + slot * ELEMENT_SIZE };

	if (size > command.buffer_size || command.next - command.done >= command.slots - 1) {
		return false;
	}
	memcpy((void *)slot_virt(&command, slot), payload, size);
	dma_sync(slot_virt(&command, slot), size);
	tre_fill(&command, command.next, slot_phys(&command, slot), opcode, TRE_TYPE_COMMAND | TRE_IEOT);
	command.next++;
	channel_doorbell(&command);
	for (unsigned us = 0; us < 200000 && !waiting.done; us += 200) {
		channel_events(&command, command_event, &waiting);
		if (!waiting.done) {
			delay_for_interval(200, NSEC_PER_USEC);
		}
	}
	if (!waiting.done) {
		struct event *first = (struct event *)command.event_ring.virt;

		dma_sync((vm_offset_t)first, sizeof(*first));
		printf("ipa: the command %s (opcode %#x) is not answered in 200 ms; channel state %u, event WP %#x (base %#x), first event %#llx/%u/%u\n",
		    what, opcode, channel_state(&command), gsi_rd(EV_CNTXT(command.ring_id, 4)),
		    (uint32_t)command.event_ring.phys, first->xfer, first->len, first->code);
		printf("ipa: command CH ctx %#x %#x %#x %#x; EV ctx %#x %#x %#x %#x %#x\n",
		    gsi_rd(CH_CNTXT(command.id, 0)), gsi_rd(CH_CNTXT(command.id, 1)),
		    gsi_rd(CH_CNTXT(command.id, 2)), gsi_rd(CH_CNTXT(command.id, 3)),
		    gsi_rd(EV_CNTXT(command.ring_id, 0)), gsi_rd(EV_CNTXT(command.ring_id, 1)),
		    gsi_rd(EV_CNTXT(command.ring_id, 2)), gsi_rd(EV_CNTXT(command.ring_id, 3)),
		    gsi_rd(EV_CNTXT(command.ring_id, 4)));
		{
			struct tre *tre = tre_at(&command, 0);

			dma_sync((vm_offset_t)tre, sizeof(*tre));
			printf("ipa: command doorbell %#x, TRE %#llx/%#x/%#x, payload %08x %08x %08x\n",
			    gsi_rd(CH_DOORBELL(command.id)), tre->addr, tre->len_opcode, tre->flags,
			    *(uint32_t *)slot_virt(&command, 0), *((uint32_t *)slot_virt(&command, 0) + 1),
			    *((uint32_t *)slot_virt(&command, 0) + 2));
		}
		gsi_error(what);
		return false;
	}
	if (trace) {
		printf("ipa: the command %s (opcode %#x) done, code %u\n", what, opcode, waiting.code);
	}
	return true;
}

static void
probe_event(__unused struct channel *ch, const struct event *e, void *context)
{
	struct command_done *waiting = context;

	if (e->xfer == waiting->tre) {
		waiting->done = true;
		waiting->code = e->code;
	}
}

static void
normal_xfer_probe(void)
{
	struct channel *ch = &command;
	uint32_t slot = ch->next % ch->slots;
	struct command_done waiting = { .tre = ch->tre_ring.phys + slot * ELEMENT_SIZE };
	uint8_t byte = 0;

	memcpy((void *)slot_virt(ch, slot), &byte, sizeof(byte));
	dma_sync(slot_virt(ch, slot), sizeof(byte));
	tre_fill(ch, ch->next, slot_phys(ch, slot), sizeof(byte), TRE_TYPE_XFER | TRE_IEOT);
	ch->next++;
	channel_doorbell(ch);
	for (unsigned us = 0; us < 200000 && !waiting.done; us += 200) {
		channel_events(ch, probe_event, &waiting);
		if (!waiting.done) {
			delay_for_interval(200, NSEC_PER_USEC);
		}
	}
	printf("ipa: command-channel XFER probe %s (code %u, channel state %u, event WP %#x)\n",
	    waiting.done ? "completed" : "timed out", waiting.code, channel_state(ch),
	    gsi_rd(EV_CNTXT(ch->ring_id, 4)));
}

/*
 * The tables, as Linux's ipa_table_init() lays them out in one buffer: a "zero rule" (8 bytes of
 * zero, which every table entry points at until somebody installs a rule), then the filter
 * table's bitmap of the endpoints that filter (bit n+1 for endpoint n: 2, 5 and 8 -- our modem
 * transmit endpoint and two of the modem's). Route and filter tables are both 15 entries (0x78
 * bytes) on IPA v4.9; the filter table is the bitmap followed by 14 zero-rule pointers.
 *
 * The common table offsets are IPv4 filter hashed 0x288, not hashed 0x308, IPv6 0x388/0x408;
 * IPv4 route 0x488/0x508, IPv6 0x588/0x608; the modem's and our headers 0x688, 0x440 bytes.
 */
#define FILTERED_ENDPOINTS      ((1ull << 2) | (1ull << 5) | (1ull << 8))
#define FILTER_ENTRIES          15              /* bitmap plus 14 rule slots */
#define ROUTE_ENTRIES           15

static bool
table_init(const char *what, uint8_t opcode, bool filter, uint32_t hashed_offset, uint32_t offset)
{
	struct {
		uint64_t hash_rules_addr, flags, nhash_rules_addr;
	} payload;
	uint32_t entries = filter ? FILTER_ENTRIES : ROUTE_ENTRIES, size = entries * 8;
	uint64_t source = table.phys + (filter ? 8 : 0x80);

	payload.hash_rules_addr = table.phys + (filter ? 0x100 : 0x180);
	payload.nhash_rules_addr = source;
	payload.flags = (uint64_t)size | (uint64_t)(mem_offset + hashed_offset) << 12 | (uint64_t)size << 28 |
	    (uint64_t)(mem_offset + offset) << 40;
	printf("ipa: table command: %s\n", what);
	return ipa_command(what, opcode, &payload, sizeof(payload));
}

static bool
tables_setup(void)
{
	uint64_t *t = (uint64_t *)table.virt;
	uint32_t table_limit = 0, default_routes = 1;
	unsigned done = 0;
	struct {
		uint64_t hdr_table_addr;
		uint32_t flags, reserved;
	} headers;
	struct {
		uint64_t size_addr, system_addr;
	} contexts;
	uint64_t system_headers = table.phys + 0x600;
	uint8_t *header_image = (uint8_t *)table.virt + 0x600;

	bzero(header_image, 0x440);
	for (uint32_t mux = 1; mux <= 4; mux++) {
		header_image[0x240 + (mux - 1u) * 4u + 1u] = (uint8_t)mux;
	}
	dma_sync((vm_offset_t)header_image, 0x440);
	PE_parse_boot_argn("modem_ipa_table_limit", &table_limit, sizeof(table_limit));
	PE_parse_boot_argn("modem_ipa_default_routes", &default_routes, sizeof(default_routes));
	t[0] = 0;                                       /* the zero rule */
	t[1] = FILTERED_ENDPOINTS << 1;                 /* non-hashed filter: endpoints 2, 5, 8 */
	for (unsigned n = 0; n < FILTER_ENTRIES - 1; n++) {
		t[2 + n] = table.phys;
	}
	for (unsigned n = 0; n < ROUTE_ENTRIES; n++) {
		t[16 + n] = table.phys;                 /* non-hashed routes */
		t[48 + n] = table.phys;                 /* hashed routes */
	}
	t[32] = FILTERED_ENDPOINTS << 1;                /* hashed filter bitmap */
	for (unsigned n = 1; n < FILTER_ENTRIES; n++) {
		t[32 + n] = table.phys;
	}
	if (default_routes) {
		uint8_t default_filter[24] = { 0 }, default_route[24] = { 0 };
		uint64_t filter_header = (1ull << 48) | (8ull << 21) | 0x20;
		uint64_t route_header = (1ull << 48) | (0x90ull << 22) | (1ull << 21) | (20ull << 16) | (1ull << 47) | 0x20;

		/* Default downlink filter (endpoint 2) passes to AP route table 8. */
		memcpy(default_filter, &filter_header, sizeof(filter_header));
		memcpy((uint8_t *)t + 0x280, default_filter, sizeof(default_filter));
		t[3] = table.phys + 0x280;
		/* First AP route index (8): unmatched IPv4/IPv6 goes to WAN RX with a raw QMAP header. */
		memcpy(default_route, &route_header, sizeof(route_header));
		memcpy((uint8_t *)t + 0x200, default_route, sizeof(default_route));
		t[16 + 8] = table.phys + 0x200;
	}
	dma_sync(table.virt, 0x300);
	if (!table_init("IPv4 route table init", IPA_CMD_IP_V4_ROUTING_INIT, false, 0x488, 0x508)) {
		return false;
	}
	if (table_limit && ++done >= table_limit) {
		printf("ipa: stopped after %u table commands (modem_ipa_table_limit)\n", done);
		return false;
	}
	if (!table_init("IPv6 route table init", IPA_CMD_IP_V6_ROUTING_INIT, false, 0x588, 0x608)) {
		return false;
	}
	if (table_limit && ++done >= table_limit) {
		printf("ipa: stopped after %u table commands (modem_ipa_table_limit)\n", done);
		return false;
	}
	if (!table_init("IPv4 filter table init", IPA_CMD_IP_V4_FILTER_INIT, true, 0x288, 0x308)) {
		return false;
	}
	if (table_limit && ++done >= table_limit) {
		printf("ipa: stopped after %u table commands (modem_ipa_table_limit)\n", done);
		return false;
	}
	if (!table_init("IPv6 filter table init", IPA_CMD_IP_V6_FILTER_INIT, true, 0x388, 0x408)) {
		return false;
	}
	if (table_limit && ++done >= table_limit) {
		printf("ipa: stopped after %u table commands (modem_ipa_table_limit)\n", done);
		return false;
	}
	contexts.size_addr = (uint64_t)0x800 << 16 | (uint64_t)(mem_offset + 0x2fe8) << 32;
	contexts.system_addr = zero.phys;
	printf("ipa: table command: modem shared memory\n");
	if (!ipa_command("modem shared memory", IPA_CMD_DMA_SHARED_MEM, &contexts, sizeof(contexts))) {
		return false;
	}
	if (table_limit && ++done >= table_limit) {
		printf("ipa: stopped after %u table commands (modem_ipa_table_limit)\n", done);
		return false;
	}
	uint32_t zero_hdr = 0;
	PE_parse_boot_argn("modem_ipa_zero_hdr", &zero_hdr, sizeof(zero_hdr));
	headers.hdr_table_addr = zero_hdr ? zero.phys : system_headers;
	headers.flags = 0x440 | (mem_offset + 0x688) << 12;
	headers.reserved = 0;
	printf("ipa: table command: header table init (zero_hdr=%u)\n", zero_hdr);
	if (!ipa_command("header table init", IPA_CMD_HDR_INIT_LOCAL, &headers, sizeof(headers))) {
		return false;
	}
	if (table_limit && ++done >= table_limit) {
		printf("ipa: stopped after %u table commands (modem_ipa_table_limit)\n", done);
		return false;
	}
	if (!zero_hdr) {
		printf("ipa: table command: system header table\n");
		if (!ipa_command("system header table", IPA_CMD_HDR_INIT_SYSTEM, &system_headers, sizeof(system_headers))) {
			return false;
		}
	}
	contexts.size_addr = (uint64_t)0xd20 << 16 | (uint64_t)(mem_offset + 0xad0) << 32;
	contexts.system_addr = zero.phys;
	printf("ipa: table command: header processing contexts\n");
	if (!ipa_command("header processing contexts", IPA_CMD_DMA_SHARED_MEM, &contexts, sizeof(contexts))) {
		return false;
	}
	ipa_wr(IPA_FILT_ROUT_HASH_FLUSH, 0x1111);      /* the hashed tables' caches, flushed */
	return true;
}

static bool
tables_setup_direct(void)
{
	static const uint32_t routes[] = { 0x488, 0x508, 0x588, 0x608 };
	static const uint32_t filters[] = { 0x288, 0x308, 0x388, 0x408 };

	if (ipa_sram == 0) {
		ipa_sram = ml_io_map(ipa_sram_phys, 0x5000);
	}
	if (ipa_sram == 0 || mem_offset + 0xac8 > 0x5000) {
		printf("ipa: the local SRAM cannot be mapped for direct table setup\n");
		return false;
	}
	for (unsigned t = 0; t < sizeof(routes) / sizeof(routes[0]); t++) {
		for (unsigned n = 0; n < ROUTE_ENTRIES; n++) {
			sram_wr64(routes[t] + 8 * n, table.phys);
		}
	}
	for (unsigned t = 0; t < sizeof(filters) / sizeof(filters[0]); t++) {
		sram_wr64(filters[t], FILTERED_ENDPOINTS << 1);
		for (unsigned n = 1; n < FILTER_ENTRIES; n++) {
			sram_wr64(filters[t] + 8 * n, table.phys);
		}
		for (unsigned at = FILTER_ENTRIES * 8; at < 0x80; at += 8) {
			sram_wr64(filters[t] + at, 0);
		}
	}
	for (unsigned at = 0x688; at < 0xac8; at += 8) {
		sram_wr64(at, 0);
	}
	ipa_wr(IPA_FILT_ROUT_HASH_FLUSH, 0x1111);
	printf("ipa: the route, filter and header tables were written directly to local SRAM\n");
	return true;
}

/* ---- receiving and sending ---------------------------------------------------------------------- */

/* A receive slot handed to the hardware (one TRE for the whole buffer). */
static void
receive_post(struct channel *ch, uint32_t slot)
{
	tre_fill(ch, ch->next, slot_phys(ch, slot), (uint16_t)(ch->buffer_size > 0xffff ? 0xffff : ch->buffer_size), TRE_TYPE_XFER | TRE_IEOT);
	ch->next++;
}

struct receive_context {
	void            (*receive)(uint8_t mux, const uint8_t *packet, size_t length);
	unsigned        packets;
};

/* A receive buffer is full (or closed): the QMAP packets in it, one by one; then the slot is posted again. */
static void
receive_event(struct channel *ch, const struct event *e, void *context)
{
	struct receive_context *rc = context;
	uint32_t slot = (uint32_t)((e->xfer - ch->tre_ring.phys) / ELEMENT_SIZE), length = e->len;
	const uint8_t *buffer;

	if (slot >= ch->slots || e->xfer < ch->tre_ring.phys) {
		if (ch->errors++ < 4) {
			printf("ipa: %s: an event for TRE %#llx, outside the ring at %#llx\n", ch->name, e->xfer, ch->tre_ring.phys);
		}
		return;
	}
	/* receives complete in order; ch->done is the next expected slot, ch->next the next to post (slots-1 ahead) */
	if (slot != ch->done % ch->slots) {
		if (ch->errors++ < 4) {
			printf("ipa: %s: slot %u finished while slot %u was expected\n", ch->name, slot, ch->done % ch->slots);
		}
	}
	ch->done++;
	buffer = (const uint8_t *)slot_virt(ch, slot);
	if (length > ch->buffer_size) {
		length = ch->buffer_size;
	}
	dma_sync((vm_offset_t)buffer, length);
	ch->bytes += length;
	if (ch == &modem_rx) {
		uint32_t si = ipa_rx_snap_n;
		if (si < 4u) {
			ipa_rx_snaps[si].len = length;
			ipa_rx_snaps[si].code = e->code;
			uint32_t cp = length < 16u ? length : 16u;
			memcpy(ipa_rx_snaps[si].b, buffer, cp);
			if (cp < 16u) memset(ipa_rx_snaps[si].b + cp, 0, 16u - cp);
		}
		ipa_rx_snap_n++;
	}
	if (trace) {
		printf("ipa: %s: slot %u: %u bytes (code %u): %02x %02x %02x %02x %02x %02x %02x %02x ...\n", ch->name, slot, length, e->code,
		    buffer[0], buffer[1], buffer[2], buffer[3], buffer[4], buffer[5], buffer[6], buffer[7]);
	}
	if (ch->qmap) {
		for (uint32_t at = 0; at + 4 <= length;) {
			uint32_t pad = buffer[at] & 0x3f, cmd = buffer[at] & 0x80, mux = buffer[at + 1];
			uint32_t packet = (uint32_t)buffer[at + 2] << 8 | buffer[at + 3];

			if (packet == 0 || at + 4 + packet > length || pad > packet) {
				break;
			}
			if (cmd == 0) {
				ch->packets++;
				rc->packets++;
				if (rc->receive != NULL) {
					rc->receive((uint8_t)mux, buffer + at + 4, packet - pad);
				}
			} else if (trace) {
				printf("ipa: %s: a QMAP command (%u bytes) on mux %u\n", ch->name, packet, mux);
			}
			at += 4 + packet;
		}
	} else {
		ch->packets++;                          /* the LAN endpoint: looked at, dropped */
	}
	/* the slot posted again -- the one at the ring's next TRE, which is this one while the hardware finishes in order */
	receive_post(ch, ch->next % ch->slots);
	channel_doorbell(ch);
}

static void
transmit_event(struct channel *ch, const struct event *e, __unused void *context)
{
	uint32_t slot = (uint32_t)((e->xfer - ch->tre_ring.phys) / ELEMENT_SIZE);

	if (slot != ch->done % ch->slots && ch->errors++ < 4) {
		printf("ipa: %s: slot %u finished while slot %u was expected (code %u)\n", ch->name, slot, ch->done % ch->slots, e->code);
	}
	ch->done++;
}

bool
hakios_ipa_transmit(uint8_t mux, const void *packet, size_t length)
{
	struct channel *ch = &modem_tx;
	uint32_t slot, pad = (uint32_t)((4 - (length & 3)) & 3);
	uint8_t *buffer;

	if (!ready || length == 0 || length + 4 + pad > ch->buffer_size) {
		return false;
	}
	lck_mtx_lock(&ipa_lock);
	channel_events(ch, transmit_event, NULL);
	if (ch->next - ch->done >= ch->slots - 1) {
		ch->dropped++;
		lck_mtx_unlock(&ipa_lock);
		return false;
	}
	slot = ch->next % ch->slots;
	buffer = (uint8_t *)slot_virt(ch, slot);
	buffer[0] = (uint8_t)pad;                       /* QMAP pad length, not a command */
	buffer[1] = mux;
	buffer[2] = (uint8_t)((length + pad) >> 8);
	buffer[3] = (uint8_t)(length + pad);
	memcpy(buffer + 4, packet, length);
	if (pad != 0) {
		memset(buffer + 4 + length, 0, pad);
	}
	dma_sync((vm_offset_t)buffer, length + 4 + pad);
	tre_fill(ch, ch->next, slot_phys(ch, slot), (uint16_t)(length + 4 + pad), TRE_TYPE_XFER | TRE_IEOT | TRE_BEI);
	ch->next++;
	channel_doorbell(ch);
	ch->packets++;
	ch->bytes += length;
	if (trace) {
		printf("ipa: %s: slot %u: %zu bytes on mux %u\n", ch->name, slot, length, mux);
	}
	lck_mtx_unlock(&ipa_lock);
	return true;
}

unsigned
hakios_ipa_poll(void (*receive)(uint8_t mux, const uint8_t *packet, size_t length))
{
	struct receive_context rc = { receive, 0 };

	if (!ready) {
		return 0;
	}
	lck_mtx_lock(&ipa_lock);
	channel_events(&modem_rx, receive_event, &rc);
	channel_events(&lan_rx, receive_event, &rc);
	channel_events(&modem_tx, transmit_event, NULL);
	lck_mtx_unlock(&ipa_lock);
	return rc.packets;
}

void
hakios_ipa_modem_endpoints(uint32_t *to_modem, uint32_t *from_modem)
{
	*to_modem = modem_tx.endpoint;          /* 2: what Linux exports as modem/tx_endpoint_id */
	*from_modem = modem_rx.endpoint;        /* 20: modem/rx_endpoint_id */
}

bool
hakios_ipa_data_ready(void)
{
	return ready;
}

void
hakios_ipa_status(char *to, size_t size)
{
	snprintf(to, size, "to the modem %llu packets (%llu bytes, %llu dropped), from it %llu (%llu bytes), %llu to the LAN endpoint; "
	    "errors %llu/%llu/%llu; channels %u/%u/%u/%u; pipes %#x RX active %#x; RX event %#x DB %#x DDR RP %#llx", modem_tx.packets, modem_tx.bytes, modem_tx.dropped,
	    modem_rx.packets, modem_rx.bytes, lan_rx.packets, modem_tx.errors, modem_rx.errors, lan_rx.errors,
	    channel_state(&command), channel_state(&lan_rx), channel_state(&modem_tx), channel_state(&modem_rx),
	    ipa_rd(IPA_ENABLED_PIPES), ipa_rd(0xac), gsi_rd(EV_CNTXT(modem_rx.ring_id, 4)),
	    gsi_rd(EV_CNTXT(modem_rx.ring_id, 6)), rp_ddr ? *(uint64_t *)(modem_rx.event_ring.virt + 0x800) : 0ull);
	{
		uint32_t tx_dump = 0;

		PE_parse_boot_argn("modem_ipa_tx_dump", &tx_dump, sizeof(tx_dump));
		if (tx_dump && ready && modem_tx.page_count != 0) {
			uint32_t ep = modem_tx.endpoint;
			struct tre *tre = tre_at(&modem_tx, 0);
			struct event *event = (struct event *)modem_tx.event_ring.virt;
			uint8_t *buffer = (uint8_t *)slot_virt(&modem_tx, 0);

			printf("ipa: TX diag: next %u done %u events %u outstanding %u TRE base %#llx event base %#llx WP %#x/%#x\n",
			    modem_tx.next, modem_tx.done, modem_tx.events, modem_tx.next - modem_tx.done,
			    (unsigned long long)modem_tx.tre_ring.phys, (unsigned long long)modem_tx.event_ring.phys,
			    gsi_rd(EV_CNTXT(modem_tx.ring_id, 4)), gsi_rd(EV_CNTXT(modem_tx.ring_id, 5)));
			printf("ipa: TX diag: EV0 ctx %#x %#x %#x %#x %#x %#x %#x %#x; CH2 ctx %#x %#x %#x %#x %#x %#x %#x %#x; QoS %#x scratch %#x %#x %#x %#x\n",
			    gsi_rd(EV_CNTXT(modem_tx.ring_id, 0)), gsi_rd(EV_CNTXT(modem_tx.ring_id, 1)),
			    gsi_rd(EV_CNTXT(modem_tx.ring_id, 2)), gsi_rd(EV_CNTXT(modem_tx.ring_id, 3)),
			    gsi_rd(EV_CNTXT(modem_tx.ring_id, 4)), gsi_rd(EV_CNTXT(modem_tx.ring_id, 5)),
			    gsi_rd(EV_CNTXT(modem_tx.ring_id, 6)), gsi_rd(EV_CNTXT(modem_tx.ring_id, 7)),
			    gsi_rd(CH_CNTXT(modem_tx.id, 0)), gsi_rd(CH_CNTXT(modem_tx.id, 1)),
			    gsi_rd(CH_CNTXT(modem_tx.id, 2)), gsi_rd(CH_CNTXT(modem_tx.id, 3)),
			    gsi_rd(CH_CNTXT(modem_tx.id, 4)), gsi_rd(CH_CNTXT(modem_tx.id, 5)),
			    gsi_rd(CH_CNTXT(modem_tx.id, 6)), gsi_rd(CH_CNTXT(modem_tx.id, 7)),
			    gsi_rd(CH_QOS(modem_tx.id)), gsi_rd(CH_SCRATCH(modem_tx.id, 0)),
			    gsi_rd(CH_SCRATCH(modem_tx.id, 1)), gsi_rd(CH_SCRATCH(modem_tx.id, 2)),
			    gsi_rd(CH_SCRATCH(modem_tx.id, 3)));
			printf("ipa: TX diag: doorbells CH2 %#x/%#x EV0 %#x/%#x; EP%u cfg %#x hdr %#x mode %#x aggr %#x status %#x; GSI %#x error %#x pipes %#x\n",
			    gsi_rd(CH_DOORBELL(modem_tx.id)), gsi_rd(CH_DOORBELL(modem_tx.id) + 4),
			    gsi_rd(EV_DOORBELL(modem_tx.ring_id)), gsi_rd(EV_DOORBELL(modem_tx.ring_id) + 4),
			    ep, ipa_rd(ENDP_INIT_CFG(ep)), ipa_rd(ENDP_INIT_HDR(ep)), ipa_rd(ENDP_INIT_MODE(ep)),
			    ipa_rd(ENDP_INIT_AGGR(ep)), ipa_rd(ENDP_STATUS(ep)), gsi_rd(GSI_STATUS),
			    gsi_rd(ERROR_LOG), ipa_rd(IPA_ENABLED_PIPES));
			dma_sync((vm_offset_t)tre, sizeof(*tre));
			dma_sync((vm_offset_t)event, sizeof(*event));
			dma_sync((vm_offset_t)buffer, 32);
			printf("ipa: TX diag: slot 0 TRE %#llx/%#x/%#x buffer %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x; event %#llx/%u/%u type %u chid %u\n",
			    tre->addr, tre->len_opcode, tre->flags,
			    buffer[0], buffer[1], buffer[2], buffer[3], buffer[4], buffer[5], buffer[6], buffer[7],
			    buffer[8], buffer[9], buffer[10], buffer[11], buffer[12], buffer[13], buffer[14], buffer[15],
			    event->xfer, event->len, event->code, event->type, event->chid);
		}
	}
	{
		uint32_t dump = 0;

		PE_parse_boot_argn("modem_ipa_rx_dump", &dump, sizeof(dump));
		if (dump && ready && modem_rx.page_count != 0) {
			uint32_t ep = modem_rx.endpoint;

			printf("ipa: RX diag: EV4 ctx %#x %#x %#x %#x %#x %#x %#x %#x; CH12 ctx %#x %#x %#x %#x %#x %#x %#x %#x\n",
			    gsi_rd(EV_CNTXT(modem_rx.ring_id, 0)), gsi_rd(EV_CNTXT(modem_rx.ring_id, 1)),
			    gsi_rd(EV_CNTXT(modem_rx.ring_id, 2)), gsi_rd(EV_CNTXT(modem_rx.ring_id, 3)),
			    gsi_rd(EV_CNTXT(modem_rx.ring_id, 4)), gsi_rd(EV_CNTXT(modem_rx.ring_id, 5)),
			    gsi_rd(EV_CNTXT(modem_rx.ring_id, 6)), gsi_rd(EV_CNTXT(modem_rx.ring_id, 7)),
			    gsi_rd(CH_CNTXT(modem_rx.id, 0)), gsi_rd(CH_CNTXT(modem_rx.id, 1)),
			    gsi_rd(CH_CNTXT(modem_rx.id, 2)), gsi_rd(CH_CNTXT(modem_rx.id, 3)),
			    gsi_rd(CH_CNTXT(modem_rx.id, 4)), gsi_rd(CH_CNTXT(modem_rx.id, 5)),
			    gsi_rd(CH_CNTXT(modem_rx.id, 6)), gsi_rd(CH_CNTXT(modem_rx.id, 7)));
			printf("ipa: RX diag: EP%u cfg %#x hdr %#x ext %#x mask %#x meta %#x mode %#x aggr %#x hol %#x/%#x status %#x\n",
			    ep, ipa_rd(ENDP_INIT_CFG(ep)), ipa_rd(ENDP_INIT_HDR(ep)), ipa_rd(ENDP_INIT_HDR_EXT(ep)),
			    ipa_rd(ENDP_INIT_HDR_METADATA_MASK(ep)), ipa_rd(ENDP_INIT_HDR_METADATA(ep)),
			    ipa_rd(ENDP_INIT_MODE(ep)), ipa_rd(ENDP_INIT_AGGR(ep)),
			    ipa_rd(ENDP_INIT_HOL_BLOCK_TIMER(ep)), ipa_rd(ENDP_INIT_HOL_BLOCK_EN(ep)), ipa_rd(ENDP_STATUS(ep)));
			for (uint32_t slot = 0; slot < 2; slot++) {
				struct tre *tre = tre_at(&modem_rx, slot);
				uint8_t *buffer = (uint8_t *)slot_virt(&modem_rx, slot);

				dma_sync((vm_offset_t)tre, sizeof(*tre));
				dma_sync((vm_offset_t)buffer, 64);
				printf("ipa: RX diag: slot %u TRE %#llx/%#x/%#x buffer %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n",
				    slot, tre->addr, tre->len_opcode, tre->flags,
				    buffer[0], buffer[1], buffer[2], buffer[3], buffer[4], buffer[5], buffer[6], buffer[7],
				    buffer[8], buffer[9], buffer[10], buffer[11], buffer[12], buffer[13], buffer[14], buffer[15]);
			}
		}
	}
}

/* ---- setting up ---------------------------------------------------------------------------------- */

bool
hakios_ipa_tables_setup(void)
{
	return tables_setup();
}

static uint32_t
rule_u32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint8_t *
hw_put8(uint8_t *p, uint8_t value)
{
	*p++ = value;
	return p;
}

static uint8_t *
hw_put16(uint8_t *p, uint16_t value)
{
	return hw_put8(hw_put8(p, (uint8_t)value), (uint8_t)(value >> 8));
}

static uint8_t *
hw_put32(uint8_t *p, uint32_t value)
{
	return hw_put16(hw_put16(p, (uint16_t)value), (uint16_t)(value >> 16));
}

static uint8_t *
hw_pad8(uint8_t *p)
{
	while (((uintptr_t)p & 7) != 0) {
		p = hw_put8(p, 0);
	}
	return p;
}

static size_t
ul_rule_body(const uint8_t *e, uint8_t *out)
{
	uint8_t *extra = out, *rest;
	unsigned extra_count = 0;

	if (e[2]) extra_count++;
	if (e[4]) extra_count++;
	if (e[36]) extra_count++;
	extra_count += e[72] + e[17] + e[53] + e[6];
	if (e[47]) extra_count++;
	if (e[43]) extra_count++;
	if (extra_count > 13) {
		return ~(size_t)0;
	}
	if (extra_count > 8) {
		rest = out + 16;
	} else if (extra_count != 0) {
		rest = out + 8;
	} else {
		rest = out;
		extra = NULL;
	}
	if (e[2]) extra = hw_put8(extra, e[3]);
	if (e[4]) extra = hw_put8(extra, e[5]);
	if (e[36]) extra = hw_put8(extra, e[37]);
	for (unsigned n = 0; n < e[72] && n < 2; n++) {
		const uint8_t *v = e + 73 + n * 33;

		extra = hw_put8(extra, v[0]);
		for (unsigned i = 0; i < 8; i++) rest = hw_put8(rest, v[1 + i]);
		for (unsigned i = 0; i < 8; i++) rest = hw_put8(rest, v[17 + i]);
		for (unsigned i = 8; i < 16; i++) rest = hw_put8(rest, v[1 + i]);
		for (unsigned i = 8; i < 16; i++) rest = hw_put8(rest, v[17 + i]);
	}
	for (unsigned n = 0; n < e[17] && n < 2; n++) {
		const uint8_t *v = e + 18 + n * 9;

		extra = hw_put8(extra, v[0]);
		rest = hw_put32(rest, rule_u32(v + 1));
		rest = hw_put32(rest, rule_u32(v + 5));
	}
	for (unsigned n = 0; n < e[53] && n < 2; n++) {
		const uint8_t *v = e + 54 + n * 9;

		extra = hw_put8(extra, v[0]);
		rest = hw_put32(rest, rule_u32(v + 1));
		rest = hw_put32(rest, rule_u32(v + 5));
	}
	if (e[139]) {
		rest = hw_put32(rest, rule_u32(e + 140));
		rest = hw_put32(rest, rule_u32(e + 144));
	}
	for (unsigned n = 0; n < e[6] && n < 2; n++) {
		const uint8_t *v = e + 7 + n * 5;

		extra = hw_put8(extra, v[0]);
		rest = hw_put16(rest, (uint16_t)(v[1] | v[2] << 8));
		rest = hw_put16(rest, (uint16_t)(v[3] | v[4] << 8));
	}
	if (e[47]) {
		extra = hw_put8(extra, e[48]);
		rest = hw_put32(rest, rule_u32(e + 49));
	}
	if (e[43]) {
		extra = hw_put8(extra, e[44]);
		rest = hw_put16(rest, (uint16_t)(e[45] | e[46] << 8));
		rest = hw_put16(rest, 0);
	}
	if (e[38]) rest = hw_put32(rest, rule_u32(e + 39) & 0xfffff);
	if (extra != NULL) extra = hw_pad8(extra);
	rest = hw_pad8(rest);
	return (size_t)(rest - out);
}

static struct dma ul_rule_pages[2];
static unsigned ul_rule_used[2];
static uint64_t ul_rule_first[2];

static uint64_t
ul_rule_copy(unsigned family, const uint8_t *bytes, size_t size)
{
	if (ul_rule_pages[family].phys == 0) {
		if (!dma_page(&ul_rule_pages[family])) {
			return 0;
		}
		ul_rule_used[family] = 0;
	}
	if (ul_rule_used[family] + size + 256 > PAGE_SIZE) {
		return 0;
	}
	struct dma *page = &ul_rule_pages[family];
	uint64_t address = page->phys + ul_rule_used[family];

	memcpy((uint8_t *)page->virt + ul_rule_used[family], bytes, size);
	ul_rule_used[family] += size;
	dma_sync(page->virt + ul_rule_used[family] - size, size);
	return address;
}

bool
hakios_ipa_install_ul_rules(const uint8_t *rules, uint32_t count)
{
	unsigned installed[2] = { 0, 0 }, hashed[2] = { 0, 0 }, priority[2] = { 0, 0 };
	uint32_t default_route[2] = { ~0u, ~0u };
	uint32_t max_id[2] = { 0, 0 };
	uint64_t batch_first[2] = { 0, 0 };
	unsigned fallback_only = 0;
	ipa_ul_snap_n = 0;

	PE_parse_boot_argn("modem_ipa_ul_fallback", &fallback_only, sizeof(fallback_only));
	ipa_ul_calls++;
	ipa_ul_total = count;
	printf("ipa: UL install requested: ready %u rules %u fallback-only %u\n", ready, count, fallback_only);

	if (!ready || rules == NULL || count == 0) {
		return false;
	}
	if (ipa_sram == 0) {
		ipa_sram = ml_io_map(ipa_sram_phys, 0x5000);
	}
	if (ipa_sram == 0) {
		printf("ipa: local SRAM cannot be mapped for uplink filters\n");
		return false;
	}
	for (uint32_t n = 0; n < count; n++) {
		const uint8_t *r = rules + n * 173;
		const uint8_t *e = r + 4;
		uint8_t image[272];
		uint64_t header;
		size_t body;

		uint32_t family = rule_u32(r);

		if (family > 1) {
			continue;
		}
		uint32_t action = rule_u32(r + 154), route = rule_u32(r + 159), rid = rule_u32(r + 168);
		uint16_t eqb = (uint16_t)(e[0] | e[1] << 8);
		if (ipa_ul_snap_n < 16u) {
			struct ipa_ul_snap *sn = &ipa_ul_snaps[ipa_ul_snap_n++];
			sn->fam = (uint8_t)family; sn->act = (uint8_t)action; sn->rt = (uint8_t)route;
			sn->hash = r[172]; sn->e2 = e[2]; sn->e4 = e[4]; sn->e148 = e[148]; sn->ok = 0;
			sn->id = (uint16_t)rid; sn->eq = eqb;
		}
		printf("ipa: UL rule %u: IPv%u action %u route %u id %u hash %u eq %#x\n", n,
		    family == 0 ? 4 : 6, action, route, rid, r[172], (unsigned)eqb);
		if (rid > max_id[family]) max_id[family] = rid;
		if (default_route[family] == ~0u && action == 0 && route < 15u) {
			default_route[family] = route;
		}
		if (fallback_only) {
			continue;
		}
		body = ul_rule_body(e, image + 8);
		if (body == ~(size_t)0 || body + 8 > sizeof(image)) {
			ipa_ul_skip++;
			printf("ipa: UL rule %u cannot be represented in hardware form; equation:", n);
			for (unsigned i = 0; i < 150; i++) {
				printf(" %02x", e[i]);
			}
			printf("\n");
			continue;
		}
		header = (uint64_t)(e[0] | e[1] << 8) | (uint64_t)(rule_u32(r + 154) & 0x1f) << 16 |
		    (uint64_t)rule_u32(r + 159) << 21 | 1ull << 26 | (uint64_t)(priority[family]++) << 32 |
		    (uint64_t)rule_u32(r + 168) << 48;
		for (unsigned i = 0; i < 8; i++) image[i] = (uint8_t)(header >> (8 * i));
		uint64_t address = ul_rule_copy(family, image, body + 8);
		if (address == 0) {
			printf("ipa: no room for UL rule %u\n", n);
			return false;
		}
		if (n < 16u && n < ipa_ul_snap_n) ipa_ul_snaps[n].ok = 1;
		if (installed[family]++ == 0) batch_first[family] = address;
		if (r[172]) hashed[family]++;
	}
	if (!fallback_only && installed[0] == 0) {
		printf("ipa: no IPv4 uplink rules installed\n");
		return false;
	}
	for (unsigned family = 0; family < 2; family++) {
		uint8_t fallback[24] = { 0 };
		uint32_t fb_id = (max_id[family] + 1u) & 0xffffu;
		uint64_t header = (uint64_t)default_route[family] << 21 | (uint64_t)installed[family] << 32 |
		    ((uint64_t)(fb_id ? fb_id : 1u) << 48) | 0x20;
		uint64_t address;

		if (default_route[family] == ~0u) {
			continue;
		}
		memcpy(fallback, &header, sizeof(header));
		address = ul_rule_copy(family, fallback, sizeof(fallback));
		if (default_route[family] >= 15 || address == 0) {
			printf("ipa: could not append the IPv%u uplink fallback rule\n", family == 0 ? 4 : 6);
			return false;
		}
		if (fallback_only) {
			batch_first[family] = address;
		}
	}
	for (unsigned family = 0; family < 2; family++) {
		if (batch_first[family] == 0) continue;
		ul_rule_first[family] = batch_first[family];
	}
	if (ul_rule_first[0] != 0) sram_wr64(0x310, ul_rule_first[0]);
	if (ul_rule_first[1] != 0) sram_wr64(0x410, ul_rule_first[1]);
	ipa_wr(IPA_FILT_ROUT_HASH_FLUSH, 0x1111);
	ipa_ul_v4 = installed[0]; ipa_ul_v6 = installed[1];
	ipa_ul_def0 = default_route[0]; ipa_ul_def1 = default_route[1];
	ipa_ul_ok = 1;
	printf("ipa: uplink rules installed in plain tables: IPv4 %u (%u requested hashed), IPv6 %u (%u requested hashed), fallback-only %u\n",
	    installed[0], hashed[0], installed[1], hashed[1], fallback_only);
	return true;
}

void
hakios_ipa_reassert_uplink(void)
{
	uint64_t old4, old6;
	bool changed;

	if (!ready || (ul_rule_first[0] == 0 && ul_rule_first[1] == 0)) {
		return;
	}
	if (ipa_sram == 0) {
		ipa_sram = ml_io_map(ipa_sram_phys, 0x5000);
	}
	if (ipa_sram == 0) {
		printf("ipa: uplink reassert: local SRAM cannot be mapped\n");
		return;
	}
	old4 = sram_rd64(0x310);
	old6 = sram_rd64(0x410);
	changed = (ul_rule_first[0] != 0 && old4 != ul_rule_first[0]) ||
	    (ul_rule_first[1] != 0 && old6 != ul_rule_first[1]);
	if (ul_rule_first[0] != 0) sram_wr64(0x310, ul_rule_first[0]);
	if (ul_rule_first[1] != 0) sram_wr64(0x410, ul_rule_first[1]);
	if (changed) {
		ipa_wr(IPA_FILT_ROUT_HASH_FLUSH, 0x1111);
	}
	printf("ipa: uplink reassert: IPv4 %#llx -> %#llx, IPv6 %#llx -> %#llx%s\n",
	    (unsigned long long)old4, (unsigned long long)ul_rule_first[0],
	    (unsigned long long)old6, (unsigned long long)ul_rule_first[1],
	    changed ? ", rewritten" : ", already ours");
}

void
hakios_ipa_reassert_defaults(void)
{
	uint32_t defaults = 1;

	PE_parse_boot_argn("modem_ipa_default_routes", &defaults, sizeof(defaults));
	printf("ipa: default reassert: ready %u defaults %u sram %llx phys %llx table %llx\n",
	    ready, defaults, (unsigned long long)ipa_sram, (unsigned long long)ipa_sram_phys,
	    (unsigned long long)table.phys);
	if (!ready || !defaults) {
		return;
	}
	if (ipa_sram == 0) {
		ipa_sram = ml_io_map(ipa_sram_phys, 0x5000);
	}
	printf("ipa: default reassert: mapped sram %llx\n", (unsigned long long)ipa_sram);
	if (ipa_sram == 0) {
		return;
	}
	{
		uint32_t ep = modem_rx.endpoint, rx_raw = 0;
		PE_parse_boot_argn("modem_ipa_rx_raw", &rx_raw, sizeof(rx_raw));
		ipa_rx_raw_active = rx_raw ? 1u : 0u;
		if (rx_raw) {
			ipa_wr(ENDP_INIT_HDR(ep), 0u);
			ipa_wr(ENDP_INIT_HDR_EXT(ep), 0u);
			ipa_wr(ENDP_INIT_HDR_METADATA_MASK(ep), 0u);
			ipa_wr(ENDP_INIT_HDR_METADATA(ep), 0u);
		} else {
			uint32_t no_meta = 0;
			PE_parse_boot_argn("modem_ipa_no_meta_init", &no_meta, sizeof(no_meta));
			ipa_wr(ENDP_INIT_HDR(ep), 0x2800c4u);
			ipa_wr(ENDP_INIT_HDR_EXT(ep), 0xbu);
			ipa_wr(ENDP_INIT_HDR_METADATA_MASK(ep), 0xff000000u);
			ipa_wr(ENDP_INIT_HDR_METADATA(ep), no_meta ? 0u : 0x01000000u);
		}
		ipa_met_re_rd = ipa_rd(ENDP_INIT_HDR_METADATA(ep));
	}
	sram_wr64(0x298, table.phys);
	sram_wr64(0x398, table.phys);
	sram_wr64(0x318, table.phys + 0x280);
	sram_wr64(0x418, table.phys + 0x280);
	sram_wr64(0x548, table.phys + 0x200);
	sram_wr64(0x648, table.phys + 0x200);
	ipa_wr(IPA_FILT_ROUT_HASH_FLUSH, 0x1111);
	printf("ipa: default pointers: hash %#llx/%#llx filter %#llx/%#llx route %#llx/%#llx\n",
	    (unsigned long long)sram_rd64(0x298), (unsigned long long)sram_rd64(0x398),
	    (unsigned long long)sram_rd64(0x318), (unsigned long long)sram_rd64(0x418),
	    (unsigned long long)sram_rd64(0x548), (unsigned long long)sram_rd64(0x648));
	printf("ipa: WAN default filter and route reasserted\n");
}

bool
hakios_ipa_data_setup(bool defer_tables)
{
	uint32_t status, offset = 0, channel_limit = 4;
	bool pre = false, post = false, endpoint_off = false, stop_after_channels = false, stop_after_start = false, tables_off = false, direct_tables = false;
	char line[256];

	if (ready) {
		return true;
	}
	{
		uint32_t off = 0;

		if (PE_parse_boot_argn("modem_ipa_data_off", &off, sizeof(off)) && off != 0) {
			printf("ipa: no data path (modem_ipa_data_off)\n");
			return false;
		}
		PE_parse_boot_argn("modem_ipa_data_trace", &off, sizeof(off));
		trace = off != 0;
		PE_parse_boot_argn("modem_ipa_data_pre", &pre, sizeof(pre));
		PE_parse_boot_argn("modem_ipa_data_post", &post, sizeof(post));
		PE_parse_boot_argn("modem_ipa_channels", &channel_limit, sizeof(channel_limit));
		PE_parse_boot_argn("modem_ipa_no_endpoint", &endpoint_off, sizeof(endpoint_off));
		PE_parse_boot_argn("modem_ipa_stop_after_channels", &stop_after_channels, sizeof(stop_after_channels));
		PE_parse_boot_argn("modem_ipa_stop_after_start", &stop_after_start, sizeof(stop_after_start));
		PE_parse_boot_argn("modem_ipa_no_tables", &tables_off, sizeof(tables_off));
		PE_parse_boot_argn("modem_ipa_direct_tables", &direct_tables, sizeof(direct_tables));
		PE_parse_boot_argn("modem_ipa_low_dma", &low_dma, sizeof(low_dma));
		PE_parse_boot_argn("modem_ipa_cmd_dma_at", &command_dma_base, sizeof(command_dma_base));
		PE_parse_boot_argn("modem_ipa_cmd_dma_size", &command_dma_size, sizeof(command_dma_size));
		command_dma_next = command_dma_base;
		PE_parse_boot_argn("modem_ipa_command_ring", &command.ring_id, sizeof(command.ring_id));
		PE_parse_boot_argn("modem_ipa_command_channel", &command.id, sizeof(command.id));
		PE_parse_boot_argn("modem_ipa_cmd_probe", &command_probe, sizeof(command_probe));
		PE_parse_boot_argn("modem_ipa_probe_only", &probe_only, sizeof(probe_only));
		PE_parse_boot_argn("modem_ipa_rp_ddr", &rp_ddr, sizeof(rp_ddr));
		PE_parse_boot_argn("soc_ipa_sram", &ipa_sram_phys, sizeof(ipa_sram_phys));
		tables_off = tables_off || defer_tables;
		if (channel_limit > 4) {
			channel_limit = 4;
		}
	}
	if (PAGE_SIZE != RECEIVE_BUFFER) {
		printf("ipa: pages of %lu bytes, not %u: no data path\n", (unsigned long)PAGE_SIZE, RECEIVE_BUFFER);
		return false;
	}
	if (ipa_regs == 0) {
		PE_parse_boot_argn("soc_ipa_base", &ipa_regs_phys, sizeof(ipa_regs_phys));
		PE_parse_boot_argn("soc_gsi_base", &gsi_phys, sizeof(gsi_phys));
		ipa_regs = ml_io_map(ipa_regs_phys, IPA_REGS_SIZE);
		gsi_regs = ml_io_map(gsi_phys + GSI_FROM, GSI_SIZE);
	}
	if (ipa_regs == 0 || gsi_regs == 0) {
		printf("ipa: the registers cannot be mapped: no data path\n");
		return false;
	}
	status = post ? 1 : gsi_rd(GSI_STATUS);
	PE_parse_boot_argn("modem_ipa_mem_offset", &offset, sizeof(offset));
	mem_offset = offset;
	if ((status & 1) == 0 && !pre) {
		printf("ipa: the GSI is not enabled (status %#x): no data path\n", status);
		return false;
	}
	if (!(command_dma_size ? dma_page_command(&table) : dma_page(&table)) ||
	    !(command_dma_size ? dma_page_command(&zero) : dma_page(&zero))) {
		printf("ipa: no memory for the tables: no data path\n");
		return false;
	}
	for (unsigned n = 0; n < 4; n++) {
		if (!channel_memory(channels[n])) {
			printf("ipa: no memory for the %s channel: no data path\n", channels[n]->name);
			return false;
		}
	}
	printf("ipa: setting up this processor's data path: GSI status %#x, local memory at %#x; rings and buffers in DDR from %#llx "
	    "(the tables at %#llx)\n", status, mem_offset, modem_rx.pages[0].phys, table.phys);
	gsi_interrupts_off();
	gsi_wr(ERROR_LOG, 0);
	gsi_wr(ERROR_LOG_CLR, ~0u);
	gsi_wr(CNTXT_GLOB_IRQ_EN, 1);
	gsi_wr(CNTXT_TYPE_IRQ_MSK, gsi_rd(CNTXT_TYPE_IRQ_MSK) | 1u << 2);
	{
		uint32_t cleanup = 0;

		PE_parse_boot_argn("modem_ipa_gsi_cleanup", &cleanup, sizeof(cleanup));
		if (cleanup != 0) {
			for (unsigned n = 0; n < 4; n++) {
				struct channel *ch = channels[n];

				if (!ch->command) {
					gsi_wr(EV_CH_CMD, ch->ring_id | GSI_EVT_RESET << 24);
					delay_for_interval(1000, NSEC_PER_USEC);
					gsi_wr(EV_CH_CMD, ch->ring_id | GSI_EVT_DE_ALLOC << 24);
					delay_for_interval(1000, NSEC_PER_USEC);
				}
				gsi_wr(CH_CMD, ch->id | GSI_CH_STOP << 24);
				delay_for_interval(1000, NSEC_PER_USEC);
				gsi_wr(CH_CMD, ch->id | GSI_CH_RESET << 24);
				delay_for_interval(1000, NSEC_PER_USEC);
				gsi_wr(CH_CMD, ch->id | GSI_CH_DE_ALLOC << 24);
				delay_for_interval(1000, NSEC_PER_USEC);
			}
			printf("ipa: GSI cleanup mode %u complete\n", cleanup);
			gsi_wr(ERROR_LOG, 0);
			gsi_wr(ERROR_LOG_CLR, ~0u);
		}
	}
	if (probe_only) {
		if (!channel_memory(&command) || !channel_setup(&command)) {
			printf("ipa: probe channel %u / ring %u cannot be allocated\n", command.id, command.ring_id);
			return false;
		}
		endpoint_program(&command);
		gsi_wr(CNTXT_SRC_IEOB_IRQ_MSK, gsi_rd(CNTXT_SRC_IEOB_IRQ_MSK) | 1u << command.ring_id);
		gsi_wr(CNTXT_SRC_EV_CH_IRQ_MSK, gsi_rd(CNTXT_SRC_EV_CH_IRQ_MSK) | 1u << command.ring_id);
		gsi_wr(CNTXT_TYPE_IRQ_MSK, gsi_rd(CNTXT_TYPE_IRQ_MSK) | 1u << 3 | 1u << 1);
		if (!gsi_command(&command, false, GSI_CH_START, CH_STATE_STARTED)) {
			return false;
		}
		normal_xfer_probe();
		return false;
	}
	for (unsigned n = 0; n < channel_limit; n++) {
		struct channel *ch = channels[n];

		if (!channel_setup(ch)) {
			printf("ipa: the %s channel (%u, event ring %u) cannot be set up: no data path\n", ch->name, ch->id, ch->ring_id);
			return false;
		}
		if (!endpoint_off) {
			endpoint_program(ch);
		}
	}
	if (channel_limit < 4 || stop_after_channels) {
		printf("ipa: stopped after %u GSI channels (modem_ipa_channels)\n", channel_limit);
		return false;
	}
	for (unsigned n = 0; n < 4; n++) {
		struct channel *ch = channels[n];

		gsi_wr(CNTXT_SRC_IEOB_IRQ_MSK, gsi_rd(CNTXT_SRC_IEOB_IRQ_MSK) | 1u << ch->ring_id);
		gsi_wr(CNTXT_SRC_EV_CH_IRQ_MSK, gsi_rd(CNTXT_SRC_EV_CH_IRQ_MSK) | 1u << ch->ring_id);
		gsi_wr(CNTXT_TYPE_IRQ_MSK, gsi_rd(CNTXT_TYPE_IRQ_MSK) | 1u << 3 | 1u << 1);
		if (!gsi_command(ch, false, GSI_CH_START, CH_STATE_STARTED)) {
			printf("ipa: the %s channel does not start: no data path\n", ch->name);
			return false;
		}
		ch->started = true;
		if (!ch->to_ipa) {
			/* one short of the ring: the doorbell is the write pointer, and writing it level with
			 * the read pointer (base) would mean "empty", not "full" */
			for (uint32_t slot = 0; slot + 1 < ch->slots; slot++) {
				receive_post(ch, slot);
			}
			channel_doorbell(ch);
		}
	}
	if (command_probe) {
		normal_xfer_probe();
		return false;
	}
	if (stop_after_start) {
		printf("ipa: stopped after starting %u GSI channels (modem_ipa_stop_after_start)\n", 4);
		return false;
	}
	const char *table_state = tables_off ? "tables skipped" : direct_tables ? "tables direct" : "the tables set";

	if (direct_tables) {
		if (!tables_setup_direct()) {
			printf("ipa: the direct table setup failed: no data path (the channels stay)\n");
			return false;
		}
	} else if (!tables_off && !tables_setup()) {
		printf("ipa: the IPA does not take its tables: no data path (the channels stay)\n");
		return false;
	}
	ready = true;
	hakios_ipa_status(line, sizeof(line));
	printf("ipa: THE DATA PATH IS UP: endpoints %u (commands), %u (LAN in), %u (to the modem), %u (from the modem); %s; %s\n",
	    command.endpoint, lan_rx.endpoint, modem_tx.endpoint, modem_rx.endpoint, table_state, line);
	return true;
}


void
hakios_ipa_diag_ul(uint32_t out[8])
{
	out[0] = ipa_ul_calls; out[1] = ipa_ul_ok; out[2] = ipa_ul_total;
	out[3] = ipa_ul_v4; out[4] = ipa_ul_v6; out[5] = ipa_ul_skip;
	out[6] = ipa_ul_def0; out[7] = ipa_ul_def1;
}

void
hakios_ipa_diag_rings(uint32_t out[8])
{
	out[0] = modem_tx.next; out[1] = modem_tx.done; out[2] = modem_tx.events;
	out[3] = modem_rx.next; out[4] = modem_rx.done; out[5] = ipa_rx_snap_n;
	out[6] = ready ? gsi_rd(ERROR_LOG) : 0u;
	out[7] = ready ? gsi_rd(GSI_STATUS) : 0u;
}

int
hakios_ipa_diag_rx_snap(uint32_t idx, uint32_t *len, uint32_t *code, uint8_t b[16])
{
	if (idx >= 4u || idx >= ipa_rx_snap_n) return 0;
	*len = ipa_rx_snaps[idx].len;
	*code = ipa_rx_snaps[idx].code;
	memcpy(b, ipa_rx_snaps[idx].b, 16u);
	return 1;
}


void
hakios_ipa_diag_ep_cfg(uint32_t ep, uint32_t out[10])
{
	if (!ready || ipa_regs == 0) { memset(out, 0, 10 * sizeof(uint32_t)); return; }
	out[0] = ipa_rd(ENDP_INIT_CFG(ep));
	out[1] = ipa_rd(ENDP_INIT_HDR(ep));
	out[2] = ipa_rd(ENDP_INIT_HDR_EXT(ep));
	out[3] = ipa_rd(ENDP_INIT_HDR_METADATA_MASK(ep));
	out[4] = ipa_rd(ENDP_INIT_HDR_METADATA(ep));
	out[5] = ipa_rd(ENDP_INIT_MODE(ep));
	out[6] = ipa_rd(ENDP_INIT_AGGR(ep));
	out[7] = ipa_rd(ENDP_INIT_SEQ(ep));
	out[8] = ipa_rd(ENDP_STATUS(ep));
	out[9] = (uint32_t)lan_rx.packets;
}

void
hakios_ipa_diag_sram10(uint64_t out[10])
{
	if (!ready) { memset(out, 0, 10 * sizeof(uint64_t)); return; }
	if (ipa_sram == 0) ipa_sram = ml_io_map(ipa_sram_phys, 0x5000);
	if (ipa_sram == 0) { memset(out, 0, 10 * sizeof(uint64_t)); return; }
	out[0] = sram_rd64(0x310); out[1] = sram_rd64(0x318);
	out[2] = sram_rd64(0x410); out[3] = sram_rd64(0x418);
	out[4] = sram_rd64(0x508); out[5] = sram_rd64(0x510);
	out[6] = sram_rd64(0x518); out[7] = sram_rd64(0x520);
	out[8] = sram_rd64(0x528); out[9] = sram_rd64(0x548);
}

void
hakios_ipa_diag_meta(uint32_t out[4])
{
	out[0] = ipa_rx_raw_active; out[1] = ipa_tx_nodeag_active;
	out[2] = ipa_met_init_rd; out[3] = ipa_met_re_rd;
}
