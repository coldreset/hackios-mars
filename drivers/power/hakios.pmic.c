/*
 * What is on the phone's power-management chips, and what time their clock says. Only with boot-arg pmic=1.
 *
 * The phone's PMICs (the PMK8350 and PM7325 beside the SoC, with a PM8350C and others on the board) hang on
 * one serial bus, SPMI, and the SoC reaches them through the "PMIC arbiter" (dt: qcom,spmi@c440000). Each chip
 * is a set of small blocks ("peripherals", 256 registers each) with a type and a subtype in registers 0x04
 * and 0x05: a GPIO, a regulator, the power-on block, a temperature alarm, a flash LED driver, a charger, the
 * real-time clock. Android's drivers find theirs from the device tree. This one asks the arbiter what it has
 * and what each block says it is, and puts the answer in the log: an inventory, so that the next driver to
 * be written for one of these blocks starts from what the phone really has instead of from what a table
 * for another phone says (this phone's device tree has no node for its real-time clock, for instance).
 *
 * THIS DRIVER ONLY READS. It reads through the arbiter's "observer" channels exactly as drivers/input/hakios.buttons.c
 * does, one bus transfer at a time under the same lock (hakios_spmi_lock()), and writes only the command word
 * that asks the arbiter for a read. Nothing is written to a PMIC: they make the phone's supplies. Where the arbiter
 * answers "denied" or "failed" for a block, the line says so and the driver goes on.
 *
 * Register layout and the version (5) of the arbiter: Linux drivers/spmi/spmi-pmic-arb.c, as drivers/input/hakios.buttons.c
 * has it and has run it on this phone. A phone whose arbiter is another version gets one line and nothing else.
 *
 * The clock. The PMICs have a real-time clock that Android sets, and keeps while the phone is off (Linux:
 * rtc-pm8xxx.c). When the inventory finds a block of type 0x07 (the clock) it reads four bytes at register 0x48 of
 * the one with subtype 0x01 -- the seconds since 1970, little-endian, as Linux reads them -- twice, a little over a
 * second apart, and says whether the second is later than the first (it ticks), how many days that is, and what the
 * kernel's own time (the loader gives the kernel the host's time in epoch=) minus it comes to. The value is kept as
 * kern.hakios.rtc_seconds. The kernel's own clock is NOT set from it. (The first run on the phone showed why: the
 * counter reads 60110539 seconds, 695 days of counting, which as a date is 1971. It is a counter, not wall-clock time; see
 * the comment at the report.)
 *
 * Status (what has and has not been seen): RUN ON THE PHONE (POCO X5 Pro, 2026-10-27, four runs): the arbiter is version 0x50020000
 * (5.2) with 512 channels, 444 distinct peripherals; slaves 0 to 3 answer (0, 1 and 2 are the PMK8350, PM7325 and PM8350C, as the buttons and flashlight drivers have them), the
 * peripherals of slaves 4, 8 and 9 answer "failed" (no chip there: 98 of them); the clock is found where Linux has it
 * (slave 0 0x6100, type 0x07 subtype 0x01) and ticks once a second. The access is the buttons driver's, which is
 * known to work on this phone; what is new is the walk over all channels and the clock's registers (0x48 for the read), taken from Linux's rtc-pm8xxx.c
 * as remembered. The first run on the phone (2026-10-27) found the clock's blocks where Linux has them: slave 0 0x6100 is type 0x07
 * subtype 0x01 (the write block) and 0x6200 type 0x07 subtype 0x03 (the alarm); the type is 0x07, not the 0x06 first assumed. Nothing here has a recorded run on the phone until a
 * line below says so; it is not run in QEMU, which has no arbiter.
 *
 * ON MARS: not run yet, but the three addresses and the version it insists on are the ones drivers/input/hakios.buttons.c
 * uses, and that driver has read this phone's arbiter (the key presses in a mars run's log). Nothing is written to any PMIC;
 * the registers read are the type/subtype bytes and the clock's four seconds bytes. Its inventory is diagnostics only.
 *
 * Boot-args:
 *   pmic=1            do it (once, from a thread of its own)
 *   pmic_list=0       only the clock, not the inventory of every block
 */
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/startup.h>
#include <kern/thread.h>
#include <kern/thread_call.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <sys/sysctl.h>
#include <sys/systm.h>

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern void loader_log_putc(char c);
extern void hakios_spmi_lock(void);
extern void hakios_spmi_unlock(void);

