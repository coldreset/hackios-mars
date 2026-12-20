/*
 * mars's sound: what Darwin plays, through the audio DSP's AFE port 0x1004, TERT_MI2S_RX.
 *
 * The phone is the Xiaomi 11 Pro (mars, SM8350).  Its public LineageOS device tree has no WSA and
 * no SoundWire speaker: mars-audio-overlay.dtsi sets qcom,wsa-max-devs = <0> and disables the WSA
 * macro and the whole WSA path.  The speakers are two Cirrus CS35L41 on qupv3_se8_i2c (0x40 "RCV",
 * 0x42 right), controlled over I2C and fed by I2S.  Mars's own Android mixer_paths.xml routes the
 * speakers through TERT_MI2S_RX ("TERT_MI2S_RX Audio Mixer MultiMedia5"), which the machine driver
 * names "msm-dai-q6-mi2s.4" = TERT_MI2S_RX = AFE port 0x1004, not WSA's 0xb000 (nor TDM's 0x9020).
 *
 * The samples never go through this processor.  LPASS belongs to the audio DSP -- an AP read of an
 * LPASS clock register ends this kernel -- so mars's playback is the same three-service path that
 * redwood's speakers (hakios.sound.c) and mars's microphones (hakios.mic.c) already speak:
 *
 *   AFE  port 0x1004, no group: two 16-bit I2S slots at 48 kHz, SD1, stereo, word select internal,
 *        bit clock 48000 x 16 x 2 = 1.536 MHz (16-bit fallback; see SAMPLE_BITS below -- was 32-bit
 *        slots / 3.072 MHz in run 032053).  AFE_MODULE_AUDIO_DEV_INTERFACE 0x1020c with
 *        AFE_PARAM_ID_I2S_CONFIG 0x1020d, and AFE_MODULE_CLOCK_SET 0x1028f with the TERT MI2S
 *        internal bit clock 0x104 (Q6AFE_LPASS_CLK_ID_TER_MI2S_IBIT).  The DSP owns the
 *        interface's clock; no LPASS register is mapped or written.  The pads are muxed as
 *        Android's tert_mi2s_*_active does it (gpio120, 122, 121, 124; mi2s2_*; 8 mA; no pull).
 *   ADM  a playback device path ("COPP") opened on that port, no processing (topology 0x10312)
 *   ASM  session 1, stream 1, opened for writing 16-bit linear PCM (topology 0x10c68), routed
 *        through that path, fed from our memory through the SMMU -- stream 0x1801, the phone's
 *        qcom,msm-audio-ion, its addresses from 0x10000000 with the stream's low four bits in bits
 *        32 to 35, as hakios.sound.c feeds redwood's.
 *
 * The shapes of the messages, the SMMU's match register and context, and the feeder are
 * hakios.sound.c's, verbatim where nothing about mars differs.
 *
 *   sound=1  the port, started; held for sound_secs (default 3), then stopped.
 *   sound=2  ... and a stream, fed silence (never a tone): whether the DSP takes the periods at
 *            48 kHz at all.
 *   sound=4  what Darwin plays (/dev/hakios-audio, hakios.audio.c), until the run ends: the two
 *            CS35L41 (hakios.cs35l41.c) reset, identified and configured, then enabled once the
 *            port's MI2S clock runs; the sink offered through hakios_audio_set_sink().  The
 *            amplifiers are stopped before the port is taken down.  There is no guard here: the
 *            CS35L41 does its own speaker protection, as it does under Android.
 *
 * What is NOT faked: the CS35L41 DSP firmware and OTP calibration (the vendor driver loads them;
 * hakios.cs35l41.c does not yet), the LPASS vote/MCLK (the DSP owns it), and every register value,
 * which comes from cs35l41.c/cs35l41.h and mars-sm8350.dtsi.
 *
 * What is started is stopped, and what is written is put back, when the time is over -- or, if the
 * DSP is to be shut down earlier (the run's end), before that (hakios_sound_dsp_down()).
 */
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <libkern/OSAtomic.h>
#include <mach/mach_types.h>
#include <mach/vm_param.h>
#include <pexpert/pexpert.h>
#include <sys/systm.h>
#include <sys/hakios.audio.h>
#include <vm/vm_kern.h>
#include "hakios.sound_shared.h"
#include "hakios.sound_ring.h"

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern uint64_t kvtophys(vm_offset_t va);
extern kern_return_t thread_terminate(thread_t thread);
extern void loader_log_putc(char c);

/* The SMMU's match registers and contexts are found free and taken by the Wi-Fi's start as well (hakios.wifi.c). */
extern lck_mtx_t hakios_smmu_lock;

static LCK_GRP_DECLARE(mars_sound_lock_group, "hakios-sound-mars");
static LCK_MTX_DECLARE(mars_sound_lock, &mars_sound_lock_group);        /* the path being set up or taken down */

static uint32_t level, seconds = 3, pause_ms = 1000;
static char last_write[96] = "nothing written";

/* ---- what is said: to the loader's log as well, as it happens ---------------------------------------- */

static int say(const char *format, ...) __printflike(1, 2);

static int
say(const char *format, ...)
{
	char line[400];
	va_list list;
	int length;

	va_start(list, format);
	length = vsnprintf(line, sizeof(line), format, list);
	va_end(list);
	for (const char *c = line; *c != 0; c++) {
		loader_log_putc(*c);
	}
	printf("%s", line);
	return length;
}

static void
sleep_ms(uint32_t ms)
{
	delay_for_interval(ms, NSEC_PER_MSEC);
}

static uint64_t
now_us(void)
{
	uint64_t nanoseconds;

	absolutetime_to_nanoseconds(mach_absolute_time(), &nanoseconds);
	return nanoseconds / 1000;
}

/* The time of day (UTC, as the host gave it: boot-arg epoch) and since the kernel began, for whoever listens. */
static void
say_when(const char *what)
{
	clock_sec_t secs;
	clock_usec_t usecs;
	uint64_t up = now_us();

	clock_get_calendar_microtime(&secs, &usecs);
	say("mars-sound: %s at %02lu:%02lu:%02lu.%01u UTC (%llu.%01llu s after the kernel began)\n", what,
	    (unsigned long)(secs / 3600 % 24), (unsigned long)(secs / 60 % 60), (unsigned long)(secs % 60),
	    (unsigned)(usecs / 100000), up / 1000000, up / 100000 % 10);
}

/* Time for the loader to note what has just been said, before something not yet seen to be harmless. */
static void
announce(const char *what)
{
	say("mars-sound: %s\n", what);
	if (pause_ms) {
		sleep_ms(pause_ms);
	}
}

/* ---- the SMMU's registers, read and written as hakios.sound.c and hakios.mic.c do -------------------- */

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

static uint32_t
get(struct block *b, const char *name, uint32_t offset)
{
	uint32_t value;

	if (b->base == 0) {
		b->base = ml_io_map(b->phys, b->size);
	}
	value = rd(b->base + offset);
	say("mars-sound: %s %s (%#x) = %#x\n", b->name, name, b->phys + offset, value);
	return value;
}

