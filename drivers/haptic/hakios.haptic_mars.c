/*
 * Linear resonant actuator driver for Xiaomi 11 Pro (mars, SM8350): Awinic AW8697 (ID 0x97).
 *
 * Hardware facts verified read-only from Mars Android device tree and register dump:
 *   I2C        qupv3_se6_i2c (i2c@998000), addr 0x5a, bit-banged on GPIO28 (SDA) / GPIO29 (SCL)
 *   reset      GPIO155 (high = running; low 5 ms then high on release)
 *   interrupt  GPIO119 (pulled up; status polled over I2C via SYSINT/GLB_STATE)
 *   firmware   fw/aw8697_haptic.bin (16-bit BE checksum, 16-bit BE base addr 0x0800, RAM payload)
 *
 * Boot arguments (off by default):
 *   haptic=1   read-only pin, chip ID (0x97), and register dump
 *   haptic=2   release GPIO155 reset and dump post-reset registers (no I2C writes)
 *   haptic=3   configure safe Android defaults, load fw/aw8697_haptic.bin to RAM & verify readback
 *   haptic=4   same as 3, then play one short effect (haptic_effect=N, default 1), capped at 1000 ms
 *   haptic=5   same as 3, expose /dev/hakios-haptic for Darwin Actuator audio plugin
 */
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <miscfs/devfs/devfs.h>
#include <sys/conf.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <sys/uio.h>
#include <sys/hakios.audio.h>
#include <sys/hakios.input.h>
#include <vm/vm_kern.h>

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern void kprintf(const char *, ...) __printflike(1, 2);

#define TLMM_PHYS               0x0f100000u
#define TLMM_SIZE               0x00100000u
#define GPIO_CFG(n)             (tlmm + 0x1000u * (n))
#define GPIO_IO(n)              (tlmm + 0x1000u * (n) + 4u)
#define CFG_OE                  (1u << 9)
#define IO_OUT                  (1u << 1)
#define IO_IN                   (1u << 0)

#define PIN_SDA                 28u
#define PIN_SCL                 29u
#define PIN_RESET               155u
#define PIN_IRQ                 119u
#define AW_ADDRESS              0x5au

#define AW_REG_ID               0x00
#define AW_REG_SYSST            0x01
#define AW_REG_SYSINT           0x02
#define AW_REG_SYSINTM          0x03
#define AW_REG_SYSCTRL          0x04
#define AW_REG_GO               0x05
#define AW_REG_WAVSEQ1          0x07
#define AW_REG_WAVSEQ2          0x08
#define AW_REG_WAVLOOP1         0x0f
#define AW_REG_BASE_ADDRH       0x21
#define AW_REG_BASE_ADDRL       0x22
#define AW_REG_BSTCFG           0x34
#define AW_REG_DATDBG           0x39
#define AW_REG_BSTDBG4          0x3a
#define AW_REG_RAMADDRH         0x40
#define AW_REG_RAMADDRL         0x41
#define AW_REG_RAMDATA          0x42
#define AW_REG_GLB_STATE        0x46
#define AW_REG_F_PRE_H          0x49
#define AW_REG_F_PRE_L          0x4a
#define AW_REG_TSET             0x4d
#define AW_REG_R_SPARE          0x5d
#define AW_REG_D2SCFG           0x5e

#define AW_CHIPID               0x97
#define AW_SYSCTRL_STANDBY      (1u << 0)
#define AW_SYSCTRL_BST_BOOST    (1u << 1)
#define AW_SYSCTRL_PLAY_RAM     (0u << 2)
#define AW_SYSCTRL_PLAY_MASK    (3u << 2)
#define AW_SYSCTRL_RAMINIT_EN   (1u << 5)
#define AW_SYSCTRL_WAVDAT_1X    (1u << 6)
#define AW_SYSINT_FAULTS        0xe6u   /* BST_ERR, OV, UV, OCD, OT */
#define AW_GAIN_DEFAULT         0x80u
#define AW_BST_VOL_RAM          0x10u
#define HAPTIC_MAX_MS           1000u