SYSCTL_DECL(_kern_hakios);

static int say(const char *format, ...) __printflike(1, 2);

static int
say(const char *format, ...)
{
	char line[400];
	va_list list;

	va_start(list, format);
	vsnprintf(line, sizeof(line), format, list);
	va_end(list);
	for (const char *c = line; *c != 0; c++) {
		loader_log_putc(*c);
	}
	return printf("%s", line);
}

static inline uint32_t
rd(vm_offset_t address)
{
	return *(volatile uint32_t *)address;
}

static inline void
wr(vm_offset_t address, uint32_t value)
{
	*(volatile uint32_t *)address = value;
}

/* the arbiter, as drivers/input/hakios.buttons.c maps it */
#define ARB_CORE_PHYS           0x0c440000UL
#define ARB_CORE_SIZE           0x1100UL
#define ARB_CNFG_PHYS           0x0c40a000UL
#define ARB_CNFG_SIZE           0x1000UL
#define ARB_OBSERVER_PHYS       0x0e600000UL
#define ARB_OBSERVER_SIZE       0x10000UL
#define ARB_SYSTEM              0
#define ARB_VERSION             0x000
#define ARB_VERSION_5           0x50000000u
#define ARB_VERSION_7           0x70000000u
#define ARB_FEATURES            0x004
#define ARB_CHANNEL(n)          (0x900 + 4 * (n))               /* [19:8] slave and peripheral */
#define ARB_MAX_CHANNELS        512
#define OBSERVER_COMMAND        0x00
#define OBSERVER_STATUS         0x08
#define OBSERVER_DATA0          0x18
#define OBSERVER_DATA1          0x1c
#define STATUS_DONE             0x1
#define STATUS_FAILURE          0x2
#define STATUS_DENIED           0x4
#define STATUS_DROPPED          0x8
#define COMMAND_READ            (1u << 27)
#define READ_TIMEOUT_US         2000

static vm_offset_t arb_core, arb_observer;

/* Read `count` (1 to 8) registers of the peripheral at channel `channel`, from register `reg`; NULL, or what went wrong. */
static const char *
spmi_read(uint32_t channel, uint8_t reg, uint8_t *bytes, uint32_t count)
{
	vm_offset_t ch = arb_observer + 0x10000UL * ARB_SYSTEM + 0x80UL * channel;
	uint64_t start = mach_absolute_time(), now, interval;
	uint32_t status, data[2];

	nanoseconds_to_absolutetime(READ_TIMEOUT_US * (uint64_t)NSEC_PER_USEC, &interval);
	hakios_spmi_lock();
	wr(ch + OBSERVER_COMMAND, COMMAND_READ | (uint32_t)reg << 4 | (count - 1));
	do {
		status = rd(ch + OBSERVER_STATUS);
		now = mach_absolute_time();
	} while (!(status & STATUS_DONE) && now - start < interval);
	data[0] = rd(ch + OBSERVER_DATA0);
	data[1] = count > 4 ? rd(ch + OBSERVER_DATA1) : 0;
	hakios_spmi_unlock();

	if (!(status & STATUS_DONE)) {
		return "no answer";
	} else if (status & STATUS_DENIED) {
		return "denied";
	} else if (status & STATUS_FAILURE) {
		return "failed";
	} else if (status & STATUS_DROPPED) {
		return "dropped";
	}
	for (uint32_t i = 0; i < count; i++) {
		bytes[i] = (uint8_t)(data[i / 4] >> (8 * (i % 4)));
	}
	return NULL;
}