static void
put(struct block *b, const char *name, uint32_t offset, uint32_t value)
{
	if (b->base == 0) {
		b->base = ml_io_map(b->phys, b->size);
	}
	say("mars-sound: about to write %s %s at %#x: %#x\n", b->name, name, b->phys + offset, value);
	snprintf(last_write, sizeof(last_write), "wrote %#x to %s %s at %#x", value, b->name, name, b->phys + offset);
	wr(b->base + offset, value);
}

/* ---- APR ------------------------------------------------------------------------------------------- */

#define APR_SVC_AFE             4
#define APR_SVC_ASM             7
#define APR_SVC_ADM             8
#define APR_BASIC_RSP_RESULT    0x000110e8u
#define APR_WAIT_MS             1000

static const char *
dsp_error(uint32_t status)
{
	static const char *const names[] = { "ok", "failed", "bad parameter", "unsupported", "version", "unexpected", "panic",
		                             "no resource", "bad handle", "already", "not ready", "pending", "busy", "aborted",
		                             "preempted", "continue", "immediate", "not implemented", "need more", "no memory",
		                             "not there" };

	return status < sizeof(names) / sizeof(names[0]) ? names[status] : "an error this does not know";
}

/*
 * One command, its answer waited for: true if the answer is the basic one with status 0, or the
 * opcode `wanted' (then in *answer).  hakios.sound.c's, unchanged.
 */
static bool
command(const char *what, uint8_t service, uint16_t port, uint32_t opcode, const void *payload, uint32_t length, uint32_t wanted,
    struct hakios_apr_answer *answer)
{
	struct hakios_apr_answer local;

	if (answer == NULL) {
		answer = &local;
	}
	snprintf(last_write, sizeof(last_write), "sent %s (opcode %#x)", what, opcode);
	if (!hakios_adsp_apr(service, port, 0, opcode, payload, length, APR_WAIT_MS, answer)) {
		say("mars-sound: %s (opcode %#x to service %u, port %#x): NO ANSWER\n", what, opcode, service, port);
		return false;
	}
	if (answer->opcode == APR_BASIC_RSP_RESULT && answer->words[0] == opcode) {
		say("mars-sound: %s: %s%s\n", what, answer->words[1] == 0 ? "done" : "REFUSED: ",
		    answer->words[1] == 0 ? "" : dsp_error(answer->words[1]));
		return answer->words[1] == 0 && wanted == 0;
	}
	if (wanted != 0 && answer->opcode == wanted) {
		return true;
	}
	say("mars-sound: %s: an answer not expected: opcode %#x, %u bytes: %#x %#x\n", what, answer->opcode, answer->length,
	    answer->words[0], answer->words[1]);
	return false;
}

/* ---- AFE: TERT_MI2S_RX, the interface the two CS35L41 listen on ------------------------------------ */

#define AFE_PORT_CMD_DEVICE_START               0x000100e5u
#define AFE_PORT_CMD_DEVICE_STOP                0x000100e6u
#define AFE_PORT_CMD_SET_PARAM_V2               0x000100efu
#define AFE_MODULE_AUDIO_DEV_INTERFACE          0x0001020cu
#define AFE_PARAM_ID_I2S_CONFIG                 0x0001020du
#define AFE_MODULE_CLOCK_SET                    0x0001028fu
#define AFE_PARAM_ID_CLOCK_SET                  0x00010290u
#define AFE_API_VERSION_I2S_CONFIG              0x1
#define AFE_PORT_I2S_SD0                        0x1
#define AFE_PORT_I2S_SD1                        0x2
#define AFE_PORT_I2S_STEREO                     0x1
#define AFE_PORT_CONFIG_I2S_WS_SRC_INTERNAL     0x1

/*
 * The speakers are two Cirrus CS35L41 on qupv3_se8_i2c (0x40 "RCV", 0x42 right).  Mars's own Android
 * audio routes them over TERT_MI2S_RX (mixer_paths.xml: low-latency-playback speaker and deep-buffer
 * -> "TERT_MI2S_RX Audio Mixer MultiMedia5"), which the public machine driver names
 * "msm-dai-q6-mi2s.4" and APR calls AFE port 0x1004 (apr_audio-v2.h: AFE_PORT_ID_TERTIARY_MI2S_RX
 * 0x1004) -- not TERT_TDM_RX_0's 0x9020.  MI2S is one port, so there is no group: groups exist for
 * the TDM ports (AFE_GROUP_DEVICE_ID_*_TDM_RX = port + 0x100) and for Secondary MI2S RX's second SD
 * line (AFE_GROUP_DEVICE_ID_SECONDARY_MI2S_RX 0x1102); TERT_MI2S has none.  The port is two 16-bit
 * I2S slots at 48 kHz (AFE_PARAM_ID_I2S_CONFIG 0x1020d: bit width 16, SD1, stereo, WS internal), so
 * the interface's bit clock is 48000 x 16 x 2 = 1.536 MHz (Q6AFE_LPASS_CLK_ID_TER_MI2S_IBIT 0x104).
 * The AP writes no LPASS register: the DSP owns the interface and its clock, and only these AFE
 * messages are sent.  The pads are muxed as Android's tert_mi2s_*_active does it: gpio120 sck,
 * gpio122 ws, gpio121 data0, gpio124 data1, function 1 (mi2s2_*), 8 mA, no pull.
 */
#define PORT                    0x1004          /* TERT_MI2S_RX */
#define PORT_INVALID            0xffff
#define CLOCK_TER_MI2S_IBIT     0x104           /* Q6AFE_LPASS_CLK_ID_TER_MI2S_IBIT (apr_audio-v2.h) */
#define CLOCK_INVERT_COUPLE_NO  4
#define RATE                    48000
/*
 * 16-BIT WORD-LENGTH FALLBACK (run 032053).  DSP/PA/mailbox RESUME/unmute already match Android and
 * the speakers are still silent; the venus/Android comparison leaves the I2S word length as the last
 * kernel-side divergence.  Android drives TERT MI2S and the CS35L41 with 16-bit samples in 16-bit
 * slots, so the port's bit width is 16 and its internal bit clock halves to 48000 x 16 x 2 = 1.536 MHz.
 * The stream (ASM/ADM, 16-bit linear PCM) and the 2-channel I2S layout are unchanged.
 * Revert to the 32-bit slots of run 032053: set this back to 32, and in hakios.cs35l41.c set
 * CS35L41_ASP_RX_WIDTH back to 0x20 and CS35L41_PLL_REFCLK back to 0x21 (and fs_monitor's SCLK to 32).
 */
#define SAMPLE_BITS             16              /* AFE I2S slot width; was 32 (3.072 MHz) */
#define PCM_CHANNELS            2

struct afe_param {
	uint32_t module, param;
	uint16_t size, reserved;
} __attribute__((packed));

struct afe_clock_set {
	uint32_t version, id, hz;
	uint16_t attribute, root;
	uint32_t enable;
} __attribute__((packed));

struct afe_i2s {
	uint32_t version;
	uint16_t bit_width;
	uint16_t channel_mode;
	uint16_t mono_stereo;
	uint16_t ws_src;
	uint32_t rate;
	uint16_t data_format;
	uint16_t reserved;
} __attribute__((packed));

/* Android's TERT MI2S pins (lahaina-pinctrl.dtsi, tert_aux_pcm_*_active): function 1, 8 mA, no pull;
 * the clock and word-select pins are also output-high, i.e. the pad's output enable is set. */