static vm_offset_t tlmm;
static uint32_t level;
static uint32_t effect_arg = 1;
static char haptic_status[256] = "idle";
SYSCTL_DECL(_kern_hakios);
SYSCTL_STRING(_kern_hakios, OID_AUTO, haptic_status, CTLFLAG_RD | CTLFLAG_LOCKED,
    haptic_status, 0, "Mars AW8697 haptic driver status");
static bool broken, released, leaving;
static uint32_t saved_cfg[2], saved_io[2];

#define say(fmt, ...) printf("haptic-mars: " fmt, ##__VA_ARGS__)

static inline uint32_t
rd(vm_offset_t addr)
{
	return *(volatile uint32_t *)addr;
}

static inline void
wr(vm_offset_t addr, uint32_t val)
{
	*(volatile uint32_t *)addr = val;
	__asm__ volatile ("dsb sy" ::: "memory");
}

static void
wait_us(unsigned us)
{
	uint64_t ticks = 0, start = mach_absolute_time();

	nanoseconds_to_absolutetime((uint64_t)us * NSEC_PER_USEC, &ticks);
	while (mach_absolute_time() - start < ticks) {
		__asm__ volatile ("yield");
	}
}

static void
wait_ms(unsigned ms)
{
	if (ms >= 5) {
		uint64_t deadline;

		clock_interval_to_deadline(ms, NSEC_PER_MSEC, &deadline);
		assert_wait_deadline((event_t)&level, THREAD_UNINT, deadline);
		thread_block(THREAD_CONTINUE_NULL);
	} else {
		wait_us(ms * 1000u);
	}
}

static void
reset_pin(bool high)
{
	uint32_t cfg = rd(GPIO_CFG(PIN_RESET));

	/* gpio function 0, 2 mA, no pull, output */
	wr(GPIO_CFG(PIN_RESET), (cfg & ~0x3ffu) | CFG_OE);
	wr(GPIO_IO(PIN_RESET), high ? IO_OUT : 0u);
	released = high;
}

/* Open-drain bit-banged I2C on GPIO28 (SDA) / GPIO29 (SCL). */
static void
line_low(unsigned pin)
{
	wr(GPIO_IO(pin), 0u);
	wr(GPIO_CFG(pin), (rd(GPIO_CFG(pin)) & ~0x3ffu) | CFG_OE | 0x03u);
}

static void
line_release(unsigned pin)
{
	wr(GPIO_CFG(pin), (rd(GPIO_CFG(pin)) & ~0x3ffu) | 0x03u);
}

static bool
line_read(unsigned pin)
{
	return (rd(GPIO_IO(pin)) & IO_IN) != 0;
}

static bool
bus_take(void)
{
	saved_cfg[0] = rd(GPIO_CFG(PIN_SDA));
	saved_io[0] = rd(GPIO_IO(PIN_SDA));
	saved_cfg[1] = rd(GPIO_CFG(PIN_SCL));
	saved_io[1] = rd(GPIO_IO(PIN_SCL));
	line_release(PIN_SDA);
	line_release(PIN_SCL);
	wait_us(5);
	if (!line_read(PIN_SDA) || !line_read(PIN_SCL)) {
		wr(GPIO_IO(PIN_SDA), saved_io[0]);
		wr(GPIO_CFG(PIN_SDA), saved_cfg[0]);
		wr(GPIO_IO(PIN_SCL), saved_io[1]);
		wr(GPIO_CFG(PIN_SCL), saved_cfg[1]);
		return false;
	}
	return true;
}

static void
bus_give_back(void)
{
	wr(GPIO_IO(PIN_SDA), saved_io[0]);
	wr(GPIO_CFG(PIN_SDA), saved_cfg[0]);
	wr(GPIO_IO(PIN_SCL), saved_io[1]);
	wr(GPIO_CFG(PIN_SCL), saved_cfg[1]);
}