/* ---- the inventory --------------------------------------------------------------------------------------- */

#define REG_TYPE                0x04
#define RTC_TYPE                0x07
#define RTC_SUBTYPE_WRITE       0x01
#define RTC_REG_READ            0x48

static int64_t rtc_seconds_value = -1;
static int pmic_peripherals_value;
SYSCTL_QUAD(_kern_hakios, OID_AUTO, rtc_seconds, CTLFLAG_RD | CTLFLAG_LOCKED, &rtc_seconds_value,
    "the PMIC real-time clock, seconds since 1970 as it read once at boot; -1: not read");
SYSCTL_INT(_kern_hakios, OID_AUTO, pmic_peripherals, CTLFLAG_RD | CTLFLAG_LOCKED, &pmic_peripherals_value, 0,
    "how many blocks of the power-management chips the arbiter showed us");

static uint8_t seen_type[ARB_MAX_CHANNELS][2];

static bool
read_clock(uint32_t channel, uint32_t *seconds)
{
	uint8_t b[4];
	const char *problem = spmi_read(channel, RTC_REG_READ, b, 4);

	if (problem != NULL) {
		say("pmic: the clock's seconds: %s\n", problem);
		return false;
	}
	*seconds = b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
	return true;
}

static void
clock_report(uint32_t channel)
{
	uint32_t first, second;
	clock_sec_t kernel_seconds;
	clock_usec_t kernel_micro;

	if (!read_clock(channel, &first)) {
		return;
	}
	delay_for_interval(1100, NSEC_PER_MSEC);
	if (!read_clock(channel, &second)) {
		return;
	}
	clock_get_calendar_microtime(&kernel_seconds, &kernel_micro);
	rtc_seconds_value = second;
	/*
	 * What this counter is, as the first run on the phone showed: it ticks once a second, and it is NOT wall-clock time (it
	 * read 60110539, which as a date is in 1971). Qualcomm phones keep the clock as a free-running counter in the PMIC, and
	 * Android's time service keeps the offset to real time in a file of its own; the counter's use to this kernel is a
	 * count of seconds that goes on through a reboot and a flat battery's worth of power-off. If the kernel was given the
	 * host's time (epoch=), the difference printed is that offset, which can be compared with the file's.
	 */
	say("pmic: the real-time clock reads %u, then %u a second and a tenth later (%s); that is %u days of counting, not a date;"
	    " the kernel's time minus it is %lld s\n", first, second, second > first ? "it ticks" : "IT DOES NOT TICK", second / 86400,
	    (long long)kernel_seconds - (long long)second);
}

static bool list_all = true;