static struct block tlmm = { "pin controller", 0x0f100000, 0x100000 };
#define GPIO_CFG(n)             (0x1000u * (n))         /* [1:0] pull, [5:2] function, [8:6] drive (mA / 2 - 1), [9] output */
#define GPIO_IO(n)              (GPIO_CFG(n) + 4)       /* bit 0 in, bit 1 out */
#define CFG_FUNC_SHIFT          2
#define CFG_8MA                 (3u << 6)
#define CFG_OUTPUT              (1u << 9)
static const struct {
	unsigned pin;
	const char *name;
	unsigned function;      /* mux value in CFG[5:2]; 1 = mi2s2_* on 120/121/122, 3 = mi2s2_data1 on 124 */
} mi2s_pins[] = {
	{ 120, "gpio120 (bit clock)", 1 },
	{ 122, "gpio122 (word select)", 1 },
	{ 121, "gpio121 (data 0)", 1 },
	/* gpio124's functions are 1=sec_mi2s, 2=audio_ref, 3=mi2s2_data1 (pinctrl-lahaina.c) */
	{ 124, "gpio124 (data 1)", 3 },
};
#define MI2S_PINS               (sizeof(mi2s_pins) / sizeof(mi2s_pins[0]))

static void
pins_on(void)
{
	for (unsigned i = 0; i < MI2S_PINS; i++) {
		uint32_t cfg = (mi2s_pins[i].function << CFG_FUNC_SHIFT) | CFG_8MA | CFG_OUTPUT;

		/* All four pads carry data in or out of the DSP; enable the pad output
		 * without forcing the data lines high (clock and WS get output-high). */
		if (mi2s_pins[i].pin == 120 || mi2s_pins[i].pin == 122) {
			put(&tlmm, mi2s_pins[i].name, GPIO_IO(mi2s_pins[i].pin), 2);
		}
		put(&tlmm, mi2s_pins[i].name, GPIO_CFG(mi2s_pins[i].pin), cfg);
	}
}

/* What the pin controller reads back for the four pins we muxed: if these are not what
 * pins_on() wrote, the clock and data never leave the SoC. */
static uint32_t
pin_cfg(unsigned pin)
{
	if (tlmm.base == 0) {
		tlmm.base = ml_io_map(tlmm.phys, tlmm.size);
	}
	return rd(tlmm.base + GPIO_CFG(pin));
}

static uint32_t
pin_io(unsigned pin)
{
	if (tlmm.base == 0) {
		tlmm.base = ml_io_map(tlmm.phys, tlmm.size);
	}
	return rd(tlmm.base + GPIO_IO(pin));
}

static void
pins_report(const char *why)
{
	say("mars-sound: %s: the pin controller at %#lx reads gpio120 cfg %#x io %#x, gpio121 cfg %#x io %#x, "
	    "gpio122 cfg %#x io %#x, gpio124 cfg %#x io %#x (we wrote functions 1, 1, 1, 3 with 8 mA and output enable)\n",
	    why, (unsigned long)tlmm.phys,
	    pin_cfg(120), pin_io(120), pin_cfg(121), pin_io(121), pin_cfg(122), pin_io(122), pin_cfg(124), pin_io(124));
}

/* A parameter for the AFE as a whole (its groups): in the packet, not in shared memory. */
static bool
afe_service_param(const char *what, uint32_t module, uint32_t param, const void *data, uint16_t size)
{
	uint8_t packet[16 + sizeof(struct afe_param) + 64];
	uint32_t *head = (uint32_t *)packet;
	struct afe_param *p = (struct afe_param *)(packet + 16);

	bzero(packet, sizeof(packet));
	head[0] = (uint32_t)sizeof(*p) + size;
	p->module = module;
	p->param = param;
	p->size = size;
	memcpy(packet + 16 + sizeof(*p), data, size);
	return command(what, APR_SVC_AFE, 0, 0x000100f3u, packet, 16 + (uint32_t)sizeof(*p) + size, 0, NULL);
}

/* A parameter of the port: in the packet, not in shared memory. */
static bool
afe_port_param(const char *what, uint32_t module, uint32_t param, const void *data, uint16_t size)
{
	uint8_t packet[16 + sizeof(struct afe_param) + 64];
	struct afe_param *p = (struct afe_param *)(packet + 16);

	bzero(packet, sizeof(packet));
	*(uint16_t *)packet = PORT;
	*(uint16_t *)(packet + 2) = (uint16_t)(sizeof(*p) + size);
	p->module = module;
	p->param = param;
	p->size = size;
	memcpy(packet + 16 + sizeof(*p), data, size);
	return command(what, APR_SVC_AFE, 0, AFE_PORT_CMD_SET_PARAM_V2, packet, 16 + (uint32_t)sizeof(*p) + size, 0, NULL);
}

static bool clock_on, port_on;

/* The interface's internal bit clock: 48000 x 16 bits x 2 channels = 1.536 MHz (16-bit fallback). */
static bool
afe_clock(bool on)
{
	struct afe_clock_set clock = { 1, CLOCK_TER_MI2S_IBIT, RATE * SAMPLE_BITS * PCM_CHANNELS, CLOCK_INVERT_COUPLE_NO, 0, on };

	return afe_service_param(on ? "the TERT MI2S bit clock (0x104) at 1.536 MHz, on" : "the TERT MI2S bit clock, off",
	           AFE_MODULE_CLOCK_SET, AFE_PARAM_ID_CLOCK_SET, &clock, sizeof(clock));
}

/*
 * The port: two 16-bit I2S slots at 48 kHz, SD1, stereo, word select internal (the DSP is the I2S
 * master, as cs35l41.c's CBS_CFS expects), no group.  The DSP starts the interface's clock as part
 * of this.
 */
static bool
afe_port_on(void)
{
	struct afe_i2s i2s = {
		.version = AFE_API_VERSION_I2S_CONFIG, .bit_width = SAMPLE_BITS, .channel_mode = AFE_PORT_I2S_SD1,
		.mono_stereo = AFE_PORT_I2S_STEREO, .ws_src = AFE_PORT_CONFIG_I2S_WS_SRC_INTERNAL, .rate = RATE,
		.data_format = 0, .reserved = 0,
	};
	uint16_t start[2] = { PORT, 0 };

	announce("the DSP is asked for TERT_MI2S_RX (port 0x1004): two 16-bit I2S channels at 48 kHz, WS internal");
	pins_on();
	clock_on = afe_clock(true);
	if (!clock_on) {
		return false;
	}
	if (!afe_port_param("the port 0x1004: 2 x 16-bit I2S at 48 kHz, SD1, stereo, WS internal", AFE_MODULE_AUDIO_DEV_INTERFACE,
	    AFE_PARAM_ID_I2S_CONFIG, &i2s, sizeof(i2s))) {
		return false;
	}
	port_on = command("the port 0x1004, started", APR_SVC_AFE, 0, AFE_PORT_CMD_DEVICE_START, start, sizeof(start), 0, NULL);
	return port_on;
}

static void
afe_port_off(void)
{
	uint16_t stop[2] = { PORT, 0 };

	if (port_on) {
		command("the port 0x1004, stopped", APR_SVC_AFE, 0, AFE_PORT_CMD_DEVICE_STOP, stop, sizeof(stop), 0, NULL);
		port_on = false;
	}
	if (clock_on) {
		afe_clock(false);
		clock_on = false;
	}
}