static void
i2c_start(void)
{
	line_release(PIN_SDA);
	line_release(PIN_SCL);
	wait_us(4);
	line_low(PIN_SDA);
	wait_us(4);
	line_low(PIN_SCL);
	wait_us(4);
}

static void
i2c_stop(void)
{
	line_low(PIN_SDA);
	wait_us(4);
	line_release(PIN_SCL);
	wait_us(4);
	line_release(PIN_SDA);
	wait_us(4);
}

static bool
i2c_write(uint8_t byte)
{
	bool ack;

	for (int i = 7; i >= 0; i--) {
		if ((byte >> i) & 1u) {
			line_release(PIN_SDA);
		} else {
			line_low(PIN_SDA);
		}
		wait_us(3);
		line_release(PIN_SCL);
		wait_us(4);
		line_low(PIN_SCL);
		wait_us(2);
	}
	line_release(PIN_SDA);
	wait_us(3);
	line_release(PIN_SCL);
	wait_us(4);
	ack = !line_read(PIN_SDA);
	line_low(PIN_SCL);
	wait_us(2);
	return ack;
}

static uint8_t
i2c_read(bool ack)
{
	uint8_t val = 0;

	line_release(PIN_SDA);
	for (int i = 7; i >= 0; i--) {
		wait_us(3);
		line_release(PIN_SCL);
		wait_us(4);
		if (line_read(PIN_SDA)) {
			val |= (uint8_t)(1u << i);
		}
		line_low(PIN_SCL);
		wait_us(2);
	}
	if (ack) {
		line_low(PIN_SDA);
	} else {
		line_release(PIN_SDA);
	}
	wait_us(3);
	line_release(PIN_SCL);
	wait_us(4);
	line_low(PIN_SCL);
	wait_us(2);
	line_release(PIN_SDA);
	return val;
}

static bool
regs_read(uint8_t reg, uint8_t *out, unsigned count)
{
	bool ok;

	if (!bus_take()) {
		return false;
	}
	i2c_start();
	ok = i2c_write((AW_ADDRESS << 1) | 0) && i2c_write(reg);
	if (ok) {
		i2c_start();
		ok = i2c_write((AW_ADDRESS << 1) | 1);
		for (unsigned i = 0; ok && i < count; i++) {
			out[i] = i2c_read(i + 1 < count);
		}
	}
	i2c_stop();
	bus_give_back();
	return ok;
}

static bool
regs_write(uint8_t reg, const uint8_t *vals, unsigned count)
{
	bool ok;

	if (!bus_take()) {
		return false;
	}
	i2c_start();
	ok = i2c_write((AW_ADDRESS << 1) | 0) && i2c_write(reg);
	for (unsigned i = 0; ok && i < count; i++) {
		ok = i2c_write(vals[i]);
	}
	i2c_stop();
	bus_give_back();
	return ok;
}

static bool
get(uint8_t reg, uint8_t *val)
{
	return regs_read(reg, val, 1);
}

static bool
put(uint8_t reg, uint8_t val)
{
	return regs_write(reg, &val, 1);
}

static bool
put_bits(uint8_t reg, uint8_t mask, uint8_t val)
{
	uint8_t cur = 0;

	if (!get(reg, &cur)) {
		return false;
	}
	cur = (uint8_t)((cur & mask) | val);
	return put(reg, cur);
}

static void
give_up(const char *why)
{
	broken = true;
	snprintf(haptic_status, sizeof(haptic_status), "fault: %s", why);
	say("%s: holding AW8697 in reset (GPIO%u low)\n", why, PIN_RESET);
	if (tlmm != 0) {
		reset_pin(false);
	}
}