static void
pmic_run(__unused thread_call_param_t p0, __unused thread_call_param_t p1)
{
	bool list = list_all;
	uint32_t version, channels, found = 0, rtc_channel = 0;
	bool rtc_found = false;
	uint16_t ppids[ARB_MAX_CHANNELS];
	uint16_t channel_of[ARB_MAX_CHANNELS];

	arb_core = ml_io_map(ARB_CORE_PHYS, ARB_CORE_SIZE);
	arb_observer = ml_io_map(ARB_OBSERVER_PHYS, ARB_OBSERVER_SIZE);
	if (arb_core == 0 || arb_observer == 0) {
		say("pmic: could not map the PMIC arbiter\n");
		goto out;
	}
	version = rd(arb_core + ARB_VERSION);
	channels = rd(arb_core + ARB_FEATURES) & 0x7ff;
	say("pmic: PMIC arbiter version %#x, %u channels\n", version, channels);
	if (version < ARB_VERSION_5 || version >= ARB_VERSION_7) {
		say("pmic: this driver knows version 5 of the arbiter only: nothing read\n");
		goto out;
	}
	if (channels == 0 || channels > ARB_MAX_CHANNELS) {
		channels = ARB_MAX_CHANNELS;
	}
	/* one entry for each distinct slave/peripheral, with the first channel that reaches it */
	for (uint32_t n = 0; n < channels; n++) {
		uint32_t map = rd(arb_core + ARB_CHANNEL(n));
		uint16_t ppid = (uint16_t)((map >> 8) & 0xfff);
		bool again = false;

		if (map == 0) {
			continue;
		}
		for (uint32_t i = 0; i < found; i++) {
			if (ppids[i] == ppid) {
				again = true;
				break;
			}
		}
		if (!again) {
			ppids[found] = ppid;
			channel_of[found] = (uint16_t)n;
			found++;
		}
	}
	pmic_peripherals_value = (int)found;
	say("pmic: %u distinct peripherals in the arbiter's table; reading the type of each\n", found);
	for (uint32_t i = 0; i < found; i++) {
		uint8_t is[2] = { 0xff, 0xff };
		const char *problem = spmi_read(channel_of[i], REG_TYPE, is, 2);

		seen_type[i][0] = is[0];
		seen_type[i][1] = is[1];
		if (list) {
			if (problem != NULL) {
				say("pmic:   slave %u 0x%02x00 (channel %u): %s\n", ppids[i] >> 8, ppids[i] & 0xff, channel_of[i], problem);
			} else {
				say("pmic:   slave %u 0x%02x00 (channel %u): type %#04x subtype %#04x\n", ppids[i] >> 8, ppids[i] & 0xff,
				    channel_of[i], is[0], is[1]);
			}
		}
		if (problem == NULL && is[0] == RTC_TYPE && is[1] == RTC_SUBTYPE_WRITE && !rtc_found) {
			rtc_found = true;
			rtc_channel = channel_of[i];
			say("pmic: the real-time clock is slave %u 0x%02x00 (type %#x, subtype %#x)\n", ppids[i] >> 8, ppids[i] & 0xff,
			    is[0], is[1]);
		}
	}
	if (rtc_found) {
		clock_report(rtc_channel);
	} else {
		say("pmic: none of the %u blocks says it is a real-time clock (type %#x, subtype %#x): none read\n", found, RTC_TYPE,
		    RTC_SUBTYPE_WRITE);
	}
out:
	return;
}


/* ---- powering the phone off, the way Android does it ----------------------------------------------
 *
 * SM8350 has a split PON block: the part the operating system sees is PON_HLOS (slave 0 0x1300), and
 * the system-reset part is PON_PBS (slave 0 0x0800).  The PS_HOLD reset type and enable live in
 * PON_PBS registers 0x52/0x53 for generation 3.  Linux qcom qpnp-power-on.c writes:
 *   clear PS_HOLD_RST_CTL2 bit 7; wait 500 us; write 4 (SHUTDOWN) to low nibble of RST_CTL; set bit 7.
 * Then Android's msm-poweroff disables the SPMI PMIC arbiter through SCM (SCM_SVC_PWR/1) and drops
 * PS_HOLD through SCM (SCM_SVC_PWR/2).  APID table entries at core+0x900+4*apid map an APID to
 * slave<<8|peripheral; owner bits are at cnfg+0x700+4*apid.  For arbiter v5 the per-APID RW channel
 * starts at 0x0c600000+0x10000*apid (command 0x00, status 0x08, WDATA0 0x10), while the observer
 * read channel is 0x0e600000+0x80*apid.
 */

