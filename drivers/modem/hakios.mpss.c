/*
 * The modem of the POCO X5 Pro (redwood), started, and asked about the network: step 1 of
 * cellular. Every address below belongs to this phone, and nothing here is touched unless a
 * boot-arg asks for it.
 *
 * The modem ("MPSS", Android's "modem") is a Hexagon of its own inside the SoC, exactly as the
 * Wi-Fi's and the audio's are (hakios.wifi.c, hakios.adsp.c): it stays in reset until somebody
 * loads its signed image -- modem.mdt and modem.b00 to modem.b29 from /vendor/firmware_mnt/image
 * of its Android, 85 MB, in the system image under /fw (MODEM=1 SYSTEM=1 userland/build.sh, from
 * fw-modem/) -- into the 246 MB reserved for it and asks TrustZone to authenticate and start it.
 * From there everything is conversation through the shared memory: SMP2P for "up", "given up",
 * "stopped"; GLINK for channels; QRTR on the channel "IPCRTR" for the modem's services, which
 * speak QMI (drivers/modem/hakios.qmi.c knows the protocol; here only two of its messages are made by
 * hand): the device management service is asked to put the modem online, and the network access
 * service what network it is on and how strong the signal is (drivers/modem/hakios.nas.c). What this
 * learns goes to sysctl kern.hakios.cellular_* for the rest of the system; calls, SMS and data
 * are for the steps after this one.
 *
 * The way is the modem's, which is the Wi-Fi DSP's: hakios.adsp.c's comments say why each
 * thing is done so; this file is that one with the modem's numbers (dt: qcom,mss@4080000,
 * qcom,smp2p-modem, qcom,glink/modem, reserved-memory mpss@8b800000):
 *   - processor 1 in the shared memory; its SMP2P items 435 (its) and 428 (ours); its last words
 *     in item 421; GLINK's three items in our partition with it
 *   - its doorbells are IPCC client 2 (MPSS): signal 0 GLINK, signal 2 SMP2P
 *   - TrustZone knows it as image 4; its memory is 0x8b800000, 246 MB, of which the image takes
 *     the first 85 (TrustZone is told of all of it: the modem uses the rest)
 *   - its rails are CX and MSS (cx.lvl and mss.lvl), asked for at level 384 while it boots
 *   - the always-on processor is told of it as "modem"
 *   - the channel is IPCRTR only; the modem's others (DS, DATA*, glink_ssr) are left unanswered
 *   - the ports of QRTR are the Wi-Fi driver's (sys/hakios.qrtr.h): what the NAS client needs
 * The modem and the Wi-Fi DSP may run at the same time: the mailbox to the always-on
 * processor and the lock for allocating in the shared memory are shared, each behind a lock.
 *
 * Boot-arg modem_step=N performs steps 1 to N and stops; modem=1 is all of them, on a thread
 * beside the system's start, and the modem stays on, its network state asked every two seconds.
 *
 *   1  reads   the shared memory: our partition with the modem, its items, whether it has run
 *   2  reads   the firmware on the root (or in the small image): is it whole, does it fit
 *   3  writes  the always-on processor's mailbox open, unless it is
 *   4  asks    TrustZone to take the image's header (image 4) and where the image will be; a
 *              modem that a kernel before this one left running is asked to stop and shut down first
 *   5  writes  the image into the modem's memory, and reads it back
 *   6  writes  our SMP2P item (428) into the shared memory, and our two marks of GLINK to zero
 *   7  asks    RPMh for the modem's rails, writes "modem: on" to the always-on processor, asks
 *              TrustZone to authenticate and start the modem, and watches for its first words
 *   8  reads   GLINK's queues
 *   9  writes  our side of GLINK: the versions, the channel "IPCRTR" opened both ways, our intents;
 *              from here a thread of ours listens to the modem
 *  10  talks   QRTR on that channel: hello both ways, and the services the modem tells of
 *  11  talks   QMI: DMS "operating mode online" (modem_online=0: not), then NAS "serving system"
 *              and "signal info" every second for modem_nas_wait seconds (default 30), or until
 *              the modem says it is registered and how strong the signal is
 *
 * What is started is stopped: when the steps are over (unless modem_keep=1, and then when the run
 * ends), and on a panic's way back to the loader. More boot-args: modem_new=K, modem_pause=MS,
 * modem_wait=S (step 7's watch, default 10), modem_listen=S (step 10, default 3), modem_again=1,
 * modem_return=1, as the modem's.
 *
 * Nothing here writes a clock or changes a pin. One request goes to RPMh (the two rails), as
 * Linux's remoteproc makes it; the SIM is not touched, no call is made, no data session opened.
 */
#include <kern/clock.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <os/atomic_private.h>
#include <mach/mach_types.h>
#include <mach/vm_param.h>
#include <vm/memory_types.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/kauth.h>
#include <sys/stat.h>
#include <sys/systm.h>
#include <sys/vnode.h>
#include <sys/vnode_internal.h>
#include <vm/vm_kern.h>
#include <sys/hakios.input.h>
#include <sys/hakios.ipa.h>
#include "hakios.ims.h"
#include "hakios.pdc.h"
#include <sys/hakios.nas.h>
#include <sys/hakios.qrtr.h>
#include <sys/hakios.voice.h>
#include <sys/sysctl.h>
#include "hakios.mars_qbb_boot_policy.h"

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern vm_offset_t ml_io_map_unmappable(vm_offset_t phys_addr, vm_size_t size, unsigned int flags);
extern void ml_io_unmap(vm_offset_t addr, vm_size_t sz);
extern uint64_t kvtophys(vm_offset_t va);
extern void loader_return(void);
extern kern_return_t thread_terminate(thread_t thread);
extern vm_offset_t pe_arm_get_soc_base_phys(void);
extern dev_t mdevlookup(int devid);
extern int mdevgetkernelrange(dev_t dev, vm_offset_t *base, uint64_t *size);
extern void FlushPoC_DcacheRegion(vm_offset_t va, size_t length);   /* osfmk/arm64/caches_asm.s */

/* Independent mars-native adapter.  Declared here so the ordinary modem build
 * gains no header dependency; the native boot mode below is fail-closed. */
extern int mars_qbb_attach(const struct hakios_qrtr_ops *qrtr);
extern int mars_qbb_attach_poll(void);
extern void mars_qbb_attach_report(unsigned second);
extern bool mars_qbb_attach_active(void);

#include <stdarg.h>

/* The screen holds what a reset would otherwise take: the modem's requests, drawn as text into
 * the framebuffer with the loader's font. Nothing here draws unless modem_draw_text is asked for. */
#define MPSS_NOTES 6
static const uint16_t mpss_font[95][8] = {
	{0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000}, /* ' ' */
	{0x0000, 0x0000, 0x0000, 0x06fc, 0x0000, 0x0000, 0x0000, 0x0000}, /* '!' */
	{0x0000, 0x0000, 0x001c, 0x0000, 0x001c, 0x000c, 0x0000, 0x0000}, /* '"' */
	{0x0120, 0x0720, 0x07f8, 0x0120, 0x07e0, 0x0138, 0x0120, 0x0000}, /* '#' */
	{0x0000, 0x0470, 0x1c48, 0x07f8, 0x048c, 0x0388, 0x0000, 0x0000}, /* '$' */
	{0x0418, 0x0624, 0x01bc, 0x03f8, 0x07b0, 0x0498, 0x0304, 0x0000}, /* '%' */
	{0x0300, 0x07b8, 0x04ec, 0x05e4, 0x073c, 0x0780, 0x0480, 0x0000}, /* '&' */
	{0x0000, 0x0000, 0x0000, 0x001c, 0x0000, 0x0000, 0x0000, 0x0000}, /* "'" */
	{0x0000, 0x0000, 0x07e0, 0x1c38, 0x300c, 0x0000, 0x0000, 0x0000}, /* '(' */
	{0x0000, 0x0000, 0x300c, 0x1c38, 0x07e0, 0x0000, 0x0000, 0x0000}, /* ')' */
	{0x0000, 0x0028, 0x0038, 0x007c, 0x0010, 0x0028, 0x0000, 0x0000}, /* '*' */
	{0x0080, 0x0080, 0x0080, 0x07f0, 0x0080, 0x0080, 0x0080, 0x0000}, /* '+' */
	{0x0000, 0x1000, 0x1000, 0x1e00, 0x0400, 0x0000, 0x0000, 0x0000}, /* ',' */
	{0x0000, 0x0000, 0x0080, 0x0080, 0x0080, 0x0080, 0x0000, 0x0000}, /* '-' */
	{0x0000, 0x0000, 0x0000, 0x0600, 0x0000, 0x0000, 0x0000, 0x0000}, /* '.' */
	{0x0000, 0x0c00, 0x0700, 0x00e0, 0x0038, 0x000c, 0x0000, 0x0000}, /* '/' */
	{0x00c0, 0x03f0, 0x0598, 0x04c8, 0x0468, 0x03f0, 0x01e0, 0x0000}, /* '0' */
	{0x0000, 0x0410, 0x0418, 0x07f8, 0x07f8, 0x0400, 0x0000, 0x0000}, /* '1' */
	{0x0000, 0x0610, 0x0708, 0x0588, 0x04d8, 0x0470, 0x0400, 0x0000}, /* '2' */
	{0x0000, 0x0408, 0x0448, 0x0448, 0x06f8, 0x03b0, 0x0000, 0x0000}, /* '3' */
	{0x0180, 0x01c0, 0x0160, 0x0118, 0x07f8, 0x07f8, 0x0100, 0x0000}, /* '4' */
	{0x0000, 0x0478, 0x0448, 0x0448, 0x06c8, 0x0388, 0x0000, 0x0000}, /* '5' */
	{0x0000, 0x03f0, 0x06d0, 0x0448, 0x0448, 0x03c8, 0x0100, 0x0000}, /* '6' */
	{0x0000, 0x0008, 0x0608, 0x0388, 0x00e8, 0x0038, 0x0000, 0x0000}, /* '7' */
	{0x0000, 0x03b0, 0x04e8, 0x0448, 0x04e8, 0x07b8, 0x0000, 0x0000}, /* '8' */
	{0x0000, 0x04f0, 0x0488, 0x0488, 0x06c8, 0x03f0, 0x0000, 0x0000}, /* '9' */
	{0x0000, 0x0000, 0x0000, 0x0660, 0x0000, 0x0000, 0x0000, 0x0000}, /* ':' */
	{0x0000, 0x1000, 0x1000, 0x1e60, 0x0400, 0x0000, 0x0000, 0x0000}, /* ';' */
	{0x0000, 0x0080, 0x01c0, 0x0360, 0x0630, 0x0410, 0x0000, 0x0000}, /* '<' */
	{0x0000, 0x0140, 0x0140, 0x0140, 0x0140, 0x0140, 0x0000, 0x0000}, /* '=' */
	{0x0000, 0x0000, 0x0630, 0x0360, 0x01c0, 0x0080, 0x0000, 0x0000}, /* '>' */
	{0x0000, 0x0000, 0x06c4, 0x06c4, 0x0078, 0x0038, 0x0000, 0x0000}, /* '?' */
	{0x0fe0, 0x3038, 0x27cc, 0x2424, 0x37e4, 0x040c, 0x03f8, 0x0000}, /* '@' */
	{0x0600, 0x07c0, 0x0170, 0x0108, 0x0178, 0x03c0, 0x0600, 0x0000}, /* 'A' */
	{0x0000, 0x07f8, 0x0448, 0x0448, 0x0448, 0x03f8, 0x0100, 0x0000}, /* 'B' */
	{0x0000, 0x03f0, 0x0618, 0x0408, 0x0408, 0x0408, 0x0000, 0x0000}, /* 'C' */
	{0x0000, 0x07f8, 0x0408, 0x0408, 0x0618, 0x03f0, 0x01e0, 0x0000}, /* 'D' */
	{0x0000, 0x07f8, 0x07f8, 0x0448, 0x0448, 0x0448, 0x0000, 0x0000}, /* 'E' */
	{0x0000, 0x07f8, 0x07f8, 0x0048, 0x0048, 0x0048, 0x0000, 0x0000}, /* 'F' */
	{0x00c0, 0x03f0, 0x0618, 0x0448, 0x0448, 0x07c8, 0x03c8, 0x0000}, /* 'G' */
	{0x0000, 0x07f8, 0x0040, 0x0040, 0x0040, 0x07f8, 0x07f8, 0x0000}, /* 'H' */
	{0x0000, 0x0408, 0x0408, 0x07f8, 0x0408, 0x0408, 0x0000, 0x0000}, /* 'I' */
	{0x0000, 0x0208, 0x0408, 0x0408, 0x07f8, 0x01f8, 0x0000, 0x0000}, /* 'J' */
	{0x0000, 0x07f8, 0x00c0, 0x01e0, 0x0330, 0x0408, 0x0000, 0x0000}, /* 'K' */
	{0x0000, 0x07f8, 0x07f8, 0x0400, 0x0400, 0x0400, 0x0000, 0x0000}, /* 'L' */
	{0x07e0, 0x07f8, 0x0070, 0x00c0, 0x0070, 0x0078, 0x07f8, 0x0000}, /* 'M' */
	{0x0000, 0x07f8, 0x0038, 0x00c0, 0x0300, 0x07f8, 0x07f8, 0x0000}, /* 'N' */
	{0x01e0, 0x03f0, 0x0618, 0x0408, 0x0408, 0x03f0, 0x01e0, 0x0000}, /* 'O' */
	{0x0000, 0x07f8, 0x0088, 0x0088, 0x0088, 0x0078, 0x0020, 0x0000}, /* 'P' */
	{0x01e0, 0x03f0, 0x0618, 0x0c08, 0x1408, 0x13f0, 0x11e0, 0x0000}, /* 'Q' */
	{0x0000, 0x07f8, 0x0088, 0x0088, 0x03d8, 0x0770, 0x0400, 0x0000}, /* 'R' */
	{0x0000, 0x0470, 0x0448, 0x04c8, 0x0488, 0x0388, 0x0000, 0x0000}, /* 'S' */
	{0x0008, 0x0008, 0x0008, 0x07f8, 0x0008, 0x0008, 0x0008, 0x0000}, /* 'T' */
	{0x0000, 0x03f8, 0x0400, 0x0400, 0x0400, 0x03f8, 0x01f8, 0x0000}, /* 'U' */
	{0x0018, 0x00f8, 0x07c0, 0x0600, 0x0780, 0x00f0, 0x0018, 0x0000}, /* 'V' */
	{0x00f8, 0x07f8, 0x0700, 0x00c0, 0x0380, 0x0700, 0x03f8, 0x0000}, /* 'W' */
	{0x0400, 0x0618, 0x03f0, 0x00e0, 0x03f0, 0x0718, 0x0408, 0x0000}, /* 'X' */
	{0x0008, 0x0038, 0x0060, 0x07c0, 0x00e0, 0x0038, 0x0008, 0x0000}, /* 'Y' */
	{0x0000, 0x0608, 0x0708, 0x04c8, 0x0428, 0x0418, 0x0400, 0x0000}, /* 'Z' */
	{0x0000, 0x0000, 0x3ffc, 0x2004, 0x2004, 0x0000, 0x0000, 0x0000}, /* '[' */
	{0x0000, 0x0004, 0x0038, 0x00e0, 0x0380, 0x0c00, 0x0000, 0x0000}, /* '\\' */
	{0x0000, 0x0000, 0x2004, 0x2004, 0x3ffc, 0x0000, 0x0000, 0x0000}, /* ']' */
	{0x0000, 0x0040, 0x0030, 0x0008, 0x0030, 0x0060, 0x0000, 0x0000}, /* '^' */
	{0x2000, 0x2000, 0x2000, 0x2000, 0x2000, 0x2000, 0x2000, 0x0000}, /* '_' */
	{0x0000, 0x0004, 0x000c, 0x0008, 0x0000, 0x0000, 0x0000, 0x0000}, /* '`' */
	{0x0000, 0x0720, 0x04a0, 0x04a0, 0x06a0, 0x07c0, 0x0000, 0x0000}, /* 'a' */
	{0x0000, 0x07fc, 0x0460, 0x0420, 0x0420, 0x03e0, 0x0080, 0x0000}, /* 'b' */
	{0x0000, 0x03c0, 0x0660, 0x0420, 0x0420, 0x0420, 0x0000, 0x0000}, /* 'c' */
	{0x0000, 0x07c0, 0x0460, 0x0420, 0x0220, 0x07fc, 0x0000, 0x0000}, /* 'd' */
	{0x0000, 0x03c0, 0x06a0, 0x04a0, 0x04a0, 0x04e0, 0x0080, 0x0000}, /* 'e' */
	{0x0020, 0x0020, 0x07f0, 0x07fc, 0x0024, 0x0024, 0x0024, 0x0000}, /* 'f' */
	{0x0000, 0x3fc0, 0x25e0, 0x2520, 0x25e0, 0x3ce0, 0x1820, 0x0000}, /* 'g' */
	{0x0000, 0x07fc, 0x0060, 0x0020, 0x0020, 0x07e0, 0x0000, 0x0000}, /* 'h' */
	{0x0000, 0x0420, 0x0420, 0x07ec, 0x0400, 0x0400, 0x0000, 0x0000}, /* 'i' */
	{0x0000, 0x2020, 0x2020, 0x2020, 0x1fec, 0x0000, 0x0000, 0x0000}, /* 'j' */
	{0x0000, 0x07fc, 0x0080, 0x01c0, 0x0360, 0x0620, 0x0000, 0x0000}, /* 'k' */
	{0x0000, 0x0404, 0x0404, 0x07fc, 0x0400, 0x0400, 0x0000, 0x0000}, /* 'l' */
	{0x07e0, 0x07e0, 0x0020, 0x07e0, 0x0060, 0x07e0, 0x07c0, 0x0000}, /* 'm' */
	{0x0000, 0x07e0, 0x0060, 0x0020, 0x0020, 0x07e0, 0x0000, 0x0000}, /* 'n' */
	{0x0000, 0x03c0, 0x0420, 0x0420, 0x0420, 0x03e0, 0x0180, 0x0000}, /* 'o' */
	{0x0000, 0x3fe0, 0x0460, 0x0420, 0x0420, 0x03e0, 0x0080, 0x0000}, /* 'p' */
	{0x0000, 0x07c0, 0x0460, 0x0420, 0x0620, 0x3fe0, 0x0000, 0x0000}, /* 'q' */
	{0x0000, 0x07e0, 0x07e0, 0x0020, 0x0020, 0x0060, 0x0040, 0x0000}, /* 'r' */
	{0x0000, 0x0440, 0x04e0, 0x05a0, 0x0520, 0x0320, 0x0000, 0x0000}, /* 's' */
	{0x0020, 0x0020, 0x03f8, 0x0620, 0x0420, 0x0420, 0x0000, 0x0000}, /* 't' */
	{0x0000, 0x03e0, 0x0600, 0x0400, 0x0600, 0x07e0, 0x0000, 0x0000}, /* 'u' */
	{0x0000, 0x00e0, 0x0380, 0x0400, 0x0780, 0x00e0, 0x0020, 0x0000}, /* 'v' */
	{0x00e0, 0x07c0, 0x0700, 0x00c0, 0x0780, 0x0780, 0x01e0, 0x0000}, /* 'w' */
	{0x0000, 0x0420, 0x03c0, 0x0180, 0x03c0, 0x0660, 0x0000, 0x0000}, /* 'x' */
	{0x2000, 0x20e0, 0x3380, 0x1e00, 0x0380, 0x00e0, 0x0020, 0x0000}, /* 'y' */
	{0x0000, 0x0420, 0x0620, 0x05a0, 0x0460, 0x0420, 0x0000, 0x0000}, /* 'z' */
	{0x0000, 0x0080, 0x01c0, 0x3f7c, 0x2004, 0x2004, 0x0000, 0x0000}, /* '{' */
	{0x0000, 0x0000, 0x0000, 0x3ffe, 0x0000, 0x0000, 0x0000, 0x0000}, /* '|' */
	{0x0000, 0x2004, 0x2004, 0x3f7c, 0x01c0, 0x0080, 0x0000, 0x0000}, /* '}' */
	{0x0100, 0x01c0, 0x0040, 0x0080, 0x0100, 0x0180, 0x00c0, 0x0000}, /* '~' */
};
static char mpss_notes[MPSS_NOTES][72];
static void mpss_note_smem(const char *line);
static unsigned mpss_notes_next;
static vm_offset_t mpss_fb_base;
static unsigned mpss_fb_row;
static unsigned mpss_fb_width;
static unsigned mpss_fb_height;

static uint32_t *
mpss_fb(void)
{
	vm_size_t bytes;

	if (mpss_fb_base != 0) {
		return (uint32_t *)mpss_fb_base;
	}
	if (PE_state.video.v_baseAddr == 0 || PE_state.video.v_rowBytes == 0 || PE_state.video.v_height == 0) {
		return NULL;
	}
	mpss_fb_row = (unsigned)PE_state.video.v_rowBytes;
	mpss_fb_width = (unsigned)PE_state.video.v_width;
	mpss_fb_height = (unsigned)PE_state.video.v_height;
	bytes = (vm_size_t)mpss_fb_row * mpss_fb_height;
	mpss_fb_base = ml_io_map_unmappable(PE_state.video.v_baseAddr, bytes, VM_WIMG_WCOMB);
	if (mpss_fb_base == 0) {
		return NULL;
	}
	return (uint32_t *)mpss_fb_base;
}

static void
mpss_clear(int x, int y, int width, int height)
{
	uint32_t *pixels = mpss_fb();

	if (pixels == NULL) {
		return;
	}
	for (int row = 0; row < height; row++) {
		int py = y + row;
		if (py < 0 || (unsigned)py >= mpss_fb_height) {
			continue;
		}
		for (int col = 0; col < width; col++) {
			int px = x + col;
			if (px < 0 || (unsigned)px >= mpss_fb_width) {
				continue;
			}
			pixels[py * (mpss_fb_row / 4) + px] = 0;
		}
	}
}

static void
mpss_text(int x, int y, int scale, const char *text)
{
	uint32_t *pixels = mpss_fb();

	if (pixels == NULL) {
		return;
	}
	for (int n = 0; text[n] != 0; n++) {
		int glyph = (unsigned char)text[n] - 32;
		if (glyph < 0 || glyph >= 95) {
			glyph = 0;
		}
		for (int gx = 0; gx < 8; gx++) {
			uint16_t bits = mpss_font[glyph][gx];
			for (int gy = 0; gy < 16; gy++) {
				if ((bits & (1u << gy)) == 0) {
					continue;
				}
				for (int sy = 0; sy < scale; sy++) {
					for (int sx = 0; sx < scale; sx++) {
						int px = x + (n * 8 + gx) * scale + sx;
						int py = y + gy * scale + sy;
						if (px < 0 || py < 0 || (unsigned)px >= mpss_fb_width || (unsigned)py >= mpss_fb_height) {
							continue;
						}
						pixels[py * (mpss_fb_row / 4) + px] = 0xffffffffu;
					}
				}
			}
		}
	}
}

/* One line, kept in a ring of six and all six drawn again: a photograph of the screen then holds
 * the last six things the modem asked us and what we answered. */
static void
mpss_note(const char *fmt, ...)
{
	char line[72];
	va_list args;

	va_start(args, fmt);
	vsnprintf(line, sizeof(line), fmt, args);
	va_end(args);
	uint32_t draw = 0;

	if (!PE_parse_boot_argn("modem_draw_text", &draw, sizeof(draw)) || draw == 0) {
		return;
	}
	strlcpy(mpss_notes[mpss_notes_next], line, sizeof(mpss_notes[0]));
	mpss_notes_next = (mpss_notes_next + 1) % MPSS_NOTES;
	mpss_note_smem(line);
	mpss_clear(16, 190, 1100, MPSS_NOTES * 40 + 16);
	for (unsigned n = 0; n < MPSS_NOTES; n++) {
		mpss_text(16, 190 + (int)n * 40, 2, mpss_notes[n]);
	}
}


/* The same words, to the flash, before the answer goes out: the modem can reset the platform, and by
 * the next boot the memory (the screen, the log, the shared memory) is Android's again. */
extern int hakios_ufs_checkpoint(const void *data, uint64_t len);

static char mpss_ckpt_block[4096];          /* the words as they will be written */
static volatile uint32_t mpss_ckpt_seq;     /* bumped here, written by mpss_ckpt_thread() */
static volatile uint32_t mpss_ckpt_done;    /* what the thread has written */
static volatile bool mpss_ckpt_on;
static bool mpss_ckpt_started;

/* The write itself, on a thread of its own: the modem's answer must not wait for the flash (a round trip
 * to the loader in front of every reply made its watchdog fire and took the platform down by itself). */
static void
mpss_ckpt_thread(__unused void *parameter, __unused wait_result_t result)
{
	while (mpss_ckpt_on) {
		uint32_t seq = mpss_ckpt_seq;

		if (seq != mpss_ckpt_done) {
			(void)hakios_ufs_checkpoint(mpss_ckpt_block, sizeof(mpss_ckpt_block));
			mpss_ckpt_done = seq;
		}
		delay_for_interval(20, NSEC_PER_MSEC);
	}
	thread_terminate(current_thread());
}

static void
mpss_checkpoint(void)
{
	size_t at = 0;
	uint32_t draw = 0;

	if (!PE_parse_boot_argn("modem_checkpoint", &draw, sizeof(draw)) || draw == 0) {
		return;
	}
	if (!mpss_ckpt_started) {
		thread_t thread;

		mpss_ckpt_on = true;
		if (kernel_thread_start(mpss_ckpt_thread, NULL, &thread) == KERN_SUCCESS) {
			thread_deallocate(thread);
			mpss_ckpt_started = true;
		} else {
			mpss_ckpt_on = false;
			return;
		}
	}
	memset(mpss_ckpt_block, 0, sizeof(mpss_ckpt_block));
	at += snprintf(mpss_ckpt_block + at, sizeof(mpss_ckpt_block) - at, "HKCK %u notes\n", (unsigned)mpss_notes_next);
	for (unsigned n = 0; n < MPSS_NOTES && at < sizeof(mpss_ckpt_block) - 96; n++) {
		unsigned slot = (mpss_notes_next + n) % MPSS_NOTES;

		at += snprintf(mpss_ckpt_block + at, sizeof(mpss_ckpt_block) - at, "%s\n", mpss_notes[slot]);
	}
	mpss_ckpt_seq++;        /* (the thread writes it; this call never touches the storage) */
}

/* What the Wi-Fi's DSP and this one both use (hakios.wifi.c). */
extern lck_mtx_t hakios_aop_mailbox_lock;
extern lck_mtx_t hakios_smem_alloc_lock;
extern lck_mtx_t hakios_rsc_lock;            /* RPMh's sequencer, shared with the other DSP's driver */

static LCK_GRP_DECLARE(mpss_lock_group, "hakios-mpss");

/* the modem's file systems, served from here (rmtfs, below) */
static bool rmtfs_buffer_make(void);
static bool ipa_firmware_load(void);
static void ipa_firmware_stop(void);
static bool ipa_loaded;                 /* the IPA's firmware runs (ipa_firmware_load()) */
static bool ipa_tables_deferred;
static uint32_t ipa_mem_offset;          /* where the IPA's local memory begins, as its register says */
static uint32_t ipa_shared_mem;
static bool rmtfs_share(bool in);
static bool rmtfs_start(void);
static void rmtfs_stop(void);

#define STEPS                   11
#define HAKIOS_SOC_BASE        0x00400000ul    /* where the loader says the phone's peripherals begin */
#define MARS_QBB_IPA_READY_WAIT_MS 120000u       /* whole_thread waits; link_thread keeps servicing QRTR and IPA QMI */

static uint32_t last_step, pause_ms = 2200, listen_seconds = 3;
static uint32_t step;                   /* the one being performed */
static uint32_t new_from;               /* the first of the steps that have not been seen to work: they wait */
static char last_write[96] = "nothing written";
static bool leaving;                    /* on the way back to the loader after a panic: no lock is taken, nothing sleeps */

/*
 * Every line goes to the log the loader reads from another core as well (as in hakios.wifi.c);
 * with modem=1 only the few that say how it went (tell()), the rest to the kernel's own log.
 */
extern void loader_log_putc(char c);

static LCK_MTX_DECLARE(say_lock, &mpss_lock_group);
static bool quiet;
/* modem_native=1 selects an exclusive owner.  It is deliberately incompatible
 * with the legacy automatic NAS/IMS path and with diagnostic step-only boots. */
static bool modem_native_bridge;
static volatile bool native_bridge_ready;
static bool native_bridge_started;
static unsigned native_bridge_polls, native_bridge_failures;
static unsigned native_bridge_report_slot = ~0u;
static uint64_t native_bridge_started_us;

static void
say_line(const char *line, bool aloud)
{
	if (leaving) {
		for (const char *c = line; *c != 0; c++) {
			loader_log_putc(*c);
		}
		return;
	}
	lck_mtx_lock(&say_lock);
	if (!quiet || aloud) {
		for (const char *c = line; *c != 0; c++) {
			loader_log_putc(*c);
		}
	}
	printf("%s", line);
	lck_mtx_unlock(&say_lock);
}

static int say(const char *format, ...) __printflike(1, 2);
static int tell(const char *format, ...) __printflike(1, 2);

static int
say(const char *format, ...)
{
	char line[400];
	va_list list;
	int length;

	va_start(list, format);
	length = vsnprintf(line, sizeof(line), format, list);
	va_end(list);
	say_line(line, false);
	return length;
}

static int
tell(const char *format, ...)
{
	char line[400];
	va_list list;
	int length;

	va_start(list, format);
	length = vsnprintf(line, sizeof(line), format, list);
	va_end(list);
	say_line(line, true);
	return length;
}
/* RAM-only shutdown diagnostic: whole line into the loader ring, no say_lock. */
static int stop_trace(const char *format, ...) __printflike(1, 2);
static int
stop_trace(const char *format, ...)
{
	char line[360];
	va_list list;
	int length;

	va_start(list, format);
	length = vsnprintf(line, sizeof(line), format, list);
	va_end(list);
	for (const char *c = line; *c != 0; c++) {
		loader_log_putc(*c);
	}
	return length;
}
#define printf say

static void
sleep_us(uint32_t us)
{
	delay_for_interval(us, NSEC_PER_USEC);
}

static void
sleep_ms(uint32_t ms)
{
	/* delay_for_interval() scales a 32-bit count: anything over about 2,147 ms overflows it and
	 * never returns, so the long sleeps are taken a second at a time. */
	while (ms > 1000) {
		delay_for_interval(1000, NSEC_PER_MSEC);
		ms -= 1000;
	}
	delay_for_interval(ms, NSEC_PER_MSEC);
}

static uint64_t
now_us(void)
{
	uint64_t nanoseconds;

	absolutetime_to_nanoseconds(mach_absolute_time(), &nanoseconds);
	return nanoseconds / 1000;
}

/* Until every write to memory so far has been carried out. */
static void
settle(void)
{
	__asm__ volatile ("dsb sy");
}

static bool
option(const char *name)
{
	uint32_t value = 0;

	return PE_parse_boot_argn(name, &value, sizeof(value)) && value != 0;
}

/* ---- register access (as in hakios.wifi.c) ------------------------------------------------------- */

static uint32_t __attribute__((noinline))
rd(vm_offset_t address)
{
	uint32_t value;

	__asm__ volatile ("ldr %w0, [%1]" : "=r" (value) : "r" (address) : "memory");
	return value;
}

static void __attribute__((noinline))
wr(vm_offset_t address, uint32_t value)
{
	__asm__ volatile ("str %w0, [%1]" : : "r" (value), "r" (address) : "memory");
}

struct block {
	const char *name;
	uint32_t phys, size;
	vm_offset_t base;
};

static void
need(struct block *b)
{
	if (b->base == 0) {
		b->base = ml_io_map_unmappable(b->phys, b->size, VM_WIMG_IO);

		/* ml_io_map hands back the physical address on this kernel, and a write through it is a data abort
		 * (that is what killed every run at ipa_memory_init). Say what came back, so a window that did not
		 * really map is visible instead of silent. */
		printf("mpss: %s: %#x + %#x maps to %#lx\n", b->name, b->phys, b->size, (unsigned long)b->base);
	}
}

/* Time for the loader to note what has just been said, where it is not yet known to be harmless. */
static void
hold(void)
{
	if (step >= new_from && pause_ms && !leaving) {
		sleep_ms(pause_ms);
	}
}

static void
announce(const char *what)
{
	printf("mpss: step %u: %s\n", step, what);
	if (option("modem_read_probe")) {
		printf("mpss: %u: about to hold %u ms (new_from %u)\n", step, pause_ms, new_from);
	}
	hold();
	if (option("modem_read_probe")) {
		printf("mpss: %u: held\n", step);
	}
}

static uint32_t
get(struct block *b, const char *name, uint32_t offset)
{
	uint32_t value;

	need(b);
	value = rd(b->base + offset);
	if (!option("modem_quiet_reads")) {
		printf("mpss: %u: %s %s (%#x) = %#x\n", step, b->name, name, b->phys + offset, value);
	}
	return value;
}

static void
put(struct block *b, const char *name, uint32_t offset, uint32_t value)
{
	need(b);
	if (!option("modem_quiet_reads")) {
		printf("mpss: %u: about to write %s %s at %#x: %#x\n", step, b->name, name, b->phys + offset, value);
	}
	snprintf(last_write, sizeof(last_write), "step %u wrote %#x to %s %s at %#x", step, value, b->name, name, b->phys + offset);
	wr(b->base + offset, value);
}

/* ---- the shared memory (hakios.wifi.c, step 1) --------------------------------------------------- */

#define SMEM_PHYS_DEFAULT       0x80900000u   /* dt: reg of /soc/qcom,smem */
static uint32_t smem_phys = SMEM_PHYS_DEFAULT;
#define SMEM_SIZE               0x00200000u
#define SMEM_US                 0
#define SMEM_MPSS               1               /* dt: qcom,remote-pid of qcom,smp2p-modem and qcom,glink/modem */
#define SMEM_GLOBAL             0xfffe
#define SMEM_CANARY             0xa5a5

struct smem_table_entry {
	uint32_t offset, size, flags;
	uint16_t host0, host1;
	uint32_t cacheline, reserved[7];
};
struct smem_table {
	uint8_t magic[4];
	uint32_t version, count, reserved[5];
};
struct smem_partition {
	uint8_t magic[4];
	uint16_t host0, host1;
	uint32_t size, free_uncached, free_cached, reserved[3];
};
struct smem_entry {
	uint16_t canary, item;
	uint32_t size;
	uint16_t padding_data, padding_header;
	uint32_t reserved;
};
struct smem_item {
	uint32_t item, offset, size;
};

/*
 * The DSP's items (dt: qcom,smem of qcom,smp2p-modem, <435 428>: the item the DSP writes first, then
 * ours -- the Wi-Fi's <617 616> are in the same order; taken the other way round, the DSP made
 * our item its own and never said "up" --, and qcom,smem-id of qcom,mss@4080000).
 */
#define ITEM_SMP2P_OURS         428
#define ITEM_SMP2P_THEIRS       435
#define ITEM_CRASH_REASON       421

static const volatile uint8_t *smem;

static bool
smem_peek(uint64_t offset, void *to, uint32_t size)
{
	if (smem == NULL) {
		smem = (const volatile uint8_t *)ml_io_map_unmappable(smem_phys, SMEM_SIZE, VM_WIMG_WCOMB);
		if (smem == NULL) {
			printf("mpss: the shared memory at %#x could not be mapped (%u bytes); nothing can be read\n",
			    smem_phys, SMEM_SIZE);
			tell("mpss-diag: smem_peek map failed: phys=%#x size=%u request=%u\n",
			    smem_phys, SMEM_SIZE, size);
			return false;
		}
		printf("mpss: the shared memory is at %p, %u bytes for %#x\n", (const void *)smem, SMEM_SIZE, smem_phys);
	}
	if ((uint64_t)offset + (uint64_t)size > (uint64_t)SMEM_SIZE) {
		return false;
	}
	for (uint32_t i = 0; i < size; i++) {
		((uint8_t *)to)[i] = smem[offset + i];
	}
	return true;
}

static void
smem_poke(uint32_t offset, uint32_t value)
{
	if (smem == NULL || offset > SMEM_SIZE - sizeof(value)) {
		return;
	}
	wr((vm_offset_t)smem + offset, value);
}

static uint32_t
smem_word(uint32_t offset)
{
	if (smem == NULL || offset > SMEM_SIZE - sizeof(uint32_t)) {
		return 0;
	}
	return rd((vm_offset_t)smem + offset);
}

static uint32_t
smem_partition(uint16_t one, uint16_t other, uint32_t *cacheline, uint32_t *size)
{
	struct smem_table table;
	struct smem_table_entry entry;
	struct smem_partition header;

	if (!smem_peek(SMEM_SIZE - 0x1000, &table, sizeof(table))) {
		tell("mpss-diag: TOC unreadable at offset %#x, %u bytes; phys=%#x\n", SMEM_SIZE - 0x1000,
		    (unsigned)sizeof(table), smem_phys);
		return 0;
	}
	if (memcmp(table.magic, "$TOC", 4) != 0 || table.version != 1 || table.count > 64) {
		tell("mpss-diag: TOC header rejected: magic=%02x %02x %02x %02x version=%u count=%u\n",
		    (unsigned char)table.magic[0], (unsigned char)table.magic[1], (unsigned char)table.magic[2],
		    (unsigned char)table.magic[3], table.version, table.count);
		return 0;
	}
	tell("mpss-diag: TOC header accepted: version=%u count=%u\n", table.version, table.count);
	for (uint32_t i = 0; i < table.count; i++) {
		if (!smem_peek(SMEM_SIZE - 0x1000 + sizeof(table) + i * sizeof(entry), &entry, sizeof(entry)) || entry.offset == 0 ||
		    entry.size == 0) {
			continue;
		}
		if (!((entry.host0 == one && entry.host1 == other) || (entry.host0 == other && entry.host1 == one))) {
			continue;
		}
		tell("mpss-diag: matching TOC entry=%u host0=%u host1=%u offset=%#x size=%#x cacheline=%u\n",
		    i, entry.host0, entry.host1, entry.offset, entry.size, entry.cacheline);
		if ((uint64_t)entry.offset + entry.size > SMEM_SIZE - 0x1000) {
			tell("mpss-diag: partition rejected: entry extends past TOC\n");
			return 0;
		}
		if (!smem_peek(entry.offset, &header, sizeof(header))) {
			tell("mpss-diag: partition header unreadable at offset %#x\n", entry.offset);
			return 0;
		}
		if (memcmp(header.magic, "$PRT", 4) != 0 || header.size != entry.size) {
			tell("mpss-diag: partition header rejected: magic=%02x %02x %02x %02x size=%#x expected=%#x\n",
			    (unsigned char)header.magic[0], (unsigned char)header.magic[1], (unsigned char)header.magic[2],
			    (unsigned char)header.magic[3], header.size, entry.size);
			return 0;
		}
		tell("mpss-diag: partition header accepted: size=%#x\n", header.size);
		*cacheline = entry.cacheline;
		*size = entry.size;
		return entry.offset;
	}
	return 0;
}

static unsigned
smem_items(uint32_t partition, uint32_t cacheline, struct smem_item *found, unsigned max)
{
	struct smem_partition header;
	struct smem_entry entry;
	uint32_t at, step_back;
	unsigned count = 0;

	if (partition == 0 || !smem_peek(partition, &header, sizeof(header)) || header.free_uncached > header.size ||
	    header.free_cached > header.size) {
		return 0;
	}
	for (at = sizeof(header); at + sizeof(entry) <= header.free_uncached;) {
		if (!smem_peek(partition + at, &entry, sizeof(entry)) || entry.canary != SMEM_CANARY || entry.size > header.size) {
			break;
		}
		if (count < max) {
			found[count].item = entry.item;
			found[count].offset = partition + at + sizeof(entry) + entry.padding_header;
			found[count].size = entry.size - entry.padding_data;
		}
		count++;
		at += sizeof(entry) + entry.padding_header + entry.size;
	}
	if (cacheline == 0 || (cacheline & (cacheline - 1))) {
		return count;
	}
	step_back = ((uint32_t)sizeof(entry) + cacheline - 1) & ~(cacheline - 1);
	for (at = header.size - step_back; at > header.free_cached && at < header.size;) {
		if (!smem_peek(partition + at, &entry, sizeof(entry)) || entry.canary != SMEM_CANARY || entry.size > at) {
			break;
		}
		if (count < max) {
			found[count].item = entry.item;
			found[count].offset = partition + at - entry.size;
			found[count].size = entry.size - entry.padding_data;
		}
		count++;
		if (entry.size + step_back > at) {
			break;
		}
		at -= entry.size + step_back;
	}
	return count;
}

/* An item the DSP and we share: in the partition of the two, or else in the global one. Where it is; 0: nowhere. */
static uint32_t
smem_item(uint32_t item, uint32_t *size)
{
	static struct smem_item found[256];
	static const uint16_t hosts[2][2] = { { SMEM_US, SMEM_MPSS }, { SMEM_GLOBAL, SMEM_GLOBAL } };

	for (unsigned h = 0; h < 2; h++) {
		uint32_t cacheline = 0, partition_size = 0;
		uint32_t partition = smem_partition(hosts[h][0], hosts[h][1], &cacheline, &partition_size);
		unsigned count = smem_items(partition, cacheline, found, 256);

		for (unsigned i = 0; i < count && i < 256; i++) {
			if (found[i].item == item) {
				*size = found[i].size;
				return found[i].offset;
			}
		}
	}
	return 0;
}


/* The same lines, in the shared memory: a private item of ours in the partition we share with the
 * modem. The machine may reset before anything is read, and the shared memory keeps what is in it;
 * the loader's "hakios crash" reads this item back (u-boot/cmd/hakios.c). */
static bool our_item_make(uint32_t partition, uint32_t item, uint32_t bytes);

#define MPSS_NOTE_ITEM	0x7f01u
#define MPSS_NOTE_BYTES	512u
#define MPSS_NOTE_MAGIC	0x484e4f54u	/* "HNOT" */

static uint32_t mpss_note_at;
static bool mpss_note_tried;
static bool mpss_note_failed;

static bool
mpss_note_item(void)
{
	uint32_t partition, cacheline = 0, size = 0;

	if (mpss_note_at != 0) {
		return true;
	}
	if (mpss_note_tried) {
		return false;
	}
	mpss_note_tried = true;
	partition = smem_partition(SMEM_US, SMEM_MPSS, &cacheline, &size);
	if (partition == 0) {
		return false;
	}
	if (smem_item(MPSS_NOTE_ITEM, &size) == 0 && !our_item_make(partition, MPSS_NOTE_ITEM, MPSS_NOTE_BYTES)) {
		return false;
	}
	mpss_note_at = smem_item(MPSS_NOTE_ITEM, &size);
	return mpss_note_at != 0;
}

/* A fixed place both sides know: the two kilobytes before the shared memory's table of contents.
 * Nothing walks the partitions to find it, so a wrong guess about the layout cannot hide it. */
#define MPSS_NOTE_FIXED	(SMEM_SIZE - 0x2000u)
#define MPSS_NOTE_SPARE	0xfa000000u	/* the loader's own hole: Android does not own it */

static void
mpss_note_smem(const char *line)
{
	static uint32_t written;
	uint32_t ring[MPSS_NOTES * 18];
	uint32_t size = 0;

	if (!mpss_note_item() && !mpss_note_failed) {
		mpss_note_failed = true;
		tell("mpss: rmtfs: no shared-memory item for the notes: the fixed place and the screen only\n");
	}
	if (mpss_note_at != 0) {
		smem_poke(mpss_note_at + 0, MPSS_NOTE_MAGIC);
		smem_poke(mpss_note_at + 4, written + 1);
		smem_poke(mpss_note_at + 8, mpss_notes_next);
	}
	for (unsigned n = 0; n < MPSS_NOTES; n++) {
		for (unsigned w = 0; w < 18; w++) {
			uint32_t word = 0;

			memcpy(&word, &mpss_notes[n][w * 4], 4);
			ring[n * 18 + w] = word;
		}
	}
	for (uint32_t i = 0; i < sizeof(ring) / sizeof(ring[0]); i++) {
		if (mpss_note_at != 0) {
			smem_poke(mpss_note_at + 16 + i * 4, ring[i]);
		}
		smem_poke(MPSS_NOTE_FIXED + 16 + i * 4, ring[i]);
	}
	smem_poke(MPSS_NOTE_FIXED + 0, MPSS_NOTE_MAGIC);
	smem_poke(MPSS_NOTE_FIXED + 4, written + 1);
	smem_poke(MPSS_NOTE_FIXED + 8, mpss_notes_next);
	/* and in the loader's hole, which outlives this kernel even when the modem takes the phone down */
	{
		static vm_offset_t spare;

		if (spare == 0) {
			spare = ml_io_map_unmappable(MPSS_NOTE_SPARE, 0x2000, VM_WIMG_WCOMB);
		}
		if (spare != 0) {
			for (uint32_t i = 0; i < sizeof(ring) / sizeof(ring[0]); i++) {
				wr(spare + 16 + i * 4, ring[i]);
			}
			wr(spare + 0, MPSS_NOTE_MAGIC);
			wr(spare + 4, written + 1);
			wr(spare + 8, mpss_notes_next);
		}
	}
	settle();
	written++;
	(void)size;
}

static void
show_partition(void)
{
	static struct smem_item found[256];
	struct smem_partition header;
	uint32_t cacheline = 0, size = 0, partition = smem_partition(SMEM_US, SMEM_MPSS, &cacheline, &size);
	unsigned count;
	char line[320];

	if (partition == 0 || !smem_peek(partition, &header, sizeof(header))) {
		printf("mpss: %u: there is no partition for us and the modem (0 and 1)\n", step);
		return;
	}
	count = smem_items(partition, cacheline, found, 256);
	printf("mpss: %u: the partition for us and the modem (0 and 1): at %#lx, %#x bytes, of which %#x free; %u items\n", step,
	    smem_phys + partition, size, header.free_cached - header.free_uncached, count);
	for (unsigned i = 0; i < count && i < 256;) {
		int at = 0;

		for (unsigned n = 0; n < 12 && i < count && i < 256; n++, i++) {
			at += snprintf(line + at, sizeof(line) - (size_t)at, " %u (%u)", found[i].item, found[i].size);
		}
		printf("mpss: %u:   items (bytes):%s\n", step, line);
	}
}

/* ---- SMP2P ---------------------------------------------------------------------------------------- */

struct smp2p {
	uint32_t magic;
	uint32_t version;
	uint16_t local, remote, total, valid;
	uint32_t flags;
	struct {
		char name[16];
		uint32_t value;
	} entry[16];
};
#define SMP2P_MAGIC             0x504d5324
#define SMP2P_VERSION           1
#define SMP2P_RESTART_ACKS      1u
#define SMP2P_RESTART_DONE      (1u << 0)
#define SMP2P_RESTART_ACK       (1u << 1)
#define SMP2P_AT_VERSION        4
#define SMP2P_AT_PROCESSORS     8
#define SMP2P_AT_COUNTS         12
#define SMP2P_AT_FLAGS          16
#define SMP2P_AT_NAME(i)        (20 + 20 * (i))
#define SMP2P_AT_VALUE(i)       (36 + 20 * (i))

/* The bits of the DSP's entry "slave-kernel" (dt: the interrupts of qcom,lpass@3700000). */
#define DSP_FATAL               (1u << 0)
#define DSP_READY               (1u << 1)
#define DSP_HANDOVER            (1u << 2)
#define DSP_STOP_ACK            (1u << 3)
#define DSP_SHUTDOWN_ACK        (1u << 7)

/* Our entry (dt: the child "master-kernel" of qcom,smp2p-adsp; "qcom,force-stop" of qcom,lpass@3700000). */
#define OUR_ENTRY_STOP          "master-kernel"
#define DSP_STOP                (1u << 0)

static bool
dsp_words(struct smp2p *words)
{
	static uint32_t at;
	uint32_t size = 0;

	if (at == 0) {
		at = smem_item(ITEM_SMP2P_THEIRS, &size);
		if (at == 0 || size < sizeof(*words)) {
			printf("mpss: %u: the modem's words: item %u is not there (at %u, %u bytes)\n",
			    step, ITEM_SMP2P_THEIRS, at, size);
			at = 0;
			return false;
		}
		printf("mpss: %u: the modem's words: item %u at %#x, %u bytes\n", step, ITEM_SMP2P_THEIRS, at, size);
	}
	if (!smem_peek(at, words, sizeof(*words))) {
		printf("mpss: %u: the modem's words: the peek at %#x is out of the shared memory\n", step, at);
		at = 0;
		return false;
	}
	if (words->magic != SMP2P_MAGIC) {
		printf("mpss: %u: the modem's words: at %#x there is %#x, not the words' magic\n", step, at, words->magic);
		at = 0;
		return false;
	}
	return true;
}

static int
smp2p_entry(const struct smp2p *words, const char *name)
{
	for (unsigned i = 0; i < words->valid && i < 16; i++) {
		if (strncmp(words->entry[i].name, name, sizeof(words->entry[i].name)) == 0) {
			return (int)i;
		}
	}
	return -1;
}

static uint32_t
dsp_state(const struct smp2p *words)
{
	int entry = smp2p_entry(words, "slave-kernel");

	return entry < 0 ? 0 : words->entry[entry].value;
}

static void
show_words(const char *prefix, const struct smp2p *words)
{
	char line[320];
	int at = 0;

	line[0] = 0;
	for (unsigned i = 0; i < words->valid && i < 16 && at < (int)sizeof(line) - 40; i++) {
		at += snprintf(line + at, sizeof(line) - (size_t)at, " %.16s = %#x;", words->entry[i].name, words->entry[i].value);
	}
	printf("mpss: %u: %s: SMP2P version %u, features %#x, from processor %u to %u, flags %#x, %u of %u entries:%s\n", step, prefix,
	    words->version & 0xff, words->version >> 8, words->local, words->remote, words->flags, words->valid, words->total, line);
}

static void
show_crash_reason(void)
{
	char text[257];
	uint32_t size = 0, at = smem_item(ITEM_CRASH_REASON, &size);

	if (at == 0 || size == 0) {
		printf("mpss: %u: item %u, the DSP's last words: not there\n", step, ITEM_CRASH_REASON);
		return;
	}
	bzero(text, sizeof(text));
	smem_peek(at, text, size < sizeof(text) - 1 ? size : sizeof(text) - 1);
	if (text[0] == 0) {
		printf("mpss: %u: item %u, the DSP's last words (%u bytes): none\n", step, ITEM_CRASH_REASON, size);
	} else {
		printf("mpss: %u: THE MODEM'S LAST WORDS (item %u, %u bytes): \"%s\"\n", step, ITEM_CRASH_REASON, size, text);
	}
}

/* ---- the doorbells, and the mailbox to the always-on processor (hakios.wifi.c, steps 2 and 7) ------ */

#define QMP_MAGIC               0x00
#define QMP_MAGIC_VALUE         0x4d41494c
#define QMP_VERSION             0x04
#define QMP_THEIR_LINK          0x0c
#define QMP_THEIR_LINK_ACK      0x10
#define QMP_THEIR_CHANNEL       0x14
#define QMP_THEIR_CHANNEL_ACK   0x18
#define QMP_OUR_LINK            0x24
#define QMP_OUR_LINK_ACK        0x28
#define QMP_OUR_CHANNEL         0x2c
#define QMP_OUR_CHANNEL_ACK     0x30
#define QMP_OUR_BOX_SIZE        0x34
#define QMP_OUR_BOX             0x38
#define QMP_UP                  0x0000ffffu
#define QMP_DOWN                0xffff0000u
#define QMP_MESSAGE             64

static struct block aoss = { "mailbox", 0x0c300000, 0x400 };

#define IPCC_SEND               0x0c
#define IPCC_RECEIVED           0x10
#define IPCC_ENABLE             0x14
#define IPCC_DISABLE            0x18
#define IPCC_CLEAR              0x1c
#define IPCC_NOBODY             0xffffffffu
#define IPCC_AOP                0u
#define IPCC_MPSS              2u              /* dt: mboxes of qcom,smp2p-modem and qcom,glink/modem */
#define IPCC_GLINK              0u
#define IPCC_SMP2P              2u

static struct block ipcc = { "ipcc", 0x00408000, 0x1000 };

static struct {
	uint32_t glink, smp2p, said;
	uint64_t since;
} doorbell;

/*
 * The modem's rings, counted and cleared. Another's ring (the Wi-Fi DSP's, the always-on
 * processor's) is left for whoever listens for it: IPCC names the same one until it is cleared,
 * so the look ends there.
 */
static void
doorbells(void)
{
	for (unsigned i = 0; i < 8; i++) {
		uint32_t who = rd(ipcc.base + IPCC_RECEIVED);

		if (who == IPCC_NOBODY || who >> 16 != IPCC_MPSS) {
			return;
		}
		wr(ipcc.base + IPCC_CLEAR, who);
		doorbell.glink += (who & 0xffff) == IPCC_GLINK;
		doorbell.smp2p += (who & 0xffff) == IPCC_SMP2P;
		if (doorbell.said < 24) {
			uint64_t now = now_us() - doorbell.since;

			doorbell.said++;
			printf("mpss: doorbell: +%llu.%03llu ms: signal %u of the modem; heard and cleared\n", now / 1000, now % 1000,
			    who & 0xffff);
		}
	}
}

static uint32_t our_box;                /* where in the message memory our mailbox is; 0: not open */

static bool
mailbox_wait(uint32_t offset, uint32_t value, uint32_t ms)
{
	for (uint32_t i = 0; i < ms * 10; i++) {
		if (rd(aoss.base + offset) == value) {
			return true;
		}
		sleep_us(100);
	}
	return rd(aoss.base + offset) == value;
}

static void
ring_aop(void)
{
	wr(ipcc.base + IPCC_SEND, IPCC_AOP << 16 | 0);
}

/* Linux's qmp_open(), as hakios.wifi.c does it; what is done already is found done. Under the mailbox's lock. */
static bool
mailbox_open(void)
{
	uint32_t box, size;

	need(&aoss);
	need(&ipcc);
	if (get(&aoss, "magic", QMP_MAGIC) != QMP_MAGIC_VALUE || get(&aoss, "version", QMP_VERSION) != 1) {
		printf("mpss: %u: not a mailbox this knows\n", step);
		return false;
	}
	box = get(&aoss, "our mailbox", QMP_OUR_BOX);
	size = get(&aoss, "our mailbox's size", QMP_OUR_BOX_SIZE);
	if (size < QMP_MESSAGE + 4 || box < 0x3c || box + size > aoss.size || (box & 3)) {
		printf("mpss: %u: our mailbox is not where a message fits\n", step);
		return false;
	}
	if (rd(aoss.base + QMP_OUR_LINK) == QMP_UP && rd(aoss.base + QMP_OUR_LINK_ACK) == QMP_UP &&
	    rd(aoss.base + QMP_OUR_CHANNEL) == QMP_UP && rd(aoss.base + QMP_THEIR_CHANNEL) == QMP_UP &&
	    rd(aoss.base + QMP_OUR_CHANNEL_ACK) == QMP_UP) {
		printf("mpss: %u: the mailbox is open already (the Wi-Fi's start, or a kernel before this one, opened it)\n", step);
		our_box = box;
		return true;
	}
	put(&aoss, "their link, seen by us", QMP_THEIR_LINK_ACK, rd(aoss.base + QMP_THEIR_LINK));
	put(&aoss, "our link", QMP_OUR_LINK, QMP_UP);
	ring_aop();
	if (!mailbox_wait(QMP_OUR_LINK_ACK, QMP_UP, 1000)) {
		printf("mpss: %u: THE ALWAYS-ON PROCESSOR DOES NOT ACKNOWLEDGE OUR LINK within a second; taken down again\n", step);
		put(&aoss, "our link", QMP_OUR_LINK, QMP_DOWN);
		ring_aop();
		return false;
	}
	put(&aoss, "our channel", QMP_OUR_CHANNEL, QMP_UP);
	ring_aop();
	if (!mailbox_wait(QMP_THEIR_CHANNEL, QMP_UP, 1000)) {
		printf("mpss: %u: THE ALWAYS-ON PROCESSOR DOES NOT OPEN ITS CHANNEL within a second; ours is taken down again\n", step);
		put(&aoss, "our channel", QMP_OUR_CHANNEL, QMP_DOWN);
		put(&aoss, "our link", QMP_OUR_LINK, QMP_DOWN);
		ring_aop();
		return false;
	}
	put(&aoss, "their channel, seen by us", QMP_THEIR_CHANNEL_ACK, QMP_UP);
	ring_aop();
	if (!mailbox_wait(QMP_OUR_CHANNEL_ACK, QMP_UP, 1000)) {
		printf("mpss: %u: THE ALWAYS-ON PROCESSOR DOES NOT ACKNOWLEDGE OUR CHANNEL within a second; taken down again\n", step);
		put(&aoss, "our channel", QMP_OUR_CHANNEL, QMP_DOWN);
		put(&aoss, "our link", QMP_OUR_LINK, QMP_DOWN);
		ring_aop();
		return false;
	}
	printf("mpss: %u: THE MAILBOX TO THE ALWAYS-ON PROCESSOR IS OPEN\n", step);
	our_box = box;
	return true;
}

/* A message to the always-on processor (Linux's qmp_send()), under the lock the Wi-Fi's start takes too. */
static bool
mailbox_send(const char *text)
{
	uint32_t words[QMP_MESSAGE / 4] = { 0 };
	bool sent = false;

	if (!leaving) {
		lck_mtx_lock(&hakios_aop_mailbox_lock);
	}
	if (our_box == 0 && (leaving || !mailbox_open())) {
		goto out;
	}
	strlcpy((char *)words, text, sizeof(words));
	printf("mpss: %u: about to tell the always-on processor \"%s\"\n", step, text);
	snprintf(last_write, sizeof(last_write), "step %u sent the always-on processor a message", step);
	if (rd(aoss.base + our_box) != 0) {
		printf("mpss: %u: our mailbox still holds a message of %u bytes: not sent\n", step, rd(aoss.base + our_box));
		goto out;
	}
	for (unsigned i = 0; i < QMP_MESSAGE / 4; i++) {
		wr(aoss.base + our_box + 4 + 4 * i, words[i]);
	}
	wr(aoss.base + our_box, QMP_MESSAGE);
	(void)rd(aoss.base + our_box);
	ring_aop();
	if (!mailbox_wait(our_box, 0, 1000)) {
		printf("mpss: %u: THE ALWAYS-ON PROCESSOR DOES NOT TAKE THE MESSAGE within a second; it is taken back\n", step);
		wr(aoss.base + our_box, 0);
		goto out;
	}
	printf("mpss: %u: the always-on processor has taken it\n", step);
	sent = true;
out:
	if (!leaving) {
		lck_mtx_unlock(&hakios_aop_mailbox_lock);
	}
	return sent;
}

/* ---- RPMh: the DSP's two rails, asked for while it boots ------------------------------------------------ */

/*
 * The modem's logic and memories run from LPASS's own rails, LCX and LMX (dt: vdd_cx and
 * vdd_mx of qcom,lpass@3700000 are PM7325 L5 and L4 "level" regulators, RPMh resources cx.lvl and
 * mss.lvl), which the boot loader leaves at retention (16). Linux and Android ask for level 384
 * while the DSP boots, until it says it has asked for its own (bit 2, "proxy-unvote"); without it
 * the DSP rang once and left "SFR Init: wdog or kernel error suspected." in its last words.
 *
 * A request goes to RPMh through the application processor's sequencer (dt: rsc@18200000, DRV 2,
 * qcom,tcs-offset 0xd00, qcom,tcs-config: TCSs 0 and 1 are for requests made at once), as Linux's
 * rpmh-rsc.c writes one: the command's message id, address and value into a TCS that is idle, the
 * command enabled and marked to be waited for, the TCS put in "active" mode and triggered, and its
 * bit in the status of completions looked for. A rail asked for by level is asked by position in
 * the list of its levels that the boot loader's command database keeps (cmd-db.c), the first
 * position at or above the level wanted.
 */
#define CMD_DB_PHYS_DEFAULT     0x80860000u   /* dt: reg of /reserved-memory/cmd_db */
static uint32_t cmd_db_phys = CMD_DB_PHYS_DEFAULT;
#define CMD_DB_SIZE             0x20000UL

struct cmd_db_slave {
	uint16_t id, header_offset, data_offset, count, version, reserved[3];
};
struct cmd_db_header {
	uint32_t version;
	uint8_t magic[4];
	struct cmd_db_slave slave[8];
	uint32_t checksum, reserved;
	uint8_t data[];
};
struct cmd_db_entry {
	char id[8];
	uint32_t priority[2];
	uint32_t address;
	uint16_t length, offset;
};

static const struct cmd_db_header *cmd_db;

static struct block rsc = { "rsc", 0x18220000, 0x10000 };
#define RSC_TCS_BASE            0xd00
#define RSC_IRQ_STATUS          (RSC_TCS_BASE + 0x04)   /* a bit per TCS: done */
#define RSC_IRQ_CLEAR           (RSC_TCS_BASE + 0x08)
#define RSC_TCS(n)              (RSC_TCS_BASE + 672 * (n))
#define TCS_WAIT_FOR_DONE       0x10
#define TCS_CONTROL             0x14
#define TCS_STATUS              0x18                    /* not zero: idle */
#define TCS_ENABLED             0x1c
#define TCS_COMMAND(c)          (0x30 + 20 * (c))       /* message id, address, value, status */
#define TCS_ACTIVE_MODE         (1u << 16)
#define TCS_TRIGGER             (1u << 24)
#define MSGID_WRITE_WAITED      (8u | 1u << 8 | 1u << 16)       /* four bytes, an answer wanted, a write */
#define RPMH_TCS                0                       /* the first of the two for requests made at once */

/* The level position RPMh takes for that rail and level; -1: not found. */
/* modem_dbdump=1: print every name the command database holds, eight to a line, and in full every name that
 * begins with "IP" (the IPA's clock is one of those, and which one it is has not been found by guessing). */
static void
cmd_db_dump(void)
{
	char line[160];
	unsigned total = 0;

	if (cmd_db == NULL) {
		cmd_db = (const struct cmd_db_header *)ml_io_map_unmappable(cmd_db_phys, CMD_DB_SIZE, VM_WIMG_WCOMB);
	}
	if (cmd_db->magic[0] != 0xdb || cmd_db->magic[1] != 0x30 || cmd_db->magic[2] != 0x03 || cmd_db->magic[3] != 0x0c) {
		printf("mpss: db: the command database is not there\n");
		return;
	}
	for (unsigned s = 0; s < 8; s++) {
		const struct cmd_db_slave *slave = &cmd_db->slave[s];
		const struct cmd_db_entry *entry = (const struct cmd_db_entry *)(cmd_db->data + slave->header_offset);
		int at = 0;

		if (slave->id == 0 || slave->count > 512) {
			continue;
		}
		printf("mpss: db: slave %u: %u entries, id %#x\n", s, slave->count, slave->id);
		for (unsigned i = 0; i < slave->count; i++) {
			const char *id = (const char *)entry[i].id;

			at += snprintf(line + at, sizeof(line) - (size_t)at, "%s%.8s", at ? "," : "", id);
			if (at > 120 || i + 1 == slave->count) {
				printf("mpss: db:   %s\n", line);
				at = 0;
				line[0] = 0;
			}
			if (id[0] == 'I' && id[1] == 'P') {
				const uint8_t *data = cmd_db->data + slave->data_offset + entry[i].offset;

				printf("mpss: db: IPA? %.8s at %#x, %u bytes of levels:", id, entry[i].address, entry[i].length);
				for (unsigned l = 0; l < entry[i].length / 2u && l < 16; l++) {
					printf(" %u", data[2 * l] | data[2 * l + 1] << 8);
				}
				printf("\n");
			}
			if (!memcmp(id, "IP0", 3) || !memcmp(id, "SN8", 3) || !memcmp(id, "SH0", 3) ||
			    !memcmp(id, "MC0", 3) || !memcmp(id, "ACV", 3) || !memcmp(id, "CN0", 3)) {
				const uint8_t *data = cmd_db->data + slave->data_offset + entry[i].offset;

				printf("mpss: db: %.8s at %#x, len %u, raw:", id, entry[i].address, entry[i].length);
				for (unsigned l = 0; l < entry[i].length && l < 32; l++) {
					printf(" %02x", data[l]);
				}
				printf("\n");
			}
			total++;
		}
	}
	printf("mpss: db: %u names in all\n", total);
}

static int
rail_position(const char *name, uint32_t level, uint32_t *address)
{
	char id[8] = { 0 };

	if (cmd_db == NULL) {
		cmd_db = (const struct cmd_db_header *)ml_io_map_unmappable(cmd_db_phys, CMD_DB_SIZE, VM_WIMG_WCOMB);
	}
	if (!(cmd_db->magic[0] == 0xdb && cmd_db->magic[1] == 0x30 && cmd_db->magic[2] == 0x03 && cmd_db->magic[3] == 0x0c)) {
		printf("mpss: %u: the boot loader's command database is not there\n", step);
		return -1;
	}
	strlcpy(id, name, sizeof(id));
	for (unsigned s = 0; s < 8; s++) {
		const struct cmd_db_slave *slave = &cmd_db->slave[s];
		const struct cmd_db_entry *entry = (const struct cmd_db_entry *)(cmd_db->data + slave->header_offset);

		if (slave->id == 0 || slave->count > 512) {
			continue;
		}
		for (unsigned i = 0; i < slave->count; i++) {
			const uint8_t *data;
			char levels[160];
			int at;

			if (memcmp(entry[i].id, id, sizeof(id)) != 0) {
				continue;
			}
			if ((unsigned)slave->data_offset + entry[i].offset + entry[i].length > CMD_DB_SIZE - 0x1000) {
				return -1;
			}
			data = cmd_db->data + slave->data_offset + entry[i].offset;
			at = snprintf(levels, sizeof(levels), "%s at %#x, levels:", name, entry[i].address);
			for (unsigned l = 0; l < entry[i].length / 2u && l < 16; l++) {
				unsigned value = data[2 * l] | data[2 * l + 1] << 8;

				if (l > 0 && value == 0) {
					break;
				}
				at += snprintf(levels + at, sizeof(levels) - (size_t)at, " %u", value);
			}
			printf("mpss: %u: RPMh has %s\n", step, levels);
			for (unsigned l = 0; l < entry[i].length / 2u && l < 16; l++) {
				if ((uint32_t)(data[2 * l] | data[2 * l + 1] << 8) >= level) {
					*address = entry[i].address;
					return (int)l;
				}
			}
			return -1;
		}
	}
	printf("mpss: %u: RPMh has no \"%s\"\n", step, name);
	return -1;
}

/* The two rails at that level (Linux's proxy request), or given back (level 0). True: RPMh has said done. */
static bool
rails(uint32_t level)
{
	static const char *const names[2] = { "cx.lvl", "mss.lvl" };
	uint32_t addresses[2] = { 0, 0 }, values[2] = { 0, 0 }, done = 0;
	uint64_t began;

	for (unsigned r = 0; r < 2; r++) {
		int position = level == 0 ? 0 : rail_position(names[r], level, &addresses[r]);

		if (level == 0) {
			rail_position(names[r], 0, &addresses[r]);
		}
		if (position < 0 || addresses[r] == 0) {
			printf("mpss: %u: no position for %s at level %u: the rails are not asked\n", step, names[r], level);
			return false;
		}
		values[r] = (uint32_t)position;
	}
	need(&rsc);
	lck_mtx_lock(&hakios_rsc_lock);
	/* (the boot loader leaves the trigger set after its last request, done: idle is what the status says) */
	if (rd(rsc.base + RSC_TCS(RPMH_TCS) + TCS_STATUS) == 0) {
		printf("mpss: %u: TCS %u of the sequencer is busy (status %#x, control %#x): the rails are not asked\n", step, RPMH_TCS,
		    rd(rsc.base + RSC_TCS(RPMH_TCS) + TCS_STATUS), rd(rsc.base + RSC_TCS(RPMH_TCS) + TCS_CONTROL));
		lck_mtx_unlock(&hakios_rsc_lock);
		return false;
	}
	printf("mpss: %u: about to ask RPMh, through TCS %u, for cx.lvl (%#x) = %u and mss.lvl (%#x) = %u (level %u%s)\n", step,
	    RPMH_TCS, addresses[0], values[0], addresses[1], values[1], level, level == 0 ? ": given back" : "");
	snprintf(last_write, sizeof(last_write), "step %u asked RPMh for the modem's rails at level %u", step, level);
	hold();
	wr(rsc.base + RSC_IRQ_CLEAR, 1u << RPMH_TCS);
	for (unsigned r = 0; r < 2; r++) {
		wr(rsc.base + RSC_TCS(RPMH_TCS) + TCS_COMMAND(r), MSGID_WRITE_WAITED);
		wr(rsc.base + RSC_TCS(RPMH_TCS) + TCS_COMMAND(r) + 4, addresses[r]);
		wr(rsc.base + RSC_TCS(RPMH_TCS) + TCS_COMMAND(r) + 8, values[r]);
	}
	wr(rsc.base + RSC_TCS(RPMH_TCS) + TCS_WAIT_FOR_DONE, 3);
	wr(rsc.base + RSC_TCS(RPMH_TCS) + TCS_ENABLED, 3);
	settle();
	wr(rsc.base + RSC_TCS(RPMH_TCS) + TCS_CONTROL, rd(rsc.base + RSC_TCS(RPMH_TCS) + TCS_CONTROL) & ~TCS_TRIGGER);
	wr(rsc.base + RSC_TCS(RPMH_TCS) + TCS_CONTROL, rd(rsc.base + RSC_TCS(RPMH_TCS) + TCS_CONTROL) | TCS_ACTIVE_MODE);
	wr(rsc.base + RSC_TCS(RPMH_TCS) + TCS_CONTROL, rd(rsc.base + RSC_TCS(RPMH_TCS) + TCS_CONTROL) | TCS_TRIGGER);
	began = now_us();
	while (now_us() - began < 100000) {
		done = rd(rsc.base + RSC_IRQ_STATUS) & (1u << RPMH_TCS);
		if (done) {
			break;
		}
		sleep_us(50);
	}
	printf("mpss: %u: RPMh %s after %llu us; the commands' status %#x %#x, the TCS's %#x\n", step, done ? "HAS DONE IT" :
	    "HAS NOT SAID DONE", now_us() - began, rd(rsc.base + RSC_TCS(RPMH_TCS) + TCS_COMMAND(0) + 12),
	    rd(rsc.base + RSC_TCS(RPMH_TCS) + TCS_COMMAND(1) + 12), rd(rsc.base + RSC_TCS(RPMH_TCS) + TCS_STATUS));
	wr(rsc.base + RSC_IRQ_CLEAR, 1u << RPMH_TCS);
	wr(rsc.base + RSC_TCS(RPMH_TCS) + TCS_CONTROL, rd(rsc.base + RSC_TCS(RPMH_TCS) + TCS_CONTROL) & ~(TCS_TRIGGER | TCS_ACTIVE_MODE));
	wr(rsc.base + RSC_TCS(RPMH_TCS) + TCS_ENABLED, 0);
	lck_mtx_unlock(&hakios_rsc_lock);
	return done != 0;
}


/*
 * One command to RPMh through the sequencer, as rails() sends its two: a resource's address from
 * the command database and the word for it. True: RPMh has said done. The IPA's clock is such a
 * resource, a "bus clock manager" named IP0 (Linux's clk-rpmh.c: BCM votes are a word of commit
 * (bit 30), valid (bit 29) and a vote of 14 bits).
 */
static bool
rpmh_command(const char *name, uint32_t value)
{
	uint32_t address = 0, done = 0;
	uint64_t began;

	if (rail_position(name, 0, &address) < 0 || address == 0) {
		printf("mpss: %u: RPMh has no \"%s\": nothing is asked\n", step, name);
		return false;
	}
	need(&rsc);
	lck_mtx_lock(&hakios_rsc_lock);
	if (rd(rsc.base + RSC_TCS(RPMH_TCS) + TCS_STATUS) == 0) {
		printf("mpss: %u: TCS %u of the sequencer is busy: \"%s\" is not asked\n", step, RPMH_TCS, name);
		lck_mtx_unlock(&hakios_rsc_lock);
		return false;
	}
	printf("mpss: %u: about to ask RPMh, through TCS %u, for %s (%#x) = %#x\n", step, RPMH_TCS, name, address, value);
	snprintf(last_write, sizeof(last_write), "step %u asked RPMh for %s = %#x", step, name, value);
	hold();
	wr(rsc.base + RSC_IRQ_CLEAR, 1u << RPMH_TCS);
	wr(rsc.base + RSC_TCS(RPMH_TCS) + TCS_COMMAND(0), MSGID_WRITE_WAITED);
	wr(rsc.base + RSC_TCS(RPMH_TCS) + TCS_COMMAND(0) + 4, address);
	wr(rsc.base + RSC_TCS(RPMH_TCS) + TCS_COMMAND(0) + 8, value);
	wr(rsc.base + RSC_TCS(RPMH_TCS) + TCS_WAIT_FOR_DONE, 1);
	wr(rsc.base + RSC_TCS(RPMH_TCS) + TCS_ENABLED, 1);
	settle();
	wr(rsc.base + RSC_TCS(RPMH_TCS) + TCS_CONTROL, rd(rsc.base + RSC_TCS(RPMH_TCS) + TCS_CONTROL) & ~TCS_TRIGGER);
	wr(rsc.base + RSC_TCS(RPMH_TCS) + TCS_CONTROL, rd(rsc.base + RSC_TCS(RPMH_TCS) + TCS_CONTROL) | TCS_ACTIVE_MODE);
	wr(rsc.base + RSC_TCS(RPMH_TCS) + TCS_CONTROL, rd(rsc.base + RSC_TCS(RPMH_TCS) + TCS_CONTROL) | TCS_TRIGGER);
	began = now_us();
	while (now_us() - began < 100000) {
		done = rd(rsc.base + RSC_IRQ_STATUS) & (1u << RPMH_TCS);
		if (done) {
			break;
		}
		sleep_us(50);
	}
	printf("mpss: %u: RPMh %s after %llu us for %s; the command's status %#x\n", step, done ? "HAS DONE IT" : "HAS NOT SAID DONE",
	    now_us() - began, name, rd(rsc.base + RSC_TCS(RPMH_TCS) + TCS_COMMAND(0) + 12));
	wr(rsc.base + RSC_IRQ_CLEAR, 1u << RPMH_TCS);
	wr(rsc.base + RSC_TCS(RPMH_TCS) + TCS_CONTROL, rd(rsc.base + RSC_TCS(RPMH_TCS) + TCS_CONTROL) & ~(TCS_TRIGGER | TCS_ACTIVE_MODE));
	wr(rsc.base + RSC_TCS(RPMH_TCS) + TCS_ENABLED, 0);
	lck_mtx_unlock(&hakios_rsc_lock);
	return done != 0;
}

/* Qualcomm TCS: bit 30 is BCM commit, bit 29 is valid, bits 13:0 are the vote. */
#define BCM_VOTE(on, vote)      (1u << 30 | (uint32_t)(on) << 29 | ((vote) & 0x3fffu))

/* The IPA's clock, on or off: the BCM "IP0" (dt of Linux: clocks = <&rpmhcc RPMH_IPA_CLK>). */
static bool
ipa_clock(bool on)
{
	uint32_t level = 1500;
	bool legacy = option("modem_ipa_legacy_vote");
	uint32_t command;

	/* The command database gives IP0 a level table (see modem_dbdump); vayu derived the vote from it
	 * instead of sending a fixed word. This knob is how the levels get tried. */
	if (PE_parse_boot_argn("modem_ipa_clk_level", &level, sizeof(level))) {
		printf("mpss: %u: the IPA's clock is voted at level %u (modem_ipa_clk_level)\n", step, level);
	}
	/* Android votes the interconnect before enabling the IPA clock. */
	if (!option("modem_ipa_bus_off")) {
		/* Android's observed IPA vote batch contains SH0 then SN8; it does not vote MC0. */
		static const char *const buses[] = { "SH0", "SN8" };
		static const uint32_t votes[] = { 0x605308ecu, 0x6046c46cu };

		for (unsigned b = 0; b < 2; b++) {
			uint32_t vote = legacy ? (1u << 31 | (uint32_t)on << 29 | (on ? 0x3fffu : 0u)) :
			    (on ? votes[b] : 0x40000000u);

			rpmh_command(buses[b], vote);
		}
	}
	command = legacy ? (1u << 30 | (uint32_t)on << 29 | (on ? 0x3fffu : 0u)) :
	    BCM_VOTE(on, on ? (level & 0x3fffu) : 0u);
	bool ok = rpmh_command("IP0", command);   /* one resource, as Linux's rpmh clock driver does */
	return ok;
}

/* ---- breadcrumbs that survive a reset ---------------------------------------------------------------- */

/*
 * When something resets the SoC in the middle of a run the payload's log goes with it: the loader's staged
 * log is gone and the next boot starts a new one, so a run that dies at, say, the IPA's authentication
 * leaves nothing behind to read. These few words go into the ramoops region the bootloader keeps for us
 * (b0000000, 4 MB of DDR that a warm reset does not clear); the next run prints them at step 1.
 */
#define BC_PHYS   0xb03ff000u                  /* (the last page of the ramoops region) */
#define BC_PHYS2  0x8e7ff000u                  /* (the last page of the IPA's firmware region, reserved) */
#define BC_MAGIC  0x62637264u                  /* "bcrd" */
#define BC_WORDS  256u

static void
bc_one(volatile uint32_t *page, int code)
{
	uint32_t count;

	if (page == NULL) {
		return;
	}
	if (page[0] != BC_MAGIC || page[1] >= BC_WORDS - 2) {
		page[0] = BC_MAGIC;
		page[1] = 0;
	}
	count = page[1];
	if (count < BC_WORDS - 2) {
		page[2 + count] = (uint32_t)code;
		count++;
		page[1] = count;
	}
	page[BC_WORDS - 1] = (uint32_t)(0xbcc00000u | (count & 0xfffu));
	for (vm_offset_t line = (vm_offset_t)page; line < (vm_offset_t)page + 0x1000; line += 64) {
		__asm__ volatile ("dc civac, %0" : : "r" (line));
	}
	settle();
}

static void
bc(int code)
{
	bc_one((volatile uint32_t *)ml_io_map_unmappable(BC_PHYS, 0x1000, VM_WIMG_IO), code);
	bc_one((volatile uint32_t *)ml_io_map_unmappable(BC_PHYS2, 0x1000, VM_WIMG_IO), code);
}

static void
bc_show_one(const char *where, uint32_t phys)
{
	volatile uint32_t *page = (volatile uint32_t *)ml_io_map_unmappable(phys, 0x1000, VM_WIMG_IO);
	uint32_t n;

	if (page == NULL) {
		printf("mpss: the breadcrumb page %s (%#x) does not map\n", where, phys);
		return;
	}
	if (page[0] != BC_MAGIC) {
		printf("mpss: no breadcrumbs survived at %s (%#x); its last word is %#x\n", where, phys, page[BC_WORDS - 1]);
		return;
	}
	n = page[1] < BC_WORDS - 2 ? page[1] : BC_WORDS - 2;
	printf("mpss: THE PREVIOUS RUN LEFT %u BREADCRUMBS at %s:", n, where);
	for (uint32_t i = 0; i < n; i++) {
		printf(" %u", page[2 + i]);
	}
	printf("\n");
	page[0] = 0;
}

static void
bc_show(void)
{
	bc_show_one("in the ramoops page", BC_PHYS);
	bc_show_one("in the IPA's region page", BC_PHYS2);
}

/* ---- step 1: the shared memory --------------------------------------------------------------------- */

static bool
step_survey(void)
{
	struct smp2p words;
	uint32_t size = 0;

	bc_show();
	bc(1);
	printf("mpss: the breadcrumb pages are %#x (last word %#x) and %#x (last word %#x)\n", BC_PHYS,
	    ((volatile uint32_t *)ml_io_map_unmappable(BC_PHYS, 0x1000, VM_WIMG_IO))[BC_WORDS - 1], BC_PHYS2,
	    ((volatile uint32_t *)ml_io_map_unmappable(BC_PHYS2, 0x1000, VM_WIMG_IO))[BC_WORDS - 1]);
	announce("read our partition with the modem in the shared memory (0x80900000), and its items");
	show_partition();
	if (option("modem_dbdump")) {
		cmd_db_dump();
	}
	if (dsp_words(&words)) {
		show_words("the DSP's item (435) is there: it has run since the phone was started", &words);
	} else {
		printf("mpss: %u: the DSP's SMP2P item (435) is not there: it has not run since the phone was started\n", step);
	}
	printf("mpss: %u: our SMP2P item (428): %s; GLINK's descriptor (478): %s, our queue (479): %s, the DSP's (480): %s\n", step,
	    smem_item(ITEM_SMP2P_OURS, &size) ? "there" : "not there", smem_item(478, &size) ? "there" : "NOT THERE",
	    smem_item(479, &size) ? "there" : "NOT THERE", smem_item(480, &size) ? "there" : "not there (the DSP makes it)");
	show_crash_reason();
	need(&ipcc);
	printf("mpss: %u: the doorbells say %#x\n", step, rd(ipcc.base + IPCC_RECEIVED));
	return smem_partition(SMEM_US, SMEM_MPSS, &size, &size) != 0;
}

/* ---- step 2: the firmware -------------------------------------------------------------------------- */

#define MPSS_MEMORY_DEFAULT     0x8f000000u   /* dt: reserved-memory mpss@..., memory-region of qcom,mss */
static uint32_t mpss_memory = MPSS_MEMORY_DEFAULT;
#define MPSS_MEMORY_SIZE        0x10000000u   /* redwood's; soc_mpss_size=0x10000000 for mars, whose own tree says so */
static uint32_t mpss_size = MPSS_MEMORY_SIZE;
static unsigned mpss_setup_image;     /* mpss_setup_image=1: tell TrustZone the image's size, as the DSP's driver does */
static unsigned mpss_setup_extra;     /* mpss_setup_extra=<bytes>: the claim reaches past the region, over the hash table */
static vm_offset_t metadata_page;      /* the MDT the secure world was shown: alive until AUTH_AND_RESET */
static uint32_t metadata_size;
#define PAS_MPSS_DEFAULT        4               /* dt: qcom,pas-id of qcom,mss */
static uint32_t pas_mpss = PAS_MPSS_DEFAULT;


/*
 * A file of /fw on the root file system, read whole into memory of ours: the system image, where
 * userland/build.sh puts fw-modem/ when it makes that image. It is compressed there, which the file
 * system undoes and the reading of the small image's memory below does not; and it is there only
 * once the root is mounted, so only modem=1, which waits for that on its own thread, finds it so.
 */
static const uint8_t *
root_file(const char *name, uint64_t *size)
{
	char path[256];
	vfs_context_t context = vfs_context_kernel();
	vnode_t vnode = NULLVP;
	struct vnode_attr attributes;
	uint8_t *data;
	int left = 0, error;

	if (rootvnode == NULLVP) {
		return NULL;
	}
	snprintf(path, sizeof(path), "/fw/%s", name);
	if (vnode_lookup(path, 0, &vnode, context) != 0) {
		snprintf(path, sizeof(path), "/redwood/fw/%s", name);
		if (vnode_lookup(path, 0, &vnode, context) != 0) {
			return NULL;
		}
	}
	VATTR_INIT(&attributes);
	VATTR_WANTED(&attributes, va_data_size);
	if (vnode_getattr(vnode, &attributes, context) != 0 || attributes.va_data_size == 0 ||
	    attributes.va_data_size > mpss_size) {
		vnode_put(vnode);
		return NULL;
	}
	data = kalloc_data(attributes.va_data_size, Z_WAITOK);
	if (data == NULL) {
		vnode_put(vnode);
		return NULL;
	}
	error = vn_rdwr(UIO_READ, vnode, (caddr_t)data, (int)attributes.va_data_size, 0, UIO_SYSSPACE, 0,
	    vfs_context_ucred(context), &left, vfs_context_proc(context));
	vnode_put(vnode);
	if (error != 0 || left != 0) {
		printf("mpss: %u: %s: read error %d, %d bytes left\n", step, path, error, left);
		kfree_data(data, attributes.va_data_size);
		return NULL;
	}
	*size = attributes.va_data_size;
	return data;
}

static bool from_root;                  /* the image is in memory of ours (root_file()), to be given back once written */

/* A file of fw/ in the small image (MODEM=1 userland/build.sh puts fw-modem/ there), else of /fw on the root (above). */
extern const uint8_t *hakios_image_file(const char *dir, const char *name, uint64_t *size, int *disk_out);
static const uint8_t *
image_file(const char *name, uint64_t *size)
{
	{
		const uint8_t *data = hakios_image_file("fw", name, size, NULL);  /* (hakios.image.c) */
		printf("mpss: %u: fw/%s from the small image: %s, %llu bytes\n", step, name,
		    data != NULL ? "there" : "not there", data != NULL ? *size : 0ull);

		if (data != NULL) {
			return data;
		}
	}
	{
		const uint8_t *data = root_file(name, size);
		printf("mpss: %u: /fw/%s from the root: %s, %llu bytes\n", step, name,
		    data != NULL ? "there" : "not there", data != NULL ? *size : 0ull);

		if (data != NULL) {
			from_root = true;
			return data;
		}
	}
	printf("mpss: %u: no fw/%s in the small image nor on the root: put the phone's /vendor/firmware_mnt/image/%s into "
	    "fw-modem/ and run SYSTEM=1 userland/build.sh (or MODEM=1, for the small image)\n", step, name, name);
	return NULL;
}


#define MDT_HASH(flags)         (((flags) >> 24 & 7) == 2)
#define MAX_SEGMENTS            48

struct elf_segment {
	uint32_t type, offset, vaddr, paddr, file_size, memory_size, flags, align;
	uint64_t paddr64;
};

static struct {
	const uint8_t *header;
	uint64_t header_size;
	struct {
		uint32_t at;
		uint32_t file_size, memory_size;
		const uint8_t *file;
	} segment[MAX_SEGMENTS];
	struct {
		uint32_t at;
		uint32_t file_size;
		const uint8_t *file;
	} hash;
	unsigned segments;
	uint32_t size;
} image;

/* The image's files given back, if they were read into memory of ours. */
static void
image_forget(void)
{
	if (!from_root) {
		return;
	}
	if (image.header != NULL) {
		void *data = (void *)(uintptr_t)image.header;

		kfree_data(data, image.header_size);
	}
	for (unsigned s = 0; s < image.segments; s++) {
		if (image.segment[s].file != NULL) {
			void *data = (void *)(uintptr_t)image.segment[s].file;

			kfree_data(data, image.segment[s].file_size);
		}
	}
	if (image.hash.file != NULL) {
		void *data = (void *)(uintptr_t)image.hash.file;

		kfree_data(data, image.hash.file_size);
	}
	bzero(&image, sizeof(image));
	from_root = false;
}

/* How much of the region the image and its hash table need, rounded to a page. */
static uint32_t
image_span(void)
{
	uint32_t span = image.size;

	if (image.hash.file_size != 0) {
		uint32_t end = (image.hash.at + image.hash.file_size + 0xfff) & ~0xfffu;

		if (end > span) {
			span = end;
		}
	}
	return span;
}

static bool rmtfs_ours[4];      /* (is the data ours to free, or the image's?) */
static bool rmtfs_settle(unsigned f);
static unsigned rmtfs_load(void);
static void servreg_load(void);

static bool
step_firmware(void)
{
	struct elf_segment segment;
	const uint8_t *header;
	uint64_t size = 0, files = 0;
	uint32_t count, hashes = 0, lowest = ~0u, highest = 0;

	announce("find the modem's image in the small image or on the root, and check it against its own header");
	image_forget();
	image.segments = 0;
	if (option("modem_read_probe")) {
		printf("mpss: reading modem.mdt\n");
	}
	printf("mpss: %u: reading fw/modem.mdt\n", step);
		header = image_file("modem.mdt", &size);
	if (header == NULL) {
		return false;
	}
	image.header = header;
	image.header_size = size;
	count = size >= 52 + 2 * 32 ? header[44] | header[45] << 8 : 0;
	if (memcmp(header, "\177ELF\1", 5) != 0 || count < 3 || count > MAX_SEGMENTS || 52 + 32 * count > size || size > PAGE_SIZE) {
		printf("mpss: %u: fw/modem.mdt is not such a header (%02x %02x %02x %02x, %u segments, %llu bytes)\n", step, header[0],
		    header[1], header[2], header[3], count, size);
		goto fail;
	}
	for (uint32_t i = 0; i < count; i++) {
		char name[16];

		memcpy(&segment, header + 52 + 32 * i, 32);
		if (MDT_HASH(segment.flags)) {
			hashes = segment.file_size;
			if (segment.file_size != 0 && segment.paddr >= mpss_memory) {
				uint64_t hash_size = 0;

				snprintf(name, sizeof(name), "modem.b%02u", i);
				image.hash.at = segment.paddr - mpss_memory;
				image.hash.file_size = segment.file_size;
				image.hash.file = image_file(name, &hash_size);
				if (image.hash.file == NULL || hash_size != segment.file_size) {
					printf("mpss: %u: fw/%s is not the %u bytes of the hash table\n", step, name,
					    segment.file_size);
					goto fail;
				}
				printf("mpss: %u: the hash table is %u bytes at %#x, past the image's %#x\n", step,
				    segment.file_size, segment.paddr, image.size);
			}
		}
		if (segment.type != 1 || MDT_HASH(segment.flags) || segment.memory_size == 0) {
			continue;
		}
		if (segment.paddr < mpss_memory || segment.file_size > segment.memory_size ||
		    (uint64_t)segment.paddr + segment.memory_size > (uint64_t)mpss_memory + mpss_size) {
			printf("mpss: %u: segment %u (%#x, %#x bytes) is not within the DSP's memory\n", step, i, segment.paddr,
			    segment.memory_size);
			goto fail;
		}
		image.segment[image.segments].at = segment.paddr - mpss_memory;
		image.segment[image.segments].file_size = segment.file_size;
		image.segment[image.segments].memory_size = segment.memory_size;
		image.segment[image.segments].file = NULL;
		if (segment.file_size != 0) {
			uint64_t file_size = 0;

			snprintf(name, sizeof(name), "modem.b%02u", i);
			if (option("modem_read_probe")) {
				printf("mpss: reading %s (%u of %u)\n", name, i, count);
			}
			printf("mpss: %u: reading %s\n", step, name);
			image.segment[image.segments].file = image_file(name, &file_size);
			if (image.segment[image.segments].file == NULL) {
				/* The phone's own image has no file for this one (modem.b09, modem.b16): the header names a
				 * size, the files do not exist, and Android's pil loads the same set. Leave it empty. */
				printf("mpss: %u: fw/%s is not in the image; the segment is left empty\n", step, name);
				image.segments++;
				continue;
			}
			if (file_size != segment.file_size) {
				printf("mpss: %u: fw/%s has %llu bytes, the header says %u\n", step, name, file_size, segment.file_size);
				image.segments++;               /* (for its file to be given back) */
				goto fail;
			}
			files += file_size;
		}
		lowest = segment.paddr < lowest ? segment.paddr : lowest;
		highest = segment.paddr + segment.memory_size > highest ? segment.paddr + segment.memory_size : highest;
		image.segments++;
	}
	if (image.segments == 0 || lowest != mpss_memory || 52 + 32 * count + (uint64_t)hashes != size) {
		printf("mpss: %u: not what TrustZone takes: %u segments to load, the lowest at %#x; the header file has %llu bytes, "
		    "the header %u and the hashes %u\n", step, image.segments, lowest, size, 52 + 32 * count, hashes);
		goto fail;
	}
	image.header = header;
	image.header_size = size;
	image.size = ((highest + 0xfff) & ~0xfffu) - mpss_memory;
	printf("mpss: %u: the image is whole (%s): a header of %llu bytes (%u of hashes), %u segments, %llu bytes of files, %#x "
	    "bytes of the DSP's %#x from %#x\n", step, from_root ? "from /fw on the root" : "from the small image", size, hashes,
	    image.segments, files, image.size, mpss_size, mpss_memory);
	if (option("modem_fs_probe")) {
		const uint8_t *probe = NULL;
		uint64_t probe_size = 0;

		printf("mpss: %u: probe: the small image, fw/modemst1\n", step);
		probe = hakios_image_file("fw", "modemst1", &probe_size, NULL);
		printf("mpss: %u: probe: the small image gave %p (%llu bytes)\n", step, (const void *)probe, probe_size);
		printf("mpss: %u: probe: the root, fw/modem/modemst1\n", step);
		probe_size = 0;
		probe = root_file("modem/modemst1", &probe_size);
		printf("mpss: %u: probe: the root gave %p (%llu bytes)\n", step, (const void *)probe, probe_size);
		printf("mpss: %u: probe: done\n", step);
	}
	announce("read the modem's four file systems from the phone's storage into memory of ours (rmtfs below)");
	{
		unsigned loaded = rmtfs_load();

		printf("mpss: %u: %u of the modem's 4 file systems are here%s\n", step, loaded, loaded == 4 ? "" :
		    ": WITHOUT THEM ALL THE MODEM OFFERS NO SERVICES BUT ITS OWN (DMS, NAS... stay away)");
		servreg_load();
	}
	return true;
fail:
	image_forget();
	image.segments = 0;
	return false;
}

/* ---- step 3: the mailbox --------------------------------------------------------------------------- */

static bool
step_mailbox(void)
{
	bool open;

	announce("open the mailbox to the always-on processor, unless it is open: words of its message memory, and its doorbell");
	lck_mtx_lock(&hakios_aop_mailbox_lock);
	open = mailbox_open();
	lck_mtx_unlock(&hakios_aop_mailbox_lock);
	return open;
}

/* ---- TrustZone, and stopping the DSP --------------------------------------------------------------- */

#define SCM_64                  (1ull << 30)
#define SCM_SIP                 (2ull << 24)
#define SCM_CALL(service, command) ((uint64_t)(service) << 8 | (command))
#define SCM_PAS_INIT_IMAGE      SCM_CALL(2, 1)
#define SCM_PAS_MEM_SETUP       SCM_CALL(2, 2)
#define SCM_PAS_AUTH_AND_RESET  SCM_CALL(2, 5)
#define SCM_PAS_SHUTDOWN        SCM_CALL(2, 6)
#define SCM_ONE_VALUE           1
#define SCM_THREE_VALUES        3
#define SCM_VALUE_AND_BUFFER    (2 | 2 << 6)
#define SCM_INTERRUPTED         1

static LCK_MTX_DECLARE(dsp_lock, &mpss_lock_group);     /* the DSP being started or stopped */
static bool rails_asked;                /* our request for its rails stands (until it asks for its own, or is shut down) */
static bool dsp_started;
static bool stopped_by_its_word;
static uint32_t our_item;
static bool smp2p_agreed, smp2p_restart_acks, smp2p_restart_acked;
static bool imem_boot_asked;               /* (the bootloader was asked for, once) */

static int32_t
scm(const char *what, uint64_t function, uint64_t arguments, uint64_t first, uint64_t second, uint64_t third, uint64_t fourth,
    uint64_t *answer)
{
	uint64_t session = 0;

	function |= SCM_64 | SCM_SIP;
	printf("mpss: %u: about to ask TrustZone %s: smc %#llx, arguments %#llx, %#llx, %#llx\n", step, what, function, first,
	    second, third);
	snprintf(last_write, sizeof(last_write), "step %u asked TrustZone %#llx(%#llx, %#llx)", step, function, first, second);
	for (int i = 0; i < 100; i++) {
		register uint64_t x0 __asm__("x0") = i == 0 ? function : SCM_INTERRUPTED;
		register uint64_t x1 __asm__("x1") = arguments;
		register uint64_t x2 __asm__("x2") = first;
		register uint64_t x3 __asm__("x3") = second;
		register uint64_t x4 __asm__("x4") = third;
		register uint64_t x5 __asm__("x5") = fourth;
		register uint64_t x6 __asm__("x6") = session;
		register uint64_t x7 __asm__("x7") = 0;

		__asm__ volatile ("smc #0" : "+r" (x0), "+r" (x1), "+r" (x2), "+r" (x3), "+r" (x4), "+r" (x5), "+r" (x6),
		    "+r" (x7) : : "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
		session = x6;
		if (x0 != SCM_INTERRUPTED) {
			printf("mpss: %u: TrustZone returns %d, answer %#llx\n", step, (int32_t)x0, x1);
			*answer = x1;
			return (int32_t)x0;
		}
	}
	printf("mpss: %u: TrustZone keeps saying the call was interrupted\n", step);
	return -1;
}

static uint32_t
our_item_find(void)
{
	uint32_t size = 0, at = smem_item(ITEM_SMP2P_OURS, &size);

	return at != 0 && size >= sizeof(struct smp2p) ? at : 0;
}

/* What Linux does when the DSP rings for SMP2P: agree on the features once, and answer a restart. */
static void
dsp_listen(const struct smp2p *theirs)
{
	struct smp2p ours;

	if (our_item == 0 || !smem_peek(our_item, &ours, sizeof(ours)) || ours.magic != SMP2P_MAGIC) {
		return;
	}
	if (!smp2p_agreed) {
		uint32_t features = (ours.version >> 8) & (theirs->version >> 8);

		if ((theirs->version & 0xff) != (ours.version & 0xff)) {
			return;
		}
		if (features != ours.version >> 8) {
			smem_poke(our_item + SMP2P_AT_VERSION, features << 8 | (ours.version & 0xff));
		}
		smp2p_restart_acks = features & SMP2P_RESTART_ACKS;
		smp2p_agreed = true;
		printf("mpss: %u: the DSP and we agree on SMP2P: version %u, features %#x\n", step, ours.version & 0xff, features);
	}
	if (smp2p_restart_acks && ((theirs->flags & SMP2P_RESTART_DONE) != 0) != smp2p_restart_acked) {
		smp2p_restart_acked = !smp2p_restart_acked;
		printf("mpss: %u: the DSP's flags say it has restarted (%#x): answered in our flags (bit 1 = %u), and its SMP2P doorbell\n",
		    step, theirs->flags, smp2p_restart_acked);
		smem_poke(our_item + SMP2P_AT_FLAGS, (ours.flags & ~SMP2P_RESTART_ACK) | (smp2p_restart_acked ? SMP2P_RESTART_ACK : 0));
		settle();
		wr(ipcc.base + IPCC_SEND, IPCC_MPSS << 16 | IPCC_SMP2P);
	}
}

/* Linux's qcom_q6v5_request_stop(): our bit "stop", the DSP's "stop ack" waited for, our bit taken back. */
static bool
dsp_ask_to_stop(uint32_t bound_ms)
{
	struct smp2p ours, theirs;
	uint32_t at = our_item_find(), state, value_at;
	uint64_t asked, now;
	int entry = -1;

	if (at == 0 || !smem_peek(at, &ours, sizeof(ours)) || ours.magic != SMP2P_MAGIC || (ours.version & 0xff) != SMP2P_VERSION ||
	    (entry = smp2p_entry(&ours, OUR_ENTRY_STOP)) < 0) {
		printf("mpss: %u: the DSP is not asked to stop first: there is no SMP2P item of ours to ask it with\n", step);
		return false;
	}
	if (!dsp_words(&theirs) || smp2p_entry(&theirs, "slave-kernel") < 0) {
		printf("mpss: %u: the DSP is not asked to stop first: its item has no entry to answer in\n", step);
		return false;
	}
	state = dsp_state(&theirs);
	if (state & DSP_STOP_ACK) {
		printf("mpss: %u: the DSP is not asked to stop: its entry says %#x, that it has stopped when asked before\n", step, state);
		return true;
	}
	if (!(state & DSP_READY) || (state & DSP_FATAL)) {
		printf("mpss: %u: the DSP is not asked to stop first: its entry says %#x, not \"up\"\n", step, state);
		return false;
	}
	need(&ipcc);
	value_at = at + SMP2P_AT_VALUE((uint32_t)entry);
	printf("mpss: %u: about to ask the DSP to stop: bit 0 of our entry \"%s\" at %#lx, and its SMP2P doorbell\n", step,
	    OUR_ENTRY_STOP, smem_phys + value_at);
	snprintf(last_write, sizeof(last_write), "step %u asked the modem to stop", step);
	stop_trace("mpss: stop-trace: das 1 before smem_poke\n");
	smem_poke(value_at, ours.entry[entry].value | DSP_STOP);
	settle();
	stop_trace("mpss: stop-trace: das 2 before IPCC_SEND\n");
	wr(ipcc.base + IPCC_SEND, IPCC_MPSS << 16 | IPCC_SMP2P);
	asked = now = now_us();
	stop_trace("mpss: stop-trace: das 3 loop start asked=%llu\n", (unsigned long long)asked);
	unsigned das_iters = 0;
	while (now - asked < bound_ms * 1000ull) {
		if (dsp_words(&theirs) && (dsp_state(&theirs) & (DSP_STOP_ACK | DSP_FATAL))) {
			stop_trace("mpss: stop-trace: das 4 ack/fatal at iter=%u state=%#x\n", das_iters, dsp_state(&theirs));
			break;
		}
		if ((das_iters & 255u) == 0u)
			stop_trace("mpss: stop-trace: das poll iter=%u dt=%llu state=%#x\n", das_iters, (unsigned long long)(now - asked), dsp_words(&theirs) ? dsp_state(&theirs) : 0u);
		das_iters++;
		sleep_us(200);
		now = now_us();
	}
	stop_trace("mpss: stop-trace: das 5 after loop iters=%u dt=%llu\n", das_iters, (unsigned long long)(now - asked));
	state = dsp_words(&theirs) ? dsp_state(&theirs) : 0;
	printf("mpss: %u: %s after %llu.%03llu ms; its entry says %#x\n", step, state & DSP_STOP_ACK ?
	    "THE MODEM ACKNOWLEDGES THE STOP" : "THE MODEM DOES NOT ACKNOWLEDGE THE STOP", (now - asked) / 1000,
	    (now - asked) % 1000, state);
	smem_poke(value_at, ours.entry[entry].value & ~DSP_STOP);
	settle();
	wr(ipcc.base + IPCC_SEND, IPCC_MPSS << 16 | IPCC_SMP2P);
	return (state & DSP_STOP_ACK) != 0;
}

static void link_stop(void);

/* Asked to stop, then shut down by TrustZone, then the always-on processor told that the image is gone. */
static bool
dsp_shutdown(const char *why)
{
	uint64_t answer = ~0ull;
	int32_t result;

	printf("mpss: %u: %s: the modem is asked to stop, then TrustZone to shut it down\n", step, why);
	stop_trace("\nmpss: stop-trace: dsp_shutdown enter, leaving=%d, dsp_started=%d, ipa_loaded=%d\n", leaving, dsp_started, ipa_loaded);
	if (!leaving) {
		link_stop();
		stop_trace("mpss: stop-trace: link_stop returned to dsp_shutdown\n");
	}
	stop_trace("mpss: stop-trace: dsp_ask_to_stop begin\n");
	stopped_by_its_word = dsp_ask_to_stop(2000); /* T87: test 2s bound before 3.78s wedge */
	stop_trace("mpss: stop-trace: dsp_ask_to_stop returned, acknowledged=%d\n", stopped_by_its_word);
	stop_trace("mpss: stop-trace: SCM PAS_SHUTDOWN begin\n");
	result = scm("to shut the modem down", SCM_PAS_SHUTDOWN, SCM_ONE_VALUE, pas_mpss, 0, 0, 0, &answer);
	stop_trace("mpss: stop-trace: SCM returned result=%d answer=%#llx leaving=%d\n", result, answer, leaving);
	if (result != 0 || answer != 0) {
		printf("mpss: %u: TRUSTZONE DOES NOT SHUT THE MODEM DOWN: the call returns %d, its answer is %#llx\n", step, result,
		    answer);
		return false;
	}
	printf("mpss: %u: THE MODEM IS SHUT DOWN\n", step);
	if (ipa_loaded) {
		ipa_firmware_stop();
		ipa_loaded = false;
	}
	if (!leaving) {
		stop_trace("mpss: stop-trace: rmtfs_share(false) begin\n");
		rmtfs_share(false);
		stop_trace("mpss: stop-trace: rmtfs_share(false) returned\n");
	}
	stop_trace("mpss: stop-trace: doorbell disable and state cleanup begin\n");
	need(&ipcc);
	wr(ipcc.base + IPCC_DISABLE, IPCC_MPSS << 16 | IPCC_SMP2P);
	doorbells();
	dsp_started = false;
	mailbox_send("{class: image, res: load_state, name: modem, val: off}");
	if (rails_asked) {
		stop_trace("mpss: stop-trace: rails(0) begin\n");
		rails(0);
		rails_asked = false;
		stop_trace("mpss: stop-trace: rails(0) returned\n");
	}
	stop_trace("mpss: stop-trace: dsp_shutdown returning true\n");
	return true;
}

/* ---- step 4: TrustZone takes the header ------------------------------------------------------------ */

static bool
step_header(void)
{
	struct smp2p words;
	vm_offset_t page = 0;
	uint64_t answer = ~0ull;
	int32_t result;

	if (image.segments == 0) {
		return false;
	}
	if (dsp_words(&words)) {
		show_words("the DSP has left words in the shared memory", &words);
		announce("ask TrustZone to shut down an modem that a kernel before this one may have left running");
		if (!dsp_shutdown("it may be running")) {
			return false;
		}
		if (!stopped_by_its_word && !option("modem_again")) {
			printf("mpss: %u: THE MODEM IS NOT STARTED AGAIN: it was shut down without having acknowledged a stop, and "
			    "with the Wi-Fi's DSP a start after that reset the phone (modem_again=1 to try all the same)\n", step);
			return false;
		}
	} else {
		printf("mpss: %u: the DSP has left nothing in the shared memory: it has not run since the phone was started\n", step);
	}

	announce("hand the image's header to TrustZone to check its signature (image 4), in a buffer of ours, every line of it written back");
	if (kmem_alloc(kernel_map, &page, round_page(image.header_size), KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT)
	    != KERN_SUCCESS) {
		printf("mpss: %u: no memory\n", step);
		return false;
	}
	if (option("modem_pas_probe")) {
		uint32_t probe;

		for (probe = 0; probe <= 20; probe++) {
			uint64_t probe_answer = 0;
			int probe_result;

			probe_result = scm("to ask TrustZone about an image id", SCM_PAS_INIT_IMAGE, SCM_VALUE_AND_BUFFER,
			    probe, kvtophys(page), 0, 0, &probe_answer);
			printf("mpss: 4: image id %u: the header was offered, the call returns %d, its answer is %#llx\n",
			    probe, probe_result, probe_answer);
		}
	}

	if (option("modem_shutdown_first")) {
		uint64_t shut = 0;
		int shut_result = scm("to shut the modem down before taking its image", SCM_PAS_SHUTDOWN, SCM_ONE_VALUE,
		    pas_mpss, 0, 0, 0, &shut);

		printf("mpss: %u: the modem was asked to be shut down first: the call returns %d, its answer is %#llx\n", step,
		    shut_result, shut);
	}

	memcpy((void *)page, image.header, image.header_size);
	/* the secure world goes on reading this buffer until AUTH_AND_RESET, so it is not given back here */
	metadata_page = page;
	metadata_size = image.header_size;
	/* every line of it: the hash table sits past the first page, and the secure
	 * world reads DRAM, not our caches, right up to AUTH_AND_RESET. */
	for (vm_offset_t line = page; line < page + round_page(image.header_size); line += 64) {
		__asm__ volatile ("dc civac, %0" : : "r" (line));
	}
	settle();
	result = scm("to take the modem's header", SCM_PAS_INIT_IMAGE, SCM_VALUE_AND_BUFFER, pas_mpss, kvtophys(page),
	    option("modem_init_image_size") ? image.header_size : 0, 0, &answer);
	if (result != 0 || answer != 0) {
		printf("mpss: %u: TRUSTZONE DOES NOT TAKE THE HEADER: the call returns %d, its answer is %#llx\n", step, result, answer);
		return false;
	}
	printf("mpss: %u: TRUSTZONE ACCEPTS THE MODEM'S SIGNATURE FROM THIS KERNEL\n", step);

	if (option("modem_setup_skip")) {
		announce("skip telling TrustZone where the image will be, as Linux does when the image is not relocatable");
		return true;
	}

	uint32_t setup = (mpss_setup_image ? image_span() : mpss_size) + mpss_setup_extra;

	if (setup < image_span() && !option("modem_no_hash")) {
		setup = image_span();           /* (the hash table is past the region's end) */
	}

	announce(mpss_setup_extra != 0 ? "tell TrustZone where the image will be: the region and the hash table past its end"
	    : mpss_setup_image ? "tell TrustZone where the image will be: the image's own size, as the DSP's driver does"
	    : "tell TrustZone where the image will be: the whole of the modem's memory, as Linux does");
	result = scm("where the image will be", SCM_PAS_MEM_SETUP, SCM_THREE_VALUES, pas_mpss, mpss_memory, setup, 0, &answer);
	if (result != 0 || answer != 0) {
		printf("mpss: %u: TRUSTZONE DOES NOT TAKE THE PLACE: the call returns %d, its answer is %#llx\n", step, result, answer);
		return false;
	}
	printf("mpss: %u: TrustZone takes the place: %#x bytes at %#x (the image takes %#x of them)\n", step, setup, mpss_memory,
	    image.size);
	return true;
}

/* ---- step 5: the image, in the DSP's memory --------------------------------------------------------- */

static bool image_written;

static uint64_t
segment_word(unsigned s, uint32_t at)
{
	uint64_t word = 0;

	for (unsigned b = 0; b < 8 && at + b < image.segment[s].file_size; b++) {
		word |= (uint64_t)image.segment[s].file[at + b] << (8 * b);
	}
	return word;
}

/* A segment written at its place: words of eight where it begins on one, bytes where it does not or at its end. */
static void
segment_put(volatile uint8_t *dsp_memory, unsigned s)
{
	uint32_t at = image.segment[s].at, size = image.segment[s].memory_size, i = 0;

	if ((at & 7) == 0) {
		volatile uint64_t *to = (volatile uint64_t *)(dsp_memory + at);

		for (; i + 8 <= size; i += 8) {
			to[i / 8] = segment_word(s, i);
		}
	}
	for (; i < size; i++) {
		dsp_memory[at + i] = i < image.segment[s].file_size ? image.segment[s].file[i] : 0;
	}
}

/* ... and read back: how many words of eight (or bytes, where it is not written by words) differ. */
static uint64_t
segment_check(volatile uint8_t *dsp_memory, unsigned s)
{
	uint32_t at = image.segment[s].at, size = image.segment[s].memory_size, i = 0;
	uint64_t wrong = 0;

	if ((at & 7) == 0) {
		volatile uint64_t *from = (volatile uint64_t *)(dsp_memory + at);

		for (; i + 8 <= size; i += 8) {
			wrong += from[i / 8] != segment_word(s, i);
		}
	}
	for (; i < size; i++) {
		wrong += dsp_memory[at + i] != (i < image.segment[s].file_size ? image.segment[s].file[i] : 0);
	}
	return wrong;
}

static bool
step_image(void)
{
	volatile uint8_t *dsp_memory;
	uint64_t written = 0, cleared = 0, wrong = 0, began;

	if (image.segments == 0) {
		return false;
	}
	announce("put the image's segments into the modem's memory, and its hash table past them, with zeroes where a segment is "
	    "longer than its file, and read them all back");
	dsp_memory = (volatile uint8_t *)ml_io_map_unmappable(mpss_memory, image_span(), VM_WIMG_WCOMB);
	if (dsp_memory == NULL) {
		printf("mpss: %u: the modem's memory cannot be mapped (%#x bytes)\n", step, image.size);
		return false;
	}
	snprintf(last_write, sizeof(last_write), "step %u wrote the image at %#x", step, mpss_memory);
	began = now_us();
	for (unsigned s = 0; s < image.segments; s++) {
		segment_put(dsp_memory, s);
		written += image.segment[s].file_size;
		cleared += image.segment[s].memory_size - image.segment[s].file_size;
	}
	if (image.hash.file_size != 0 && !option("modem_no_hash")) {
		for (uint32_t i = 0; i < image.hash.file_size; i++) {
			dsp_memory[image.hash.at + i] = image.hash.file[i];
		}
		written += image.hash.file_size;
	}
	settle();
	for (unsigned s = 0; s < image.segments; s++) {
		wrong += segment_check(dsp_memory, s);
	}
	if (image.hash.file_size != 0 && !option("modem_no_hash")) {
		for (uint32_t i = 0; i < image.hash.file_size; i++) {
			wrong += dsp_memory[image.hash.at + i] != image.hash.file[i];
		}
	}
	printf("mpss: %u: %u segments, %llu bytes written and %llu cleared in %llu ms; read back, %llu words or bytes differ\n", step,
	    image.segments, written, cleared, (now_us() - began) / 1000, wrong);
	settle();
	ml_io_unmap((vm_offset_t)dsp_memory, image_span());
	image_written = wrong == 0;
	image_forget();                         /* (it is in the modem's memory now: what was read of the root, given back) */
	return image_written;
}

/* ---- step 6: our SMP2P item ------------------------------------------------------------------------ */

static struct block smem_lock = { "shared memory's lock", 0x01f43000, 0x1000 };
#define LOCK_OWNER              0x000
#define LOCK_US                 1u

/* Our item made in the partition, as Linux's qcom_smem_alloc_private() makes one (hakios.wifi.c: our_item_make()). */
static bool
our_item_make(uint32_t partition, uint32_t item, uint32_t bytes)
{
	struct smem_partition header;
	struct smem_entry entry;
	const uint32_t item_size = (bytes + 7) & ~7u, need_bytes = sizeof(entry) + item_size;
	uint32_t owner = ~0u, at;
	bool made = false;

	lck_mtx_lock(&hakios_smem_alloc_lock);         /* (the Wi-Fi's start allocates under the same hardware lock) */
	need(&smem_lock);
	printf("mpss: %u: about to take the lock (%#x), write an entry for item %u with %u bytes behind it at the partition's mark, "
	    "move the mark by %u, and release the lock\n", step, smem_lock.phys + LOCK_OWNER, item, item_size, need_bytes);
	snprintf(last_write, sizeof(last_write), "step %u took the shared memory's lock", step);
	for (uint32_t ms = 0; ms <= 1000; ms++) {
		wr(smem_lock.base + LOCK_OWNER, LOCK_US);
		owner = rd(smem_lock.base + LOCK_OWNER);
		if (owner == LOCK_US) {
			break;
		}
		sleep_ms(1);
	}
	if (owner != LOCK_US) {
		printf("mpss: %u: THE LOCK IS HELD BY PROCESSOR %u AND STAYS SO FOR A SECOND: nothing is written\n", step, owner);
		lck_mtx_unlock(&hakios_smem_alloc_lock);
		return false;
	}
	if (!smem_peek(partition, &header, sizeof(header)) || header.free_uncached > header.free_cached ||
	    header.free_cached > header.size) {
		printf("mpss: %u: the partition's marks make no sense: nothing is written\n", step);
		goto out;
	}
	for (at = sizeof(header); at < header.free_uncached;) {
		if (!smem_peek(partition + at, &entry, sizeof(entry)) || entry.canary != SMEM_CANARY || entry.item == item ||
		    entry.size > header.size) {
			break;
		}
		at += sizeof(entry) + entry.padding_header + entry.size;
	}
	if (at != header.free_uncached) {
		printf("mpss: %u: the partition's entries do not end at its mark (+%#x, the mark is +%#x), or the item has appeared: "
		    "nothing is written\n", step, at, header.free_uncached);
		goto out;
	}
	if (at + need_bytes > header.free_cached) {
		printf("mpss: %u: no room: %u bytes wanted, %u free: nothing is written\n", step, need_bytes, header.free_cached - at);
		goto out;
	}
	smem_poke(partition + at, SMEM_CANARY | item << 16);
	smem_poke(partition + at + 4, item_size);
	smem_poke(partition + at + 8, item_size - bytes);
	for (uint32_t z = 0; z < item_size; z += 4) {
		smem_poke(partition + at + (uint32_t)sizeof(entry) + z, 0);
	}
	smem_poke(partition + at + 12, 0);
	settle();
	smem_poke(partition + __offsetof(struct smem_partition, free_uncached), at + need_bytes);
	settle();
	made = true;
out:
	wr(smem_lock.base + LOCK_OWNER, 0);
	printf("mpss: %u: the lock is released (it reads %u)\n", step, rd(smem_lock.base + LOCK_OWNER));
	lck_mtx_unlock(&hakios_smem_alloc_lock);
	return made;
}

static void glink_reset(void);

static bool
step_our_item(void)
{
	struct smem_partition header;
	struct smp2p ours;
	uint32_t cacheline = 0, size = 0, partition, name[4] = { 0 };

	announce("look for an SMP2P item of ours (428) in our partition with the modem, make it if there is none, and fill it in");
	partition = smem_partition(SMEM_US, SMEM_MPSS, &cacheline, &size);
	if (partition == 0 || !smem_peek(partition, &header, sizeof(header))) {
		printf("mpss: %u: there is no such partition\n", step);
		return false;
	}
	our_item = our_item_find();
	if (our_item != 0) {
		printf("mpss: %u: item %u is there, at %#lx: a kernel before this one made it, and it is used again\n", step,
		    ITEM_SMP2P_OURS, smem_phys + our_item);
	} else {
		if (!our_item_make(partition, ITEM_SMP2P_OURS, sizeof(struct smp2p))) {
			return false;
		}
		our_item = our_item_find();
		if (our_item == 0) {
			printf("mpss: %u: THE ITEM IS NOT FOUND where it was just made\n", step);
			return false;
		}
		printf("mpss: %u: item %u made, at %#lx\n", step, ITEM_SMP2P_OURS, smem_phys + our_item);
	}
	/* zeroes; from processor 0 to 1, room for 16 entries, "master-kernel" at zero, feature bit 0; last the version */
	snprintf(last_write, sizeof(last_write), "step %u filled in our SMP2P item", step);
	for (uint32_t at = 0; at < sizeof(ours); at += 4) {
		smem_poke(our_item + at, 0);
	}
	settle();
	smem_poke(our_item, SMP2P_MAGIC);
	smem_poke(our_item + SMP2P_AT_PROCESSORS, SMEM_US | SMEM_MPSS << 16);
	strlcpy((char *)name, OUR_ENTRY_STOP, sizeof(name));
	for (uint32_t word = 0; word < 4; word++) {
		smem_poke(our_item + SMP2P_AT_NAME(0) + 4 * word, name[word]);
	}
	/*
	 * A second entry, "ipa" (dt: qcom,smp2p-ipa-1-out of qcom,smp2p-modem): the IPA driver's answer to the
	 * modem's question whether the IPA's clock is on, as Linux's ipa_smp2p.c gives it: bit 0 "the answer
	 * is valid", bit 1 "the clock is on". The modem, told so, keeps away from the IPA (there is no IPA
	 * driver here). Off unless modem_ipa=1 (valid, off) or 3 (on): with the entry the run of 23 October hung.
	 */
	{
		uint32_t ipa = 3;                       /* (the modem's IPA driver waits for this entry to exist: see the IPA's handshake) */

		PE_parse_boot_argn("modem_ipa", &ipa, sizeof(ipa));
		if (ipa != 0) {
			bzero(name, sizeof(name));
			strlcpy((char *)name, "ipa", sizeof(name));
			for (uint32_t word = 0; word < 4; word++) {
				smem_poke(our_item + SMP2P_AT_NAME(1) + 4 * word, name[word]);
			}
			smem_poke(our_item + SMP2P_AT_VALUE(1), ipa);
			printf("mpss: %u: our entry \"ipa\" = %#x\n", step, ipa);
		}
		smem_poke(our_item + SMP2P_AT_COUNTS, 16 | (ipa != 0 ? 2u : 1u) << 16);
	}
	smem_poke(our_item + SMP2P_AT_VERSION, SMP2P_RESTART_ACKS << 8);
	settle();
	smem_poke(our_item + SMP2P_AT_VERSION, SMP2P_RESTART_ACKS << 8 | SMP2P_VERSION);
	settle();
	smp2p_agreed = smp2p_restart_acks = smp2p_restart_acked = false;
	need(&ipcc);
	wr(ipcc.base + IPCC_SEND, IPCC_MPSS << 16 | IPCC_SMP2P);
	if (!smem_peek(our_item, &ours, sizeof(ours)) || ours.magic != SMP2P_MAGIC || smp2p_entry(&ours, OUR_ENTRY_STOP) < 0) {
		printf("mpss: %u: OUR ITEM DOES NOT READ BACK AS WRITTEN\n", step);
		return false;
	}
	show_words("our item reads back", &ours);
	/*
	 * The IPA's item: SMEM_IPA_FILTER_TABLE (497), 0x9000 bytes (dt: qcom,ipa-q6-smem-size of ipa_smmu_ap), which
	 * Android's IPA driver allocates in this partition at its probe (techpack/dataipa, ipa_smmu_ap_cb_probe():
	 * qcom_smem_alloc(SMEM_MODEM, SMEM_IPA_FILTER_TABLE, size)) and maps into the IPA's SMMU context as it is:
	 * the modem puts its filter tables there for the IPA to read. The modem looks for it when its IPA driver
	 * initializes; before the IPA ran here (22 October) an item of 0x2000 made the modem give up before any
	 * service, since it then went on to the unclocked IPA. Now that the IPA runs, made by default, zeroed
	 * (modem_ipa_item=0: not; our SMMU context maps all of DDR, so the item needs no mapping of its own).
	 */
	{
		uint32_t ipa_item = 497, ipa_size = 0;

		PE_parse_boot_argn("modem_ipa_item", &ipa_item, sizeof(ipa_item));
		if (ipa_item != 0) {
			if (smem_item(ipa_item, &ipa_size) != 0) {
				printf("mpss: %u: the IPA's item %u is there already (%u bytes)\n", step, ipa_item, ipa_size);
			} else if (our_item_make(partition, ipa_item, 0x9000)) {
				tell("mpss: %u: THE IPA'S ITEM %u MADE, 0x9000 bytes, zeroed (the modem's filter tables go there)\n", step, ipa_item);
			} else {
				printf("mpss: %u: the IPA's item %u could not be made\n", step, ipa_item);
			}
		}
	}
	glink_reset();
	return true;
}


/* ---- the IPA's firmware, loaded before the modem (Android's pil "ipa_fws") -------------------------- */

/*
 * The IPA (the SoC's packet engine, the modem's path for data) has a small firmware of its own,
 * which Android's IPA driver has TrustZone load before the modem starts (dt: qcom,ipa_fws, image
 * 15, yupik_ipa_fws.mdt + .b*, into reserved-memory ipa_fw@8b700000 and ipa_gsi@8b710000). A modem
 * that goes online without it dies in its LTE downlink task (23 October: "EX:kernel:0x0:enl2_dl",
 * a null pointer, twice of two). Nothing else of the IPA is done here yet: no clock, no tables.
 * modem_ipa_fw=0 leaves it out.
 */
#define PAS_IPA_DEFAULT         15              /* dt: qcom,pas-id of qcom,ipa_fws */
static uint32_t pas_ipa = PAS_IPA_DEFAULT;
/*
 * Where the image goes. Android's pil (its dmesg: "yupik_ipa_fws: loading from 0x8b710000 to 0x8b717000")
 * puts it at the ipa_gsi reservation (0x8b710000, 0xa000; gpu_micro_code follows at 0x8b71a000), not at
 * ipa_fw@8b700000 as the reservations' names suggest; loaded at 0x8b700000 (runs up to 23 of 24 October)
 * TrustZone started it and GSI came up, but the microcontroller never wrote "booted" and the modem,
 * which starts it, never answered INIT_DRIVER. Should the microcontroller fetch its code from DDR at
 * the address Android uses, this is why. modem_ipa_fw_at=ADDRESS chooses (0x8b700000 allows 0x1a000).
 */
/* this phone's DT: reserved-memory/pil_ipa_gsi_region@8e710000, 0xa000 bytes, no-map
 * (Android: "ipa_fws: loading from 0x8e710000 to 0x8e717000"); yupik's 0x8b710000 is
 * inside the loader's reserved window here, where the AP's writes do not land. */
static uint64_t ipa_fw_memory = 0x8e710000ull, ipa_fw_size = 0xa000u;


/*
 * What the IPA says of itself, read with its clock on: its shared memory register (where the local
 * memory is), the microcontroller's area at the start of that memory (Linux's ipa_uc.c: command,
 * response -- 1 once it has booted --, event, error, hardware state, interface version) and GSI's
 * status (bit 0: the GSI firmware is enabled) and error log, for our execution environment.
 */
/* Android's ipahal_get_reg_base() returns 0x40000: the device tree's ipa-base at 1e00000 is the
 * wrapper, and the IPA's own registers begin at 1e40000. Reads from the wrapper can stall the bus. */
static uint32_t ipa_regs_base = 0x01e40000u;
static struct block ipa_regs = { "ipa", 0x01e40000, 0x40000 };   /* dt: ipa-base + ipa_reg_base_ofst */
/* The local memory's window. 0x1e50000 is what the reference device tree pairs with the IPA's registers; on this
 * phone it may be elsewhere, and a read of a window nothing answers stalls the bus (no fault, no return), so it is
 * a boot argument: modem_ipa_sram=ADDRESS. */
static uint32_t ipa_sram_base = 0x01e50000u;
static struct block ipa_sram = { "ipa-shared", 0x01e50000, 0x5000 };  /* IPA v4.9 local memory ends at 0x4850 */
static struct block gsi_ee0 = { "gsi-ee0", 0x01e16000, 0x1000 };

static void
ipa_tables_dump(const char *when)
{
	if (ipa_sram.base == 0) {
		return;
	}
	printf("mpss: ipa: %s: local table words\n", when);
	for (uint32_t at = 0x288; at < 0x688; at += 16) {
		printf("mpss: ipa: +%03x: %08x %08x %08x %08x\n", at,
		    rd(ipa_sram.base + ipa_mem_offset + at), rd(ipa_sram.base + ipa_mem_offset + at + 4),
		    rd(ipa_sram.base + ipa_mem_offset + at + 8), rd(ipa_sram.base + ipa_mem_offset + at + 12));
	}
	static const uint32_t rules[] = { 0x05d8, 0x2d00, 0x33f8, 0x3480, 0x34a0 };
	for (unsigned r = 0; r < sizeof(rules) / sizeof(rules[0]); r++) {
		for (uint32_t at = rules[r]; at < rules[r] + 0x80; at += 16) {
			printf("mpss: ipa: rule +%05x: %08x %08x %08x %08x\n", at,
			    rd(ipa_sram.base + ipa_mem_offset + at), rd(ipa_sram.base + ipa_mem_offset + at + 4),
			    rd(ipa_sram.base + ipa_mem_offset + at + 8), rd(ipa_sram.base + ipa_mem_offset + at + 12));
		}
	}
}

static void
ipa_status(const char *when)
{
	uint32_t shared, uc0, uc3, uc5, uc7, uc8, gsi, error;

	/* modem_ipa_status_off: 1 leaves out the read taken before the firmware starts (the registers do not answer
	 * until TrustZone has started the microcontroller and its clock is on: a read there stalls the bus),
	 * 2 leaves out every read. */
	static unsigned status_off;
	PE_parse_boot_argn("modem_ipa_status_off", &status_off, sizeof(status_off));
	if (status_off >= 2 || (status_off == 1 && !ipa_loaded)) {
		printf("mpss: ipa: %s: the status is not read (%u: %s)\n", when, status_off, status_off >= 2 ? "never" : "not before its start");
		return;
	}
	need(&ipa_regs);
	need(&ipa_sram);
	need(&gsi_ee0);
	shared = ipa_loaded ? rd(ipa_regs.base + 0x54) : ipa_shared_mem;
	ipa_shared_mem = shared;
	uc0 = rd(ipa_sram.base + ipa_mem_offset + 0x00);         /* command (byte 0) */
	uc3 = rd(ipa_sram.base + ipa_mem_offset + 0x0c);         /* response (byte 0) */
	uc5 = rd(ipa_sram.base + ipa_mem_offset + 0x14);         /* event (byte 0) */
	uc7 = rd(ipa_sram.base + ipa_mem_offset + 0x1c);         /* first error address */
	uc8 = rd(ipa_sram.base + ipa_mem_offset + 0x20);         /* hw_state (byte 0), warning counter (byte 1) */
	gsi = rd(gsi_ee0.base + 0x000);         /* GSI_STATUS */
	error = rd(gsi_ee0.base + 0x200);       /* ERROR_LOG */
	tell("mpss: ipa: %s: shared memory %#x (offset %u, %u bytes); uC command %#x response %#x (1: booted) event %#x error address %#x "
	    "hw_state %u warnings %u, interface %#x; GSI status %#x (%s), error log %#x\n", when, shared, 8 * (shared >> 16),
	    8 * (shared & 0xffff), uc0 & 0xff, uc3 & 0xff, uc5 & 0xff, uc7, uc8 & 0xff, (uc8 >> 8) & 0xff,
	    rd(ipa_sram.base + ipa_mem_offset + 0x24) & 0xffff, gsi, gsi & 1 ? "ENABLED" : "NOT ENABLED", error);
}


/*
 * The IPA's local memory as its v4.9 driver leaves it before the modem is told of it: zeroed,
 * with canaries before the tables and the modem's regions, and the register that says where the
 * modem's processing contexts begin. The modem reads this memory for the microcontroller's state
 * and its own tables; what it finds there after power-on is whatever was left.
 */
static void
ipa_memory_init(void)
{
	static const struct {
		uint16_t offset, canaries;
	} regions[] = {
		/* IPA v4.9 canaries from _ipa_init_sram_v3(): NAT, quota, modem and uC event ring. */
		{ 0x0288, 2 }, { 0x0308, 2 }, { 0x0388, 2 }, { 0x0408, 2 }, { 0x0488, 2 }, { 0x0508, 2 }, { 0x0588, 2 }, { 0x0608, 2 },
		{ 0x0688, 2 }, { 0x0ad0, 2 }, { 0x17f4, 1 }, { 0x2504, 1 }, { 0x2fe8, 2 }, { 0x3800, 1 },
	};
	const uint32_t size = 0x4850;

	need(&ipa_sram);
	need(&ipa_regs);
	/* A window that did not map is left at 0, and writing there is a data abort in the middle of the modem's
	 * start-up (it happened at every run: pc _wr, lr ipa_memory_init+0x80). Say so and leave the memory alone. */
	if (ipa_sram.base == 0 || ipa_regs.base == 0) {
		printf("mpss: ipa: the windows did not map (registers %#lx at %#x, local memory %#lx at %#x): the memory is left alone\n",
		    (unsigned long)ipa_regs.base, ipa_regs_base, (unsigned long)ipa_sram.base, ipa_sram_base);
		return;
	}
	printf("mpss: ipa: the windows are in (registers %#lx at %#x, local memory %#lx at %#x, offset %#x)\n",
	    (unsigned long)ipa_regs.base, ipa_regs_base, (unsigned long)ipa_sram.base, ipa_sram_base, ipa_mem_offset);
	/* Vendor _ipa_init_sram_v3() writes canaries only; the AP tables, headers and contexts are
	 * initialized by immediate commands. The modem-owned regions must retain their ring state. */
	for (unsigned r = 0; r < sizeof(regions) / sizeof(regions[0]); r++) {
		for (unsigned c = 1; c <= regions[r].canaries; c++) {
			wr(ipa_sram.base + ipa_mem_offset + regions[r].offset - 4 * c, 0xdeadbeef);
		}
	}
	wr(ipa_regs.base + 0x1e8, ipa_mem_offset + 0x0ad0);    /* LOCAL_PKT_PROC_CNTXT: the modem's processing contexts */
	settle();
	printf("mpss: ipa: local memory %#x..%#x at offset %#x left intact; canaries written, processing contexts' base set\n",
	    0x288, size, ipa_mem_offset);
}


/*
 * What the SM8350 IPA v4.9 driver programs before the modem boots: QSB outstanding limits,
 * Qtime timers, GSI in-order bits, idle indication, all source/destination resource groups, and
 * the default route to LAN endpoint 11. The resource groups are required for packet processing;
 * the previous v4.11 values disabled groups that v4.9 uses.
 */
#define IPA_COMP_CFG            0x3c
#define IPA_ROUTE               0x48
#define IPA_QSB_MAX_WRITES      0x74
#define IPA_QSB_MAX_READS       0x78
#define IPA_IDLE_INDICATION_CFG 0x240
#define IPA_QTIME_TIMESTAMP_CFG 0x24c
#define IPA_TIMERS_XO_CLK_DIV_CFG 0x250
#define IPA_TIMERS_PULSE_GRAN_CFG 0x254
#define IPA_SRC_RSRC_GRP_01(n)  (0x400 + 0x20 * (n))    /* groups 0 and 1: x_min [5:0] x_max [13:8] y_min [21:16] y_max [29:24] */
#define IPA_SRC_RSRC_GRP_23(n)  (0x404 + 0x20 * (n))
#define IPA_DST_RSRC_GRP_01(n)  (0x500 + 0x20 * (n))
#define IPA_DST_RSRC_GRP_23(n)  (0x504 + 0x20 * (n))
#define RSRC(xmin, xmax, ymin, ymax) ((uint32_t)(xmin) | (uint32_t)(xmax) << 8 | (uint32_t)(ymin) << 16 | (uint32_t)(ymax) << 24)

static void
ipa_hardware_init(void)
{
	static const uint8_t src_min[5][3] = {
		{ 1, 1, 1 }, { 20, 2, 3 }, { 38, 4, 8 }, { 0, 0, 0 }, { 30, 8, 8 },
	};
	static const uint8_t src_max[5][3] = {
		{ 12, 1, 12 }, { 20, 2, 3 }, { 38, 4, 8 }, { 4, 4, 4 }, { 30, 8, 8 },
	};
	static const uint8_t dst_min[2][4] = {
		{ 9, 1, 1, 39 }, { 2, 1, 0, 0 },
	};
	static const uint8_t dst_max[2][4] = {
		{ 9, 1, 1, 39 }, { 3, 2, 2, 0 },
	};
	uint32_t value;

	need(&ipa_regs);
	{
		uint32_t probe_on = 0, probe_at = 0;

		PE_parse_boot_argn("modem_ipa_rprobe_on", &probe_on, sizeof(probe_on));
		PE_parse_boot_argn("modem_ipa_rprobe", &probe_at, sizeof(probe_at));
		if (probe_on != 0) {
			volatile uint32_t *word = (volatile uint32_t *)(ipa_regs.base + probe_at);
			uint32_t value_read;

			tell("mpss: ipa: read probe: about to read %#x at %p\n", probe_at, (void *)word);
			value_read = *word;
			tell("mpss: ipa: read probe: %#x reads %#x\n", probe_at, value_read);
			settle();
			tell("mpss: ipa: read probe: done\n");
			return;
		}
	}
	tell("mpss: ipa: hardware 1: the QSB's outstanding counts\n");
	/* IPA v4.9 DDR QMB: 8 outstanding writes, 16 reads of 120 beats. */
	wr(ipa_regs.base + IPA_QSB_MAX_WRITES, 8);
	wr(ipa_regs.base + IPA_QSB_MAX_READS, 16 | 120u << 16);
	tell("mpss: ipa: hardware 2: QSB written, now the Qtime timers\n");
	/* Qtime: the divider off, the timestamps and pulse generators as Android leaves them, the divider 192 on */
	wr(ipa_regs.base + IPA_TIMERS_XO_CLK_DIV_CFG, 0);
	wr(ipa_regs.base + IPA_QTIME_TIMESTAMP_CFG, 0x180e8e);
	wr(ipa_regs.base + IPA_TIMERS_PULSE_GRAN_CFG, 0x123);
	wr(ipa_regs.base + IPA_TIMERS_XO_CLK_DIV_CFG, 0xbf);
	wr(ipa_regs.base + IPA_TIMERS_XO_CLK_DIV_CFG, 0x800000bf);
	tell("mpss: ipa: hardware 3: Qtime written, now COMP_CFG\n");
	/* COMP_CFG: GSI_MULTI_INORDER_RD_DIS and _WR_DIS, and nothing else is set in a fresh block */
	wr(ipa_regs.base + IPA_COMP_CFG, 1u << 7 | 1u << 8);
	/* dynamic clock division: enter idle after 256, no constant non-idle */
	wr(ipa_regs.base + IPA_IDLE_INDICATION_CFG, 256);
	tell("mpss: ipa: hardware 4: COMP_CFG written, now the resource groups\n");
	/* IPA v4.9 source groups 0/1/2 and destination groups 0/1/2/3. */
	for (unsigned n = 0; n < 5; n++) {
		wr(ipa_regs.base + IPA_SRC_RSRC_GRP_01(n), RSRC(src_min[n][0], src_max[n][0], src_min[n][1], src_max[n][1]));
		wr(ipa_regs.base + IPA_SRC_RSRC_GRP_23(n), RSRC(src_min[n][2], src_max[n][2], 0, 0));
	}
	for (unsigned n = 0; n < 2; n++) {
		wr(ipa_regs.base + IPA_DST_RSRC_GRP_01(n), RSRC(dst_min[n][0], dst_max[n][0], dst_min[n][1], dst_max[n][1]));
		wr(ipa_regs.base + IPA_DST_RSRC_GRP_23(n), RSRC(dst_min[n][2], dst_max[n][2], dst_min[n][3], dst_max[n][3]));
	}
	/* Default and fragmented packets go to IPA v4.9 LAN consumer endpoint 11. */
	wr(ipa_regs.base + IPA_ROUTE, 0x1120056);
	settle();
	printf("mpss: ipa: IPA v4.9 hardware ready: QSB 8/%u, COMP_CFG written, idle 256, route %#x, "
	    "source groups 0/1/2 and destination groups 0/1/2/3 programmed\n", 16 | 120u << 16, 0x1120056);
}


/*
 * The IPA reaches memory through the application processors' SMMU (dt of Linux: iommus 0x480 and
 * 0x482 of apps_smmu), where a stream nobody matches faults, and the hypervisor grants no bypass
 * (tried on 24 October: the S2CR stayed "fault"). So, as the Wi-Fi's radio has (hakios.wifi.c,
 * radio_space_on(), where the formats and the order of programming are explained): a translation
 * context of our own, with the first free match register and the lowest free context, and page
 * tables of ours. The IPA, though, is shown memory as it is: one table of 2 MB blocks maps the
 * gigabyte of DDR from 0x80000000 (the shared memory, the modem's memory, our buffers) onto
 * itself, uncached, and one block the SoC's internal memory at 0x146a8000 (Linux's ipa_mem_data:
 * imem), as a device. Put back when the IPA is stopped (modem_ipa_smmu_off=1: not done at all).
 *
 * The hypervisor checks what is written to a match register against the masters it knows (the
 * device tree's "iommus" entries, stream and mask): on 24 October one register with stream 0x480
 * and the mask 0x2 (both streams at once) was refused -- the S2CR took, the SMR read back 0 --
 * while the Wi-Fi's register, whose mask 1 is the device tree's, was granted. The device tree
 * gives the IPA's streams the mask 0, so each takes a match register of its own, with the mask 0,
 * both sending to the one context.
 */
/* 19 November: with these two, the SMMU takes the IPA's streams the first time
 * ("THE IPA'S STREAMS GO THROUGH CONTEXT 7 OF THE SMMU"); with 0x480 and 0x482 it
 * refused them every time ("THE SMMU DID NOT TAKE WHAT WAS WRITTEN").  The platform's
 * own device tree says iommus 0x5c0 and 0x5c2 for the IPA. */
#define IPA_STREAM_DEFAULT      0x5c0u
#define IPA_STREAM_UC_DEFAULT   0x5c2u          /* the IPA's microcontroller: its own match register */
static uint32_t ipa_stream = IPA_STREAM_DEFAULT, ipa_stream_uc = IPA_STREAM_UC_DEFAULT;  /* dt: iommus of ipa_smmu_ap and ipa_smmu_uc */
#define IPA_SPACE_BASE          0x80000000ull   /* a gigabyte from here, as it is */
#define IPA_IMEM_DEFAULT        0x14600000u   /* the 2 MB block that holds the SoC internal memory (dt: qcom,msm-imem) */
static uint32_t ipa_imem = IPA_IMEM_DEFAULT;
static struct block apps_smmu = { "apps smmu", 0x15000000, 0x2000 };
static struct block apps_smmu_second = { "apps smmu", 0, 0x1000 };
static struct block apps_smmu_context = { "apps smmu, the IPA's context", 0, 0x1000 };
static struct block apps_smmu_context_uc = { "apps smmu, the IPA uC's context", 0, 0x1000 };
#define SMMU_SCR0               0x000
#define SMMU_IDR0               0x020
#define SMMU_IDR1               0x024
#define SMMU_SMR(n)             (0x800 + 4 * (n))
#define SMMU_S2CR(n)            (0xc00 + 4 * (n))
#define SMMU_SGFSR              0x048
#define SMMU_SGFSYNR0           0x050
#define SMMU_SGFSYNR1           0x054
#define SMMU_CBAR(n)            (4 * (n))
#define SMMU_CBAR_STAGE_1       (1u << 16 | 3u << 8 | 0xfu << 12)
#define SMMU_CBA2R(n)           (0x800 + 4 * (n))
#define SMMU_CBA2R_64_BIT       1
#define SMMU_CB_SCTLR           0x00
#define SMMU_CB_TCR2            0x10
#define SMMU_CB_TTBR0           0x20
#define SMMU_CB_TTBR1           0x28
#define SMMU_CB_TCR             0x30
#define SMMU_CB_MAIR0           0x38
#define SMMU_CB_MAIR1           0x3c
#define SMMU_CB_FSR             0x58
#define SMMU_CB_FAR             0x60
#define SMMU_CB_FSYNR0          0x68
#define SMMU_CB_TLBIASID        0x610
#define SMMU_CB_TLBSYNC         0x7f0
#define SMMU_CB_TLBSTATUS       0x7f4
#define SMMU_SCTLR_ON           (1u << 0 | 1u << 1 | 1u << 2 | 1u << 5 | 1u << 8 | 1u << 12)
#define SMMU_TCR_39_BITS        (25u | 1u << 8 | 1u << 10 | 3u << 12 | 1u << 23)
#define SMMU_TCR2               (1u | 1u << 4 | 7u << 15)
#define SMMU_MAIR0              0xf404ff44      /* 0 uncached, 1 cached, 2 device */
#define SMMU_FSR_ALL            0xc00001fe
#define IPA_BLOCK               (1ull | 0ull << 2 | 1ull << 6 | 2ull << 8 | 1ull << 10 | 1ull << 11)  /* a 2 MB block, uncached, RW, shared */
#define IPA_BLOCK_DEVICE        (1ull | 2ull << 2 | 1ull << 6 | 2ull << 8 | 1ull << 10 | 1ull << 11)
#define IPA_TABLE               3ull            /* a table entry of the root */
extern lck_mtx_t hakios_smmu_lock;
static struct {
	bool on;
	uint32_t page, pages, match, match_uc, context, context_uc, old_smr, old_s2cr, old_smr_uc, old_s2cr_uc, old_sctlr, old_sctlr_uc;
	vm_offset_t tables;                     /* three pages: the root, the DDR gigabyte's blocks, the SoC's */
} ipa_space;

static void
ipa_space_faults(const char *when)
{
	uint32_t status, global, status_uc = 0;

	if (!ipa_space.on) {
		return;
	}
	status = rd(apps_smmu_context.base + SMMU_CB_FSR);
	global = rd(apps_smmu.base + SMMU_SGFSR);
	if (ipa_space.context_uc != ~0u && apps_smmu_context_uc.base != 0) {
		status_uc = rd(apps_smmu_context_uc.base + SMMU_CB_FSR);
	}
	if ((status & SMMU_FSR_ALL) == 0 && (status_uc & SMMU_FSR_ALL) == 0 && global == 0) {
		printf("mpss: ipa: %s: the SMMU has refused the IPA nothing (contexts %u", when, ipa_space.context);
		if (ipa_space.context_uc != ~0u) {
			printf("/%u", ipa_space.context_uc);
		}
		printf(")\n");
		return;
	}
	tell("mpss: ipa: %s: THE SMMU HAS REFUSED A REQUEST OF THE IPA'S: context %u: status %#x, address %#llx, syndrome %#x; "
	    "uC context %u: status %#x, address %#llx, syndrome %#x; the SMMU as a whole: status %#x, syndromes %#x %#x\n", when,
	    ipa_space.context, status,
	    (uint64_t)rd(apps_smmu_context.base + SMMU_CB_FAR + 4) << 32 | rd(apps_smmu_context.base + SMMU_CB_FAR),
	    rd(apps_smmu_context.base + SMMU_CB_FSYNR0), ipa_space.context_uc, status_uc,
	    ipa_space.context_uc != ~0u && apps_smmu_context_uc.base != 0 ?
	        (uint64_t)rd(apps_smmu_context_uc.base + SMMU_CB_FAR + 4) << 32 | rd(apps_smmu_context_uc.base + SMMU_CB_FAR) : 0,
	    ipa_space.context_uc != ~0u && apps_smmu_context_uc.base != 0 ? rd(apps_smmu_context_uc.base + SMMU_CB_FSYNR0) : 0,
	    global, rd(apps_smmu.base + SMMU_SGFSYNR0), rd(apps_smmu.base + SMMU_SGFSYNR1));
	wr(apps_smmu_context.base + SMMU_CB_FSR, SMMU_FSR_ALL);
	if (ipa_space.context_uc != ~0u && apps_smmu_context_uc.base != 0) {
		wr(apps_smmu_context_uc.base + SMMU_CB_FSR, SMMU_FSR_ALL);
	}
}

static bool
ipa_space_on(void)
{
	bool used[256] = { false };
	bool split = option("modem_ipa_smmu_split");
	uint32_t scr0, idr0, idr1, matches, contexts, sees = 1u << 31 | ipa_stream, sees_uc = 1u << 31 | ipa_stream_uc;
	uint64_t *root, *ddr, *soc, ttbr, ttbr_uc = 0;

	if (ipa_space.on) {
		return true;
	}
	lck_mtx_lock(&hakios_smmu_lock);
	need(&apps_smmu);
	scr0 = rd(apps_smmu.base + SMMU_SCR0);
	idr0 = rd(apps_smmu.base + SMMU_IDR0);
	idr1 = rd(apps_smmu.base + SMMU_IDR1);
	matches = idr0 & 0xff;
	contexts = idr1 & 0xff;
	ipa_space.page = idr1 >> 31 ? 0x10000 : 0x1000;
	ipa_space.pages = 2u << (idr1 >> 28 & 7);
	if ((scr0 & 1u << 3) || 2 * ipa_space.pages * ipa_space.page != 0x100000) {
		lck_mtx_unlock(&hakios_smmu_lock);
		printf("mpss: ipa: the SMMU is not of the shape this knows (scr0 %#x, idr1 %#x)\n", scr0, idr1);
		return false;
	}
	ipa_space.match = ipa_space.match_uc = ~0u;
	ipa_space.context_uc = ~0u;
	for (uint32_t n = 0; n < matches && SMMU_SMR(n) < 0xc00; n++) {
		uint32_t smr = rd(apps_smmu.base + SMMU_SMR(n)), s2cr = rd(apps_smmu.base + SMMU_S2CR(n));

		if (smr >> 31) {
			used[s2cr & 0xff] = true;
		} else if (ipa_space.match == ~0u) {
			ipa_space.match = n;
			ipa_space.old_smr = smr;
			ipa_space.old_s2cr = s2cr;
		} else if (ipa_space.match_uc == ~0u) {
			ipa_space.match_uc = n;
			ipa_space.old_smr_uc = smr;
			ipa_space.old_s2cr_uc = s2cr;
		}
	}
	for (ipa_space.context = 0; ipa_space.context < contexts && used[ipa_space.context]; ipa_space.context++) {
	}
	if (split) {
		for (ipa_space.context_uc = 0; ipa_space.context_uc < contexts; ipa_space.context_uc++) {
			if (!used[ipa_space.context_uc] && ipa_space.context_uc != ipa_space.context) {
				break;
			}
		}
	}
	if (ipa_space.match == ~0u || ipa_space.match_uc == ~0u || ipa_space.context >= contexts ||
	    (split && ipa_space.context_uc >= contexts)) {
		lck_mtx_unlock(&hakios_smmu_lock);
		printf("mpss: ipa: the SMMU has not two match registers or enough contexts left\n");
		return false;
	}
	apps_smmu_second.phys = apps_smmu.phys + ipa_space.page;
	apps_smmu_context.phys = apps_smmu.phys + (ipa_space.pages + ipa_space.context) * ipa_space.page;
	need(&apps_smmu_second);
	need(&apps_smmu_context);
	ipa_space.old_sctlr = rd(apps_smmu_context.base + SMMU_CB_SCTLR);
	if (ipa_space.old_sctlr & 1) {
		lck_mtx_unlock(&hakios_smmu_lock);
		printf("mpss: ipa: context %u of the SMMU is switched on although no stream goes through it: left alone\n", ipa_space.context);
		return false;
	}
	if (split) {
		apps_smmu_context_uc.phys = apps_smmu.phys + (ipa_space.pages + ipa_space.context_uc) * ipa_space.page;
		need(&apps_smmu_context_uc);
		ipa_space.old_sctlr_uc = rd(apps_smmu_context_uc.base + SMMU_CB_SCTLR);
		if (ipa_space.old_sctlr_uc & 1) {
			lck_mtx_unlock(&hakios_smmu_lock);
			printf("mpss: ipa: uC context %u of the SMMU is switched on although no stream goes through it: left alone\n",
			    ipa_space.context_uc);
			return false;
		}
	}
	if (ipa_space.tables == 0 &&
	    kmem_alloc(kernel_map, &ipa_space.tables, 3 * 4096, KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		lck_mtx_unlock(&hakios_smmu_lock);
		return false;
	}
	root = (uint64_t *)ipa_space.tables;
	ddr = (uint64_t *)(ipa_space.tables + 4096);
	soc = (uint64_t *)(ipa_space.tables + 8192);
	bzero(root, 3 * 4096);
	for (unsigned i = 0; i < 512; i++) {
		ddr[i] = (IPA_SPACE_BASE + (uint64_t)i * 0x200000) | IPA_BLOCK;
	}
	soc[(ipa_imem >> 21) & 0x1ff] = ipa_imem | IPA_BLOCK_DEVICE;
	root[IPA_SPACE_BASE >> 30] = kvtophys((vm_offset_t)ddr) | IPA_TABLE;
	/* the rest of DDR (the phone has 6 or 8 GB from 0x80000000), as 1 GB blocks of the root: the data path's rings and
	 * buffers (hakios.ipa.c) are wherever the kernel's memory is */
	for (unsigned g = (IPA_SPACE_BASE >> 30) + 1; g < (IPA_SPACE_BASE >> 30) + 8; g++) {
		root[g] = ((uint64_t)g << 30) | IPA_BLOCK;
	}
	root[ipa_imem >> 30] = kvtophys((vm_offset_t)soc) | IPA_TABLE;
	FlushPoC_DcacheRegion(ipa_space.tables, 3 * 4096);
	settle();
	ttbr = kvtophys(ipa_space.tables) | (uint64_t)ipa_space.context << 48;
	if (split) {
		ttbr_uc = kvtophys(ipa_space.tables) | (uint64_t)ipa_space.context_uc << 48;
	}
	printf("mpss: ipa: THE SMMU IS ABOUT TO BE WRITTEN: context %u gets our tables (root %#llx: DDR from %#llx as it is, 1 GB, and "
	    "the SoC's memory at %#llx) and match registers %u and %u send streams %#x and %#x through it (before: smr %#x s2cr %#x, "
	    "smr %#x s2cr %#x, sctlr %#x)\n", ipa_space.context, ttbr & 0x0000fffffffff000ull, IPA_SPACE_BASE, ipa_imem, ipa_space.match,
	    ipa_space.match_uc, ipa_stream, ipa_stream_uc, ipa_space.old_smr, ipa_space.old_s2cr, ipa_space.old_smr_uc, ipa_space.old_s2cr_uc,
	    ipa_space.old_sctlr);
	wr(apps_smmu_context.base + SMMU_CB_SCTLR, 0);
	wr(apps_smmu_second.base + SMMU_CBA2R(ipa_space.context), SMMU_CBA2R_64_BIT);
	wr(apps_smmu_second.base + SMMU_CBAR(ipa_space.context), SMMU_CBAR_STAGE_1);
	wr(apps_smmu_context.base + SMMU_CB_TCR2, SMMU_TCR2);
	wr(apps_smmu_context.base + SMMU_CB_TCR, SMMU_TCR_39_BITS);
	wr(apps_smmu_context.base + SMMU_CB_TTBR0, (uint32_t)ttbr);
	wr(apps_smmu_context.base + SMMU_CB_TTBR0 + 4, (uint32_t)(ttbr >> 32));
	wr(apps_smmu_context.base + SMMU_CB_TTBR1, 0);
	wr(apps_smmu_context.base + SMMU_CB_TTBR1 + 4, 0);
	wr(apps_smmu_context.base + SMMU_CB_MAIR0, SMMU_MAIR0);
	wr(apps_smmu_context.base + SMMU_CB_MAIR1, 0);
	wr(apps_smmu_context.base + SMMU_CB_FSR, SMMU_FSR_ALL);
	wr(apps_smmu_context.base + SMMU_CB_TLBIASID, ipa_space.context);
	wr(apps_smmu_context.base + SMMU_CB_TLBSYNC, 1);
	for (unsigned ms = 0; rd(apps_smmu_context.base + SMMU_CB_TLBSTATUS) & 1; ms++) {
		if (ms == 100) {
			lck_mtx_unlock(&hakios_smmu_lock);
			printf("mpss: ipa: the SMMU does not finish forgetting old translations\n");
			return false;
		}
		sleep_ms(1);
	}
	wr(apps_smmu_context.base + SMMU_CB_SCTLR, SMMU_SCTLR_ON);
	if (split) {
		wr(apps_smmu_context_uc.base + SMMU_CB_SCTLR, 0);
		wr(apps_smmu_second.base + SMMU_CBA2R(ipa_space.context_uc), SMMU_CBA2R_64_BIT);
		wr(apps_smmu_second.base + SMMU_CBAR(ipa_space.context_uc), SMMU_CBAR_STAGE_1);
		wr(apps_smmu_context_uc.base + SMMU_CB_TCR2, SMMU_TCR2);
		wr(apps_smmu_context_uc.base + SMMU_CB_TCR, SMMU_TCR_39_BITS);
		wr(apps_smmu_context_uc.base + SMMU_CB_TTBR0, (uint32_t)ttbr_uc);
		wr(apps_smmu_context_uc.base + SMMU_CB_TTBR0 + 4, (uint32_t)(ttbr_uc >> 32));
		wr(apps_smmu_context_uc.base + SMMU_CB_TTBR1, 0);
		wr(apps_smmu_context_uc.base + SMMU_CB_TTBR1 + 4, 0);
		wr(apps_smmu_context_uc.base + SMMU_CB_MAIR0, SMMU_MAIR0);
		wr(apps_smmu_context_uc.base + SMMU_CB_MAIR1, 0);
		wr(apps_smmu_context_uc.base + SMMU_CB_FSR, SMMU_FSR_ALL);
		wr(apps_smmu_context_uc.base + SMMU_CB_TLBIASID, ipa_space.context_uc);
		wr(apps_smmu_context_uc.base + SMMU_CB_TLBSYNC, 1);
		for (unsigned ms = 0; rd(apps_smmu_context_uc.base + SMMU_CB_TLBSTATUS) & 1; ms++) {
			if (ms == 100) {
				lck_mtx_unlock(&hakios_smmu_lock);
				printf("mpss: ipa: the uC SMMU context does not finish forgetting old translations\n");
				return false;
			}
			sleep_ms(1);
		}
		wr(apps_smmu_context_uc.base + SMMU_CB_SCTLR, SMMU_SCTLR_ON);
	}
	ipa_space.on = true;
	wr(apps_smmu.base + SMMU_S2CR(ipa_space.match), ipa_space.context);
	wr(apps_smmu.base + SMMU_SMR(ipa_space.match), sees);
	wr(apps_smmu.base + SMMU_S2CR(ipa_space.match_uc), split ? ipa_space.context_uc : ipa_space.context);
	wr(apps_smmu.base + SMMU_SMR(ipa_space.match_uc), sees_uc);
	if (rd(apps_smmu.base + SMMU_SMR(ipa_space.match)) != sees ||
	    (rd(apps_smmu.base + SMMU_S2CR(ipa_space.match)) & 0x300ff) != ipa_space.context ||
	    rd(apps_smmu.base + SMMU_SMR(ipa_space.match_uc)) != sees_uc ||
	    (rd(apps_smmu.base + SMMU_S2CR(ipa_space.match_uc)) & 0x300ff) != (split ? ipa_space.context_uc : ipa_space.context) ||
	    !(rd(apps_smmu_context.base + SMMU_CB_SCTLR) & 1) || rd(apps_smmu_context.base + SMMU_CB_TTBR0) != (uint32_t)ttbr ||
	    (split && (!(rd(apps_smmu_context_uc.base + SMMU_CB_SCTLR) & 1) ||
		rd(apps_smmu_context_uc.base + SMMU_CB_TTBR0) != (uint32_t)ttbr_uc))) {
		lck_mtx_unlock(&hakios_smmu_lock);
		printf("mpss: ipa: THE SMMU DID NOT TAKE WHAT WAS WRITTEN: streams %#x and %#x are not both going through contexts %u/%u "
		    "(smr %#x s2cr %#x, smr %#x s2cr %#x, sctlr %#x/%#x)\n", ipa_stream, ipa_stream_uc, ipa_space.context,
		    ipa_space.context_uc, rd(apps_smmu.base + SMMU_SMR(ipa_space.match)), rd(apps_smmu.base + SMMU_S2CR(ipa_space.match)),
		    rd(apps_smmu.base + SMMU_SMR(ipa_space.match_uc)), rd(apps_smmu.base + SMMU_S2CR(ipa_space.match_uc)),
		    rd(apps_smmu_context.base + SMMU_CB_SCTLR), split ? rd(apps_smmu_context_uc.base + SMMU_CB_SCTLR) : 0);
		return false;
	}
	lck_mtx_unlock(&hakios_smmu_lock);
	tell("mpss: ipa: THE IPA'S STREAMS GO THROUGH CONTEXTS %u/%u OF THE SMMU, with our tables (match registers %u and %u)\n",
	    ipa_space.context, split ? ipa_space.context_uc : ipa_space.context, ipa_space.match, ipa_space.match_uc);
	return true;
}

static void
ipa_space_off(void)
{
	if (!ipa_space.on) {
		return;
	}
	ipa_space_faults("at the end");
	lck_mtx_lock(&hakios_smmu_lock);
	wr(apps_smmu.base + SMMU_SMR(ipa_space.match), ipa_space.old_smr);
	wr(apps_smmu.base + SMMU_S2CR(ipa_space.match), ipa_space.old_s2cr);
	wr(apps_smmu.base + SMMU_SMR(ipa_space.match_uc), ipa_space.old_smr_uc);
	wr(apps_smmu.base + SMMU_S2CR(ipa_space.match_uc), ipa_space.old_s2cr_uc);
	wr(apps_smmu_context.base + SMMU_CB_SCTLR, ipa_space.old_sctlr);
	if (ipa_space.context_uc != ~0u) {
		wr(apps_smmu_context_uc.base + SMMU_CB_SCTLR, ipa_space.old_sctlr_uc);
	}
	lck_mtx_unlock(&hakios_smmu_lock);
	ipa_space.on = false;
	printf("mpss: ipa: the IPA's streams and contexts %u/%u of the SMMU are put back as they were found\n",
	    ipa_space.context, ipa_space.context_uc == ~0u ? ipa_space.context : ipa_space.context_uc);
	ipa_space.context_uc = ~0u;
}

static void
ipa_gsi_configure(void)
{
	struct block gsi = { "gsi", 0x01e04000, 0x1000 };
	static const struct { uint32_t off, val; } backpressure[] = {
		{ 0xa0, 0xfffffffe }, { 0xa4, 0xffffffff },
		{ 0xa8, 0xffffffbf }, { 0xac, 0xffffffff },
		{ 0xb0, 0xffffefff }, { 0xb4, 0xffffffff },
		{ 0xb8, 0xffffefff }, { 0xbc, 0xffffffff },
		{ 0xc0, 0x00000000 }, { 0xc4, 0x00000000 },
		{ 0xc8, 0xf9ffffff }, { 0xcc, 0xffffffff },
		{ 0xd0, 0xf9ffffff }, { 0xd4, 0xffffffff },
		{ 0xd8, 0xffffffff }, { 0xdc, 0xfffffffe },
		{ 0xe0, 0xffffffff }, { 0xe4, 0xffffefff },
		{ 0xe8, 0xffffffff }, { 0xec, 0xffffdfff },
		{ 0xf0, 0xffffffff }, { 0xf4, 0xff03ffff },
	};
	static const struct { uint32_t off, val; } iep[] = {
		{ 0x400, 1 }, { 0x404, 5 }, { 0x408, 17 },
		{ 0x418, 2 }, { 0x41c, 14 }, { 0x420, 11 },
		{ 0x424, 3 }, { 0x428, 4 }, { 0x42c, 6 },
		{ 0x430, 8 }, { 0x434, 9 }, { 0x438, 10 },
		{ 0x43c, 13 }, { 0x440, 16 }, { 0x444, 12 },
		{ 0x448, 15 }, { 0x44c, 7 },
	};

	need(&gsi);
	if (gsi.base == 0) {
		printf("mpss: ipa: the GSI configuration window did not map\n");
		return;
	}
	wr(gsi.base + 0x1c, 0);
	wr(gsi.base + 0x18, ipa_regs_base - 0x40000);
	for (unsigned n = 0; n < sizeof(backpressure) / sizeof(backpressure[0]); n++) {
		wr(gsi.base + backpressure[n].off, backpressure[n].val);
	}
	for (unsigned n = 0; n < sizeof(iep) / sizeof(iep[0]); n++) {
		wr(gsi.base + iep[n].off, iep[n].val);
	}
	settle();
	printf("mpss: ipa: GSI peripheral base, backpressure matrix and IEPs configured before firmware start\n");
}

static bool
ipa_firmware_load(void)
{
	const uint8_t *header, *segment_file[8] = { NULL };
	uint64_t header_size = 0, segment_size[8] = { 0 }, answer = ~0ull;
	uint64_t header_external_phys = 0, header_phys = 0;
	volatile uint8_t *header_external = NULL;
	struct elf_segment segments[8];
	volatile uint8_t *memory;
	vm_offset_t page = 0, ipa_fw_page = 0;
	uint32_t count, loaded = 0, size;
	uint64_t highest = 0;
	int32_t result;
	bool ok = false, uc_ready = false;
	bool segment_owned[8] = { false };  /* allocated by root_file(), not embedded image bytes */

	bc(20);
	PE_parse_boot_argn("modem_ipa_fw_at", &ipa_fw_memory, sizeof(ipa_fw_memory));
	PE_parse_boot_argn("modem_ipa_regs", &ipa_regs_base, sizeof(ipa_regs_base));
	ipa_regs.phys = ipa_regs_base;
	ipa_regs.base = 0;                       /* so need() maps it: a physical address here is a data abort */
	PE_parse_boot_argn("modem_ipa_sram", &ipa_sram_base, sizeof(ipa_sram_base));
	ipa_sram.phys = ipa_sram_base;
	ipa_sram.base = 0;
	ipa_fw_size = ipa_fw_memory == 0x8e700000ull ? 0x1a000u : 0xa000u;
	{
		uint64_t given = 0;

		if (PE_parse_boot_argn("modem_ipa_fw_size", &given, sizeof(given)) && given != 0) {
			ipa_fw_size = (uint32_t)given;
		}
	}
	if (option("modem_ipa_fw_alloc")) {
		if (kmem_alloc_contig(kernel_map, &ipa_fw_page, round_page(ipa_fw_size), PAGE_MASK, 0x3ffffu, 0,
		    KMA_KOBJECT | KMA_ZERO | KMA_DATA | KMA_LOMEM, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
			printf("mpss: %u: no memory below 4 GB for the IPA's firmware\n", step);
			goto out;
		}
		ipa_fw_memory = kvtophys(ipa_fw_page);
		printf("mpss: %u: the IPA's firmware is in our memory at %#llx\n", step, (unsigned long long)ipa_fw_memory);
	}
	announce("turn the IPA's clock on (RPMh), load the IPA's firmware (image 15) into its memory and have TrustZone start it, as "
	    "Android does before the modem");
	printf("mpss: %u: the IPA's image goes at %#llx (%#x bytes allowed)\n", step, (unsigned long long)ipa_fw_memory, ipa_fw_size);
	if (!option("modem_ipa_clk_off") && !ipa_clock(true)) {
		printf("mpss: %u: the IPA's clock is not on: its firmware is not loaded (a start without the clock ends the kernel)\n", step);
		goto out;
	}
	bc(21);
	if (!option("modem_ipa_smmu_off") && !option("modem_ipa_smmu_after")) {
		ipa_space_on();
	}
	bc(22);
	char fw[80];
	{
		/* the IPA's firmware file is SoC-specific (dt: qcom,firmware-name of qcom,ipa_fws; "yupik_ipa_fws"
		 * on the first phone, something else on another SoC); soc_ipa_fw= overrides the name.
		 * fw is declared outside, so that the segments are looked for under the same name. */
		char path[96];

		strlcpy(fw, "ipa_fws", sizeof(fw));        /* mars: /vendor/firmware/ipa_fws.mdt */
		PE_parse_boot_argn("soc_ipa_fw", fw, sizeof(fw));
		snprintf(path, sizeof(path), "image/%s.mdt", fw);
		header = image_file(path, &header_size);
		if (header == NULL) {
			printf("mpss: %u: no fw/%s: the IPA's firmware is not loaded\n", step, path);
			return false;
		}
	}
	count = header_size >= 52 ? header[44] | header[45] << 8 : 0;
	if (memcmp(header, "\177ELF\1", 5) != 0 || count == 0 || count > 8 || 52 + 32 * count > header_size) {
		printf("mpss: %u: %s.mdt is not such a header (%u segments)\n", step, fw, count);
		goto out;
	}
	/* (the image is relocatable, bit 27 of the flags: its addresses count from the lowest, which goes at the region's start) */
	for (uint32_t i = 0; i < count; i++) {
		memcpy(&segments[i], header + 52 + 32 * i, 32);
		segments[i].paddr64 = segments[i].paddr;
	}
	{
		uint32_t lowest = ~0u;
		bool relocatable = false;

		for (uint32_t i = 0; i < count; i++) {
			if (segments[i].type == 1 && !MDT_HASH(segments[i].flags) && segments[i].memory_size != 0) {
				relocatable |= (segments[i].flags & (1u << 27)) != 0;
				lowest = segments[i].paddr64 < lowest ? segments[i].paddr64 : lowest;
			}
		}
		if (relocatable && lowest != ~0u) {
			for (uint32_t i = 0; i < count; i++) {
				segments[i].paddr64 = segments[i].paddr64 - lowest + ipa_fw_memory;
			}
		}
	}
	for (uint32_t i = 0; i < count; i++) {
		char name[48];

		if (segments[i].type != 1 || MDT_HASH(segments[i].flags) || segments[i].memory_size == 0) {
			continue;
		}
		if (segments[i].paddr64 < ipa_fw_memory || segments[i].paddr64 + segments[i].memory_size > ipa_fw_memory + ipa_fw_size) {
			printf("mpss: %u: the IPA's segment %u (%#llx, %#x bytes) is not within its memory\n", step, i,
			    (unsigned long long)segments[i].paddr64, segments[i].memory_size);
			goto out;
		}
		if (segments[i].file_size != 0) {
			snprintf(name, sizeof(name), "image/%s.b%02u", fw, i);
			/* Prefer fw/ from the image travelling with the kernel; fall back to the root. */
			segment_file[i] = hakios_image_file("fw", name, &segment_size[i], NULL);
			if (segment_file[i] == NULL) {
				segment_file[i] = root_file(name, &segment_size[i]);
				segment_owned[i] = segment_file[i] != NULL;
			}
			if (segment_file[i] == NULL || segment_size[i] != segments[i].file_size) {
				printf("mpss: %u: fw/%s: %s\n", step, name, segment_file[i] == NULL ? "not there" : "not the size the header says");
				goto out;
			}
		}
		if (segments[i].paddr64 + segments[i].memory_size > highest) {
			highest = segments[i].paddr64 + segments[i].memory_size;
		}
		loaded++;
	}
	size = ((highest + 0xfff) & ~0xfffu) - ipa_fw_memory;
	if (option("modem_ipa_sizes") || option("modem_ipa_mem_full")) {
		size = ipa_fw_size;               /* the region the DT gives the IPA's firmware, as pil does */
	}
	printf("mpss: %u: the IPA's image: %u segments to load, %#x bytes from %#llx\n", step, loaded, size, (unsigned long long)ipa_fw_memory);
	if (option("modem_ipa_load_only")) {
		printf("mpss: %u: the IPA's segments are read; nothing of the IPA is written (modem_ipa_load_only)\n", step);
		goto out;
	}
	/*
	 * The whole of the metadata, not one page of it: the IPA's .mdt keeps its table of hashes at 0x1000
	 * (its header is 0xd4 bytes long), so a page's worth holds the header and nothing but zeros where the
	 * hashes are -- and TrustZone, which hashes the image in DDR against them, resets the SoC instead of
	 * answering when they do not match. The modem's .mdt has its hashes right behind the header, which is
	 * why one page was enough there and went unnoticed.
	 */
	bc(23);
	if (kmem_alloc(kernel_map, &page, round_page(header_size), KMA_KOBJECT | KMA_ZERO | KMA_DATA,
	    VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		goto out;
	}
	memcpy((void *)page, header, header_size);
	header_phys = kvtophys(page);
	if (PE_parse_boot_argn("modem_ipa_header_at", &header_external_phys, sizeof(header_external_phys)) &&
	    header_external_phys != 0) {
		header_external = (volatile uint8_t *)ml_io_map_unmappable(header_external_phys, round_page(header_size), VM_WIMG_IO);
		if (header_external == NULL) {
			printf("mpss: %u: the IPA header's external buffer did not map\n", step);
			goto out;
		}
		for (size_t at = 0; at < header_size; at++) {
			header_external[at] = header[at];
		}
		header_phys = header_external_phys;
		printf("mpss: %u: the IPA header is in the external buffer at %#llx\n", step,
		    (unsigned long long)header_phys);
	}
	if (option("modem_ipa_header_io")) {
		vm_offset_t io = ml_io_map_unmappable(kvtophys(page), round_page(header_size), VM_WIMG_IO);

		if (io == 0) {
			printf("mpss: %u: the IPA header's non-cacheable mapping did not map\n", step);
			goto out;
		}
		for (size_t at = 0; at < header_size; at++) {
			((volatile uint8_t *)io)[at] = header[at];
		}
		ml_io_unmap(io, round_page(header_size));
		printf("mpss: %u: the IPA header was also written through a non-cacheable mapping\n", step);
	}
	for (vm_offset_t line = page; line < page + round_page(header_size); line += 64) {
		__asm__ volatile ("dc civac, %0" : : "r" (line));
	}
	settle();
	printf("mpss: %u: the IPA's header and its %u bytes of hashes are in a buffer of %u bytes at %#llx\n", step,
	    (unsigned)(header_size > 0xd4 ? header_size - 0xd4 : 0), (unsigned)round_page(header_size),
	    (unsigned long long)header_phys);
	bc(24);
	if (!option("modem_ipa_raw") && !option("modem_ipa_after")) {
		/*
		 * Before the microcontroller is asked for, as Android does it: its local memory (the canaries, the modem's
		 * processing contexts) and the hardware (QSB, the Qtime timers, the resource groups, the default route).
		 * Doing this after the start is what the runs of 19 November did, and each of them took the phone down in
		 * the step after.
		 */
		if (!option("modem_ipa_mem_off")) {
			need(&ipa_regs);
			ipa_shared_mem = rd(ipa_regs.base + 0x54);
			ipa_mem_offset = 8 * (ipa_shared_mem >> 16);
			printf("mpss: ipa: shared memory %#x before TrustZone (offset %u, %u bytes)\n", ipa_shared_mem,
			    ipa_mem_offset, 8 * (ipa_shared_mem & 0xffff));
			ipa_memory_init();
		}
		if (option("modem_ipa_init_hw")) {
			tell("mpss: ipa: hardware version %#x; applying Android's BCR/CLKON setup\n", rd(ipa_regs.base + 0x34));
			wr(ipa_regs.base + 0x1d0, 0x39);       /* IPA_BCR_REG_VAL_v4_0 */
			wr(ipa_regs.base + 0x44, 0x30000000u); /* open_global_2x_clk | open_global */
		}
		ipa_hardware_init();
	}
	if (option("modem_ipa_no_init")) {
		printf("mpss: %u: stopped before TrustZone is handed the IPA's header (modem_ipa_no_init)\n", step);
		goto out;
	}
	if (option("modem_ipa_no_init")) {
		printf("mpss: %u: stopped before TrustZone is handed the IPA's header (modem_ipa_no_init)\n", step);
		goto out;
	}
	if (option("modem_ipa_uc_zero")) {
		need(&ipa_sram);
		if (ipa_sram.base == 0) {
			printf("mpss: %u: the uC SRAM window did not map for the pre-start clear\n", step);
			goto out;
		}
		for (uint32_t at = 0; at < 0x3000; at += 4) {
			wr(ipa_sram.base + ipa_mem_offset + at, 0);
		}
		settle();
		printf("mpss: %u: the IPA local SRAM was cleared before TrustZone start\n", step);
	}
	if (option("modem_ipa_gsi_regs")) {
		ipa_gsi_configure();
	}
	bc(25);
	bc(11);
	printf("mpss: %u: HANDING TRUSTZONE THE IPA'S HEADER\n", step);
	if (option("modem_ipa_shutdown_first")) {
		uint64_t shut = 0;
		int shut_result = scm("to shut the IPA down before its image is taken", SCM_PAS_SHUTDOWN, SCM_ONE_VALUE,
		    pas_ipa, 0, 0, 0, &shut);

		printf("mpss: %u: the IPA was asked to be shut down first: the call returns %d, its answer is %#llx\n", step,
		    shut_result, shut);
	}
	result = scm("to take the IPA's header", SCM_PAS_INIT_IMAGE, SCM_VALUE_AND_BUFFER, pas_ipa,
	    header_phys,
	    option("modem_ipa_sizes") ? (uint32_t)header_size : 0, 0, &answer);
	if (result != 0 || answer != 0) {
		printf("mpss: %u: TRUSTZONE DOES NOT TAKE THE IPA'S HEADER (%d, %#llx)\n", step, result, answer);
		goto out;
	}
	if (option("modem_ipa_no_mem")) {
		printf("mpss: %u: stopped after the header was taken (modem_ipa_no_mem)\n", step);
		goto out;
	}
	if (option("modem_ipa_no_mem")) {
		printf("mpss: %u: stopped after the header was taken (modem_ipa_no_mem)\n", step);
		goto out;
	}
	bc(12);
	printf("mpss: %u: TELLING TRUSTZONE WHERE THE IPA'S IMAGE GOES (%#llx, %#x)\n", step, (unsigned long long)ipa_fw_memory, size);
	result = scm("where the IPA's image will be", SCM_PAS_MEM_SETUP, SCM_THREE_VALUES, pas_ipa, ipa_fw_memory, size, 0, &answer);
	if (result != 0 || answer != 0) {
		printf("mpss: %u: TRUSTZONE DOES NOT TAKE THE IPA'S PLACE (%d, %#llx)\n", step, result, answer);
		goto out;
	}
	if (option("modem_ipa_no_write")) {
		printf("mpss: %u: stopped after the place was told (modem_ipa_no_write)\n", step);
		goto out;
	}
	if (option("modem_ipa_no_write")) {
		printf("mpss: %u: stopped after the place was told (modem_ipa_no_write)\n", step);
		goto out;
	}
	bc(14);
	printf("mpss: %u: WRITING %#x BYTES INTO %#llx\n", step, size, (unsigned long long)ipa_fw_memory);
	memory = (volatile uint8_t *)ml_io_map_unmappable(ipa_fw_memory, size,
	    option("modem_ipa_fw_io") ? VM_WIMG_IO : VM_WIMG_WCOMB);
	if (memory == NULL) {
		goto out;
	}
	for (uint32_t i = 0; i < count; i++) {
		uint32_t at = (uint32_t)(segments[i].paddr64 - ipa_fw_memory);

		if (segments[i].type != 1 || MDT_HASH(segments[i].flags) || segments[i].memory_size == 0) {
			continue;
		}
		for (uint32_t b = 0; b < segments[i].memory_size; b++) {
			memory[at + b] = b < segments[i].file_size ? segment_file[i][b] : 0;
		}
	}
	bc(16);
	settle();
	{
		volatile uint32_t *w = (volatile uint32_t *)memory;
		uint32_t r0 = w[0], r1 = w[1], r2 = w[2], r3 = w[3];

		printf("mpss: %u: the image at %#llx reads back %08x %08x %08x %08x; the header begins %02x %02x %02x %02x\n",
		    step, (unsigned long long)ipa_fw_memory, r0, r1, r2, r3, header[0], header[1], header[2], header[3]);
	}
	ml_io_unmap((vm_offset_t)memory, size);
	if (option("modem_ipa_no_auth")) {
		printf("mpss: %u: stopped before the start (modem_ipa_no_auth)\n", step);
		goto out;
	}
	if (option("modem_ipa_no_auth")) {
		printf("mpss: %u: stopped before the start (modem_ipa_no_auth)\n", step);
		goto out;
	}
	if (option("modem_ipa_qdss")) {
		if (!mailbox_send("{class: clock, res: qdss, val: 1}")) {
			printf("mpss: %u: the always-on processor did not take the qdss vote; going on all the same\n", step);
		}
	}
	bc(17);
	{
		/* A wait the runner can see: the log is fetched by polling, and a reset takes the
		 * loader's buffer with it, so the last lines before the auth would be lost. */
		unsigned wait_ms = 0;

		if (PE_parse_boot_argn("modem_ipa_wait", &wait_ms, sizeof(wait_ms)) && wait_ms != 0) {
			if (wait_ms > 60000) {
				wait_ms = 60000;
			}
			printf("mpss: %u: waiting %u ms before the IPA is asked to start (modem_ipa_wait)\n", step, wait_ms);
			delay(wait_ms * 1000);
			printf("mpss: %u: the wait is over; the IPA is asked to start now\n", step);
		}
	}
	if (option("modem_ipa_revote_pre") && !option("modem_ipa_clk_off")) {
		tell("mpss: %u: re-voting the IPA's clock and buses immediately before TrustZone starts it\n", step);
		ipa_clock(true);
	}
	printf("mpss: %u: ASKING TRUSTZONE TO START THE IPA\n", step);
	result = scm("to authenticate the IPA's image and start it", SCM_PAS_AUTH_AND_RESET, SCM_ONE_VALUE, pas_ipa, 0, 0, 0, &answer);
	if (result != 0 || answer != 0) {
		printf("mpss: %u: TRUSTZONE DOES NOT START THE IPA'S FIRMWARE (%d, %#llx)\n", step, result, answer);
		goto out;
	}
	bc(18);
	tell("mpss: %u: THE IPA'S FIRMWARE IS LOADED AND STARTED (image 15, %u segments)\n", step, loaded);
	{
		uint32_t hold = 0;

		/* TrustZone said the IPA is started. If the machine goes down now, it is the IPA's own
		 * microcontroller (or the bus it is behind) and not anything this driver does afterwards. */
		if (PE_parse_boot_argn("modem_ipa_hold", &hold, sizeof(hold)) && hold != 0) {
			uint32_t ms = hold > 60000 ? 60000 : hold;

			printf("mpss: %u: THE IPA IS STARTED; this driver now does nothing at all for %u ms\n", step, ms);
			for (uint32_t waited = 0; waited < ms; waited += 100) {
				delay(100000);
			}
			printf("mpss: %u: the %u ms of doing nothing after the IPA started are over: the machine lived\n", step, ms);
		}
	}
	if (option("modem_ipa_smmu_after") && !option("modem_ipa_smmu_off")) {
		printf("mpss: %u: the IPA runs; its streams are put through the SMMU now (modem_ipa_smmu_after)\n", step);
		ipa_space_on();
	}
	if (option("modem_ipa_reclock")) {
		tell("mpss: %u: re-voting the IPA's clock and buses after TrustZone's start\n", step);
		ipa_clock(true);
	}
	if (option("modem_ipa_no_check")) {
		printf("mpss: %u: the IPA is started; its instruction memory is not read back (modem_ipa_no_check)\n", step);
		goto out;
	}
	if (option("modem_ipa_da")) {
		/* Vendor ipa3_uc_interface_init(): a 128-byte direct window, not an address/data pair; read-only here. */
		uint32_t da[8];

		need(&ipa_regs);
		if (ipa_regs.base == 0) {
			printf("mpss: %u: the IPA's direct-access window did not map\n", step);
			goto out;
		}
		for (unsigned i = 0; i < 8; i++) {
			da[i] = rd(ipa_regs.base + 0x7000 + 4 * i);
		}
		tell("mpss: ipa: direct access 0x7000: %08x %08x %08x %08x %08x %08x %08x %08x\n",
		    da[0], da[1], da[2], da[3], da[4], da[5], da[6], da[7]);
		if (option("modem_ipa_uc_wait")) {
			bool ready = false;
			unsigned waited_ms = 0;

			for (unsigned waited = 0; waited < 1000; waited++) {
				da[3] = rd(ipa_regs.base + 0x7000 + 12);
				if ((da[3] & 0xffu) == 1u) {
					ready = true;
					break;
				}
				waited_ms += 10;
				sleep_ms(10);
			}
			tell("mpss: ipa: uC INIT_COMPLETED %s after %u ms (responseOp %#x)\n", ready ? "received" : "not received",
			    waited_ms, da[3] & 0xffu);
		}
		if (option("modem_ipa_da_only")) {
			ok = true;
			goto out;
		}
	}
	if (option("modem_ipa_after") && !option("modem_ipa_raw")) {
		/*
		 * After the microcontroller runs, as Android does it: 0x54 only holds the local memory's offset once the
		 * microcontroller has written it, and with the window mapped at the device tree's 0x84000 there is no
		 * reason for this to take the bus down.
		 */
		ipa_memory_init();
		ipa_hardware_init();
	}
	/*
	 * Whether TrustZone has copied the segments where the image says they run (their virtual addresses:
	 * GSI's instruction memory at 0x1e1f000 and the microcontroller's at 0x1e81000, both in the IPA's
	 * register space) is checked by reading them back: the GSI's status bit alone does not prove its
	 * firmware runs (24 October: the modem's IPA_CTL task never answers, as if GSI answered nothing).
	 */
	for (uint32_t i = 0; i < count; i++) {
		if (segments[i].type == 1 && !MDT_HASH(segments[i].flags) && segment_file[i] != NULL && segments[i].file_size >= 16 &&
		    segments[i].vaddr >= 0x01e00000u && segments[i].vaddr < 0x01f00000u) {
			struct block iram = { "ipa iram", segments[i].vaddr & ~0xfffu, 0x8000 };
			uint32_t n = segments[i].file_size < 256 ? segments[i].file_size : 256, same = 0, first[4];

			need(&iram);
			for (uint32_t at = 0; at < n; at += 4) {
				uint32_t ours = rd(iram.base + (segments[i].vaddr & 0xfff) + at), file;

				memcpy(&file, segment_file[i] + at, 4);
				same += ours == file ? 4 : 0;
				if (at < 16) {
					first[at / 4] = ours;
				}
			}
			tell("mpss: %u: the IPA's segment %u at %#x: %u of the first %u bytes read back as the file has them (%s); it begins %#x %#x %#x %#x\n",
			    step, i, segments[i].vaddr, same, n, same == n ? "TRUSTZONE HAS PUT IT THERE" : "NOT WHAT TRUSTZONE WAS GIVEN",
			    first[0], first[1], first[2], first[3]);
		}
	}
	{
		struct block gsi = { "gsi", 0x01e04000, 0xc000 };       /* GSI_CFG at 0, MCS_CFG at 0xb000 (the panic of cycle 26: 0x1000 mapped) */

		need(&gsi);
		need(&gsi_ee0);
		tell("mpss: %u: GSI_CFG %#x (bit 0 GSI enable, 1 MCS enable, 2 double MCS clock, 3 uC is MCS, 4 power collapse, 5 bypass matrix off, "
		    "[11:8] sleep clock divider), MCS_CFG %#x (bit 0: the sequencer runs), STATUS %#x, ERROR_LOG %#x\n", step, rd(gsi.base + 0), rd(gsi.base + 0xb000),
		    rd(gsi_ee0.base + 0), rd(gsi_ee0.base + 0x200));
		if (option("modem_ipa_gsi_enable")) {
			/*
			 * What Android's gsi_enable_fw() writes when the firmware was put into the instruction memory by hand
			 * rather than by TrustZone (GSI 2.5 and later): the sequencer on, then GSI on with the doubled
			 * sequencer clock and the sleep clock divided by 2. TrustZone's start is supposed to do the same.
			 */
			wr(gsi.base + 0xb000, 1);
			wr(gsi.base + 0, 1u | 1u << 2 | 2u << 8 | (option("modem_ipa_gsi_uc_mcs") ? 1u << 3 : 0));
			settle();
			need(&gsi_ee0);
			tell("mpss: %u: GSI enabled by hand: GSI_CFG %#x, MCS_CFG %#x, status %#x\n", step, rd(gsi.base + 0), rd(gsi.base + 0xb000),
			    rd(gsi_ee0.base + 0));
		}
	}
	if (option("modem_ipa_smmu_check")) {
		ipa_space_faults("after the firmware start");
	}
	if (option("modem_ipa_sram_probe")) {
		need(&ipa_sram);
		if (ipa_sram.base == 0) {
			printf("mpss: ipa: the SRAM window did not map for the write/read probe\n");
			goto out;
		}
		volatile uint32_t *word = (volatile uint32_t *)(ipa_sram.base + ipa_mem_offset + 0x40);
		uint32_t before = *word;

		*word = 0x12345678;
		__asm__ volatile ("dsb sy" ::: "memory");
		tell("mpss: ipa: SRAM +0x40 write/read: %#x -> %#x%s\n", before, *word,
		    *word == 0x12345678 ? " (writable)" : " (WRITE DID NOT STICK)");
		*word = before;
		__asm__ volatile ("dsb sy" ::: "memory");
	}
	sleep_ms(50);
	{
		uint32_t response = 0;

		for (unsigned waited = 0; waited < 100; waited++) {
			response = rd(ipa_sram.base + ipa_mem_offset + 0x0c);
			if ((response & 0xff) == 1) {
				uc_ready = true;
				break;
			}
			sleep_ms(10);
		}
		printf("mpss: ipa: microcontroller response %#x (%s)\n", response & 0xff,
		    uc_ready ? "ready" : "NOT READY");
		if (!uc_ready) {
			for (uint32_t at = 0; at < 0x90; at += 16) {
				printf("mpss: ipa: uC +%#04x: %08x %08x %08x %08x\n", at,
				    rd(ipa_sram.base + ipa_mem_offset + at), rd(ipa_sram.base + ipa_mem_offset + at + 4),
				    rd(ipa_sram.base + ipa_mem_offset + at + 8), rd(ipa_sram.base + ipa_mem_offset + at + 12));
			}
			printf("mpss: ipa: the uC is not ready before the modem; table initialization will be deferred\n");
		}
	}
	if (option("modem_ipa_stop_after_uc")) {
		printf("mpss: ipa: stopped after uC readiness (modem_ipa_stop_after_uc)\n");
		return false;
	}
	if (!option("modem_ipa_quiet")) {
		ipa_status("after its firmware's start");
	}
	if (option("modem_ipa_uc_dump")) {
		/*
		 * The microcontroller's own area of the IPA's local memory: its shared words at 0 and its information at
		 * 0x80. Android waits on the uC through an interrupt (`ipa3_uc_init`); without that interrupt, whether it
		 * ever says it is up can only be seen here.
		 */
		need(&ipa_sram);
		for (uint32_t at = 0; at < 0x90; at += 16) {
			tell("mpss: %u: the IPA's uC words +%#04x: %08x %08x %08x %08x\n", step, at,
			    rd(ipa_sram.base + ipa_mem_offset + at + 0), rd(ipa_sram.base + ipa_mem_offset + at + 4),
			    rd(ipa_sram.base + ipa_mem_offset + at + 8), rd(ipa_sram.base + ipa_mem_offset + at + 12));
		}
	}
	printf("mpss: ipa: AP setup choice: raw %d, data off %d, forced pre-data %d, uC ready %d, after %d\n",
	    option("modem_ipa_raw"), option("modem_ipa_data_off"), option("modem_ipa_force_pre_data"),
	    uc_ready, option("modem_ipa_after"));
	if (!option("modem_ipa_raw")) {
		/* Normally the modem starts the uC before the AP data path is built. Low DMA pages can be
		 * preallocated with modem_ipa_pre_data; only the tables then wait for the uC. */
		if (option("modem_ipa_data_off")) {
			ipa_tables_deferred = false;
		} else if (option("modem_ipa_force_pre_data")) {
			/* Android completes the AP pipes and tables before INIT_DRIVER. */
			bool setup_ok = hakios_ipa_data_setup(false);

			printf("mpss: ipa: forced pre-modem data setup %s\n", setup_ok ? "succeeded" : "FAILED");
			if (!setup_ok) {
				ipa_tables_deferred = true;
			} else if (!modem_native_bridge && !option("modem_ipa_no_attach")) {
				hakios_cell_attach();
			}
		} else if (uc_ready && !modem_native_bridge && !option("modem_ipa_after")) {
			if (hakios_ipa_data_setup(false) && !modem_native_bridge && !option("modem_ipa_no_attach")) {
				hakios_cell_attach();
			}
		} else if (option("modem_ipa_pre_data")) {
			if (hakios_ipa_data_setup(true)) {
				ipa_tables_deferred = true;
				if (!modem_native_bridge && !option("modem_ipa_no_attach")) {
					hakios_cell_attach();
				}
			}
		} else {
			ipa_tables_deferred = true;
			printf("mpss: ipa: the AP channels, endpoints and tables will be initialized after the modem starts the uC\n");
		}
	}
	ok = true;
out:
	if (header_external != NULL) {
		ml_io_unmap((vm_offset_t)header_external, round_page(header_size));
	}
	if (ipa_fw_page != 0) {
		kmem_free(kernel_map, ipa_fw_page, round_page(ipa_fw_size));
	}
	if (page != 0) {
		kmem_free(kernel_map, page, PAGE_SIZE);
	}
	if (from_root) {
		uint8_t *gone = __DECONST(uint8_t *, header);

		kfree_data(gone, round_page(header_size));
		from_root = false;
	}
	for (uint32_t i = 0; i < 8; i++) {
		if (segment_owned[i] && segment_file[i] != NULL) {
			uint8_t *gone = __DECONST(uint8_t *, segment_file[i]);

			kfree_data(gone, segment_size[i]);
		}
	}
	return ok;
}

static void
ipa_firmware_stop(void)
{
	uint64_t answer = ~0ull;

	(void)scm("to shut the IPA's firmware down", SCM_PAS_SHUTDOWN, SCM_ONE_VALUE, pas_ipa, 0, 0, 0, &answer);
	if (!leaving) {
		ipa_space_off();
		if (!option("modem_ipa_clk_off")) {
			ipa_clock(false);
		}
	}
}

/* ---- step 7: the DSP, started ---------------------------------------------------------------------- */

/*
 * Android's kernel (this phone, dmesg): the IPA's firmware first, then modem.mdt and its segments
 * into 0x8b800000..0x9ae00000, "Power/Clock ready", and QRTR's "ready" after that. Here the modem
 * is watched for as the audio DSP is (hakios.adsp.c, step 7): its SMP2P item, its doorbells, its
 * "slave-kernel" word, and its last words in item 421 if it gives up.
 */
static bool
step_start(void)
{
	struct smp2p words, last;
	uint64_t answer = ~0ull, started, now, ready_at = 0, limit;
	uint32_t state = 0, rang, changes = 0, wait_seconds = 10;
	int32_t result;
	bool have, spoke = false, handed_over = false;

	if (!image_written) {
		printf("mpss: %u: the image is not in place\n", step);
		return false;
	}
	PE_parse_boot_argn("modem_wait", &wait_seconds, sizeof(wait_seconds));
	bzero(&last, sizeof(last));
	have = dsp_words(&last);
	announce("listen for the modem's doorbells, ask RPMh for its rails, tell the always-on processor that its image is "
	    "loaded, and ask TrustZone to authenticate the image and let the DSP out of reset");
	need(&ipcc);
	for (unsigned i = 0; i < 8 && (rang = rd(ipcc.base + IPCC_RECEIVED)) != IPCC_NOBODY && rang >> 16 == IPCC_MPSS; i++) {
		put(&ipcc, "heard", IPCC_CLEAR, rang);
	}
	put(&ipcc, "listened for", IPCC_ENABLE, IPCC_MPSS << 16 | IPCC_SMP2P);
	put(&ipcc, "listened for", IPCC_ENABLE, IPCC_MPSS << 16 | IPCC_GLINK);
	bzero(&doorbell, sizeof(doorbell));
	lck_mtx_lock(&dsp_lock);
	{
		uint32_t ipa_fw = 1;

		PE_parse_boot_argn("modem_ipa_fw", &ipa_fw, sizeof(ipa_fw));
		ipa_loaded = ipa_fw != 0 && ipa_firmware_load();
	}
	if (option("modem_share_off")) {
		printf("mpss: %u: the buffer is not shared with the modem (modem_share_off)\n", step);
	} else if (!rmtfs_buffer_make() || !rmtfs_share(true)) {
		tell("mpss: %u: THE MODEM GETS NO BUFFER FOR ITS FILES: it is started all the same, and will offer little\n", step);
	}
	if (!rails(384)) {
		lck_mtx_unlock(&dsp_lock);
		return false;
	}
	rails_asked = true;
	/* Linux's qcom_q6v5_pas does the authentication first, and only then tells the
	 * always-on processor that the image is loaded (modem_load_state_first=1 does the
	 * other way round, which is what this kernel did until now). */
	if (option("modem_load_state_first")) {
		if (!mailbox_send("{class: image, res: load_state, name: modem, val: on}")) {
			rails(0);
			rails_asked = false;
			lck_mtx_unlock(&dsp_lock);
			return false;
		}
	}
	result = scm("to authenticate the modem's image and start it", SCM_PAS_AUTH_AND_RESET, SCM_ONE_VALUE, pas_mpss, 0, 0, 0,
	    &answer);
	if (result == 0 && answer == 0 && !option("modem_load_state_first")) {
		if (!mailbox_send("{class: image, res: load_state, name: modem, val: on}")) {
			printf("mpss: %u: THE MODEM IS STARTED BUT THE ALWAYS-ON PROCESSOR WAS NOT TOLD\n", step);
		}
	}
	doorbell.since = started = now_us();
	image_written = false;
	if (result != 0 || answer != 0) {
		printf("mpss: %u: TRUSTZONE DOES NOT START THE MODEM: the call returns %d, its answer is %#llx\n", step, result,
		    answer);
		mailbox_send("{class: image, res: load_state, name: modem, val: off}");
		rails(0);
		rails_asked = false;
		lck_mtx_unlock(&dsp_lock);
		return false;
	}
	dsp_started = true;
	lck_mtx_unlock(&dsp_lock);
	printf("mpss: %u: TRUSTZONE HAS AUTHENTICATED THE IMAGE AND LET THE MODEM OUT OF RESET; watching for %u s\n", step,
	    wait_seconds);
	limit = started + wait_seconds * 1000000ull;
	for (;;) {
		now = now_us();
		if (now >= limit || !dsp_started) {
			break;
		}
		doorbells();
		spoke = spoke || doorbell.glink + doorbell.smp2p != 0;
		if (dsp_words(&words) && (!have || memcmp(&words, &last, sizeof(words)) != 0)) {
			char when[64];

			snprintf(when, sizeof(when), "+%llu.%03llu ms: the DSP's item %s", (now - started) / 1000, (now - started) % 1000,
			    have ? "changes" : "APPEARS");
			if (changes++ < 40) {
				show_words(when, &words);
			}
			last = words;
			have = spoke = true;
			dsp_listen(&words);
			state = dsp_state(&words);
			if ((state & DSP_READY) && ready_at == 0) {
				ready_at = now;
				limit = now + 3000000ull;
				printf("mpss: %u: THE MODEM SAYS IT IS UP: \"slave-kernel\" says %#x, %llu.%03llu ms after TrustZone started "
				    "it\n", step, state, (now - started) / 1000, (now - started) % 1000);
			}
			if ((state & DSP_HANDOVER) && !handed_over) {
				handed_over = true;
				printf("mpss: %u: the DSP says it has asked for its own power (bit 2), %llu.%03llu ms after the start: ours is "
				    "given back\n", step, (now - started) / 1000, (now - started) % 1000);
				lck_mtx_lock(&dsp_lock);
				if (rails_asked) {
					rails(0);
					rails_asked = false;
				}
				lck_mtx_unlock(&dsp_lock);
			}
			if (state & DSP_FATAL) {
				printf("mpss: %u: THE MODEM SAYS IT HAS GIVEN UP\n", step);
				hakios_ipa_crash_latch("SMP2P fatal during start");
				show_crash_reason();
				break;
			}
		}
		sleep_us(200);
	}
	printf("mpss: %u: the watch is over after %llu ms; its doorbells heard: GLINK %u, SMP2P %u\n", step,
	    (now_us() - started) / 1000, doorbell.glink, doorbell.smp2p);
	show_partition();
	if (our_item != 0 && smem_peek(our_item, &words, sizeof(words))) {
		show_words("our item (428) now", &words);
	}
	{
		/* (what is at the bottom of our partition, entry by entry, as it is now) */
		uint32_t cacheline = 0, size = 0, partition = smem_partition(SMEM_US, SMEM_MPSS, &cacheline, &size);
		struct smem_partition header;
		struct smem_entry entry;

		if (partition != 0 && smem_peek(partition, &header, sizeof(header))) {
			printf("mpss: %u: the partition's header: hosts %u and %u, size %#x, free from the bottom at +%#x, from the top at "
			    "+%#x; the table's line size %u\n", step, header.host0, header.host1, header.size, header.free_uncached,
			    header.free_cached, cacheline);
			for (uint32_t at = sizeof(header), n = 0; at + sizeof(entry) <= header.size && n < 8; n++) {
				smem_peek(partition + at, &entry, sizeof(entry));
				printf("mpss: %u:   +%#x: canary %#x item %u size %u padding %u/%u\n", step, at, entry.canary, entry.item,
				    entry.size, entry.padding_data, entry.padding_header);
				if (entry.canary != SMEM_CANARY) {
					break;
				}
				at += sizeof(entry) + entry.padding_header + entry.size;
			}
		}
	}
	if (state & DSP_FATAL) {
		return false;
	}
	if (ready_at == 0) {
		printf("mpss: %u: %s\n", step, spoke ? "THE MODEM RUNS BUT HAS NOT SAID \"UP\"" : "NOT A WORD FROM THE MODEM");
		show_crash_reason();
	}
	return ready_at != 0;
}

/* ---- GLINK (hakios.wifi.c; items 478 to 480 of our partition with the modem) ------------------- */

#define ITEM_GLINK_DESCRIPTOR   478
#define ITEM_GLINK_OUR_QUEUE    479
#define ITEM_GLINK_THEIR_QUEUE  480
#define GLINK_OUR_TAIL          0
#define GLINK_OUR_HEAD          4
#define GLINK_THEIR_TAIL        8
#define GLINK_THEIR_HEAD        12
#define GLINK_RESERVE           16

enum {
	GLINK_VERSION = 0, GLINK_VERSION_ACK = 1, GLINK_OPEN = 2, GLINK_CLOSE = 3, GLINK_OPEN_ACK = 4, GLINK_INTENT = 5,
	GLINK_DONE = 6, GLINK_INTENT_REQUEST = 7, GLINK_INTENT_REQUEST_ACK = 8, GLINK_DATA = 9, GLINK_CLOSE_ACK = 11,
	GLINK_DATA_MORE = 12, GLINK_READ_NOTIFY = 13, GLINK_DONE_REUSE = 14, GLINK_SIGNALS = 15,
};
#define GLINK_VERSION_1         1
#define GLINK_INTENT_REUSE      1u

struct glink_message {
	uint16_t command, param1;
	uint32_t param2;
};
struct glink_packet {
	struct glink_packet *next;
	uint32_t length;
	uint8_t data[];
};

/* The one channel we answer when the modem opens it: IPCRTR, which carries QRTR (dt: qcom,intents of qcom,modem_qrtr). */
enum { CHANNEL_QRTR, CHANNELS };

struct glink_channel {
	const char *name;
	uint32_t ours;                          /* our number for it */
	struct {
		uint32_t size, count;
	} intents[3];
	uint32_t theirs;                        /* the DSP's number for it; 0: it has not opened it */
	bool asked, acknowledged, open;         /* our open sent; acknowledged; both ways done and our intents told */
	bool request_answered, request_granted; /* our last request for an intent */
	struct {
		uint32_t id, size;
		bool there, in_use;
	} their_intents[64];                    /* what we may send into */
	struct {
		uint32_t size, fill;
		uint8_t *data;
	} our_intents[24];                      /* what the DSP may send into; an intent's number is its place here + 1 */
	uint32_t our_intent_count;
	struct glink_packet *first, *last;      /* received, in order */
};

static LCK_MTX_DECLARE(glink_lock, &mpss_lock_group);
static struct {
	uint32_t descriptor, ours, ours_size, theirs, theirs_size;
	bool up, broken;
	uint32_t features;
	bool agreed;
	struct glink_channel channel[CHANNELS];
	uint32_t said, heard, trace;
	char others[4][33];                     /* the channels the DSP opens that nobody here speaks (for the log) */
} glink = {
	.channel = {
		[CHANNEL_QRTR] = { .name = "IPCRTR", .ours = 1, .intents = { { 0x800, 5 }, { 0x2000, 3 }, { 0x4400, 2 } } },
	},
};

static struct glink_channel *
glink_theirs(uint32_t theirs)
{
	for (unsigned c = 0; c < CHANNELS; c++) {
		if (glink.channel[c].theirs != 0 && glink.channel[c].theirs == theirs) {
			return &glink.channel[c];
		}
	}
	return NULL;
}

static bool
glink_find(void)
{
	uint32_t size = 0;

	glink.descriptor = smem_item(ITEM_GLINK_DESCRIPTOR, &size);
	if (glink.descriptor == 0 || size != 32) {
		return false;
	}
	glink.ours = smem_item(ITEM_GLINK_OUR_QUEUE, &glink.ours_size);
	glink.theirs = smem_item(ITEM_GLINK_THEIR_QUEUE, &glink.theirs_size);
	return glink.ours != 0 && glink.theirs != 0 && glink.ours_size >= 1024 && glink.theirs_size >= 1024 &&
	       !(glink.ours_size & 7) && !(glink.theirs_size & 7);
}

static void
glink_reset(void)
{
	uint32_t size = 0, descriptor = smem_item(ITEM_GLINK_DESCRIPTOR, &size);

	if (descriptor == 0 || size != 32) {
		printf("mpss: %u: GLINK's descriptor (item %u) is not there: nothing to reset\n", step, ITEM_GLINK_DESCRIPTOR);
		return;
	}
	printf("mpss: %u: GLINK's descriptor at %#lx: our queue read to %#x and written to %#x, the DSP's read to %#x and written "
	    "to %#x\n", step, smem_phys + descriptor, smem_word(descriptor + GLINK_OUR_TAIL), smem_word(descriptor + GLINK_OUR_HEAD),
	    smem_word(descriptor + GLINK_THEIR_TAIL), smem_word(descriptor + GLINK_THEIR_HEAD));
	if (smem_word(descriptor + GLINK_OUR_HEAD) != 0 || smem_word(descriptor + GLINK_THEIR_TAIL) != 0) {
		printf("mpss: %u: about to write our two marks there (+4, +8): 0\n", step);
		smem_poke(descriptor + GLINK_OUR_HEAD, 0);
		smem_poke(descriptor + GLINK_THEIR_TAIL, 0);
		settle();
	}
}

static bool
glink_ours_sane(void)
{
	return glink.ours_size != 0 && glink.ours < SMEM_SIZE && glink.ours_size <= SMEM_SIZE - glink.ours;
}

static bool
glink_theirs_sane(void)
{
	return glink.theirs_size != 0 && glink.theirs < SMEM_SIZE && glink.theirs_size <= SMEM_SIZE - glink.theirs;
}

static uint32_t
glink_waiting(void)
{
	uint32_t head = smem_word(glink.descriptor + GLINK_THEIR_HEAD), tail = smem_word(glink.descriptor + GLINK_THEIR_TAIL);

	if (head >= glink.theirs_size || tail >= glink.theirs_size) {
		return 0;
	}
	return head >= tail ? head - tail : glink.theirs_size - tail + head;
}

static void
glink_peek(void *to, uint32_t offset, uint32_t count)
{
	uint32_t at;

	if (!glink_theirs_sane()) {
		memset(to, 0, count);
		return;
	}
	at = (smem_word(glink.descriptor + GLINK_THEIR_TAIL) + offset) % glink.theirs_size;

	for (uint32_t i = 0; i < count; i++) {
		((uint8_t *)to)[i] = smem[glink.theirs + (at + i) % glink.theirs_size];
	}
}

static void
glink_advance(uint32_t count)
{
	smem_poke(glink.descriptor + GLINK_THEIR_TAIL, (smem_word(glink.descriptor + GLINK_THEIR_TAIL) + count) % glink.theirs_size);
}

static uint32_t
glink_room(void)
{
	uint32_t head = smem_word(glink.descriptor + GLINK_OUR_HEAD), tail = smem_word(glink.descriptor + GLINK_OUR_TAIL), room;

	if (head >= glink.ours_size || tail >= glink.ours_size) {
		return 0;
	}
	room = tail <= head ? glink.ours_size - head + tail : tail - head;
	return room < GLINK_RESERVE ? 0 : room - GLINK_RESERVE;
}

static bool
glink_put(const void *first, uint32_t first_length, const void *second, uint32_t second_length)
{
	volatile uint8_t *queue = (volatile uint8_t *)(uintptr_t)smem + glink.ours;
	uint32_t head = smem_word(glink.descriptor + GLINK_OUR_HEAD), length = first_length + second_length;
	uint32_t padded = (length + 7) & ~7u;

	if (!glink.up || !glink_ours_sane()) {
		static bool told;

		if (!told) {
			told = true;
			printf("mpss: %u: glink: our queue is not where the descriptor says (%#x + %u); nothing sent\n",
			    step, glink.ours, glink.ours_size);
		}
		return false;
	}
	if (glink_room() < padded) {
		return false;
	}
	for (uint32_t i = 0; i < padded; i++) {
		queue[(head + i) % glink.ours_size] = i < first_length ? ((const uint8_t *)first)[i] :
		    i < length ? ((const uint8_t *)second)[i - first_length] : 0;
	}
	settle();
	smem_poke(glink.descriptor + GLINK_OUR_HEAD, (head + padded) % glink.ours_size);
	settle();
	wr(ipcc.base + IPCC_SEND, IPCC_MPSS << 16 | IPCC_GLINK);
	glink.said++;
	return true;
}

static const char *
glink_name(unsigned command)
{
	static const char *const names[] = {
		"version", "version-ack", "open", "close", "open-ack", "intent", "done", "intent-request", "intent-request-ack",
		"data", "10", "close-ack", "data-more", "read-notify", "done-reuse", "signals"
	};

	return command < sizeof(names) / sizeof(names[0]) ? names[command] : "?";
}

static void
glink_say(unsigned command, uint32_t param1, uint32_t param2, const void *more, uint32_t more_length)
{
	struct glink_message message = { .command = (uint16_t)command, .param1 = (uint16_t)param1, .param2 = param2 };
	bool sent = glink_put(&message, sizeof(message), more, more_length);

	if (glink.trace > 0 || !sent) {
		glink.trace -= glink.trace > 0;
		printf("mpss: glink: > %s %u %#x%s\n", glink_name(command), param1, param2, sent ? "" : ": NO ROOM IN OUR QUEUE, not sent");
	}
}

static bool
glink_offer(struct glink_channel *channel, uint32_t size)
{
	uint32_t words[2] = { size, channel->our_intent_count + 1 }, i = channel->our_intent_count;

	if (i >= sizeof(channel->our_intents) / sizeof(channel->our_intents[0]) || size == 0 || size > 0x10000) {
		return false;
	}
	if (channel->our_intents[i].data == NULL || channel->our_intents[i].size != size) {
		channel->our_intents[i].data = kalloc_data(size, Z_WAITOK | Z_ZERO);
	}
	if (channel->our_intents[i].data == NULL) {
		return false;
	}
	channel->our_intents[i].size = size;
	channel->our_intents[i].fill = 0;
	channel->our_intent_count++;
	glink_say(GLINK_INTENT, channel->ours, 1, words, sizeof(words));
	return true;
}

/* Everything the DSP has put into its queue, taken out and acted on (Linux's qcom_glink_native_rx()). With glink_lock held. */
static void
glink_pump(void)
{
	struct glink_message message;
	struct glink_channel *channel;
	uint32_t words[4];
	char name[33];

	while (glink.up && !glink.broken) {
		uint32_t waiting = glink_waiting(), length = sizeof(message);

		if (waiting < sizeof(message)) {
			return;
		}
		glink_peek(&message, 0, sizeof(message));
		if (message.command == GLINK_OPEN) {
			length += message.param2;
		} else if (message.command == GLINK_INTENT) {
			length += 8 * message.param2;
		} else if (message.command == GLINK_DATA || message.command == GLINK_DATA_MORE) {
			if (waiting < 16) {
				return;
			}
			glink_peek(words, 8, 8);
			length = 16 + words[0];
		}
		length = (length + 7) & ~7u;
		if (length > glink.theirs_size - 8) {
			printf("mpss: glink: A MESSAGE OF %u BYTES (%s %u %#x): not believed, and nothing more is read\n", length,
			    glink_name(message.command), message.param1, message.param2);
			glink.broken = true;
			return;
		}
		if (waiting < length) {
			return;
		}
		glink.heard++;
		if (glink.trace > 0 && message.command != GLINK_DATA && message.command != GLINK_DATA_MORE &&
		    message.command != GLINK_INTENT && message.command != GLINK_DONE_REUSE) {
			glink.trace--;
			printf("mpss: glink: < %s %u %#x\n", glink_name(message.command), message.param1, message.param2);
		}
		switch (message.command) {
		case GLINK_VERSION:
			if (message.param1 == GLINK_VERSION_1) {
				glink.features &= message.param2;
			}
			glink_advance(length);
			glink_say(GLINK_VERSION_ACK, GLINK_VERSION_1, glink.features, NULL, 0);
			break;
		case GLINK_VERSION_ACK:
			glink_advance(length);
			if (message.param1 == GLINK_VERSION_1 && message.param2 == glink.features) {
				glink.agreed = true;
			} else if (message.param1 != 0) {
				glink.features &= message.param2;
				glink_say(GLINK_VERSION, GLINK_VERSION_1, glink.features, NULL, 0);
			}
			break;
		case GLINK_OPEN:
			bzero(name, sizeof(name));
			glink_peek(name, sizeof(message), message.param2 < sizeof(name) - 1 ? message.param2 : sizeof(name) - 1);
			glink_advance(length);
			channel = NULL;
			for (unsigned c = 0; c < CHANNELS; c++) {
				if (strcmp(name, glink.channel[c].name) == 0) {
					channel = &glink.channel[c];
				}
			}
			if (channel == NULL) {
				printf("mpss: glink: the DSP opens \"%s\" as its channel %u: left unanswered, nobody here speaks it\n", name,
				    message.param1);
				for (unsigned i = 0; i < 4; i++) {
					if (glink.others[i][0] == 0) {
						strlcpy(glink.others[i], name, sizeof(glink.others[i]));
						break;
					}
				}
				break;
			}
			printf("mpss: glink: the DSP opens \"%s\" as its channel %u: acknowledged, and opened from our side as channel %u\n",
			    name, message.param1, channel->ours);
			channel->theirs = message.param1;
			glink_say(GLINK_OPEN_ACK, channel->theirs, 0, NULL, 0);
			if (!channel->asked) {
				uint32_t size = (uint32_t)strlen(channel->name) + 1;

				bzero(name, sizeof(name));
				strlcpy(name, channel->name, sizeof(name));
				glink_say(GLINK_OPEN, channel->ours, size, name, (size + 7) & ~7u);
				channel->asked = true;
			}
			break;
		case GLINK_OPEN_ACK:
			glink_advance(length);
			for (unsigned c = 0; c < CHANNELS; c++) {
				if (message.param1 == glink.channel[c].ours) {
					glink.channel[c].acknowledged = true;
				}
			}
			break;
		case GLINK_INTENT:
			channel = glink_theirs(message.param1);
			for (uint32_t i = 0; channel != NULL && i < message.param2; i++) {
				glink_peek(words, 8 + 8 * i, 8);
				for (unsigned n = 0; n < sizeof(channel->their_intents) / sizeof(channel->their_intents[0]); n++) {
					if (!channel->their_intents[n].there || channel->their_intents[n].id == words[1]) {
						channel->their_intents[n].there = true;
						channel->their_intents[n].in_use = false;
						channel->their_intents[n].size = words[0];
						channel->their_intents[n].id = words[1];
						break;
					}
				}
			}
			glink_advance(length);
			break;
		case GLINK_DONE:
		case GLINK_DONE_REUSE:
			channel = glink_theirs(message.param1);
			for (unsigned n = 0; channel != NULL && n < sizeof(channel->their_intents) / sizeof(channel->their_intents[0]); n++) {
				if (channel->their_intents[n].there && channel->their_intents[n].id == message.param2) {
					channel->their_intents[n].in_use = false;
					channel->their_intents[n].there = message.command == GLINK_DONE_REUSE;
				}
			}
			glink_advance(length);
			break;
		case GLINK_INTENT_REQUEST:
			glink_advance(length);
			if ((channel = glink_theirs(message.param1)) != NULL) {
				bool granted = glink_offer(channel, message.param2);

				glink_say(GLINK_INTENT_REQUEST_ACK, channel->ours, granted, NULL, 0);
			}
			break;
		case GLINK_INTENT_REQUEST_ACK:
			glink_advance(length);
			for (unsigned c = 0; c < CHANNELS; c++) {
				if (message.param1 == glink.channel[c].theirs || message.param1 == glink.channel[c].ours) {
					glink.channel[c].request_answered = true;
					glink.channel[c].request_granted = message.param2 != 0;
				}
			}
			break;
		case GLINK_DATA:
		case GLINK_DATA_MORE: {
			uint32_t intent = message.param2 - 1;

			channel = glink_theirs(message.param1);
			if (channel == NULL || intent >= channel->our_intent_count ||
			    words[0] > channel->our_intents[intent].size - channel->our_intents[intent].fill) {
				printf("mpss: glink: < data of %u bytes on channel %u for intent %u: NOT OURS OR TOO MUCH, dropped\n", words[0],
				    message.param1, message.param2);
				glink_advance(length);
				break;
			}
			glink_peek(channel->our_intents[intent].data + channel->our_intents[intent].fill, 16, words[0]);
			channel->our_intents[intent].fill += words[0];
			glink_advance(length);
			if (words[1] == 0) {
				struct glink_packet *packet = kalloc_data(sizeof(*packet) + channel->our_intents[intent].fill, Z_WAITOK);

				if (packet != NULL) {
					packet->next = NULL;
					packet->length = channel->our_intents[intent].fill;
					memcpy(packet->data, channel->our_intents[intent].data, packet->length);
					if (channel->last != NULL) {
						channel->last->next = packet;
					} else {
						channel->first = packet;
					}
					channel->last = packet;
				}
				channel->our_intents[intent].fill = 0;
				glink_say(GLINK_DONE_REUSE, channel->ours, message.param2, NULL, 0);
			}
			break;
		}
		case GLINK_READ_NOTIFY:
			glink_advance(length);
			wr(ipcc.base + IPCC_SEND, IPCC_MPSS << 16 | IPCC_GLINK);
			break;
		case GLINK_CLOSE:
			glink_advance(length);
			glink_say(GLINK_CLOSE_ACK, message.param1, 0, NULL, 0);
			if ((channel = glink_theirs(message.param1)) != NULL) {
				printf("mpss: glink: THE DSP CLOSES \"%s\"\n", channel->name);
				channel->open = false;
				channel->theirs = 0;
			}
			break;
		case GLINK_CLOSE_ACK:
		case GLINK_SIGNALS:
			glink_advance(length);
			break;
		default:
			printf("mpss: glink: A MESSAGE THIS DOES NOT KNOW (%u, %u, %#x): nothing more is read\n", message.command,
			    message.param1, message.param2);
			glink.broken = true;
			return;
		}
		for (unsigned c = 0; c < CHANNELS; c++) {
			channel = &glink.channel[c];
			if (channel->theirs != 0 && channel->acknowledged && !channel->open) {
				channel->open = true;
				printf("mpss: glink: THE CHANNEL \"%s\" IS OPEN both ways (ours %u, the DSP's %u); telling the DSP our intents\n",
				    channel->name, channel->ours, channel->theirs);
				for (unsigned i = 0; i < 3; i++) {
					for (unsigned n = 0; n < channel->intents[i].count; n++) {
						glink_offer(channel, channel->intents[i].size);
					}
				}
			}
		}
	}
}

/* One whole message to the DSP on a channel; waits up to five seconds for an intent of the DSP's that it fits. */
static int
glink_send(struct glink_channel *channel, const void *data, uint32_t length)
{
	struct {
		struct glink_message message;
		uint32_t size, left;
	} header = { { GLINK_DATA, (uint16_t)channel->ours, 0 }, length, 0 };
	bool asked = false, fits;
	int found = -1;

	lck_mtx_lock(&glink_lock);
	if (glink.up && length + sizeof(header) + 8 > glink.ours_size - GLINK_RESERVE) {
		lck_mtx_unlock(&glink_lock);
		return EMSGSIZE;
	}
	for (unsigned waited = 0;; waited++) {
		glink_pump();
		if (!glink.up || !channel->open || glink.broken) {
			lck_mtx_unlock(&glink_lock);
			return ENOTCONN;
		}
		found = -1;
		fits = false;
		for (unsigned n = 0; n < sizeof(channel->their_intents) / sizeof(channel->their_intents[0]); n++) {
			if (!channel->their_intents[n].there || channel->their_intents[n].size < length) {
				continue;
			}
			fits = true;
			if (!channel->their_intents[n].in_use &&
			    (found < 0 || channel->their_intents[n].size < channel->their_intents[found].size)) {
				found = (int)n;
			}
		}
		if (found >= 0 && glink_room() >= ((length + sizeof(header) + 7) & ~7u)) {
			break;
		}
		if (!fits && !asked) {
			channel->request_answered = false;
			glink_say(GLINK_INTENT_REQUEST, channel->ours, length, NULL, 0);
			asked = true;
		}
		if (waited >= 5000 || (!fits && asked && channel->request_answered && !channel->request_granted)) {
			lck_mtx_unlock(&glink_lock);
			return found < 0 ? ENOBUFS : EAGAIN;
		}
		lck_mtx_unlock(&glink_lock);
		sleep_ms(1);
		lck_mtx_lock(&glink_lock);
	}
	channel->their_intents[found].in_use = true;
	header.message.param2 = channel->their_intents[found].id;
	glink_put(&header, sizeof(header), data, length);
	lck_mtx_unlock(&glink_lock);
	return 0;
}

/* ---- QRTR: the router's datagrams, and ports of ours (hakios.wifi.c) ------------------------------ */

/*
 * What goes over the channel: datagrams of Qualcomm's IPC router, each with a header that says
 * who sends it (a node, a port) and to whom, and of which kind. The control port hears of the
 * services the modem offers ("new server": a service, an instance, a node, a port), and later
 * their going. We are node 1 (Linux's default, and what this phone's Android is); the modem says
 * who it is in what it sends. The interface for the rest of the kernel is sys/hakios.qrtr.h:
 * the four calls at the end of this section, which the NAS client (hakios.nas.c) and the QMI
 * helpers (hakios.qmi.c) take.
 */
#define HAKIOS_QRTR_MAX        8192            /* the most a datagram holds, either way */
#define QRTR_US                 1u
#define QRTR_CONTROL            0xfffffffeu     /* the control port */
#define QRTR_FIRST_PORT         0x4000u         /* where Linux begins numbering ports that ask for no number */
enum { QRTR_DATA = 1, QRTR_HELLO = 2, QRTR_BYE = 3, QRTR_NEW_SERVER = 4, QRTR_DEL_SERVER = 5, QRTR_DEL_CLIENT = 6, QRTR_RESUME_TX = 7,
       QRTR_NEW_LOOKUP = 10, QRTR_DEL_LOOKUP = 11 };

struct qrtr_header {                            /* version 1, which Linux sends; version 2 is read as well */
	uint32_t version, type, from_node, from_port, confirm, size, to_node, to_port;
};
struct qrtr_control {
	uint32_t command;
	uint32_t words[4];                      /* a server: service, instance, node, port; a client: node, port */
};

struct hakios_qrtr_port {
	uint32_t number;                        /* 0: free */
	hakios_qrtr_receive_t receive;
	hakios_qrtr_server_t server;
	void *context;
	struct {
		uint32_t service, instance;     /* the instance as on the wire: version | instance << 8; 0: any */
		bool asked;
		bool fresh;                     /* not yet told of the services that were there before it */
	} lookups[4];
};

static LCK_MTX_DECLARE(qrtr_lock, &mpss_lock_group);    /* the tables below */
static LCK_MTX_DECLARE(qrtr_calling, &mpss_lock_group); /* held by the link's thread around a callback */
static struct hakios_qrtr_port qrtr_ports[160];
static struct {
	uint32_t service, instance, node, port;
	bool there;
} qrtr_servers[64];
static uint32_t qrtr_peer;                      /* the modem's node; valid only when qrtr_peer_seen */
static bool qrtr_peer_seen;                     /* node 0 is valid: qrtr_peer alone cannot mean "seen" */
static uint32_t qrtr_next_port = QRTR_FIRST_PORT, qrtr_in, qrtr_out, qrtr_hellos, qrtr_lookups;
static thread_t link_thread_is;
static int qmi_trace_enabled = -1;
static unsigned qmi_trace_count;

/* The name service's side: our servers, told of on hello and on lookup (the one there is: rmtfs, below). */
static struct {
	uint32_t service, instance, port;
} our_servers[6];
static uint32_t rmtfs_requests, rmtfs_reads, rmtfs_writes, rmtfs_sectors_read, rmtfs_sectors_written, rmtfs_refused;
static unsigned rmtfs_reads_served;
static unsigned rmtfs_silent_after;
static unsigned rmtfs_answered_reads;
static bool rmtfs_frozen;
static uint32_t rmtfs_ids[8], rmtfs_id_count;          /* the ids seen, in order */
static uint32_t rmtfs_rd_file, rmtfs_rd_count, rmtfs_rd_sector, rmtfs_rd_sectors;
static uint32_t rmtfs_rd_log[8], rmtfs_rd_log_sectors[8], rmtfs_rd_log_at[8];   /* every read asked for */
static uint64_t rmtfs_rd_physical, rmtfs_rd_window, rmtfs_rd_source;   /* first eight bytes, window against file */
static uint32_t rmtfs_why[8];                          /* how each answered: 0 served, 1 not here, 2 not given, 3 outside, 4 unknown */
static uint32_t tftp_requests, tftp_served, tftp_refused, servreg_requests;
static volatile bool mcfg_seen;
static char mcfg_name[128];

static uint32_t
qrtr_service_at(uint32_t node, uint32_t port)
{
	uint32_t service = 0;

	lck_mtx_lock(&qrtr_lock);
	for (unsigned i = 0; i < sizeof(qrtr_servers) / sizeof(qrtr_servers[0]); i++) {
		if (qrtr_servers[i].there && qrtr_servers[i].node == node && qrtr_servers[i].port == port) {
			service = qrtr_servers[i].service;
			break;
		}
	}
	lck_mtx_unlock(&qrtr_lock);
	return service;
}

static void
qmi_trace_packet(const char *direction, uint32_t node, uint32_t port, const void *data, size_t length)
{
	const uint8_t *message = data;
	uint32_t service, result = ~0u, error = ~0u;
	uint16_t transaction, message_id, tlv_length;
	size_t end, at;

	if (qmi_trace_enabled < 0) {
		uint32_t enabled = 0;

		PE_parse_boot_argn("modem_qmi_trace", &enabled, sizeof(enabled));
		qmi_trace_enabled = enabled != 0;
	}
	if (!qmi_trace_enabled || __atomic_fetch_add(&qmi_trace_count, 1, __ATOMIC_RELAXED) >= 1024) {
		return;
	}
	service = qrtr_service_at(node, port);
	if (service != 0x01 && service != 0x09 && service != 0x12 && service != 0x21 && service != 0x31) {
		return;
	}
	if (length < 7) {
		return;
	}
	transaction = (uint16_t)(message[1] | message[2] << 8);
	message_id = (uint16_t)(message[3] | message[4] << 8);
	tlv_length = (uint16_t)(message[5] | message[6] << 8);
	if (tlv_length > length - 7) {
		return;
	}
	end = 7 + tlv_length;
	for (at = 7; at + 3 <= end;) {
		uint8_t type = message[at];
		uint16_t bytes = (uint16_t)(message[at + 1] | message[at + 2] << 8);

		if (bytes > end - at - 3) {
			break;
		}
		if (type == 2 && bytes >= 4) {
			result = (uint32_t)(message[at + 3] | message[at + 4] << 8);
			error = (uint32_t)(message[at + 5] | message[at + 6] << 8);
		}
		at += 3 + bytes;
	}
	tell("mpss: qmi-trace: %s service=%#x node=%u port=%u flags=%#x txn=%#x message=%#x bytes=%zu result=%u error=%u\n",
	    direction, service, node, port, message[0], transaction, message_id, length, result, error);
}

/* One datagram out, of any type. */
static int
qrtr_out_packet(uint32_t type, uint32_t from_port, uint32_t to_node, uint32_t to_port, const void *data, uint32_t length)
{
	uint32_t padded = (length + 3) & ~3u;
	struct qrtr_header *packet;
	int error;

	if (length == 0 || length > HAKIOS_QRTR_MAX) {
		return EMSGSIZE;
	}
	packet = kalloc_data(sizeof(*packet) + padded, Z_WAITOK | Z_ZERO);
	if (packet == NULL) {
		return ENOMEM;
	}
	packet->version = 1;
	packet->type = type;
	packet->from_node = QRTR_US;
	packet->from_port = from_port;
	packet->size = length;
	packet->to_node = to_node;
	packet->to_port = to_port;
	memcpy(packet + 1, data, length);
	error = glink_send(&glink.channel[CHANNEL_QRTR], packet, (uint32_t)sizeof(*packet) + padded);
	kfree_data(packet, sizeof(*packet) + padded);
	qrtr_out += error == 0;
	return error;
}

static bool
qrtr_matches(uint32_t service, uint32_t instance, unsigned server)
{
	return qrtr_servers[server].there && qrtr_servers[server].service == service &&
	       (instance == 0 || qrtr_servers[server].instance == instance);
}

/* Everybody who looked a service up is told that it has come, or gone. From the link's thread. */
static void
qrtr_tell(uint32_t service, uint32_t instance, uint32_t node, uint32_t port, bool arrived)
{
	for (unsigned p = 0; p < sizeof(qrtr_ports) / sizeof(qrtr_ports[0]); p++) {
		for (unsigned l = 0; l < 4; l++) {
			hakios_qrtr_server_t server = NULL;
			void *context;

			lck_mtx_lock(&qrtr_lock);
			if (qrtr_ports[p].number != 0 && qrtr_ports[p].lookups[l].asked && !qrtr_ports[p].lookups[l].fresh &&
			    qrtr_ports[p].lookups[l].service == service &&
			    (qrtr_ports[p].lookups[l].instance == 0 || qrtr_ports[p].lookups[l].instance == instance)) {
				server = qrtr_ports[p].server;
			}
			context = qrtr_ports[p].context;
			lck_mtx_unlock(&qrtr_lock);
			if (server != NULL) {
				server(context, arrived, service, instance & 0xff, instance >> 8, node, port);
			}
		}
	}
}

static void qrtr_announce(uint32_t node, unsigned server, bool end);
static void qrtr_announce_all(uint32_t node);

/* The control port's part: Linux's name service, with our one service to tell of. */
static void
qrtr_control(const struct qrtr_header *header, const struct qrtr_control *control)
{
	struct qrtr_control hello = { .command = QRTR_HELLO };
	int found = -1, error;

	switch (control->command) {
	case QRTR_HELLO:
		if (qrtr_hellos++ != 0) {
			break;                                  /* (answered once: two that answer every hello never end) */
		}
		error = qrtr_out_packet(QRTR_HELLO, QRTR_CONTROL, header->from_node, QRTR_CONTROL, &hello, sizeof(hello));
		printf("mpss: qrtr: HELLO FROM NODE %u; ours to it: %s\n", header->from_node, error == 0 ? "SENT" : "NOT SENT");
		qrtr_announce_all(header->from_node);    /* (the name service's part: what we offer) */
		break;
	case QRTR_NEW_SERVER:
		lck_mtx_lock(&qrtr_lock);
		for (unsigned i = 0; i < sizeof(qrtr_servers) / sizeof(qrtr_servers[0]); i++) {
			if (qrtr_servers[i].there && qrtr_servers[i].node == control->words[2] && qrtr_servers[i].port == control->words[3]) {
				found = (int)i;
				break;
			}
			if (!qrtr_servers[i].there && found < 0) {
				found = (int)i;
			}
		}
		if (found >= 0) {
			qrtr_servers[found].there = true;
			qrtr_servers[found].service = control->words[0];
			qrtr_servers[found].instance = control->words[1];
			qrtr_servers[found].node = control->words[2];
			qrtr_servers[found].port = control->words[3];
		}
		lck_mtx_unlock(&qrtr_lock);
		printf("mpss: qrtr: a service: %u (%#x), version %u, instance %u, at node %u port %u\n", control->words[0],
		    control->words[0], control->words[1] & 0xff, control->words[1] >> 8, control->words[2], control->words[3]);
		qrtr_tell(control->words[0], control->words[1], control->words[2], control->words[3], true);
		break;
	case QRTR_DEL_SERVER:
	case QRTR_BYE:
		for (unsigned i = 0; i < sizeof(qrtr_servers) / sizeof(qrtr_servers[0]); i++) {
			bool gone;

			lck_mtx_lock(&qrtr_lock);
			gone = qrtr_servers[i].there && (control->command == QRTR_BYE ? qrtr_servers[i].node == header->from_node :
			    qrtr_servers[i].node == control->words[2] && qrtr_servers[i].port == control->words[3]);
			qrtr_servers[i].there = qrtr_servers[i].there && !gone;
			lck_mtx_unlock(&qrtr_lock);
			if (gone) {
				printf("mpss: qrtr: service %u at node %u port %u has gone\n", qrtr_servers[i].service, qrtr_servers[i].node,
				    qrtr_servers[i].port);
				qrtr_tell(qrtr_servers[i].service, qrtr_servers[i].instance, qrtr_servers[i].node, qrtr_servers[i].port, false);
			}
		}
		break;
	case QRTR_NEW_LOOKUP: {
		/* the modem looks for a service: ours that match, then the empty "new server" that ends the answer */
		unsigned matches = 0;

		for (unsigned i = 0; i < sizeof(our_servers) / sizeof(our_servers[0]); i++) {
			if (our_servers[i].port != 0 && (control->words[0] == 0 || our_servers[i].service == control->words[0]) &&
			    (control->words[1] == 0 || our_servers[i].instance == control->words[1])) {
				qrtr_announce(header->from_node, i, false);
				matches++;
			}
		}
		qrtr_announce(header->from_node, 0, true);
		if (qrtr_lookups++ < 16) {
			printf("mpss: qrtr: the modem looks for service %u (%#x), instance %u: %u of ours\n", control->words[0],
			    control->words[0], control->words[1], matches);
		}
		break;
	}
	default:
		break;                                  /* (a client's going, and what else there is: nothing here wants it) */
	}
}

/* A message from the channel: one datagram. From the link's thread. */
static void
qrtr_input(const uint8_t *data, uint32_t length)
{
	struct qrtr_header header;
	hakios_qrtr_receive_t receive = NULL;
	void *context = NULL;
	uint32_t at;

	if (length >= sizeof(header) && data[0] == 1) {
		memcpy(&header, data, sizeof(header));
		at = sizeof(header);
	} else if (length >= 16 && data[0] == 3) {
		/* version 2: version, type, flags, a length of options; the size; then four numbers of 16 bits */
		bzero(&header, sizeof(header));
		header.type = data[1];
		header.confirm = data[2] & 1;
		memcpy(&header.size, data + 4, 4);
		header.from_node = (uint32_t)(data[8] | data[9] << 8);
		header.from_port = (uint32_t)(data[10] | data[11] << 8);
		header.to_node = (uint32_t)(data[12] | data[13] << 8);
		header.to_port = (uint32_t)(data[14] | data[15] << 8);
		header.from_port = header.from_port == 0xfffe ? QRTR_CONTROL : header.from_port;
		header.to_port = header.to_port == 0xfffe ? QRTR_CONTROL : header.to_port;
		at = 16 + data[3];
	} else {
		printf("mpss: qrtr: %u bytes that are no datagram (they begin %#x)\n", length, length ? data[0] : 0);
		return;
	}
	if (header.size == 0 || at + header.size > length) {
		printf("mpss: qrtr: a datagram of %u bytes in a message of %u: dropped\n", header.size, length);
		return;
	}
	qrtr_in++;
	if (!qrtr_peer_seen) {
		qrtr_peer = header.from_node;
		qrtr_peer_seen = true;
	}
	if (header.type == QRTR_RESUME_TX) {
		return;                                 /* (we never ask for one: GLINK's intents hold us back already) */
	}
	if (header.confirm) {
		/* the sender counts what it has sent to this port, and waits for this before it sends many more */
		struct qrtr_control resume = { .command = QRTR_RESUME_TX, .words = { header.to_node, header.to_port } };

		qrtr_out_packet(QRTR_RESUME_TX, header.to_port, header.from_node, header.from_port, &resume, sizeof(resume));
	}
	if (header.to_port == QRTR_CONTROL || header.type == QRTR_HELLO || header.type == QRTR_BYE ||
	    header.type == QRTR_NEW_SERVER || header.type == QRTR_DEL_SERVER || header.type == QRTR_NEW_LOOKUP) {
		struct qrtr_control control = { 0 };

		memcpy(&control, data + at, header.size < sizeof(control) ? header.size : sizeof(control));
		qrtr_control(&header, &control);
		return;
	}
	if (header.type == QRTR_DATA) {
		qmi_trace_packet("RX", header.from_node, header.from_port, data + at, header.size);
	}
	lck_mtx_lock(&qrtr_lock);
	for (unsigned p = 0; p < sizeof(qrtr_ports) / sizeof(qrtr_ports[0]); p++) {
		if (qrtr_ports[p].number == header.to_port && header.type == QRTR_DATA) {
			receive = qrtr_ports[p].receive;
			context = qrtr_ports[p].context;
		}
	}
	lck_mtx_unlock(&qrtr_lock);
	if (receive != NULL) {
		receive(context, header.from_node, header.from_port, data + at, header.size);
	} else if (qrtr_in <= 64) {
		printf("mpss: qrtr: a datagram of %u bytes from node %u port %u to our port %u: nobody here listens there\n", header.size,
		    header.from_node, header.from_port, header.to_port);
	}
}

/* Lookups made since the last look are told of the services that were there before them. From the link's thread. */
static void
qrtr_fresh(void)
{
	for (unsigned p = 0; p < sizeof(qrtr_ports) / sizeof(qrtr_ports[0]); p++) {
		for (unsigned l = 0; l < 4; l++) {
			hakios_qrtr_server_t server;
			uint32_t service, instance;
			void *context;

			lck_mtx_lock(&qrtr_lock);
			if (qrtr_ports[p].number == 0 || !qrtr_ports[p].lookups[l].fresh) {
				lck_mtx_unlock(&qrtr_lock);
				continue;
			}
			qrtr_ports[p].lookups[l].fresh = false;
			server = qrtr_ports[p].server;
			service = qrtr_ports[p].lookups[l].service;
			instance = qrtr_ports[p].lookups[l].instance;
			context = qrtr_ports[p].context;
			lck_mtx_unlock(&qrtr_lock);
			for (unsigned i = 0; i < sizeof(qrtr_servers) / sizeof(qrtr_servers[0]) && server != NULL; i++) {
				if (qrtr_matches(service, instance, i)) {
					server(context, true, qrtr_servers[i].service, qrtr_servers[i].instance & 0xff,
					    qrtr_servers[i].instance >> 8, qrtr_servers[i].node, qrtr_servers[i].port);
				}
			}
		}
	}
}

static struct hakios_qrtr_port *
qrtr_open(hakios_qrtr_receive_t receive, hakios_qrtr_server_t server, void *context)
{
	struct hakios_qrtr_port *port = NULL;

	lck_mtx_lock(&qrtr_lock);
	for (unsigned p = 0; p < sizeof(qrtr_ports) / sizeof(qrtr_ports[0]) && port == NULL; p++) {
		if (qrtr_ports[p].number == 0) {
			port = &qrtr_ports[p];
			bzero(port, sizeof(*port));
			port->number = qrtr_next_port++;
			port->receive = receive;
			port->server = server;
			port->context = context;
		}
	}
	lck_mtx_unlock(&qrtr_lock);
	return port;
}

static int
qrtr_send(struct hakios_qrtr_port *port, uint32_t node, uint32_t to, const void *data, size_t length)
{
	if (port == NULL || port->number == 0 || length > HAKIOS_QRTR_MAX) {
		return EINVAL;
	}
	qmi_trace_packet("TX", node, to, data, length);
	return qrtr_out_packet(QRTR_DATA, port->number, node, to, data, (uint32_t)length);
}

static int
qrtr_lookup(struct hakios_qrtr_port *port, uint32_t service, uint32_t version, uint32_t instance)
{
	int error = ENOSPC;

	lck_mtx_lock(&qrtr_lock);
	for (unsigned l = 0; l < 4 && error != 0 && port != NULL && port->number != 0; l++) {
		if (!port->lookups[l].asked) {
			port->lookups[l].service = service;
			port->lookups[l].instance = instance != 0 ? (version & 0xff) | instance << 8 : 0;
			port->lookups[l].asked = true;
			port->lookups[l].fresh = true;
			error = 0;
		}
	}
	lck_mtx_unlock(&qrtr_lock);
	return error;
}

static void
qrtr_close(struct hakios_qrtr_port *port)
{
	struct qrtr_control gone = { .command = QRTR_DEL_CLIENT, .words = { QRTR_US, port ? port->number : 0 } };
	bool outside = current_thread() != link_thread_is;

	if (port == NULL || port->number == 0) {
		return;
	}
	if (outside) {
		stop_trace("mpss: stop-trace: qrtr_close enter port=%u peer_seen=%d\n", port->number, qrtr_peer_seen);
		lck_mtx_lock(&qrtr_calling);            /* (a callback of the port's that is running ends first) */
		stop_trace("mpss: stop-trace: qrtr_close got qrtr_calling port=%u\n", port->number);
	}
	lck_mtx_lock(&qrtr_lock);
	port->number = 0;
	lck_mtx_unlock(&qrtr_lock);
	if (outside) {
		lck_mtx_unlock(&qrtr_calling);
		stop_trace("mpss: stop-trace: qrtr_close released calling and number locks port=%u\n", gone.words[1]);
	}
	if (qrtr_peer_seen && glink.channel[CHANNEL_QRTR].open) {
		if (outside) {
			stop_trace("mpss: stop-trace: qrtr_close sends DEL_CLIENT port=%u\n", gone.words[1]);
		}
		qrtr_out_packet(QRTR_DEL_CLIENT, gone.words[1], qrtr_peer, QRTR_CONTROL, &gone, sizeof(gone));
		if (outside) {
			stop_trace("mpss: stop-trace: qrtr_close sent DEL_CLIENT port=%u\n", gone.words[1]);
		}
	}
}

static const struct hakios_qrtr_ops qrtr_ops = { .open = qrtr_open, .send = qrtr_send, .lookup = qrtr_lookup, .close = qrtr_close };

/* The modem's QRTR for the rest of the kernel: NULL until the link is up (sys/hakios.qrtr.h). */
const struct hakios_qrtr_ops *
hakios_mpss_qrtr(void)
{
	return glink.channel[CHANNEL_QRTR].open ? &qrtr_ops : NULL;
}

/* ---- the link's thread ----------------------------------------------------------------------------- */

/*
 * Native mode has exactly one bridge owner thread: this one, the link thread.
 * QRTR receive, NEW_SERVER/DEL_CLIENT and bridge polling therefore never enter
 * the single-threaded transport concurrently. Legacy IPA setup prepares AP
 * buffers and host services, but it never attaches en1 in this mode. The bridge
 * is released only after that IPA control handshake has made its data path ready.
 * A failed initial attach is final for this boot: do not fall back to legacy NAS
 * halfway through a boot after the one-way ownership gate has been claimed.
 */
static void
native_bridge_tick(void)
{
	int rc;
	uint64_t elapsed;
	unsigned slot;

	if (!modem_native_bridge ||
	    !__atomic_load_n(&native_bridge_ready, __ATOMIC_ACQUIRE)) {
		return;
	}
	if (!native_bridge_started) {
		native_bridge_started = true;
		native_bridge_started_us = now_us();
		rc = mars_qbb_attach(&qrtr_ops);
		if (rc != 0) {
			if (!mars_qbb_attach_active()) {
				tell("mpss: native: attach failed (%d); no legacy fallback or second attempt will run\n", rc);
				return;
			}
			/* The bridge is latched after incomplete IOKit publication. Keep
			 * the single owner pumping so its counters can show what exists. */
			tell("mpss: native: attach returned %d after incomplete service publication; pumping for diagnostics only, no retry or legacy fallback\n", rc);
		} else {
			tell("mpss: native: QRTR and IPA now have one bridge owner; link thread pumps it every turn\n");
		}
	}
	native_bridge_polls++;
	rc = mars_qbb_attach_poll();
	if (rc != 0) {
		native_bridge_failures++;
		if (native_bridge_failures <= 8) {
			tell("mpss: native: pump returned %d (failure %u); no legacy fallback\n", rc, native_bridge_failures);
		}
	}
	elapsed = (now_us() - native_bridge_started_us) / 1000000ull;
	slot = (unsigned)(elapsed / 10);
	if (slot != native_bridge_report_slot) {
		native_bridge_report_slot = slot;
		mars_qbb_attach_report((unsigned)elapsed);
	}
}

static volatile bool link_wanted, link_runs;

/* Everything the modem says once it runs: its SMP2P item, its queue, and from that the datagrams, handed on from here. */
static void
link_thread(__unused void *parameter, __unused wait_result_t result)
{
	struct smp2p words, last;
	struct glink_packet *packet;
	bool gave_up = false;

	bzero(&last, sizeof(last));
	dsp_words(&last);
	while (link_wanted) {
		sleep_us(1000);
		doorbells();
		if (dsp_words(&words) && memcmp(&words, &last, sizeof(words)) != 0) {
			last = words;
			dsp_listen(&words);
			if ((dsp_state(&words) & DSP_FATAL) && !gave_up) {
				gave_up = true;
				printf("mpss: link: THE MODEM SAYS IT HAS GIVEN UP (\"slave-kernel\" = %#x)\n", dsp_state(&words));
				hakios_ipa_crash_latch("SMP2P fatal in link thread");
				show_crash_reason();
			}
		}
		for (;;) {
			struct glink_channel *channel = &glink.channel[CHANNEL_QRTR];

			lck_mtx_lock(&glink_lock);
			glink_pump();
			packet = channel->first;
			if (packet != NULL) {
				channel->first = packet->next;
				channel->last = channel->first == NULL ? NULL : channel->last;
			}
			lck_mtx_unlock(&glink_lock);
			if (packet == NULL) {
				break;
			}
			lck_mtx_lock(&qrtr_calling);
			qrtr_input(packet->data, packet->length);
			lck_mtx_unlock(&qrtr_calling);
			kfree_data(packet, sizeof(*packet) + packet->length);
		}
		lck_mtx_lock(&qrtr_calling);
		qrtr_fresh();
		lck_mtx_unlock(&qrtr_calling);
		/* Same thread as every callback above; a native pump failure is not
		 * permission to start the old NAS/WDS/en1 owner. */
		native_bridge_tick();
	}
	link_runs = false;
	thread_terminate(current_thread());
}

/* The link given up, before the modem is stopped: Linux too takes GLINK down first and tells the modem nothing of it. */
static void
link_stop(void)
{
	struct glink_packet *packet;

	stop_trace("mpss: stop-trace: link_stop enter, wanted=%d runs=%d\n", link_wanted, link_runs);
	if (link_runs) {
		link_wanted = false;
		for (unsigned ms = 0; ms < 2000 && link_runs; ms++) {
			sleep_ms(1);
		}
		stop_trace("mpss: stop-trace: link wait over, wanted=%d runs=%d\n", link_wanted, link_runs);
		printf("mpss: link: %s; GLINK said %u and heard %u messages, QRTR sent %u and received %u datagrams; its doorbells heard: "
		    "GLINK %u, SMP2P %u; rmtfs: %u requests, %u reads (%u sectors), %u writes (%u sectors), %u refused\n", link_runs ?
		    "THE THREAD DOES NOT END" : "down", glink.said, glink.heard, qrtr_out, qrtr_in, doorbell.glink, doorbell.smp2p,
		    rmtfs_requests, rmtfs_reads, rmtfs_sectors_read, rmtfs_writes, rmtfs_sectors_written, rmtfs_refused);
		printf("mpss: link: the read was of file %u (count %u) from sector %u, %u sectors, at %#llx; window %#llx, file %#llx\n", rmtfs_rd_file, rmtfs_rd_count, rmtfs_rd_sector, rmtfs_rd_sectors, rmtfs_rd_physical, rmtfs_rd_window, rmtfs_rd_source);
		for (unsigned i = 0; i < rmtfs_id_count && i < 8; i++) {
			printf("mpss: link: rmtfs request %u: id %#x, answered %u\n", i, rmtfs_ids[i], rmtfs_why[i]);
		}
		printf("mpss: link: tftp: %u requests, %u served whole, %u refused; the registry: %u questions\n", tftp_requests, tftp_served,
		    tftp_refused, servreg_requests);
	}
	stop_trace("mpss: stop-trace: link glink_lock acquire begin\n");
	lck_mtx_lock(&glink_lock);
	stop_trace("mpss: stop-trace: link glink_lock acquired\n");
	glink.up = false;
	for (unsigned c = 0; c < CHANNELS; c++) {
		struct glink_channel *channel = &glink.channel[c];

		channel->open = false;
		while ((packet = channel->first) != NULL) {
			channel->first = packet->next;
			kfree_data(packet, sizeof(*packet) + packet->length);
		}
		channel->last = NULL;
	}
	lck_mtx_unlock(&glink_lock);
	stop_trace("mpss: stop-trace: link glink_lock released; qrtr_lock acquire begin\n");
	lck_mtx_lock(&qrtr_lock);
	bzero(qrtr_servers, sizeof(qrtr_servers));
	qrtr_peer = 0;
	qrtr_peer_seen = false;
	lck_mtx_unlock(&qrtr_lock);
	stop_trace("mpss: stop-trace: link_stop returning\n");
}

/* ---- the modem's file systems: RMTFS, a service of ours on QRTR ----------------------------------- */

/*
 * The modem keeps its own files -- its settings, its calibration, what it has learnt of the
 * networks -- on four partitions of the phone's storage, which it cannot reach itself: the
 * application processor reads and writes them for it, through QMI service 14, "RMTFS" (Linux:
 * github.com/linux-msm/rmtfs, which this follows). Until that service is there the modem offers
 * nothing beyond SSCTL and its service registry (service 43 and 66: what the first run saw), and
 * waits. The modem opens a file by path (/boot/modem_fs1 and so on), asks for a buffer (2.5 MB
 * of memory both can reach: dt qcom,rmtfs_sharedmem@0; TrustZone is asked to let the modem into
 * it, as Linux's rmtfs_mem and Android's sharedmem do, and out again when it is shut down), and
 * then reads and writes sectors of 512 bytes through that buffer.
 *
 * Here the four partitions are read whole into memory of ours when the steps begin (the phone's
 * storage through the loader, hakios.ufs.c: ufs=2, which the ordinary run has), the modem is
 * served out of that, and what it writes goes into that memory and no further: the storage is
 * not written. The modem is content with that for a run; what it would have saved is lost when
 * the run ends, as the next run reads the partitions afresh.
 *
 * QRTR's name service is the application processor's job as well (Linux: net/qrtr/ns.c): the
 * modem is told of our service when it says hello and when it looks for one, with an empty
 * "new server" to end an answer to a lookup, as Linux ends it.
 */
#define RMTFS_SERVICE           14
#define RMTFS_VERSION           1
#define RMTFS_INSTANCE          0
#define RMTFS_SECTOR            512
#define RMTFS_BUFFER_SIZE       0x300000u       /* dt: reg of qcom,rmtfs_sharedmem@0 */
#define RMTFS_OPEN              1
#define RMTFS_CLOSE             2
#define RMTFS_RW_IOVEC          3
#define RMTFS_ALLOC_BUFF        4
#define RMTFS_GET_DEV_ERROR     5
#define QMI_REQUEST             0
#define QMI_RESPONSE            2
#define QMI_RESULT_FAILURE      1
#define QMI_ERR_INTERNAL        1
#define QMI_ERR_MALFORMED       2
#define SCM_MP_ASSIGN           SCM_CALL(0xc, 0x16)
#define SCM_ASSIGN_ARGUMENTS    0x1117          /* seven: a buffer, a value, a buffer, a value, a buffer, two values */
#define VMID_HLOS               3
#define VMID_MSS_MSA            15
#define VMID_NAV                0x2b            /* the modem's navigation side; dt: qcom,vm-nav-path of qcom,rmtfs_sharedmem@0 */
#define VM_PERM_RW              6

static struct {
	const char *path, *partition;
	uint8_t *data;
	uint64_t size;
	bool open;
} rmtfs_files[4] = {
	{ "/boot/modem_fs1", "modemst1" }, { "/boot/modem_fs2", "modemst2" }, { "/boot/modem_fsc", "fsc" },
	{ "/boot/modem_fsg", "fsg" },
};
static struct hakios_qrtr_port *rmtfs_port;
static vm_offset_t rmtfs_buffer;                /* the buffer, as this kernel sees it; 0: none yet */
static volatile uint8_t *rmtfs_window;          /* ... and the uncached one it is used through */
static uint64_t rmtfs_buffer_pa;
static bool rmtfs_shared;                       /* the modem has been let into it */


/* A snapshot of the four file systems: the same first sector read twice must agree, or Android is still writing it. */
static bool
rmtfs_settle(unsigned f)
{
	if (option("modem_settle_off")) {
		return true;
	}

	uint8_t *again = kalloc_data(RMTFS_SECTOR, Z_WAITOK | Z_ZERO);
	unsigned tries;

	if (again == NULL) {
		return false;
	}
	for (tries = 1; tries <= 20; tries++) {
		if (hakios_ufs_read_partition(rmtfs_files[f].partition, 0, again, RMTFS_SECTOR, NULL) != 0) {
			break;
		}
		if (memcmp(again, rmtfs_files[f].data, RMTFS_SECTOR) == 0) {
			break;
		}
		delay_for_interval(250, NSEC_PER_MSEC);
		if (hakios_ufs_read_partition(rmtfs_files[f].partition, 0, rmtfs_files[f].data, rmtfs_files[f].size, NULL) != 0) {
			break;
		}
	}
	kfree_data(again, RMTFS_SECTOR);
	if (tries > 20) {
		tell("mpss: %u: the partition %s never settles: it is being written as we read it\n", step, rmtfs_files[f].partition);
		return false;
	}
	if (tries > 1) {
		tell("mpss: %u: the partition %s took %u reads to settle (Android was writing it)\n", step,
		    rmtfs_files[f].partition, tries);
	}
	return true;
}

static unsigned
rmtfs_load(void)
{
	unsigned loaded = 0;

	for (unsigned f = 0; f < 4; f++) {
		uint64_t size = 0;
		int error = 0;
		const uint8_t *image = hakios_image_file("fw/modem", rmtfs_files[f].partition, &size, NULL);

		if (image == NULL) {
			error = hakios_ufs_read_partition(rmtfs_files[f].partition, 0, NULL, 0, &size);
			if (error != 0 || size == 0 || size > (64u << 20)) {
				char name[64];

				snprintf(name, sizeof(name), "modem/%s", rmtfs_files[f].partition);
				image = root_file(name, &size);
			}
		}
		if (image != NULL) {
			uint8_t *copy = kalloc_data(size, Z_WAITOK | Z_ZERO);

			if (copy == NULL) {
				printf("mpss: %u: no memory for %s (%llu bytes)\n", step, rmtfs_files[f].partition, size);
				continue;
			}
			memcpy(copy, image, size);
			if (rmtfs_ours[f] && rmtfs_files[f].data != NULL) {
				kfree_data(rmtfs_files[f].data, rmtfs_files[f].size);
			}
			rmtfs_files[f].data = copy;
			rmtfs_files[f].size = size;
			rmtfs_ours[f] = true;
			printf("mpss: %u: the partition %s (%s): %llu bytes from the image (fw/modem/%s)\n", step,
			    rmtfs_files[f].partition, rmtfs_files[f].path, size, rmtfs_files[f].partition);
			loaded++;
			continue;
		}
		if (error != 0 || size == 0 || size > (64u << 20)) {
			printf("mpss: %u: the partition %s: %s (%d)\n", step, rmtfs_files[f].partition, error == ENXIO ?
			    "no storage to read it from (the loader was not asked for ufs=2), and no fw/modem/%s in the image" :
			    "not read, and no fw/modem/%s in the image", error, rmtfs_files[f].partition);
			continue;
		}
		if (rmtfs_files[f].data == NULL || rmtfs_files[f].size != size) {
			if (rmtfs_ours[f] && rmtfs_files[f].data != NULL) {
				kfree_data(rmtfs_files[f].data, rmtfs_files[f].size);
			}
			rmtfs_files[f].data = kalloc_data(size, Z_WAITOK | Z_ZERO);
			rmtfs_files[f].size = rmtfs_files[f].data == NULL ? 0 : size;
			rmtfs_ours[f] = rmtfs_files[f].data != NULL;
		}
		if (rmtfs_files[f].data == NULL) {
			printf("mpss: %u: no memory for %s (%llu bytes)\n", step, rmtfs_files[f].partition, size);
			continue;
		}
		error = hakios_ufs_read_partition(rmtfs_files[f].partition, 0, rmtfs_files[f].data, size, NULL);
		if (error != 0) {
			printf("mpss: %u: the partition %s: read error %d\n", step, rmtfs_files[f].partition, error);
			continue;
		}
		printf("mpss: %u: the partition %s (%s): %llu bytes read into memory of ours\n", step, rmtfs_files[f].partition,
		    rmtfs_files[f].path, size);
		rmtfs_settle(f);
		loaded++;
	}
	{
		/* (are the bytes we hand the modem really the phone's? the first eight and a sum) */
		for (unsigned f = 0; f < 4; f++) {
			uint64_t sum = 0;
			const uint8_t *d = rmtfs_files[f].data;

			if (d == NULL || rmtfs_files[f].size < 16) {
				continue;
			}
			for (uint64_t i = 0; i < 512; i++) {
				sum = (sum ^ d[i]) * 0x100000001b3ull;
			}
			tell("mpss: the first bytes of the four: %s %llu bytes %02x%02x%02x%02x%02x%02x%02x%02x sum %#llx\n",
			    rmtfs_files[f].partition, rmtfs_files[f].size, d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7], sum);
		}
	}
	return loaded;
}

/*
 * The buffer, once. The modem's requests carry addresses of 32 bits, so it has to be below 4 GB,
 * and the kernel's free memory there is not to be had in one piece of 2.5 MB; so it is the first
 * 2.5 MB of the memory reserved for the compute DSP (dt: reserved-memory cdsp@9c700000, 30 MB,
 * no-map: nothing of ours uses it, and the CDSP is never started here), through an uncached
 * window, as the modem reads it.
 */
/* The phone's own rmtfs region: Android's rmt_storage maps a UIO device called "rmtfs" here, 0x300000
   bytes, which is exactly the 3,145,728 the modem asks for. A hole in DRAM (0xFB000000) is not usable: the
   modem faults in its EFS code and takes the machine down with it. */
#define RMTFS_BUFFER_PA_DEFAULT 0xd6a00000ull   /* dt: a window into reserved-memory cdsp@... (the CDSP is not started here) */

static bool
rmtfs_buffer_make(void)
{
	if (rmtfs_window != NULL) {
		return true;
	}
	rmtfs_buffer_pa = RMTFS_BUFFER_PA_DEFAULT;
	PE_parse_boot_argn("modem_buffer", &rmtfs_buffer_pa, sizeof(rmtfs_buffer_pa));      /* (another region, to try) */
	rmtfs_window = (volatile uint8_t *)ml_io_map_unmappable((vm_offset_t)rmtfs_buffer_pa, RMTFS_BUFFER_SIZE, VM_WIMG_IO);
	if (rmtfs_window == NULL) {
		tell("mpss: %u: the modem's buffer at %#llx cannot be mapped\n", step, rmtfs_buffer_pa);
		return false;
	}
	rmtfs_buffer = (vm_offset_t)rmtfs_window;
	for (uint32_t i = 0; i < RMTFS_BUFFER_SIZE; i += 8) {
		*(volatile uint64_t *)(rmtfs_window + i) = 0;
	}
	settle();
	tell("mpss: %u: the modem's buffer: %u bytes at %#llx (the compute DSP's memory, unused here)\n", step, RMTFS_BUFFER_SIZE,
	    rmtfs_buffer_pa);
	return true;
}

/*
 * TrustZone asked to let the modem into the buffer (Linux's qcom_scm_assign_mem(): the memory, who
 * has it now, who is to have it and how), or, with `in` false, out of it again.
 */
static bool
rmtfs_share(bool in)
{
	struct {
		uint64_t address, size;                 /* +0: the memory */
		uint64_t pad0[6];
		uint32_t sources[3];                    /* +64: who has it */
		uint32_t pad1[13];
		struct {                                /* +128: who is to have it */
			uint32_t vmid, permission;
			uint64_t context;
			uint32_t context_size, unused;
		} destinations[3];
		uint8_t pad2[40];
		uint64_t more[7];                       /* +240: the arguments beyond the registers */
	} *page;
	vm_offset_t memory = 0;
	uint64_t answer = ~0ull, pa;
	unsigned sources, destinations;
	int32_t result;

	if (rmtfs_buffer == 0 || rmtfs_shared == in) {
		return rmtfs_buffer != 0;
	}
	if (kmem_alloc(kernel_map, &memory, PAGE_SIZE, KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		tell("mpss: %u: no page for the buffer assignment\n", step);
		return false;
	}
	page = (void *)memory;
	page->address = rmtfs_buffer_pa;
	page->size = RMTFS_BUFFER_SIZE;
	if (in) {
		page->sources[0] = VMID_HLOS;
		sources = 1;
		page->destinations[0].vmid = VMID_HLOS;
		page->destinations[0].permission = VM_PERM_RW;
		page->destinations[1].vmid = VMID_MSS_MSA;
		page->destinations[1].permission = VM_PERM_RW;
		page->destinations[2].vmid = VMID_NAV;
		page->destinations[2].permission = VM_PERM_RW;
		destinations = option("modem_no_nav") ? 2 : 3;
	} else {
		page->sources[0] = VMID_HLOS;
		page->sources[1] = VMID_MSS_MSA;
		page->sources[2] = VMID_NAV;
		sources = option("modem_no_nav") ? 2 : 3;
		page->destinations[0].vmid = VMID_HLOS;
		page->destinations[0].permission = VM_PERM_RW;
		destinations = 1;
	}
	pa = kvtophys(memory);
	page->more[0] = sources * 4;                                    /* argument 3: the size of the sources */
	page->more[1] = pa + 128;                                       /* 4: the destinations */
	page->more[2] = destinations * sizeof(page->destinations[0]);   /* 5: their size */
	page->more[3] = 0;                                              /* 6: spare */
	for (vm_offset_t line = memory; line < memory + PAGE_SIZE; line += 64) {
		__asm__ volatile ("dc civac, %0" : : "r" (line));
	}
	settle();
	announce(in ? "ask TrustZone to let the modem into our buffer for its files (the memory assigned to HLOS and MSS, both "
	    "read and write)" : "ask TrustZone to take the buffer back from the modem (assigned to HLOS alone)");
	result = scm(in ? "to share the buffer with the modem" : "to take the buffer back", SCM_MP_ASSIGN, SCM_ASSIGN_ARGUMENTS, pa, 16,
	    pa + 64, pa + 240, &answer);
	kmem_free(kernel_map, memory, PAGE_SIZE);
	if (result != 0 || answer != 0) {
		tell("mpss: %u: TRUSTZONE DOES NOT %s: the call returns %d, its answer is %#llx\n", step, in ? "SHARE THE BUFFER" :
		    "TAKE THE BUFFER BACK", result, answer);
		return false;
	}
	rmtfs_shared = in;
	tell("mpss: %u: %s\n", step, in ? "THE MODEM MAY USE THE BUFFER" : "the buffer is ours alone again");
	if (in && option("modem_share_test")) {
		/* (an experiment: is the buffer still ours to write, now that it is shared? said aloud before and after) */
		tell("mpss: %u: about to write a word into the shared buffer at %#llx, and read it back\n", step, rmtfs_buffer_pa + 0x200);
		*(volatile uint32_t *)(rmtfs_window + 0x200) = 0x52545346;
		settle();
		tell("mpss: %u: the shared buffer takes our write: it reads %#x\n", step, *(volatile uint32_t *)(rmtfs_window + 0x200));
	}
	return true;
}

/* A TLV of a QMI message: its value and length, or NULL. */
static const uint8_t *
qmi_tlv(const uint8_t *m, size_t length, uint8_t type, uint16_t *size)
{
	for (size_t at = 7; at + 3 <= length;) {
		uint16_t n = (uint16_t)(m[at + 1] | m[at + 2] << 8);

		if (at + 3 + n > length) {
			return NULL;
		}
		if (m[at] == type) {
			*size = n;
			return m + at + 3;
		}
		at += 3 + n;
	}
	return NULL;
}

static uint32_t
le32(const uint8_t *p)
{
	return (uint32_t)(p[0] | p[1] << 8 | p[2] << 16 | p[3] << 24);
}

/* The modem's request for its files: answered, the one TLV the answer carries besides the result made here. From the link's thread. */
static void
rmtfs_receive(__unused void *context, uint32_t node, uint32_t port, const void *data, size_t length)
{
	if (rmtfs_frozen) {
		return;
	}
	const uint8_t *m = data, *value;
	uint8_t answer[256], *tlv;
	uint16_t message, size = 0, result = 0, error = 0, extra = 0;
	unsigned file = 4;

	if (length < 7 || m[0] != QMI_REQUEST) {
		return;
	}
	message = (uint16_t)(m[3] | m[4] << 8);
	rmtfs_requests++;
	if (rmtfs_id_count < 8) {
		rmtfs_ids[rmtfs_id_count] = message;
		rmtfs_why[rmtfs_id_count] = 0;
		rmtfs_id_count++;
	}
	tell("mpss: rmtfs: request %#x, %u bytes\n", message, (unsigned)length);
	bzero(answer, sizeof(answer));
	answer[0] = QMI_RESPONSE;
	answer[1] = m[1];
	answer[2] = m[2];
	answer[3] = m[3];
	answer[4] = m[4];
	tlv = answer + 7 + 7;                   /* (the result TLV, 7 bytes, comes first) */
	switch (message) {
	case RMTFS_OPEN:
		/* (the path: the TLV's value is the string itself, with no length in front -- the modem sends it so) */
		value = qmi_tlv(m, length, 1, &size);
		for (unsigned f = 0; value != NULL && f < 4; f++) {
			if (size == strlen(rmtfs_files[f].path) && memcmp(value, rmtfs_files[f].path, size) == 0) {
				file = f;
			}
		}
		if (file == 4 || rmtfs_files[file].data == NULL) {
			if (rmtfs_id_count > 0) { rmtfs_why[rmtfs_id_count - 1] = 1; }
			tell("mpss: rmtfs: the modem opens \"%.*s\": NOT HERE\n", value != NULL ? (int)(size < 64 ? size : 64) : 0,
			    value != NULL ? (const char *)value : "");
			result = QMI_RESULT_FAILURE;
			error = QMI_ERR_INTERNAL;
			rmtfs_refused++;
			break;
		}
		rmtfs_files[file].open = true;
		printf("mpss: rmtfs: the modem opens %s (%s, %llu bytes): caller %u\n", rmtfs_files[file].path, rmtfs_files[file].partition,
		    rmtfs_files[file].size, file + 1);
		tlv[0] = 0x10;                  /* the caller's id: the file's number plus one */
		tlv[1] = 4;
		tlv[2] = 0;
		tlv[3] = (uint8_t)(file + 1);
		extra = 7;
		break;
	case RMTFS_CLOSE:
		value = qmi_tlv(m, length, 1, &size);
		file = value != NULL && size == 4 && le32(value) >= 1 && le32(value) <= 4 ? le32(value) - 1 : 4;
		if (file < 4) {
			rmtfs_files[file].open = false;
			printf("mpss: rmtfs: the modem closes %s\n", rmtfs_files[file].path);
		}
		break;
	case RMTFS_ALLOC_BUFF:
		value = qmi_tlv(m, length, 2, &size);
		if (value == NULL || size != 4 || le32(value) > RMTFS_BUFFER_SIZE || rmtfs_buffer == 0 || !rmtfs_shared) {
			if (rmtfs_id_count > 0) { rmtfs_why[rmtfs_id_count - 1] = 2; }
			tell("mpss: rmtfs: the modem asks for a buffer of %u bytes: NOT GIVEN (ours is %u, %s)\n", value != NULL && size == 4 ?
			    le32(value) : 0, RMTFS_BUFFER_SIZE, rmtfs_shared ? "shared" : "NOT SHARED");
			result = QMI_RESULT_FAILURE;
			error = QMI_ERR_INTERNAL;
			rmtfs_refused++;
			break;
		}
		tell("mpss: rmtfs: the modem asks for a buffer of %u bytes: given ours at %#llx\n", le32(value), rmtfs_buffer_pa);
		tlv[0] = 0x10;
		tlv[1] = 8;
		tlv[2] = 0;
		for (unsigned b = 0; b < 8; b++) {
			tlv[3 + b] = (uint8_t)(rmtfs_buffer_pa >> (8 * b));
		}
		extra = 11;
		break;
	case RMTFS_RW_IOVEC: {
		const uint8_t *direction = qmi_tlv(m, length, 2, &size), *entries;
		uint16_t direction_size = size, entries_size = 0;
		bool write;
		unsigned count;

		value = qmi_tlv(m, length, 1, &size);
		entries = qmi_tlv(m, length, 3, &entries_size);
		file = value != NULL && size == 4 && le32(value) >= 1 && le32(value) <= 4 ? le32(value) - 1 : 4;
		if (file == 4 || !rmtfs_files[file].open || direction == NULL || direction_size != 1 || entries == NULL || entries_size < 1 ||
		    entries_size != 1 + 12 * entries[0] || rmtfs_window == NULL) {
			result = QMI_RESULT_FAILURE;
			error = QMI_ERR_MALFORMED;
			rmtfs_refused++;
			break;
		}
		write = direction[0] != 0;
		count = entries[0];
		{
			uint32_t mirror = 0;

			/* (an experiment: every read served out of the first file, so the second answer carries bytes
			   the modem has already taken once) */
			if (!write && file != 0 && PE_parse_boot_argn("modem_rmtfs_mirror", &mirror, sizeof(mirror)) && mirror != 0) {
				tell("mpss: rmtfs: %s's bytes served for %s (modem_rmtfs_mirror)\n", rmtfs_files[0].partition,
				    rmtfs_files[file].partition);
				file = 0;
			}
		}
		{
			/* (an experiment: the first request waited on, said aloud before and after, for the log to catch what follows) */
			static bool first = true;
			uint32_t delay = 0;

			if (first && PE_parse_boot_argn("modem_rmtfs_delay", &delay, sizeof(delay)) && delay != 0) {
				tell("mpss: rmtfs: the modem's first request (%s %u pieces of %s, from sector %u, %u sectors, to %#x): waiting %u s "
				    "before it is served\n", write ? "write" : "read", count, rmtfs_files[file].partition, le32(entries + 1),
				    le32(entries + 9), le32(entries + 5), delay);
				for (uint32_t ms = 0; ms < delay * 1000; ms++) {
					sleep_ms(1);
				}
				tell("mpss: rmtfs: serving it now\n");
			}
			first = false;
		}
		{
			uint32_t max_sectors = 0;

			if (PE_parse_boot_argn("modem_rmtfs_max_sectors", &max_sectors, sizeof(max_sectors)) && max_sectors != 0) {
				uint64_t asked = 0;

				for (unsigned e = 0; e < count; e++) {
					asked += le32(entries + 9 + 12 * e);
				}
				if (asked > max_sectors) {
					rmtfs_refused++;
					tell("mpss: rmtfs: the modem asks for %llu sectors of %s: TOO MUCH (limit %u)\n", asked,
					    rmtfs_files[file].partition, max_sectors);
					result = QMI_RESULT_FAILURE;
					error = QMI_ERR_INTERNAL;
					break;
				}
			}
		}
		if (option("modem_rmtfs_rw_off")) {
			/* (an experiment: the modem is told no, and the buffer is not touched from here) */
			printf("mpss: rmtfs: the modem %s %u pieces of %s: REFUSED (modem_rmtfs_rw_off)\n", write ? "writes" : "reads", count,
			    rmtfs_files[file].partition);
			result = QMI_RESULT_FAILURE;
			error = QMI_ERR_INTERNAL;
			rmtfs_refused++;
			break;
		}
		for (unsigned e = 0; e < count && result == 0; e++) {
			uint64_t sector = le32(entries + 1 + 12 * e), physical = le32(entries + 5 + 12 * e), sectors = le32(entries + 9 + 12 * e);
			uint64_t bytes = sectors * RMTFS_SECTOR;

			if (physical < rmtfs_buffer_pa || physical - rmtfs_buffer_pa + bytes > RMTFS_BUFFER_SIZE ||
			    sector * RMTFS_SECTOR + bytes > rmtfs_files[file].size) {
				if (rmtfs_id_count > 0) { rmtfs_why[rmtfs_id_count - 1] = 3; }
				tell("mpss: rmtfs: %s %llu sectors from %llu of %s at %#llx: OUTSIDE THE FILE OR THE BUFFER\n", write ? "write" :
				    "read", sectors, sector, rmtfs_files[file].partition, physical);
				result = QMI_RESULT_FAILURE;
				error = QMI_ERR_MALFORMED;
				rmtfs_refused++;
				break;
			}
			if (write) {
				memcpy(rmtfs_files[file].data + sector * RMTFS_SECTOR, rmtfs_window + (physical - rmtfs_buffer_pa), bytes);
				rmtfs_sectors_written += sectors;
			} else {
				bool blank = false;
				uint64_t began = now_us();

				PE_parse_boot_argn("modem_rmtfs_blank", &blank, sizeof(blank));
				if (blank) {
					memset(rmtfs_window + (physical - rmtfs_buffer_pa), 0, bytes);
				} else {
					uint64_t zero_after = 0;
					uint64_t at = physical - rmtfs_buffer_pa;

					memcpy(rmtfs_window + at,
					    rmtfs_files[file].data + sector * RMTFS_SECTOR, bytes);
					if (PE_parse_boot_argn("modem_rmtfs_zero_after", &zero_after, sizeof(zero_after)) &&
					    zero_after < bytes) {
						/* (an experiment: a header and nothing behind it) */
						memset(rmtfs_window + at + zero_after, 0, bytes - zero_after);
					}
				}
				settle();
				if (bytes >= 4096) {
					tell("mpss: rmtfs: %llu bytes into the window in %llu us\n", bytes, now_us() - began);
				}
				rmtfs_sectors_read += sectors;
			}
		}
		if (!write && count > 0 && entries != NULL && rmtfs_reads == 0) {
			/* (the first read of a run: what does the modem say this partition is, word by word?) */
			tell("mpss: rmtfs: the first read asks for %u entr%s; our file %u is %s; words:", count,
			    count == 1 ? "y" : "ies", file, rmtfs_files[file].partition);
			for (unsigned w = 0; w < count * 3u && w < 8; w++) {
				tell(" %08x", le32(entries + w));
			}
			tell("\n");
		}
		rmtfs_rd_file = file;
		rmtfs_rd_count = count;
		if (!write && count > 0 && entries != NULL) {
			rmtfs_rd_sector = (uint32_t)le32(entries + 1);
			rmtfs_rd_sectors = (uint32_t)le32(entries + 9);
			rmtfs_rd_physical = (uint64_t)le32(entries + 5);
			if (rmtfs_rd_physical >= rmtfs_buffer_pa) {
				const uint8_t *w = (const uint8_t *)(rmtfs_window + (rmtfs_rd_physical - rmtfs_buffer_pa));
				const uint8_t *s = rmtfs_files[file].data != NULL ?
				    rmtfs_files[file].data + (uint64_t)rmtfs_rd_sector * RMTFS_SECTOR : NULL;
				for (unsigned b = 0; b < 8; b++) {
					rmtfs_rd_window |= (uint64_t)w[b] << (8 * b);
					if (s != NULL) {
						rmtfs_rd_source |= (uint64_t)s[b] << (8 * b);
					}
				}
			}
		}
		settle();
		if (option("modem_rmtfs_rw_fake")) {
			/* (an experiment: the buffer is filled as asked, but the modem is told no: does the filling alone end the run?) */
			tell("mpss: rmtfs: the buffer is filled for the modem's %s of %s, and it is told NO (modem_rmtfs_rw_fake)\n",
			    write ? "write" : "read", rmtfs_files[file].partition);
			result = QMI_RESULT_FAILURE;
			error = QMI_ERR_INTERNAL;
			break;
		}
		if (!write) {
			rmtfs_reads_served++;
			if (rmtfs_silent_after != 0 && rmtfs_reads_served >= rmtfs_silent_after) {
				tell("mpss: rmtfs: %u read(s) served, now staying silent: what comes next is on the screen\n", rmtfs_reads_served);
				mpss_note("%02x txn %04x SILENT next", message, (unsigned)(m[1] << 8) | m[2]);
				settle();
				return;
			}
		}
		rmtfs_reads += !write;
		rmtfs_writes += write;
		if (rmtfs_reads + rmtfs_writes <= 12) {
			tell("mpss: rmtfs: the modem %s %u pieces of %s%s: served\n", write ? "writes" : "reads", count, rmtfs_files[file].partition,
			    write ? " (kept in memory, not on the storage)" : "");
		}
		if (1 + 12 * count <= 200) {
			/* (the pieces, as the modem sent them: AOSP's rmt_storage answers a read with its iovec) */
			uint16_t pieces = (uint16_t)(1 + 12 * count);

			tlv[0] = 0x10;
			tlv[1] = (uint8_t)(pieces & 0xff);
			tlv[2] = (uint8_t)((pieces >> 8) & 0xff);
			memcpy(tlv + 3, entries, pieces);
			extra = 3 + pieces;
		}
		break;
	}
	case RMTFS_GET_DEV_ERROR:
		tlv[0] = 0x10;                  /* the device's error status: none */
		tlv[1] = 1;
		tlv[2] = 0;
		tlv[3] = 0;
		extra = 4;
		break;
	default:
		if (rmtfs_id_count > 0) { rmtfs_why[rmtfs_id_count - 1] = 4; }
		tell("mpss: rmtfs: a request this does not know (%#x, %zu bytes)\n", message, length);
		result = QMI_RESULT_FAILURE;
		error = QMI_ERR_MALFORMED;
		break;
	}
	answer[5] = (uint8_t)(7 + extra);
	answer[6] = (uint8_t)((7 + extra) >> 8);
	answer[7] = 2;                          /* the result TLV */
	answer[8] = 4;
	answer[9] = 0;
	answer[10] = (uint8_t)result;
	answer[11] = (uint8_t)(result >> 8);
	answer[12] = (uint8_t)error;
	answer[13] = (uint8_t)(error >> 8);
	mpss_note("%02x txn %04x len %u ans %u/%u", message, (unsigned)(m[1] << 8) | m[2], (unsigned)length, (unsigned)result, (unsigned)error);
	mpss_checkpoint();
	if (rmtfs_port != NULL) {
		int sent = qrtr_send(rmtfs_port, node, port, answer, 7 + 7 + extra);

		if (sent != 0) {
			tell("mpss: rmtfs: the answer to %#x is NOT SENT (%d)\n", message, sent);
		}
	}

	if (message == 0x3) {
		int halt = 0;

		rmtfs_answered_reads++;
		if (PE_parse_boot_argn("modem_rmtfs_halt", &halt, sizeof(halt)) && halt != 0 &&
		    rmtfs_answered_reads == (unsigned)halt) {
			mpss_note("FROZEN after read %u: nothing more is touched", rmtfs_answered_reads);
			tell("mpss: rmtfs: read %u is answered; frozen from here on purpose\n", rmtfs_answered_reads);
			rmtfs_frozen = true;
			return;
		}
	}
}

/* Our service announced to a node (its control port): a "new server", or the empty one that ends an answer to a lookup. */
static void
qrtr_announce(uint32_t node, unsigned server, bool end)
{
	struct qrtr_control packet = { .command = QRTR_NEW_SERVER };

	if (!end) {
		packet.words[0] = our_servers[server].service;
		packet.words[1] = our_servers[server].instance;
		packet.words[2] = QRTR_US;
		packet.words[3] = our_servers[server].port;
	}
	qrtr_out_packet(QRTR_NEW_SERVER, QRTR_CONTROL, node, QRTR_CONTROL, &packet, sizeof(packet));
}

static void
qrtr_announce_all(uint32_t node)
{
	for (unsigned i = 0; i < sizeof(our_servers) / sizeof(our_servers[0]); i++) {
		if (our_servers[i].port != 0) {
			qrtr_announce(node, i, false);
		}
	}
}

static void tftp_receive(void *context, uint32_t node, uint32_t port, const void *data, size_t length);
static void servreg_receive(void *context, uint32_t node, uint32_t port, const void *data, size_t length);
static struct hakios_qrtr_port *tftp_port, *servreg_port;
static bool ipa_qmi_start(void);
static void ipa_qmi_stop(void);
static struct hakios_qrtr_port *ipa_host_port;

/* The port, and the service on it; the partitions are read in step 2, the buffer shared in step 7. */
/*
 * The checkpoint block of the previous run, printed at the start of this one (modem_checkpoint_read=1):
 * the only way to read what went on in the eighty milliseconds before the modem took the platform down.
 */
extern int hakios_ufs_checkpoint_read(void *data, uint64_t len);

/* (the read goes through the loader, and the loader is busy with the modem just then: never in the
 * thread that starts the modem, and never before the modem has been started) */
static void mpss_checkpoint_show_body(void);

static void
mpss_checkpoint_show_thread(__unused void *parameter, __unused wait_result_t result)
{
	delay_for_interval(12, NSEC_PER_SEC);
	mpss_checkpoint_show_body();
	thread_terminate(current_thread());
}

static void
mpss_checkpoint_show_thread_start(void)
{
	static bool started;
	thread_t thread;
	uint32_t read = 0;

	if (started || !PE_parse_boot_argn("modem_checkpoint_read", &read, sizeof(read)) || read == 0) {
		return;
	}
	if (kernel_thread_start(mpss_checkpoint_show_thread, NULL, &thread) == KERN_SUCCESS) {
		started = true;
		thread_deallocate(thread);
	}
}
static void
mpss_checkpoint_show_body(void)
{
	static char block[4096];
	char *line, *next;
	uint32_t on = 0;

	if (!PE_parse_boot_argn("modem_checkpoint_read", &on, sizeof(on)) || on == 0) {
		return;
	}
	int error = 0;

	for (unsigned tries = 0; tries < 40; tries++) {
		error = hakios_ufs_checkpoint_read(block, sizeof(block) - 1);
		if (error == 0) {
			break;
		}
		sleep_ms(250);
	}
	if (error != 0) {
		tell("mpss: checkpoint: the block could not be read (%d)\n", error);
		return;
	}
	block[sizeof(block) - 1] = 0;
	tell("mpss: checkpoint: the previous run wrote:\n");
	for (line = block; line != NULL && *line != 0; line = next) {
		next = strchr(line, '\n');
		if (next != NULL) {
			*next++ = 0;
		}
		tell("mpss: checkpoint:   %s\n", line);
	}
}


/* Experimental QRTR service 770 (IMSD v1), including the two DCM PDP requests. */
static struct hakios_qrtr_port *imsd_test_port;
static LCK_MTX_DECLARE(ims_lock, &mpss_lock_group);
static bool imsd_dcm_active, imsd_dcm_notified;
static uint32_t imsd_dcm_node, imsd_dcm_port_number, imsd_dcm_cookie, imsd_dcm_instance;
static uint32_t imsd_dcm_subscription, imsd_dcm_slot;
static uint8_t imsd_dcm_pdp_id = 21;
static bool ims_pdn_apn_type;
void hakios_imsd_dcm_set_bearer_ipv6(const uint8_t ipv6[16]);
static uint16_t imsd_dcm_indication_transaction = 0x100;
static unsigned imsd_dcm_requests, imsd_dcm_indications;
static char imsd_dcm_apn[64];
static bool ims_dcm_bearer_required;
static void imsd_dcm_wake_bearer(void);
static void imsd_dcm_notify_ready(void);

static const uint8_t *
imsd_dcm_tlv(const uint8_t *message, size_t length, uint8_t wanted, size_t *value_length)
{
	size_t at = 7;

	while (at + 3 <= length) {
		size_t n = (size_t)message[at + 1] | (size_t)message[at + 2] << 8;
		if (at + 3 + n > length) {
			return NULL;
		}
		if (message[at] == wanted) {
			*value_length = n;
			return message + at + 3;
		}
		at += 3 + n;
	}
	return NULL;
}

static uint32_t
imsd_dcm_u32(const uint8_t *value)
{
	return (uint32_t)value[0] | (uint32_t)value[1] << 8 | (uint32_t)value[2] << 16 | (uint32_t)value[3] << 24;
}

static size_t
imsd_dcm_add_tlv(uint8_t *buffer, size_t at, size_t capacity, uint8_t type, const uint8_t *value, size_t length)
{
	if (length > 0xfffe || at + 3 + length > capacity) {
		return 0;
	}
	buffer[at++] = type;
	buffer[at++] = (uint8_t)length;
	buffer[at++] = (uint8_t)(length >> 8);
	memcpy(buffer + at, value, length);
	return at + length;
}

static void ims_ev_wds_trigger(void);

static void
imsd_dcm_request(uint32_t node, uint32_t port, const uint8_t *message, size_t length, uint16_t message_id)
{
	uint8_t answer[96], value[68];
	size_t n, at = 7, value_length;
	const uint8_t *tlv;
	uint32_t apn_type = 0, rat = 0, family = 0, cookie = 0, instance = 0, subscription = 0, slot = 0;
	int sent;

	if (message_id == 0x20) {
		imsd_dcm_apn[0] = 0;
		tlv = imsd_dcm_tlv(message, length, 0x01, &value_length);
		if (tlv != NULL && value_length >= 17 && tlv[0] > 0 && tlv[0] < sizeof(imsd_dcm_apn) &&
		    1 + tlv[0] + 16 <= value_length) {
			memcpy(imsd_dcm_apn, tlv + 1, tlv[0]);
			imsd_dcm_apn[tlv[0]] = 0;
			apn_type = imsd_dcm_u32(tlv + 1 + tlv[0]);
			rat = imsd_dcm_u32(tlv + 5 + tlv[0]);
			family = imsd_dcm_u32(tlv + 9 + tlv[0]);
		}
		tlv = imsd_dcm_tlv(message, length, 0x10, &value_length);
		if (tlv != NULL && value_length >= 4) {
			cookie = imsd_dcm_u32(tlv);
		}
		tlv = imsd_dcm_tlv(message, length, 0x11, &value_length);
		if (tlv != NULL && value_length >= 4) {
			subscription = imsd_dcm_u32(tlv);
		}
		tlv = imsd_dcm_tlv(message, length, 0x12, &value_length);
		if (tlv != NULL && value_length >= 4) {
			slot = imsd_dcm_u32(tlv);
		}
		tlv = imsd_dcm_tlv(message, length, 0x13, &value_length);
		if (tlv != NULL && value_length >= 4) {
			instance = imsd_dcm_u32(tlv);
		}
		lck_mtx_lock(&ims_lock);
		imsd_dcm_node = node;
		imsd_dcm_port_number = port;
		imsd_dcm_cookie = cookie;
		imsd_dcm_instance = instance;
		imsd_dcm_subscription = subscription;
		imsd_dcm_slot = slot;
		imsd_dcm_pdp_id = ims_pdn_apn_type ? 1 : 21;
		imsd_dcm_active = true;
		imsd_dcm_notified = false;
		imsd_dcm_requests++;
		if (ims_dcm_bearer_required) {
			imsd_dcm_wake_bearer();
		}
		ims_ev_wds_trigger();
		lck_mtx_unlock(&ims_lock);
		tell("mpss: imsd: DCM PDP_ACTIVATE apn=%s apn_type=%u rat=%u family=%u cookie=%u subscription=%u slot=%u instance=%u -> immediate PDP_ID=%u\n",
		    imsd_dcm_apn, apn_type, rat, family, cookie, subscription, slot, instance, (unsigned)imsd_dcm_pdp_id);
		answer[0] = 2;
		answer[1] = message[1];
		answer[2] = message[2];
		answer[3] = message[3];
		answer[4] = message[4];
		memset(value, 0, 4);
		at = imsd_dcm_add_tlv(answer, at, sizeof(answer), 0x02, value, 4);
		value[0] = imsd_dcm_pdp_id;
		if (at != 0) {
			at = imsd_dcm_add_tlv(answer, at, sizeof(answer), 0x10, value, 1);
		}
		if (at != 0) {
			value[0] = (uint8_t)cookie;
			value[1] = (uint8_t)(cookie >> 8);
			value[2] = (uint8_t)(cookie >> 16);
			value[3] = (uint8_t)(cookie >> 24);
			at = imsd_dcm_add_tlv(answer, at, sizeof(answer), 0x11, value, 4);
		}
		if (at != 0) {
			value[0] = (uint8_t)instance;
			value[1] = (uint8_t)(instance >> 8);
			value[2] = (uint8_t)(instance >> 16);
			value[3] = (uint8_t)(instance >> 24);
			at = imsd_dcm_add_tlv(answer, at, sizeof(answer), 0x12, value, 4);
		}
		if (at == 0) {
			tell("mpss: imsd: DCM PDP_ACTIVATE response encoding failed\n");
			return;
		}
		n = at - 7;
		answer[5] = (uint8_t)n;
		answer[6] = (uint8_t)(n >> 8);
		sent = qrtr_send(imsd_test_port, node, port, answer, at);
		tell("mpss: imsd: DCM PDP_ACTIVATE_RSP pdp=%u seq=%u inst=%u bytes=%zu -> %d\n",
		    (unsigned)imsd_dcm_pdp_id, cookie, instance, at, sent);
		imsd_dcm_notify_ready();
		return;
	}
	if (message_id == 0x21) {
		uint8_t pdp_id = imsd_dcm_pdp_id;
		tlv = imsd_dcm_tlv(message, length, 0x01, &value_length);
		if (tlv != NULL && value_length >= 1) {
			pdp_id = tlv[0];
		}
		tlv = imsd_dcm_tlv(message, length, 0x10, &value_length);
		if (tlv != NULL && value_length >= 4) {
			instance = imsd_dcm_u32(tlv);
		}
		lck_mtx_lock(&ims_lock);
		imsd_dcm_active = false;
		imsd_dcm_notified = false;
		lck_mtx_unlock(&ims_lock);
		answer[0] = 2;
		answer[1] = message[1];
		answer[2] = message[2];
		answer[3] = message[3];
		answer[4] = message[4];
		memset(value, 0, 4);
		at = imsd_dcm_add_tlv(answer, at, sizeof(answer), 0x02, value, 4);
		value[0] = pdp_id;
		if (at != 0) {
			at = imsd_dcm_add_tlv(answer, at, sizeof(answer), 0x10, value, 1);
		}
		if (at != 0) {
			value[0] = (uint8_t)instance;
			value[1] = (uint8_t)(instance >> 8);
			value[2] = (uint8_t)(instance >> 16);
			value[3] = (uint8_t)(instance >> 24);
			at = imsd_dcm_add_tlv(answer, at, sizeof(answer), 0x11, value, 4);
		}
		if (at == 0) {
			return;
		}
		n = at - 7;
		answer[5] = (uint8_t)n;
		answer[6] = (uint8_t)(n >> 8);
		sent = qrtr_send(imsd_test_port, node, port, answer, at);
		tell("mpss: imsd: DCM PDP_DEACTIVATE_RSP pdp=%u bytes=%zu -> %d\n", (unsigned)pdp_id, at, sent);
		return;
	}
}

static uint32_t imsd_req_cnt;
static uint32_t imsd_last_msg;
static uint32_t imsd_last_txn;
static uint32_t imsd_pdp_cnt;
static uint64_t imsd_adv_ms;
static uint64_t imsd_mcfg_ms;
static char imsd_seq[224];
static uint32_t imsd_seq_n;
static size_t imsd_seq_at;

static void
imsd_test_receive(void *context, uint32_t node, uint32_t port, const void *data, size_t length)
{
	const uint8_t *message = data;
	uint8_t answer[96];
	uint16_t transaction, message_id;
	size_t shown;
	size_t reply_size;

	(void)context;
	if (length < 7) {
		return;
	}
	transaction = (uint16_t)(message[1] | message[2] << 8);
	message_id = (uint16_t)(message[3] | message[4] << 8);
	__atomic_fetch_add(&imsd_req_cnt, 1u, __ATOMIC_RELAXED);
	__atomic_store_n(&imsd_last_msg, message_id, __ATOMIC_RELAXED);
	__atomic_store_n(&imsd_last_txn, transaction, __ATOMIC_RELAXED);
	{
		uint64_t now_ms = (uint64_t)(now_us() / 1000ull);
		uint32_t idx = __atomic_fetch_add(&imsd_seq_n, 1u, __ATOMIC_RELAXED);
		if (idx < 8 && imsd_seq_at + 24 < sizeof(imsd_seq)) {
			uint64_t base = imsd_adv_ms ? imsd_adv_ms : now_ms;
			imsd_seq_at += (size_t)snprintf(imsd_seq + imsd_seq_at, sizeof(imsd_seq) - imsd_seq_at,
			    "%s%#x:%u@%llu:m%d", idx ? "," : "", message_id, transaction,
			    (unsigned long long)(now_ms - base), mcfg_seen ? 1 : 0);
		}
	}
	if (message_id == 0x20 || message_id == 0x21) {
		__atomic_fetch_add(&imsd_pdp_cnt, 1u, __ATOMIC_RELAXED);
	}
	tell("mpss: imsd: request from node %u port %u flags=%#x transaction=%#x message=%#x bytes=%zu t_ms=%llu mcfg=%d\n", node, port,
	    message[0], transaction, message_id, length, (unsigned long long)(now_us() / 1000ull), mcfg_seen ? 1 : 0);
	shown = length < 128 ? length : 128;
		for (size_t at = 0; at < shown; at++) {
			tell("%s%02x", at == 0 ? "mpss: imsd: raw " : " ", message[at]);
		}
		tell("%s\n", length > shown ? " ..." : "");
		if (message_id == 0x20 || message_id == 0x21) {
			imsd_dcm_request(node, port, message, length, message_id);
			return;
		}
		answer[0] = 2;                                  /* response */
	answer[1] = message[1];
	answer[2] = message[2];
	answer[3] = message[3];
	answer[4] = message[4];
	answer[5] = 7;
	answer[6] = 0;                                  /* one TLV: result */
	answer[7] = 2;
	answer[8] = 4;
	answer[9] = 0;
	answer[10] = (ims_pdn_apn_type && message_id != 0x34) ? 1 : 0;
	answer[11] = 0;
	answer[12] = (ims_pdn_apn_type && message_id != 0x34) ? 0x5e : 0;
	answer[13] = 0;
	/*
	 * qmi_csi_send_resp() IDL-encodes the C struct (8B qmi_response_type_v01
	 * for 0x23/0x33/0x34, 16B for 0x2e) into the standard 7B QMI wire TLV 0x02
	 * (02 04 00 00 00 00 00), giving a 14-byte QMI response.
	 */
	reply_size = 14;
	tell("mpss: imsd: TLV2 response message=%#x bytes=%zu res=%u err=%#x\n",
	    message_id, reply_size, (unsigned)answer[10], (unsigned)answer[12]);
	tell("mpss: imsd: acknowledgement of message %#x -> %d\n", message_id,
	    qrtr_send(imsd_test_port, node, port, answer, reply_size));
}

/* Opt-in QRTR service 0x28 (IMS RTP daemon, gated by modem_ims_rtp=1, default off). */
static struct hakios_qrtr_port *ims_rtp_port;
static uint16_t ims_rtp_ind_txn = 0x200;
static uint32_t ims_rtp_adv_port;
static uint32_t ims_rtp_req_cnt;
static uint32_t ims_rtp_rsp_cnt;
static uint32_t ims_rtp_ind_cnt;
static uint32_t ims_rtp_last_msg;
static uint32_t ims_rtp_last_txn;
static char ims_rtp_req_log[4][128];
static uint32_t ims_rtp_req_log_n;

static void
ims_rtp_record_req(uint16_t msg_id, uint16_t txn, const uint8_t *msg, size_t length)
{
	uint32_t idx = __atomic_fetch_add(&ims_rtp_req_log_n, 1u, __ATOMIC_RELAXED);
	if (idx >= 4) {
		return;
	}
	size_t at = (size_t)snprintf(ims_rtp_req_log[idx], sizeof(ims_rtp_req_log[idx]),
	    "msg=%#x txn=%#x len=%zu tlvs=", msg_id, txn, length);
	size_t off = 7;
	unsigned nt = 0;
	while (off + 3 <= length && nt < 8 && at + 8 < sizeof(ims_rtp_req_log[idx])) {
		uint8_t t = msg[off];
		uint16_t tl = (uint16_t)(msg[off + 1] | ((uint16_t)msg[off + 2] << 8));
		if (off + 3 + tl > length) {
			break;
		}
		if (tl == 4) {
			uint32_t v = (uint32_t)msg[off + 3] | ((uint32_t)msg[off + 4] << 8) |
			    ((uint32_t)msg[off + 5] << 16) | ((uint32_t)msg[off + 6] << 24);
			at += (size_t)snprintf(ims_rtp_req_log[idx] + at, sizeof(ims_rtp_req_log[idx]) - at,
			    "%s%02x:%u=%#x", nt ? "," : "", t, (unsigned)tl, v);
		} else if (tl == 2) {
			uint16_t v = (uint16_t)msg[off + 3] | ((uint16_t)msg[off + 4] << 8);
			at += (size_t)snprintf(ims_rtp_req_log[idx] + at, sizeof(ims_rtp_req_log[idx]) - at,
			    "%s%02x:%u=%#x", nt ? "," : "", t, (unsigned)tl, (unsigned)v);
		} else if (tl == 1) {
			at += (size_t)snprintf(ims_rtp_req_log[idx] + at, sizeof(ims_rtp_req_log[idx]) - at,
			    "%s%02x:%u=%#x", nt ? "," : "", t, (unsigned)tl, (unsigned)msg[off + 3]);
		} else {
			at += (size_t)snprintf(ims_rtp_req_log[idx] + at, sizeof(ims_rtp_req_log[idx]) - at,
			    "%s%02x:%u", nt ? "," : "", t, (unsigned)tl);
		}
		off += 3 + tl;
		nt++;
	}
	if (nt == 0 && at + 4 < sizeof(ims_rtp_req_log[idx])) {
		snprintf(ims_rtp_req_log[idx] + at, sizeof(ims_rtp_req_log[idx]) - at, "none");
	}
}

void
hakios_mpss_get_ims_rtp_stats(uint32_t *port, uint32_t *req, uint32_t *rsp,
    uint32_t *ind, uint32_t *last_msg, uint32_t *last_txn)
{
	if (port) *port = __atomic_load_n(&ims_rtp_adv_port, __ATOMIC_RELAXED);
	if (req) *req = __atomic_load_n(&ims_rtp_req_cnt, __ATOMIC_RELAXED);
	if (rsp) *rsp = __atomic_load_n(&ims_rtp_rsp_cnt, __ATOMIC_RELAXED);
	if (ind) *ind = __atomic_load_n(&ims_rtp_ind_cnt, __ATOMIC_RELAXED);
	if (last_msg) *last_msg = __atomic_load_n(&ims_rtp_last_msg, __ATOMIC_RELAXED);
	if (last_txn) *last_txn = __atomic_load_n(&ims_rtp_last_txn, __ATOMIC_RELAXED);
}

static void
ims_rtp_receive(void *context, uint32_t node, uint32_t port, const void *data, size_t length)
{
	const uint8_t *msg = data;
	uint8_t rsp[14], ind[96];
	uint16_t txn, msg_id;
	const uint8_t *tlv1 = NULL;
	size_t tlv1_len = 0, at;
	int sent;

	(void)context;
	if (msg == NULL || length < 7 || msg[0] != 0 || ims_rtp_port == NULL) {
		return;
	}
	txn = (uint16_t)(msg[1] | ((uint16_t)msg[2] << 8));
	msg_id = (uint16_t)(msg[3] | ((uint16_t)msg[4] << 8));
	__atomic_fetch_add(&ims_rtp_req_cnt, 1u, __ATOMIC_RELAXED);
	__atomic_store_n(&ims_rtp_last_msg, msg_id, __ATOMIC_RELAXED);
	__atomic_store_n(&ims_rtp_last_txn, txn, __ATOMIC_RELAXED);
	ims_rtp_record_req(msg_id, txn, msg, length);
	tell("mpss: ims-rtp: REQ msg=%#x txn=%#x len=%zu from=%u:%u t_ms=%llu\n",
	    msg_id, txn, length, node, port, (unsigned long long)(now_us() / 1000ull));
	/* Standard 14-byte QMI TLV 0x02 success response */
	rsp[0] = 0x02;
	rsp[1] = (uint8_t)txn;
	rsp[2] = (uint8_t)(txn >> 8);
	rsp[3] = (uint8_t)msg_id;
	rsp[4] = (uint8_t)(msg_id >> 8);
	rsp[5] = 7;
	rsp[6] = 0;
	rsp[7] = 0x02;
	rsp[8] = 4;
	rsp[9] = 0;
	rsp[10] = rsp[11] = rsp[12] = rsp[13] = 0;
	sent = qrtr_send(ims_rtp_port, node, port, rsp, sizeof(rsp));
	if (sent >= 0) __atomic_fetch_add(&ims_rtp_rsp_cnt, 1u, __ATOMIC_RELAXED);
	tell("mpss: ims-rtp: RSP msg=%#x bytes=%zu -> %d\n", msg_id, sizeof(rsp), sent);
	if (msg_id == 0x20) {
		tlv1 = imsd_dcm_tlv(msg, length, 0x01, &tlv1_len);
		at = 7;
		ind[0] = 0x04;
		ind[1] = (uint8_t)ims_rtp_ind_txn;
		ind[2] = (uint8_t)(ims_rtp_ind_txn >> 8);
		ims_rtp_ind_txn++;
		ind[3] = 0x20;
		ind[4] = 0;
		{
			uint8_t zero4[4] = { 0, 0, 0, 0 };
			at = imsd_dcm_add_tlv(ind, at, sizeof(ind), 0x01, zero4, 4);
			if (at != 0) at = imsd_dcm_add_tlv(ind, at, sizeof(ind), 0x10, zero4, 1);
			if (at != 0 && tlv1 != NULL && tlv1_len > 0 && tlv1_len <= 64) {
				at = imsd_dcm_add_tlv(ind, at, sizeof(ind), 0x11, tlv1, tlv1_len);
			}
		}
		if (at != 0) {
			size_t n = at - 7;
			ind[5] = (uint8_t)n;
			ind[6] = (uint8_t)(n >> 8);
			sent = qrtr_send(ims_rtp_port, node, port, ind, at);
			if (sent >= 0) __atomic_fetch_add(&ims_rtp_ind_cnt, 1u, __ATOMIC_RELAXED);
			tell("mpss: ims-rtp: IND 0x20 bytes=%zu -> %d\n", at, sent);
		}
	}
}


/*
 * Opt-in pure event-driven IMS/WDS state machine (modem_ims_ev=1, default off),
 * mirroring ios-hyper-gsi/drivers/board/mpss.c: strictly RSP-gated over QRTR,
 * with no timer polling loop.
 */
static struct hakios_qrtr_port *ims_ev_imss_port, *ims_ev_imsa_port, *ims_ev_wds_port;
static uint32_t ims_ev_imss_node, ims_ev_imss_peer;
static uint32_t ims_ev_imsa_node, ims_ev_imsa_peer;
static uint32_t ims_ev_wds_node, ims_ev_wds_peer;
static uint16_t ims_ev_txn = 0x700;
static int ims_ev_imss_arr, ims_ev_imss_bind = -1;
static uint32_t ims_ev_imss_8f_ok, ims_ev_imss_8f_err;
static int ims_ev_imsa_arr, ims_ev_imsa_bind = -1, ims_ev_imsa_ind = -1, ims_ev_imsa_st = -1;
static int ims_ev_post_imss = -1;
static uint32_t ims_ev_imsa_s16, ims_ev_imsa_s17;
static char ims_ev_imsa_rsp_log[192];
static size_t ims_ev_imsa_rsp_at;
static uint32_t ims_ev_imsa_rsp_n;
static int ims_ev_imsa_st_max = -1;
static uint32_t ims_ev_imsa_ind_n;
static char ims_ev_imsa_log[192];
static size_t ims_ev_imsa_at;
static uint32_t ims_ev_imsa_logged;
static char ims_ev_p3_apn[32];
static char ims_ev_profiles[256];
static size_t ims_ev_profiles_at;
static char ims_ev_prof_raw[3][160];
static uint8_t ims_ev_scan_idx;
static int ims_ev_wds_arr, ims_ev_wds_a2 = -1, ims_ev_wds_af = -1, ims_ev_wds_4d = -1;
static int ims_ev_wds_2b = -1, ims_ev_wds_20 = -1, ims_ev_wds_rsn = -1, ims_ev_wds_vt = -1, ims_ev_wds_vc;
static int ims_ev_wds_2d = -1, ims_ev_wds_ip6, ims_ev_wds_mtu;
static bool ims_ev_wds_started;
static bool ims_ev_wds_20_inflight;
static char ims_ev_imsa_err_msg[96];
static char ims_ev_imsa_20_raw[96];
static int ims_ev_ipa_37_sent = -1;
static int ims_ev_ipa_37_err = -1;
static uint16_t ims_ev_ipa_37_txn = 0x555;
static int ims_ev_ipa_4e_sent = -1;
static int ims_ev_ipa_4e_err = -1;
static char ims_ev_s20_log[160];
static size_t ims_ev_s20_at;
static bool ims_ev_full;
static int ims_ev_imss_full_ok, ims_ev_imss_full_err;
static uint16_t ims_ev_imss_full_err_msg;
static bool ims_ev_kick_en;
static volatile int ims_ev_kick_done;
static bool ims_ev_dms_rst_en;
static struct hakios_qrtr_port *ims_ev_dms_port;
static uint32_t ims_ev_dms_node, ims_ev_dms_peer;
static int ims_ev_dms_lpm_err = -1, ims_ev_dms_on_err = -1;
static int ims_ev_dms_step;
static struct hakios_qrtr_port *ims_ev_nas_port;
static uint32_t ims_ev_nas_node, ims_ev_nas_peer;
static int ims_ev_nas2e_sent = -1, ims_ev_nas2e_err = -1;
static int ims_ev_imsa_ind2_sent;
/* QMI IPA 0x37 TLVs as HyperOS sent them (logs/android-ims/imscap5.txt, 68.706985 s), 1042 bytes */
static const uint8_t ipa_filter_ex_android[1042] = {
	0x10, 0x0f, 0x04, 0x06, 0x01, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x10, 0xff, 0xff, 0xff, 0xff, 0xff,
	0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x00,
	0x00, 0x00, 0x01, 0x0c, 0x00, 0x00, 0x00, 0x01, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x01, 0x01, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x10, 0x00, 0x00, 0x00, 0xf0, 0x00, 0x00, 0x00, 0xe0,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x01,
	0x0c, 0x00, 0x00, 0x00, 0x01, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x00,
	0x00, 0x00, 0x02, 0x80, 0x00, 0x00, 0x01, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x03, 0x00, 0x00, 0x00, 0x01, 0x0c, 0x00, 0x00,
	0x00, 0x01, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x00, 0x00, 0x00, 0x08,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x18, 0xff, 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xfe, 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x01, 0x0c, 0x00, 0x00, 0x00, 0x01, 0xff,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x01, 0x18, 0xff, 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xfe, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x01, 0x0c, 0x00, 0x00, 0x00, 0x01, 0xff, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x01, 0x18, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03,
	0x00, 0x00, 0x00, 0x01, 0x0c, 0x00, 0x00, 0x00, 0x01, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x01,
};


static uint32_t ims_ev_wds_tries;
static uint64_t ims_ev_wds_last_ms;
static bool ims_ev_enabled;
static volatile int ims_ev_lte_up;
static void ims_ev_wds_try_dial(void);

static void
ims_ev_send(struct hakios_qrtr_port *p, uint32_t node, uint32_t peer, uint16_t msg, const uint8_t *tlvs, size_t len)
{
	uint8_t q[7 + 96];
	uint16_t txn;

	if (p == NULL || peer == 0 || len > sizeof(q) - 7) {
		return;
	}
	txn = ++ims_ev_txn;
	q[0] = 0x00;
	q[1] = (uint8_t)txn;
	q[2] = (uint8_t)(txn >> 8);
	q[3] = (uint8_t)msg;
	q[4] = (uint8_t)(msg >> 8);
	q[5] = (uint8_t)len;
	q[6] = (uint8_t)(len >> 8);
	if (len) {
		memcpy(q + 7, tlvs, len);
	}
	qrtr_send(p, node, peer, q, 7 + len);
}

static int
ims_ev_err(const uint8_t *m, size_t len)
{
	size_t vl = 0;
	const uint8_t *v = imsd_dcm_tlv(m, len, 0x02, &vl);
	if (v == NULL || vl < 4) {
		return -1;
	}
	return (int)(v[2] | ((uint16_t)v[3] << 8));
}

static void
ims_ev_imss_rx(void *ctx, uint32_t node, uint32_t port, const void *data, size_t len)
{
	const uint8_t *m = data;
	uint16_t msg;
	int err;

	(void)ctx; (void)node; (void)port;
	if (len < 7 || m[0] != 2) return;
	msg = (uint16_t)(m[3] | ((uint16_t)m[4] << 8));
	err = ims_ev_err(m, len);
	if (msg == 0x98) {
		ims_ev_imss_bind = err;
		if (err == 0) {
			static const uint8_t s26[] = { 0x13, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x26, 4, 0, 2, 0, 0, 0 };
			static const uint8_t s27[] = { 0x13, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x27, 4, 0, 2, 0, 0, 0 };
			static const uint8_t s2c[] = { 0x2c, 1, 0, 1, 0x2d, 1, 0, 0 };
			static const uint8_t svc[] = { 0x10, 1, 0, 1, 0x11, 1, 0, 0, 0x14, 1, 0, 1 };
			static const uint8_t s23[] = { 0x13, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x23, 1, 0, 0 };
			ims_ev_send(ims_ev_imss_port, ims_ev_imss_node, ims_ev_imss_peer, 0x8f, s26, sizeof(s26));
			ims_ev_send(ims_ev_imss_port, ims_ev_imss_node, ims_ev_imss_peer, 0x8f, s27, sizeof(s27));
			ims_ev_send(ims_ev_imss_port, ims_ev_imss_node, ims_ev_imss_peer, 0x8f, s2c, sizeof(s2c));
			ims_ev_send(ims_ev_imss_port, ims_ev_imss_node, ims_ev_imss_peer, 0x8f, svc, sizeof(svc));
			ims_ev_send(ims_ev_imss_port, ims_ev_imss_node, ims_ev_imss_peer, 0x8f, s23, sizeof(s23));
			if (ims_ev_full) {
				static const uint8_t cfg[] = { 0x01, 2, 0, 0x8f, 0 };
				static const uint8_t ind[] = { 0x11, 1, 0, 1, 0x1f, 1, 0, 1, 0x2d, 1, 0, 1, 0x31, 1, 0, 1 };
				static const char dev[] = "Xiaomi_M2102K1AC_mars";
				uint8_t dev_tlv[3 + sizeof(dev) - 1] = { 0x01, (uint8_t)(sizeof(dev) - 1), 0 };
				memcpy(dev_tlv + 3, dev, sizeof(dev) - 1);
				ims_ev_send(ims_ev_imss_port, ims_ev_imss_node, ims_ev_imss_peer, 0x1e, NULL, 0);
				ims_ev_send(ims_ev_imss_port, ims_ev_imss_node, ims_ev_imss_peer, 0x1f, cfg, sizeof(cfg));
				ims_ev_send(ims_ev_imss_port, ims_ev_imss_node, ims_ev_imss_peer, 0x2a, ind, sizeof(ind));
				ims_ev_send(ims_ev_imss_port, ims_ev_imss_node, ims_ev_imss_peer, 0x90, NULL, 0);
				ims_ev_send(ims_ev_imss_port, ims_ev_imss_node, ims_ev_imss_peer, 0x89, dev_tlv, sizeof(dev_tlv));
			}
		}
	} else if (msg == 0x8f) {
		if (err == 0) ims_ev_imss_8f_ok++;
		else ims_ev_imss_8f_err++;
	} else if (msg == 0x1e || msg == 0x1f || msg == 0x2a || msg == 0x90 || msg == 0x89 || msg == 0xb8) {
		if (err == 0) ims_ev_imss_full_ok++;
		else { ims_ev_imss_full_err++; if (!ims_ev_imss_full_err_msg) ims_ev_imss_full_err_msg = msg; }
	}
}

static void
ims_ev_imss_svc(void *ctx, bool arrived, uint32_t svc, uint32_t ver, uint32_t inst, uint32_t node, uint32_t port)
{
	(void)ctx; (void)ver; (void)inst;
	if (svc != 0x12) return;
	if (!arrived) { ims_ev_imss_peer = 0; return; }
	ims_ev_imss_arr = 1;
	ims_ev_imss_node = node;
	ims_ev_imss_peer = port;
	{
		static const uint8_t bind[] = { 0x01, 4, 0, 0, 0, 0, 0 };
		ims_ev_send(ims_ev_imss_port, node, port, 0x98, bind, sizeof(bind));
	}
}

static void
ims_ev_imsa_rx(void *ctx, uint32_t node, uint32_t port, const void *data, size_t len)
{
	const uint8_t *m = data;
	uint16_t msg;
	size_t vl = 0;
	const uint8_t *v;

	(void)ctx; (void)node; (void)port;
	if (len < 7) return;
	msg = (uint16_t)(m[3] | ((uint16_t)m[4] << 8));
	if (m[0] == 4) {
		ims_ev_imsa_ind_n++;
		int st = -1;
		if (msg == 0x23 && (v = imsd_dcm_tlv(m, len, 0x01, &vl)) != NULL && vl >= 1) { st = (int)v[0]; ims_ev_imsa_st = st; if (st > ims_ev_imsa_st_max) ims_ev_imsa_st_max = st; }
		if (msg == 0x23 && (v = imsd_dcm_tlv(m, len, 0x11, &vl)) != NULL && vl >= 4) { st = (int)(v[0] | ((uint32_t)v[1] << 8)); ims_ev_imsa_st = st; if (st > ims_ev_imsa_st_max) ims_ev_imsa_st_max = st; }
		if (msg == 0x24 && (v = imsd_dcm_tlv(m, len, 0x10, &vl)) != NULL && vl >= 1) { st = (int)v[0]; ims_ev_imsa_st = st; }
		if (ims_ev_imsa_logged < 16 && ims_ev_imsa_at + 12 < sizeof(ims_ev_imsa_log)) {
			ims_ev_imsa_at += (size_t)snprintf(ims_ev_imsa_log + ims_ev_imsa_at, sizeof(ims_ev_imsa_log) - ims_ev_imsa_at,
			    "%s%#x:%d", ims_ev_imsa_logged ? "," : "", msg, st);
			ims_ev_imsa_logged++;
		}
		if (msg == 0x24 || msg == 0x26 || msg == 0x23 || __atomic_load_n(&ims_ev_lte_up, __ATOMIC_ACQUIRE)) {
			ims_ev_wds_try_dial();
		}
		return;
	}
	if (m[0] != 2) return;
	int err = ims_ev_err(m, len);
	if (msg == 0x33) {
		ims_ev_imsa_bind = err;
		if (err == 0) {
			static const uint8_t ind[] = { 0x10, 1, 0, 1, 0x11, 1, 0, 1, 0x12, 1, 0, 1, 0x13, 1, 0, 1,
			    0x19, 1, 0, 1, 0x1b, 1, 0, 1, 0x1e, 1, 0, 1, 0x1f, 1, 0, 1, 0x23, 1, 0, 1, 0x25, 1, 0, 1 };
			ims_ev_send(ims_ev_imsa_port, ims_ev_imsa_node, ims_ev_imsa_peer, 0x22, ind, sizeof(ind));
			if (ims_ev_full) {
				static const uint8_t ind2[] = { 0x18, 1, 0, 1 };
				ims_ev_send(ims_ev_imsa_port, ims_ev_imsa_node, ims_ev_imsa_peer, 0x22, ind2, sizeof(ind2));
				ims_ev_imsa_ind2_sent = 1;
			}
		}
	} else if (msg == 0x22) {
		bool first = (ims_ev_imsa_ind != 0);
		ims_ev_imsa_ind = err;
		if (err == 0 && first) {
			ims_ev_send(ims_ev_imsa_port, ims_ev_imsa_node, ims_ev_imsa_peer, 0x21, NULL, 0);
			ims_ev_send(ims_ev_imsa_port, ims_ev_imsa_node, ims_ev_imsa_peer, 0x20, NULL, 0);
		}
	} else if (msg == 0x20) {
		int st = -1, e11 = -1;
		if ((v = imsd_dcm_tlv(m, len, 0x12, &vl)) != NULL && vl >= 4) st = (int)(v[0] | ((uint32_t)v[1] << 8));
		else if ((v = imsd_dcm_tlv(m, len, 0x10, &vl)) != NULL && vl >= 1) st = (int)v[0];
		if ((v = imsd_dcm_tlv(m, len, 0x11, &vl)) != NULL && vl >= 2) e11 = (int)(v[0] | ((uint16_t)v[1] << 8));
		if (ims_ev_imsa_err_msg[0] == '\0' && (v = imsd_dcm_tlv(m, len, 0x13, &vl)) != NULL && vl > 0) {
			size_t k = 0;
			for (size_t i = 0; i < vl && k + 1 < sizeof(ims_ev_imsa_err_msg); i++) {
				ims_ev_imsa_err_msg[k++] = (v[i] >= 32 && v[i] < 127) ? (char)v[i] : '.';
			}
			ims_ev_imsa_err_msg[k] = '\0';
		}
		if (e11 > 0 && ims_ev_imsa_20_raw[0] == '\0') {
			size_t n = len > 32 ? 32 : len, at = 0;
			for (size_t i = 0; i < n && at + 3 < sizeof(ims_ev_imsa_20_raw); i++) {
				at += (size_t)snprintf(ims_ev_imsa_20_raw + at, sizeof(ims_ev_imsa_20_raw) - at, "%02x", m[i]);
			}
		}
		if (st >= 0) {
			ims_ev_imsa_st = st;
			if (st > ims_ev_imsa_st_max) ims_ev_imsa_st_max = st;
		}
		if (ims_ev_imsa_rsp_n < 12 && ims_ev_imsa_rsp_at + 18 < sizeof(ims_ev_imsa_rsp_log)) {
			ims_ev_imsa_rsp_at += (size_t)snprintf(ims_ev_imsa_rsp_log + ims_ev_imsa_rsp_at,
			    sizeof(ims_ev_imsa_rsp_log) - ims_ev_imsa_rsp_at,
			    "%sr20:%d/e%x", ims_ev_imsa_rsp_n ? "," : "", st, (unsigned)e11);
			ims_ev_imsa_rsp_n++;
		}
	} else if (msg == 0x21) {
		if ((v = imsd_dcm_tlv(m, len, 0x16, &vl)) != NULL && vl >= 4) {
			ims_ev_imsa_s16 = (uint32_t)v[0] | ((uint32_t)v[1] << 8) | ((uint32_t)v[2] << 16) | ((uint32_t)v[3] << 24);
		}
		if ((v = imsd_dcm_tlv(m, len, 0x17, &vl)) != NULL && vl >= 4) {
			ims_ev_imsa_s17 = (uint32_t)v[0] | ((uint32_t)v[1] << 8) | ((uint32_t)v[2] << 16) | ((uint32_t)v[3] << 24);
		}
	}
}

static void
ims_ev_imsa_svc(void *ctx, bool arrived, uint32_t svc, uint32_t ver, uint32_t inst, uint32_t node, uint32_t port)
{
	(void)ctx; (void)ver; (void)inst;
	if (svc != 0x21) return;
	if (!arrived) { ims_ev_imsa_peer = 0; return; }
	ims_ev_imsa_arr = 1;
	ims_ev_imsa_node = node;
	ims_ev_imsa_peer = port;
	{
		static const uint8_t bind[] = { 0x10, 4, 0, 0, 0, 0, 0 };
		ims_ev_send(ims_ev_imsa_port, node, port, 0x33, bind, sizeof(bind));
	}
}


/*
 * IMS IPv6 ND address claim on mux 2 (ported from ios-hyper-gsi drivers/board/mpss.c):
 * sends DAD(fe80::ID), Router Solicitation, and DAD(global) so the modem registers
 * the address as EXTERNAL (avoiding dss_bind error 23 / SIP 408).
 */
extern bool hakios_ipa_transmit(uint8_t mux, const void *packet, size_t length);
extern bool hakios_ipa_data_ready(void);
static int ims_ev_nd_ready = -1, ims_ev_nd_dl = -1, ims_ev_nd_rs = -1, ims_ev_nd_dg = -1;
static uint8_t ims_ev_nd_addr[16], ims_ev_nd_local[16];
static volatile int ims_ev_nd_started;
static volatile bool ims_ev_nd_valid;
static uint8_t ims_ev_na_src[16], ims_ev_na_dst[16], ims_ev_na_pkt[24];
static volatile bool ims_ev_na_pending;
static uint32_t ims_ev_rx_n, ims_ev_na_n;
static int ims_ev_ind_sent = -1;

static uint16_t ims_ev_dcm_ind_txn = 0x300;

static void
ims_ev_send_dcm_ind(const uint8_t ipv6[16])
{
	char addr[48];
	uint8_t ind[96];
	size_t at = 0, alen;
	uint8_t val[64];

	if (imsd_test_port == NULL || imsd_dcm_port_number == 0) {
		ims_ev_ind_sent = -2;
		return;
	}
	for (unsigned g = 0; g < 8 && at < sizeof(addr); g++) {
		at += (size_t)snprintf(addr + at, sizeof(addr) - at, g ? ":%x" : "%x",
		    ((unsigned)ipv6[2 * g] << 8) | ipv6[2 * g + 1]);
	}
	alen = strlen(addr);
	if (alen > 55) {
		ims_ev_ind_sent = -3;
		return;
	}
	at = 7;
	ind[0] = 0x04;
	ind[1] = (uint8_t)ims_ev_dcm_ind_txn;
	ind[2] = (uint8_t)(ims_ev_dcm_ind_txn >> 8);
	ims_ev_dcm_ind_txn++;
	ind[3] = 0x20;
	ind[4] = 0x00;
	val[0] = 0; val[1] = 0; val[2] = 0; val[3] = 0;
	at = imsd_dcm_add_tlv(ind, at, sizeof(ind), 0x02, val, 4);
	val[0] = imsd_dcm_pdp_id;
	if (at != 0) at = imsd_dcm_add_tlv(ind, at, sizeof(ind), 0x01, val, 1);
	val[0] = (uint8_t)imsd_dcm_cookie;
	val[1] = (uint8_t)(imsd_dcm_cookie >> 8);
	val[2] = (uint8_t)(imsd_dcm_cookie >> 16);
	val[3] = (uint8_t)(imsd_dcm_cookie >> 24);
	if (at != 0) at = imsd_dcm_add_tlv(ind, at, sizeof(ind), 0x10, val, 4);
	val[0] = 1; val[1] = 0; val[2] = 0; val[3] = 0;
	val[4] = (uint8_t)alen;
	memcpy(val + 5, addr, alen);
	if (at != 0) at = imsd_dcm_add_tlv(ind, at, sizeof(ind), 0x11, val, 5 + alen);
	val[0] = 1; val[1] = 0; val[2] = 0; val[3] = 0;
	if (at != 0) at = imsd_dcm_add_tlv(ind, at, sizeof(ind), 0x12, val, 4);
	if (at == 0) {
		ims_ev_ind_sent = -4;
		return;
	}
	ind[5] = (uint8_t)(at - 7);
	ind[6] = (uint8_t)((at - 7) >> 8);
	ims_ev_ind_sent = qrtr_send(imsd_test_port, imsd_dcm_node, imsd_dcm_port_number, ind, at);
}

static uint16_t
ims_ev_nd_checksum(const uint8_t *src, const uint8_t *dst, const uint8_t *icmp, size_t n)
{
	uint32_t sum = 0;
	for (size_t i = 0; i < 16; i += 2) {
		sum += (uint32_t)(src[i] << 8 | src[i + 1]) + (uint32_t)(dst[i] << 8 | dst[i + 1]);
	}
	sum += (uint32_t)n + 58;
	for (size_t i = 0; i + 1 < n; i += 2) {
		sum += (uint32_t)(icmp[i] << 8 | icmp[i + 1]);
	}
	if (n & 1) {
		sum += (uint32_t)icmp[n - 1] << 8;
	}
	while (sum >> 16) {
		sum = (sum & 0xffff) + (sum >> 16);
	}
	return (uint16_t)~sum;
}

static bool
ims_ev_nd_send(const uint8_t *src, const uint8_t *dst, uint8_t *icmp, size_t n)
{
	uint8_t p[40 + 32];
	uint16_t c;
	if (n > 32) return false;
	icmp[2] = icmp[3] = 0;
	c = ims_ev_nd_checksum(src, dst, icmp, n);
	icmp[2] = (uint8_t)(c >> 8);
	icmp[3] = (uint8_t)c;
	memset(p, 0, 40);
	p[0] = 0x60;
	p[4] = (uint8_t)(n >> 8);
	p[5] = (uint8_t)n;
	p[6] = 58;
	p[7] = 255;
	memcpy(p + 8, src, 16);
	memcpy(p + 24, dst, 16);
	memcpy(p + 40, icmp, n);
	return hakios_ipa_transmit(2, p, 40 + n);
}

static bool
ims_ev_nd_dad(const uint8_t *target)
{
	static const uint8_t none[16];
	uint8_t group[16] = { 0xff, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x01, 0xff, 0, 0, 0 };
	uint8_t icmp[24] = { 135, 0 };
	group[13] = target[13];
	group[14] = target[14];
	group[15] = target[15];
	memcpy(icmp + 8, target, 16);
	return ims_ev_nd_send(none, group, icmp, sizeof(icmp));
}

static struct hakios_qrtr_port *ipa_client_port;
static uint32_t ipa_modem_node, ipa_modem_port;

void hakios_mpss_ims_after_poll(void);
void
hakios_mpss_ims_after_poll(void)
{
	if (!ims_ev_na_pending) return;
	(void)ims_ev_nd_send(ims_ev_na_src, ims_ev_na_dst, ims_ev_na_pkt, sizeof(ims_ev_na_pkt));
	ims_ev_na_pending = false;
	ims_ev_na_n++;
}

void hakios_mpss_ims_packet(const uint8_t *p, size_t length);
void
hakios_mpss_ims_packet(const uint8_t *p, size_t length)
{
	if (p == NULL || length < 40 || (p[0] >> 4) != 6) return;
	ims_ev_rx_n++;
	if (ims_ev_nd_valid && p[6] == 58 && length >= 64 && p[40] == 135 &&
	    (!memcmp(p + 48, ims_ev_nd_addr, 16) || !memcmp(p + 48, ims_ev_nd_local, 16))) {
		static const uint8_t none[16];
		static const uint8_t all[16] = { 0xff, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x01 };
		bool dad = !memcmp(p + 8, none, 16);
		if (!ims_ev_na_pending) {
			memset(ims_ev_na_pkt, 0, sizeof(ims_ev_na_pkt));
			ims_ev_na_pkt[0] = 136;
			ims_ev_na_pkt[4] = dad ? 0x20 : 0x60;
			memcpy(ims_ev_na_pkt + 8, p + 48, 16);
			memcpy(ims_ev_na_src, p + 48, 16);
			memcpy(ims_ev_na_dst, dad ? all : p + 8, 16);
			ims_ev_na_pending = true;
		}
	}
}

static void
ims_ev_nd_thread(void *param, wait_result_t wr)
{
	static const uint8_t routers[16] = { 0xff, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x02 };
	uint8_t rs[8] = { 133, 0 };
	(void)param; (void)wr;
	memset(ims_ev_nd_local, 0, 8);
	ims_ev_nd_local[0] = 0xfe;
	ims_ev_nd_local[1] = 0x80;
	memcpy(ims_ev_nd_local + 8, ims_ev_nd_addr + 8, 8);
	ims_ev_nd_valid = true;
	uint32_t do_nd = 1;
	(void)PE_parse_boot_argn("modem_ims_nd", &do_nd, sizeof(do_nd));
	if (do_nd == 1) {
		if (!hakios_ipa_data_ready()) {
			ims_ev_nd_ready = 0;
			thread_terminate(current_thread());
			return;
		}
		ims_ev_nd_ready = 1;
		ims_ev_nd_dl = ims_ev_nd_dad(ims_ev_nd_local) ? 1 : 0;
		ims_ev_nd_rs = ims_ev_nd_send(ims_ev_nd_local, routers, rs, sizeof(rs)) ? 1 : 0;
		ims_ev_nd_dg = ims_ev_nd_dad(ims_ev_nd_addr) ? 1 : 0;
		delay_for_interval(300, NSEC_PER_MSEC);
	} else if (do_nd == 2) {
		if (!hakios_ipa_data_ready()) {
			ims_ev_nd_ready = 0;
			thread_terminate(current_thread());
			return;
		}
		ims_ev_nd_ready = 2;
		ims_ev_nd_dl = -3;
		ims_ev_nd_rs = ims_ev_nd_send(ims_ev_nd_local, routers, rs, sizeof(rs)) ? 1 : 0;
		ims_ev_nd_dg = -3;
		delay_for_interval(300, NSEC_PER_MSEC);
	} else {
		ims_ev_nd_ready = 0;
		ims_ev_nd_dl = -2;
		ims_ev_nd_rs = -2;
		ims_ev_nd_dg = -2;
	}
	uint32_t do_37 = 0;
	(void)PE_parse_boot_argn("modem_ipa_0x37", &do_37, sizeof(do_37));
	if (do_37 && ipa_client_port != NULL && ipa_modem_port != 0) {
		static uint8_t pkt37[7 + sizeof(ipa_filter_ex_android)];
		uint16_t tx = ims_ev_ipa_37_txn++;
		pkt37[0] = 0;
		pkt37[1] = (uint8_t)tx;
		pkt37[2] = (uint8_t)(tx >> 8);
		pkt37[3] = 0x37;
		pkt37[4] = 0x00;
		pkt37[5] = (uint8_t)sizeof(ipa_filter_ex_android);
		pkt37[6] = (uint8_t)(sizeof(ipa_filter_ex_android) >> 8);
		memcpy(pkt37 + 7, ipa_filter_ex_android, sizeof(ipa_filter_ex_android));
		ims_ev_ipa_37_sent = qrtr_send(ipa_client_port, ipa_modem_node, ipa_modem_port, pkt37, sizeof(pkt37));
	} else if (do_37) {
		ims_ev_ipa_37_sent = -2;
	}
	ims_ev_send_dcm_ind(ims_ev_nd_addr);
	/* Match ios-hyper-gsi:10624 imss_settings_send() right after IMS PDN comes up */
	if (ims_ev_imss_port != NULL && ims_ev_imss_peer != 0) {
		static const uint8_t s26[] = { 0x13, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x26, 4, 0, 5, 0, 0, 0 };
		static const uint8_t s27[] = { 0x13, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x27, 4, 0, 5, 0, 0, 0 };
		static const uint8_t s23[] = { 0x13, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x23, 1, 0, 0 };
		static const uint8_t svc[] = { 0x10, 1, 0, 1, 0x11, 1, 0, 0, 0x14, 1, 0, 1 };
		ims_ev_send(ims_ev_imss_port, ims_ev_imss_node, ims_ev_imss_peer, 0x8f, s26, sizeof(s26));
		ims_ev_send(ims_ev_imss_port, ims_ev_imss_node, ims_ev_imss_peer, 0x8f, s27, sizeof(s27));
		ims_ev_send(ims_ev_imss_port, ims_ev_imss_node, ims_ev_imss_peer, 0x8f, s23, sizeof(s23));
		ims_ev_send(ims_ev_imss_port, ims_ev_imss_node, ims_ev_imss_peer, 0x8f, svc, sizeof(svc));
		ims_ev_post_imss = 1;
	} else {
		ims_ev_post_imss = 0;
	}
	if (ims_ev_full && ims_ev_nas_port != NULL && ims_ev_nas_peer != 0) {
		static const uint8_t n2e[] = { 0x2e, 4, 0, 1, 0, 0, 0 };
		ims_ev_send(ims_ev_nas_port, ims_ev_nas_node, ims_ev_nas_peer, 0x33, n2e, sizeof(n2e));
		ims_ev_nas2e_sent = 1;
	} else if (ims_ev_full) {
		ims_ev_nas2e_sent = 0;
	}
	static const uint32_t delays_ms[] = { 1000, 2000, 3000, 4000 };
	for (unsigned i = 0; i < sizeof(delays_ms) / sizeof(delays_ms[0]); i++) {
		delay_for_interval(delays_ms[i], NSEC_PER_MSEC);
		if (ims_ev_imsa_port != NULL && ims_ev_imsa_peer != 0) {
			ims_ev_send(ims_ev_imsa_port, ims_ev_imsa_node, ims_ev_imsa_peer, 0x20, NULL, 0);
			ims_ev_send(ims_ev_imsa_port, ims_ev_imsa_node, ims_ev_imsa_peer, 0x21, NULL, 0);
		}
	}
	thread_terminate(current_thread());
}

static void
ims_ev_nd_start(const uint8_t ipv6[16])
{
	thread_t th;
	if (__atomic_exchange_n(&ims_ev_nd_started, 1, __ATOMIC_ACQ_REL) != 0) return;
	memcpy(ims_ev_nd_addr, ipv6, 16);
	/* EUI-64 identifier transform per ios-hyper-gsi */
	ims_ev_nd_addr[8] ^= 0x02;
	ims_ev_nd_addr[11] = 0xff;
	ims_ev_nd_addr[12] = 0xfe;
	if (kernel_thread_start(ims_ev_nd_thread, NULL, &th) == KERN_SUCCESS) {
		thread_deallocate(th);
	}
}

static void
ims_ev_dms_rx(void *ctx, uint32_t node, uint32_t port, const void *data, size_t len)
{
	const uint8_t *m = data;
	(void)ctx; (void)node; (void)port;
	if (len < 7 || m[0] != 2) return;
	if ((uint16_t)(m[3] | ((uint16_t)m[4] << 8)) == 0x2e) {
		int e = ims_ev_err(m, len);
		if (ims_ev_dms_step == 1) ims_ev_dms_lpm_err = e;
		else if (ims_ev_dms_step == 2) ims_ev_dms_on_err = e;
	}
}

static void
ims_ev_dms_svc(void *ctx, bool arrived, uint32_t svc, uint32_t ver, uint32_t inst, uint32_t node, uint32_t port)
{
	(void)ctx; (void)ver; (void)inst;
	if (svc != 0x02) return;
	if (!arrived) { ims_ev_dms_peer = 0; return; }
	ims_ev_dms_node = node;
	ims_ev_dms_peer = port;
}

static void
ims_ev_kick_thread(void *param, wait_result_t wr)
{
	(void)param; (void)wr;
	if (ims_ev_dms_rst_en && ims_ev_dms_port != NULL && ims_ev_dms_peer != 0) {
		static const uint8_t lpm[] = { 0x01, 1, 0, 1 };
		static const uint8_t online[] = { 0x01, 1, 0, 0 };
		__atomic_store_n(&ims_ev_dms_step, 1, __ATOMIC_RELEASE);
		ims_ev_send(ims_ev_dms_port, ims_ev_dms_node, ims_ev_dms_peer, 0x2e, lpm, sizeof(lpm));
		delay_for_interval(2500, NSEC_PER_MSEC);
		__atomic_store_n(&ims_ev_dms_step, 2, __ATOMIC_RELEASE);
		ims_ev_send(ims_ev_dms_port, ims_ev_dms_node, ims_ev_dms_peer, 0x2e, online, sizeof(online));
		delay_for_interval(1500, NSEC_PER_MSEC);
		if (ims_ev_imss_port != NULL && ims_ev_imss_peer != 0) {
			static const uint8_t s26[] = { 0x13, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x26, 4, 0, 5, 0, 0, 0 };
			static const uint8_t s27[] = { 0x13, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x27, 4, 0, 5, 0, 0, 0 };
			static const uint8_t s23[] = { 0x13, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x23, 1, 0, 0 };
			static const uint8_t on[]  = { 0x10, 1, 0, 1, 0x11, 1, 0, 0, 0x14, 1, 0, 1 };
			ims_ev_send(ims_ev_imss_port, ims_ev_imss_node, ims_ev_imss_peer, 0x8f, s26, sizeof(s26));
			ims_ev_send(ims_ev_imss_port, ims_ev_imss_node, ims_ev_imss_peer, 0x8f, s27, sizeof(s27));
			ims_ev_send(ims_ev_imss_port, ims_ev_imss_node, ims_ev_imss_peer, 0x8f, s23, sizeof(s23));
			ims_ev_send(ims_ev_imss_port, ims_ev_imss_node, ims_ev_imss_peer, 0x8f, on, sizeof(on));
		}
		__atomic_store_n(&ims_ev_kick_done, 3, __ATOMIC_RELEASE);
	} else if (ims_ev_imss_port != NULL && ims_ev_imss_peer != 0) {
		static const uint8_t off[] = { 0x10, 1, 0, 0, 0x11, 1, 0, 0, 0x14, 1, 0, 0 };
		static const uint8_t s26[] = { 0x13, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x26, 4, 0, 5, 0, 0, 0 };
		static const uint8_t s27[] = { 0x13, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x27, 4, 0, 5, 0, 0, 0 };
		static const uint8_t s23[] = { 0x13, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x23, 1, 0, 0 };
		static const uint8_t on[]  = { 0x10, 1, 0, 1, 0x11, 1, 0, 0, 0x14, 1, 0, 1 };
		ims_ev_send(ims_ev_imss_port, ims_ev_imss_node, ims_ev_imss_peer, 0x8f, off, sizeof(off));
		delay_for_interval(1500, NSEC_PER_MSEC);
		ims_ev_send(ims_ev_imss_port, ims_ev_imss_node, ims_ev_imss_peer, 0x8f, s26, sizeof(s26));
		ims_ev_send(ims_ev_imss_port, ims_ev_imss_node, ims_ev_imss_peer, 0x8f, s27, sizeof(s27));
		ims_ev_send(ims_ev_imss_port, ims_ev_imss_node, ims_ev_imss_peer, 0x8f, s23, sizeof(s23));
		ims_ev_send(ims_ev_imss_port, ims_ev_imss_node, ims_ev_imss_peer, 0x8f, on, sizeof(on));
		__atomic_store_n(&ims_ev_kick_done, 2, __ATOMIC_RELEASE);
	} else {
		__atomic_store_n(&ims_ev_kick_done, -1, __ATOMIC_RELEASE);
	}
	thread_terminate(current_thread());
}

static void
ims_ev_wds_rx(void *ctx, uint32_t node, uint32_t port, const void *data, size_t len)
{
	const uint8_t *m = data;
	uint16_t msg;
	size_t vl = 0;
	const uint8_t *v;
	int err;

	(void)ctx; (void)node; (void)port;
	if (len < 7 || m[0] != 2) return;
	msg = (uint16_t)(m[3] | ((uint16_t)m[4] << 8));
	err = ims_ev_err(m, len);
	if (msg == 0xa2) {
		ims_ev_wds_a2 = err;
		static const uint8_t sub[] = { 0x01, 4, 0, 1, 0, 0, 0 };
		ims_ev_send(ims_ev_wds_port, ims_ev_wds_node, ims_ev_wds_peer, 0x00af, sub, sizeof(sub));
	} else if (msg == 0x00af) {
		ims_ev_wds_af = err;
		static const uint8_t fam[] = { 0x01, 1, 0, 6 };
		ims_ev_send(ims_ev_wds_port, ims_ev_wds_node, ims_ev_wds_peer, 0x4d, fam, sizeof(fam));
	} else if (msg == 0x4d) {
		ims_ev_wds_4d = err;
		ims_ev_scan_idx = 1;
		uint8_t px[] = { 0x01, 2, 0, 0, ims_ev_scan_idx };
		ims_ev_send(ims_ev_wds_port, ims_ev_wds_node, ims_ev_wds_peer, 0x2b, px, sizeof(px));
	} else if (msg == 0x2b) {
		ims_ev_wds_2b = err;
		char apn[24] = "";
		int pdp_t = -1;
		if (err == 0) {
			if ((v = imsd_dcm_tlv(m, len, 0x14, &vl)) != NULL && vl > 0 && vl < sizeof(apn)) {
				memcpy(apn, v, vl);
				apn[vl] = 0;
			}
			if ((v = imsd_dcm_tlv(m, len, 0x11, &vl)) != NULL && vl >= 1) pdp_t = (int)v[0];
			if (ims_ev_scan_idx == 3 && apn[0]) strlcpy(ims_ev_p3_apn, apn, sizeof(ims_ev_p3_apn));
			if (ims_ev_scan_idx == 2 || ims_ev_scan_idx == 5 || ims_ev_scan_idx == 6) {
				int slot = (ims_ev_scan_idx == 2) ? 0 : (ims_ev_scan_idx == 5 ? 1 : 2);
				int t11 = -1, t1b = -1, t1c = -1, t25 = -1, t46 = -1, t8f = -1;
				uint64_t tdd = 0;
				int has_dd = 0;
				size_t tvl = 0;
				const uint8_t *tv;
				if ((tv = imsd_dcm_tlv(m, len, 0x11, &tvl)) != NULL && tvl >= 1) t11 = (int)tv[0];
				if ((tv = imsd_dcm_tlv(m, len, 0x1b, &tvl)) != NULL && tvl >= 1) t1b = (int)tv[0];
				if ((tv = imsd_dcm_tlv(m, len, 0x1c, &tvl)) != NULL && tvl >= 1) t1c = (int)tv[0];
				if ((tv = imsd_dcm_tlv(m, len, 0x25, &tvl)) != NULL && tvl >= 1) t25 = (int)tv[0];
				if ((tv = imsd_dcm_tlv(m, len, 0x46, &tvl)) != NULL && tvl >= 4) t46 = (int)(tv[0] | ((uint32_t)tv[1] << 8));
				if ((tv = imsd_dcm_tlv(m, len, 0x8f, &tvl)) != NULL && tvl >= 1) t8f = (int)tv[0];
				if ((tv = imsd_dcm_tlv(m, len, 0xdd, &tvl)) != NULL && tvl >= 8) {
					has_dd = 1;
					tdd = (uint64_t)tv[0] | ((uint64_t)tv[1] << 8) | ((uint64_t)tv[2] << 16) | ((uint64_t)tv[3] << 24);
				}
				snprintf(ims_ev_prof_raw[slot], sizeof(ims_ev_prof_raw[slot]),
				    "a=%s,11=%d,1b=%d,1c=%d,25=%d,46=%#x,8f=%d,dd=%d:%#llx",
				    apn[0] ? apn : "-", t11, t1b, t1c, t25, (unsigned)t46, t8f, has_dd, (unsigned long long)tdd);
			}
		}
		if (ims_ev_profiles_at + 28 < sizeof(ims_ev_profiles)) {
			ims_ev_profiles_at += (size_t)snprintf(ims_ev_profiles + ims_ev_profiles_at,
			    sizeof(ims_ev_profiles) - ims_ev_profiles_at,
			    "%s%u:%s:t%d:e%x", ims_ev_scan_idx > 1 ? "," : "",
			    (unsigned)ims_ev_scan_idx, apn[0] ? apn : "-", pdp_t, err);
		}
		if (ims_ev_scan_idx < 8) {
			ims_ev_scan_idx++;
			uint8_t px[] = { 0x01, 2, 0, 0, ims_ev_scan_idx };
			ims_ev_send(ims_ev_wds_port, ims_ev_wds_node, ims_ev_wds_peer, 0x2b, px, sizeof(px));
		} else {
			ims_ev_wds_try_dial();
		}
	} else if (msg == 0x20) {
		ims_ev_wds_20_inflight = false;
		ims_ev_wds_20 = err;
		int _r = -1, _vt = -1, _vc = 0;
		if (err == 0) {
			static const uint8_t ask[] = { 0x10, 4, 0, 0x18, 0xa2, 0x40, 0x01 };
			ims_ev_send(ims_ev_wds_port, ims_ev_wds_node, ims_ev_wds_peer, 0x2d, ask, sizeof(ask));
		} else {
			if ((v = imsd_dcm_tlv(m, len, 0x10, &vl)) != NULL && vl >= 2) {
				_r = (int)(v[0] | ((uint16_t)v[1] << 8));
				ims_ev_wds_rsn = _r;
			}
			if ((v = imsd_dcm_tlv(m, len, 0x11, &vl)) != NULL && vl >= 4) {
				_vt = (int)(v[0] | ((uint16_t)v[1] << 8));
				_vc = (int)(v[2] | ((uint16_t)v[3] << 8));
				ims_ev_wds_vt = _vt;
				ims_ev_wds_vc = _vc;
			}
			if ((ims_ev_kick_en || ims_ev_dms_rst_en) && __atomic_exchange_n(&ims_ev_kick_done, 1, __ATOMIC_ACQ_REL) == 0) {
				thread_t th;
				ims_ev_wds_last_ms = (uint64_t)(now_us() / 1000ull);
				if (kernel_thread_start(ims_ev_kick_thread, NULL, &th) == KERN_SUCCESS) {
					thread_deallocate(th);
				} else {
					ims_ev_kick_done = -2;
				}
			}
		}
		if (ims_ev_s20_at + 32 < sizeof(ims_ev_s20_log)) {
			static const char *const tags[7] = { "-", "apn2", "apn2", "ims", "p2a", "p2", "ll" };
			const char *tag = (ims_ev_wds_tries <= 6) ? tags[ims_ev_wds_tries] : "?";
			unsigned ts = (unsigned)(now_us() / 1000000ull);
			if (err == 0) {
				ims_ev_s20_at += (size_t)snprintf(ims_ev_s20_log + ims_ev_s20_at,
				    sizeof(ims_ev_s20_log) - ims_ev_s20_at,
				    "%s%u@%u:%s:e0", ims_ev_s20_at ? "," : "", ims_ev_wds_tries, ts, tag);
			} else {
				ims_ev_s20_at += (size_t)snprintf(ims_ev_s20_log + ims_ev_s20_at,
				    sizeof(ims_ev_s20_log) - ims_ev_s20_at,
				    "%s%u@%u:%s:e%x/r%d/v%d:%d", ims_ev_s20_at ? "," : "", ims_ev_wds_tries, ts, tag,
				    (unsigned)err, _r, _vt, _vc);
			}
		}
	} else if (msg == 0x2d) {
		ims_ev_wds_2d = err;
		if ((v = imsd_dcm_tlv(m, len, 0x25, &vl)) != NULL && vl >= 16 && (v[0] & 0xe0u) == 0x20u) {
			ims_ev_wds_ip6 = 2;
			hakios_imsd_dcm_set_bearer_ipv6(v);
		}
		if ((v = imsd_dcm_tlv(m, len, 0x26, &vl)) != NULL && vl >= 16) {
			ims_ev_wds_ip6 = 1;
			ims_ev_nd_start(v);
		}
		if ((v = imsd_dcm_tlv(m, len, 0x29, &vl)) != NULL && vl >= 4) {
			ims_ev_wds_mtu = (int)(v[0] | ((uint32_t)v[1] << 8) | ((uint32_t)v[2] << 16) | ((uint32_t)v[3] << 24));
		}
	}
}

static void
ims_ev_wds_try_dial(void)
{
	extern void hakios_qbb_get_wds_ims_summary(int *r0, int *srad, int *b, int *f, int *s,
	    uint32_t *h, int *rsn, int *vt, int *vc, int *gs, int *ip4, int *ip6, int *pc, int *mtu);
	int r0 = -1;
	uint64_t now_ms;

	if (!ims_ev_enabled || !ims_ev_wds_started || ims_ev_wds_2b < 0 ||
	    ims_ev_wds_20 == 0 || ims_ev_wds_20_inflight || ims_ev_wds_tries >= 6 ||
	    ims_ev_wds_port == NULL || ims_ev_wds_peer == 0) {
		return;
	}
	if (!__atomic_load_n(&ims_ev_lte_up, __ATOMIC_ACQUIRE)) {
		int srad = -1;
		hakios_qbb_get_wds_ims_summary(&r0, &srad, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
		if (r0 != 8 && srad != 8) {
			return;
		}
	}
	now_ms = (uint64_t)(now_us() / 1000ull);
	uint64_t gap_ms = (ims_ev_wds_tries == 4) ? 20000ull : ((ims_ev_wds_tries == 1 && ims_ev_dms_rst_en) ? 20000ull : ((ims_ev_kick_en && ims_ev_wds_tries == 1) ? 12000ull : 6000ull));
	if (ims_ev_wds_last_ms != 0 && now_ms - ims_ev_wds_last_ms < gap_ms) {
		return;
	}
	ims_ev_wds_last_ms = now_ms;
	ims_ev_wds_20_inflight = true;
	ims_ev_wds_tries++;
	{
		if ((ims_ev_wds_tries == 1 || ims_ev_wds_tries == 2) && ims_pdn_apn_type) {
			static const uint8_t s20_apn2[] = {
			    0x16, 1, 0, 0,
			    0x19, 1, 0, 6,
			    0x35, 1, 0, 1,
			    0x39, 1, 0, 1,
			    0x3d, 1, 0, 1,
			    0x3e, 8, 0, 2, 0, 0, 0, 0, 0, 0, 0
			};
			ims_ev_send(ims_ev_wds_port, ims_ev_wds_node, ims_ev_wds_peer, 0x20, s20_apn2, sizeof(s20_apn2));
		} else if (ims_ev_wds_tries == 1 || ims_ev_wds_tries == 2 || ims_ev_wds_tries == 5) {
			static const uint8_t s20_p2[] = {
			    0x19, 1, 0, 6,        /* IPv6 + profile 2 ("IMS") */
			    0x31, 1, 0, 2,
			    0x32, 1, 0, 0xff,
			    0x35, 1, 0, 1
			};
			ims_ev_send(ims_ev_wds_port, ims_ev_wds_node, ims_ev_wds_peer, 0x20, s20_p2, sizeof(s20_p2));
		} else if (ims_ev_wds_tries == 3) {
			static const uint8_t s20_ims[] = {
			    0x14, 3, 0, 'i', 'm', 's',
			    0x19, 1, 0, 6,
			    0x35, 1, 0, 1
			};
			ims_ev_send(ims_ev_wds_port, ims_ev_wds_node, ims_ev_wds_peer, 0x20, s20_ims, sizeof(s20_ims));
		} else if (ims_ev_wds_tries == 4) {
			static const uint8_t s20_p2a[] = {
			    0x31, 1, 0, 2,        /* profile 2 ("IMS"), auto family */
			    0x32, 1, 0, 0xff,
			    0x35, 1, 0, 1
			};
			ims_ev_send(ims_ev_wds_port, ims_ev_wds_node, ims_ev_wds_peer, 0x20, s20_p2a, sizeof(s20_p2a));
		} else {
			static const uint8_t s20_ll[] = {
			    0x14, 9, 0, 'l', 'i', 'n', 'k', 'l', 'o', 'c', 'a', 'l',
			    0x19, 1, 0, 6
			};
			ims_ev_send(ims_ev_wds_port, ims_ev_wds_node, ims_ev_wds_peer, 0x20, s20_ll, sizeof(s20_ll));
		}
	}
}

static void
ims_ev_wds_trigger(void)
{
	if (!ims_ev_enabled || (ims_pdn_apn_type && !option("modem_ims_ev")) || (ims_ev_wds_started && ims_ev_wds_a2 <= 0) || ims_ev_wds_port == NULL || ims_ev_wds_peer == 0) {
		return;
	}
	ims_ev_wds_started = true;
	{
		static const uint8_t bind[] = { 0x10, 8, 0, 4, 0, 0, 0, 1, 0, 0, 0, 0x11, 1, 0, 2 };
		ims_ev_send(ims_ev_wds_port, ims_ev_wds_node, ims_ev_wds_peer, 0xa2, bind, sizeof(bind));
	}
}

static volatile int ims_ev_nas_lte_sent, ims_ev_nas_lte_err = -1;
static volatile int ims_ev_nas_lte_started;

static void
ims_ev_nas_lte_thread(void *param, wait_result_t wr)
{
	static const uint8_t lte_tlvs[] = {
	    0x11, 2, 0, 0x10, 0,       /* mode preference: LTE only (no 5G NR / CDMA) */
	    0x17, 1, 0, 0              /* change duration: 0 = power cycle (non-permanent) */
	};
	(void)param; (void)wr;
	for (int i = 0; i < 12; i++) {
		if (ims_ev_nas_lte_err == 0) break;
		if (ims_ev_nas_port != NULL && ims_ev_nas_peer != 0) {
			ims_ev_nas_lte_sent = i + 1;
			ims_ev_send(ims_ev_nas_port, ims_ev_nas_node, ims_ev_nas_peer, 0x33, lte_tlvs, sizeof(lte_tlvs));
		}
		delay_for_interval(500, NSEC_PER_MSEC);
	}
	thread_terminate(current_thread());
}

static void
ims_ev_nas_rx(void *ctx, uint32_t node, uint32_t port, const void *data, size_t len)
{
	const uint8_t *m = data;
	(void)ctx; (void)node; (void)port;
	if (len < 7 || m[0] != 2) return;
	if ((uint16_t)(m[3] | ((uint16_t)m[4] << 8)) == 0x33) {
		int err = ims_ev_err(m, len);
		if (ims_ev_nas_lte_sent && ims_ev_nas2e_sent <= 0) {
			ims_ev_nas_lte_err = err;
		} else {
			ims_ev_nas2e_err = err;
		}
	}
}

static void
ims_ev_nas_svc(void *ctx, bool arrived, uint32_t svc, uint32_t ver, uint32_t inst, uint32_t node, uint32_t port)
{
	(void)ctx; (void)ver; (void)inst;
	if (svc != 0x03) return;
	if (!arrived) { ims_ev_nas_peer = 0; return; }
	ims_ev_nas_node = node;
	ims_ev_nas_peer = port;
	if (option("modem_nas_lte_only") && __atomic_exchange_n(&ims_ev_nas_lte_started, 1, __ATOMIC_ACQ_REL) == 0) {
		thread_t th;
		if (kernel_thread_start(ims_ev_nas_lte_thread, NULL, &th) == KERN_SUCCESS) {
			thread_deallocate(th);
		}
	}
}

static void
ims_ev_wds_svc(void *ctx, bool arrived, uint32_t svc, uint32_t ver, uint32_t inst, uint32_t node, uint32_t port)
{
	(void)ctx; (void)ver; (void)inst;
	if (svc != 0x01) return;
	if (!arrived) { ims_ev_wds_peer = 0; return; }
	ims_ev_wds_arr = 1;
	ims_ev_wds_node = node;
	ims_ev_wds_peer = port;
	if (ims_ev_wds_a2 != 0) ims_ev_wds_started = false;
	ims_ev_wds_trigger();
}


/*
 * Opt-in QMI_LOC (service 0x10 v2) GNSS/GPS client (modem_gps=1).
 * Uses pure integer IEEE-754 decoding so no FP/NEON registers are touched in kernel context.
 */
#define QMI_LOC_SERVICE          0x10u
#define QMI_LOC_REG_EVENTS       0x0021u
#define QMI_LOC_START            0x0022u
#define QMI_LOC_STOP             0x0023u
#define QMI_LOC_IND_POSITION     0x0024u
#define QMI_LOC_IND_SV_INFO      0x0025u
#define QMI_LOC_IND_NMEA         0x0026u
#define QMI_LOC_IND_ENGINE_STATE 0x002bu
#define QMI_LOC_IND_FIX_STATE    0x002cu
#define QMI_LOC_SET_ENGINE_LOCK  0x003au
#define QMI_LOC_SET_NMEA_TYPES   0x003eu
#define QMI_LOC_SET_OP_MODE      0x004au

static bool gps_loc_enabled;
static struct hakios_qrtr_port *gps_loc_port;
static uint32_t gps_loc_node, gps_loc_peer;
static uint16_t gps_loc_txn;
static volatile int gps_loc_arr, gps_loc_reg_err = -1, gps_loc_lock_err = -1, gps_loc_lock_ind = -1;
static volatile int gps_loc_mode_err = -1, gps_loc_nmea_err = -1, gps_loc_start_err = -1;
static volatile int gps_loc_start_started;
static int gps_loc_eng_state = -1, gps_loc_fix_state = -1, gps_loc_pos_status = -1;
static uint32_t gps_loc_pos_cnt, gps_loc_sv_cnt, gps_loc_sv_seen, gps_loc_sv_used, gps_loc_nmea_cnt;
static int64_t gps_loc_lat_udeg, gps_loc_lon_udeg;
static bool gps_loc_has_fix;
static char gps_loc_status_str[192] = "off";
static char gps_loc_nmea_str[128] = "";


/* Pure integer IEEE-754 binary64 -> signed microdegrees (degrees * 1,000,000). */
static int64_t
gps_f64_to_udeg(uint64_t bits)
{
	int neg = (int)(bits >> 63);
	int exp = (int)((bits >> 52) & 0x7ffu) - 1023;
	uint64_t frac = (bits & ((1ull << 52) - 1ull)) | (1ull << 52);

	if (((bits >> 52) & 0x7ffu) == 0 || exp < -30 || exp > 10) {
		return 0;
	}
	/* Multiply 53-bit significand by 1,000,000 using 128-bit integer arithmetic, then shift by (52 - exp). */
	unsigned __int128 scaled = (unsigned __int128)frac * 1000000u;
	int shift = 52 - exp;
	uint64_t mag = (shift >= 0) ? (uint64_t)(scaled >> shift) : (uint64_t)(scaled << (-shift));
	return neg ? -(int64_t)mag : (int64_t)mag;
}

static void
gps_loc_update_status(void)
{
	int64_t la = gps_loc_lat_udeg < 0 ? -gps_loc_lat_udeg : gps_loc_lat_udeg;
	int64_t lo = gps_loc_lon_udeg < 0 ? -gps_loc_lon_udeg : gps_loc_lon_udeg;

	snprintf(gps_loc_status_str, sizeof(gps_loc_status_str),
	    "arr=%d reg=e%x lock=e%x/%d mode=e%x nt=e%x start=e%x eng=%d fix=%d st=%d pos=%u sv=%u/%u(n=%u) nmea=%u lat=%s%lld.%06lld lon=%s%lld.%06lld",
	    gps_loc_arr, (unsigned)gps_loc_reg_err, (unsigned)gps_loc_lock_err, gps_loc_lock_ind,
	    (unsigned)gps_loc_mode_err, (unsigned)gps_loc_nmea_err, (unsigned)gps_loc_start_err,
	    gps_loc_eng_state, gps_loc_fix_state, gps_loc_pos_status,
	    gps_loc_pos_cnt, gps_loc_sv_used, gps_loc_sv_seen, gps_loc_sv_cnt, gps_loc_nmea_cnt,
	    gps_loc_lat_udeg < 0 ? "-" : "", (long long)(la / 1000000), (long long)(la % 1000000),
	    gps_loc_lon_udeg < 0 ? "-" : "", (long long)(lo / 1000000), (long long)(lo % 1000000));
}

static void
gps_loc_send(uint16_t msg, const uint8_t *tlvs, size_t len)
{
	uint8_t q[7 + 64];
	uint16_t txn;

	if (gps_loc_port == NULL || gps_loc_peer == 0 || len > sizeof(q) - 7) {
		return;
	}
	txn = ++gps_loc_txn;
	q[0] = 0x00;
	q[1] = (uint8_t)txn;
	q[2] = (uint8_t)(txn >> 8);
	q[3] = (uint8_t)msg;
	q[4] = (uint8_t)(msg >> 8);
	q[5] = (uint8_t)len;
	q[6] = (uint8_t)(len >> 8);
	if (len) {
		memcpy(q + 7, tlvs, len);
	}
	(void)qrtr_send(gps_loc_port, gps_loc_node, gps_loc_peer, q, 7 + len);
}

static void
gps_loc_start_thread(void *param, wait_result_t wr)
{
	static const uint8_t lock_none[] = { 0x01, 4, 0, 1, 0, 0, 0 };         /* eQMI_LOC_LOCK_NONE_V02 (1) */
	static const uint8_t op_mode[] = { 0x01, 4, 0, 5, 0, 0, 0 };           /* STANDALONE (5) */
	static const uint8_t nmea_types[] = { 0x01, 4, 0, 0x1f, 0, 0, 0 };     /* GGA|RMC|GSV|GSA|VTG */
	static const uint8_t start_tlvs[] = {
	    0x01, 1, 0, 1,                     /* sessionId = 1 */
	    0x10, 4, 0, 1, 0, 0, 0,            /* fixRecurrence = PERIODIC (1) */
	    0x11, 4, 0, 3, 0, 0, 0,            /* horizontalAccuracyLevel = HIGH (3) */
	    0x12, 4, 0, 1, 0, 0, 0,            /* intermediateReportState = ON (1) */
	    0x13, 4, 0, 0xe8, 0x03, 0, 0       /* minInterval = 1000 ms */
	};
	(void)param; (void)wr;
	delay_for_interval(4000, NSEC_PER_MSEC);
	for (int i = 0; i < 4; i++) {
		if (gps_loc_port == NULL || gps_loc_peer == 0) break;
		if (gps_loc_start_err == 0) break;
		gps_loc_send(QMI_LOC_SET_ENGINE_LOCK, lock_none, sizeof(lock_none));
		delay_for_interval(400, NSEC_PER_MSEC);
		gps_loc_send(QMI_LOC_SET_OP_MODE, op_mode, sizeof(op_mode));
		delay_for_interval(200, NSEC_PER_MSEC);
		gps_loc_send(QMI_LOC_SET_NMEA_TYPES, nmea_types, sizeof(nmea_types));
		delay_for_interval(200, NSEC_PER_MSEC);
		gps_loc_send(QMI_LOC_START, start_tlvs, sizeof(start_tlvs));
		delay_for_interval(5000, NSEC_PER_MSEC);
	}
	thread_terminate(current_thread());
}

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
extern void hakios_bb_pds_publish(const struct hakios_pds_fix *fix);
extern void hakios_bb_pds_stats(uint32_t *req, uint32_t *pub, uint32_t *last_msg);
static int gps_pds_wanted_flag;
static uint32_t gps_pds_fix_seq;
void hakios_gps_pds_want(int active) { __atomic_store_n(&gps_pds_wanted_flag, active ? 1 : 0, __ATOMIC_RELEASE); }

static void
gps_loc_rx(void *ctx, uint32_t node, uint32_t port, const void *data, size_t len)
{
	const uint8_t *m = data;
	uint8_t flags;
	uint16_t msg;
	size_t vl = 0;
	const uint8_t *v;

	(void)ctx; (void)node; (void)port;
	if (len < 7) return;
	flags = m[0];
	msg = (uint16_t)(m[3] | ((uint16_t)m[4] << 8));
	if (flags == 0x02) {
		int err = ims_ev_err(m, len);
		if (msg == QMI_LOC_REG_EVENTS) {
			gps_loc_reg_err = err;
			if (err == 0 && __atomic_exchange_n(&gps_loc_start_started, 1, __ATOMIC_ACQ_REL) == 0) {
				thread_t th;
				if (kernel_thread_start(gps_loc_start_thread, NULL, &th) == KERN_SUCCESS) {
					thread_deallocate(th);
				}
			}
			gps_loc_update_status();
		} else if (msg == QMI_LOC_SET_ENGINE_LOCK) {
			gps_loc_lock_err = err;
			gps_loc_update_status();
		} else if (msg == QMI_LOC_SET_OP_MODE) {
			gps_loc_mode_err = err;
			gps_loc_update_status();
		} else if (msg == QMI_LOC_SET_NMEA_TYPES) {
			gps_loc_nmea_err = err;
			gps_loc_update_status();
		} else if (msg == QMI_LOC_START) {
			gps_loc_start_err = err;
			gps_loc_update_status();
		}
		return;
	}
	if (flags != 0x04) return;
	if (msg == QMI_LOC_SET_ENGINE_LOCK) {
		if ((v = imsd_dcm_tlv(m, len, 0x01, &vl)) != NULL && vl >= 4) {
			gps_loc_lock_ind = (int)(v[0] | ((uint32_t)v[1] << 8) | ((uint32_t)v[2] << 16) | ((uint32_t)v[3] << 24));
		}
		gps_loc_update_status();
		return;
	}
	if (msg == QMI_LOC_IND_POSITION) {
		gps_loc_pos_cnt++;
		if ((v = imsd_dcm_tlv(m, len, 0x01, &vl)) != NULL && vl >= 4) {
			gps_loc_pos_status = (int)(v[0] | ((uint32_t)v[1] << 8) | ((uint32_t)v[2] << 16) | ((uint32_t)v[3] << 24));
		}
		const uint8_t *vlat = imsd_dcm_tlv(m, len, 0x10, &vl);
		size_t vl2 = 0;
		const uint8_t *vlon = imsd_dcm_tlv(m, len, 0x11, &vl2);
		if (vlat != NULL && vl >= 8 && vlon != NULL && vl2 >= 8) {
			uint64_t b_lat = 0, b_lon = 0;
			memcpy(&b_lat, vlat, 8);
			memcpy(&b_lon, vlon, 8);
			gps_loc_lat_udeg = gps_f64_to_udeg(b_lat);
			gps_loc_lon_udeg = gps_f64_to_udeg(b_lon);
			gps_loc_has_fix = true;
			struct hakios_pds_fix pfix;
			bzero(&pfix, sizeof(pfix));
			pfix.seq = ++gps_pds_fix_seq;
			pfix.present = HAKIOS_PDS_FIX_LATLON | HAKIOS_PDS_FIX_MODE;
			pfix.lat_bits = b_lat;
			pfix.lon_bits = b_lon;
			uint8_t leap = 18;
			size_t tl = 0;
			const uint8_t *tv;
			if ((tv = imsd_dcm_tlv(m, len, 0x26, &tl)) != NULL && tl >= 1) { leap = tv[0]; pfix.leap_seconds = leap; pfix.present |= HAKIOS_PDS_FIX_LEAP; }
			if ((tv = imsd_dcm_tlv(m, len, 0x25, &tl)) != NULL && tl >= 8) { memcpy(&pfix.utc_ms, tv, 8); if (pfix.utc_ms != 0) pfix.present |= HAKIOS_PDS_FIX_UTC; }
			if ((pfix.present & HAKIOS_PDS_FIX_UTC) == 0 && (tv = imsd_dcm_tlv(m, len, 0x27, &tl)) != NULL && tl >= 6) {
				uint16_t wk = (uint16_t)(tv[0] | ((uint16_t)tv[1] << 8));
				uint32_t tow = (uint32_t)tv[2] | ((uint32_t)tv[3] << 8) | ((uint32_t)tv[4] << 16) | ((uint32_t)tv[5] << 24);
				if (wk != 0 && tow < 604800000u) { pfix.utc_ms = 315964800000ull + (uint64_t)wk * 604800000ull + tow - (uint64_t)leap * 1000ull; pfix.present |= HAKIOS_PDS_FIX_UTC; }
			}
			if ((tv = imsd_dcm_tlv(m, len, 0x12, &tl)) != NULL && tl >= 4) { memcpy(&pfix.h_unc_bits, tv, 4); pfix.present |= HAKIOS_PDS_FIX_H_UNC; }
			if ((tv = imsd_dcm_tlv(m, len, 0x15, &tl)) != NULL && tl >= 1) { pfix.h_conf = tv[0]; pfix.present |= HAKIOS_PDS_FIX_H_CONF; }
			if ((tv = imsd_dcm_tlv(m, len, 0x17, &tl)) != NULL && tl >= 4) { memcpy(&pfix.ellip_alt_bits, tv, 4); pfix.present |= HAKIOS_PDS_FIX_H_ALT; }
			if ((tv = imsd_dcm_tlv(m, len, 0x18, &tl)) != NULL && tl >= 4) { memcpy(&pfix.msl_alt_bits, tv, 4); pfix.present |= HAKIOS_PDS_FIX_MSL_ALT; }
			if ((tv = imsd_dcm_tlv(m, len, 0x19, &tl)) != NULL && tl >= 4) { memcpy(&pfix.h_speed_bits, tv, 4); pfix.present |= HAKIOS_PDS_FIX_H_SPEED; }
			if ((tv = imsd_dcm_tlv(m, len, 0x1a, &tl)) != NULL && tl >= 4) { memcpy(&pfix.v_speed_bits, tv, 4); pfix.present |= HAKIOS_PDS_FIX_V_SPEED; }
			if ((tv = imsd_dcm_tlv(m, len, 0x1b, &tl)) != NULL && tl >= 4) { memcpy(&pfix.heading_bits, tv, 4); pfix.present |= HAKIOS_PDS_FIX_HEADING; }
			if ((tv = imsd_dcm_tlv(m, len, 0x1d, &tl)) != NULL && tl >= 4) { memcpy(&pfix.v_unc_bits, tv, 4); pfix.present |= HAKIOS_PDS_FIX_V_UNC; }
			if ((tv = imsd_dcm_tlv(m, len, 0x1f, &tl)) != NULL && tl >= 4) { memcpy(&pfix.hvel_unc_bits, tv, 4); pfix.present |= HAKIOS_PDS_FIX_HVEL_UNC; }
			if ((tv = imsd_dcm_tlv(m, len, 0x22, &tl)) != NULL && tl >= 12) {
				memcpy(&pfix.pdop_bits, tv + 0, 4); memcpy(&pfix.hdop_bits, tv + 4, 4); memcpy(&pfix.vdop_bits, tv + 8, 4);
				pfix.present |= HAKIOS_PDS_FIX_DOP;
			}
			hakios_bb_pds_publish(&pfix);
		}
		gps_loc_update_status();
	} else if (msg == QMI_LOC_IND_SV_INFO) {
		gps_loc_sv_cnt++;
		if ((v = imsd_dcm_tlv(m, len, 0x10, &vl)) != NULL && vl >= 1) {
			uint32_t n = v[0], used = 0;
			/* Each qmiLocSvInfoStructT_v02 is 34 bytes; validMask(4)+system(4)+gnssSvId(2)+health(1)+svStatus(4) */
			for (uint32_t i = 0; i < n && (1u + (i + 1u) * 34u) <= vl; i++) {
				const uint8_t *sv = v + 1u + i * 34u;
				uint32_t st = (uint32_t)sv[11] | ((uint32_t)sv[12] << 8) | ((uint32_t)sv[13] << 16) | ((uint32_t)sv[14] << 24);
				if (st == 3u) used++;
			}
			gps_loc_sv_seen = n;
			gps_loc_sv_used = used;
		}
		gps_loc_update_status();
	} else if (msg == QMI_LOC_IND_NMEA) {
		gps_loc_nmea_cnt++;
		if ((v = imsd_dcm_tlv(m, len, 0x01, &vl)) != NULL && vl > 0) {
			size_t cp = vl < sizeof(gps_loc_nmea_str) - 1 ? vl : sizeof(gps_loc_nmea_str) - 1;
			memcpy(gps_loc_nmea_str, v, cp);
			while (cp > 0 && (gps_loc_nmea_str[cp - 1] == '\r' || gps_loc_nmea_str[cp - 1] == '\n' || gps_loc_nmea_str[cp - 1] == '\0')) {
				cp--;
			}
			gps_loc_nmea_str[cp] = 0;
		}
		gps_loc_update_status();
	} else if (msg == QMI_LOC_IND_ENGINE_STATE) {
		if ((v = imsd_dcm_tlv(m, len, 0x01, &vl)) != NULL && vl >= 4) {
			gps_loc_eng_state = (int)(v[0] | ((uint32_t)v[1] << 8));
		}
		gps_loc_update_status();
	} else if (msg == QMI_LOC_IND_FIX_STATE) {
		if ((v = imsd_dcm_tlv(m, len, 0x01, &vl)) != NULL && vl >= 4) {
			gps_loc_fix_state = (int)(v[0] | ((uint32_t)v[1] << 8));
		}
		gps_loc_update_status();
	}
}

static void
gps_loc_svc(void *ctx, bool arrived, uint32_t svc, uint32_t ver, uint32_t inst, uint32_t node, uint32_t port)
{
	(void)ctx; (void)ver; (void)inst;
	if (svc != QMI_LOC_SERVICE) return;
	if (!arrived) { gps_loc_peer = 0; return; }
	gps_loc_arr = 1;
	gps_loc_node = node;
	gps_loc_peer = port;
	/* Register for Position (0x01) + SV Info (0x02) + NMEA (0x04) + Engine (0x20) + Fix Session (0x40) */
	static const uint8_t reg_tlvs[] = { 0x01, 8, 0, 0x67, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
	gps_loc_send(QMI_LOC_REG_EVENTS, reg_tlvs, sizeof(reg_tlvs));
	gps_loc_update_status();
}

static bool
rmtfs_start(void)
{
	extern void hakios_ufs_checkpoint_probe(void);

	hakios_ufs_checkpoint_probe();
	mpss_checkpoint_show_thread_start();	/* (the read waits, and never holds the modem's start) */
	PE_parse_boot_argn("modem_rmtfs_silent_after", &rmtfs_silent_after, sizeof(rmtfs_silent_after));
	if (rmtfs_port == NULL) {
		rmtfs_port = qrtr_open(rmtfs_receive, NULL, NULL);
	}
	if (rmtfs_port == NULL) {
		return false;
	}
	our_servers[0].service = RMTFS_SERVICE;
	our_servers[0].instance = RMTFS_VERSION | RMTFS_INSTANCE << 8;
	our_servers[0].port = rmtfs_port->number;
	if (!option("modem_no_tftp")) {
		if (tftp_port == NULL) {
			tftp_port = qrtr_open(tftp_receive, NULL, NULL);
		}
		if (tftp_port != NULL) {
			our_servers[1].service = 4096;          /* TQFTP (below) */
			our_servers[1].instance = 1;
			our_servers[1].port = tftp_port->number;
		}
		if (servreg_port == NULL) {
			servreg_port = qrtr_open(servreg_receive, NULL, NULL);
		}
		if (servreg_port != NULL) {
			our_servers[2].service = 64;            /* the service registry's locator (below) */
			our_servers[2].instance = 257;
			our_servers[2].port = servreg_port->number;
		}
		if (ipa_qmi_start()) {
			our_servers[3].service = 0x31;          /* the IPA's host service (below) */
			our_servers[3].instance = 0x101;
			our_servers[3].port = ipa_host_port->number;
		}
	}
	if (option("modem_imsd_test")) {
		{ uint32_t _pm = 0; if (PE_parse_boot_argn("modem_ims_pdn", &_pm, sizeof(_pm)) && _pm == 2) ims_pdn_apn_type = true; }
		if (imsd_test_port == NULL) {
			imsd_test_port = qrtr_open(imsd_test_receive, NULL, NULL);
		}
		if (imsd_test_port != NULL) {
			our_servers[4].service = 770;
			our_servers[4].instance = 1;
			if (option("modem_imsd_after_mcfg")) {
				our_servers[4].port = 0;
				imsd_adv_ms = 0;
				tell("mpss: imsd: deferring service 770 until MCFG\n");
			} else {
				our_servers[4].port = imsd_test_port->number;
				imsd_adv_ms = (uint64_t)(now_us() / 1000ull);
				tell("mpss: imsd: advertising service 770 version 1 instance 0 on QRTR port %u t_ms=%llu\n",
				    imsd_test_port->number, (unsigned long long)imsd_adv_ms);
			}
		}
	}
	if (option("modem_ims_rtp")) {
		if (ims_rtp_port == NULL) {
			ims_rtp_port = qrtr_open(ims_rtp_receive, NULL, NULL);
		}
		if (ims_rtp_port != NULL) {
			our_servers[5].service = 0x28;
			our_servers[5].instance = 1;
			our_servers[5].port = ims_rtp_port->number;
			__atomic_store_n(&ims_rtp_adv_port, ims_rtp_port->number, __ATOMIC_RELAXED);
			tell("mpss: ims-rtp: advertising service 0x28 version 1 instance 0 on QRTR port %u t_ms=%llu\n",
			    ims_rtp_port->number, (unsigned long long)(now_us() / 1000ull));
		}
	}
	if (option("modem_ims_ev") || ims_pdn_apn_type) {
		uint32_t full = 0;
		uint32_t kick = 0, drst = 0;
		(void)PE_parse_boot_argn("modem_ims_ev_full", &full, sizeof(full));
		(void)PE_parse_boot_argn("modem_ims_ev_kick", &kick, sizeof(kick));
		(void)PE_parse_boot_argn("modem_ims_ev_dms_reset", &drst, sizeof(drst));
		ims_ev_full = (full != 0);
		ims_ev_kick_en = (kick != 0);
		ims_ev_dms_rst_en = (drst != 0);
		{ uint32_t _pm = 0; if (PE_parse_boot_argn("modem_ims_pdn", &_pm, sizeof(_pm)) && _pm == 2) ims_pdn_apn_type = true; }
		if (ims_ev_dms_rst_en && ims_ev_dms_port == NULL) {
			ims_ev_dms_port = qrtr_open(ims_ev_dms_rx, ims_ev_dms_svc, NULL);
			if (ims_ev_dms_port != NULL) qrtr_lookup(ims_ev_dms_port, 0x02, 0, 0);
		}
		ims_ev_enabled = true;
		if (ims_ev_full && ims_ev_nas_port == NULL) {
			ims_ev_nas_port = qrtr_open(ims_ev_nas_rx, ims_ev_nas_svc, NULL);
			if (ims_ev_nas_port != NULL) qrtr_lookup(ims_ev_nas_port, 0x03, 0, 0);
		}
		if (ims_ev_imss_port == NULL) {
			ims_ev_imss_port = qrtr_open(ims_ev_imss_rx, ims_ev_imss_svc, NULL);
			if (ims_ev_imss_port != NULL) qrtr_lookup(ims_ev_imss_port, 0x12, 0, 0);
		}
		if (ims_ev_imsa_port == NULL) {
			ims_ev_imsa_port = qrtr_open(ims_ev_imsa_rx, ims_ev_imsa_svc, NULL);
			if (ims_ev_imsa_port != NULL) qrtr_lookup(ims_ev_imsa_port, 0x21, 0, 0);
		}
		if (ims_ev_wds_port == NULL) {
			ims_ev_wds_port = qrtr_open(ims_ev_wds_rx, ims_ev_wds_svc, NULL);
			if (ims_ev_wds_port != NULL) qrtr_lookup(ims_ev_wds_port, 0x01, 0, 0);
		}
		tell("mpss: ims-ev: event-driven IMSS/IMSA/WDS clients started\n");
	}
	if (option("modem_gps")) {
		gps_loc_enabled = true;
		if (gps_loc_port == NULL) {
			gps_loc_port = qrtr_open(gps_loc_rx, gps_loc_svc, NULL);
			if (gps_loc_port != NULL) {
				qrtr_lookup(gps_loc_port, QMI_LOC_SERVICE, 0, 0);
			}
		}
		gps_loc_update_status();
		tell("mpss: gps: QMI_LOC (0x10) client started\n");
	}
	return true;
}

static void
rmtfs_stop(void)
{
	for (unsigned i = 0; i < sizeof(our_servers) / sizeof(our_servers[0]); i++) {
		our_servers[i].port = 0;
	}
	if (rmtfs_port != NULL) {
		qrtr_close(rmtfs_port);
		rmtfs_port = NULL;
	}
	if (tftp_port != NULL) {
		qrtr_close(tftp_port);
		tftp_port = NULL;
	}
	if (servreg_port != NULL) {
		qrtr_close(servreg_port);
		servreg_port = NULL;
	}
	if (imsd_test_port != NULL) {
		qrtr_close(imsd_test_port);
		imsd_test_port = NULL;
	}
	if (ims_rtp_port != NULL) {
		qrtr_close(ims_rtp_port);
		ims_rtp_port = NULL;
	}
	if (ims_ev_imss_port != NULL) { qrtr_close(ims_ev_imss_port); ims_ev_imss_port = NULL; }
	if (ims_ev_imsa_port != NULL) { qrtr_close(ims_ev_imsa_port); ims_ev_imsa_port = NULL; }
	if (ims_ev_wds_port != NULL) { qrtr_close(ims_ev_wds_port); ims_ev_wds_port = NULL; }
	if (gps_loc_port != NULL) {
		if (gps_loc_peer != 0) {
			static const uint8_t stop_tlvs[] = { 0x01, 1, 0, 1 };
			gps_loc_send(QMI_LOC_STOP, stop_tlvs, sizeof(stop_tlvs));
		}
		qrtr_close(gps_loc_port);
		gps_loc_port = NULL;
		gps_loc_peer = 0;
	}
	mcfg_seen = false;
	ipa_qmi_stop();
	for (unsigned f = 0; f < 4; f++) {
		rmtfs_files[f].open = false;
	}
}

/* ---- TFTP over QRTR: the modem's files of configuration (tqftpserv) --------------------------------- */

/*
 * Besides its file systems, the modem reads files of its firmware partition -- the carrier
 * configurations (mcfg), shared objects -- through TFTP carried in QRTR datagrams, from a
 * service numbered 4096 that Linux's tqftpserv and Android's provide; until it has them it
 * stays offline ("device not ready" to every request to go online). Here the partition's
 * directory image/ is in the system image under /fw/image (userland/build.sh: fw-modem/image,
 * pulled from the phone's /vendor/firmware_mnt/image), and served read-only: a read request
 * names a file as /readonly/firmware/image/..., its options (RFC 2347: blksize, tsize, timeoutms;
 * Qualcomm's wsize, a window of blocks sent without waiting, rsize, how much of the file, and
 * seek, from where) are answered in an OACK, and the blocks go from a port of ours opened for the
 * transfer, as TFTP wants. Writes (/readwrite/...) are refused: nothing of the modem's is kept
 * here between runs.
 */
#define TQFTP_SERVICE           4096
#define TQFTP_INSTANCE          1               /* version 1, instance 0 */
#define TFTP_RRQ                1
#define TFTP_WRQ                2
#define TFTP_DATA               3
#define TFTP_ACK                4
#define TFTP_ERROR              5
#define TFTP_OACK               6
#define TFTP_ENOENT             1
#define TFTP_EACCESS            2
#define TFTP_EBADOP             4
#define TFTP_END_OF_TRANSFER    9
#define TFTP_MAX_BLOCK          8000            /* a datagram of ours holds 8192; the modem's intents 0x4400 */
#define TFTP_MAX_WINDOW         4

struct tftp_transfer {
	struct hakios_qrtr_port *port;
	uint32_t node, peer;
	const uint8_t *data;                    /* a read: the file, whole, in memory of ours (root_file(), or tftp_files) */
	uint64_t size;
	uint32_t blksize, wsize, rsize, seek;
	uint32_t sent;                          /* blocks sent so far */
	bool done, writing, borrowed;           /* borrowed: data is a tftp_files entry's, not to be freed */
	uint8_t *written;                       /* a write: what has come, up to TFTP_WRITE_MAX */
	uint32_t written_size, expected;
	char name[96];
};
static struct tftp_transfer tftp_transfers[4];

/* What the modem writes, kept for the run (it reads some of it back); not on the storage. */
#define TFTP_WRITE_MAX          (1u << 20)
static struct {
	char name[96];
	uint8_t *data;
	uint32_t size;
} tftp_files[8];

static void
tftp_error(struct hakios_qrtr_port *from, uint32_t node, uint32_t port, uint16_t code, const char *text)
{
	uint8_t packet[64];
	size_t n = strlen(text) + 1;

	if (n > sizeof(packet) - 4) {
		n = sizeof(packet) - 4;
	}
	packet[0] = 0;
	packet[1] = TFTP_ERROR;
	packet[2] = (uint8_t)(code >> 8);
	packet[3] = (uint8_t)code;
	memcpy(packet + 4, text, n);
	packet[4 + n - 1] = 0;
	qrtr_send(from, node, port, packet, 4 + n);
}

static void
tftp_transfer_end(struct tftp_transfer *t)
{
	if (t->data != NULL && !t->borrowed) {
		uint8_t *data = __DECONST(uint8_t *, t->data);

		kfree_data(data, t->size);
	}
	t->data = NULL;
	if (t->written != NULL) {
		kfree_data(t->written, TFTP_WRITE_MAX);
		t->written = NULL;
	}
	if (t->port != NULL) {
		qrtr_close(t->port);
		t->port = NULL;
	}
	t->done = true;
}

/* Blocks `from` + 1 onward, a window of them: TFTP's blocks are numbered from 1. */
static void
tftp_send_window(struct tftp_transfer *t, uint32_t from)
{
	uint8_t *packet = kalloc_data(t->blksize + 4, Z_WAITOK);

	if (packet == NULL) {
		return;
	}
	for (uint32_t w = 0; w < t->wsize; w++) {
		uint32_t block = from + 1 + w;
		uint64_t offset = (uint64_t)t->seek + (uint64_t)(block - 1) * t->blksize;
		uint32_t n = offset >= t->size ? 0 : (uint32_t)(t->size - offset < t->blksize ? t->size - offset : t->blksize);

		if (t->rsize != 0 && (uint64_t)(block - 1) * t->blksize >= t->rsize) {
			break;                          /* (as much as was asked for has gone) */
		}
		if (t->rsize != 0 && (uint64_t)block * t->blksize > t->rsize) {
			uint32_t left = (uint32_t)(t->rsize - (uint64_t)(block - 1) * t->blksize);

			n = left < n ? left : n;        /* (as much as was asked for, and no more than the file has) */
		}
		packet[0] = 0;
		packet[1] = TFTP_DATA;
		packet[2] = (uint8_t)(block >> 8);
		packet[3] = (uint8_t)block;
		if (n != 0) {
			memcpy(packet + 4, t->data + offset, n);
		}
		if (qrtr_send(t->port, t->node, t->peer, packet, 4 + n) != 0) {
			break;
		}
		t->sent = block;
		if (n < t->blksize) {
			break;                          /* the last block */
		}
	}
	kfree_data(packet, t->blksize + 4);
}

/* What the modem says to a transfer's port: acknowledgements, or an error that ends it. From the link's thread. */
static void
tftp_transfer_receive(void *context, uint32_t node, uint32_t port, const void *data, size_t length)
{
	struct tftp_transfer *t = context;
	const uint8_t *m = data;
	uint16_t opcode, block;

	if (t->done || node != t->node || port != t->peer || length < 4) {
		return;
	}
	opcode = (uint16_t)(m[0] << 8 | m[1]);
	block = (uint16_t)(m[2] << 8 | m[3]);
	if (t->writing && opcode == TFTP_DATA) {
		uint32_t n = (uint32_t)(length - 4);
		uint8_t ack[4] = { 0, TFTP_ACK, (uint8_t)(block >> 8), (uint8_t)block };

		if (block != t->expected) {
			tftp_error(t->port, node, port, TFTP_EBADOP, "block out of sequence");
			tftp_transfer_end(t);
			return;
		}
		if (t->written_size + n > TFTP_WRITE_MAX) {
			tftp_error(t->port, node, port, 3, "too much");
			tftp_transfer_end(t);
			return;
		}
		memcpy(t->written + t->written_size, m + 4, n);
		t->written_size += n;
		t->expected++;
		if (block % t->wsize == 0 || n < t->blksize) {
			qrtr_send(t->port, node, port, ack, sizeof(ack));
		}
		if (n < t->blksize) {
			/* the last block: the file is kept, under its name, for the run */
			unsigned f, free_slot = 8;

			for (f = 0; f < 8; f++) {
				if (tftp_files[f].data != NULL && strcmp(tftp_files[f].name, t->name) == 0) {
					break;
				}
				if (tftp_files[f].data == NULL && free_slot == 8) {
					free_slot = f;
				}
			}
			if (f == 8) {
				f = free_slot;
			}
			if (f < 8) {
				if (tftp_files[f].data != NULL) {
					kfree_data(tftp_files[f].data, tftp_files[f].size);
				}
				tftp_files[f].data = kalloc_data(t->written_size ? t->written_size : 1, Z_WAITOK);
				if (tftp_files[f].data != NULL) {
					memcpy(tftp_files[f].data, t->written, t->written_size);
					tftp_files[f].size = t->written_size;
					strlcpy(tftp_files[f].name, t->name, sizeof(tftp_files[f].name));
				}
			}
			printf("mpss: tftp: the modem has written \"%s\": %u bytes, kept%s\n", t->name, t->written_size, f < 8 ? "" :
			    " NOWHERE (no room)");
			tftp_served++;
			tftp_transfer_end(t);
		}
		return;
	}
	if (opcode == TFTP_ERROR) {
		if (block != TFTP_END_OF_TRANSFER) {
			printf("mpss: tftp: %s: the modem ends the transfer with error %u \"%.*s\"\n", t->name, block, (int)(length - 4), m + 4);
		}
		tftp_transfer_end(t);
		return;
	}
	if (opcode != TFTP_ACK) {
		tftp_error(t->port, node, port, TFTP_EBADOP, "expected ACK");
		tftp_transfer_end(t);
		return;
	}
	if ((uint64_t)t->seek + (uint64_t)block * t->blksize >= t->size || (t->rsize != 0 && (uint64_t)block * t->blksize >= t->rsize)) {
		/* the acknowledged block was the last: over */
		tftp_served++;
		tftp_transfer_end(t);
		return;
	}
	tftp_send_window(t, block);
}

static const char *
tftp_file_of(const char *path)
{
	static const char *const prefixes[] = { "/readonly/firmware/image/", "/readonly/vendor/firmware_mnt/image/",
		"/readonly/vendor/firmware/", "/readonly/firmware/" };

	for (unsigned i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); i++) {
		size_t n = strlen(prefixes[i]);

		if (strncmp(path, prefixes[i], n) == 0 && strnstr(path + n, "..", strlen(path + n)) == NULL) {
			return path + n;
		}
	}
	return NULL;
}

/* A request to our TFTP port: a read starts a transfer on a port of its own; anything else is refused. From the link's thread. */
static void
tftp_receive(__unused void *context, uint32_t node, uint32_t port, const void *data, size_t length)
{
	const uint8_t *m = data, *end = m + length;
	const char *name, *mode, *p;
	struct tftp_transfer *t = NULL;
	uint32_t blksize = 512, wsize = 1, rsize = 0, seek = 0;
	bool tsize = false, options = false;
	char fwname[160];
	uint64_t size = 0;
	const uint8_t *file;
	uint8_t oack[160];
	unsigned at;

	bool writing;

	if (length < 4) {
		return;
	}
	tftp_requests++;
	writing = (m[0] << 8 | m[1]) == TFTP_WRQ;
	if ((m[0] << 8 | m[1]) != TFTP_RRQ && !writing) {
		printf("mpss: tftp: the modem's request %u: not a read nor a write, refused\n", m[0] << 8 | m[1]);
		tftp_error(tftp_port, node, port, TFTP_EBADOP, "not a read nor a write");
		tftp_refused++;
		return;
	}
	name = (const char *)m + 2;
	p = name;
	while (p < (const char *)end && *p != 0) {
		p++;
	}
	if (p >= (const char *)end) {
		return;
	}
	mode = p + 1;
	p = mode;
	while (p < (const char *)end && *p != 0) {
		p++;
	}
	if (p >= (const char *)end) {
		return;
	}
	p++;
	/* the options: name, value, name, value..., each ended by a zero */
	while (p < (const char *)end) {
		const char *option = p, *value;

		while (p < (const char *)end && *p != 0) {
			p++;
		}
		if (p >= (const char *)end) {
			break;
		}
		value = ++p;
		while (p < (const char *)end && *p != 0) {
			p++;
		}
		if (p >= (const char *)end) {
			break;
		}
		p++;
		options = true;
		if (strcmp(option, "blksize") == 0) {
			blksize = (uint32_t)strtoul(value, NULL, 10);
		} else if (strcmp(option, "wsize") == 0) {
			wsize = (uint32_t)strtoul(value, NULL, 10);
		} else if (strcmp(option, "rsize") == 0) {
			rsize = (uint32_t)strtoul(value, NULL, 10);
		} else if (strcmp(option, "seek") == 0) {
			seek = (uint32_t)strtoul(value, NULL, 10);
		} else if (strcmp(option, "tsize") == 0) {
			tsize = true;
		}
	}
	if (blksize < 8) {
		blksize = 8;
	}
	if (blksize > TFTP_MAX_BLOCK) {
		blksize = TFTP_MAX_BLOCK;
	}
	if (wsize < 1) {
		wsize = 1;
	}
	if (wsize > TFTP_MAX_WINDOW) {
		wsize = TFTP_MAX_WINDOW;
	}
	for (unsigned i = 0; i < sizeof(tftp_transfers) / sizeof(tftp_transfers[0]) && t == NULL; i++) {
		if (tftp_transfers[i].port == NULL) {
			t = &tftp_transfers[i];
		}
	}
	if (t == NULL) {
		printf("mpss: tftp: the modem %s \"%s\": NO FREE TRANSFER\n", writing ? "writes" : "reads", name);
		tftp_error(tftp_port, node, port, TFTP_ENOENT, "busy");
		tftp_refused++;
		return;
	}
	if (writing) {
		bzero(t, sizeof(*t));
		t->written = kalloc_data(TFTP_WRITE_MAX, Z_WAITOK);
		t->port = t->written == NULL ? NULL : qrtr_open(tftp_transfer_receive, NULL, t);
		if (t->port == NULL) {
			tftp_transfer_end(t);
			tftp_error(tftp_port, node, port, TFTP_ENOENT, "no port");
			return;
		}
		t->node = node;
		t->peer = port;
		t->writing = true;
		t->expected = 1;
		t->blksize = blksize;
		t->wsize = wsize;
		strlcpy(t->name, name, sizeof(t->name));
		printf("mpss: tftp: the modem writes \"%s\": blocks of %u, window %u; taken into memory\n", name, blksize, wsize);
		if (!options) {
			uint8_t ack[4] = { 0, TFTP_ACK, 0, 0 };

			qrtr_send(t->port, node, port, ack, sizeof(ack));
			return;
		}
		size = 0;
		goto oack;
	}
	/* a read: what the modem wrote earlier under that name, else the firmware partition's file */
	file = NULL;
	for (unsigned f = 0; f < 8 && file == NULL; f++) {
		if (tftp_files[f].data != NULL && strcmp(tftp_files[f].name, name) == 0) {
			file = tftp_files[f].data;
			size = tftp_files[f].size;
			t->borrowed = true;
		}
	}
	if (file == NULL && strcmp(name, "/readwrite/ota_firewall/ruleset") == 0) {
		/* (the modem reads this right after its server check; refusing it may be what keeps its QMI
		 *  core services from ever appearing, so serve an empty ruleset instead) */
		static const char empty_ruleset[] = "# hakios: no firewall rules\n";

		file = (const uint8_t *)empty_ruleset;
		size = sizeof(empty_ruleset) - 1;
		t->borrowed = true;             /* (not ours to free) */
		strlcpy(fwname, "(an empty ruleset of ours)", sizeof(fwname));
		printf("mpss: tftp: the modem reads \"%s\": served %llu bytes of our own\n", name, size);
	} else if (file == NULL && tftp_file_of(name) == NULL) {
		printf("mpss: tftp: the modem reads \"%s\": NOT A PATH SERVED HERE\n", name);
		tftp_error(tftp_port, node, port, TFTP_ENOENT, "file not found");
		tftp_refused++;
		return;
	}
	if (file == NULL) {
		snprintf(fwname, sizeof(fwname), "image/%s", tftp_file_of(name));
		file = root_file(fwname, &size);
	} else {
		strlcpy(fwname, "(written by the modem)", sizeof(fwname));
	}
	if (file == NULL) {
		printf("mpss: tftp: the modem reads \"%s\" (fw/%s): NOT HERE\n", name, fwname);
		tftp_error(tftp_port, node, port, TFTP_ENOENT, "file not found");
		tftp_refused++;
		return;
	}
	if (!mcfg_seen && strnstr(name, "mcfg", strlen(name)) != NULL) {
		mcfg_seen = true;
		imsd_mcfg_ms = (uint64_t)(now_us() / 1000ull);
		strlcpy(mcfg_name, name, sizeof(mcfg_name));
		tell("mpss: tftp: MCFG input observed (%s) t_ms=%llu; IMS readiness may proceed after data is stable\n",
		    mcfg_name, (unsigned long long)imsd_mcfg_ms);
		ims_ev_wds_trigger();
		if (option("modem_imsd_after_mcfg") && imsd_test_port != NULL && our_servers[4].port == 0) {
			our_servers[4].port = imsd_test_port->number;
			imsd_adv_ms = imsd_mcfg_ms;
			qrtr_announce(node, 4, false);
			tell("mpss: imsd: deferred 770 announced after MCFG on port %u\n", imsd_test_port->number);
		}
	}
	{
		bool borrowed = t->borrowed;

		bzero(t, sizeof(*t));
		t->borrowed = borrowed;
	}
	t->port = qrtr_open(tftp_transfer_receive, NULL, t);
	if (t->port == NULL) {
		if (!t->borrowed) {
			uint8_t *gone = __DECONST(uint8_t *, file);

			kfree_data(gone, size);
		}
		tftp_error(tftp_port, node, port, TFTP_ENOENT, "no port");
		return;
	}
	t->node = node;
	t->peer = port;
	t->data = file;
	t->size = size;
	t->blksize = blksize;
	t->wsize = wsize;
	t->rsize = rsize;
	t->seek = seek;
	strlcpy(t->name, name, sizeof(t->name));
	if (tftp_requests <= 40) {
		printf("mpss: tftp: the modem reads \"%s\": %llu bytes; blocks of %u, window %u, %u asked for, from %u%s\n", name, size, blksize,
		    wsize, rsize, seek, options ? "" : " (no options)");
	}
	if (!options) {
		tftp_send_window(t, 0);
		return;
	}
oack:
	/* OACK: the options as taken, as tqftpserv answers them */
	oack[0] = 0;
	oack[1] = TFTP_OACK;
	at = 2;
	at += (unsigned)snprintf((char *)oack + at, sizeof(oack) - at, "blksize") + 1;
	at += (unsigned)snprintf((char *)oack + at, sizeof(oack) - at, "%u", blksize) + 1;
	at += (unsigned)snprintf((char *)oack + at, sizeof(oack) - at, "timeoutms") + 1;
	at += (unsigned)snprintf((char *)oack + at, sizeof(oack) - at, "1000") + 1;
	if (tsize && !t->writing) {
		at += (unsigned)snprintf((char *)oack + at, sizeof(oack) - at, "tsize") + 1;
		at += (unsigned)snprintf((char *)oack + at, sizeof(oack) - at, "%llu", size) + 1;
	}
	at += (unsigned)snprintf((char *)oack + at, sizeof(oack) - at, "wsize") + 1;
	at += (unsigned)snprintf((char *)oack + at, sizeof(oack) - at, "%u", wsize) + 1;
	if (rsize != 0) {
		at += (unsigned)snprintf((char *)oack + at, sizeof(oack) - at, "rsize") + 1;
		at += (unsigned)snprintf((char *)oack + at, sizeof(oack) - at, "%u", rsize) + 1;
	}
	if (seek != 0) {
		at += (unsigned)snprintf((char *)oack + at, sizeof(oack) - at, "seek") + 1;
		at += (unsigned)snprintf((char *)oack + at, sizeof(oack) - at, "%u", seek) + 1;
	}
	qrtr_send(t->port, node, port, oack, at);
}

/* ---- the service registry's locator (pd-mapper) ---------------------------------------------------- */

/*
 * The modem's protection domains register their services with a registry whose locator (QMI
 * service 64) is the application processor's: asked for a service by name ("tms/servreg",
 * "gps/gps_service"), it answers with the domains that provide it ("msm/modem/root_pd") and their
 * QMI instance. Linux's pd-mapper reads the table from the *.jsn files beside the firmware; here
 * they are read from /fw/image (the phone's own), each one domain with its services.
 */
#define SERVREG_SERVICE         64
#define SERVREG_INSTANCE        257             /* what pd-mapper publishes: version 257 */
#define SERVREG_GET_DOMAIN_LIST 0x21
#define SERVREG_PFR             0x24

static struct {
	char service[48];                       /* provider/service */
	char domain[48];                        /* soc/domain/subdomain */
	uint32_t instance;
} servreg_map[32];
static unsigned servreg_maps;

/* The text between the quotes after "key": in a JSON file of the registry's simple shape; NULL if there is none. */
static const char *
jsn_string(const char *from, const char *end, const char *key, char *out, size_t out_size)
{
	char quoted[48];
	const char *at;

	snprintf(quoted, sizeof(quoted), "\"%s\"", key);
	at = strnstr(from, quoted, (size_t)(end - from));
	if (at == NULL) {
		return NULL;
	}
	at += strlen(quoted);
	while (at < end && (*at == ':' || *at == ' ' || *at == '\t' || *at == '\n' || *at == '\r')) {
		at++;
	}
	if (at >= end) {
		return NULL;
	}
	if (*at == '"') {
		const char *close = at + 1;

		while (close < end && *close != '"') {
			close++;
		}
		if (close >= end) {
			return NULL;
		}
		snprintf(out, out_size, "%.*s", (int)(close - at - 1), at + 1);
		return close + 1;
	}
	/* a number */
	{
		const char *close = at;

		while (close < end && ((*close >= '0' && *close <= '9') || *close == '-')) {
			close++;
		}
		snprintf(out, out_size, "%.*s", (int)(close - at), at);
		return close;
	}
}

static void
servreg_load(void)
{
	static const char *const files[] = { "modemr.jsn", "adspr.jsn", "adsps.jsn", "adspua.jsn", "battmgr.jsn", "cdspr.jsn", "wpssr.jsn" };

	servreg_maps = 0;
	for (unsigned f = 0; f < sizeof(files) / sizeof(files[0]); f++) {
		char name[64], soc[24], domain[24], subdomain[24], instance[16], provider[24], service[24], full[48];
		uint64_t size = 0;
		const uint8_t *data;
		const char *text, *end, *at;

		snprintf(name, sizeof(name), "image/%s", files[f]);
		{
			const uint8_t *image = hakios_image_file("fw/image", files[f], &size, NULL);

			if (image != NULL) {
				data = kalloc_data(size, Z_WAITOK);
				if (data != NULL) {
					memcpy(__DECONST(uint8_t *, data), image, size);
				}
			} else {
				data = root_file(name, &size);
			}
		}
		if (data == NULL) {
			continue;
		}
		text = (const char *)data;
		end = text + size;
		if (jsn_string(text, end, "soc", soc, sizeof(soc)) == NULL || jsn_string(text, end, "domain", domain, sizeof(domain)) == NULL ||
		    jsn_string(text, end, "subdomain", subdomain, sizeof(subdomain)) == NULL ||
		    jsn_string(text, end, "qmi_instance_id", instance, sizeof(instance)) == NULL) {
			uint8_t *gone = __DECONST(uint8_t *, data);

			printf("mpss: servreg: fw/%s: not of the shape this reads\n", name);
			kfree_data(gone, size);
			continue;
		}
		snprintf(full, sizeof(full), "%s/%s/%s", soc, domain, subdomain);
		at = text;
		while (servreg_maps < sizeof(servreg_map) / sizeof(servreg_map[0]) &&
		    (at = jsn_string(at, end, "provider", provider, sizeof(provider))) != NULL &&
		    jsn_string(at, end, "service", service, sizeof(service)) != NULL) {
			snprintf(servreg_map[servreg_maps].service, sizeof(servreg_map[0].service), "%s/%s", provider, service);
			strlcpy(servreg_map[servreg_maps].domain, full, sizeof(servreg_map[0].domain));
			servreg_map[servreg_maps].instance = (uint32_t)strtoul(instance, NULL, 10);
			servreg_maps++;
		}
		{
			uint8_t *gone = __DECONST(uint8_t *, data);

			kfree_data(gone, size);
		}
	}
	printf("mpss: %u: the service registry: %u services of %u files\n", step, servreg_maps, (unsigned)(sizeof(files) / sizeof(files[0])));
	for (unsigned i = 0; i < servreg_maps; i++) {
		printf("mpss: %u:   %s at %s, instance %u\n", step, servreg_map[i].service, servreg_map[i].domain, servreg_map[i].instance);
	}
}

/* A question to the locator, answered. From the link's thread. */
static void
servreg_receive(__unused void *context, uint32_t node, uint32_t port, const void *data, size_t length)
{
	const uint8_t *m = data, *value;
	uint8_t answer[512];
	uint16_t message, size = 0;
	unsigned at = 7 + 7, found = 0;
	char wanted[64] = "";

	if (length < 7 || m[0] != QMI_REQUEST) {
		return;
	}
	message = (uint16_t)(m[3] | m[4] << 8);
	servreg_requests++;
	bzero(answer, sizeof(answer));
	answer[0] = QMI_RESPONSE;
	answer[1] = m[1];
	answer[2] = m[2];
	answer[3] = m[3];
	answer[4] = m[4];
	answer[7] = 2;                          /* result: success */
	answer[8] = 4;
	if (message == SERVREG_GET_DOMAIN_LIST) {
		value = qmi_tlv(m, length, 1, &size);
		if (value != NULL) {
			snprintf(wanted, sizeof(wanted), "%.*s", (int)(size < 63 ? size : 63), (const char *)value);
		}
		for (unsigned i = 0; i < servreg_maps; i++) {
			found += strcmp(servreg_map[i].service, wanted) == 0;
		}
		/* TLV 0x10: how many domains in all; 0x11: the table's revision; 0x12: the list, each a string with a
		 * byte of length, the instance (4 bytes), and the service data (a byte of validity, 4 bytes) */
		answer[at++] = 0x10;
		answer[at++] = 2;
		answer[at++] = 0;
		answer[at++] = (uint8_t)found;
		answer[at++] = (uint8_t)(found >> 8);
		answer[at++] = 0x11;
		answer[at++] = 2;
		answer[at++] = 0;
		answer[at++] = 1;
		answer[at++] = 0;
		if (found != 0) {
			unsigned list = at;

			answer[at++] = 0x12;
			at += 2;                        /* the length, filled in below */
			answer[at++] = (uint8_t)found;
			for (unsigned i = 0; i < servreg_maps && at + 64 < sizeof(answer); i++) {
				if (strcmp(servreg_map[i].service, wanted) != 0) {
					continue;
				}
				answer[at++] = (uint8_t)strlen(servreg_map[i].domain);
				memcpy(answer + at, servreg_map[i].domain, strlen(servreg_map[i].domain));
				at += (unsigned)strlen(servreg_map[i].domain);
				for (unsigned b = 0; b < 4; b++) {
					answer[at++] = (uint8_t)(servreg_map[i].instance >> (8 * b));
				}
				answer[at++] = 0;       /* no service data */
				at += 4;
			}
			answer[list + 1] = (uint8_t)(at - list - 3);
			answer[list + 2] = (uint8_t)((at - list - 3) >> 8);
		}
		printf("mpss: servreg: the modem asks where \"%s\" is: %u domain%s\n", wanted, found, found == 1 ? "" : "s");
	} else if (message == SERVREG_PFR) {
		value = qmi_tlv(m, length, 1, &size);
		printf("mpss: servreg: the modem reports a failure of \"%.*s\"\n", value ? (int)(size < 63 ? size : 63) : 0,
		    value ? (const char *)value : "");
	} else {
		printf("mpss: servreg: a request this does not know (%#x)\n", message);
		answer[10] = QMI_RESULT_FAILURE;
		answer[12] = QMI_ERR_MALFORMED;
	}
	answer[5] = (uint8_t)(at - 7);
	answer[6] = (uint8_t)((at - 7) >> 8);
	qrtr_send(servreg_port, node, port, answer, at);
}

/* ---- the IPA's QMI handshake with the modem (Linux's ipa_qmi.c) ------------------------------------- */

/*
 * The modem's IPA driver and the application processor's agree on the IPA's shared memory over
 * QMI before the modem uses the IPA: the application processor hosts service 0x31 instance 1 (the
 * modem registers for an indication there, 0x20, and says when its driver is up, 0x35), and asks
 * the modem's service 0x31 instance 2 to initialize its driver (0x21) with where the tables are in
 * the IPA's local memory -- the layout of IPA v4.9 --, then tells it
 * that all is complete (indication 0x22). Without this the modem's LTE downlink task dies on a
 * null pointer the moment the modem goes online (23 October: enl2_dl, three of three).
 */
#define IPA_QMI_SERVICE         0x31
#define IPA_HOST_INSTANCE       0x101           /* version 1, instance 1: ours */
#define IPA_MODEM_INSTANCE      0x201           /* version 1, instance 2: the modem's */
#define IPA_QMI_INDICATION_REGISTER 0x20
#define IPA_QMI_INIT_DRIVER     0x21
#define IPA_QMI_INIT_COMPLETE   0x22
#define IPA_QMI_INSTALL_FILTER_RULE 0x23
#define IPA_QMI_FILTER_INSTALLED_NOTIF 0x24
#define IPA_QMI_CONFIG          0x27
#define IPA_QMI_DRIVER_INIT_COMPLETE 0x35
#define QMI_INDICATION          4

static struct hakios_qrtr_port *ipa_client_port;
static uint32_t ipa_modem_node, ipa_modem_port;         /* the modem's IPA service; 0: not seen */
static uint32_t ipa_register_node, ipa_register_port;   /* who asked for the indication */
static bool ipa_indication_wanted, ipa_indication_sent, ipa_driver_ready, ipa_uc_ready;
static uint16_t ipa_transaction;
static void probe_dump(const char *who, const uint8_t *m, size_t length);

static unsigned
qmi_put_u32(uint8_t *at, uint8_t type, uint32_t value)
{
	at[0] = type;
	at[1] = 4;
	at[2] = 0;
	for (unsigned b = 0; b < 4; b++) {
		at[3 + b] = (uint8_t)(value >> (8 * b));
	}
	return 7;
}

static unsigned
qmi_put_pair(uint8_t *at, uint8_t type, uint32_t first, uint32_t second)
{
	at[0] = type;
	at[1] = 8;
	at[2] = 0;
	for (unsigned b = 0; b < 4; b++) {
		at[3 + b] = (uint8_t)(first >> (8 * b));
		at[7 + b] = (uint8_t)(second >> (8 * b));
	}
	return 11;
}

/* A QMI message with only the result TLV: an answer (flags 2, the transaction echoed) or an indication (flags 4). */
static void
ipa_qmi_result(struct hakios_qrtr_port *from, uint32_t node, uint32_t port, uint8_t flags, uint16_t transaction, uint16_t message)
{
	uint8_t packet[14] = { flags, (uint8_t)transaction, (uint8_t)(transaction >> 8), (uint8_t)message, (uint8_t)(message >> 8), 7, 0,
			       2, 4, 0, 0, 0, 0, 0 };

	qrtr_send(from, node, port, packet, sizeof(packet));
}

static void
ipa_init_complete(void)
{
	if (ipa_indication_wanted && !ipa_indication_sent && ipa_driver_ready && ipa_uc_ready && !ipa_tables_deferred) {
		ipa_qmi_result(ipa_host_port, ipa_register_node, ipa_register_port, QMI_INDICATION, 0, IPA_QMI_INIT_COMPLETE);
		ipa_indication_sent = true;
		tell("mpss: ipa: the modem is told that the IPA is all set up (indication %#x)\n", IPA_QMI_INIT_COMPLETE);
	}
}

/* The modem's requests to our IPA service. From the link's thread. */
static void
ipa_host_receive(__unused void *context, uint32_t node, uint32_t port, const void *data, size_t length)
{
	const uint8_t *m = data;
	uint16_t message, transaction;

	if (length < 7 || m[0] != QMI_REQUEST) {
		return;
	}
	probe_dump("ipa-host", m, length);
	transaction = (uint16_t)(m[1] | m[2] << 8);
	message = (uint16_t)(m[3] | m[4] << 8);
	if (option("modem_ipa_install_ul")) {
		printf("mpss: ipa: host request %#x transaction %u (%u bytes)\n", message, transaction, (unsigned)length);
	}
	switch (message) {
	case IPA_QMI_INDICATION_REGISTER:
		ipa_qmi_result(ipa_host_port, node, port, QMI_RESPONSE, transaction, message);
		ipa_register_node = node;
		ipa_register_port = port;
		ipa_indication_wanted = true;
		printf("mpss: ipa: the modem registers for the IPA's indication (node %u port %u)\n", node, port);
		ipa_init_complete();
		break;
	case IPA_QMI_DRIVER_INIT_COMPLETE:
		ipa_qmi_result(ipa_host_port, node, port, QMI_RESPONSE, transaction, message);
		ipa_uc_ready = true;
		printf("mpss: ipa: the modem says its IPA driver is up; uC response is now %#x\n",
		    ipa_sram.base != 0 ? rd(ipa_sram.base + ipa_mem_offset + 0x0c) & 0xff : 0);
		if (ipa_tables_deferred) {
			bool setup_ok = option("modem_ipa_pre_data") ? hakios_ipa_tables_setup() : hakios_ipa_data_setup(false);

			printf("mpss: ipa: the uC is ready; %s\n", setup_ok ? "the deferred IPA initialization is complete" : "the deferred IPA initialization failed");
			if (!setup_ok) {
				printf("mpss: ipa: INIT_COMPLETE is not sent\n");
				if (ipa_sram.base != 0) {
					printf("mpss: ipa: local route words: %#x %#x %#x %#x; filter words: %#x %#x %#x %#x\n",
					    rd(ipa_sram.base + ipa_mem_offset + 0x488), rd(ipa_sram.base + ipa_mem_offset + 0x490),
					    rd(ipa_sram.base + ipa_mem_offset + 0x508), rd(ipa_sram.base + ipa_mem_offset + 0x510),
					    rd(ipa_sram.base + ipa_mem_offset + 0x288), rd(ipa_sram.base + ipa_mem_offset + 0x290),
					    rd(ipa_sram.base + ipa_mem_offset + 0x308), rd(ipa_sram.base + ipa_mem_offset + 0x310));
				}
				for (uint32_t at = 0; at < 0x90 && ipa_sram.base != 0; at += 16) {
					printf("mpss: ipa: after command failure uC +%#04x: %08x %08x %08x %08x\n", at,
					    rd(ipa_sram.base + ipa_mem_offset + at), rd(ipa_sram.base + ipa_mem_offset + at + 4),
					    rd(ipa_sram.base + ipa_mem_offset + at + 8), rd(ipa_sram.base + ipa_mem_offset + at + 12));
				}
				return;
			}
			if (!modem_native_bridge && !option("modem_ipa_no_attach")) {
				hakios_cell_attach();
			}
			ipa_tables_deferred = false;
		}
		ipa_init_complete();
		break;
	case IPA_QMI_INSTALL_FILTER_RULE: {
		/*
		 * The modem's uplink filter rules, to be installed in the IPA by the application processor. Android
		 * answers with the rules' ids echoed (TLV 0x11: a count and the ids), which is what is done here; the
		 * rules themselves go nowhere yet. The rules come in TLV 0x15 as a count and that many structures of
		 * 173 bytes each on the wire (ipa_filter_spec_ex_type_v01 as ipa_qmi_service_v01.c encodes it: the
		 * arrays inside are of fixed length), the id at byte 168 of each (byte 163 in cycle 28 made the modem assert on the ids).
		 */
		uint16_t size = 0;
		const uint8_t *list = qmi_tlv(m, length, 0x15, &size);
		uint8_t answer[7 + 7 + 3 + 1 + 4 * 64];
		unsigned at = 7, count = list != NULL && size >= 1 ? list[0] : 0;

		if (list == NULL || size != 1 + count * 173 || count > 64) {
			ipa_qmi_result(ipa_host_port, node, port, QMI_RESPONSE, transaction, message);
			printf("mpss: ipa: the modem's filter rules (%u, %u bytes) are not of the shape this knows: answered with success alone\n",
			    count, size);
			break;
		}
		answer[0] = QMI_RESPONSE;
		answer[1] = (uint8_t)transaction;
		answer[2] = (uint8_t)(transaction >> 8);
		answer[3] = (uint8_t)message;
		answer[4] = (uint8_t)(message >> 8);
		answer[at++] = 2;                       /* the result: success */
		answer[at++] = 4;
		answer[at++] = 0;
		answer[at++] = 0;
		answer[at++] = 0;
		answer[at++] = 0;
		answer[at++] = 0;
		answer[at++] = 0x11;                    /* the ids */
		answer[at++] = (uint8_t)(1 + 4 * count);
		answer[at++] = (uint8_t)((1 + 4 * count) >> 8);
		answer[at++] = (uint8_t)count;
		for (unsigned r = 0; r < count; r++) {
			memcpy(answer + at, list + 1 + r * 173 + 168, 4);   /* ip_type 4, filter_rule 150, action 4, valid 1, route index 4, valid 1, mux id 4 */
			at += 4;
		}
		bool installed = true;

		if (option("modem_ipa_install_ul")) {
			installed = hakios_ipa_install_ul_rules(list + 1, count);
		}
		answer[10] = installed ? 0 : 1;
		answer[12] = installed ? 0 : 1;
		answer[5] = (uint8_t)(at - 7);
		answer[6] = (uint8_t)((at - 7) >> 8);
		qrtr_send(ipa_host_port, node, port, answer, at);
		if (installed && (option("modem_ipa_install_ul") || option("modem_ipa_send_24"))) {
			uint8_t notice[7 + 7 + 6 + 4 + 4 * 64];
			unsigned n = 7;
			uint32_t source_pipe, sink_pipe;

			hakios_ipa_modem_endpoints(&source_pipe, &sink_pipe);
			ipa_transaction = (uint16_t)(ipa_transaction + 1 == 0 ? 1 : ipa_transaction + 1);
			notice[0] = QMI_REQUEST;
			notice[1] = (uint8_t)ipa_transaction;
			notice[2] = (uint8_t)(ipa_transaction >> 8);
			notice[3] = IPA_QMI_FILTER_INSTALLED_NOTIF;
			notice[4] = 0;
			n += qmi_put_u32(notice + n, 0x01, source_pipe);
			notice[n++] = 0x02;
			notice[n++] = 2;
			notice[n++] = 0;
			notice[n++] = 0;
			notice[n++] = 0;
			notice[n++] = 0x03;
			notice[n++] = 1;
			notice[n++] = 0;
			notice[n++] = 0;
			notice[n++] = 0x17;
			notice[n++] = (uint8_t)(1 + 4 * count);
			notice[n++] = (uint8_t)((1 + 4 * count) >> 8);
			notice[n++] = (uint8_t)count;
			for (unsigned r = 0; r < count; r++) {
				memcpy(notice + n, list + 1 + r * 173 + 168, 4);
				n += 4;
			}
			notice[5] = (uint8_t)(n - 7);
			notice[6] = (uint8_t)((n - 7) >> 8);
			qrtr_send(ipa_client_port, ipa_modem_node, ipa_modem_port, notice, n);
			printf("mpss: ipa: FILTER_INSTALLED_NOTIF sent for endpoint %u and %u rules\n", source_pipe, count);
		}
		printf("mpss: ipa: the modem's %u filter rules %s, their ids answered\n", count,
		    installed ? option("modem_ipa_install_ul") ? "installed as IPv4/IPv6 defaults" : "taken (not installed)" : "FAILED to install");
		if (option("modem_ipa_table_dump")) {
			ipa_tables_dump("after the modem's filter rules");
		}
		break;
	}
	case IPA_QMI_CONFIG:
	case IPA_QMI_FILTER_INSTALLED_NOTIF:
	default:
		/*
		 * After the handshake the modem asks for the IPA's configuration (0x27), has its uplink filter rules
		 * installed (0x23) and tells that they are (0x24) -- Android's driver answers each with success and
		 * little else. Everything it asks is answered so here (the filter rules are not programmed: there is
		 * no data path yet).
		 */
		ipa_qmi_result(ipa_host_port, node, port, QMI_RESPONSE, transaction, message);
		printf("mpss: ipa: the modem's request %#x (%s) answered with success\n", message,
		    message == IPA_QMI_CONFIG ? "configuration" : message == IPA_QMI_INSTALL_FILTER_RULE ? "install filter rules" :
		    message == IPA_QMI_FILTER_INSTALLED_NOTIF ? "filters installed" : "not known here");
		break;
	}
}

/* The modem's answer to our INIT_DRIVER. From the link's thread. */
static void
ipa_client_receive(__unused void *context, uint32_t node, uint32_t port, const void *data, size_t length)
{
	const uint8_t *m = data;
	uint16_t size = 0;
	const uint8_t *value;

	/* every datagram on this port is shown: on 24 October the modem's answer was waited for in vain, if it came at all */
	printf("mpss: ipa: from node %u port %u, %u bytes:", node, port, (unsigned)length);
	for (size_t i = 0; i < length && i < 24; i++) {
		printf(" %02x", m[i]);
	}
	printf("%s\n", length > 24 ? " ..." : "");
	if (length < 7 || m[0] != QMI_RESPONSE || node != ipa_modem_node || port != ipa_modem_port) {
		return;
	}
	if ((uint16_t)(m[3] | (m[4] << 8)) == 0x37) {
		ims_ev_ipa_37_err = ims_ev_err(m, length);
		return;
	}
	if ((uint16_t)(m[3] | (m[4] << 8)) == 0x4e) {
		ims_ev_ipa_4e_err = ims_ev_err(m, length);
		return;
	}
	value = qmi_tlv(m, length, 2, &size);
	if ((m[3] | m[4] << 8) == IPA_QMI_INIT_DRIVER && value != NULL && size == 4) {
		uint16_t result = (uint16_t)(value[0] | value[1] << 8), error = (uint16_t)(value[2] | value[3] << 8);

		tell("mpss: ipa: the modem %s our INIT_DRIVER (result %u, error %u)\n", result == 0 ? "ACCEPTS" : "REFUSES", result, error);
		ipa_driver_ready = result == 0;
		ipa_init_complete();
		if (result == 0) {
			uint32_t do_4e = 0;
			(void)PE_parse_boot_argn("modem_ipa_0x4e", &do_4e, sizeof(do_4e));
			if (do_4e && ipa_client_port != NULL && ipa_modem_port != 0) {
				static const uint8_t android_4e[] = {
				    0x01, 1, 0, 1, 0x02, 4, 0, 6, 0, 0, 0,
				    0x03, 4, 0, 0x1c, 0, 0, 0, 0x04, 4, 0, 0x11, 0, 0, 0
				};
				uint8_t pkt4e[7 + sizeof(android_4e)];
				uint16_t tx = ++ims_ev_ipa_37_txn;
				pkt4e[0] = 0;
				pkt4e[1] = (uint8_t)tx;
				pkt4e[2] = (uint8_t)(tx >> 8);
				pkt4e[3] = 0x4e;
				pkt4e[4] = 0x00;
				pkt4e[5] = (uint8_t)sizeof(android_4e);
				pkt4e[6] = (uint8_t)(sizeof(android_4e) >> 8);
				memcpy(pkt4e + 7, android_4e, sizeof(android_4e));
				ims_ev_ipa_4e_sent = qrtr_send(ipa_client_port, ipa_modem_node, ipa_modem_port, pkt4e, sizeof(pkt4e));
			}
		}
	}
}

/* The IPA's local memory as IPA v4.9 lays it out, told to the modem. */
static void
ipa_init_driver(void)
{
	uint8_t packet[200];
	unsigned at = 7;
	uint32_t routes = 8;                    /* the route tables' entries the modem may use: indices 0..7 of 15 */
	uint32_t to_modem, from_modem;
	const uint32_t o = ipa_mem_offset;

	hakios_ipa_modem_endpoints(&to_modem, &from_modem);
	PE_parse_boot_argn("modem_ipa_routes", &routes, sizeof(routes));

	ipa_transaction = (uint16_t)(ipa_transaction + 1 == 0 ? 1 : ipa_transaction + 1);
	packet[0] = QMI_REQUEST;
	packet[1] = (uint8_t)ipa_transaction;
	packet[2] = (uint8_t)(ipa_transaction >> 8);
	packet[3] = IPA_QMI_INIT_DRIVER;
	packet[4] = 0;
	at += qmi_put_u32(packet + at, 0x10, 3);                                /* platform: 3 = MSM Android (Android's log: "platform_type 3"; 1 is a data card) */
	at += qmi_put_pair(packet + at, 0x11, o + 0x0688, o + 0x0688 + 0x0240 - 1); /* the modem's headers */
	at += qmi_put_pair(packet + at, 0x12, o + 0x0508, routes - 1);          /* IPv4 routes */
	at += qmi_put_pair(packet + at, 0x13, o + 0x0608, routes - 1);          /* IPv6 routes */
	at += qmi_put_u32(packet + at, 0x14, o + 0x0308);                       /* IPv4 filters */
	at += qmi_put_u32(packet + at, 0x15, o + 0x0408);                       /* IPv6 filters */
	at += qmi_put_pair(packet + at, 0x16, o + 0x2fe8, 0x800);               /* the modem's own region */
	at += qmi_put_u32(packet + at, 0x17, from_modem);                       /* APPS_WAN_CONS for control messages */
	{
		/*
		 * TLV 0x18 is "is_ssr_bootup" to Android's driver (skip_uc_load to Linux's): whether the modem is
		 * being restarted with the IPA's microcontroller already loaded. Android leaves it out on the first
		 * boot (its log: "is_ssr_bootup 0", not sent), and the modem then loads the microcontroller itself
		 * (its "booted" events follow the answer). Sent as 1 with modem_ipa_skip_uc=1 only.
		 */
		uint32_t skip = 0;

		PE_parse_boot_argn("modem_ipa_skip_uc", &skip, sizeof(skip));
		if (skip != 0) {
			packet[at++] = 0x18;
			packet[at++] = 1;
			packet[at++] = 0;
			packet[at++] = 1;
		}
	}
	at += qmi_put_pair(packet + at, 0x19, o + 0x0ad0, o + 0x0ad0 + 0x0b20 - 1); /* the modem's processing contexts */
	at += qmi_put_pair(packet + at, 0x1b, o + 0x0488, routes - 1);          /* hashed IPv4 routes */
	at += qmi_put_pair(packet + at, 0x1c, o + 0x0588, routes - 1);          /* hashed IPv6 routes */
	at += qmi_put_u32(packet + at, 0x1d, o + 0x0288);                       /* hashed IPv4 filters */
	at += qmi_put_u32(packet + at, 0x1e, o + 0x0388);                       /* hashed IPv6 filters */
	at += qmi_put_u32(packet + at, 0x1f, o + 0x2510);                       /* the modem's quota statistics */
	at += qmi_put_u32(packet + at, 0x20, 0x30);
	at += qmi_put_u32(packet + at, 0x21, o + 0x2fc0);                       /* drop statistics */
	at += qmi_put_u32(packet + at, 0x22, 0x20);
	packet[5] = (uint8_t)(at - 7);
	packet[6] = (uint8_t)((at - 7) >> 8);
	printf("mpss: ipa: about to ask the modem's IPA driver (node %u port %u) to initialize with the IPA's memory layout (%u bytes, "
	    "offset %#x)\n", ipa_modem_node, ipa_modem_port, at, o);
	if (option("modem_ipa_skip_qmi")) {
		/* asked for once, to see whether this request is what takes the phone down when the IPA's firmware runs */
		printf("mpss: ipa: INIT_DRIVER left out (modem_ipa_skip_qmi)\n");
	} else if (qrtr_send(ipa_client_port, ipa_modem_node, ipa_modem_port, packet, at) != 0) {
		printf("mpss: ipa: INIT_DRIVER not sent\n");
	}
	if (!option("modem_ipa_no_probe")) {
		/*
		 * A probe: a request of a message the service has no handler for. A QMI service answers it with an
		 * error (invalid message id) at once -- or, if the modem's IPA driver is stuck before its service's
		 * loop, not at all. Whether anything comes back tells which (24 October: INIT_DRIVER got no answer).
		 */
		uint8_t probe[7] = { QMI_REQUEST, 0x7e, 0x00, 0xff, 0x7f, 0, 0 };

		if (qrtr_send(ipa_client_port, ipa_modem_node, ipa_modem_port, probe, sizeof(probe)) == 0) {
			printf("mpss: ipa: a probe sent to the modem's IPA service too (message 0x7fff, transaction 0x7e): an error back means it listens\n");
		}
	}
}

static void
ipa_client_server(__unused void *context, bool arrived, uint32_t service, __unused uint32_t version, uint32_t instance, uint32_t node,
    uint32_t port)
{
	if (service != IPA_QMI_SERVICE || instance != 2) {
		return;
	}
	if (arrived) {
		ipa_modem_node = node;
		ipa_modem_port = port;
		ipa_init_driver();
	} else {
		ipa_modem_node = ipa_modem_port = 0;
		ipa_driver_ready = ipa_indication_sent = ipa_indication_wanted = ipa_uc_ready = ipa_tables_deferred = false;
	}
}


/* Opt-in QMI DFC (Data Flow Control, service 78 / 0x4e, gated by modem_dfc=1, matching venus). */
#define QMI_DFC_SERVICE             78
#define QMI_DFC_BIND_CLIENT         0x20
#define QMI_DFC_INDICATION_REGISTER 0x01
#define QMI_DFC_FLOW_STATUS_IND     0x22
#define QMI_DFC_GET_FLOW_STATUS     0x23
static struct hakios_qrtr_port *dfc_client_port;
static uint32_t dfc_node, dfc_port_number;
static volatile bool dfc_service_seen, dfc_bound, dfc_registered;
static bool dfc_bind_pending, dfc_register_pending;
static uint32_t dfc_ind_count;

static void
dfc_qmi_bind(void)
{
	static const uint8_t bind[18] = {
		0, 1, 0, QMI_DFC_BIND_CLIENT, 0, 11, 0,
		0x10, 8, 0, 4, 0, 0, 0, 1, 0, 0, 0
	};
	if (!dfc_client_port || !dfc_port_number || dfc_bind_pending || dfc_bound) {
		return;
	}
	dfc_bind_pending = true;
	tell("mpss: dfc: binding DFC client (ep=4 iface=1) to node %u port %u\n", dfc_node, dfc_port_number);
	if (qrtr_send(dfc_client_port, dfc_node, dfc_port_number, bind, sizeof(bind)) != 0) {
		dfc_bind_pending = false;
	}
}

static void
dfc_qmi_receive(__unused void *context, uint32_t node, uint32_t port, const void *data, size_t length)
{
	const uint8_t *m = data;
	uint16_t msg, sz = 0;
	const uint8_t *res;
	if (node != dfc_node || port != dfc_port_number || length < 7) {
		return;
	}
	msg = (uint16_t)(m[3] | (m[4] << 8));
	if (m[0] == 4 && msg == QMI_DFC_FLOW_STATUS_IND) {
		dfc_ind_count++;
		if (dfc_ind_count <= 4) {
			tell("mpss: dfc: FLOW_STATUS_IND #%u (%zu bytes)\n", dfc_ind_count, length);
		}
		return;
	}
	res = qmi_tlv(m, length, 2, &sz);
	unsigned r = (res && sz >= 4) ? (unsigned)(res[0] | (res[1] << 8)) : 0xffffu;
	unsigned e = (res && sz >= 4) ? (unsigned)(res[2] | (res[3] << 8)) : 0xffffu;
	if (msg == QMI_DFC_BIND_CLIENT) {
		dfc_bind_pending = false;
		dfc_bound = (r == 0 && e == 0);
		tell("mpss: dfc: BIND_CLIENT answer result=%u error=%u\n", r, e);
		if (dfc_bound && !dfc_register_pending && !dfc_registered) {
			static const uint8_t reg[11] = { 0, 2, 0, QMI_DFC_INDICATION_REGISTER, 0, 4, 0, 0x10, 1, 0, 1 };
			dfc_register_pending = true;
			(void)qrtr_send(dfc_client_port, dfc_node, dfc_port_number, reg, sizeof(reg));
		}
	} else if (msg == QMI_DFC_INDICATION_REGISTER) {
		dfc_register_pending = false;
		dfc_registered = (r == 0 && e == 0);
		tell("mpss: dfc: INDICATION_REGISTER answer result=%u error=%u\n", r, e);
		if (dfc_registered) {
			static const uint8_t st[7] = { 0, 4, 0, QMI_DFC_GET_FLOW_STATUS, 0, 0, 0 };
			(void)qrtr_send(dfc_client_port, dfc_node, dfc_port_number, st, sizeof(st));
		}
	} else if (msg == QMI_DFC_GET_FLOW_STATUS) {
		tell("mpss: dfc: GET_FLOW_STATUS answer result=%u error=%u (%zu bytes)\n", r, e, length);
	}
}

static void
dfc_qmi_server(__unused void *context, bool arrived, uint32_t service, __unused uint32_t version,
    __unused uint32_t instance, uint32_t node, uint32_t port)
{
	if (service != QMI_DFC_SERVICE) {
		return;
	}
	if (arrived) {
		dfc_node = node;
		dfc_port_number = port;
		dfc_service_seen = true;
		tell("mpss: dfc: service 78 discovered at node %u port %u\n", node, port);

	} else if (node == dfc_node && port == dfc_port_number) {
		dfc_node = dfc_port_number = 0;
		dfc_service_seen = dfc_bound = dfc_registered = dfc_bind_pending = dfc_register_pending = false;
	}
}

static void
dfc_qmi_start(void)
{
	if (!option("modem_dfc")) {
		return;
	}
	if (dfc_client_port == NULL) {
		dfc_client_port = qrtr_open(dfc_qmi_receive, dfc_qmi_server, NULL);
		if (dfc_client_port != NULL) {
			qrtr_lookup(dfc_client_port, QMI_DFC_SERVICE, 1, 0);
		}
	}
}

static void
dfc_qmi_after_start(void)
{
	if (option("modem_dfc") && dfc_service_seen && !dfc_bound) {
		dfc_qmi_bind();
	}
}

static bool
ipa_qmi_start(void)
{
	if (option("modem_no_ipa_qmi")) {
		return false;
	}
	if (ipa_host_port == NULL) {
		ipa_host_port = qrtr_open(ipa_host_receive, NULL, NULL);
	}
	if (ipa_client_port == NULL) {
		ipa_client_port = qrtr_open(ipa_client_receive, ipa_client_server, NULL);
		if (ipa_client_port != NULL) {
			qrtr_lookup(ipa_client_port, IPA_QMI_SERVICE, 1, 2);
		}
		dfc_qmi_start();
	}
	ipa_driver_ready = ipa_indication_sent = ipa_indication_wanted = ipa_uc_ready = false;
	if (option("modem_ipa_install_ul")) {
		printf("mpss: ipa: UL installation requested; host %u client %u\n",
		    ipa_host_port != NULL, ipa_client_port != NULL);
	}
	return ipa_host_port != NULL && ipa_client_port != NULL;
}

static void
ipa_qmi_stop(void)
{
	if (ipa_host_port != NULL) {
		qrtr_close(ipa_host_port);
		ipa_host_port = NULL;
	}
	if (ipa_client_port != NULL) {
		qrtr_close(ipa_client_port);
		ipa_client_port = NULL;
	}
	ipa_modem_node = ipa_modem_port = 0;
}

/* ---- step 8: GLINK's queues, looked at -------------------------------------------------------------- */

static bool
step_queues(void)
{
	struct glink_message message;
	uint32_t head, tail;

	announce("find GLINK's descriptor and the two queues, and read what the modem has put into its own");
	if (!glink_find()) {
		printf("mpss: %u: GLINK's items are not all there, or not of a shape this knows (descriptor %#x, ours %#x of %u bytes, "
		    "the DSP's %#x of %u)\n", step, glink.descriptor, glink.ours, glink.ours_size, glink.theirs, glink.theirs_size);
		return false;
	}
	head = smem_word(glink.descriptor + GLINK_THEIR_HEAD);
	tail = smem_word(glink.descriptor + GLINK_THEIR_TAIL);
	printf("mpss: %u: our queue: %u bytes at %#lx, written to %#x, read by the DSP to %#x; the DSP's: %u bytes at %#lx, written "
	    "to %#x, read by us to %#x\n", step, glink.ours_size, smem_phys + glink.ours, smem_word(glink.descriptor + GLINK_OUR_HEAD),
	    smem_word(glink.descriptor + GLINK_OUR_TAIL), glink.theirs_size, smem_phys + glink.theirs, head, tail);
	for (uint32_t at = 0, shown = 0; at + sizeof(message) <= head && head < glink.theirs_size && tail == 0 && shown < 8; shown++) {
		char name[33] = "";
		uint32_t length = sizeof(message);

		glink_peek(&message, at, sizeof(message));
		if (message.command == GLINK_OPEN) {
			glink_peek(name, at + 8, message.param2 < 32 ? message.param2 : 32);
			length += message.param2;
		}
		printf("mpss: %u:   in the DSP's queue at %#x: %s %u %#x %s\n", step, at, glink_name(message.command), message.param1,
		    message.param2, name);
		if (message.command != GLINK_VERSION && message.command != GLINK_OPEN) {
			break;
		}
		at += (length + 7) & ~7u;
	}
	return true;
}

/* ---- step 9: GLINK, spoken -------------------------------------------------------------------------- */

static bool
step_link(void)
{
	thread_t thread;
	uint64_t began;

	if (!dsp_started || glink.descriptor == 0) {
		return false;
	}
	announce("take up GLINK with the modem: our version, then whatever its messages call for; a thread of ours listens "
	    "from here on, every millisecond");
	snprintf(last_write, sizeof(last_write), "step %u took up GLINK", step);
	if (!rmtfs_start()) {
		printf("mpss: %u: no port for the modem's file systems\n", step);
	}
	lck_mtx_lock(&glink_lock);
	glink.features = GLINK_INTENT_REUSE;
	glink.agreed = glink.broken = false;
	glink.said = glink.heard = 0;
	for (unsigned c = 0; c < CHANNELS; c++) {
		struct glink_channel *channel = &glink.channel[c];

		channel->asked = channel->acknowledged = channel->open = false;
		channel->theirs = channel->our_intent_count = 0;
		bzero(channel->their_intents, sizeof(channel->their_intents));
	}
	bzero(glink.others, sizeof(glink.others));
	glink.trace = 60;
	glink.up = true;
	qrtr_hellos = qrtr_in = qrtr_out = qrtr_lookups = 0;
	doorbell.since = began = now_us();
	glink_say(GLINK_VERSION, GLINK_VERSION_1, glink.features, NULL, 0);
	lck_mtx_unlock(&glink_lock);
	link_wanted = link_runs = true;
	if (kernel_thread_start(link_thread, NULL, &thread) != KERN_SUCCESS) {
		link_wanted = link_runs = false;
		printf("mpss: %u: no thread\n", step);
		return false;
	}
	link_thread_is = thread;
	thread_deallocate(thread);
	for (unsigned ms = 0; ms < 5000 && !glink.channel[CHANNEL_QRTR].open && !glink.broken; ms++) {
		sleep_ms(1);
	}
	sleep_ms(50);
	printf("mpss: %u: %llu ms after our version: versions %s (features %#x); the channel \"IPCRTR\" is %s; the modem also "
	    "opened \"%s\" \"%s\" \"%s\" \"%s\"\n", step, (now_us() - began) / 1000, glink.agreed ? "agreed" : "NOT AGREED", glink.features,
	    glink.channel[CHANNEL_QRTR].open ? "OPEN" : "NOT OPEN", glink.others[0], glink.others[1], glink.others[2], glink.others[3]);
	return glink.channel[CHANNEL_QRTR].open;
}

/* ---- step 10: QRTR ---------------------------------------------------------------------------------- */

static bool
step_qrtr(void)
{
	unsigned services = 0;

	if (!glink.channel[CHANNEL_QRTR].open) {
		return false;
	}
	PE_parse_boot_argn("modem_listen", &listen_seconds, sizeof(listen_seconds));
	announce("listen to QRTR on the channel: the DSP's hello (answered from the link's thread), and the services it tells of");
	for (unsigned ms = 0; ms < listen_seconds * 1000; ms++) {
		sleep_ms(1);
	}
	for (unsigned i = 0; i < sizeof(qrtr_servers) / sizeof(qrtr_servers[0]); i++) {
		services += qrtr_servers[i].there;
	}
	printf("mpss: %u: after %u s: %s; the DSP is node %u and has told of %u services; it looked for %u of ours; QRTR received %u "
	    "and sent %u datagrams\n", step, listen_seconds, qrtr_hellos ? "HELLO BOTH WAYS" : "NO HELLO FROM THE DSP", qrtr_peer,
	    services, qrtr_lookups, qrtr_in, qrtr_out);
	return qrtr_hellos != 0;
}

/* ---- step 11: the modem's services: online, and what the network says ------------------------------ */

/*
 * QMI, by hand: a message is a byte of flags (0 a request, 2 an answer, 4 a notice), a transaction
 * of two bytes, the message's number and the length of what follows, then TLVs (a type, a length
 * of two bytes, the value). The device management service (DMS, 2) is asked to put the modem
 * online -- message 0x2e, TLV 1 = 0 --: it starts in low power and stays there until somebody
 * does, which on Android is the RIL's first act. The network access service (NAS, 3) is then
 * asked, by hakios.nas.c, for the serving system (0x24: registered or not) and the signal (0x4f:
 * dBm, per radio); both are answers to questions, asked every second here and every two seconds
 * afterwards (modem=1), since no indication is asked for. What comes back is the kernel's to show:
 * sysctl kern.hakios.cellular_up, _registered, _bars, _dbm, _radio.
 */
#define QMI_DMS                 2
#define QMI_NAS                 3
#define DMS_SET_OPERATING_MODE  0x002e
#define DMS_GET_OPERATING_MODE  0x002d
#define DMS_ONLINE              0

static struct hakios_nas_client nas;
static bool nas_opened;
static struct hakios_qrtr_port *dms_port;
static uint32_t dms_node, dms_port_number;      /* where DMS is; 0: not seen */
static volatile uint32_t dms_answers;
static volatile uint32_t dms_result, dms_error;
static uint16_t dms_transaction;
static int cellular_up, cellular_registered, cellular_bars, cellular_dbm, cellular_radio;
static char cellular_operator[40];               /* "MCC MNC name" of the serving network; "" when none */
static char cellular_ip[20], cellular_gateway[20], cellular_dns[44];  /* the data session's addresses; "" until it is up */
static int cellular_data, cellular_mtu;         /* 1 once the data session is up */
static uint32_t nas_polls, nas_changes;

SYSCTL_DECL(_kern_hakios);
SYSCTL_INT(_kern_hakios, OID_AUTO, cellular_up, CTLFLAG_RD | CTLFLAG_LOCKED, &cellular_up, 0,
    "the modem runs and its network access service answers");
SYSCTL_INT(_kern_hakios, OID_AUTO, cellular_registered, CTLFLAG_RD | CTLFLAG_LOCKED, &cellular_registered, 0,
    "registered with a network");
SYSCTL_INT(_kern_hakios, OID_AUTO, cellular_bars, CTLFLAG_RD | CTLFLAG_LOCKED, &cellular_bars, 0, "signal, 0 to 4 bars");
SYSCTL_STRING(_kern_hakios, OID_AUTO, cellular_operator, CTLFLAG_RD | CTLFLAG_LOCKED, cellular_operator, 0,
    "the serving network: its name as the modem gives it; empty when none");
SYSCTL_INT(_kern_hakios, OID_AUTO, cellular_data, CTLFLAG_RD | CTLFLAG_LOCKED, &cellular_data, 0, "1: the data session is up");
SYSCTL_INT(_kern_hakios, OID_AUTO, cellular_mtu, CTLFLAG_RD | CTLFLAG_LOCKED, &cellular_mtu, 0, "the data session's MTU");
SYSCTL_STRING(_kern_hakios, OID_AUTO, cellular_ip, CTLFLAG_RD | CTLFLAG_LOCKED, cellular_ip, 0, "the data session's IPv4 address");
SYSCTL_STRING(_kern_hakios, OID_AUTO, cellular_gateway, CTLFLAG_RD | CTLFLAG_LOCKED, cellular_gateway, 0, "its gateway");
SYSCTL_STRING(_kern_hakios, OID_AUTO, cellular_dns, CTLFLAG_RD | CTLFLAG_LOCKED, cellular_dns, 0, "its DNS servers, space-separated");
SYSCTL_STRING(_kern_hakios, OID_AUTO, gps_status, CTLFLAG_RD | CTLFLAG_LOCKED,
    gps_loc_status_str, 0, "QMI_LOC GNSS status and latest fix");
SYSCTL_STRING(_kern_hakios, OID_AUTO, gps_nmea, CTLFLAG_RD | CTLFLAG_LOCKED,
    gps_loc_nmea_str, 0, "latest QMI_LOC NMEA sentence");
SYSCTL_INT(_kern_hakios, OID_AUTO, cellular_dbm, CTLFLAG_RD | CTLFLAG_LOCKED, &cellular_dbm, 0, "signal, dBm; 0: none read");
SYSCTL_INT(_kern_hakios, OID_AUTO, cellular_radio, CTLFLAG_RD | CTLFLAG_LOCKED, &cellular_radio, 0,
    "the radio (QMI NAS): 4 GSM, 5 UMTS, 8 LTE, 12 NR");

static int voice_last_result;
static int voice_autodial_enabled;
static int voice_late_enabled;
static bool voice_early_enabled;
static bool voice_late_opened;
static int voice_autoend_seconds = 40;
static bool voice_autodial_attempted;
static bool voice_autoend_done;
static uint64_t voice_autodial_at;

static void
voice_snapshot(const char *reason)
{
	struct smp2p words;
	uint32_t state = 0;

	if (dsp_words(&words)) {
		state = dsp_state(&words);
	}
	tell("mpss: voice snapshot: %s; SMP2P state=%#x\n", reason, state);
	hakios_ipa_crash_latch(reason);
}

static int
voice_sysctl_dial(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
	char number[81] = "";
	int changed = 0, error;

	error = sysctl_io_string(req, number, sizeof(number), 0, &changed);
	if (error != 0 || req->newptr == 0) {
		return error;
	}
	voice_last_result = hakios_voice_dial(number);
	bzero(number, sizeof(number));
	return voice_last_result;
}

static int
voice_sysctl_action(__unused struct sysctl_oid *oidp, __unused void *arg1, int action, struct sysctl_req *req)
{
	int call_id = 0, error;

	error = sysctl_io_number(req, call_id, sizeof(call_id), &call_id, NULL);
	if (error != 0 || req->newptr == 0) {
		return error;
	}
	if (call_id < 1 || call_id > 255) {
		return EINVAL;
	}
	voice_last_result = action == 1 ? hakios_voice_answer((uint8_t)call_id) : hakios_voice_end((uint8_t)call_id);
	return voice_last_result;
}

SYSCTL_PROC(_kern_hakios, OID_AUTO, voice_dial, CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, voice_sysctl_dial, "A", "write a phone number to dial; requires modem_voice_control=1");
SYSCTL_PROC(_kern_hakios, OID_AUTO, voice_answer, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 1, voice_sysctl_action, "I", "write a call ID to answer; requires modem_voice_control=1");
SYSCTL_PROC(_kern_hakios, OID_AUTO, voice_end, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 2, voice_sysctl_action, "I", "write a call ID to end; requires modem_voice_control=1");
SYSCTL_INT(_kern_hakios, OID_AUTO, voice_last_result, CTLFLAG_RD | CTLFLAG_LOCKED, &voice_last_result, 0,
    "result of the last Voice control request");

static const char *
radio_name(uint8_t radio)
{
	return radio == 4 ? "GSM" : radio == 5 ? "UMTS" : radio == 8 ? "LTE" : radio == 12 ? "NR" : "?";
}

/* A registration that was already up before our manual LTE request can
 * leave the modem's PDN state tied to the automatic attach. Only let the
 * IMS WDS state machine start after a registration that follows our own
 * manual request (and after a deregistration has been observed). */
static bool hakios_manual_lte_requested;
static bool hakios_manual_lte_dropped;
static bool hakios_manual_lte_registered;

static void wds_advance(void);
static volatile bool wds_registered;      /* NAS says the modem is registered (set by nas_changed) */
static void probe_dump(const char *who, const uint8_t *m, size_t length);

/*
 * Keep the user-visible copy in step with NAS.  The callback is delivered only when
 * a report changes, whereas the NAS poll which produces it runs on nas_thread.  Publish
 * both there and from the callback so the exported state cannot remain at its boot-time
 * zero after registration.  Some networks register without sending a name; give those
 * a name from the served PLMN instead of leaving the status bar with an empty string.
 */
static const char *
cellular_serving_name(const struct hakios_nas_state *state)
{
	if (state->operator_name[0]) return state->operator_name;
	if (state->mcc == 460) switch (state->mnc) {
	case 0: case 2: case 4: case 7: case 8: return "\xe4\xb8\xad\xe5\x9b\xbd\xe7\xa7\xbb\xe5\x8a\xa8";       /* 中国移动 */
	case 1: case 6: case 9: return "\xe4\xb8\xad\xe5\x9b\xbd\xe8\x81\x94\xe9\x80\x9a";                      /* 中国联通 */
	case 3: case 5: case 11: return "\xe4\xb8\xad\xe5\x9b\xbd\xe7\x94\xb5\xe4\xbf\xa1";                    /* 中国电信 */
	case 15: return "China Broadnet";
	case 20: return "China Railway";
	}
	return "";
}

static void
cellular_publish(const struct hakios_nas_state *state)
{
	const char *name = state->registered ? cellular_serving_name(state) : "";
	int registered = state->registered ? 1 : 0;
	int bars = state->registered ? state->bars : 0;
	int dbm = state->registered && state->has_signal ? state->dbm : 0;
	int radio = state->registered && state->has_signal ? state->radio_interface : 0;

	cellular_registered = registered;
	if (strncmp(cellular_operator, name, sizeof(cellular_operator)) != 0) {
		char copy[sizeof(cellular_operator)];
		snprintf(copy, sizeof(copy), "%s", name);
		memcpy(cellular_operator, copy, sizeof(copy));
	}
	cellular_bars = bars;
	cellular_dbm = dbm;
	cellular_radio = radio;
}

/* From the link's thread, when what NAS says has changed. */
static void
nas_changed(__unused void *context, const struct hakios_nas_state *state)
{
	nas_changes++;
	cellular_publish(state);
	wds_registered = state->registered;
	wds_advance();          /* bind once, start the session once registered, retry if refused */
	tell("mpss: nas: %s%s%s (%u-%u); signal %s%d dBm (%s): %u bars\n", state->registered ? "REGISTERED WITH A NETWORK" : "not registered",
	    state->operator_name[0] ? ", network " : "", state->operator_name, state->mcc, state->mnc,
	    state->has_signal ? "" : "none read, ", state->has_signal ? state->dbm : 0, radio_name(state->radio_interface), state->bars);
}

/* A datagram for our DMS port: the answer to our one question. From the link's thread. */
static void
dms_receive(__unused void *context, __unused uint32_t node, __unused uint32_t port, const void *data, size_t length)
{
	const uint8_t *m = data;
	uint32_t result = ~0u, error = ~0u;

	if (length < 7 || m[0] != 2) {
		return;
	}
	for (size_t at = 7; at + 3 <= length;) {
		uint16_t size = (uint16_t)(m[at + 1] | m[at + 2] << 8);

		if (m[at] == 2 && size == 4 && at + 7 <= length) {
			result = (uint32_t)(m[at + 3] | m[at + 4] << 8);
			error = (uint32_t)(m[at + 5] | m[at + 6] << 8);
		}
		at += 3 + size;
	}
	printf("mpss: dms: < message %#x, transaction %u: result %u, error %u\n", m[3] | m[4] << 8, m[1] | m[2] << 8, result, error);
	if ((m[3] | m[4] << 8) == DMS_GET_OPERATING_MODE) {
		/* the mode (TLV 1: 0 online, 1 low power, 3 offline, 6 persistent low power, 7 mode-only low power), why offline (TLV 0x10,
		 * bits: host image, PRI image, PRI version, memory full), and whether the hardware restricts it (TLV 0x11) */
		static const char *const modes[] = { "ONLINE", "LOW POWER", "factory test", "OFFLINE", "resetting", "shutting down",
			"PERSISTENT LOW POWER", "mode-only low power", "network test" };
		uint32_t mode = ~0u, reason = ~0u, restricted = ~0u;

		for (size_t at = 7; at + 3 <= length;) {
			uint16_t size = (uint16_t)(m[at + 1] | m[at + 2] << 8);

			if (at + 3 + size > length) {
				break;
			}
			if (m[at] == 1 && size >= 1) {
				mode = m[at + 3];
			} else if (m[at] == 0x10 && size >= 2) {
				reason = (uint32_t)(m[at + 3] | m[at + 4] << 8);
			} else if (m[at] == 0x11 && size >= 1) {
				restricted = m[at + 3];
			}
			at += 3 + size;
		}
		tell("mpss: dms: THE MODEM'S OPERATING MODE IS %u (%s); offline reason %#x%s; hardware restricted %u\n", mode,
		    mode < sizeof(modes) / sizeof(modes[0]) ? modes[mode] : "?", reason, reason == ~0u ? " (not told)" : "", restricted);
	}
	dms_result = result;
	dms_error = error;
	dms_answers++;
}

static void
dms_server(__unused void *context, bool arrived, uint32_t service, __unused uint32_t version, __unused uint32_t instance,
    uint32_t node, uint32_t port)
{
	if (service != QMI_DMS) {
		return;
	}
	if (arrived) {
		dms_node = node;
		dms_port_number = port;
	} else if (node == dms_node && port == dms_port_number) {
		dms_node = dms_port_number = 0;
	}
}

/* DMS, once it is there, asked to put the modem online, and its answer waited for. */
static bool
dms_set_mode(uint32_t mode)
{
	uint8_t request[11] = { 0, 0, 0, DMS_SET_OPERATING_MODE & 0xff, DMS_SET_OPERATING_MODE >> 8, 4, 0, 1, 1, 0, (uint8_t)mode };
	uint32_t before;
	int error;

	if (dms_port == NULL || dms_port_number == 0) {
		return false;
	}
	{
		/* first, what mode the modem is in and why (the answer is said by dms_receive()) */
		uint8_t question[7] = { 0, 0, 0, DMS_GET_OPERATING_MODE & 0xff, DMS_GET_OPERATING_MODE >> 8, 0, 0 };

		dms_transaction = (uint16_t)(dms_transaction + 1 == 0 ? 1 : dms_transaction + 1);
		question[1] = (uint8_t)dms_transaction;
		question[2] = (uint8_t)(dms_transaction >> 8);
		before = dms_answers;
		if (qrtr_send(dms_port, dms_node, dms_port_number, question, sizeof(question)) == 0) {
			for (unsigned ms = 0; ms < 3000 && dms_answers == before; ms++) {
				sleep_ms(1);
			}
		}
	}
	dms_transaction = (uint16_t)(dms_transaction + 1 == 0 ? 1 : dms_transaction + 1);
	request[1] = (uint8_t)dms_transaction;
	request[2] = (uint8_t)(dms_transaction >> 8);
	before = dms_answers;
	printf("mpss: %u: about to ask DMS (node %u port %u) for operating mode %u (0 online, 1 low power): message %#x\n", step, dms_node,
	    dms_port_number, mode, DMS_SET_OPERATING_MODE);
	snprintf(last_write, sizeof(last_write), "step %u asked the modem to go online", step);
	hold();
	error = qrtr_send(dms_port, dms_node, dms_port_number, request, sizeof(request));
	if (error != 0) {
		printf("mpss: %u: NOT SENT (%d)\n", step, error);
		return false;
	}
	for (unsigned ms = 0; ms < 5000 && dms_answers == before; ms++) {
		sleep_ms(1);
	}
	if (dms_answers == before) {
		printf("mpss: %u: DMS DOES NOT ANSWER within 5 s\n", step);
		return false;
	}
	tell("mpss: %u: mode %u: %s (result %u, error %u)\n", step, mode, dms_result == 0 ? "THE MODEM AGREES" : "THE MODEM REFUSES",
	    dms_result, dms_error);
	return dms_result == 0;
}

/*
 * Online. A modem that boots offline (as this one does) does not go straight online: Qualcomm's
 * allow offline -> low power -> online (ModemManager and qmicli users meet the same refusal, error
 * 52, and go the long way), so that is tried when the short way is refused.
 */
static bool
dms_online(void)
{
	if (dms_set_mode(DMS_ONLINE)) {
		return true;
	}
	if (dms_error == 52 && dms_set_mode(1)) {
		sleep_ms(2000);
		return dms_set_mode(DMS_ONLINE);
	}
	return false;
}

/*
 * ---- the data session (QMI WDS, service 1) ----
 *
 * Once NAS says the modem is registered, a packet data session is started (Start Network
 * Interface 0x20: IPv4, the SIM's default profile -- what Android does for the default APN) and
 * its settings asked for (Get Current Settings 0x2d: the address, gateway, netmask, DNS, MTU),
 * which go to the log and to sysctl kern.hakios.cellular_ip, _gateway, _dns, _mtu, _data. The
 * packets themselves need the IPA's endpoints for the application processor, which is the next
 * step (the modem's side of the session is independent of them). modem_data=0: not started;
 * modem_apn=NAME: a session to that APN instead of the default profile.
 */
static bool keep;                       /* (defined below: the DSP and the link stay up with modem=1) */
#define QMI_WDS                 0x01
#define WDS_START_NETWORK_INTERFACE 0x0020
#define WDS_GET_CURRENT_SETTINGS 0x002d
#define WDS_BIND_MUX_DATA_PORT  0x00a2
#define WDS_SET_IP_FAMILY       0x004d
#define WDS_GET_PROFILE_SETTINGS 0x002b
#define QMI_WDA                 0x1a
#define WDA_SET_DATA_FORMAT     0x0020
#define QMI_DPM                 0x2f            /* Data Port Mapper */
#define DPM_OPEN_PORT           0x0020
#define DATA_ENDPOINT_EMBEDDED  4               /* the IPA, "interface" 1: where the packets of this session go (as ModemManager binds it) */
#define DATA_ENDPOINT_INTERFACE 1
#define DATA_MUX                1               /* the QMAP mux id (hakios.cell.c carries mux 1) */
static struct hakios_qrtr_port *wds_port, *wda_port, *dpm_port;
static uint32_t wds_node, wds_port_number, wda_node, wda_port_number, dpm_node, dpm_port_number;
static volatile bool wds_started, wds_up, wds_bound, wda_set;
static volatile bool dpm_done, dpm_open, wda_sent, wda_done;  /* the port mapped, the data format asked and answered */
static uint64_t data_setup_began;       /* when WDS was first seen: the mapping and the format get 20 s before the bind goes ahead */
static volatile bool wds_bind_sent, wds_start_pending;
static uint64_t wds_last_try;           /* when the bind or the session was last sent, for the retry */
static uint32_t wds_handle;
static struct hakios_qrtr_port *ims_wds_port;
static uint32_t ims_wds_node, ims_wds_port_number, ims_wds_transaction, ims_wds_pending_transaction, ims_wds_handle;
static uint16_t ims_wds_pending_message;
static bool ims_pdn_enabled, ims_wds_bound, ims_subscription_bound, ims_family_set, ims_start_pending, ims_settings_pending, ims_stop_done, ims_failed;
static bool ims_throttle_checked;
static bool ims_vendor_probe_enabled, ims_vendor_probe_done;
static uint32_t ims_vendor_probe_mode;
static unsigned ims_vendor_probe_stage;
static uint32_t ims_mux_id = HAKIOS_IMS_MUX;
static uint32_t ims_android_replay;
static unsigned ims_replay_step;
static uint32_t ims_family_preference, ims_modify_profile;
static char ims_apn[64];
static bool ims_profile_written;
static unsigned ims_profile_attempts;
static unsigned ims_start_attempts;
static uint64_t ims_not_before;
static uint32_t ims_profile_index = 2;
static uint64_t ims_last_try, ims_ready_since;
static int ims_ready, ims_result, ims_error, ims_family;
static int ims_last_call_end, ims_last_verbose_type, ims_last_verbose_reason;
static uint32_t ims_ipv4, ims_mtu;
static bool ims_ipv6;
static char ims_ip_string[64], ims_pcscf[256];
static struct hakios_qrtr_port *pdc_port;
static uint32_t pdc_node, pdc_port_number, pdc_transaction, pdc_pending_transaction, pdc_token = 1;
static uint64_t pdc_last_try;
static uint16_t pdc_pending_message;
static bool pdc_done;
static uint8_t pdc_active[64];
static unsigned pdc_active_size;
static char pdc_active_string[129], pdc_description[128];
static int pdc_version;
static LCK_MTX_DECLARE(profile_lock, &mpss_lock_group);
static struct hakios_qrtr_port *profile_port;
static uint32_t profile_node, profile_port_number, profile_transaction, profile_pending_transaction;
static bool profile_query_enabled, profile_done, profile_use_default;
static volatile bool profile_ready;
static char profile_name[128], profile_apn[128];
static int profile_type, profile_index = 2, profile_pdp_type, profile_result, profile_error;
static void profile_receive(__unused void *context, __unused uint32_t node, __unused uint32_t port, const void *data, size_t length);
static void profile_server(__unused void *context, bool arrived, uint32_t service, __unused uint32_t version, __unused uint32_t instance,
    uint32_t node, uint32_t port);
static void profile_open(void);
static void profile_close(void);
static void profile_send(void);
static void pdc_receive(__unused void *context, __unused uint32_t node, __unused uint32_t port, const void *data, size_t length);
static void pdc_server(__unused void *context, bool arrived, uint32_t service, __unused uint32_t version, __unused uint32_t instance,
    uint32_t node, uint32_t port);
static void pdc_send_selected(void);
static void pdc_close(void);
static void wds_send_start(void);
static void ims_wds_receive(__unused void *context, __unused uint32_t node, __unused uint32_t port, const void *data, size_t length);
static void ims_wds_server(__unused void *context, bool arrived, uint32_t service, __unused uint32_t version, __unused uint32_t instance,
    uint32_t node, uint32_t port);
static void ims_wds_advance(void);
static void ims_wds_close(void);

SYSCTL_INT(_kern_hakios, OID_AUTO, cellular_ims_ready, CTLFLAG_RD | CTLFLAG_LOCKED, &ims_ready, 0,
    "1: the dedicated IMS PDN has an address and P-CSCF");
SYSCTL_STRING(_kern_hakios, OID_AUTO, cellular_ims_pcscf, CTLFLAG_RD | CTLFLAG_LOCKED, ims_pcscf, 0,
    "the IMS PDN P-CSCF address or FQDN; empty when unavailable");
SYSCTL_STRING(_kern_hakios, OID_AUTO, cellular_ims_ip, CTLFLAG_RD | CTLFLAG_LOCKED, ims_ip_string, 0,
    "the IMS PDN address; empty when unavailable");
SYSCTL_INT(_kern_hakios, OID_AUTO, cellular_ims_family, CTLFLAG_RD | CTLFLAG_LOCKED, &ims_family, 0,
    "the granted IMS PDN IP family");
SYSCTL_INT(_kern_hakios, OID_AUTO, cellular_ims_result, CTLFLAG_RD | CTLFLAG_LOCKED, &ims_result, 0,
    "result of the last IMS WDS operation");
SYSCTL_INT(_kern_hakios, OID_AUTO, cellular_ims_error, CTLFLAG_RD | CTLFLAG_LOCKED, &ims_error, 0,
    "error of the last IMS WDS operation");
SYSCTL_STRING(_kern_hakios, OID_AUTO, cellular_mcfg_active, CTLFLAG_RD | CTLFLAG_LOCKED, pdc_active_string, 0,
    "the modem-selected software MCFG ID; empty when unknown");
SYSCTL_STRING(_kern_hakios, OID_AUTO, cellular_mcfg_description, CTLFLAG_RD | CTLFLAG_LOCKED, pdc_description, 0,
    "the modem-selected software MCFG description; empty when unknown");
SYSCTL_INT(_kern_hakios, OID_AUTO, cellular_mcfg_version, CTLFLAG_RD | CTLFLAG_LOCKED, &pdc_version, 0,
    "the modem-selected software MCFG version");
SYSCTL_STRING(_kern_hakios, OID_AUTO, cellular_ims_profile_name, CTLFLAG_RD | CTLFLAG_LOCKED, profile_name, 0,
    "the stored 3GPP profile name; empty when unknown");
SYSCTL_STRING(_kern_hakios, OID_AUTO, cellular_ims_profile_apn, CTLFLAG_RD | CTLFLAG_LOCKED, profile_apn, 0,
    "the stored 3GPP profile APN; empty when unknown");
SYSCTL_INT(_kern_hakios, OID_AUTO, cellular_ims_profile_type, CTLFLAG_RD | CTLFLAG_LOCKED, &profile_type, 0,
    "the queried WDS profile type; zero is 3GPP");
SYSCTL_INT(_kern_hakios, OID_AUTO, cellular_ims_profile_index, CTLFLAG_RD | CTLFLAG_LOCKED, &profile_index, 0,
    "the queried WDS profile index");
SYSCTL_INT(_kern_hakios, OID_AUTO, cellular_ims_profile_pdp_type, CTLFLAG_RD | CTLFLAG_LOCKED, &profile_pdp_type, 0,
    "the stored PDP type: 0 IPv4, 2 IPv6, 3 IPv4v6");
SYSCTL_INT(_kern_hakios, OID_AUTO, cellular_ims_profile_result, CTLFLAG_RD | CTLFLAG_LOCKED, &profile_result, 0,
    "result of the read-only profile query");
SYSCTL_INT(_kern_hakios, OID_AUTO, cellular_ims_profile_error, CTLFLAG_RD | CTLFLAG_LOCKED, &profile_error, 0,
    "error of the read-only profile query");

/*
 * Before the session, the modem is told where its data goes and how it is framed, in the order
 * ModemManager follows for a modem behind the IPA (its port for the "ipa" network driver):
 *
 *   1. DPM Open Port (Data Port Mapper, service 0x2f, 0x20): the hardware data port -- the embedded
 *      endpoint, interface 1, and the IPA endpoints it runs on. The modem's receiving end is our
 *      transmit endpoint (2) and its transmitting end our receive endpoint (16), which is how Linux
 *      exports them (ipa_sysfs.c: modem/tx_endpoint_id, rx_endpoint_id) and MM hands them over.
 *      Without this the modem knows no embedded port: WDA answers InvalidOperation, the mux bind
 *      Internal, the session InvalidOperation -- what cycles 38 to 41 got.
 *   2. WDA Set Data Format (0x1a, 0x20) on that port: raw IP in QMAP (v1: no checksum headers, as
 *      hakios.ipa.c programs the endpoints), at most 16 packets or 14 KB per downlink aggregate.
 *   3. WDS Bind Mux Data Port, Set IP Family, Start Network Interface: wds_advance() below.
 *
 * Each step goes on when the one before has been answered, or after 20 s without an answer.
 * modem_dpm_off=1 / modem_wda_off=1: those steps left out.
 */
static void
wda_send_format(void)
{
	/* raw IP, QMAP both ways, downlink at most 16 packets or 14 KB per aggregate, on the embedded port */
	uint8_t request[7 + 4 + 7 + 7 + 7 + 7 + 7 + 11] = { 0, 0x43, 0, WDA_SET_DATA_FORMAT & 0xff, WDA_SET_DATA_FORMAT >> 8, 0, 0 };
	uint32_t qos = 0;
	unsigned at = 7;

	if (wda_sent || wda_port == NULL || wda_port_number == 0) {
		return;
	}
	wda_sent = true;
	PE_parse_boot_argn("modem_wda_qos", &qos, sizeof(qos));
	if (qos) {
		request[at++] = 0x10;
		request[at++] = 1;
		request[at++] = 0;
		request[at++] = 1;
	}
	at += qmi_put_u32(request + at, 0x11, 2);
	at += qmi_put_u32(request + at, 0x12, 5);
	at += qmi_put_u32(request + at, 0x13, 5);
	at += qmi_put_u32(request + at, 0x15, 16);
	at += qmi_put_u32(request + at, 0x16, 0x3800);
	at += qmi_put_pair(request + at, 0x17, DATA_ENDPOINT_EMBEDDED, DATA_ENDPOINT_INTERFACE);
	request[5] = (uint8_t)(at - 7);
	request[6] = (uint8_t)((at - 7) >> 8);
	tell("mpss: wda: about to set the data format of the embedded port: raw IP in QMAP, no checksum offload, QoS %u\n", qos);
	qrtr_send(wda_port, wda_node, wda_port_number, request, at);
}

static void
wda_receive(__unused void *context, __unused uint32_t node, __unused uint32_t port, const void *data, size_t length)
{
	const uint8_t *m = data;
	uint16_t size = 0;
	const uint8_t *v;
	uint32_t result = ~0u, error = ~0u, link = 0, ul = 0, dl = 0;

	if (length < 7 || m[0] != 2 || (uint16_t)(m[3] | m[4] << 8) != WDA_SET_DATA_FORMAT) {
		return;
	}
	probe_dump("wda", m, length);
	if ((v = qmi_tlv(m, length, 2, &size)) != NULL && size >= 4) {
		result = (uint32_t)(v[0] | v[1] << 8);
		error = (uint32_t)(v[2] | v[3] << 8);
	}
	if ((v = qmi_tlv(m, length, 0x11, &size)) != NULL && size >= 4) { link = (uint32_t)(v[0] | v[1] << 8 | v[2] << 16 | v[3] << 24); }
	if ((v = qmi_tlv(m, length, 0x12, &size)) != NULL && size >= 4) { ul = (uint32_t)(v[0] | v[1] << 8 | v[2] << 16 | v[3] << 24); }
	if ((v = qmi_tlv(m, length, 0x13, &size)) != NULL && size >= 4) { dl = (uint32_t)(v[0] | v[1] << 8 | v[2] << 16 | v[3] << 24); }
	wda_set = result == 0;
	wda_done = true;
	tell("mpss: wda: THE DATA FORMAT %s: result %u error %u; link layer %u (2: raw IP), aggregation up %u down %u (5: QMAP)\n",
	    result == 0 ? "IS SET" : "IS REFUSED", result, error, link, ul, dl);
	wds_advance();
}

static void
wda_server(__unused void *context, bool arrived, uint32_t service, __unused uint32_t version, __unused uint32_t instance, uint32_t node,
    uint32_t port)
{
	if (service != QMI_WDA) {
		return;
	}
	if (arrived) {
		wda_node = node;
		wda_port_number = port;
		if (dpm_done || option("modem_dpm_off")) {
			wda_send_format();
		}
	} else if (node == wda_node && port == wda_port_number) {
		wda_node = wda_port_number = 0;
	}
}

static void
dpm_receive(__unused void *context, __unused uint32_t node, __unused uint32_t port, const void *data, size_t length)
{
	const uint8_t *m = data;
	uint16_t size = 0;
	const uint8_t *v;
	uint32_t result = ~0u, error = ~0u;

	if (length < 7 || m[0] != 2 || (uint16_t)(m[3] | m[4] << 8) != DPM_OPEN_PORT) {
		return;
	}
	probe_dump("dpm", m, length);
	if ((v = qmi_tlv(m, length, 2, &size)) != NULL && size >= 4) {
		result = (uint32_t)(v[0] | v[1] << 8);
		error = (uint32_t)(v[2] | v[3] << 8);
	}
	dpm_open = result == 0;
	dpm_done = true;
	tell("mpss: dpm: THE EMBEDDED DATA PORT %s: result %u error %u\n", dpm_open ? "IS OPEN" : "IS NOT OPENED", result, error);
	wda_send_format();
}

static void
dpm_server(__unused void *context, bool arrived, uint32_t service, __unused uint32_t version, __unused uint32_t instance, uint32_t node,
    uint32_t port)
{
	if (service != QMI_DPM) {
		return;
	}
	if (arrived) {
		uint32_t to_modem = 2, from_modem = 16;
		/* TLV 0x11, the hardware data ports: a one-byte count, then per port the endpoint type, the interface
		 * number, the modem's receiving endpoint (ours that sends) and its transmitting one (ours that receives) */
		uint8_t request[7 + 3 + 1 + 16] = { 0, 0x45, 0, DPM_OPEN_PORT & 0xff, DPM_OPEN_PORT >> 8, 20, 0, 0x11, 17, 0, 1 };
		unsigned at = 11;

		hakios_ipa_modem_endpoints(&to_modem, &from_modem);
		dpm_node = node;
		dpm_port_number = port;
#define PUT32(x) do { request[at++] = (uint8_t)(x); request[at++] = (uint8_t)((x) >> 8); request[at++] = (uint8_t)((x) >> 16); request[at++] = (uint8_t)((x) >> 24); } while (0)
		PUT32(DATA_ENDPOINT_EMBEDDED);
		PUT32(DATA_ENDPOINT_INTERFACE);
		PUT32(to_modem);
		PUT32(from_modem);
#undef PUT32
		tell("mpss: dpm: about to open the embedded data port (interface %u, the modem receives on IPA endpoint %u and sends on %u)\n",
		    DATA_ENDPOINT_INTERFACE, to_modem, from_modem);
		qrtr_send(dpm_port, node, port, request, sizeof(request));
	} else if (node == dpm_node && port == dpm_port_number) {
		dpm_node = dpm_port_number = 0;
	}
}

static void
ip4_string(char *to, size_t size, uint32_t address)
{
	snprintf(to, size, "%u.%u.%u.%u", address >> 24, (address >> 16) & 0xff, (address >> 8) & 0xff, address & 0xff);
}

void
hakios_wds_stats_request(void)
{
	uint8_t request[14] = { 0, 0x24, 0, 0x24, 0, 7, 0, 0x01, 4, 0, 0xff, 0, 0, 0 };

	if (wds_port == NULL || wds_port_number == 0) {
		return;
	}
	printf("mpss: wds: packet statistics requested\n");
	qrtr_send(wds_port, wds_node, wds_port_number, request, sizeof(request));
}

static void
wds_receive(__unused void *context, __unused uint32_t node, __unused uint32_t port, const void *data, size_t length)
{
	const uint8_t *m = data;
	uint16_t size = 0, message;
	const uint8_t *v;

	if (length < 7) {
		return;
	}
	probe_dump("wds", m, length);
	message = (uint16_t)(m[3] | m[4] << 8);
	if (profile_use_default && m[0] == 2 && message == WDS_GET_PROFILE_SETTINGS) {
		profile_receive(context, node, port, data, length);
		return;
	}
	if (m[0] == 2 && message == WDS_START_NETWORK_INTERFACE) {
		uint32_t result = ~0u, error = ~0u, reason = ~0u;

		if ((v = qmi_tlv(m, length, 2, &size)) != NULL && size >= 4) {
			result = (uint32_t)(v[0] | v[1] << 8);
			error = (uint32_t)(v[2] | v[3] << 8);
		}
		if ((v = qmi_tlv(m, length, 0x10, &size)) != NULL && size >= 2) {
			reason = (uint32_t)(v[0] | v[1] << 8);
		}
		if (result == 0 && (v = qmi_tlv(m, length, 0x01, &size)) != NULL && size >= 4) {
			uint8_t ask[14] = { 0, 0x42, 0, WDS_GET_CURRENT_SETTINGS & 0xff, WDS_GET_CURRENT_SETTINGS >> 8, 7, 0, 0x10, 4, 0,
					    0x10, 0xa3, 0, 0 };      /* DNS, the address, the gateway, the MTU, the IP family */

			wds_handle = (uint32_t)(v[0] | v[1] << 8 | v[2] << 16 | v[3] << 24);
			tell("mpss: wds: THE DATA SESSION IS STARTED (handle %#x); its settings asked for\n", wds_handle);
			qrtr_send(wds_port, wds_node, wds_port_number, ask, sizeof(ask));
		} else {
			tell("mpss: wds: the data session is refused for now: result %u, error %u%s, call end reason %u (will retry)\n",
			    result, error, error == 70 ? " (invalid operation: the packet domain is not attached yet)" : "", reason);
			wds_start_pending = false;      /* retried by wds_advance() after a few seconds */
			wds_last_try = now_us();
		}
	} else if (m[0] == 2 && message == WDS_BIND_MUX_DATA_PORT) {
		uint32_t result = ~0u, error = ~0u;

		if ((v = qmi_tlv(m, length, 2, &size)) != NULL && size >= 4) {
			result = (uint32_t)(v[0] | v[1] << 8);
			error = (uint32_t)(v[2] | v[3] << 8);
		}
		wds_bound = result == 0;
		tell("mpss: wds: the client %s to mux %u of the embedded port (result %u, error %u); the session waits for registration%s\n",
		    wds_bound ? "is bound" : "IS NOT BOUND", DATA_MUX, result, error, wds_bound ? "" : " (started all the same)");
		{
			/* the client's IP family: IPv4 (WDS Set IP Family 0x4d), as MM does before starting */
			uint8_t family[11] = { 0, 0x46, 0, WDS_SET_IP_FAMILY & 0xff, WDS_SET_IP_FAMILY >> 8, 4, 0, 0x01, 1, 0, 4 };

			qrtr_send(wds_port, wds_node, wds_port_number, family, sizeof(family));
		}
		wds_last_try = now_us();        /* give the session a moment after the bind */
		wds_advance();
	} else if (m[0] == 2 && message == WDS_SET_IP_FAMILY) {
		uint32_t result = ~0u, error = ~0u;

		if ((v = qmi_tlv(m, length, 2, &size)) != NULL && size >= 4) {
			result = (uint32_t)(v[0] | v[1] << 8);
			error = (uint32_t)(v[2] | v[3] << 8);
		}
		tell("mpss: wds: the IP family (IPv4) %s (result %u, error %u)\n", result == 0 ? "is set" : "is not set", result, error);
	} else if (m[0] == 2 && message == WDS_GET_CURRENT_SETTINGS) {
		uint32_t ip = 0, gw = 0, mask = 0, dns1 = 0, dns2 = 0, mtu = 0;
		char a[20], g[20], d1[20], d2[20], mk[20];

		if ((v = qmi_tlv(m, length, 0x1e, &size)) != NULL && size >= 4) { ip = (uint32_t)(v[0] | v[1] << 8 | v[2] << 16 | v[3] << 24); }
		if ((v = qmi_tlv(m, length, 0x20, &size)) != NULL && size >= 4) { gw = (uint32_t)(v[0] | v[1] << 8 | v[2] << 16 | v[3] << 24); }
		if ((v = qmi_tlv(m, length, 0x21, &size)) != NULL && size >= 4) { mask = (uint32_t)(v[0] | v[1] << 8 | v[2] << 16 | v[3] << 24); }
		if ((v = qmi_tlv(m, length, 0x15, &size)) != NULL && size >= 4) { dns1 = (uint32_t)(v[0] | v[1] << 8 | v[2] << 16 | v[3] << 24); }
		if ((v = qmi_tlv(m, length, 0x16, &size)) != NULL && size >= 4) { dns2 = (uint32_t)(v[0] | v[1] << 8 | v[2] << 16 | v[3] << 24); }
		if ((v = qmi_tlv(m, length, 0x29, &size)) != NULL && size >= 4) { mtu = (uint32_t)(v[0] | v[1] << 8 | v[2] << 16 | v[3] << 24); }
		ip4_string(a, sizeof(a), ip);
		ip4_string(g, sizeof(g), gw);
		ip4_string(mk, sizeof(mk), mask);
		ip4_string(d1, sizeof(d1), dns1);
		ip4_string(d2, sizeof(d2), dns2);
		if (ip != 0) {
			snprintf(cellular_ip, sizeof(cellular_ip), "%s", a);
			snprintf(cellular_gateway, sizeof(cellular_gateway), "%s", g);
			snprintf(cellular_dns, sizeof(cellular_dns), "%s%s%s", dns1 ? d1 : "", dns1 && dns2 ? " " : "", dns2 ? d2 : "");
			cellular_mtu = (int)mtu;
			cellular_data = 1;
			wds_up = true;
			dfc_qmi_after_start();
			if (profile_use_default) {
				lck_mtx_lock(&profile_lock);
				profile_ready = true;
				lck_mtx_unlock(&profile_lock);
				profile_send();
			}
		}
		tell("mpss: wds: THE DATA SESSION'S SETTINGS: address %s, gateway %s, netmask %s, DNS %s %s, MTU %u\n", a, g, mk, d1, d2, mtu);
		if (ip != 0) {
			hakios_cell_session(true, ip, mask, gw, dns1, dns2, mtu);   /* en1 (hakios.cell.c) */
		}
	} else if (m[0] == 2 && message == 0x24) {
		uint32_t tx_packets = 0, rx_packets = 0, tx_errors = 0, rx_errors = 0;
		uint32_t tx_dropped = 0, rx_dropped = 0;
		uint64_t tx_bytes = 0, rx_bytes = 0;

		if ((v = qmi_tlv(m, length, 0x10, &size)) != NULL && size >= 4) tx_packets = (uint32_t)(v[0] | v[1] << 8 | v[2] << 16 | v[3] << 24);
		if ((v = qmi_tlv(m, length, 0x11, &size)) != NULL && size >= 4) rx_packets = (uint32_t)(v[0] | v[1] << 8 | v[2] << 16 | v[3] << 24);
		if ((v = qmi_tlv(m, length, 0x12, &size)) != NULL && size >= 4) tx_errors = (uint32_t)(v[0] | v[1] << 8 | v[2] << 16 | v[3] << 24);
		if ((v = qmi_tlv(m, length, 0x13, &size)) != NULL && size >= 4) rx_errors = (uint32_t)(v[0] | v[1] << 8 | v[2] << 16 | v[3] << 24);
		if ((v = qmi_tlv(m, length, 0x1d, &size)) != NULL && size >= 4) tx_dropped = (uint32_t)(v[0] | v[1] << 8 | v[2] << 16 | v[3] << 24);
		if ((v = qmi_tlv(m, length, 0x1e, &size)) != NULL && size >= 4) rx_dropped = (uint32_t)(v[0] | v[1] << 8 | v[2] << 16 | v[3] << 24);
		if ((v = qmi_tlv(m, length, 0x19, &size)) != NULL && size >= 8) {
			for (unsigned i = 0; i < 8; i++) tx_bytes |= (uint64_t)v[i] << (8 * i);
		}
		if ((v = qmi_tlv(m, length, 0x1a, &size)) != NULL && size >= 8) {
			for (unsigned i = 0; i < 8; i++) rx_bytes |= (uint64_t)v[i] << (8 * i);
		}
		tell("mpss: wds: PACKET STATISTICS: TX %u packets/%llu bytes, RX %u packets/%llu bytes, errors %u/%u, dropped %u/%u\n",
		    tx_packets, (unsigned long long)tx_bytes, rx_packets, (unsigned long long)rx_bytes,
		    tx_errors, rx_errors, tx_dropped, rx_dropped);
		{
			char ipa_line[320];

			hakios_ipa_status(ipa_line, sizeof(ipa_line));
			tell("mpss: ipa: %s\n", ipa_line);
		}
		if (option("modem_ipa_table_dump")) {
			ipa_tables_dump("after packet statistics");
		}
	}
}

static void
wds_server(__unused void *context, bool arrived, uint32_t service, __unused uint32_t version, __unused uint32_t instance, uint32_t node,
    uint32_t port)
{
	if (service != QMI_WDS) {
		return;
	}
	if (arrived) {
		wds_node = node;
		wds_port_number = port;
	} else if (node == wds_node && port == wds_port_number) {
		wds_node = wds_port_number = 0;
	}
}

static void
pdc_open(void)
{
	uint32_t query = 0;

	PE_parse_boot_argn("modem_pdc_query", &query, sizeof(query));
	if (query != 0 && pdc_port == NULL && mcfg_seen && nas.connected && nas.state.registered) {
		pdc_port = qrtr_open(pdc_receive, pdc_server, NULL);
		if (pdc_port != NULL) {
			int lookup_error = qrtr_lookup(pdc_port, 0x24, 0, 0);
			tell("mpss: pdc: opened QRTR port %u for the selected-config service (lookup %d)\n", pdc_port->number, lookup_error);
		} else {
			tell("mpss: pdc: no free QRTR port for the selected-config service\n");
		}
	}
}

static void
profile_send(void)
{
	uint8_t request[12] = { 0, 0, 0, WDS_GET_PROFILE_SETTINGS & 0xff, WDS_GET_PROFILE_SETTINGS >> 8,
	    5, 0, 0x01, 2, 0, 0, 2 };
	uint16_t transaction;
	uint8_t type;
	struct hakios_qrtr_port *port;
	uint32_t node, remote;

	lck_mtx_lock(&profile_lock);
	if (!profile_query_enabled || !profile_ready || profile_done || profile_pending_transaction != 0 ||
	    (profile_use_default ? (!wds_up || wds_port == NULL || wds_port_number == 0) :
	        (profile_port == NULL || profile_port_number == 0))) {
		lck_mtx_unlock(&profile_lock);
		return;
	}
	transaction = (uint16_t)(profile_transaction + 1 == 0 ? 1 : profile_transaction + 1);
	profile_transaction = profile_pending_transaction = transaction;
	type = (uint8_t)profile_type;
	profile_result = profile_error = ~0u;
	port = profile_use_default ? wds_port : profile_port;
	node = profile_use_default ? wds_node : profile_node;
	remote = profile_use_default ? wds_port_number : profile_port_number;
	lck_mtx_unlock(&profile_lock);
	request[1] = (uint8_t)transaction;
	request[2] = (uint8_t)(transaction >> 8);
	request[10] = type;
	request[11] = (uint8_t)profile_index;
	if (qrtr_send(port, node, remote, request, sizeof(request)) != 0) {
		lck_mtx_lock(&profile_lock);
		if (profile_pending_transaction == transaction) {
			profile_pending_transaction = 0;
		}
		lck_mtx_unlock(&profile_lock);
		tell("mpss: wds: Profile %d query send failed\n", profile_index);
	}
}

static void
profile_open(void)
{
	uint32_t query = 0;

	PE_parse_boot_argn("modem_wds_profile_query", &query, sizeof(query));
	profile_query_enabled = query != 0;
	profile_use_default = query == 2;
	PE_parse_boot_argn("modem_wds_profile_index", &profile_index, sizeof(profile_index));
	if (profile_index == 0) PE_parse_boot_argn("modem_ims_profile", &profile_index, sizeof(profile_index));
	profile_ready = false;
	profile_type = 0;
	if (profile_query_enabled && !profile_use_default && profile_port == NULL) {
		profile_port = qrtr_open(profile_receive, profile_server, NULL);
		if (profile_port != NULL) {
			int error = qrtr_lookup(profile_port, QMI_WDS, 0, 0);

			tell("mpss: wds: read-only Profile %d query enabled on port %u; lookup result %d\n",
			    profile_index, profile_port->number, error);
		}
	} else if (profile_query_enabled) {
		tell("mpss: wds: read-only Profile %d query will use the bound default WDS client\n", profile_index);
	}
}

static void
wds_open(void)
{
	if (wds_port == NULL && !option("modem_data_off")) {
		wds_port = qrtr_open(wds_receive, wds_server, NULL);
		if (wds_port != NULL) {
			qrtr_lookup(wds_port, QMI_WDS, 0, 0);
		}
	}
	{
		uint32_t ims = 0;

		uint32_t ims_mux_arg = 0;
		PE_parse_boot_argn("modem_ims_pdn", &ims, sizeof(ims));
		PE_parse_boot_argn("modem_ims_android_replay", &ims_android_replay, sizeof(ims_android_replay));
		ims_pdn_apn_type = (ims == 2);
		if (ims_pdn_apn_type) {
			ims_mux_id = 2;
			ims_family_preference = 6;
			ims_throttle_checked = true;
		}
		if (PE_parse_boot_argn("modem_ims_mux", &ims_mux_arg, sizeof(ims_mux_arg)) && ims_mux_arg >= 1 && ims_mux_arg <= 8) {
			ims_mux_id = ims_mux_arg;
		}
		PE_parse_boot_argn("modem_ims_family", &ims_family_preference, sizeof(ims_family_preference));
		PE_parse_boot_argn("modem_ims_profile", &ims_profile_index, sizeof(ims_profile_index));
		PE_parse_boot_argn("modem_ims_apn", ims_apn, sizeof(ims_apn));
		PE_parse_boot_argn("modem_ims_modify", &ims_modify_profile, sizeof(ims_modify_profile));
		ims_pdn_enabled = ims != 0;
		{
			uint32_t dcm_bearer = 0;

			PE_parse_boot_argn("modem_ims_dcm_bearer", &dcm_bearer, sizeof(dcm_bearer));
			ims_dcm_bearer_required = dcm_bearer != 0;
			tell("mpss: ims: options requested=%u enabled=%u family=%u DCM-driven IMS bearer gate=%u\n",
			    ims, ims_pdn_enabled ? 1u : 0u, ims_family_preference, ims_dcm_bearer_required ? 1u : 0u);
		}
		ims_vendor_probe_mode = 0;
		PE_parse_boot_argn("modem_ims_vendor_probe", &ims_vendor_probe_mode, sizeof(ims_vendor_probe_mode));
		ims_vendor_probe_enabled = ims_vendor_probe_mode != 0;
		ims_vendor_probe_done = false;
		ims_vendor_probe_stage = 0;
		if (ims_pdn_enabled && ims_wds_port == NULL && !option("modem_data_off")) {
			ims_wds_port = qrtr_open(ims_wds_receive, ims_wds_server, NULL);
			if (ims_wds_port != NULL) {
				qrtr_lookup(ims_wds_port, QMI_WDS, 0, 0);
			}
		}
	}
	if (dpm_port == NULL && !option("modem_dpm_off") && !option("modem_data_off")) {
		dpm_port = qrtr_open(dpm_receive, dpm_server, NULL);
		if (dpm_port != NULL) {
			qrtr_lookup(dpm_port, QMI_DPM, 0, 0);
		}
	}
	if (wda_port == NULL && !option("modem_wda_off") && !option("modem_data_off")) {
		wda_port = qrtr_open(wda_receive, wda_server, NULL);
		if (wda_port != NULL) {
			qrtr_lookup(wda_port, QMI_WDA, 0, 0);
		}
	}
	{
		uint32_t voice = 0;

		PE_parse_boot_argn("modem_voice", &voice, sizeof(voice));
		PE_parse_boot_argn("modem_voice_autodial", &voice_autodial_enabled, sizeof(voice_autodial_enabled));
		PE_parse_boot_argn("modem_voice_autoend", &voice_autoend_seconds, sizeof(voice_autoend_seconds));
		if (voice != 0) {
			uint32_t late = 0;

			PE_parse_boot_argn("modem_voice_late", &late, sizeof(late));
			if (late == 0 || option("modem_voice_early")) {
				if (option("modem_voice_early")) {
					voice_early_enabled = true;
					tell("mpss: voice: early IMS enable experiment: opening voice before the IMS PDN\n");
				}
				hakios_voice_set_snapshot(voice_snapshot);
				hakios_voice_open(&qrtr_ops);
			} else {
				voice_late_enabled = 1;
				tell("mpss: voice: deferring the voice port until IMS data is ready\n");
			}
		}
	}
	pdc_open();
}

/*
 * The data session, step by step, idempotent and retry-aware: bind the client to the mux once,
 * then -- only once NAS is registered, and the packet domain has had a moment to attach -- start
 * the session, retrying every few seconds while it is refused (error 70 right after registration
 * means the packet domain is not attached yet). Called from nas_changed(), from the bind reply,
 * and every second from step_nas's loop. From the link's thread.
 */
#define WDS_RETRY_US    6000000ull
static void
wds_advance(void)
{
	uint8_t data_mux = ims_pdn_apn_type ? 3 : DATA_MUX;
	uint8_t bind[7 + 11 + 4] = { 0, 0x44, 0, WDS_BIND_MUX_DATA_PORT & 0xff, WDS_BIND_MUX_DATA_PORT >> 8, 15, 0,
		0x10, 8, 0, DATA_ENDPOINT_EMBEDDED, 0, 0, 0, DATA_ENDPOINT_INTERFACE, 0, 0, 0,
		0x11, 1, 0, data_mux };

	if (wds_port == NULL || wds_port_number == 0 || wds_up) {
		return;
	}
	/* Optional IMS-first experiment: hold the default Internet PDN until the
	 * IMS IPv6 PDN is up, so the two sessions do not race at the network. */
	if (option("modem_wds_hold") && !ims_ready) {
		return;
	}
	if (data_setup_began == 0) {
		data_setup_began = now_us();
	}
	/* the port mapping and the data format first (or 20 s for them); a WDA that never came is not waited for */
	if (!wds_bind_sent && now_us() - data_setup_began < 20000000ull) {
		if (!option("modem_dpm_off") && !dpm_done) {
			return;
		}
		if (!option("modem_wda_off") && wda_port_number != 0 && !wda_done) {
			wda_send_format();      /* (if DPM answered before WDA was there) */
			return;
		}
	}
	/* bind once (unless modem_data_nobind), before or after registration */
	if (!wds_bind_sent && !option("modem_data_nobind")) {
		wds_bind_sent = true;
		wds_last_try = now_us();
		tell("mpss: wds: about to bind the client to mux %u of the embedded port (the IPA)\n", (unsigned)data_mux);
		qrtr_send(wds_port, wds_node, wds_port_number, bind, sizeof(bind));
		return;
	}
	/* start the session only once registered, and retry while it is refused */
	if (wds_registered && (!option("modem_rat_lte_manual") || hakios_manual_lte_registered) && !wds_start_pending && now_us() - wds_last_try >= WDS_RETRY_US) {
		wds_start_pending = true;
		wds_last_try = now_us();
		wds_send_start();
	}
}

static void
wds_send_start(void)
{
	uint8_t request[7 + 4 + 3 + 100];
	unsigned at = 7;
	char apn[64] = "";

	if (wds_port == NULL || wds_port_number == 0) {
		return;
	}
	request[0] = 0; request[1] = 0x41; request[2] = 0;
	request[3] = WDS_START_NETWORK_INTERFACE & 0xff; request[4] = WDS_START_NETWORK_INTERFACE >> 8;
	request[at++] = 0x19; request[at++] = 1; request[at++] = 0; request[at++] = 4;      /* IPv4 */
	if (PE_parse_boot_argn("modem_apn", apn, sizeof(apn)) && apn[0] != 0) {
		size_t n = strlen(apn);

		request[at++] = 0x14; request[at++] = (uint8_t)n; request[at++] = 0;
		memcpy(request + at, apn, n);
		at += n;
	}
	if (option("modem_start_stock") && at + 19 <= sizeof(request)) {
		static const uint8_t stock_apn[] = {
			0x39, 1, 0, 1,
			0x3d, 1, 0, 1,
			0x3e, 8, 0, 0x31, 0, 0, 0, 0, 0, 0, 0
		};
		memcpy(request + at, stock_apn, sizeof(stock_apn));
		at += sizeof(stock_apn);
	}
	request[5] = (uint8_t)(at - 7); request[6] = (uint8_t)((at - 7) >> 8);
	tell("mpss: wds: about to start the data session (IPv4, %s%s%s)\n", apn[0] ? "APN " : "the default profile", apn,
	    option("modem_start_stock") ? ", stock apn_type=0x31" : "");
	qrtr_send(wds_port, wds_node, wds_port_number, request, at);
}

static void
ims_wds_clear_ready(void)
{
	ims_ready = 0;
	ims_profile_written = false;
	ims_profile_attempts = 0;
	ims_start_attempts = 0;
	ims_not_before = 0;
	ims_ip_string[0] = ims_pcscf[0] = 0;
}

static int
ims_wds_send_locked(uint16_t message, const uint8_t *packet, size_t length)
{
	uint16_t transaction = (uint16_t)(ims_wds_transaction + 1 == 0 ? 1 : ims_wds_transaction + 1);
	int error;

	if (ims_wds_pending_message != 0 || packet == NULL || length < 7 ||
	    hakios_ims_le16(packet + 1) != transaction || hakios_ims_le16(packet + 3) != message) {
		return EINVAL;
	}
	ims_wds_transaction = transaction;
	ims_wds_pending_transaction = transaction;
	ims_wds_pending_message = message;
	ims_last_try = now_us();
	error = qrtr_send(ims_wds_port, ims_wds_node, ims_wds_port_number, packet, length);
	if (error != 0) {
		ims_wds_pending_message = 0;
		ims_wds_pending_transaction = 0;
	}
	return error;
}

static void ims_wds_advance_locked(void);
static void
ims_wds_receive(__unused void *context, __unused uint32_t node, __unused uint32_t port, const void *data, size_t length)
{
	const uint8_t *message = data;
	struct hakios_ims_response response;
	uint16_t id;
	bool ims_received_ready = false;

	if (length < 7 || message[0] != 2) {
		return;
	}
	id = (uint16_t)(message[3] | message[4] << 8);
	if (ims_wds_pending_message == HAKIOS_WDS_STOP) {
		tell("mpss: ims: while stopping saw QMI id=%#x tx=%u len=%zu first=%02x %02x %02x %02x %02x %02x %02x\n",
		    id, (unsigned)(message[1] | message[2] << 8), length,
		    length > 0 ? message[0] : 0, length > 1 ? message[1] : 0, length > 2 ? message[2] : 0,
		    length > 3 ? message[3] : 0, length > 4 ? message[4] : 0, length > 5 ? message[5] : 0, length > 6 ? message[6] : 0);
	}
	lck_mtx_lock(&ims_lock);
	if (ims_wds_pending_message == 0 || id != ims_wds_pending_message ||
	    (uint16_t)(message[1] | message[2] << 8) != ims_wds_pending_transaction ||
	    !hakios_ims_parse_response(message, length, &response)) {
		lck_mtx_unlock(&ims_lock);
		return;
	}
	ims_wds_pending_message = 0;
	ims_wds_pending_transaction = 0;
	ims_result = response.result;
	ims_error = response.error;
	ims_last_call_end = response.call_end_reason;
	ims_last_verbose_type = response.verbose_type;
	ims_last_verbose_reason = response.verbose_reason;
	if (ims_android_replay && ims_replay_step < 21) {
		tell("mpss: ims: Android replay response %u/21 id=%#x result=%u error=%u raw[%zu] %02x %02x %02x %02x %02x %02x %02x\n", ims_replay_step + 1, id, response.result, response.error, length, length > 0 ? message[0] : 0, length > 1 ? message[1] : 0, length > 2 ? message[2] : 0, length > 3 ? message[3] : 0, length > 4 ? message[4] : 0, length > 5 ? message[5] : 0, length > 6 ? message[6] : 0);
		ims_replay_step++;
		ims_last_try = 0;
		if (ims_replay_step == 21) {
			ims_wds_bound = true;
			ims_subscription_bound = true;
			ims_family_set = true;
			ims_throttle_checked = true;
			tell("mpss: ims: Android replay binding sequence complete; sending the captured Profile 2 IPv6 Start Network\n");
		}
		lck_mtx_unlock(&ims_lock);
		return;
	}
	if (id == HAKIOS_WDS_BIND_MUX) {
		ims_wds_bound = response.result == 0 && response.error == 0;
		ims_subscription_bound = false;
		ims_family_set = ims_wds_bound && ims_family_preference == 0;
		ims_last_try = ims_wds_bound ? 0 : now_us();
		tell("mpss: ims: mux %u bind result=%u error=%u\n", ims_mux_id, response.result, response.error);
	} else if (id == HAKIOS_WDS_BIND_SUBSCRIPTION) {
		ims_subscription_bound = response.result == 0 && response.error == 0;
		ims_last_try = ims_subscription_bound ? 0 : now_us();
		tell("mpss: ims: primary subscription bind result=%u error=%u\n", response.result, response.error);
	} else if (id == HAKIOS_WDS_SET_FAMILY) {
		ims_family_set = response.result == 0 && response.error == 0;
		ims_failed = !ims_family_set;
		ims_last_try = ims_family_set ? 0 : now_us();
		tell("mpss: ims: IP family %u result=%u error=%u%s\n", ims_family_preference,
		    response.result, response.error, ims_failed ? "; not retrying" : "");
	} else if (id == HAKIOS_WDS_MODIFY_PROFILE) {
		if (response.result == 0 && response.error == 0) {
			ims_profile_written = true;
			ims_last_try = 0;
			tell("mpss: ims: Profile 2 written\n");
		} else if (response.error == 81 && ims_profile_attempts < 3) {
			/* 81 = EXTENDED_INTERNAL (TLV 0xe0 carries the WDS detail); seen transiently. */
			ims_last_try = now_us();
			ims_not_before = now_us() + 15000000ull;
			tell("mpss: ims: Profile 2 write extended internal (ext=%u); attempt %u, retrying\n",
			    response.extended_error, ims_profile_attempts);
		} else {
			ims_failed = true;
			ims_last_try = now_us();
			tell("mpss: ims: Profile 2 write refused result=%u error=%u ext=%u\n",
			    response.result, response.error, response.extended_error);
		}
	} else if (id == HAKIOS_WDS_START) {
		ims_start_pending = false;
		if (response.result == 0 && response.error == 0 && response.handle != 0) {
			ims_wds_handle = response.handle;
			ims_settings_pending = false;
			ims_failed = false;
			ims_profile_attempts = 0;
			ims_start_attempts = 0;
			ims_not_before = 0;
			ims_last_try = 0;
			tell("mpss: ims: PDN started handle=%#x\n", response.handle);
		} else if (ims_start_attempts < 8) {
			/* 9/1 means the IMS IPv6 prefix is not allocated yet; other early refusals
			 * can be the same timing problem while the registration settles. */
			ims_wds_handle = 0;
			ims_failed = false;
			ims_throttle_checked = false; /* read the timer again after the refusal */
			ims_not_before = now_us() + 15000000ull;
			ims_last_try = now_us();
			tell("mpss: ims: PDN start refused result=%u error=%u call-end=%u verbose=%u/%u; retrying in 15 s (attempt %u)\n",
			    response.result, response.error, response.call_end_reason, response.verbose_type, response.verbose_reason, ims_start_attempts);
		} else {
			ims_wds_handle = 0;
			ims_failed = true;
			ims_throttle_checked = false; /* even the final refusal gets a throttle readback */
			ims_last_try = now_us();
			tell("mpss: ims: PDN start refused result=%u error=%u call-end=%u verbose=%u/%u; not retrying after %u attempts\n",
			    response.result, response.error, response.call_end_reason, response.verbose_type, response.verbose_reason, ims_start_attempts);
		}
	} else if (id == HAKIOS_WDS_VENDOR_PROBE) {
		char probe_hex[193];
		size_t probe_n = length < 64 ? length : 64;
		size_t probe_at = 0;
		unsigned probe_stages = ims_vendor_probe_mode == 4 ? 4 : (ims_vendor_probe_mode == 3 ? 2 : 1);

		for (size_t i = 0; i < probe_n && probe_at + 3 < sizeof(probe_hex); i++) {
			probe_at += (size_t)snprintf(probe_hex + probe_at, sizeof(probe_hex) - probe_at, "%02x", message[i]);
		}
		probe_hex[probe_at] = 0;
		tell("mpss: ims: WDS vendor probe result=%u error=%u handled=%u raw[%zu] %s\n", response.result, response.error, response.handle, length, probe_hex);
		ims_vendor_probe_stage++;
		if (ims_vendor_probe_stage < probe_stages) {
			ims_last_try = 0;
			tell("mpss: ims: advancing to next WDS vendor probe stage %u\n", ims_vendor_probe_stage);
		} else {
			ims_vendor_probe_done = true;
			ims_last_try = 0;
			tell("mpss: ims: WDS vendor sequence complete; continuing to throttle readback and standard Start Network\n");
		}
	} else if (id == HAKIOS_WDS_SETTINGS) {
		ims_settings_pending = false;
		ims_ipv4 = response.ipv4;
		ims_ipv6 = response.ipv6;
		ims_family = response.family;
		ims_mtu = 0;
		ims_ip_string[0] = ims_pcscf[0] = 0;
		if (response.ipv4 != 0) {
			ip4_string(ims_ip_string, sizeof(ims_ip_string), response.ipv4);
		} else if (response.ipv6) {
			if (ims_pdn_apn_type) {
				hakios_ims_ip6_full_string(ims_ip_string, sizeof(ims_ip_string), response.ipv6_address);
			} else {
				hakios_ims_ip6_string(ims_ip_string, sizeof(ims_ip_string), response.ipv6_address);
			}
		}
		if (response.has_pcscf) {
			snprintf(ims_pcscf, sizeof(ims_pcscf), "%s", response.pcscf);
		}
		bool ims_global_v6 = response.ipv6 && ((response.ipv6_address[0] & 0xe0u) == 0x20u);
		if (response.result == 0 && response.error == 0 && ims_ip_string[0] != 0 &&
		    (ims_pcscf[0] != 0 || (ims_pdn_apn_type && ims_global_v6))) {
			ims_ready = 1;
			ims_last_try = 0;
			tell("mpss: ims: PDN READY address=%s family=%u P-CSCF=%s\n", ims_ip_string, ims_family, ims_pcscf);
			ims_received_ready = true;
		} else {
			char pco_hex[97];
			char types[97];
			size_t preview = response.pco_length < 48 ? response.pco_length : 48;
			size_t at = 0, type_at = 0;

			for (unsigned i = 0; i < preview; i++) {
				at += (size_t)snprintf(pco_hex + at, sizeof(pco_hex) - at, "%02x", response.pco[i]);
			}
			pco_hex[at] = 0;
			for (unsigned i = 0; i < response.tlv_type_count; i++) {
				type_at += (size_t)snprintf(types + type_at, sizeof(types) - type_at, "%s%02x",
				    i == 0 ? "" : " ", response.tlv_types[i]);
			}
			types[type_at] = 0;
			ims_ready = 0;
			ims_last_try = now_us();
			tell("mpss: ims: PDN settings incomplete result=%u error=%u address=%s P-CSCF=%s family=%u\n",
			    response.result, response.error, ims_ip_string, ims_pcscf, (unsigned)response.family);
			tell("mpss: ims: its TLVs: %s\n", types);
			tell("mpss: ims: IPv6 bytes %u prefix %u, PCO length %u hex %s\n",
			    (unsigned)response.ipv6_bytes, (unsigned)response.ipv6_prefix,
			    (unsigned)response.pco_length, pco_hex);
		}
	} else if (id == HAKIOS_WDS_THROTTLE_INFO) {
		ims_throttle_checked = true;
		{
			char hex[193];
			size_t n = length < 64 ? length : 64;
			size_t at = 0;
			for (size_t i = 0; i < n && at + 3 < sizeof(hex); i++) {
				at += (size_t)snprintf(hex + at, sizeof(hex) - at, "%02x", message[i]);
			}
			hex[at] = 0;
			tell("mpss: ims: PDN throttle info result=%u error=%u raw[%zu] %s\n", response.result, response.error, length, hex);
		}
	} else if (id == HAKIOS_WDS_STOP) {
		ims_stop_done = true;
		ims_wds_clear_ready();
	}
	if (ims_pdn_apn_type && !ims_failed && !ims_ready &&
	    (id == HAKIOS_WDS_BIND_MUX || id == HAKIOS_WDS_BIND_SUBSCRIPTION ||
	     id == HAKIOS_WDS_SET_FAMILY || id == HAKIOS_WDS_START)) {
		ims_wds_advance_locked();
	}
	lck_mtx_unlock(&ims_lock);
	if (ims_received_ready) {
		imsd_dcm_notify_ready();
	}
}

/* Called with ims_lock held when a real DCM PDP_ACTIVATE request arrives. */
static void
imsd_dcm_wake_bearer(void)
{
	uint64_t wake = now_us();

	/* The modem asked for IMS through DCM. Allow the existing IMS WDS client
	 * to start now rather than waiting another ten seconds. */
	if (wake > 10000000ull) {
		ims_ready_since = wake - 10000000ull;
	}
	ims_not_before = 0;
	ims_last_try = 0;
}

/* Report the real WDS bearer to the modem only after its DCM request was accepted. */
static void
imsd_dcm_notify_ready(void)
{
	uint8_t indication[128], value[68];
	char address[64];
	uint32_t cookie, instance;
	uint8_t pdp_id;
	uint32_t node, port;
	size_t at = 7, iplen, n;
	uint16_t transaction;
	int sent;

	lck_mtx_lock(&ims_lock);
	if (!ims_ready || !imsd_dcm_active || imsd_dcm_notified || ims_ip_string[0] == 0) {
		lck_mtx_unlock(&ims_lock);
		return;
	}
	imsd_dcm_notified = true;
	imsd_dcm_indications++;
	node = imsd_dcm_node;
	port = imsd_dcm_port_number;
	cookie = imsd_dcm_cookie;
	instance = imsd_dcm_instance;
	pdp_id = imsd_dcm_pdp_id;
	transaction = imsd_dcm_indication_transaction++;
	strlcpy(address, ims_ip_string, sizeof(address));
	iplen = strlen(address);
	lck_mtx_unlock(&ims_lock);
	if (iplen == 0 || iplen > 63) {
		return;
	}
	indication[0] = 0x04;
	indication[1] = (uint8_t)transaction;
	indication[2] = (uint8_t)(transaction >> 8);
	indication[3] = 0x20;
	indication[4] = 0;
	memset(value, 0, 4);
	at = imsd_dcm_add_tlv(indication, at, sizeof(indication), 0x02, value, 4);
	value[0] = pdp_id;
	if (at != 0) {
		at = imsd_dcm_add_tlv(indication, at, sizeof(indication), 0x01, value, 1);
	}
	if (at != 0) {
		value[0] = (uint8_t)cookie;
		value[1] = (uint8_t)(cookie >> 8);
		value[2] = (uint8_t)(cookie >> 16);
		value[3] = (uint8_t)(cookie >> 24);
		at = imsd_dcm_add_tlv(indication, at, sizeof(indication), 0x10, value, 4);
	}
	if (at != 0) {
		value[0] = strchr(address, ':') != NULL ? 1 : 0;
		value[1] = value[2] = value[3] = 0;
		value[4] = (uint8_t)iplen;
		memcpy(value + 5, address, iplen);
		at = imsd_dcm_add_tlv(indication, at, sizeof(indication), 0x11, value, 5 + iplen);
	}
	if (at != 0) {
		value[0] = (uint8_t)instance;
		value[1] = (uint8_t)(instance >> 8);
		value[2] = (uint8_t)(instance >> 16);
		value[3] = (uint8_t)(instance >> 24);
		at = imsd_dcm_add_tlv(indication, at, sizeof(indication), 0x12, value, 4);
	}
	if (at == 0) {
		return;
	}
	n = at - 7;
	indication[5] = (uint8_t)n;
	indication[6] = (uint8_t)(n >> 8);
	tell("mpss: imsd: DCM PDP_ACTIVATE_IND attempt=%u pdp=%u seq=%u inst=%u family=IPv6 iplen=%zu\n",
	    imsd_dcm_indications, (unsigned)pdp_id, cookie, instance, iplen);
	sent = qrtr_send(imsd_test_port, node, port, indication, at);
	tell("mpss: imsd: DCM PDP_ACTIVATE_IND bytes=%zu -> %d\n", at, sent);
}

void hakios_imsd_dcm_set_bearer_ipv6(const uint8_t ipv6[16]);
void
hakios_imsd_dcm_set_bearer_ipv6(const uint8_t ipv6[16])
{
	bool active, notified;
	size_t iplen;

	lck_mtx_lock(&ims_lock);
	hakios_ims_ip6_string(ims_ip_string, sizeof(ims_ip_string), ipv6);
	iplen = strlen(ims_ip_string);
	ims_ipv6 = true;
	ims_ready = (iplen != 0);
	active = imsd_dcm_active;
	notified = imsd_dcm_notified;
	lck_mtx_unlock(&ims_lock);
	tell("mpss: imsd: native mux2 bearer IPv6 ready iplen=%zu active=%d notified=%d\n",
	    iplen, active ? 1 : 0, notified ? 1 : 0);
	if (iplen != 0) {
		imsd_dcm_notify_ready();
	}
}

static void
ims_wds_server(__unused void *context, bool arrived, uint32_t service, __unused uint32_t version, __unused uint32_t instance,
    uint32_t node, uint32_t port)
{
	if (service != QMI_WDS) {
		return;
	}
	lck_mtx_lock(&ims_lock);
	if (arrived) {
		ims_wds_node = node;
		ims_wds_port_number = port;
		ims_wds_bound = ims_subscription_bound = ims_family_set = ims_start_pending = ims_settings_pending = false;
		ims_failed = false;
		ims_throttle_checked = false;
		ims_vendor_probe_done = false;
		ims_vendor_probe_stage = 0;
		ims_wds_handle = 0;
		ims_wds_pending_message = 0;
		ims_replay_step = 0;
		ims_ready_since = 0;
		ims_wds_clear_ready();
	} else if (node == ims_wds_node && port == ims_wds_port_number) {
		ims_wds_node = ims_wds_port_number = 0;
		ims_wds_pending_message = 0;
		ims_ready_since = 0;
		ims_wds_clear_ready();
	}
	lck_mtx_unlock(&ims_lock);
}

static void
ims_wds_advance_locked(void)
{
	uint8_t packet[128];
	uint16_t transaction;
	size_t length;
	bool base_ready;

	if (!ims_pdn_enabled || ims_wds_port == NULL || ims_wds_port_number == 0) {
		return;
	}
	/* Some networks send TLV 0x12 with a valid MCC/MNC but no description.
	 * Registration is real even when the operator name is empty. */
	/* mcfg-independent gate: modem may never send the MCFG TFTP write. */
	base_ready = (wds_up || option("modem_wds_hold")) && nas.connected &&
	    (nas.state.registered || (ims_pdn_apn_type && nas.state.ims_voice_support)) && ipa_driver_ready &&
	    (!option("modem_rat_lte_manual") || hakios_manual_lte_registered) &&
	    (nas.state.operator_name[0] != 0 || (nas.state.mcc != 0 && nas.state.mnc != 0)) &&
	    nas.state.radio_interface != 0;
	if (!base_ready) {
		ims_ready_since = 0;
		ims_wds_clear_ready();
		return;
	}
	if (ims_dcm_bearer_required && !imsd_dcm_active) {
		/* Do not pre-empt the modem's DCM request with an AP-initiated PDN.
		 * A real PDP_ACTIVATE request wakes this client; its successful
		 * settings response then supplies the address for the DCM indication. */
		ims_ready_since = 0;
		return;
	}
	if (ims_failed || ims_ready) {
		return;
	}
	if (ims_not_before != 0) {
		if (now_us() < ims_not_before) {
			return;
		}
		ims_not_before = 0;
	}
	if (ims_ready_since == 0) {
		ims_ready_since = now_us();
	}
	if (now_us() - ims_ready_since < (ims_pdn_apn_type ? 2000000ull : 10000000ull)) {
		return;
	}
	if (ims_wds_pending_message != 0) {
		uint64_t timeout = ims_wds_pending_message == HAKIOS_WDS_START ? 30000000ull : 5000000ull;

		if (now_us() - ims_last_try >= timeout) {
			uint16_t timed_out = ims_wds_pending_message;

			if (timed_out == HAKIOS_WDS_START) {
				ims_start_pending = false;
				ims_wds_pending_message = 0;
				ims_wds_pending_transaction = 0;
				ims_wds_handle = 0;
				ims_last_try = now_us();
				if (ims_start_attempts < 8) {
					ims_failed = false;
					ims_not_before = now_us() + 15000000ull;
					tell("mpss: ims: Start Network timed out; retrying after 15 s (attempt %u)\n",
					    ims_start_attempts);
				} else {
					ims_failed = true;
					tell("mpss: ims: Start Network timed out; not retrying after %u attempts\n",
					    ims_start_attempts);
				}
				return;
			}
			ims_wds_pending_message = 0;
			ims_wds_pending_transaction = 0;
			ims_last_try = now_us();
			tell("mpss: ims: WDS message %#x timed out\n", timed_out);
		} else {
			return;
		}
	}
	if (ims_last_try != 0 && now_us() - ims_last_try < (ims_pdn_apn_type ? 200000ull : WDS_RETRY_US)) {
		return;
	}
	transaction = (uint16_t)(ims_wds_transaction + 1 == 0 ? 1 : ims_wds_transaction + 1);
	if (ims_android_replay && ims_replay_step < 21) {
		unsigned step = ims_replay_step;
		uint16_t replay_message = 0;
		const char *replay_name = "unknown";

		switch (step) {
		case 0:
			length = hakios_ims_bind_subscription_request(packet, sizeof(packet), transaction);
			replay_message = HAKIOS_WDS_BIND_SUBSCRIPTION; replay_name = "BindSubscription"; break;
		case 1:
			length = hakios_ims_vendor_probe_request(packet, sizeof(packet), transaction, 2, 6);
			replay_message = HAKIOS_WDS_VENDOR_PROBE; replay_name = "vendor short IPv6"; break;
		case 2:
			length = hakios_ims_vendor_probe_request(packet, sizeof(packet), transaction, 2, 4);
			replay_message = HAKIOS_WDS_VENDOR_PROBE; replay_name = "vendor short IPv4"; break;
		case 3:
			length = hakios_ims_bind_request_mux(packet, sizeof(packet), transaction, 2);
			replay_message = HAKIOS_WDS_BIND_MUX; replay_name = "BindMux 2"; break;
		case 4:
			length = hakios_ims_bind_subscription_request(packet, sizeof(packet), transaction);
			replay_message = HAKIOS_WDS_BIND_SUBSCRIPTION; replay_name = "BindSubscription"; break;
		case 5:
			length = hakios_ims_family_request(packet, sizeof(packet), transaction, 6);
			replay_message = HAKIOS_WDS_SET_FAMILY; replay_name = "SetFamily 6"; break;
		case 6:
			length = hakios_ims_packet_service_status_request(packet, sizeof(packet), transaction);
			replay_message = HAKIOS_WDS_GET_PACKET_SERVICE; replay_name = "GetPacketServiceStatus"; break;
		case 7:
			length = hakios_ims_family_request(packet, sizeof(packet), transaction, 4);
			replay_message = HAKIOS_WDS_SET_FAMILY; replay_name = "SetFamily 4"; break;
		case 8:
			length = hakios_ims_packet_service_status_request(packet, sizeof(packet), transaction);
			replay_message = HAKIOS_WDS_GET_PACKET_SERVICE; replay_name = "GetPacketServiceStatus"; break;
		case 9:
			length = hakios_ims_bind_request_mux(packet, sizeof(packet), transaction, 3);
			replay_message = HAKIOS_WDS_BIND_MUX; replay_name = "BindMux 3"; break;
		case 10:
			length = hakios_ims_bind_subscription_request(packet, sizeof(packet), transaction);
			replay_message = HAKIOS_WDS_BIND_SUBSCRIPTION; replay_name = "BindSubscription"; break;
		case 11:
			length = hakios_ims_family_request(packet, sizeof(packet), transaction, 6);
			replay_message = HAKIOS_WDS_SET_FAMILY; replay_name = "SetFamily 6"; break;
		case 12:
			length = hakios_ims_packet_service_status_request(packet, sizeof(packet), transaction);
			replay_message = HAKIOS_WDS_GET_PACKET_SERVICE; replay_name = "GetPacketServiceStatus"; break;
		case 13:
			length = hakios_ims_family_request(packet, sizeof(packet), transaction, 4);
			replay_message = HAKIOS_WDS_SET_FAMILY; replay_name = "SetFamily 4"; break;
		case 14:
			length = hakios_ims_packet_service_status_request(packet, sizeof(packet), transaction);
			replay_message = HAKIOS_WDS_GET_PACKET_SERVICE; replay_name = "GetPacketServiceStatus"; break;
		case 15:
			length = hakios_ims_bind_request_mux(packet, sizeof(packet), transaction, 2);
			replay_message = HAKIOS_WDS_BIND_MUX; replay_name = "BindMux 2"; break;
		case 16:
			length = hakios_ims_bind_subscription_request(packet, sizeof(packet), transaction);
			replay_message = HAKIOS_WDS_BIND_SUBSCRIPTION; replay_name = "BindSubscription"; break;
		case 17:
			length = hakios_ims_bind_request_mux(packet, sizeof(packet), transaction, 2);
			replay_message = HAKIOS_WDS_BIND_MUX; replay_name = "BindMux 2 (second)"; break;
		case 18:
			length = hakios_ims_bind_subscription_request(packet, sizeof(packet), transaction);
			replay_message = HAKIOS_WDS_BIND_SUBSCRIPTION; replay_name = "BindSubscription (second)"; break;
		case 19:
			length = hakios_ims_family_request(packet, sizeof(packet), transaction, 4);
			replay_message = HAKIOS_WDS_SET_FAMILY; replay_name = "SetFamily 4"; break;
		case 20:
			length = hakios_ims_family_request(packet, sizeof(packet), transaction, 6);
			replay_message = HAKIOS_WDS_SET_FAMILY; replay_name = "SetFamily 6"; break;
		}
		if (length != 0) {
			tell("mpss: ims: Android exact replay %u/21: %s length=%zu\n", step + 1, replay_name, length);
			(void)ims_wds_send_locked(replay_message, packet, length);
		}
	} else if (!ims_wds_bound) {
		length = hakios_ims_bind_request_mux(packet, sizeof(packet), transaction, (uint8_t)ims_mux_id);
		if (length != 0) {
			tell("mpss: ims: binding mux %u\n", ims_mux_id);
			(void)ims_wds_send_locked(HAKIOS_WDS_BIND_MUX, packet, length);
		}
	} else if (!ims_subscription_bound) {
		length = hakios_ims_bind_subscription_request(packet, sizeof(packet), transaction);
		if (length != 0) {
			tell("mpss: ims: binding primary subscription\n");
			(void)ims_wds_send_locked(HAKIOS_WDS_BIND_SUBSCRIPTION, packet, length);
		}
	} else if (!ims_family_set && ims_family_preference == 8) {
		ims_family_set = true;
	} else if (!ims_family_set) {
		length = hakios_ims_family_request(packet, sizeof(packet), transaction, (uint8_t)ims_family_preference);
		if (length != 0) {
			(void)ims_wds_send_locked(HAKIOS_WDS_SET_FAMILY, packet, length);
		}
	} else if (ims_vendor_probe_enabled && !ims_vendor_probe_done) {
		bool extended = ims_vendor_probe_mode >= 2 &&
		    (ims_vendor_probe_mode != 3 || ims_vendor_probe_stage >= 1);
		uint8_t probe_family = (uint8_t)ims_family_preference;
		if (ims_vendor_probe_mode == 4) {
			/* Android capture: short IPv6, short IPv4, extended IPv4, extended IPv6. */
			extended = ims_vendor_probe_stage >= 2;
			probe_family = (ims_vendor_probe_stage == 1 || ims_vendor_probe_stage == 2) ? 4 : 6;
		}
		if (extended) {
			length = hakios_ims_vendor_probe_request_extended(packet, sizeof(packet), transaction, probe_family);
		} else {
			length = hakios_ims_vendor_probe_request(packet, sizeof(packet), transaction, (uint8_t)ims_profile_index, probe_family);
		}
		if (length != 0) {
			tell("mpss: ims: sending WDS vendor probe 0xfff2 mode=%u stage=%u variant=%s family=%u length=%zu\n", ims_vendor_probe_mode, ims_vendor_probe_stage, extended ? "extended" : "short", probe_family, length);
			(void)ims_wds_send_locked(HAKIOS_WDS_VENDOR_PROBE, packet, length);
		}
	} else if (!ims_throttle_checked && !ims_pdn_apn_type) {
		length = hakios_ims_throttle_info_request(packet, sizeof(packet), transaction, 0);
		if (length != 0) {
			tell("mpss: ims: querying PDN throttle info before Start Network\n");
			(void)ims_wds_send_locked(HAKIOS_WDS_THROTTLE_INFO, packet, length);
		}
	} else if (ims_modify_profile && !ims_profile_written) {
		length = hakios_ims_modify_profile_request(packet, sizeof(packet), transaction);
		if (length != 0) {
			ims_profile_attempts++;
			tell("mpss: ims: writing 3GPP Profile 2 (ims, IPv4v6, type IMS)\n");
			(void)ims_wds_send_locked(HAKIOS_WDS_MODIFY_PROFILE, packet, length);
		}
	} else if (ims_wds_handle == 0) {
		if (ims_apn[0] != 0) {
			length = hakios_ims_start_apn_request(packet, sizeof(packet), transaction, ims_apn,
			    (uint8_t)ims_family_preference);
			if (length != 0) {
				ims_start_pending = true;
				ims_start_attempts++;
				tell("mpss: ims: starting with explicit APN %s, %s\n", ims_apn,
				    ims_family_preference == 0 ? "profile-selected family" : "explicit family");
				(void)ims_wds_send_locked(HAKIOS_WDS_START, packet, length);
			}
		} else if (ims_pdn_apn_type) {
			length = hakios_ims_start_apn_type_request(packet, sizeof(packet), transaction);
			if (length != 0) {
				ims_start_pending = true;
				ims_start_attempts++;
				tell("mpss: ims: starting by APN type mask=2 (IMS, IPv6, mux %u, attempt %u)\n", ims_mux_id, ims_start_attempts);
				(void)ims_wds_send_locked(HAKIOS_WDS_START, packet, length);
			}
		} else {
			uint8_t variant = (uint8_t)(ims_start_attempts % 5);
			length = hakios_ims_start_request_var(packet, sizeof(packet), transaction, (uint8_t)ims_profile_index, (uint8_t)ims_family_preference, variant);
			if (length != 0) {
				ims_start_pending = true;
				tell("mpss: ims: starting 3GPP Profile %u with its stored APN and PDP family (variant %u, attempt %u)\n", ims_profile_index, variant, ims_start_attempts + 1);
				ims_start_attempts++;
				(void)ims_wds_send_locked(HAKIOS_WDS_START, packet, length);
			}
		}
	} else {
		length = hakios_ims_settings_request(packet, sizeof(packet), transaction);
		if (length != 0) {
			ims_settings_pending = true;
			(void)ims_wds_send_locked(HAKIOS_WDS_SETTINGS, packet, length);
		}
	}
}

static void
ims_wds_advance(void)
{
	pdc_open();
	lck_mtx_lock(&ims_lock);
	ims_wds_advance_locked();
	lck_mtx_unlock(&ims_lock);
}

static void
ims_wds_close(void)
{
	struct hakios_qrtr_port *port;
	bool sent = false, acked = false;

	lck_mtx_lock(&ims_lock);
	ims_pdn_enabled = false;
	port = ims_wds_port;
	if (port != NULL && ims_wds_port_number != 0) {
		uint8_t packet[128];
		uint16_t transaction = (uint16_t)(ims_wds_transaction + 1 == 0 ? 1 : ims_wds_transaction + 1);
		uint16_t message = 0;
		size_t length = 0;

		if (ims_wds_pending_message == HAKIOS_WDS_START) {
			length = hakios_ims_abort_request(packet, sizeof(packet), transaction, ims_wds_pending_transaction);
			message = HAKIOS_WDS_ABORT;
		} else if (ims_wds_handle != 0) {
			length = hakios_ims_stop_request(packet, sizeof(packet), transaction, ims_wds_handle);
			message = HAKIOS_WDS_STOP;
		}
		if (length != 0) {
			ims_wds_transaction = transaction;
			ims_wds_pending_transaction = transaction;
			ims_wds_pending_message = message;
			ims_last_try = now_us();
			tell("mpss: ims: asking the modem to stop the IMS session before shutdown (handle=%#x tx=%u len=%zu: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x)\n",
			    ims_wds_handle, transaction, length,
			    packet[0], packet[1], packet[2], packet[3], packet[4], packet[5], packet[6],
			    packet[7], packet[8], packet[9], packet[10]);
			sent = qrtr_send(port, ims_wds_node, ims_wds_port_number, packet, length) == 0;
			if (!sent) {
				ims_wds_pending_message = 0;
				ims_wds_pending_transaction = 0;
			}
		}
	}
	lck_mtx_unlock(&ims_lock);
	if (sent) {
		for (unsigned ms = 0; ms < 3000; ms++) {
			bool done;

			lck_mtx_lock(&ims_lock);
			done = ims_wds_pending_message == 0;
			lck_mtx_unlock(&ims_lock);
			if (done) {
				acked = true;
				break;
			}
			sleep_ms(1);
		}
		tell("mpss: ims: the stop request was %s\n", acked ? "acknowledged" : "not acknowledged");
	}
	lck_mtx_lock(&ims_lock);
	ims_wds_node = ims_wds_port_number = ims_wds_transaction = ims_wds_pending_transaction = ims_wds_handle = 0;
	ims_wds_pending_message = 0;
	ims_wds_bound = ims_subscription_bound = ims_family_set = ims_start_pending = ims_settings_pending = ims_stop_done = false;
	ims_failed = false;
	ims_ready_since = ims_last_try = 0;
	ims_ipv4 = ims_mtu = 0;
	ims_ipv6 = false;
	ims_family = 0;
	ims_wds_port = NULL;
	ims_wds_clear_ready();
	lck_mtx_unlock(&ims_lock);
	if (port != NULL) {
		qrtr_close(port);
	}
}

static void
profile_receive(__unused void *context, __unused uint32_t node, __unused uint32_t port, const void *data, size_t length)
{
	const uint8_t *message = data, *value;
	uint16_t size = 0, transaction, declared;
	int result = -1, error = -1, pdp = -1;
	char name[sizeof(profile_name)] = "", apn[sizeof(profile_apn)] = "";
	const char *pdp_name;
	bool retry;
	int queried_type;

	if (length < 7 || message[0] != 2 ||
	    (uint16_t)(message[3] | message[4] << 8) != WDS_GET_PROFILE_SETTINGS) {
		return;
	}
	transaction = (uint16_t)(message[1] | message[2] << 8);
	declared = (uint16_t)(message[5] | message[6] << 8);
	if (declared > length - 7) {
		return;
	}
	lck_mtx_lock(&profile_lock);
	if (!profile_query_enabled || transaction != profile_pending_transaction) {
		lck_mtx_unlock(&profile_lock);
		return;
	}
	profile_pending_transaction = 0;
	lck_mtx_unlock(&profile_lock);
	if ((value = qmi_tlv(message, length, 2, &size)) != NULL && size >= 4) {
		result = (uint16_t)(value[0] | value[1] << 8);
		error = (uint16_t)(value[2] | value[3] << 8);
	}
	if (result == 0) {
		if ((value = qmi_tlv(message, length, 0x10, &size)) != NULL && size != 0) {
			size_t copy = size < sizeof(name) - 1 ? size : sizeof(name) - 1;

			memcpy(name, value, copy);
			name[copy] = 0;
		}
		if ((value = qmi_tlv(message, length, 0x11, &size)) != NULL && size >= 1) {
			pdp = value[0];
		}
		if ((value = qmi_tlv(message, length, 0x14, &size)) != NULL && size != 0) {
			size_t copy = size < sizeof(apn) - 1 ? size : sizeof(apn) - 1;

			memcpy(apn, value, copy);
			apn[copy] = 0;
		}
	}
	lck_mtx_lock(&profile_lock);
	queried_type = profile_type;
	retry = result != 0 && queried_type == 0;
	if (retry) {
		profile_type = 2;
		profile_done = false;
		profile_pdp_type = -1;
		profile_result = profile_error = -1;
	} else {
		snprintf(profile_name, sizeof(profile_name), "%s", name);
		snprintf(profile_apn, sizeof(profile_apn), "%s", apn);
		profile_pdp_type = pdp;
		profile_result = result;
		profile_error = error;
		profile_done = true;
	}
	lck_mtx_unlock(&profile_lock);
	pdp_name = pdp == 0 ? "IPv4" : pdp == 1 ? "PPP" : pdp == 2 ? "IPv6" : pdp == 3 ? "IPv4v6" : "unknown";
	tell("mpss: wds: WDS Profile type %u index %d query result=%d error=%d", queried_type, profile_index, result, error);
	if (result == 0) {
		tell(" name=\"%s\" APN=\"%s\" PDP=%d (%s)\n", name, apn, pdp, pdp_name);
	} else if (retry) {
		tell("; retrying read-only as EPC profile type 2\n");
	} else {
		tell("\n");
	}
	if (retry) {
		profile_send();
	}
}

static void
profile_wait(void)
{
	bool enabled, done;
	uint32_t remote, pending;

	lck_mtx_lock(&profile_lock);
	enabled = profile_query_enabled;
	lck_mtx_unlock(&profile_lock);
	if (!enabled) {
		return;
	}
	for (unsigned ms = 0; ms < 5000; ms++) {
		lck_mtx_lock(&profile_lock);
		done = profile_done;
		lck_mtx_unlock(&profile_lock);
		if (done) {
			return;
		}
		sleep_ms(1);
	}
	lck_mtx_lock(&profile_lock);
	remote = profile_use_default ? wds_port_number : profile_port_number;
	pending = profile_pending_transaction;
	lck_mtx_unlock(&profile_lock);
	tell("mpss: wds: Profile %d query did not answer within five seconds (WDS port %u, pending transaction %#x)\n",
	    profile_index, remote, pending);
}

static void
profile_server(__unused void *context, bool arrived, uint32_t service, __unused uint32_t version, __unused uint32_t instance,
    uint32_t node, uint32_t port)
{
	if (service != QMI_WDS) {
		return;
	}
	lck_mtx_lock(&profile_lock);
	if (arrived) {
		profile_node = node;
		profile_port_number = port;
		profile_pending_transaction = 0;
		profile_type = 0;
	} else if (node == profile_node && port == profile_port_number) {
		profile_node = profile_port_number = 0;
		profile_pending_transaction = 0;
	}
	lck_mtx_unlock(&profile_lock);
	if (arrived) {
		profile_send();
	}
}

static void
pdc_send_selected(void)
{
	uint8_t packet[64];
	uint16_t transaction = (uint16_t)(pdc_transaction + 1 == 0 ? 1 : pdc_transaction + 1);
	size_t length = hakios_pdc_selected_request(packet, sizeof(packet), transaction, pdc_token);

	if (pdc_port == NULL || pdc_port_number == 0 || pdc_done || length == 0) {
		return;
	}
	pdc_transaction = transaction;
	pdc_pending_transaction = transaction;
	pdc_pending_message = HAKIOS_PDC_GET_SELECTED;
	pdc_last_try = now_us();
	if (qrtr_send(pdc_port, pdc_node, pdc_port_number, packet, length) != 0) {
		pdc_pending_message = 0;
	}
}

static void
pdc_send_info(void)
{
	uint8_t packet[128];
	uint16_t transaction = (uint16_t)(pdc_transaction + 1 == 0 ? 1 : pdc_transaction + 1);
	size_t length = hakios_pdc_info_request(packet, sizeof(packet), transaction, pdc_token,
	    pdc_active, pdc_active_size);

	if (pdc_port == NULL || pdc_port_number == 0 || pdc_done || length == 0) {
		return;
	}
	pdc_transaction = transaction;
	pdc_pending_transaction = transaction;
	pdc_pending_message = HAKIOS_PDC_GET_INFO;
	if (qrtr_send(pdc_port, pdc_node, pdc_port_number, packet, length) != 0) {
		pdc_pending_message = 0;
	}
}

static void
pdc_receive(__unused void *context, __unused uint32_t node, __unused uint32_t port, const void *data, size_t length)
{
	const uint8_t *message = data;
	struct hakios_pdc_result result;

	if (length < 7 || !hakios_pdc_parse_response(message, length, &result) || result.token != pdc_token) {
		return;
	}
	if (!result.indication) {
		if (result.message != pdc_pending_message || result.transaction != pdc_pending_transaction) {
			return;
		}
		pdc_pending_message = 0;
		if (result.result != 0) {
			tell("mpss: pdc: request %#x refused result=%u\n", result.message, result.result);
		}
		return;
	}
	if (result.message == HAKIOS_PDC_GET_SELECTED) {
		if (result.result != 0 || !result.has_active) {
			tell("mpss: pdc: selected config unavailable result=%u\n", result.result);
			return;
		}
		pdc_active_size = result.active_size;
		memcpy(pdc_active, result.active, pdc_active_size);
		for (unsigned i = 0; i < pdc_active_size; i++) {
			snprintf(pdc_active_string + 2 * i, sizeof(pdc_active_string) - 2 * i, "%02x", pdc_active[i]);
		}
		tell("mpss: pdc: active software MCFG=%s; asking for its description\n", pdc_active_string);
		pdc_send_info();
	} else if (result.message == HAKIOS_PDC_GET_INFO) {
		if (result.result != 0 || !result.has_description) {
			tell("mpss: pdc: config info unavailable result=%u\n", result.result);
			return;
		}
		snprintf(pdc_description, sizeof(pdc_description), "%s", result.description);
		pdc_version = result.version;
		pdc_done = true;
		pdc_last_try = 0;
		tell("mpss: pdc: active MCFG description=\"%s\" version=%#x size=%u\n",
		    pdc_description, pdc_version, result.total_size);
	}
}

static void
pdc_server(__unused void *context, bool arrived, uint32_t service, __unused uint32_t version, __unused uint32_t instance,
    uint32_t node, uint32_t port)
{
	if (service != 0x24) {
		return;
	}
	if (arrived) {
		pdc_node = node;
		pdc_port_number = port;
		pdc_done = false;
		tell("mpss: pdc: selected-config service arrived at node %u port %u\n", node, port);
		pdc_send_selected();
	} else if (node == pdc_node && port == pdc_port_number) {
		pdc_node = pdc_port_number = 0;
		pdc_pending_message = 0;
	}
}

static void
pdc_close(void)
{
	if (pdc_port != NULL) {
		qrtr_close(pdc_port);
		pdc_port = NULL;
	}
	pdc_node = pdc_port_number = pdc_transaction = pdc_pending_transaction = 0;
	pdc_pending_message = 0;
	pdc_active_size = 0;
	pdc_active_string[0] = pdc_description[0] = 0;
	pdc_version = 0;
	pdc_last_try = 0;
	pdc_done = false;
}

static void
profile_close(void)
{
	lck_mtx_lock(&profile_lock);
	profile_query_enabled = false;
	profile_use_default = false;
	profile_ready = false;
	lck_mtx_unlock(&profile_lock);
	if (profile_port != NULL) {
		qrtr_close(profile_port);
		profile_port = NULL;
	}
	profile_node = profile_port_number = profile_transaction = profile_pending_transaction = 0;
	profile_done = false;
	profile_name[0] = profile_apn[0] = 0;
	profile_type = profile_index = profile_pdp_type = profile_result = profile_error = 0;
}

static void
wds_close(void)
{
	stop_trace("\nmpss: stop-trace: wds_close enter\n");
	stop_trace("mpss: stop-trace: profile_close begin\n");
	profile_close();
	stop_trace("mpss: stop-trace: profile_close returned; pdc_close begin\n");
	pdc_close();
	stop_trace("mpss: stop-trace: pdc_close returned; ims_wds_close begin\n");
	ims_wds_close();
	stop_trace("mpss: stop-trace: ims_wds_close returned\n");
	ims_pdn_enabled = false;
	if (wds_port != NULL) {
		qrtr_close(wds_port);
		wds_port = NULL;
	}
	if (wda_port != NULL) {
		qrtr_close(wda_port);
		wda_port = NULL;
	}
	if (dpm_port != NULL) {
		qrtr_close(dpm_port);
		dpm_port = NULL;
	}
	stop_trace("mpss: stop-trace: wds_close ports closed, clearing legacy state\n");
	wds_node = wds_port_number = wda_node = wda_port_number = dpm_node = dpm_port_number = 0;
	dpm_done = dpm_open = wda_sent = wda_done = false;
	data_setup_began = 0;
	wds_started = wds_up = wds_bound = wda_set = false;
	wds_bind_sent = wds_start_pending = wds_registered = false;
	wds_last_try = 0;
	if (cellular_data) {
		hakios_cell_session(false, 0, 0, 0, 0, 0, 0);
	}
	cellular_data = 0;
	cellular_ip[0] = cellular_gateway[0] = cellular_dns[0] = 0;
}

/*
 * ---- the SIM and the network selection, looked at once the modem is online ----
 *
 * Online (cycle 29, 24 October) the modem reported no registration and no search: "registration 0,
 * CS 2, PS 2", no signal. What the modem thinks of the SIM (UIM, service 0xb: Get Card Status 0x2f:
 * the card's state and its applications' states) and of the network selection (NAS Get System
 * Selection Preference 0x34: mode preference, automatic or manual) is asked here, and the modem is
 * told to register automatically (NAS Initiate Network Register 0x22, action 1). Every answer is
 * shown as it comes (modem_sim_probe=0: not).
 */
#define QMI_UIM                 0x0b
#define UIM_GET_CARD_STATUS     0x002f
#define UIM_SWITCH_SLOT         0x0046
#define UIM_CHANGE_PROVISIONING_SESSION 0x0038
static volatile uint32_t sim_slot_ready;        /* the physical slot whose card is READY, found by uim_receive(); 0: none yet */
static volatile bool sim_slot_switched, sim_provisioned, sim_register_again;
#define NAS_INITIATE_NETWORK_REGISTER 0x0022
#define NAS_GET_SYSTEM_SELECTION_PREFERENCE 0x0034
#define NAS_SET_SYSTEM_SELECTION_PREFERENCE 0x0033
#define NAS_GET_SYSTEM_INFO     0x004d
static struct hakios_qrtr_port *uim_port, *nas2_port;
static uint32_t uim_node, uim_port_number, nas2_node, nas2_port_number;

static void
probe_dump(const char *who, const uint8_t *m, size_t length)
{
	uint32_t result = ~0u, error = ~0u;

	for (size_t at = 7; at + 3 <= length;) {
		uint16_t size = (uint16_t)(m[at + 1] | m[at + 2] << 8);

		if (m[at] == 2 && size == 4 && at + 7 <= length) {
			result = (uint32_t)(m[at + 3] | m[at + 4] << 8);
			error = (uint32_t)(m[at + 5] | m[at + 6] << 8);
		}
		at += 3 + size;
	}
	printf("mpss: %s: < %s %#x, transaction %u, %u bytes: result %u, error %u;", who, m[0] == 2 ? "answer" : m[0] == 4 ? "indication" : "?",
	    m[3] | m[4] << 8, m[1] | m[2] << 8, (unsigned)length, result, error);
	for (size_t i = 0; i < length && i < 64; i++) {
		printf(" %02x", m[i]);
	}
	printf("%s\n", length > 64 ? " ..." : "");
}

static void
uim_receive(__unused void *context, __unused uint32_t node, __unused uint32_t port, const void *data, size_t length)
{
	const uint8_t *m = data;
	uint16_t size = 0;
	const uint8_t *v;

	if (length < 7) {
		return;
	}
	probe_dump("uim", m, length);
	if ((m[3] | m[4] << 8) == UIM_SWITCH_SLOT) {
		tell("mpss: uim: the modem answers the slot switch\n");
		return;
	}
	if ((m[3] | m[4] << 8) == UIM_CHANGE_PROVISIONING_SESSION) {
		tell("mpss: uim: the modem answers the provisioning change: registration will be asked for again\n");
		sim_register_again = true;
		return;
	}
	if ((m[3] | m[4] << 8) != UIM_GET_CARD_STATUS || (v = qmi_tlv(m, length, 0x10, &size)) == NULL || size < 9) {
		return;
	}
	{
		/* card status: four indices of 16 bits, the number of slots, then per slot: the card's state (0 absent, 1 present, 2 error),
		 * UPIN state and retries, PUK retries, error code, the applications' count, and per application: type (1 SIM, 2 USIM, 3 RUIM,
		 * 4 CSIM, 5 ISIM), state (0 unknown, 1 detected, 2 PIN1 wanted, 3 PUK1 wanted, 4 personalization, 5 PIN1 blocked, 6 illegal,
		 * 7 READY), then 11 bytes of personalization and PIN states, and the AID */
		static const char *const card_states[] = { "ABSENT", "PRESENT", "ERROR" };
		static const char *const app_states[] = { "unknown", "detected", "PIN1 WANTED", "PUK1 wanted", "personalization", "PIN1 blocked",
			"illegal", "READY" };
		unsigned at = 8, slots = v[8], first_card = ~0u, primary_gw = (unsigned)(v[0] | v[1] << 8);
		uint8_t ready_aid[1 + 32] = { 0 };     /* the AID (a length, then the bytes) of a READY USIM in logical slot 1 */

		tell("mpss: uim: the primary GW application is slot %u application %u (0xff: none)\n", v[1], v[0]);
		at = 9;
		for (unsigned slot = 0; slot < slots && at + 6 <= size; slot++) {
			unsigned card = v[at], apps = v[at + 5];

			tell("mpss: uim: SLOT %u: THE CARD IS %s (%u), UPIN state %u, error %u, %u applications\n", slot + 1,
			    card < 3 ? card_states[card] : "?", card, v[at + 1], v[at + 4], apps);
			if (slot == 0) {
				first_card = card;
			}
			at += 6;
			for (unsigned a = 0; a < apps && at + 7 <= size; a++) {
				/* libqmi's "UIM Card Status": type, state, personalization state, feature, retries, unblock retries, the AID
				 * (a length and the bytes), UPIN replaces PIN1, PIN1 state, PIN1 retries, PUK1 retries, PIN2 state, retries, PUK2 */
				unsigned type = v[at], state = v[at + 1], aid = v[at + 6], pin = at + 7 + aid;

				tell("mpss: uim:   application %u: type %u, state %u (%s), PIN1 state %u (0 unknown, 1 enabled not verified, 2 enabled verified, "
				    "3 disabled, 4 blocked, 5 permanently blocked), retries %u\n", a, type, state, state < 8 ? app_states[state] : "?",
				    pin + 1 < size ? v[pin + 1] : 0, pin + 2 < size ? v[pin + 2] : 0);
				if (card == 1 && state == 7 && sim_slot_ready == 0) {
					sim_slot_ready = slot + 1;
				}
				/* a USIM (or SIM) in logical slot 1 that is READY, or only "detected" (cycle 37: the card sits in slot 1 with its
				 * application detected and never initialized, as no provisioning session names it): either is provisioned below */
				if (slot == 0 && card == 1 && (state == 7 || state == 1) && (type == 2 || type == 1) && aid <= 32 && at + 7 + aid <= size) {
					ready_aid[0] = (uint8_t)aid;
					memcpy(ready_aid + 1, v + at + 7, aid);
				}
				at += 7 + aid + 7;
			}
		}
		/*
		 * The first (logical) slot is the primary subscription's, the one NAS registers with. On this phone
		 * (cycle 30) the card there is "ERROR" while the SIM sits READY in slot 2: logical slot 1 is pointed at
		 * physical slot 2 (UIM Switch Slot: TLV 1 the logical slot, TLV 2 the physical one, both from 1), as
		 * Android's telephony does with its dual-SIM mapping (modem_sim_switch=0: not).
		 */
		/*
		 * The primary GW provisioning session: which application the subscription NAS registers with uses.
		 * After the slots are switched it is "none" (0xffff: cycle 32), and the modem sits in power save
		 * with no service: the READY USIM of logical slot 1 is made the primary GW application (UIM
		 * Change Provisioning Session: session type 0, activate 1, the slot and the AID).
		 */
		if (primary_gw == 0xffff && ready_aid[0] != 0 && !sim_provisioned && uim_port != NULL) {
			uint8_t pr[7 + 5 + 3 + 2 + 32];
			unsigned n = 0;

			pr[n++] = 0; pr[n++] = 0x37; pr[n++] = 0;
			pr[n++] = UIM_CHANGE_PROVISIONING_SESSION & 0xff; pr[n++] = UIM_CHANGE_PROVISIONING_SESSION >> 8;
			pr[n++] = 0; pr[n++] = 0;       /* the length, below */
			pr[n++] = 0x01; pr[n++] = 2; pr[n++] = 0; pr[n++] = 0; pr[n++] = 1;   /* primary GW, activate */
			pr[n++] = 0x10; pr[n++] = (uint8_t)(2 + ready_aid[0]); pr[n++] = 0;
			pr[n++] = 1;                    /* logical slot 1 */
			pr[n++] = ready_aid[0];
			memcpy(pr + n, ready_aid + 1, ready_aid[0]);
			n += ready_aid[0];
			pr[5] = (uint8_t)(n - 7); pr[6] = (uint8_t)((n - 7) >> 8);
			sim_provisioned = true;
			tell("mpss: uim: THE USIM OF SLOT 1 IS MADE THE PRIMARY GW APPLICATION (AID of %u bytes; its state is looked at again)\n",
			    ready_aid[0]);
			qrtr_send(uim_port, uim_node, uim_port_number, pr, n);
		}
		if (first_card != 1 && sim_slot_ready > 1 && !sim_slot_switched && !option("modem_sim_switch_off") && uim_port != NULL) {
			uint8_t sw[7 + 4 + 7] = { 0, 0x34, 0, UIM_SWITCH_SLOT & 0xff, UIM_SWITCH_SLOT >> 8, 11, 0,
						  1, 1, 0, 1, 2, 4, 0, (uint8_t)sim_slot_ready, 0, 0, 0 };

			sim_slot_switched = true;
			tell("mpss: uim: LOGICAL SLOT 1 IS POINTED AT PHYSICAL SLOT %u, where the card is ready\n", sim_slot_ready);
			qrtr_send(uim_port, uim_node, uim_port_number, sw, sizeof(sw));
		}
	}
}

static void
nas2_receive(__unused void *context, __unused uint32_t node, __unused uint32_t port, const void *data, size_t length)
{
	const uint8_t *m = data;
	uint16_t size = 0;
	const uint8_t *v;

	if (length < 7) {
		return;
	}
	probe_dump("nas", m, length);
	if ((m[3] | m[4] << 8) == NAS_GET_SYSTEM_SELECTION_PREFERENCE) {
		uint32_t mode = ~0u, selection = ~0u, emergency = ~0u, roaming = ~0u, domain = ~0u, voice = ~0u;

		if ((v = qmi_tlv(m, length, 0x11, &size)) != NULL && size >= 2) {
			mode = (uint32_t)(v[0] | v[1] << 8);
		}
		if ((v = qmi_tlv(m, length, 0x16, &size)) != NULL && size >= 1) {
			selection = v[0];
		}
		if ((v = qmi_tlv(m, length, 0x10, &size)) != NULL && size >= 1) {
			emergency = v[0];
		}
		if ((v = qmi_tlv(m, length, 0x14, &size)) != NULL && size >= 1) {
			roaming = v[0];
		}
		if ((v = qmi_tlv(m, length, 0x18, &size)) != NULL && size >= 4) {
			domain = (uint32_t)(v[0] | v[1] << 8 | v[2] << 16 | v[3] << 24);
		}
		if ((v = qmi_tlv(m, length, 0x20, &size)) != NULL && size >= 4) {
			voice = (uint32_t)(v[0] | v[1] << 8 | v[2] << 16 | v[3] << 24);
		}
		tell("mpss: nas: SYSTEM SELECTION: mode preference %#x (bits: 1 CDMA, 2 EVDO, 4 GSM, 8 UMTS, 0x10 LTE, 0x20 TD-SCDMA, 0x40 5GNR), network "
		    "selection %u (0 automatic, 1 manual), emergency mode %u, roaming %u, service domain %u (0 CS only, 1 PS only, 2 CS+PS), "
		    "voice domain %u (0 CS only, 1 PS only, 2 CS preferred, 3 PS preferred)\n", mode, selection, emergency, roaming, domain, voice);
	} else if ((m[3] | m[4] << 8) == NAS_SET_SYSTEM_SELECTION_PREFERENCE) {
		tell("mpss: nas: the modem answers SET SYSTEM SELECTION PREFERENCE (LTE only: mode preference 0x0010)\n");
	} else if ((m[3] | m[4] << 8) == NAS_INITIATE_NETWORK_REGISTER) {
		tell("mpss: nas: the modem answers INITIATE NETWORK REGISTER (automatic or manual)\n");
	} else if ((m[3] | m[4] << 8) == NAS_GET_SYSTEM_INFO) {
		/* per radio: service status (0 none, 1 limited, 2 available, 3 limited regional, 4 power save), true status, data path;
		 * and the SIM reject reason (0x27: 0 available, 1 not available, 2 CS invalid, 3 CS+PS invalid, 4 PS invalid) */
		static const char *const radios[] = { "GSM", "WCDMA", "LTE" };
		static const uint8_t types[] = { 0x12, 0x13, 0x14 };
		uint32_t reject = ~0u;
		uint32_t ims_voice = ~0u, lte_voice = ~0u;
		char line[160] = "";
		size_t at = 0;

		for (unsigned r = 0; r < 3; r++) {
			if ((v = qmi_tlv(m, length, types[r], &size)) != NULL && size >= 3) {
				at += (size_t)snprintf(line + at, sizeof(line) - at, "%s service %u (true %u, data path %u); ", radios[r], v[0], v[1], v[2]);
			}
		}
		if ((v = qmi_tlv(m, length, 0x27, &size)) != NULL && size >= 4) {
			reject = (uint32_t)(v[0] | v[1] << 8 | v[2] << 16 | v[3] << 24);
		}
		if ((v = qmi_tlv(m, length, 0x29, &size)) != NULL && size >= 1) {
			ims_voice = v[0];
		}
		if ((v = qmi_tlv(m, length, 0x2a, &size)) != NULL && size >= 4) {
			lte_voice = (uint32_t)(v[0] | v[1] << 8 | v[2] << 16 | v[3] << 24);
		}
		tell("mpss: nas: SYSTEM INFO: %sSIM reject %u (0 available, 1 not available, 2 CS invalid, 3 CS and PS invalid, 4 PS invalid)\n",
		    line, reject);
		tell("mpss: nas: VOICE: IMS voice support %u (0 no, 1 yes), LTE voice domain %u (0 none, 1 IMS, 2 1X, 3 3GPP)\n",
		    ims_voice, lte_voice);
	}
}

static void
uim_server(__unused void *context, bool arrived, uint32_t service, __unused uint32_t version, __unused uint32_t instance, uint32_t node,
    uint32_t port)
{
	if (service != QMI_UIM) {
		return;
	}
	if (arrived) {
		uim_node = node;
		uim_port_number = port;
	} else if (node == uim_node && port == uim_port_number) {
		uim_node = uim_port_number = 0;
	}
}

static void
nas2_server(__unused void *context, bool arrived, uint32_t service, __unused uint32_t version, __unused uint32_t instance, uint32_t node,
    uint32_t port)
{
	if (service != QMI_NAS) {
		return;
	}
	if (arrived) {
		nas2_node = node;
		nas2_port_number = port;
	} else if (node == nas2_node && port == nas2_port_number) {
		nas2_node = nas2_port_number = 0;
	}
}

static void
sim_probe_open(void)
{
	if (uim_port == NULL) {
		uim_port = qrtr_open(uim_receive, uim_server, NULL);
		if (uim_port != NULL) {
			qrtr_lookup(uim_port, QMI_UIM, 0, 0);
		}
	}
	if (nas2_port == NULL) {
		nas2_port = qrtr_open(nas2_receive, nas2_server, NULL);
		if (nas2_port != NULL) {
			qrtr_lookup(nas2_port, QMI_NAS, 0, 0);
		}
	}
}

/* The three questions, sent; the answers come to uim_receive() and nas2_receive(). */
static void
sim_probe(void)
{
	uint8_t card[7] = { 0, 0x31, 0, UIM_GET_CARD_STATUS & 0xff, UIM_GET_CARD_STATUS >> 8, 0, 0 };
	uint8_t selection[7] = { 0, 0x32, 0, NAS_GET_SYSTEM_SELECTION_PREFERENCE & 0xff, NAS_GET_SYSTEM_SELECTION_PREFERENCE >> 8, 0, 0 };
	uint8_t reg[11] = { 0, 0x33, 0, NAS_INITIATE_NETWORK_REGISTER & 0xff, NAS_INITIATE_NETWORK_REGISTER >> 8, 4, 0, 1, 1, 0, 1 };
	uint8_t lte[26] = { 0, 0x37, 0, NAS_SET_SYSTEM_SELECTION_PREFERENCE & 0xff, NAS_SET_SYSTEM_SELECTION_PREFERENCE >> 8, 19, 0,
	    0x11, 2, 0, 0x10, 0,             /* mode preference: LTE only */
	    0x18, 4, 0, 2, 0, 0, 0,          /* service domain preference: CS+PS */
	    0x23, 4, 0, 3, 0, 0, 0 };        /* voice domain preference: PS preferred */
	uint8_t lte_manual[19] = { 0, 0x39, 0, NAS_INITIATE_NETWORK_REGISTER & 0xff, NAS_INITIATE_NETWORK_REGISTER >> 8, 12, 0,
	    0x01, 1, 0, 2, 0x10, 5, 0, 0xcc, 0x01, 0x0b, 0x00, 0x08 };

	if (uim_port != NULL && uim_port_number != 0) {
		printf("mpss: uim: about to ask for the card's status (node %u port %u)\n", uim_node, uim_port_number);
		qrtr_send(uim_port, uim_node, uim_port_number, card, sizeof(card));
	} else {
		printf("mpss: uim: NOT THERE: the card's status is not asked\n");
	}
	if (nas2_port != NULL && nas2_port_number != 0) {
		bool already_registered = nas.state.registered != 0;
		printf("mpss: nas: about to ask for the system selection preference, and for automatic registration (node %u port %u)\n",
		    nas2_node, nas2_port_number);
		qrtr_send(nas2_port, nas2_node, nas2_port_number, selection, sizeof(selection));
		if (already_registered && !option("modem_rat_lte_manual") && !option("modem_rat_lte")) {
			tell("mpss: nas: already registered; keeping the current selection and registration untouched\n");
		} else {
			if (already_registered)
				tell("mpss: nas: already registered; re-selecting LTE after MCFG arrival\n");
			if (option("modem_rat_lte") || option("modem_rat_lte_manual")) {
				qrtr_send(nas2_port, nas2_node, nas2_port_number, lte, sizeof(lte));
				tell("mpss: nas: LTE ONLY IS ASKED (Set System Selection Preference, mode preference 0x0010, service domain CS+PS, voice domain PS preferred)\n");
			}
			if (option("modem_rat_lte_manual")) {
				hakios_manual_lte_requested = true;
				hakios_manual_lte_dropped = true;
				hakios_manual_lte_registered = false;
				qrtr_send(nas2_port, nas2_node, nas2_port_number, lte_manual, sizeof(lte_manual));
				tell("mpss: nas: MANUAL REGISTRATION ASKED (MCC 460, MNC 11, LTE)\n");
			} else {
				qrtr_send(nas2_port, nas2_node, nas2_port_number, reg, sizeof(reg));
			}
		}
	}
}

static void
sim_probe_close(void)
{
	if (uim_port != NULL) {
		qrtr_close(uim_port);
		uim_port = NULL;
	}
	if (nas2_port != NULL) {
		qrtr_close(nas2_port);
		nas2_port = NULL;
	}
	uim_node = uim_port_number = nas2_node = nas2_port_number = 0;
	sim_slot_ready = 0;
	sim_slot_switched = sim_provisioned = sim_register_again = false;
}

static bool
step_nas(void)
{
	if (modem_native_bridge) {
		bool transport = dsp_started && qrtr_peer_seen && qrtr_hellos != 0 &&
		    glink.channel[CHANNEL_QRTR].open;
		uint64_t began;
		unsigned waited_ms = 0;

		announce("native bridge mode: do not open DMS/NAS/WDS or attach en1; wait for the existing IPA data path, then hand the running QRTR link to the single owner");
		if (!transport) {
			tell("mpss: native: QRTR link did not become ready; the bridge and legacy owners both stay off\n");
			return false;
		}
		began = now_us();
		if (!hakios_ipa_data_ready()) {
			tell("mpss: native: QRTR link is up; waiting up to %u ms for the existing IPA data path before bridge attach\n",
			    MARS_QBB_IPA_READY_WAIT_MS);
			while (!hakios_ipa_data_ready() && waited_ms < MARS_QBB_IPA_READY_WAIT_MS) {
				sleep_ms(10);
				waited_ms += 10;
			}
		}
		if (!hakios_ipa_data_ready()) {
			tell("mpss: native: QRTR is up but the existing IPA data path is not ready after %llu ms; no bridge attach, retry, or legacy fallback\n",
			    (unsigned long long)((now_us() - began) / 1000));
			return false;
		}
		tell("mpss: native: QRTR and the existing IPA data path are ready (%llu ms wait); the link thread will claim the bridge on its next turn\n",
		    (unsigned long long)((now_us() - began) / 1000));
		__atomic_store_n(&native_bridge_ready, true, __ATOMIC_RELEASE);
		return true;
	}
	uint32_t wait_seconds = 90, online = 1, profile_query = 0;
	uint64_t began, asked_online = 0;
	bool registered = false, is_online = false, probed = option("modem_sim_probe_off"), probed_again = false, profile_started = false, detach_sent = false;
	uint64_t probed_at = 0, watched_at = 0, data_deadline = 0, profile_ready_at = 0, mcfg_ready_at = 0;
	uint32_t data_wait = 40;        /* seconds to keep trying the data session after registration */

	if (!glink.channel[CHANNEL_QRTR].open) {
		return false;
	}
	PE_parse_boot_argn("modem_nas_wait", &wait_seconds, sizeof(wait_seconds));
	PE_parse_boot_argn("modem_online", &online, sizeof(online));
	PE_parse_boot_argn("modem_data_wait", &data_wait, sizeof(data_wait));
	PE_parse_boot_argn("modem_wds_profile_query", &profile_query, sizeof(profile_query));
	announce("look the modem's services up as they come (they take some 30 s): DMS asked to put the modem online as soon as it is "
	    "there (modem_online=0: not), NAS asked for the serving system and the signal every second, until the modem is registered "
	    "with a signal read or modem_nas_wait seconds (default 90) are over");
	dms_port = qrtr_open(dms_receive, dms_server, NULL);
	if (dms_port == NULL || qrtr_lookup(dms_port, QMI_DMS, 0, 0) != 0) {
		printf("mpss: %u: no port for DMS\n", step);
		return false;
	}
	if (hakios_nas_client_open(&nas, &qrtr_ops, nas_changed, NULL) != 0) {
		printf("mpss: %u: no port for NAS\n", step);
		return false;
	}
	nas_opened = true;
	if (!probed) {
		sim_probe_open();
	}
	wds_open();
	began = now_us();
	while (now_us() - began < wait_seconds * 1000000ull) {
		if (mcfg_seen && mcfg_ready_at == 0) {
			mcfg_ready_at = now_us();
		}
		if (online && !is_online && dms_port_number != 0 && now_us() - asked_online > 5000000ull) {
			if (option("modem_rat_lte") && nas2_port_number != 0) {
				static const uint8_t lte_pre[] = { 0, 0x3f, 0, 0x33, 0, 9, 0, 0x11, 2, 0, 0x10, 0, 0x17, 1, 0, 0 };
				int rc_pre = qrtr_send(nas2_port, nas2_node, nas2_port_number, lte_pre, sizeof(lte_pre));
				tell("mpss: nas: R185 pre-online LTE-only (0x10) sent rc=%d\n", rc_pre);
				sleep_ms(200);
			}
			asked_online = now_us();
			is_online = dms_online();       /* (asked again every five seconds until the modem agrees) */
			if (is_online && option("modem_rat_lte") && nas2_port_number != 0) {
				static const uint8_t lte_post[] = { 0, 0x40, 0, 0x33, 0, 9, 0, 0x11, 2, 0, 0x10, 0, 0x17, 1, 0, 0 };
				int rc_post = qrtr_send(nas2_port, nas2_node, nas2_port_number, lte_post, sizeof(lte_post));
				tell("mpss: nas: R186 post-online LTE-only (0x10) sent rc=%d\n", rc_post);
			}
		}
		if (mcfg_ready_at != 0 && !detach_sent && option("modem_rat_lte_manual") && nas.state.registered &&
		    now_us() - mcfg_ready_at >= 1000000ull) {
			/* NAS PS DETACH was accepted but left the modem registered. Cycle the RF through
			 * DMS LOW_POWER -> ONLINE once (the same effect as Android airplane mode), so the
			 * next attach is fresh and uses the VoLTE MCFG already loaded. */
			bool low_ok, online_ok;
			detach_sent = true;
			if (!probed && uim_port_number != 0 && nas2_port_number != 0) {
				sim_probe();
				probed = true;
				probed_at = now_us();
				tell("mpss: nas: LTE-only selection and manual registration sent BEFORE the RF cycle\n");
			}
			tell("mpss: nas: MCFG is ready; cycling RF through DMS LOW_POWER then ONLINE before the LTE attach\n");
			low_ok = dms_set_mode(1);
			sleep_ms(2500);
			online_ok = dms_set_mode(0);
			tell("mpss: nas: RF cycle done (low power %s, online %s); waiting before manual LTE register\n",
			    low_ok ? "accepted" : "refused", online_ok ? "accepted" : "refused");
			mcfg_ready_at = now_us();
		}
		if (!probed && uim_port_number != 0 && nas2_port_number != 0 &&
		    ((mcfg_ready_at != 0 && now_us() - mcfg_ready_at >= (detach_sent ? 5000000ull : 1500000ull)) ||
		     (detach_sent == false && now_us() - began > 45000000ull))) {
			sleep_ms(200);                  /* let the ports settle; select LTE right after the MCFG arrives */
			sim_probe();
			probed = true;
			probed_at = now_us();
		}
		if (probed && sim_slot_switched && !probed_again && now_us() - probed_at > 6000000ull) {
			/* the slots switched: the card's status, the selection and the registration asked once more */
			probed_again = true;
			sim_probe();
		}
		if (sim_register_again && nas2_port_number != 0) {
			uint8_t reg[11] = { 0, 0x38, 0, NAS_INITIATE_NETWORK_REGISTER & 0xff, NAS_INITIATE_NETWORK_REGISTER >> 8, 4, 0, 1, 1, 0, 1 };

			sim_register_again = false;
			sleep_ms(3000);
			qrtr_send(nas2_port, nas2_node, nas2_port_number, reg, sizeof(reg));
			printf("mpss: nas: automatic registration asked for again after the provisioning\n");
		}
		if (probed && now_us() - watched_at > 10000000ull && uim_port_number != 0 && nas2_port_number != 0) {
			/* every ten seconds: the card's state as it initializes, and the system's service status */
			uint8_t card[7] = { 0, 0x35, 0, UIM_GET_CARD_STATUS & 0xff, UIM_GET_CARD_STATUS >> 8, 0, 0 };
			uint8_t info[7] = { 0, 0x36, 0, NAS_GET_SYSTEM_INFO & 0xff, NAS_GET_SYSTEM_INFO >> 8, 0, 0 };

			watched_at = now_us();
			qrtr_send(uim_port, uim_node, uim_port_number, card, sizeof(card));
			qrtr_send(nas2_port, nas2_node, nas2_port_number, info, sizeof(info));
		}
		if (nas.connected) {
			nas_polls += hakios_nas_client_poll(&nas) == 0;
		}
		if (profile_started && now_us() - profile_ready_at >= 2000000ull) {
			bool send;

			lck_mtx_lock(&profile_lock);
			send = !profile_ready;
			profile_ready = true;
			lck_mtx_unlock(&profile_lock);
			if (send) {
				profile_send();
			}
		}
		wds_advance();          /* bind / start / retry the data session on its own clock */
		ims_wds_advance();
		sleep_ms(1000);
		if (nas.state.registered) {
			if (!registered) {
				registered = true;
				data_deadline = now_us() + (uint64_t)data_wait * 1000000ull;
				if (profile_query != 0 && !profile_started) {
					profile_started = true;
					profile_ready_at = now_us();
					profile_open();
				}
				tell("mpss: nas: registered; the data session is given up to %u s to come up\n", data_wait);
			}
			/* stay in the loop until the data session is up or the data deadline passes */
			if ((wds_up || option("modem_data_off") || now_us() > data_deadline) &&
			    (!profile_started || (profile_ready && now_us() - profile_ready_at >= 9000000ull))) {
				break;
			}
		}
	}
	cellular_up = nas.connected;
	profile_wait();
	/* Manual-LTE diagnostic mode: keep the UIM/NAS probe ports alive so
	 * nas_thread can re-assert selection when MCFG arrives late or NAS drops. */
	if (!option("modem_rat_lte") && !option("modem_rat_lte_manual")) {
		sim_probe_close();
	}
	if (!keep) {
		wds_close();
	}
	if (ipa_loaded && !option("modem_ipa_quiet")) {
		ipa_status("at the end of step 11");
		ipa_space_faults("at the end of step 11");
	}
	{
		struct smp2p words;

		if (dsp_words(&words)) {
			show_words("the modem's item now", &words);
		}
	}
	tell("mpss: %u: after %llu ms: DMS %s, the modem %s; NAS %s (node %u port %u), asked %u times, answered %u, %u changes; %s; "
	    "signal %s%d dBm (%s), %u bars\n", step, (now_us() - began) / 1000, dms_port_number ? "there" : "NOT THERE", is_online ?
	    "online" : "NOT PUT ONLINE", nas.connected ? "there" : "NOT THERE", nas.peer_node, nas.peer_port, nas_polls, nas.answers,
	    nas_changes, registered ? "REGISTERED WITH A NETWORK" : nas.state.registered ? "registered" : "not registered",
	    nas.state.has_signal ? "" : "none read, ", nas.state.has_signal ? nas.state.dbm : 0, radio_name(nas.state.radio_interface),
	    nas.state.bars);
	return nas.connected;
}

/* With modem=1: NAS asked every two seconds while the modem runs, on a thread of its own. */
static volatile bool nas_wanted, nas_runs;
static uint64_t voice_ready_since;

static void
nas_thread(__unused void *parameter, __unused wait_result_t result)
{
	while (nas_wanted) {
		bool ready;
		/* hakios-nasprobe: what the client has heard and what the state is, every ten seconds */
		{
			static unsigned ticks;

			if (ticks++ % 5 == 0) {
				printf("mpss: nas keepalive: connected %d answers %u polls %u registered %d signal %d dbm %d bars %u "
				    "radio %u mcc %u mnc %u operator \"%s\" ims-voice %d lte-domain %d\n", nas.connected, nas.answers, nas_polls,
				    nas.state.registered, nas.state.has_signal, nas.state.dbm, nas.state.bars,
				    nas.state.radio_interface, nas.state.mcc, nas.state.mnc, nas.state.operator_name,
				    nas.state.ims_voice_support, nas.state.lte_voice_domain);
				if (ims_pdn_enabled) {
					lck_mtx_lock(&ims_lock);
					printf("mpss: ims keepalive: ready %d failed %d bound %d family %d handle %u mcfg %d result %d error %d call-end %d verbose %d/%d pending %#x start-pending %d ip \"%s\" pcscf \"%s\" pdc-port %d num %u pending %#x done %d active \"%s\" desc \"%s\" mcfg-name \"%s\"\n",
					    ims_ready, ims_failed, ims_wds_bound, ims_family_set, ims_wds_handle,
					    mcfg_seen, ims_result, ims_error, ims_last_call_end, ims_last_verbose_type,
					    ims_last_verbose_reason, ims_wds_pending_message, ims_start_pending,
					    ims_ip_string, ims_pcscf, pdc_port != NULL, pdc_port_number,
					    pdc_pending_message, pdc_done, pdc_active_string, pdc_description, mcfg_name);
					lck_mtx_unlock(&ims_lock);
				}
			}
		}

		if (nas_opened && nas.connected) {
			nas_polls += hakios_nas_client_poll(&nas) == 0;
			/* nas.state is the live state; repeated reports are not changes. */
			cellular_publish(&nas.state);
		}
		if (hakios_manual_lte_requested) {
			if (!nas.state.registered) {
				hakios_manual_lte_dropped = true;
				hakios_manual_lte_registered = false;
			} else if (hakios_manual_lte_dropped) {
				if (!hakios_manual_lte_registered) {
					tell("mpss: nas: fresh registration after manual LTE request; IMS may now come up\n");
					tell("mpss: imsd: reopen check: option=%d old-port=%u\n", option("modem_imsd_reopen") ? 1 : 0,
					    imsd_test_port != NULL ? imsd_test_port->number : 0);
					if (option("modem_imsd_reopen") && imsd_test_port != NULL) {
						tell("mpss: imsd: re-announcing existing service 770 on port %u after fresh LTE registration\n", imsd_test_port->number);
						qrtr_announce(0, 4, false);
						tell("mpss: imsd: existing service 770 announcement sent\n");
					}
				}
				hakios_manual_lte_registered = true;
			}
		}
		/* mcfg-independent: first selection even while auto-registration is
		 * briefly up, then every 5 s while NAS is unregistered. */
		if ((option("modem_rat_lte") || option("modem_rat_lte_manual")) && nas2_port_number != 0) {
			static uint64_t rat_retry_at;
			uint64_t rat_now = now_us();
			if (!nas.state.registered && (rat_retry_at == 0 || rat_now - rat_retry_at >= 5000000ull)) {
				rat_retry_at = rat_now;
				tell("mpss: nas: re-asserting manual LTE selection/registration while unregistered\n");
				sim_probe();
			} else if (nas.state.registered) {
				rat_retry_at = rat_now;  /* never re-select a live registration */
			}
		}
		ims_wds_advance();
		wds_advance();
		if (pdc_port != NULL && pdc_port_number != 0 && !pdc_done && pdc_last_try != 0 &&
		    now_us() - pdc_last_try > 5000000ull) {
			pdc_send_selected();
		}
		ready = nas_opened && nas.connected && nas.state.registered && wds_up && ipa_driver_ready &&
		    (!ims_pdn_enabled || ims_ready);
		if (ready) {
			if (voice_ready_since == 0) {
				voice_ready_since = now_us();
			}
		} else {
			voice_ready_since = 0;
		}
		hakios_voice_data_ready(voice_early_enabled ||
		    (voice_ready_since != 0 && now_us() - voice_ready_since >= 2000000ull));
		if (voice_late_enabled != 0 && !voice_late_opened && voice_ready_since != 0 &&
		    now_us() - voice_ready_since >= 2000000ull) {
			voice_late_opened = true;
			hakios_voice_set_snapshot(voice_snapshot);
			tell("mpss: voice: readiness ims enabled=%u ready=%d dcm required=%u active=%u\n",
			    ims_pdn_enabled ? 1u : 0u, ims_ready, ims_dcm_bearer_required ? 1u : 0u,
			    imsd_dcm_active ? 1u : 0u);
			tell("mpss: voice: opening the voice port now that IMS data is ready\n");
			hakios_voice_open(&qrtr_ops);
		}
		if (voice_autodial_enabled != 0) {
			uint8_t call_id = 0, call_state = 0;
			bool present = hakios_voice_call_info(&call_id, &call_state);

			/* b32 showed registered at 70.9/74.9 s but deregistered at 77.6 s,
			 * before the old 15-second delay dialled.  Use the registration
			 * observer supplied by IMSA, not merely the data-session age. */
			if (!voice_autodial_attempted && voice_ready_since != 0 && hakios_voice_ims_registered()) {
				int dial_result = hakios_voice_dial("10086");
				voice_last_result = dial_result;
				tell("mpss: voice: autodial 10086 -> %d\n", dial_result);
				/* A status query may still own the control client.  Leaving
				 * this registered state pending lets the next 2 s turn retry. */
				if (dial_result != EBUSY) {
					voice_autodial_attempted = true;
					voice_autodial_at = now_us();
				}
			}
			if (voice_autodial_attempted && !voice_autoend_done && voice_autoend_seconds > 0 &&
			    now_us() - voice_autodial_at >= (uint64_t)voice_autoend_seconds * 1000000ull) {
				unsigned id = present ? call_id : 1;
				voice_autoend_done = true;
				voice_last_result = hakios_voice_end((uint8_t)id);
				tell("mpss: voice: autoend id %u (present %d) -> %d\n", id, present, voice_last_result);
			}
		}
		hakios_voice_poll();
		for (unsigned ms = 0; ms < 2000 && nas_wanted; ms += 100) {
			sleep_ms(100);
		}
	}
	hakios_voice_data_ready(false);
	nas_runs = false;
	thread_terminate(current_thread());
}

static void
nas_start(void)
{
	thread_t thread;

	nas_wanted = nas_runs = true;
	if (kernel_thread_start(nas_thread, NULL, &thread) != KERN_SUCCESS) {
		nas_wanted = nas_runs = false;
		return;
	}
	thread_deallocate(thread);
}

/* The questions end before the link does. */
static void
nas_stop(void)
{
	stop_trace("\nmpss: stop-trace: nas_stop enter, runs=%d, wanted=%d, opened=%d\n", nas_runs, nas_wanted, nas_opened);
	if (nas_runs) {
		nas_wanted = false;
		for (unsigned ms = 0; ms < 3000 && nas_runs; ms++) {
			sleep_ms(1);
		}
		stop_trace("mpss: stop-trace: nas wait over, runs=%d\n", nas_runs);
	}
	if (nas_opened) {
		stop_trace("mpss: stop-trace: hakios_nas_client_close begin\n");
		hakios_nas_client_close(&nas);
		nas_opened = false;
		stop_trace("mpss: stop-trace: hakios_nas_client_close returned\n");
	}
	stop_trace("mpss: stop-trace: hakios_voice_close begin\n");
	hakios_voice_close();
	stop_trace("mpss: stop-trace: hakios_voice_close returned\n");
	if (dms_port != NULL) {
		qrtr_close(dms_port);
		dms_port = NULL;
	}
	stop_trace("mpss: stop-trace: rmtfs_stop begin\n");
	rmtfs_stop();
	stop_trace("mpss: stop-trace: rmtfs_stop returned; nas_stop returning\n");
	cellular_up = cellular_registered = cellular_bars = cellular_dbm = cellular_radio = 0;
}

/* ---- the steps, and their end ----------------------------------------------------------------------- */

static bool (*const steps[STEPS])(void) = {
	step_survey, step_firmware, step_mailbox, step_header, step_image, step_our_item, step_start, step_queues, step_link,
	step_qrtr, step_nas,
};

static bool keep;                       /* the DSP and the link stay up while the system runs (modem_keep, modem=1) */

static void
steps_over(uint32_t done)
{
	lck_mtx_lock(&dsp_lock);
	if (dsp_started && done == last_step && keep) {
		printf("mpss: THE MODEM STAYS ON while the system runs%s\n", link_runs ? ", and the link with it" : "");
	} else if (dsp_started) {
		dsp_shutdown("the steps are over");
	}
	lck_mtx_unlock(&dsp_lock);
}

/* When the run ends in order: a DSP that runs is shut down, for the next kernel to start again. */
void
hakios_mpss_stop(void)
{
	stop_trace("\nmpss: stop-trace: hakios_mpss_stop enter native=%d native_ready=%d native_started=%d dsp_started=%d link_runs=%d\n", modem_native_bridge, native_bridge_ready, native_bridge_started, dsp_started, link_runs);
	stop_trace("mpss: stop-trace: hakios_mpss_stop calls wds_close\n");
	wds_close();                            /* release the IMS session while the modem is still attached and QRTR is fully alive */
	stop_trace("mpss: stop-trace: hakios_mpss_stop wds_close returned; calls nas_stop\n");
	nas_stop();                             /* then end the questions, while the modem still listens */
	stop_trace("mpss: stop-trace: hakios_mpss_stop nas_stop returned; acquiring dsp_lock\n");
	lck_mtx_lock(&dsp_lock);
	stop_trace("mpss: stop-trace: hakios_mpss_stop got dsp_lock dsp_started=%d\n", dsp_started);
	if (dsp_started) {
		unsigned services = 0;
		uint32_t node = qrtr_peer;
		bool linked = qrtr_peer_seen;
		bool down;

		for (unsigned i = 0; i < sizeof(qrtr_servers) / sizeof(qrtr_servers[0]); i++) {
			services += qrtr_servers[i].there;
		}
		down = dsp_shutdown("the run is about to end");
		stop_trace("mpss: stop-trace: hakios_mpss_stop dsp_shutdown returned down=%d stopped_by_word=%d\n", down, stopped_by_its_word);
		/* (said again at the end: a long run's log keeps its beginning and its end, and the middle may be gone) */
		tell("mpss: ims-rtp summary: port=%u req=%u rsp=%u ind=%u last_msg=%#x last_txn=%#x\n",
		    __atomic_load_n(&ims_rtp_adv_port, __ATOMIC_RELAXED),
		    __atomic_load_n(&ims_rtp_req_cnt, __ATOMIC_RELAXED),
		    __atomic_load_n(&ims_rtp_rsp_cnt, __ATOMIC_RELAXED),
		    __atomic_load_n(&ims_rtp_ind_cnt, __ATOMIC_RELAXED),
		    __atomic_load_n(&ims_rtp_last_msg, __ATOMIC_RELAXED),
		    __atomic_load_n(&ims_rtp_last_txn, __ATOMIC_RELAXED));
		{
			uint32_t _n = __atomic_load_n(&ims_rtp_req_log_n, __ATOMIC_RELAXED);
			if (_n > 4) _n = 4;
			for (uint32_t _i = 0; _i < _n; _i++) {
				tell("mpss: ims-rtp req[%u]: %s\n", _i, ims_rtp_req_log[_i]);
			}
			tell("mpss: imsd summary: req=%u pdp=%u last_msg=%#x last_txn=%#x\n",
			    __atomic_load_n(&imsd_req_cnt, __ATOMIC_RELAXED),
			    __atomic_load_n(&imsd_pdp_cnt, __ATOMIC_RELAXED),
			    __atomic_load_n(&imsd_last_msg, __ATOMIC_RELAXED),
			    __atomic_load_n(&imsd_last_txn, __ATOMIC_RELAXED));
			tell("mpss: imsd seq (mcfg=%d dt_mcfg=%lld): %s\n",
			    mcfg_seen ? 1 : 0,
			    (long long)(imsd_mcfg_ms && imsd_adv_ms ? (int64_t)(imsd_mcfg_ms - imsd_adv_ms) : -1),
			    imsd_seq[0] ? imsd_seq : "none");
			extern void hakios_qbb_get_ims_summary(int *ic_b, int *ia_b, int *ind_e,
			    uint32_t *ind_n, uint32_t *ind_m, int *r_e, int *r_st, int *s_e,
			    uint32_t *s16, uint32_t *s17);
			int _ic_b = -1, _ia_b = -1, _ind_e = -1, _r_e = -1, _r_st = -1, _s_e = -1;
			uint32_t _ind_n = 0, _ind_m = 0, _s16 = 0, _s17 = 0;
			hakios_qbb_get_ims_summary(&_ic_b, &_ia_b, &_ind_e, &_ind_n, &_ind_m,
			    &_r_e, &_r_st, &_s_e, &_s16, &_s17);
			tell("mpss: imsa summary: imsc=e%x imsa=(b=e%x ind=e%x n=%u m=%#x r=e%x st=%d s=e%x 16=%u 17=%u)\n",
			    _ic_b, _ia_b, _ind_e, _ind_n, _ind_m, _r_e, _r_st, _s_e, _s16, _s17);
			extern void hakios_qbb_get_wds_ims_summary(int *r0, int *srad, int *b, int *f, int *s,
			    uint32_t *h, int *rsn, int *vt, int *vc, int *gs, int *ip4, int *ip6, int *pc, int *mtu);
			int _r0 = -1, _srad = -1, _wb = -1, _wf = -1, _ws = -1, _rsn = -1, _vt = -1, _vc = 0, _gs = -1;
			int _ip4 = 0, _ip6 = 0, _pc = 0, _mtu = 0;
			uint32_t _wh = 0;
			hakios_qbb_get_wds_ims_summary(&_r0, &_srad, &_wb, &_wf, &_ws, &_wh, &_rsn, &_vt, &_vc, &_gs, &_ip4, &_ip6, &_pc, &_mtu);
			if (gps_loc_enabled) {
				gps_loc_update_status();
				uint32_t _pr = 0, _pp = 0, _pl = 0; hakios_bb_pds_stats(&_pr, &_pp, &_pl);
				tell("mpss: gps summary: %s pds=%u/%u(last=0x%x) nmea=\"%s\"\n", gps_loc_status_str, _pr, _pp, _pl, gps_loc_nmea_str[0] ? gps_loc_nmea_str : "-");
			}
			if (ims_ev_enabled) {
				tell("mpss: ims-ev summary: imss=(arr=%d bind=e%x ok=%u err=%u) imsa=(arr=%d bind=e%x ind=e%x st=%d n=%u) wds=(arr=%d a2=e%x af=e%x f=e%x p3=e%x s20=e%x rsn=%d v=%d/%d gs=e%x ip6=%d mtu=%d)\n",
				    ims_ev_imss_arr, ims_ev_imss_bind, ims_ev_imss_8f_ok, ims_ev_imss_8f_err,
				    ims_ev_imsa_arr, ims_ev_imsa_bind, ims_ev_imsa_ind, ims_ev_imsa_st, ims_ev_imsa_ind_n,
				    ims_ev_wds_arr, ims_ev_wds_a2, ims_ev_wds_af, ims_ev_wds_4d, ims_ev_wds_2b,
				    ims_ev_wds_20, ims_ev_wds_rsn, ims_ev_wds_vt, ims_ev_wds_vc, ims_ev_wds_2d,
				    ims_ev_wds_ip6, ims_ev_wds_mtu);
				tell("mpss: ims-ev detail: tries=%u p3_apn=\"%s\" imsa_inds=[%s]\n", ims_ev_wds_tries,
				    ims_ev_p3_apn[0] ? ims_ev_p3_apn : "?",
				    ims_ev_imsa_log[0] ? ims_ev_imsa_log : "none");
				tell("mpss: ims-ev profiles: [%s]\n", ims_ev_profiles[0] ? ims_ev_profiles : "none");
				tell("mpss: ims-ev profraw: p2=%s p5=%s p6=%s\n",
				    ims_ev_prof_raw[0][0] ? ims_ev_prof_raw[0] : "-",
				    ims_ev_prof_raw[1][0] ? ims_ev_prof_raw[1] : "-",
				    ims_ev_prof_raw[2][0] ? ims_ev_prof_raw[2] : "-");
				tell("mpss: ims-ev nd: ready=%d dl=%d rs=%d dg=%d ind=%d rx=%u na=%u lte=%d/e%x\n",
				    ims_ev_nd_ready, ims_ev_nd_dl, ims_ev_nd_rs, ims_ev_nd_dg, ims_ev_ind_sent, ims_ev_rx_n, ims_ev_na_n,
				    ims_ev_nas_lte_sent, (unsigned)ims_ev_nas_lte_err);
				tell("mpss: ims-ev post: imss8f=%d st_max=%d s16=%u s17=%u rsps=[%s] f37=(%d/e%x) full=(%d/%d@%#x,i2=%d,n2e=%d/e%x,k=%d,dr=e%x/e%x) s20s=[%s]\n",
				    ims_ev_post_imss, ims_ev_imsa_st_max, ims_ev_imsa_s16, ims_ev_imsa_s17,
				    ims_ev_imsa_rsp_log[0] ? ims_ev_imsa_rsp_log : "none", ims_ev_ipa_37_sent, (unsigned)ims_ev_ipa_37_err,
				    ims_ev_imss_full_ok, ims_ev_imss_full_err, (unsigned)ims_ev_imss_full_err_msg, ims_ev_imsa_ind2_sent,
				    ims_ev_nas2e_sent, (unsigned)ims_ev_nas2e_err, ims_ev_kick_done,
				    (unsigned)ims_ev_dms_lpm_err, (unsigned)ims_ev_dms_on_err,
				    ims_ev_s20_log[0] ? ims_ev_s20_log : "none");
				tell("mpss: ims-ev err: msg=\"%s\" raw=%s\n",
				    ims_ev_imsa_err_msg[0] ? ims_ev_imsa_err_msg : "-",
				    ims_ev_imsa_20_raw[0] ? ims_ev_imsa_20_raw : "-");
			}
			tell("mpss: wds-ims summary: r0=%d srad=%d b=e%x f=e%x s=e%x h=%#x rsn=%d vt=%d vc=%d gs=e%x ip4=%d ip6=%d pc=%d mtu=%d\n",
			    _r0, _srad, _wb, _wf, _ws, _wh, _rsn, _vt, _vc, _gs, _ip4, _ip6, _pc, _mtu);
			extern void hakios_qbb_get_reset_stats(uint32_t *reset_blk, uint32_t *activations);
			uint32_t _rblk = 0, _acts = 0;
			hakios_qbb_get_reset_stats(&_rblk, &_acts);
			tell("mpss: cc-reset summary: reset_blk=%u activations=%u\n", _rblk, _acts);
			extern const char *hakios_qbb_get_wds_prof_log(void);
			tell("mpss: wds-prof summary: [%s]\n", hakios_qbb_get_wds_prof_log());
		}
		tell("mpss: the modem is off: it had been up%s (node %u, %u services; NAS %s, %s, %u bars), it %s, and TrustZone %s\n",
		    linked ? " and linked" : ", NOT LINKED", node, services, nas.connected ? "there" : "NOT THERE", nas.state.registered ?
		    "registered" : "not registered", nas.state.bars, stopped_by_its_word ? "stopped when asked" :
		    "DID NOT SAY IT HAD STOPPED", down ? "has shut it down" : "DID NOT SHUT IT DOWN");
	}
	lck_mtx_unlock(&dsp_lock);
	stop_trace("mpss: stop-trace: hakios_mpss_stop returning, dsp_started=%d link_runs=%d\n", dsp_started, link_runs);
}

/* The same on a panic's way back to the loader: one processor, interrupts off, no lock, no sleep. */
void
hakios_mpss_quiesce(void)
{
	if (!dsp_started) {
		return;
	}
	leaving = true;
	new_from = ~0u;
	dsp_shutdown("the kernel is on its way back to the loader");
}

static void
run_steps(void)
{
	uint32_t done = 0;
	uint32_t first = option("modem_ipa_only") ? 7 : 1;

	if (first == 7) {
		image_written = true;
		printf("mpss: modem_ipa_only: the modem image is skipped; step 7 starts with the IPA\n");
	}
	for (step = first; step <= last_step; step++) {
		if (!steps[step - 1]()) {
			printf("mpss: step %u: FAILED; the steps after it are not attempted\n", step);
			break;
		}
		printf("mpss: step %u: done\n", step);
		done = step;
	}
	step = done;
	new_from = STEPS + 1;
	steps_over(done);
	printf("mpss: SUMMARY: steps %u; dms at node %#x port %u (answers %u, result %u, error %u); nas polls %u changes %u registered %d; buffer %s\n",
	    done, dms_node, dms_port_number, (unsigned)dms_answers, (unsigned)dms_result, (unsigned)dms_error,
	    nas_polls, nas_changes, nas.state.registered ? 1 : 0,
	    rmtfs_window != NULL ? "shared" : "none");
	printf("mpss: over after step %u; %s\n", done, last_write);
}

/* modem_step=N: the steps once the root is there, then back to the loader if modem_return=1 says so. */
extern int hakios_root_switched;  /* set by the storage driver when the System volume is the root */

static void
steps_thread(__unused void *parameter, __unused wait_result_t result)
{
	for (unsigned waited = 0; waited < 300 && (rootvnode == NULLVP || !hakios_root_switched); waited++) {
		sleep_ms(200);
	}
	if (rootvnode == NULLVP || !hakios_root_switched) {
		printf("mpss: no root file system within a minute: the steps are not performed\n");
	} else {
		run_steps();
	}
	if (option("modem_return")) {
		printf("mpss: back to the loader (modem_return)\n");
		loader_return();
	}
	thread_terminate(current_thread());
}

static void
whole_thread(__unused void *parameter, __unused wait_result_t result)
{
	uint64_t began = now_us();
	unsigned services = 0;

	/* (the firmware may be on the root file system, which is not mounted yet when this begins: a minute at most) */
	/* Native mode carries its firmware in the image that travels with the kernel. Do not hold the
	 * bridge for a root which the full-system boot may never switch to. The legacy steps thread
	 * still waits for the root below. */
	for (unsigned waited = 0; !modem_native_bridge && waited < 300 && (rootvnode == NULLVP || !hakios_root_switched); waited++) {
		sleep_ms(200);
	}
	if (modem_native_bridge) {
		tell("mpss-diag: native root wait done: elapsed_ms=%llu rootvnode=%s root_switched=%d\n",
		    (unsigned long long)((now_us() - began) / 1000), rootvnode == NULLVP ? "unset" : "set", hakios_root_switched);
	}
	run_steps();
	if (modem_native_bridge) {
		if (step == STEPS && dsp_started) {
			tell("mpss: native: modem firmware and QRTR transport are up after %llu ms; NAS/DMS/WDS legacy service loop was not started. The link thread owns bridge attachment and polling\n",
			    (now_us() - began) / 1000);
		} else {
			tell("mpss: native: transport step %u did not complete; neither native nor legacy upper layers start\n", step + 1);
		}
		thread_terminate(current_thread());
		return;
	}
	for (unsigned i = 0; i < sizeof(qrtr_servers) / sizeof(qrtr_servers[0]); i++) {
		services += qrtr_servers[i].there;
	}
	if (step == STEPS && dsp_started) {
		tell("mpss: THE MODEM IS UP AND LINKED, %llu ms after the kernel began on it (the root's waited for included): node %u, %u "
		    "services; NAS %s, %s, %u bars (%d dBm, %s); it stays on, asked every two seconds\n", (now_us() - began) / 1000, qrtr_peer,
		    services, nas.connected ? "there" : "NOT THERE", nas.state.registered ? "REGISTERED" : "not registered", nas.state.bars,
		    nas.state.has_signal ? nas.state.dbm : 0, radio_name(nas.state.radio_interface));
		nas_start();
	} else {
		tell("mpss: THE MODEM DID NOT COME UP: step %u failed (%s); see the kernel's own log for the steps\n", step + 1,
		    last_write);
	}
	thread_terminate(current_thread());
}

/*
 * The SoC addresses of another Qualcomm phone, from boot-args, over the first phone's built-in
 * values. Everything the modem and the IPA touch is here: the register blocks mapped at run time
 * (the AOSS and IPCC mailboxes, the RPMh controller, the shared-memory hardware lock, the IPA and
 * GSI registers and the IPA's local memory, the application processors' SMMU) and the few
 * addresses kept as values (shared memory, the command DB, the modem's memory, the SoC's internal
 * memory). A port passes soc_<name>=0x... for each that differs; tools/soc-args.py reads them off
 * the phone's own device tree. Anything not given keeps the built-in value, so the first phone
 * needs no arguments. (The RMTFS buffer has its own argument, modem_buffer.)
 */
static void
soc_override(void)
{
	static const struct { const char *arg; struct block *block; } blocks[] = {
		{ "soc_aoss", &aoss }, { "soc_ipcc", &ipcc }, { "soc_rsc", &rsc }, { "soc_smem_lock", &smem_lock },
		{ "soc_ipa_regs", &ipa_regs }, { "soc_ipa_sram", &ipa_sram }, { "soc_gsi_ee0", &gsi_ee0 }, { "soc_apps_smmu", &apps_smmu },
	};
	unsigned said = 0;

	for (unsigned i = 0; i < sizeof(blocks) / sizeof(blocks[0]); i++) {
		uint32_t phys = 0;

		if (PE_parse_boot_argn(blocks[i].arg, &phys, sizeof(phys)) && phys != 0 && blocks[i].block->base == 0) {
			blocks[i].block->phys = phys;
			said++;
		}
	}
	if (PE_parse_boot_argn("soc_smem", &smem_phys, sizeof(smem_phys)) && smem_phys == 0) {
		/* So the line was cut: "soc_smem=0x80900000" became "soc_smem=0". The boot-arg buffer is 607 bytes. */
		smem_phys = SMEM_PHYS_DEFAULT;
		printf("mpss: soc_smem was zero -- the command line was cut short; the shared memory stays at %#x\n", smem_phys);
	}
	if (smem_phys == 0) {
		smem_phys = SMEM_PHYS_DEFAULT;
	}
	PE_parse_boot_argn("soc_cmd_db", &cmd_db_phys, sizeof(cmd_db_phys));
	PE_parse_boot_argn("soc_mpss_mem", &mpss_memory, sizeof(mpss_memory));
	PE_parse_boot_argn("soc_mpss_size", &mpss_size, sizeof(mpss_size));
	PE_parse_boot_argn("mpss_setup_image", &mpss_setup_image, sizeof(mpss_setup_image));
	PE_parse_boot_argn("mpss_setup_extra", &mpss_setup_extra, sizeof(mpss_setup_extra));
	PE_parse_boot_argn("soc_imem", &ipa_imem, sizeof(ipa_imem));

	if (option("modem_imem_boot") && !imem_boot_asked) {
		/* (an experiment: ask the next boot to stop in the bootloader, so the notes outlive a reset. Done on this
		 * thread, the one that starts the modem, because TrustZone is not to be called from the link thread.
		 * The reason is a word whose meaning differs between the platforms; try the ones that are known and
		 * keep the one TrustZone accepts.) */
		static const uint32_t reasons[] = { 0x77665500u, 0x77665501u, 0x01u };
		static const uint64_t arginfos[] = { 2, 2, 2 };
		uint64_t said = 0;
		int32_t asked;

		for (unsigned i = 0; i < sizeof(reasons) / sizeof(reasons[0]); i++) {
			asked = scm("to ask for the bootloader at the next boot", SCM_CALL(1, 1), arginfos[i], reasons[i], 0, 0, 0, &said);
			printf("mpss: imem: reason %#x: TrustZone says %d (its answer %#llx)\n", reasons[i], asked, said);
			if (asked == 0) {
				break;
			}
		}
		asked = scm("to ask for the bootloader at the next boot, one argument", SCM_CALL(1, 1), 1, 0x77665500u, 0, 0, 0, &said);
		printf("mpss: imem: one argument: TrustZone says %d (its answer %#llx)\n", asked, said);
		imem_boot_asked = true;
	}
	PE_parse_boot_argn("soc_ipa_stream", &ipa_stream, sizeof(ipa_stream));
	PE_parse_boot_argn("soc_ipa_stream_uc", &ipa_stream_uc, sizeof(ipa_stream_uc));
	PE_parse_boot_argn("soc_pas_mpss", &pas_mpss, sizeof(pas_mpss));
	PE_parse_boot_argn("soc_pas_ipa", &pas_ipa, sizeof(pas_ipa));
	if (said != 0 || smem_phys != SMEM_PHYS_DEFAULT || mpss_memory != MPSS_MEMORY_DEFAULT) {
		printf("mpss: SoC addresses from boot-args: %u register blocks; shared memory %#x, command DB %#x, the modem's "
		    "memory %#x, the SoC's internal memory %#x\n", said, smem_phys, cmd_db_phys, mpss_memory, ipa_imem);
	}
}

/* Called while the system starts (drivers/input/hakios.input.c), after the Wi-Fi's start has been set going. */
void
hakios_mpss_init(void)
{
	uint32_t on = 0;
	uint32_t native = 0;
	bool has_modem;
	enum mars_qbb_boot_mode boot_mode;
	thread_t thread;

	PE_parse_boot_argn("modem_step", &last_step, sizeof(last_step));
	PE_parse_boot_argn("modem_native", &native, sizeof(native));
	has_modem = PE_parse_boot_argn("modem", &on, sizeof(on)) != 0;
	boot_mode = mars_qbb_boot_policy(native, has_modem, on, last_step,
	    option("modem_return"), option("modem_ipa_only"), option("modem_again"));
	if (boot_mode == MARS_QBB_BOOT_IGNORED) {
		return;
	}
	if (boot_mode == MARS_QBB_BOOT_NATIVE_NEEDS_MODEM) {
		printf("mpss: modem_native requires the automatic modem=1 boot; nothing was changed\n");
		return;
	}
	if (boot_mode == MARS_QBB_BOOT_NATIVE_REJECTED) {
		printf("mpss: modem_native=1 requires modem=1 and excludes modem_step, modem_return, modem_ipa_only and modem_again; no owner was changed\n");
		return;
	}
	if (pe_arm_get_soc_base_phys() != HAKIOS_SOC_BASE) {
		printf("mpss: modem=1 and modem_step=N are for the phone's modem, and this is not the phone\n");
		return;
	}
	if (boot_mode == MARS_QBB_BOOT_NATIVE) {
		modem_native_bridge = true;
	}
	soc_override();
	if (last_step == 0) {
		/* all of it, on a thread of its own, and left up */
		last_step = STEPS;
		keep = true;
		/* trial30 RAM diagnostic: expose existing IPA load/GSI printf lines in the
		 * loader ring; does not alter modem commands or control flow. */
		quiet = false;
		pause_ms = 0;
		listen_seconds = 1;
		new_from = STEPS + 1;
		if (kernel_thread_start(whole_thread, NULL, &thread) != KERN_SUCCESS) {
			printf("mpss: no thread: the modem is not brought up\n");
			return;
		}
		thread_deallocate(thread);
		tell("mpss: the modem is being brought up beside the system's start (modem=1%s)\n",
		    modem_native_bridge ? ", native bridge" : "");
		return;
	}
	if (last_step > STEPS) {
		last_step = STEPS;
	}
	keep = option("modem_keep");
	new_from = last_step;
	PE_parse_boot_argn("modem_new", &new_from, sizeof(new_from));
	PE_parse_boot_argn("modem_pause", &pause_ms, sizeof(pause_ms));
	printf("mpss: steps up to %u; those from %u on are new and wait %u ms after each announcement\n", last_step, new_from,
	    pause_ms);
	/*
	 * The image is on the root (85 MB: too much for the small image), which is not mounted yet: the
	 * steps wait for it on a thread of their own, while the system goes on starting (sb_delay=N
	 * keeps SpringBoard out of the way meanwhile).
	 */
	if (kernel_thread_start(steps_thread, NULL, &thread) != KERN_SUCCESS) {
		printf("mpss: no thread: the steps are not performed\n");
		return;
	}
	thread_deallocate(thread);
	printf("mpss: the steps wait for the root file system, and the system goes on starting\n");
}

/* Update existing kern.hakios.cellular_* data sysctls from native QBB WDS session. */
void hakios_mpss_set_native_data(int up, uint32_t ip, uint32_t gw, uint32_t dns1, uint32_t dns2, uint32_t mtu);
void
hakios_mpss_set_native_data(int up, uint32_t ip, uint32_t gw, uint32_t dns1, uint32_t dns2, uint32_t mtu)
{
	if (!up || ip == 0) {
		cellular_data = 0;
		cellular_mtu = 0;
		cellular_ip[0] = 0;
		cellular_gateway[0] = 0;
		cellular_dns[0] = 0;
		return;
	}
	if (mtu == 0 || mtu > 1492u) mtu = 1492u;
	if (mtu < 1280u) mtu = 1280u;
	snprintf(cellular_ip, sizeof(cellular_ip), "%u.%u.%u.%u",
	    (ip >> 24) & 0xffu, (ip >> 16) & 0xffu, (ip >> 8) & 0xffu, ip & 0xffu);
	if (gw != 0) {
		snprintf(cellular_gateway, sizeof(cellular_gateway), "%u.%u.%u.%u",
		    (gw >> 24) & 0xffu, (gw >> 16) & 0xffu, (gw >> 8) & 0xffu, gw & 0xffu);
	} else {
		cellular_gateway[0] = 0;
	}
	if (dns1 != 0 && dns2 != 0) {
		snprintf(cellular_dns, sizeof(cellular_dns), "%u.%u.%u.%u %u.%u.%u.%u",
		    (dns1 >> 24) & 0xffu, (dns1 >> 16) & 0xffu, (dns1 >> 8) & 0xffu, dns1 & 0xffu,
		    (dns2 >> 24) & 0xffu, (dns2 >> 16) & 0xffu, (dns2 >> 8) & 0xffu, dns2 & 0xffu);
	} else if (dns1 != 0) {
		snprintf(cellular_dns, sizeof(cellular_dns), "%u.%u.%u.%u",
		    (dns1 >> 24) & 0xffu, (dns1 >> 16) & 0xffu, (dns1 >> 8) & 0xffu, dns1 & 0xffu);
	} else {
		cellular_dns[0] = 0;
	}
	cellular_mtu = (int)mtu;
	cellular_data = 1;
}

/* Update existing kern.hakios.cellular_{registered,operator,bars,dbm,radio}
 * sysctls from real QMI NAS frames observed on the native QBB bridge. */
void hakios_mpss_set_native_nas(int reg, uint16_t mcc, uint16_t mnc,
    const char *name, int radio, int dbm, int bars);
void
hakios_mpss_set_native_nas(int reg, uint16_t mcc, uint16_t mnc,
    const char *name, int radio, int dbm, int bars)
{
	struct hakios_nas_state st;

	bzero(&st, sizeof(st));
	st.registered = (reg == 1);
	st.mcc = mcc;
	st.mnc = mnc;
	if (name != NULL && name[0] != 0)
		snprintf(st.operator_name, sizeof(st.operator_name), "%s", name);
	if (st.registered && dbm >= -150 && dbm <= -30) {
		st.has_signal = true;
		st.dbm = (int16_t)dbm;
		st.radio_interface = (uint8_t)((radio >= 0 && radio <= 255) ? radio : 0);
		st.bars = (uint8_t)((st.registered && bars >= 0 && bars <= 4) ? bars : 0);
	}
	cellular_up = 1;
	cellular_publish(&st);
	if (radio == 8) {
		__atomic_store_n(&ims_ev_lte_up, 1, __ATOMIC_RELEASE);
	}
}