/* ---- the DSP's view of our memory: stream 0x1801 of the SMMU (hakios.sound.c's) ----------------------- */

static struct block apps_smmu = { "apps smmu", 0x15000000, 0x2000 };    /* lahaina's apps_smmu, as redwood's */
static struct block apps_smmu_second = { "apps smmu", 0, 0x1000 };      /* the second page: a word per context */
static struct block apps_smmu_context = { "apps smmu, the audio context", 0, 0x1000 };
#define SMMU_SCR0               0x000
#define SMMU_IDR0               0x020
#define SMMU_IDR1               0x024
#define SMMU_SGFSR              0x048
#define SMMU_SGFSYNR1           0x054
#define SMMU_SMR(n)             (0x800 + 4 * (n))       /* bit 31 valid, [30:16] mask, [14:0] stream */
#define SMMU_S2CR(n)            (0xc00 + 4 * (n))       /* [17:16] 0 translate 1 bypass 2 fault, [7:0] context */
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
#define SMMU_MAIR0              0xf404ff44
#define SMMU_FSR_ALL            0xc00001fe
#define PTE_ADDRESS             0x0000fffffffff000ull
#define AUDIO_PTE               (3ull | 1ull << 6 | 2ull << 8 | 1ull << 10 | 1ull << 11)       /* as hakios.wifi.c's */

#define AUDIO_STREAM            0x1801          /* dt: qcom,msm-audio-ion, iommus <&apps_smmu 0x1801 0> */
#define AUDIO_ADDRESSES         0x10000000ull   /* dt: qcom,iommu-dma-addr-pool */
#define AUDIO_STREAM_BITS       (1ull << 32)    /* the stream's low bits, where the DSP takes them from */

#define PERIODS                 8
#define PERIOD_FRAMES           960             /* 20 ms */
#define PERIOD_BYTES            (PERIOD_FRAMES * 4)
#define BUFFER_BYTES            HAKIOS_SOUND_SHARED_PLAYBACK_BYTES
#define SHARED_BYTES            HAKIOS_SOUND_SHARED_BYTES

static struct {
	bool found, on, passed;         /* passed: the boot chain lets the stream through untranslated */
	uint32_t page, pages, match, context, old_smr, old_s2cr, old_sctlr;
	vm_offset_t tables;             /* three of 4K: the root, one of the second level, one of the third */
} space;
static vm_offset_t buffer;              /* BUFFER_BYTES of periods, then the microphone's region */
static uint64_t buffer_address;         /* as the DSP is to know it */

static bool
space_find(void)
{
	bool used[256] = { false };
	uint32_t scr0 = get(&apps_smmu, "scr0", SMMU_SCR0), idr0 = get(&apps_smmu, "idr0", SMMU_IDR0);
	uint32_t idr1 = get(&apps_smmu, "idr1", SMMU_IDR1), matches = idr0 & 0xff, contexts = idr1 & 0xff;

	if (scr0 & 1u << 3) {
		say("mars-sound: this SMMU numbers its streams with 16 bits, which nothing here is written for\n");
		return false;
	}
	space.page = idr1 >> 31 ? 0x10000 : 0x1000;
	space.pages = 2u << (idr1 >> 28 & 7);
	if (2 * space.pages * space.page != 0x100000) {
		say("mars-sound: the SMMU says it has 2 x %u pages of %#x bytes, not a megabyte: its contexts are not looked for\n",
		    space.pages, space.page);
		return false;
	}
	space.match = ~0u;
	for (uint32_t n = 0; n < matches && SMMU_SMR(n) < 0xc00; n++) {
		uint32_t smr = rd(apps_smmu.base + SMMU_SMR(n)), s2cr = rd(apps_smmu.base + SMMU_S2CR(n));
		uint32_t stream = smr & 0x7fff, mask = smr >> 16 & 0x7fff;

		if (smr >> 31) {
			used[s2cr & 0xff] = true;
			if (((stream ^ AUDIO_STREAM) & ~mask) == 0) {
				say("mars-sound: match register %u covers the audio stream already: stream %#x mask %#x, s2cr %#x\n", n,
				    stream, mask, s2cr);
				if ((s2cr >> 16 & 3) == 1) {
					space.passed = true;
					return true;
				}
				if ((s2cr >> 16 & 3) == 0 && (s2cr & 0xff) < contexts) {
					say("mars-sound: ... it is translated through context %u; adopting the stream temporarily and keeping the original route for restore\n", s2cr & 0xff);
					space.match = n;
					space.old_smr = smr;
					space.old_s2cr = s2cr;
					break;
				}
				say("mars-sound: ... it uses an SMMU mode this driver does not adopt, and is left alone\n");
				return false;
			}
		} else if (space.match == ~0u) {
			space.match = n;
			space.old_smr = smr;
			space.old_s2cr = s2cr;
		}
	}
	for (space.context = 0; space.context < contexts && used[space.context]; space.context++) {
	}
	if (space.match == ~0u || space.context >= contexts) {
		say("mars-sound: the SMMU has no match register or no context left\n");
		return false;
	}
	apps_smmu_second.phys = apps_smmu.phys + space.page;
	apps_smmu_context.phys = apps_smmu.phys + (space.pages + space.context) * space.page;
	say("mars-sound: the boot chain has set nothing up for stream %#x; free: match register %u (smr %#x, s2cr %#x) and context "
	    "%u, at %#x\n", AUDIO_STREAM, space.match, space.old_smr, space.old_s2cr, space.context, apps_smmu_context.phys);
	space.old_sctlr = get(&apps_smmu_context, "sctlr", SMMU_CB_SCTLR);
	if (space.old_sctlr & 1) {
		say("mars-sound: CONTEXT %u IS SWITCHED ON although no stream is sent through it: it is somebody's, and is left alone\n",
		    space.context);
		return false;
	}
	space.found = true;
	return true;
}

static void
space_faults(void)
{
	uint32_t status, global;

	if (!space.on) {
		return;
	}
	status = rd(apps_smmu_context.base + SMMU_CB_FSR);
	global = rd(apps_smmu.base + SMMU_SGFSR);
	if ((status & SMMU_FSR_ALL) == 0 && global == 0) {
		say("mars-sound: the SMMU has refused the DSP nothing (context %u: fsr %#x; sgfsr 0)\n", space.context, status);
		return;
	}
	say("mars-sound: THE SMMU HAS REFUSED A REQUEST: context %u: status %#x, address %#llx, syndrome %#x; the SMMU as a whole: "
	    "status %#x, stream %#x\n", space.context, status, (uint64_t)rd(apps_smmu_context.base + SMMU_CB_FAR + 4) << 32 |
	    rd(apps_smmu_context.base + SMMU_CB_FAR), rd(apps_smmu_context.base + SMMU_CB_FSYNR0), global,
	    rd(apps_smmu.base + SMMU_SGFSYNR1));
}