static bool
healthy(const char *when)
{
	uint8_t sysst = 0, sysint = 0;

	if (!get(AW_REG_SYSST, &sysst) || !get(AW_REG_SYSINT, &sysint)) {
		give_up("I2C read failed during health check");
		return false;
	}
	/* Immediate fatal faults: boost error, over-voltage, over-current, over-temp. */
	if (sysint & 0xc6u) {
		char msg[128];
		snprintf(msg, sizeof(msg), "%s sysst=%#x sysint=%#x", when, sysst, sysint);
		say("FAULT %s\n", msg);
		give_up(msg);
		return false;
	}
	/* UVLI (0x20) can latch transiently across reset/RAMINIT; re-check once after clear. */
	if (sysint & 0x20u) {
		uint8_t recheck = 0;
		wait_ms(2);
		if (!get(AW_REG_SYSINT, &recheck)) {
			give_up("I2C read failed during UVLI recheck");
			return false;
		}
		if (recheck & AW_SYSINT_FAULTS) {
			char msg[128];
			snprintf(msg, sizeof(msg), "%s persistent sysst=%#x int=%#x->%#x", when, sysst, sysint, recheck);
			say("FAULT %s\n", msg);
			give_up(msg);
			return false;
		}
		say("cleared transient UVLI (%s: sysst=%#x int=%#x->%#x)\n", when, sysst, sysint, recheck);
	}
	return true;
}

static bool
wait_standby(unsigned ms, uint32_t *seen_out)
{
	uint32_t seen = 0;

	for (unsigned waited = 0; waited <= ms; waited += 2) {
		uint8_t state = 0xff;

		if (!get(AW_REG_GLB_STATE, &state)) {
			if (seen_out) *seen_out = seen;
			return false;
		}
		seen |= 1u << (state & 0x0f);
		if ((state & 0x0f) == 0) {
			if (seen_out) *seen_out = seen;
			return true;
		}
		wait_ms(2);
	}
	if (seen_out) *seen_out = seen;
	return false;
}

static bool
configure_chip(void)
{
	/* Clear pending interrupts, set safe Mars DT defaults (f0=1700 -> 0x06a4, bst_vol_ram=0x10). */
	uint8_t sysint = 0;
	(void)get(AW_REG_SYSINT, &sysint);
	(void)get(AW_REG_SYSINT, &sysint);
	if (!put(AW_REG_SYSCTRL, AW_SYSCTRL_WAVDAT_1X | AW_SYSCTRL_PLAY_RAM | AW_SYSCTRL_BST_BOOST | AW_SYSCTRL_STANDBY) ||
	    !put(AW_REG_BSTDBG4, (uint8_t)((AW_BST_VOL_RAM << 1) | 0x40u)) ||
	    !put(AW_REG_DATDBG, AW_GAIN_DEFAULT) ||
	    !put(AW_REG_F_PRE_H, 0x06u) ||
	    !put(AW_REG_F_PRE_L, 0xa4u) ||
	    !put(AW_REG_TSET, 0x12u) ||
	    !put(AW_REG_R_SPARE, 0x68u) ||
	    !put(AW_REG_D2SCFG, 0x2cu) ||
	    !put(AW_REG_SYSINTM, 0x99u)) {
		give_up("configure_chip write failed");
		return false;
	}
	return healthy("after configure");
}