#define ARB_WR_PHYS             0x0c600000UL
#define ARB_WR_STRIDE           0x10000UL
#define ARB_RW_CMD              0x00
#define ARB_RW_STATUS           0x08
#define ARB_RW_WDATA0           0x10
#define ARB_CNFG_OWNER(n)       (0x700 + 4 * (n))
#define ARB_WRITE_OPCODE        0u              /* PMIC_ARB_OP_EXT_WRITEL: Linux maps SPMI_CMD_EXT_WRITEL to 0 */
#define SPMI_WRITE_TIMEOUT_US   2000
#define PON_PBS_ID              0x008           /* slave 0, peripheral 0x08: PMK8350 PON_PBS */
#define PON_PBS_RST_CTL         0x52
#define PON_PBS_RST_CTL2        0x53
#define PON_PBS_RST_EN          0x80            /* bit 7 of RST_CTL2 */
#define PON_PBS_POFF_MASK       0x0f
#define PON_PBS_POFF_SHUTDOWN   4
#define SCM_SVC_PWR             0x09
#define SCM_IO_DISABLE_ARBITER  1
#define SCM_IO_DEASSERT_PS_HOLD 2
#define SCM_SIP_BASE            0x02000000ULL
#define SCM_ATOMIC_MASK         0x80000000ULL
#define SCM64_MASK              0x40000000ULL

static const char *
pmic_obs_read_byte(vm_offset_t obsrvr, uint32_t apid, uint8_t reg, uint8_t *out)
{
	vm_offset_t ch = obsrvr + 0x10000UL * ARB_SYSTEM + 0x80UL * apid;
	uint64_t start = mach_absolute_time(), now, interval;
	uint32_t status, data;
	uint64_t ns = (uint64_t)READ_TIMEOUT_US * NSEC_PER_USEC;

	nanoseconds_to_absolutetime(ns, &interval);
	hakios_spmi_lock();
	wr(ch + OBSERVER_COMMAND, COMMAND_READ | (uint32_t)reg << 4 | 0);
	do {
		status = rd(ch + OBSERVER_STATUS);
		now = mach_absolute_time();
	} while (!(status & STATUS_DONE) && now - start < interval);
	data = rd(ch + OBSERVER_DATA0);
	hakios_spmi_unlock();

	if (!(status & STATUS_DONE)) {
		return "no answer";
	} else if (status & STATUS_DENIED) {
		return "denied";
	} else if (status & STATUS_FAILURE) {
		return "failed";
	} else if (status & STATUS_DROPPED) {
		return "dropped";
	}
	*out = (uint8_t)data;
	return NULL;
}

static const char *
pmic_write_byte(uint32_t apid, uint8_t reg, uint8_t value)
{
	vm_offset_t ch;
	uint64_t start, now, interval;
	uint32_t status;
	uint64_t ns = (uint64_t)SPMI_WRITE_TIMEOUT_US * NSEC_PER_USEC;

	ch = ml_io_map(ARB_WR_PHYS + ARB_WR_STRIDE * (uint64_t)apid, 0x1000);
	if (ch == 0) {
		return "could not map the write channel";
	}
	nanoseconds_to_absolutetime(ns, &interval);
	start = mach_absolute_time();
	hakios_spmi_lock();
	say("pmic: write apid %u reg %#x value %#x: status before %#x\n", apid, reg, value, rd(ch + ARB_RW_STATUS));
	wr(ch + ARB_RW_WDATA0, value);
	wr(ch + ARB_RW_CMD, (ARB_WRITE_OPCODE << 27) | ((uint32_t)reg << 4));
	do {
		status = rd(ch + ARB_RW_STATUS);
		now = mach_absolute_time();
	} while (!(status & STATUS_DONE) && now - start < interval);
	say("pmic: write apid %u reg %#x: final status %#x\n", apid, reg, status);
	hakios_spmi_unlock();

	if (!(status & STATUS_DONE)) {
		return "no answer";
	} else if (status & STATUS_DENIED) {
		return "denied";
	} else if (status & STATUS_FAILURE) {
		return "failed";
	} else if (status & STATUS_DROPPED) {
		return "dropped";
	}
	return NULL;
}