/* Our buffer behind the DSP's addresses from AUDIO_ADDRESSES on, through a context of ours. */
static bool
space_on(void)
{
	uint64_t *root, *second, *third, table_root;
	uint32_t smr = SMMU_SMR(space.match), s2cr = SMMU_S2CR(space.match), sees = 1u << 31 | AUDIO_STREAM;

	/* (the page tables are allocated once and reused: nothing frees them, so a new allocation each time would lose 12 KB) */
	if (space.tables != 0) {
		bzero((void *)space.tables, 3 * 4096);
	} else if (kmem_alloc(kernel_map, &space.tables, 3 * 4096, KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) !=
	    KERN_SUCCESS) {
		space.tables = 0;
		return false;
	}
	root = (uint64_t *)space.tables;
	second = (uint64_t *)(space.tables + 4096);
	third = (uint64_t *)(space.tables + 8192);
	root[AUDIO_ADDRESSES >> 30 & 0x1ff] = kvtophys((vm_offset_t)second) | 3;
	second[AUDIO_ADDRESSES >> 21 & 0x1ff] = kvtophys((vm_offset_t)third) | 3;
	for (unsigned page = 0; page < SHARED_BYTES / 4096; page++) {
		third[(AUDIO_ADDRESSES >> 12 & 0x1ff) + page] = kvtophys(buffer + 4096 * page) | AUDIO_PTE;
	}
	for (vm_offset_t line = space.tables; line < space.tables + 3 * 4096; line += 64) {
		__asm__ volatile ("dc civac, %0" : : "r" (line));
	}
	__asm__ volatile ("dsb sy");
	table_root = kvtophys(space.tables) | (uint64_t)space.context << 48;
	say("mars-sound: THE SMMU IS ABOUT TO BE WRITTEN: context %u gets page tables of ours (root %#llx) for the %u KB of the playback "
	    "periods and %u KB of microphone buffers at %#llx, and match register %u sends stream %#x through it\n", space.context,
	    table_root & PTE_ADDRESS, BUFFER_BYTES / 1024, HAKIOS_SOUND_SHARED_MIC_BYTES / 1024, AUDIO_ADDRESSES, space.match,
	    AUDIO_STREAM);
	if (pause_ms) {
		sleep_ms(pause_ms);
	}
	put(&apps_smmu_context, "sctlr", SMMU_CB_SCTLR, 0);
	put(&apps_smmu_second, "cba2r", SMMU_CBA2R(space.context), SMMU_CBA2R_64_BIT);
	put(&apps_smmu_second, "cbar", SMMU_CBAR(space.context), SMMU_CBAR_STAGE_1);
	put(&apps_smmu_context, "tcr2", SMMU_CB_TCR2, SMMU_TCR2);
	put(&apps_smmu_context, "tcr", SMMU_CB_TCR, SMMU_TCR_39_BITS);
	put(&apps_smmu_context, "ttbr0, low", SMMU_CB_TTBR0, (uint32_t)table_root);
	put(&apps_smmu_context, "ttbr0, high", SMMU_CB_TTBR0 + 4, (uint32_t)(table_root >> 32));
	put(&apps_smmu_context, "ttbr1, low", SMMU_CB_TTBR1, 0);
	put(&apps_smmu_context, "ttbr1, high", SMMU_CB_TTBR1 + 4, 0);
	put(&apps_smmu_context, "mair0", SMMU_CB_MAIR0, SMMU_MAIR0);
	put(&apps_smmu_context, "mair1", SMMU_CB_MAIR1, 0);
	put(&apps_smmu_context, "fsr", SMMU_CB_FSR, SMMU_FSR_ALL);
	put(&apps_smmu_context, "tlbiasid", SMMU_CB_TLBIASID, space.context);
	put(&apps_smmu_context, "tlbsync", SMMU_CB_TLBSYNC, 1);
	for (unsigned ms = 0; rd(apps_smmu_context.base + SMMU_CB_TLBSTATUS) & 1; ms++) {
		if (ms == 100) {
			say("mars-sound: the SMMU does not finish forgetting old translations\n");
			return false;
		}
		sleep_ms(1);
	}
	put(&apps_smmu_context, "sctlr", SMMU_CB_SCTLR, SMMU_SCTLR_ON);
	space.on = true;
	put(&apps_smmu, "s2cr", s2cr, space.context);
	put(&apps_smmu, "smr", smr, sees);
	if (get(&apps_smmu, "smr", smr) != sees || (get(&apps_smmu, "s2cr", s2cr) & 0x300ff) != space.context ||
	    !(get(&apps_smmu_context, "sctlr", SMMU_CB_SCTLR) & 1) ||
	    get(&apps_smmu_context, "ttbr0, low", SMMU_CB_TTBR0) != (uint32_t)table_root) {
		say("mars-sound: THE SMMU DID NOT TAKE WHAT WAS WRITTEN: stream %#x is not going through context %u\n", AUDIO_STREAM,
		    space.context);
		return false;
	}
	say("mars-sound: THE AUDIO STREAM GOES THROUGH CONTEXT %u of the SMMU, with our page tables\n", space.context);
	return true;
}

static void
space_off(void)
{
	if (!space.on) {
		return;
	}
	space_faults();
	say("mars-sound: the audio stream and context %u of the SMMU are put back as they were found\n", space.context);
	put(&apps_smmu, "smr", SMMU_SMR(space.match), space.old_smr);
	put(&apps_smmu, "s2cr", SMMU_S2CR(space.match), space.old_s2cr);
	put(&apps_smmu_context, "sctlr", SMMU_CB_SCTLR, space.old_sctlr);
	get(&apps_smmu, "smr", SMMU_SMR(space.match));
	space.on = false;
}

/* Our buffer, and the stream and context that show it to the DSP. Speaker and microphone may use it in either order. */
static uint32_t space_users;