static bool
load_waveforms(void)
{
	uint64_t size = 0;
	const uint8_t *file = hakios_image_file("fw", "aw8697_haptic.bin", &size, NULL);
	uint32_t sum = 0, base, length;
	uint8_t addr[2], back[64];

	if (file == NULL || size < 8) {
		say("no fw/aw8697_haptic.bin staged\n");
		return false;
	}
	for (uint64_t i = 2; i < size; i++) {
		sum += file[i];
	}
	if ((sum & 0xffffu) != (uint32_t)((file[0] << 8) | file[1])) {
		say("aw8697_haptic.bin checksum mismatch (got %#x, header %#x)\n",
		    sum & 0xffffu, (file[0] << 8) | file[1]);
		return false;
	}
	base = (uint32_t)((file[2] << 8) | file[3]);
	length = (uint32_t)size - 4;
	addr[0] = (uint8_t)(base >> 8);
	addr[1] = (uint8_t)base;
	if (!put_bits(AW_REG_SYSCTRL, (uint8_t)~AW_SYSCTRL_RAMINIT_EN, AW_SYSCTRL_RAMINIT_EN) ||
	    !put(AW_REG_BASE_ADDRH, addr[0]) ||
	    !put(AW_REG_BASE_ADDRL, addr[1]) ||
	    !regs_write(AW_REG_RAMADDRH, addr, 2)) {
		give_up("RAM init/address write failed");
		return false;
	}
	for (uint32_t at = 0; at < length; at += 32) {
		unsigned n = length - at < 32 ? length - at : 32;
		if (!regs_write(AW_REG_RAMDATA, file + 4 + at, n)) {
			give_up("RAM write failed");
			return false;
		}
	}
	if (!regs_write(AW_REG_RAMADDRH, addr, 2)) {
		give_up("RAM address reset failed");
		return false;
	}
	for (uint32_t at = 0; at < length; at += sizeof(back)) {
		unsigned n = length - at < sizeof(back) ? length - at : sizeof(back);
		if (!regs_read(AW_REG_RAMDATA, back, n) || memcmp(back, file + 4 + at, n) != 0) {
			say("RAM readback mismatch at %#x\n", base + at);
			give_up("RAM verify failed");
			return false;
		}
	}
	if (!put_bits(AW_REG_SYSCTRL, (uint8_t)~AW_SYSCTRL_RAMINIT_EN, 0)) {
		give_up("RAM init disable failed");
		return false;
	}
	wait_ms(2);
	snprintf(haptic_status, sizeof(haptic_status), "ram_ok bytes=%u base=%#x", length, base);
	say("loaded aw8697_haptic.bin: %u bytes at %#x, readback OK\n", length, base);
	return healthy("after RAM load");
}

static bool
play_effect(unsigned eff, uint8_t gain, bool loop)
{
	uint64_t began = mach_absolute_time(), ended;
	uint32_t seen = 0;
	bool done;

	if (!put(AW_REG_GO, 0) ||
	    !put_bits(AW_REG_SYSCTRL, (uint8_t)~AW_SYSCTRL_PLAY_MASK, AW_SYSCTRL_PLAY_RAM) ||
	    !put_bits(AW_REG_SYSCTRL, (uint8_t)~AW_SYSCTRL_STANDBY, 0) ||
	    !put_bits(AW_REG_SYSCTRL, (uint8_t)~AW_SYSCTRL_BST_BOOST, AW_SYSCTRL_BST_BOOST) ||
	    !put(AW_REG_BSTDBG4, (uint8_t)((AW_BST_VOL_RAM << 1) | 0x40u)) ||
	    !put(AW_REG_WAVSEQ1, (uint8_t)eff) ||
	    !put(AW_REG_WAVSEQ2, 0x00u) ||
	    !put(AW_REG_WAVLOOP1, loop ? 0x0fu : 0x00u) ||
	    !put(AW_REG_DATDBG, gain) ||
	    !healthy("before play")) {
		return false;
	}
	if (!put(AW_REG_GO, 1)) {
		give_up("GO write NACK");
		return false;
	}
	wait_ms(4);
	done = wait_standby(HAPTIC_MAX_MS, &seen);
	absolutetime_to_nanoseconds(mach_absolute_time() - began, &ended);
	if (!done) {
		(void)put(AW_REG_GO, 0);
		(void)wait_standby(50, NULL);
	}
	(void)put_bits(AW_REG_SYSCTRL, (uint8_t)~AW_SYSCTRL_STANDBY, AW_SYSCTRL_STANDBY);
	snprintf(haptic_status, sizeof(haptic_status), "played eff=%u gain=%#x standby=%u ms=%llu states=%#x", eff, gain, done, ended / NSEC_PER_MSEC, seen);
	say("played waveform %u gain=%#x: standby=%u after %llu ms (states=%#x)\n",
	    eff, gain, done, ended / NSEC_PER_MSEC, seen);
	return healthy("after play");
}

/* ---- /dev/hakios-haptic (haptic=5) ---------------------------------------- */