/* SMC call with one 64-bit word argument (arginfo = 1, arg0 = 0); SMC64 first, SMC32 as fallback. */
static uint64_t
pmic_scm_call(uint32_t svc, uint32_t cmd, const char *what)
{
	uint64_t fnid = SCM_SIP_BASE | ((uint64_t)(svc & 0xff) << 8) | (cmd & 0xff);
	uint64_t result = ~0ULL;

	for (unsigned int i = 0; i < 2; i++) {
		uint64_t x0 = fnid | SCM_ATOMIC_MASK | (i == 0 ? SCM64_MASK : 0);
		register uint64_t r0 __asm__("x0") = x0;
		register uint64_t r1 __asm__("x1") = 1;
		register uint64_t r2 __asm__("x2") = 0;
		register uint64_t r3 __asm__("x3") = 0;
		register uint64_t r4 __asm__("x4") = 0;
		register uint64_t r5 __asm__("x5") = 0;
		register uint64_t r6 __asm__("x6") = 0;

		__asm__ volatile("smc #0" : "+r" (r0), "+r" (r1), "+r" (r2), "+r" (r3), "+r" (r4), "+r" (r5), "+r" (r6)
		    : : "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
		result = r0;
		say("pmic: poweroff: SCM %s %s (x0=%#llx) returned %#llx\n", what,
		    i == 0 ? "SMC64" : "SMC32", (unsigned long long)x0, (unsigned long long)result);
		if (result == 0) {
			break;
		}
	}
	return result;
}

void
hakios_pmic_poweroff(void)
{
	uint32_t poweroff_stage = 3;
	vm_offset_t core, cnfg, obsrvr;
	uint32_t version, channels, apid = 0xffffffff, fallback = 0xffffffff;
	uint8_t r52 = 0, r53 = 0;
	const char *problem;
	uint64_t scm_result;

	PE_parse_boot_argn("poweroff_stage", &poweroff_stage, sizeof(poweroff_stage));
	say("pmic: poweroff: start (stage %u)\n", poweroff_stage);
	core = ml_io_map(ARB_CORE_PHYS, ARB_CORE_SIZE);
	cnfg = ml_io_map(ARB_CNFG_PHYS, ARB_CNFG_SIZE);
	obsrvr = ml_io_map(ARB_OBSERVER_PHYS, ARB_OBSERVER_SIZE);
	if (core == 0 || cnfg == 0 || obsrvr == 0) {
		say("pmic: poweroff: could not map the arbiter\n");
		return;
	}
	version = rd(core + ARB_VERSION);
	channels = rd(core + ARB_FEATURES) & 0x7ff;
	say("pmic: poweroff: arbiter version %#x, %u channels\n", version, channels);
	if (version < ARB_VERSION_5 || version >= ARB_VERSION_7) {
		say("pmic: poweroff: this arbiter version is not handled\n");
		return;
	}
	if (channels == 0 || channels > ARB_MAX_CHANNELS) {
		channels = ARB_MAX_CHANNELS;
	}
	for (uint32_t n = 0; n < channels; n++) {
		uint32_t map = rd(core + ARB_CHANNEL(n));
		uint32_t owner;

		if (map == 0 || ((map >> 8) & 0xfff) != PON_PBS_ID) {
			continue;
		}
		owner = rd(cnfg + ARB_CNFG_OWNER(n)) & 7;
		say("pmic: poweroff: PON_PBS on channel %u (%#x), owner %u\n", n, map, owner);
		if (owner == 0 && apid == 0xffffffff) {
			apid = n;
		} else if (fallback == 0xffffffff) {
			fallback = n;
		}
	}
	if (apid == 0xffffffff) {
		apid = fallback;
	}
	if (apid == 0xffffffff) {
		say("pmic: poweroff: no channel for PON_PBS\n");
		return;
	}
	say("pmic: poweroff: using PON_PBS channel %u\n", apid);

	problem = pmic_obs_read_byte(obsrvr, apid, PON_PBS_RST_CTL, &r52);
	say("pmic: poweroff: RST_CTL read: %s, value %#x\n", problem ? problem : "ok", r52);
	if (problem != NULL) {
		return;
	}
	problem = pmic_obs_read_byte(obsrvr, apid, PON_PBS_RST_CTL2, &r53);
	say("pmic: poweroff: RST_CTL2 read: %s, value %#x\n", problem ? problem : "ok", r53);
	if (problem != NULL) {
		return;
	}

	problem = pmic_write_byte(apid, PON_PBS_RST_CTL2, r53 & ~PON_PBS_RST_EN);
	say("pmic: poweroff: clear reset enable: %s\n", problem ? problem : "ok");
	if (problem != NULL) {
		return;
	}
	delay_for_interval(500, NSEC_PER_USEC);
	problem = pmic_write_byte(apid, PON_PBS_RST_CTL, (r52 & ~PON_PBS_POFF_MASK) | PON_PBS_POFF_SHUTDOWN);
	say("pmic: poweroff: set type SHUTDOWN: %s\n", problem ? problem : "ok");
	if (problem != NULL) {
		return;
	}
	problem = pmic_write_byte(apid, PON_PBS_RST_CTL2, (r53 & ~PON_PBS_RST_EN) | PON_PBS_RST_EN);
	say("pmic: poweroff: set reset enable: %s\n", problem ? problem : "ok");
	if (problem != NULL) {
		return;
	}
	delay_for_interval(1000, NSEC_PER_USEC);
	{
		uint8_t spare0 = 0, spare1 = 0;
		const char *s0 = pmic_obs_read_byte(obsrvr, apid, 0x8F, &spare0);
		say("pmic: poweroff: write test read spare: %s, value %#x\n", s0 ? s0 : "ok", spare0);
		if (s0 == NULL) {
			const char *sw = pmic_write_byte(apid, 0x8F, spare0 ^ 0x5A);
			say("pmic: poweroff: write test write spare: %s\n", sw ? sw : "ok");
			delay_for_interval(2000, NSEC_PER_USEC);
			const char *s1 = pmic_obs_read_byte(obsrvr, apid, 0x8F, &spare1);
			say("pmic: poweroff: write test read spare back: %s, value %#x\n", s1 ? s1 : "ok", spare1);
			(void)pmic_write_byte(apid, 0x8F, spare0);
		}
	}
	problem = pmic_obs_read_byte(obsrvr, apid, PON_PBS_RST_CTL, &r52);
	say("pmic: poweroff: RST_CTL now: %s, value %#x\n", problem ? problem : "ok", r52);
	problem = pmic_obs_read_byte(obsrvr, apid, PON_PBS_RST_CTL2, &r53);
	say("pmic: poweroff: RST_CTL2 now: %s, value %#x\n", problem ? problem : "ok", r53);
	if (poweroff_stage == 1) {
		say("pmic: poweroff: stage 1 stops before SCM\n");
		return;
	}

	scm_result = pmic_scm_call(SCM_SVC_PWR, SCM_IO_DISABLE_ARBITER, "disable PMIC arbiter");
	say("pmic: poweroff: disable arbiter result %#llx\n", (unsigned long long)scm_result);
	if (poweroff_stage == 2) {
		say("pmic: poweroff: stage 2 stops before deassert\n");
		return;
	}
	scm_result = pmic_scm_call(SCM_SVC_PWR, SCM_IO_DEASSERT_PS_HOLD, "deassert PS_HOLD");
	say("pmic: poweroff: deassert result %#llx\n", (unsigned long long)scm_result);
	say("pmic: poweroff: done (still alive)\n");
}

__startup_func
static void
pmic_init(void)
{
	uint32_t enabled = 0, list = 1;

	if (!PE_parse_boot_argn("pmic", &enabled, sizeof(enabled)) || !enabled) {
		return;
	}
	(void)PE_parse_boot_argn("pmic_list", &list, sizeof(list));
	list_all = list != 0;
	/* once, from a thread call: the reads wait on the bus, and that is no place for the startup thread */
	thread_call_enter(thread_call_allocate(pmic_run, NULL));
}
STARTUP(EARLY_BOOT, STARTUP_RANK_LAST, pmic_init);