static bool
shared_get(uint32_t user)
{
	if (!hakios_sound_shared_owner_valid(user)) {
		return false;
	}
	if (space_users != 0) {
		return hakios_sound_shared_take(&space_users, user);
	}
	if (buffer == 0 && kmem_alloc(kernel_map, &buffer, SHARED_BYTES, KMA_KOBJECT | KMA_ZERO | KMA_DATA,
	    VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		buffer = 0;
		say("mars-sound: no memory for the DSP's buffers\n");
		return false;
	}
	if (!space.found && !space.passed && !space_find()) {
		return false;
	}
	if (!space.passed && !space.on && !space_on()) {
		return false;
	}
	buffer_address = space.passed ? (kvtophys(buffer) | AUDIO_STREAM_BITS) : (AUDIO_ADDRESSES | AUDIO_STREAM_BITS);
	if (space.passed) {
		for (unsigned page = 1; page < SHARED_BYTES / 4096; page++) {
			if (kvtophys(buffer + 4096 * page) != kvtophys(buffer) + 4096 * page) {
				say("mars-sound: the DSP's buffers are not one piece of memory, and the stream is not translated\n");
				return false;
			}
		}
	}
	if (!hakios_sound_shared_take(&space_users, user)) {
		return false;
	}
	return true;
}

static void
shared_put(uint32_t user)
{
	if (!hakios_sound_shared_give(&space_users, user)) {
		return;
	}
	if (space_users == 0) {
		space_off();
	}
}

/* The microphone driver maps this region for its ASM stream while the speaker owns the same SMMU view. */
bool
hakios_audio_dsp_memory(uintptr_t *memory, uint64_t *dsp_address, uint32_t *bytes)
{
	bool ok;

	if (memory == NULL || dsp_address == NULL || bytes == NULL) {
		return false;
	}
	lck_mtx_lock(&hakios_smmu_lock);
	ok = shared_get(HAKIOS_SOUND_SHARED_MICROPHONE);
	lck_mtx_unlock(&hakios_smmu_lock);
	if (ok) {
		*memory = buffer + BUFFER_BYTES;
		*dsp_address = buffer_address + BUFFER_BYTES;
		*bytes = HAKIOS_SOUND_SHARED_MIC_BYTES;
	}
	return ok;
}

void
hakios_audio_dsp_memory_put(void)
{
	lck_mtx_lock(&hakios_smmu_lock);
	shared_put(HAKIOS_SOUND_SHARED_MICROPHONE);
	lck_mtx_unlock(&hakios_smmu_lock);
}

/* ---- ADM and ASM: the path and the stream (hakios.sound.c's) ------------------------------------------ */

#define ADM_CMD_DEVICE_OPEN_V5                  0x00010326u
#define ADM_CMDRSP_DEVICE_OPEN_V5               0x00010329u
#define ADM_CMD_DEVICE_CLOSE_V5                 0x00010327u
#define ADM_CMD_MATRIX_MAP_ROUTINGS_V5          0x00010325u
#define ADM_PATH_PLAYBACK                       1
#define ADM_MATRIX_AUDIO_RX                     0
#define ADM_TOPOLOGY_NONE                       0x00010312u
#define ADM_BITS                                24

#define ASM_CMD_SHARED_MEM_MAP_REGIONS          0x00010d92u
#define ASM_CMDRSP_SHARED_MEM_MAP_REGIONS       0x00010d93u
#define ASM_CMD_SHARED_MEM_UNMAP_REGIONS        0x00010d94u
#define ASM_STREAM_CMD_OPEN_WRITE_V3            0x00010db3u
#define ASM_DATA_CMD_MEDIA_FMT_UPDATE_V2        0x00010d98u
#define ASM_SESSION_CMD_RUN_V2                  0x00010daau
#define ASM_DATA_CMD_WRITE_V2                   0x00010dabu
#define ASM_DATA_EVENT_WRITE_DONE_V2            0x00010d99u
#define ASM_SESSION_EVENT_RX_UNDERFLOW          0x00010c17u
#define ASM_STREAM_CMD_CLOSE                    0x00010bcdu
#define ASM_TOPOLOGY_NONE                       0x00010c68u
#define ASM_MEDIA_FMT_MULTI_CHANNEL_PCM_V2      0x00010da5u
#define ASM_SHMEM_4K_POOL                       3
#define SESSION                                 1               /* (the microphones' would be 2, as on redwood) */
#define STREAM_PORT                             (SESSION << 8 | 1)
#define WRITE_TOKEN                             0x80000000u     /* | the period: what a write's "done" carries back */
#define PCM_CHANNEL_FL                          1
#define PCM_CHANNEL_FR                          2

static volatile bool stopping;          /* the run is ending: whatever plays stops */
static bool mapped, copp_open, stream_open;
static uint32_t map_handle, copp;
static volatile uint32_t returned;      /* the periods the DSP has said it is done with (a bit each) */
static volatile uint32_t written_done, underflows, write_errors;

/* The DSP's events: the "done" of every write, and underflows. On the link's thread. */
static bool
events(uint8_t service, __unused uint16_t port, uint32_t opcode, uint32_t token, const uint32_t *payload, uint32_t length)
{
	if (service != APR_SVC_ASM) {
		return false;
	}
	if (opcode == ASM_DATA_EVENT_WRITE_DONE_V2 && (token & WRITE_TOKEN)) {
		if (length >= 16 && payload[3] != 0) {
			OSIncrementAtomic((volatile SInt32 *)&write_errors);
		}
		OSIncrementAtomic((volatile SInt32 *)&written_done);
		OSBitOrAtomic(1u << (token & 31), &returned);
		return true;
	}
	if (opcode == APR_BASIC_RSP_RESULT && (token & WRITE_TOKEN)) {
		/* (a write the DSP refused outright: it answers it as a command) */
		OSIncrementAtomic((volatile SInt32 *)&write_errors);
		OSIncrementAtomic((volatile SInt32 *)&written_done);
		OSBitOrAtomic(1u << (token & 31), &returned);
		return true;
	}
	if (opcode == ASM_SESSION_EVENT_RX_UNDERFLOW) {
		OSIncrementAtomic((volatile SInt32 *)&underflows);
		return true;
	}
	return false;
}

static bool
stream_on(void)
{
	struct {
		uint16_t pool, regions;
		uint32_t property;
		uint32_t low, high, size;
	} __attribute__((packed)) map = { ASM_SHMEM_4K_POOL, 1, 0, (uint32_t)buffer_address, (uint32_t)(buffer_address >> 32),
		                          BUFFER_BYTES };
	struct {
		uint16_t flags, mode, endpoint1, endpoint2;
		uint32_t topology;
		uint16_t channels, bits;
		uint32_t rate;
		uint8_t map[8];
	} __attribute__((packed)) open = { 0, ADM_PATH_PLAYBACK, PORT, 0xffff, ADM_TOPOLOGY_NONE, 2, ADM_BITS, RATE,
		                           { PCM_CHANNEL_FL, PCM_CHANNEL_FR } };
	struct {
		uint32_t matrix, sessions;
		uint16_t session, copps;
		uint16_t copp[2];
	} __attribute__((packed)) route = { ADM_MATRIX_AUDIO_RX, 1, SESSION, 1, { 0, 0 } };
	struct {
		uint32_t flags;
		uint16_t sink, bits;
		uint32_t topology, format;
	} __attribute__((packed)) write = { 0, 0, 16, ASM_TOPOLOGY_NONE, ASM_MEDIA_FMT_MULTI_CHANNEL_PCM_V2 };
	struct {
		uint32_t size;
		uint16_t channels, bits;
		uint32_t rate;
		uint16_t is_signed, reserved;
		uint8_t map[8];
	} __attribute__((packed)) format = { 20, 2, 16, RATE, 1, 0, { PCM_CHANNEL_FL, PCM_CHANNEL_FR } };
	uint32_t run[3] = { 0, 0, 0 };
	struct hakios_apr_answer answer;

	announce("the DSP is given our periods (ASM), a device path to the port (ADM) and a stream routed to it (ASM)");
	if (!command("our periods, mapped for the DSP", APR_SVC_ASM, 0, ASM_CMD_SHARED_MEM_MAP_REGIONS, &map, sizeof(map),
	    ASM_CMDRSP_SHARED_MEM_MAP_REGIONS, &answer)) {
		return false;
	}
	mapped = true;
	map_handle = answer.words[0];
	say("mars-sound: our %u KB at %#llx are the DSP's handle %#x\n", BUFFER_BYTES / 1024, buffer_address, map_handle);
	if (!command("a device path to port 0x1004: playback, no processing, 2 channels of 24 bits at 48 kHz", APR_SVC_ADM, PORT,
	    ADM_CMD_DEVICE_OPEN_V5, &open, sizeof(open), ADM_CMDRSP_DEVICE_OPEN_V5, &answer)) {
		return false;
	}
	if (answer.words[0] != 0) {
		say("mars-sound: the device path: REFUSED: %s\n", dsp_error(answer.words[0]));
		return false;
	}
	copp_open = true;
	copp = answer.words[1] & 0xffff;        /* (the upper half is reserved) */
	route.copp[0] = (uint16_t)copp;
	say("mars-sound: the device path is open: COPP %u\n", copp);
	if (!command("the stream, opened for writing: 16-bit linear PCM, no processing", APR_SVC_ASM, STREAM_PORT,
	    ASM_STREAM_CMD_OPEN_WRITE_V3, &write, sizeof(write), 0, NULL)) {
		return false;
	}
	stream_open = true;
	return command("session 1 routed to the device path", APR_SVC_ADM, 0, ADM_CMD_MATRIX_MAP_ROUTINGS_V5, &route, sizeof(route),
	           0, NULL) &&
	       command("the stream's format: 2 channels of 16 bits at 48 kHz, left and right", APR_SVC_ASM, STREAM_PORT,
	           ASM_DATA_CMD_MEDIA_FMT_UPDATE_V2, &format, sizeof(format), 0, NULL) &&
	       command("the session, run", APR_SVC_ASM, STREAM_PORT, ASM_SESSION_CMD_RUN_V2, run, sizeof(run), 0, NULL);
}

static void
stream_off(void)
{
	uint32_t handle = map_handle;

	if (stream_open) {
		command("the stream, closed", APR_SVC_ASM, STREAM_PORT, ASM_STREAM_CMD_CLOSE, NULL, 0, 0, NULL);
		stream_open = false;
	}
	if (copp_open) {
		command("the device path, closed", APR_SVC_ADM, (uint16_t)copp, ADM_CMD_DEVICE_CLOSE_V5, NULL, 0, 0, NULL);
		copp_open = false;
	}
	if (mapped) {
		command("our periods, unmapped", APR_SVC_ASM, 0, ASM_CMD_SHARED_MEM_UNMAP_REGIONS, &handle, sizeof(handle), 0, NULL);
		mapped = false;
	}
}

static bool
period_write(unsigned period)
{
	uint32_t write[8] = { (uint32_t)(buffer_address + 4096 * period), (uint32_t)((buffer_address + 4096 * period) >> 32),
		              map_handle, PERIOD_BYTES, period, 0, 0, 0 };

	return hakios_adsp_apr(APR_SVC_ASM, STREAM_PORT, WRITE_TOKEN | period, ASM_DATA_CMD_WRITE_V2, write, sizeof(write), 0, NULL);
}

static void
period_flush(const int16_t *samples)
{
	for (vm_offset_t line = (vm_offset_t)samples; line < (vm_offset_t)samples + PERIOD_BYTES; line += 64) {
		__asm__ volatile ("dc cvac, %0" : : "r" (line));        /* the DSP reads memory, not our caches */
	}
	__asm__ volatile ("dsb sy");
}

/* ---- sound=2: the stream fed silence (never a tone: nothing is audible here, and nothing is tested) ----- */

/*
 * The periods, written as the DSP gives them back, for `ms'; then nothing more until the DSP has
 * given every period back. Silence says whether the DSP takes the periods at 48 kHz at all, which
 * is the only question this can answer without the codec.
 */
static bool
play_silence(uint32_t ms)
{
	uint64_t began, ended;
	uint32_t sent = 0, done_before = written_done;
	bool ok = true, over = false;

	bzero((void *)buffer, BUFFER_BYTES);
	period_flush((const int16_t *)buffer);
	returned = 0;
	began = now_us();
	for (unsigned p = 0; p < PERIODS; p++) {
		if (!period_write(p)) {
			say("mars-sound: the write of period %u could not be sent\n", p);
			return false;
		}
		sent++;
	}
	for (;;) {
		uint32_t back = returned;
		uint64_t now = now_us();

		if (back != 0) {
			OSBitAndAtomic(~back, &returned);
			for (unsigned p = 0; p < PERIODS; p++) {
				if (!(back & 1u << p) || over) {
					continue;
				}
				if (!period_write(p)) {
					say("mars-sound: the write of period %u could not be sent\n", p);
					ok = false;
					over = true;
					break;
				}
				sent++;
			}
		}
		if (!over && (now - began >= ms * 1000ull || stopping)) {
			over = true;
		}
		if (over && written_done - done_before >= sent) {
			break;
		}
		if (now - began > ms * 1000ull + 2000000) {
			say("mars-sound: THE DSP HAS NOT GIVEN EVERY PERIOD BACK 2 s after the end (%u of %u)\n",
			    written_done - done_before, sent);
			ok = false;
			break;
		}
		if (written_done == done_before && now - began > 1000000) {
			say("mars-sound: THE DSP HAS GIVEN NO PERIOD BACK IN A SECOND\n");
			ok = false;
			break;
		}
		sleep_ms(2);
	}
	ended = now_us();
	{
		uint32_t done = written_done - done_before;
		uint64_t frames = (uint64_t)done * PERIOD_FRAMES, us = ended - began;

		say("mars-sound: %u periods of silence written, %u given back (%u with an error), %u underflows, in %llu ms: the DSP took "
		    "%llu frames a second\n", sent, done, write_errors, underflows, us / 1000, us ? frames * 1000000 / us : 0);
	}
	return ok;
}

/* ---- sound=4: what Darwin plays ----------------------------------------------------------------------- */

/*
 * /dev/hakios-audio's writer (the audio server's real-time thread, hakios.audio.c) puts frames into a
 * ring and does not wait; the feeder, a thread of ours, takes them from there into each period the DSP
 * gives back (and silence when there is nothing), so the stream never stops while the run lasts.
 */
#define SILENCE                 8               /* samples no larger than this are silence (as hakios.audio.c's) */

static int16_t ring[HAKIOS_SOUND_RING_FRAMES * 2];
static volatile uint32_t ring_head, ring_tail;  /* frames: written by the sink, taken by the feeder */
static volatile bool feeder_runs;
static uint64_t fed_frames, silent_frames, darwin_frames;

/* From the writer's thread, under hakios.audio.c's lock: never waits. */
static uint32_t
darwin_sink(const int16_t *frames, uint32_t count)
{
	uint32_t head = ring_head;
	uint32_t taken = hakios_sound_ring_write(ring, head, ring_tail, count, frames);

	OSMemoryBarrier();
	ring_head = head + taken;
	darwin_frames += taken;
	return taken;
}

/* A period from the ring, the rest of it silence. */
static void
period_fill_darwin(unsigned period)
{
	int16_t *samples = (int16_t *)(buffer + 4096 * period);
	uint32_t tail = ring_tail, head = ring_head;
	uint32_t n;

	OSMemoryBarrier();
	n = hakios_sound_ring_read(ring, head, tail, PERIOD_FRAMES, samples);
	OSMemoryBarrier();
	ring_tail = tail + n;
	fed_frames += n;
	silent_frames += PERIOD_FRAMES - n;
	period_flush(samples);
}

static void
feeder_thread(__unused void *parameter, __unused wait_result_t result)
{
	uint32_t sent = 0, failed = 0;

	returned = 0;
	for (unsigned p = 0; p < PERIODS; p++) {
		period_fill_darwin(p);
		sent += period_write(p);
	}
	while (!stopping) {
		uint32_t back = returned;

		if (back != 0) {
			OSBitAndAtomic(~back, &returned);
			for (unsigned p = 0; p < PERIODS; p++) {
				if (back & 1u << p) {
					period_fill_darwin(p);
					if (period_write(p)) {
						sent++;
					} else {
						failed++;
					}
				}
			}
		}
		sleep_ms(2);
	}
	say("mars-sound: the feeder stops: %u periods written (%u could not be sent), %u given back (%u with an error), %u underflows; "
	    "from Darwin %llu frames came, %llu went to the DSP, %llu of silence filled in\n", sent, failed, written_done, write_errors,
	    underflows, darwin_frames, fed_frames, silent_frames);
	feeder_runs = false;
	thread_terminate(current_thread());
}

/* ---- the whole ---------------------------------------------------------------------------------------- */

static bool running, taken_down;

static void
take_down(void)
{
	stopping = true;
	if (level >= 2) {
		hakios_audio_set_sink("nothing", NULL);
	}
	for (unsigned ms = 0; ms < 3000 && feeder_runs; ms++) {
		sleep_ms(1);
	}
	lck_mtx_lock(&mars_sound_lock);
	if (running && !taken_down) {
		taken_down = true;
		hakios_cs35l41_stop();          /* muted and powered down before the MI2S clock is stopped */
		stream_off();
		afe_port_off();
		lck_mtx_lock(&hakios_smmu_lock);
		shared_put(HAKIOS_SOUND_SHARED_SPEAKER);
		lck_mtx_unlock(&hakios_smmu_lock);
		hakios_adsp_apr_events(NULL);
		say("mars-sound: everything of the sound's is stopped and put back\n");
	}
	lck_mtx_unlock(&mars_sound_lock);
}

static void
sound_thread(__unused void *parameter, __unused wait_result_t result)
{
	bool ok = false;

	lck_mtx_lock(&mars_sound_lock);
	if (taken_down) {
		lck_mtx_unlock(&mars_sound_lock);
		thread_terminate(current_thread());
	}
	if (level == 4) {
		say("mars-sound: level 4: what Darwin plays, through TERT_MI2S_RX (port 0x1004), until the run ends\n");
	} else {
		say("mars-sound: level %u: the port%s, for %u s\n", level, level >= 2 ? " and a stream fed silence" : "", seconds);
	}
	if (level == 4) {
		say("mars-sound: the two CS35L41 (I2C 0x40/0x42, reset GPIO15, IRQ 44/116) are reset and configured by "
		    "hakios.cs35l41.c; they are enabled once the port's MI2S clock runs\n");
		/*
		 * Darwin can submit playback while the amplifiers and DSP are still
		 * coming up.  Arm the bounded ring now, before the long prepare and
		 * firmware start, so those frames wait for the feeder instead of
		 * being dropped by a null sink.  take_down() removes it on failure.
		 *
		 * take_down() raises stopping before taking mars_sound_lock.  Check it
		 * after publishing the sink too: a shutdown that raced with startup
		 * must not leave this thread's sink installed after take_down()'s
		 * first removal.  (This thread still holds mars_sound_lock here.)
		 */
		if (stopping) {
			goto out;
		}
		hakios_audio_set_sink("the mars speakers' playback ring (CS35L41 on TERT_MI2S_RX, AFE port 0x1004, hakios.sound_mars.c)",
		    darwin_sink);
		if (stopping) {
			hakios_audio_set_sink("nothing", NULL);
			goto out;
		}
		if (!hakios_cs35l41_prepare()) {
			say("mars-sound: THE CS35L41 DID NOT ANSWER OR WOULD NOT CONFIGURE: the DSP port is still tried, but nothing "
			    "on the AP side will play it\n");
		}
	}
	if (!afe_port_on()) {
		say("mars-sound: THE DSP DID NOT TAKE TERT_MI2S_RX (port 0x1004, no group) or did not answer: that is the gate, "
		    "and nothing of it is faked here\n");
		goto out;
	}
	if (level == 1) {
		sleep_ms(seconds * 1000);
		ok = true;
		goto out;
	}
	lck_mtx_lock(&hakios_smmu_lock);
	ok = shared_get(HAKIOS_SOUND_SHARED_SPEAKER);
	lck_mtx_unlock(&hakios_smmu_lock);
	if (!ok) {
		goto out;
	}
	ok = false;
	hakios_adsp_apr_events(events);
	if (!stream_on()) {
		goto out;
	}
	if (level == 4 && !hakios_cs35l41_start()) {
		say("mars-sound: the CS35L41 did not start: the port and stream are up, the speakers are not\n");
	}
	if (level == 4) {
		thread_t feeder;
		unsigned dumps = 0;

		feeder_runs = true;
		if (kernel_thread_start(feeder_thread, NULL, &feeder) != KERN_SUCCESS) {
			feeder_runs = false;
			say("mars-sound: no thread for the feeder\n");
			goto out;
		}
		thread_deallocate(feeder);
		say("mars-sound: the speaker path is ready; the DSP feeder is draining Darwin's playback ring\n");
		hakios_cs35l41_status("just before Darwin writes");
		pins_report("just before Darwin writes");
		lck_mtx_unlock(&mars_sound_lock);
		while (!stopping) {
			sleep_ms(5000);
			if (!stopping && dumps < 3) {
				dumps++;
				hakios_cs35l41_status("five seconds in");
			pins_report("five seconds in");
			}
			if (!stopping) {
				say("mars-sound: Darwin wrote %llu frames, %llu went to the DSP (the rest of the periods: %llu frames of "
				    "silence), %u periods given back, %u underflows\n", darwin_frames, fed_frames, silent_frames,
				    written_done, underflows);
			}
		}
		thread_terminate(current_thread());
	}
	say_when("the silence begins");
	ok = play_silence(seconds * 1000);
	say_when("the silence has ended");
	space_faults();
out:
	lck_mtx_unlock(&mars_sound_lock);
	take_down();
	say("mars-sound: %s; last: %s\n", ok ? "LEVEL DONE" : "STOPPED SHORT", last_write);
	thread_terminate(current_thread());
}

void
hakios_sound_dsp_up(void)
{
	thread_t thread;

	if (!PE_parse_boot_argn("sound", &level, sizeof(level)) || level == 0) {
		return;
	}
	if (level > 4) {
		level = 4;
	}
	if (level == 3) {
		/* (the CS35L41 are enabled by level 4, once the port's clock runs) */
		level = 4;
	}
	PE_parse_boot_argn("sound_secs", &seconds, sizeof(seconds));
	PE_parse_boot_argn("sound_pause", &pause_ms, sizeof(pause_ms));
	if (level == 2 && seconds > 3) {
		seconds = 3;
	}
	running = true;
	if (kernel_thread_start(sound_thread, NULL, &thread) != KERN_SUCCESS) {
		running = false;
		say("mars-sound: no thread\n");
		return;
	}
	thread_deallocate(thread);
}

void
hakios_sound_dsp_down(void)
{
	if (running) {
		take_down();
	}
}

void
hakios_sound_quiesce(void)
{
	hakios_cs35l41_quiesce();       /* the two amps' global enable off, without sleeping */
}