static volatile uint64_t heard_us;
static volatile uint64_t onset_us;
static volatile uint32_t last_peak;
static volatile unsigned pending_eff;
static uint32_t hap_taps, hap_loops, hap_dropped_cooldown;

static uint64_t
hap_now_us(void)
{
	uint64_t ns = 0;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns / NSEC_PER_USEC;
}

static uint8_t
hap_gain_for(uint32_t peak)
{
	if (peak >= 10922u) {
		return AW_GAIN_DEFAULT;
	}
	/* Linearly scale soft UI ticks from 0x50 up to Android's cap (0x80). */
	return (uint8_t)(0x50u + ((peak * 0x30u) / 10922u));
}

static int
hap_open(__unused dev_t d, __unused int f, __unused int t, __unused struct proc *p)
{
	return 0;
}

static int
hap_close(__unused dev_t d, __unused int f, __unused int t, __unused struct proc *p)
{
	return 0;
}

static int
hap_write(__unused dev_t d, struct uio *uio, __unused int f)
{
	int16_t buf[64];
	user_ssize_t resid = uio_resid(uio);
	uint32_t peak = 0;

	while (resid >= 2) {
		int chunk = resid > (user_ssize_t)sizeof(buf) ? (int)sizeof(buf) : (int)(resid & ~1);
		if (uiomove((caddr_t)buf, chunk, uio) != 0) {
			return EIO;
		}
		for (int i = 0; i < chunk / 2; i++) {
			int32_t s = buf[i];
			uint32_t a = (uint32_t)(s < 0 ? -s : s);
			if (a > peak) peak = a;
		}
		resid -= chunk;
	}
	uio_setresid(uio, 0);
	if (peak >= 256) {
		uint64_t now = hap_now_us();
		if (now - heard_us > 80000ULL) {
			onset_us = now;
			last_peak = peak;
			pending_eff = 1;
		} else {
			if (peak > last_peak) last_peak = peak;
			if (now - onset_us >= 120000ULL && pending_eff == 0) {
				pending_eff = 11;
			}
		}
		heard_us = now;
	}
	return 0;
}

static const struct cdevsw hap_cdevsw = {
	.d_open = hap_open, .d_close = hap_close, .d_read = eno_rdwrt, .d_write = hap_write,
	.d_ioctl = eno_ioctl, .d_stop = eno_stop, .d_reset = eno_reset, .d_select = eno_select,
	.d_mmap = eno_mmap, .d_strategy = eno_strat, .d_type = 0,
};

static void
haptic_thread(__unused void *arg, __unused wait_result_t wr_res)
{
	uint8_t id = 0, sysst = 0, sysctrl = 0, glb = 0;
	snprintf(haptic_status, sizeof(haptic_status), "level=%u waiting", level);
	wait_ms(25000);

	say("level %u: GPIO%u reset, I2C 0x%02x on GPIO%u(SDA)/GPIO%u(SCL), IRQ GPIO%u\n",
	    level, PIN_RESET, AW_ADDRESS, PIN_SDA, PIN_SCL, PIN_IRQ);
	say("pins at start: reset_cfg=%#x reset_io=%#x sda_cfg=%#x scl_cfg=%#x irq_io=%#x\n",
	    rd(GPIO_CFG(PIN_RESET)), rd(GPIO_IO(PIN_RESET)),
	    rd(GPIO_CFG(PIN_SDA)), rd(GPIO_CFG(PIN_SCL)), rd(GPIO_IO(PIN_IRQ)));

	if (level == 1) {
		if (get(AW_REG_ID, &id)) {
			(void)get(AW_REG_SYSST, &sysst);
			(void)get(AW_REG_SYSCTRL, &sysctrl);
			(void)get(AW_REG_GLB_STATE, &glb);
			say("read-only probe: id=%#x sysst=%#x sysctrl=%#x glb=%#x\n", id, sysst, sysctrl, glb);
		} else {
			say("read-only probe: no ACK at 0x%02x (likely held in reset)\n", AW_ADDRESS);
		}
		return;
	}

	/* Level >= 2: release reset cleanly (low 5 ms, high 5 ms). */
	reset_pin(false);
	wait_ms(5);
	reset_pin(true);
	wait_ms(5);

	if (!get(AW_REG_ID, &id) || id != AW_CHIPID) {
		snprintf(haptic_status, sizeof(haptic_status), "bad_id=%#x expected=%#x", id, AW_CHIPID);
	say("unexpected chip id=%#x (expected %#x)\n", id, AW_CHIPID);
		give_up("AW8697 ID mismatch");
		return;
	}
	(void)get(AW_REG_SYSST, &sysst);
	(void)get(AW_REG_SYSCTRL, &sysctrl);
	(void)get(AW_REG_GLB_STATE, &glb);
	uint8_t init_int = 0;
	(void)get(AW_REG_SYSINT, &init_int);
	snprintf(haptic_status, sizeof(haptic_status), "level=%u alive id=%#x sysst=%#x int=%#x ctrl=%#x glb=%#x", level, id, sysst, init_int, sysctrl, glb);
	say("AW8697 alive: id=%#x sysst=%#x sysctrl=%#x glb=%#x\n", id, sysst, sysctrl, glb);

	if (level == 2) {
		return;
	}
	if (!configure_chip() || !load_waveforms()) {
		return;
	}
	if (level == 3) {
		say("level 3 complete: configured & RAM verified, staying standby\n");
		return;
	}
	if (level == 4) {
		(void)play_effect(effect_arg, AW_GAIN_DEFAULT, false);
		say("level 4 complete: returning AW8697 to reset\n");
		reset_pin(false);
		return;
	}
	if (level >= 5) {
		int major = cdevsw_add(-1, &hap_cdevsw);
		if (major < 0 || devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "hakios-haptic") == NULL) {
			say("failed to create /dev/hakios-haptic\n");
			return;
		}
		snprintf(haptic_status, sizeof(haptic_status), "ready taps=0 loops=0 cool=0 last_peak=0");
		say("/dev/hakios-haptic ready\n");
		uint64_t last_play_us = 0;
		while (!leaving && !broken) {
			if (pending_eff != 0) {
				unsigned eff = pending_eff;
				uint64_t now = hap_now_us();
				uint32_t pk = last_peak;
				pending_eff = 0;
				if (last_play_us != 0 && now - last_play_us < 45000ULL) {
					hap_dropped_cooldown++;
				} else {
					bool is_loop = (eff == 11);
					uint8_t gain = hap_gain_for(pk);
					last_play_us = now;
					(void)play_effect(eff, gain, is_loop);
					if (is_loop) hap_loops++; else hap_taps++;
					snprintf(haptic_status, sizeof(haptic_status),
					    "ready taps=%u loops=%u cool=%u last_peak=%u",
					    hap_taps, hap_loops, hap_dropped_cooldown, pk);
				}
			}
			wait_ms(15);
		}
		reset_pin(false);
	}
}

void
hakios_haptic_mars_stop(void)
{
	leaving = true;
	if (tlmm != 0 && released) {
		reset_pin(false);
	}
}

__startup_func
static void
haptic_mars_init(void)
{
	uint32_t val = 0;
	thread_t th;

	if (!PE_parse_boot_argn("haptic", &val, sizeof(val)) || val == 0) {
		return;
	}
	level = val;
	(void)PE_parse_boot_argn("haptic_effect", &effect_arg, sizeof(effect_arg));
	if (effect_arg == 0 || effect_arg > 11) {
		effect_arg = 1;
	}
	tlmm = ml_io_map(TLMM_PHYS, TLMM_SIZE);
	if (tlmm == 0) {
		say("cannot map TLMM\n");
		return;
	}
	if (kernel_thread_start(haptic_thread, NULL, &th) == KERN_SUCCESS) {
		thread_deallocate(th);
	}
}
STARTUP(EARLY_BOOT, STARTUP_RANK_LAST, haptic_mars_init);
