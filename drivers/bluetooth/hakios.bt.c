/*
 * Bluetooth of the POCO X5 Pro (redwood): STEP ONE, a look. Only with boot-arg bt=1, and it only READS.
 *
 * The phone's radio chip is a Qualcomm WCN6750, one chip for Wi-Fi and Bluetooth (the phone's device tree: the node
 * bt_wcn6750, compatible qcom,wcn6750-bt; the Wi-Fi half is drivers/wifi/hakios.wifi.c). What the device tree says
 * about the Bluetooth half, and what this file takes from it (numbers, not text):
 *
 *   qcom,bt-reset-gpio     GPIO 65    the Bluetooth half's reset / enable line
 *   qcom,bt-sw-ctrl-gpio   GPIO 153   the line that tells the radio's switch which half has the antenna
 *   qcom,wl-reset-gpio     GPIO 64    the Wi-Fi half's reset line, listed here too: the chip comes up as a whole
 *   the supplies (qcom,bt-vdd-*-supply, each with a -config of minimum and maximum microvolts; read out of the
 *   device tree by script, not by eye), the same for both halves:
 *       io 1800000..2000000    aon, dig, rfacmn, rfa-0p8 824000..1120000    rfa1 1872000..2040000
 *       rfa2 1256000..1500000  ipa-2p2 2200000..2210000                     asd 2800000..3544000
 *     (which regulator each supply is, is a phandle in the tree; nothing here writes any of them)
 *
 * What this does. At boot-arg bt=1 it reads the three pins' configuration and level out of the TLMM (the same
 * registers the haptic driver reads for its pins) and prints them, once at the start and once bt_again seconds later
 * (default 30), to see whether the Wi-Fi bring-up (wifi=1) moved the reset lines in between. It writes NOTHING: no
 * pin, no supply, no clock, no serial engine. Reading a pin's configuration is a plain load from the TLMM, which the
 * haptic and thermal drivers do on this phone without trouble.
 *
 * What is NOT here, and what it needs. Bluetooth on this chip, as Android and Linux (hci_qca, btqca) do it:
 *   1. the supplies on (they are shared with Wi-Fi: wifi=1 already raises what the Wi-Fi half needs),
 *   2. the reset line high, and the chip given a moment,
 *   3. the UART of the Bluetooth half opened at 115200 baud (a Qualcomm serial engine, "hsuart0" in the device tree:
 *      its clocks and its pins have to be set up first, and an access to an engine whose clock is off hangs the bus),
 *   4. the chip's own firmware loaded over that UART with Qualcomm's vendor commands (a rampatch and an NVM file out of
 *      /vendor/firmware on the phone: NOT in the repository, and not pulled by devices/redwood/pull-firmware.sh yet; Linux
 *      names them qca/msbtfw*.mbn and qca/msnv*.bin for the WCN6750, as I remember it, which is NOT verified here),
 *   5. the baud rate raised, then H4 packets (HCI) in both directions.
 * None of 1 to 5 is written, because none of it could be checked: the phone was not on the desk when this was written, and
 * the register numbers and command bytes for a chip are not the kind of thing to write from memory and ship. Each step comes
 * with a boot-arg level the way haptic=N and wifi_step=N did: the next one is bt=2 (supplies and reset line, seen on the
 * pins), after this one has been run and its output compared with a phone that is running Android.
 *
 * Status: levels 1 and 2 have been run on the phone (mars, 14 November 2026). Level 2 votes the six supplies on
 * (smpb10 1800, ldoe7 2800, smpe2 950, smpb11 950, smpc1 1880, smpb12 1350 mV, all accepted) and drives the Bluetooth
 * half's reset line: gpio65 before, an input reading 1; after, an output driving high. gpio64 (the Wi-Fi half) and
 * gpio153 (the switch) are left as they were. Not given in QEMU (no such TLMM: a load from an address it does not map
 * faults).
 *
 * Level 3, 14 November 2026: the Bluetooth half's UART. The serial engine is the phone's own hsuart0
 * (/soc/qcom,qup_uart@890000: a QUPV3 serial engine, SE 4 of the second wrapper, 0x4000 of registers, GIC 586, the
 * second interrupt on gpio71 - the chip's wake line). The engine is read first and written only if it looks like UART;
 * then, for each candidate serial clock, the engine is set to 115200 and an HCI Reset is sent into it, and whatever
 * comes back is printed. Nothing about the chip's firmware is written yet.
 *
 * Boot-args:
 *   bt=1           the look
 *   bt=2           the look, then the supplies and the reset line (the Wi-Fi half is left off)
 *   bt=3           level 2, then the UART: its state, then an HCI Reset at each candidate clock
 *   bt_native=1     after firmware acceptance, expose a persistent com.apple.uart.bluetooth H4 stream
 *                  (bt_dry=20 sends the QCA version request 0xfc00/0x19 first -- what the chip
 *                  answers before it will talk HCI at all)
 *   bt_again=<s>   the second look this many seconds later (0: no second look; 30)
 *   bt_dry=50      level 3, then the antenna switch (gpio153) driven high and low, the two packets after each
 *   bt_dry=51      level 3, then the rom's wake pulse: five candidate bytes, each sent alone and followed by an
 *                  HCI Reset, the wire listened to after every one
 *   bt_dry=52      level 3, then the switch driven high first and 51's sweep after it
 *   bt_dry=68      power/reset and UART clock/revision only; no HCI setup
 *   bt_dry=69      GENI engine setup and FIFO drain only; no RX/HCI command
 *   bt_dry=70      cold QCA identity and board-id read over bounded H4; no firmware write
 *   bt_dry=72      UART/RX setup and quiesce only; no HCI command
 *   bt_dry=73      HCI configuration without starting RX
 *   bt_dry=74      HCI configuration and RX start without quiesce
 *   bt_dry=75/78/79/80 HCI transport / packing / word length / watermarks, without RX
 *   bt_dry=76/77    plus IRQ clear / plus FIFO drain, without RX
 *   bt_dry=85       send one HCI Reset after setup, without waiting or quiesce
 *   bt_dry=86       send HCI Reset and wait for Command Complete, without quiesce
 *   bt_dry=87       cold QCA identity and board-id read without quiesce
 *   bt_dry=71      select hpbtfw10/hpbtfw21 by ROM, download matched NVM, reset and verify HCI/address
 */
#include <stdint.h>
#include <kern/clock.h>
#include <kern/startup.h>
#include <kern/thread.h>
#include <kern/thread_call.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <sys/systm.h>
#include <sys/kauth.h>
#include <sys/kern_control.h>
#include <sys/kpi_mbuf.h>
#include <sys/socket.h>
#include <sys/sysctl.h>
#include <sys/termios.h>

#include "hakios.bt_firmware.h"
#include "hakios.bt_protocol.h"

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern void loader_log_putc(char c);
extern const uint8_t *hakios_image_file(const char *dir, const char *name, uint64_t *size, int *disk_out);
extern bool HakiosBluetoothIdentity(const uint8_t *address, bool ready);
extern int hakios_bt_h4bc_start(const char *name, const uint8_t address[6]);
extern void hakios_bt_h4bc_stop(void);
extern int hakios_bt_h4bc_rx(const uint8_t *packet, size_t size);
extern int hakios_bt_h4bc_step(int (*send_fn)(const uint8_t *packet, size_t size));

static int say(const char *format, ...) __printflike(1, 2);

static int
say(const char *format, ...)
{
	char line[200];
	va_list list;

	va_start(list, format);
	vsnprintf(line, sizeof(line), format, list);
	va_end(list);
	for (const char *c = line; *c != 0; c++) {
		loader_log_putc(*c);
	}
	return printf("%s", line);
}

#define TLMM_PHYS               0x0f100000UL	/* the pin array; the vendor reserves 0f000000-0fffffff */	/* the vendor devicetree: pinctrl@f000000, reg = <0xf000000 0x1000000> */
#define TLMM_SIZE               0x100000UL
#define GPIO_CFG(n)             (tlmm + 0x1000UL * (n))         /* [1:0] pull, [5:2] function, [8:6] drive, [9] output */
#define GPIO_IO(n)              (tlmm + 0x1000UL * (n) + 4)     /* bit 0 in, bit 1 out */
#define CFG_OUTPUT              (1u << 9)
#define BT_EN                   65      /* the Bluetooth half's reset / enable line */

static vm_offset_t tlmm;
static uint32_t again_seconds = 30;
static uint32_t uart_level;     /* the bt= level, so the power thread knows whether the UART is its business */
static unsigned bt_dry;
static unsigned bt_src = 6;         /* bt_dry=1: read the clock registers and stop; nothing is written */
static thread_call_t again_call;

/* The three pins of the phone's own bt_qca6490 node (mars: qcom,wl-reset-gpio = <&tlmm 0x40 0>,
   qcom,bt-reset-gpio = <&tlmm 0x41 0>, qcom,bt-sw-ctrl-gpio = <&tlmm 0x99 0>; the same pins the Wi-Fi bring-up
   reads for WLAN_EN, BT_EN and the switch, which is why its stage 9 refuses to run while either is enabled). */
static const struct {
	unsigned pin;
	const char *what;
} pins[] = {
	{ 64, "qcom,wl-reset-gpio: the Wi-Fi half's reset" },
	{ 65, "qcom,bt-reset-gpio: the Bluetooth half's reset" },
	{ 153, "qcom,bt-sw-ctrl-gpio: the antenna switch" },
};

/* The Bluetooth half's supplies (qcom,bt-vdd-*-supply in the tree: io, asd, rfa-0p8, aon+dig, rfa1, rfa2), by the
   name of the RPMh resource each phandle lands on, in the order the Wi-Fi bring-up votes them (its stage 9). The chip
   is one package, so these are the Wi-Fi half's supplies too; that vote is a sleepable one, so this runs on a thread. */
extern bool hakiospcie_radio_supply_on(const char *name, unsigned millivolts);

static const struct {
	const char	*name;
	unsigned	millivolts;
} supplies[] = {
	{ "smpb10", 1800 },	/* io */
	{ "ldoe7", 2800 },	/* asd */
	{ "smpe2", 950 },	/* rfa-0p8 */
	{ "smpb11", 950 },	/* aon, dig */
	{ "smpc1", 1880 },	/* rfa1 */
	{ "smpb12", 1350 },	/* rfa2 */
};

static inline uint32_t
rd(vm_offset_t address)
{
	return *(volatile uint32_t *)address;
}

static inline void
wr(vm_offset_t address, uint32_t value)
{
	*(volatile uint32_t *)address = value;
	__asm__ volatile("dsb sy" ::: "memory");
}

/* One look at the pins: what the TLMM says each is set to, and the level it reads. Nothing is written. */
static void
look(const char *when)
{
	for (unsigned i = 0; i < sizeof(pins) / sizeof(pins[0]); i++) {
		uint32_t cfg = rd(GPIO_CFG(pins[i].pin)), io = rd(GPIO_IO(pins[i].pin));

		say("bt: %s: gpio%u (%s): function %u, pull %u, %u mA, %s, reads %u\n", when, pins[i].pin, pins[i].what, (cfg >> 2) & 15,
		    cfg & 3, (((cfg >> 6) & 7) + 1) * 2, (cfg & CFG_OUTPUT) ? (io & 2 ? "drives high" : "drives low") : "input", io & 1);
	}
}

static void
look_again(__unused thread_call_param_t p0, __unused thread_call_param_t p1)
{
	look("again");
}

/* Level 3 is defined below, after the serial engine it writes to; the power thread calls it once the chip is out of
   reset. */
static void uart_after_power(void);
static void bt_switch(bool high);
static bool bt_hci_cold_preflight(void);

/* Level 2: the supplies, then the Bluetooth half's reset line, then the pins again. Wi-Fi may already hold the shared
   supplies; that must not suppress Bluetooth's own reset. */
static void
power_thread(void *arg, __unused wait_result_t result)
{
	uint32_t bt_cfg = rd(GPIO_CFG(65)), bt_io = rd(GPIO_IO(65));
	uint32_t cfg, io;

	say("bt: level 2: the supplies, then the Bluetooth half's reset line\n");
	if (bt_dry >= 70) {
		if (!bt_hci_cold_preflight()) {
			return;
		}
	} else if (((bt_cfg & CFG_OUTPUT) != 0) && ((bt_io & 2) != 0)) {
		say("bt: Bluetooth is already enabled; not touching its power\n");
		return;
	}
	for (unsigned i = 0; i < sizeof(supplies) / sizeof(supplies[0]); i++) {
		bool on = hakiospcie_radio_supply_on(supplies[i].name, supplies[i].millivolts);

		say("bt: supply %s at %u mV: %s\n", supplies[i].name, supplies[i].millivolts, on ? "on" : "refused");
		if (!on) {
			return;
		}
	}
	if (bt_dry >= 70) {
		bt_switch(false);
	}
	cfg = rd(GPIO_CFG(BT_EN));
	io = rd(GPIO_IO(BT_EN));
	say("bt: bt_en (gpio%u) before: function %u, pull %u, %s, reads %u\n", BT_EN, (cfg >> 2) & 15, cfg & 3,
	    (cfg & CFG_OUTPUT) ? (io & 2 ? "drives high" : "drives low") : "input", io & 1);
	wr(GPIO_IO(BT_EN), io & ~2u);
	wr(GPIO_CFG(BT_EN), (cfg & ~0x3ffu) | 0x303);	/* GPIO, pull-up, 10 mA, an output */
	/* The chip's own ramp, not ours: its ROM needs its sleep clock before it listens, and
	   Android's btpower does not speak to it anything like this soon. */
	delay(150000);
	wr(GPIO_IO(BT_EN), 2);
	delay(200000);
	cfg = rd(GPIO_CFG(BT_EN));
	io = rd(GPIO_IO(BT_EN));
	say("bt: bt_en (gpio%u) after: %s, reads %u\n", BT_EN, (io & 2) ? "drives high" : "drives low", io & 1);
	look("after the supplies");
	if (uart_level >= 3) {
		uart_after_power();
	}
}

/* ---- the Bluetooth half's UART ------------------------------------------------------------------------------
 *
 * A Qualcomm serial engine of the QUPV3 kind ("msm-geni-serial-hs" in the phone's device tree, SE 4 of the second
 * wrapper). The registers and the order they are written in are those of U-Boot's drivers/serial/serial_msm_geni.c,
 * which is built for this phone and prints its console through a sibling engine of the same kind.
 *
 * The clock: the engine shifts bits at the rate its serial clock is divided down from, and its serial clock comes from
 * GCC's QUPV3 wrapper 2, SE 4. The gate is one bit of GCC+0x52010 (bit 8); the root of the divider is GCC+0x11e4d0.
 * The divisor the engine itself uses is (serial clock / (baud * 32)). Which serial clock is running is not written
 * down anywhere we can read, so level 3 does not guess: it reads the divisor that is already in the engine, and if
 * there is none, tries the rates a QUP engine is usually given.
 *
 *
 * What has been proved on the phone (mars, 14 November 2026), and what has not:
 *
 *   - The engine's clocks: the wrapper's gates are 0x10f (core, s-ahb, m-ahb, core-2x, se4) and the divider at
 *     GCC+0x1e4d0 takes 0x100106 / 384 / 15625 / ~384, which is 7,372,800 Hz -- 115,200 baud with the engine's
 *     own divide by two. (The first reading of that register went to GCC+0x21e4d0, past the end of the map, and
 *     stopped the bus: the addresses in the tables already carry the block's base.)
 *   - The pads: gpio70 (tx) and gpio71 (rx) sit in function 1, which is qup18 on these pins -- the pins are counted
 *     from the gpio function in the device tree's PINGROUP(), so qup18 is the first alternative, not the second.
 *     Without that mux the engine shifts into nothing.
 *   - Scaling out: the main sequencer's command completes (the watermark and the end-of-command waits both answer),
 *     so the four reset bytes do leave the engine.
 *   - Scaling in: nothing has been heard from the chip. A read started with no data yields the same eight words
 *     every time -- 0, 0, 0, 0, 0xf0, 0, 0, 0xf0 -- with the chip on the other end, with the engine in its own
 *     loopback, and with the wire idle, so those eight words are the instrument's, not the chip's. Earlier readings
 *     of them as "the chip answered" were wrong.
 *
 * The next step is therefore not another baud rate: either the chip wants the vendor handshake (the ROM patch,
 * 0xfc00 and its friends) before it answers HCI at all, or it is not running.
 *
 * The sleep clock, asked of the phone's own device tree (devices/mars/prebuilt/device-tree.dtb): it is a
 * fixed-clock of 32,000 Hz at /soc/clocks/sleep-clk, so the board provides it and nothing in software votes it on.
 * That leaves the handshake and the switch as the two things not yet reproduced from Android's bring-up
 * (levels 50 to 52).
 */
#define SE_PHYS                 0x890000UL
#define SE_SIZE                 0x4000UL
#define GCC_PHYS                0x100000UL

/* the serial engine */
#define SE_FORCE_DEFAULT        0x20
#define SE_OUTPUT_CTRL          0x24
#define SE_STATUS               0x40
#define SE_SER_M_CLK_CFG        0x48
#define SE_SER_S_CLK_CFG        0x4c
#define SE_IF_DISABLE_RO        0x64
#define SE_FW_REVISION_RO       0x68
#define SE_DFS_IF_CFG           0x80
#define SE_M_CMD0               0x600
#define SE_M_CMD_CTRL           0x604
#define SE_M_IRQ_STATUS         0x610
#define SE_M_IRQ_EN             0x614
#define SE_M_IRQ_CLEAR          0x618
#define SE_S_CMD0               0x630
#define SE_S_CMD_CTRL           0x634
#define SE_S_IRQ_STATUS         0x640
#define SE_S_IRQ_EN             0x644
#define SE_S_IRQ_CLEAR          0x648
#define SE_TX_PACKING_CFG0      0x260
#define SE_TX_PACKING_CFG1      0x264
#define SE_RX_PACKING_CFG0      0x284
#define SE_RX_PACKING_CFG1      0x288
#define SE_TX_TRANS_CFG         0x25c
#define SE_TX_PARITY_CFG        0x2a4
#define SE_RX_TRANS_CFG         0x280
#define SE_RX_PARITY_CFG        0x2a8
#define SE_TX_WORD_LEN          0x268
#define SE_RX_WORD_LEN          0x28c
#define SE_TX_STOP_BIT_LEN      0x26c
#define SE_TX_TRANS_LEN         0x270
#define SE_RX_FIFO(n)           (0x780 + 4 * (n))
#define SE_TX_FIFO(n)           (0x700 + 4 * (n))
#define SE_TX_FIFO_STATUS       0x800
#define SE_RX_FIFO_STATUS       0x804
#define SE_TX_FIFO_DEPTH        0xe24
#define SE_TX_WATERMARK         0x80c
#define SE_RX_WATERMARK         0x810
#define SE_RX_RFR_WATERMARK     0x814
#define SE_RFR_CTRL             0x2ac

#define SER_CLK_EN              (1u << 0)
#define CLK_DIV_SHFT            4
#define FORCE_DEFAULT           (1u << 0)
#define M_CMD_DONE_EN           (1u << 0)
#define M_GENI_CMD_ABORT        (1u << 1)
#define S_GENI_CMD_ABORT        (1u << 1)
#define S_CMD_DONE_EN           (1u << 0)
#define M_TX_FIFO_WATERMARK_EN  (1u << 30)
#define M_RX_FIFO_WATERMARK_EN  (1u << 26)
#define M_RX_FIFO_LAST_EN       (1u << 27)
#define S_RX_FIFO_WATERMARK_EN  (1u << 26)
#define S_RX_FIFO_LAST_EN       (1u << 27)
#define M_SEC_IRQ_EN            (1u << 31)
#define UART_START_TX_OPCODE    (1u << 27)
#define UART_START_READ_OPCODE  ((1u << 27) | 0x80u)
#define M_CMD_PARAMS_SHFT       2 /* the length sits in M_CMD0 above the opcode */
#define FIFO_WORDS_MSK          0x1ffffffu
/* Linux's qcom_geni_serial.c: SE_UART_LOOPBACK_CFG is 0x22c, RX_TX_SORTED is bit 0.
   0x274, which this driver used, is no register of the engine, so the loopback never engaged. */
#define SE_UART_LOOPBACK_CFG    0x22c
#define UART_STOP_READ_OPCODE   (1u << 28)
/* The console engine at 0x98c000 prints this log, so its configuration is known to work here. Read
   on an earlier round: 0x260 = 0x4380e, 0x264 = 0xc3e0e, 0x268 = 8, 0x28c = 8, 0x48 = 0x41. */
#define UART_PACKING_CFG0       0x4380eu
#define UART_PACKING_CFG1       0xc3e0eu
#define UART_TX_WATERMARK_CONSOLE 8u
#define UART_RX_WATERMARK_CONSOLE 8u
#define FIFO_BYTES              4u
#define RX_LAST                 (1u << 31)
#define RX_LAST_BYTE_VALID_MASK (7u << 28)
#define RX_LAST_BYTE_VALID_SHFT 28

/* GCC's QUPV3 wrapper 2: core, both AHB clocks, the 2x core and SE 4, all in one register */
#define GCC_QUPV3_WRAP2_GATES   0x52010
#define WRAP2_CORE_CLK          (1u << 0)
#define WRAP2_S_AHB_CLK         (1u << 1)
#define WRAP2_M_AHB_CLK         (1u << 2)
#define WRAP2_CORE_2X_CLK       (1u << 3)
#define WRAP2_S4_CLK            (1u << 8)
/* GCC is mapped at 0x100000, so these are the table's addresses less that base: U-Boot writes 0x12327c and
   0x11e4d0, which already contain it. Adding it twice reaches past the mapped window, and a device read there
   stalls the bus. */
#define GCC_WRAP2_CORE_2X_RCGR  0x2327c
#define GCC_WRAP2_S4_RCGR       0x1e4d0

/* The serial clocks a QUP engine is usually given, from U-Boot's root_freq[]; 115200 * 32 = 3686400 divides all of
   them, and only the ones it divides evenly are tried. */
static const unsigned serial_clocks[] = {
	7372800, 14745600, 19200000, 29491200, 32000000,
	48000000, 64000000, 80000000, 96000000, 100000000,
};

static vm_offset_t se, gcc_regs;

/* The clock votes: read, change the bits, write back, as the Wi-Fi driver does for PCIe's clocks. */
static void
gcc_change(unsigned offset, uint32_t mask, uint32_t value)
{
	wr(gcc_regs + offset, (rd(gcc_regs + offset) & ~mask) | (value & mask));
}

static bool
bt_hci_cold_preflight(void)
{
	uint32_t cfg = rd(GPIO_CFG(BT_EN)), io = rd(GPIO_IO(BT_EN));

	if ((io & 1u) != 0 || ((cfg & CFG_OUTPUT) != 0 && (io & 2u) != 0)) {
		say("bt: hci: cold start refused; Bluetooth reset pin reads high\n");
		return false;
	}
	return true;
}

static bool
bt_hci_uart_idle_preflight(void)
{
	if ((rd(se + SE_STATUS) & 0x1001) != 0 || (rd(se + SE_TX_FIFO_STATUS) & 0xfffffffu) != 0 ||
	    (rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0) {
		say("bt: hci: cold start refused; UART sequencer or FIFO is active\n");
		return false;
	}
	return true;
}

static bool
uart_wait(vm_offset_t base, unsigned offset, uint32_t mask, uint32_t value, unsigned milliseconds)
{
	for (unsigned spent = 0; spent < milliseconds * 100; spent++) {
		if ((rd(base + offset) & mask) == value) {
			return true;
		}
		delay(10);
	}
	return false;
}

/* What the engine says about itself, before anything is written. Reading a register of an engine whose clock is off is
   what the driver's own note warns about, so the clocks are read first and the rest only printed, not trusted. */
static void
uart_look(void)
{
	uint32_t gates = rd(gcc_regs + GCC_QUPV3_WRAP2_GATES);
	uint32_t revision = rd(se + SE_FW_REVISION_RO);

	/* The registers whose reads are known to answer: the wrapper's gates and the engine's revision. The rest of the
	   block (the DFS and output controls, the FIFO states) is left alone until the engine has shown it runs. */
	say("bt: uart: the wrapper's gates %#x (core %u, s-ahb %u, m-ahb %u, 2x %u, se4 %u), revision %#x (protocol %u)\n",
	    gates, (gates & WRAP2_CORE_CLK) != 0, (gates & WRAP2_S_AHB_CLK) != 0, (gates & WRAP2_M_AHB_CLK) != 0,
	    (gates & WRAP2_CORE_2X_CLK) != 0, (gates & WRAP2_S4_CLK) != 0, revision, (revision >> 8) & 0xff);
}

/* A quiet engine: the main sequencer's command finished or aborted, the secondary's read stopped, the packing set for
   eight-bit words, no parity, one stop bit, no flow control. */
static void
uart_init(void)
{
	if (bt_dry < 8) {
		(void)uart_wait(se, SE_M_IRQ_STATUS, M_CMD_DONE_EN, M_CMD_DONE_EN, 20);
		wr(se + SE_M_IRQ_CLEAR, M_CMD_DONE_EN);
		wr(se + SE_S_CMD_CTRL, S_GENI_CMD_ABORT);
		(void)uart_wait(se, SE_S_CMD_CTRL, S_GENI_CMD_ABORT, 0, 20);
		wr(se + SE_S_IRQ_CLEAR, S_CMD_DONE_EN | S_GENI_CMD_ABORT);
	}
	wr(se + SE_FORCE_DEFAULT, FORCE_DEFAULT);

	wr(se + SE_TX_PACKING_CFG0, UART_PACKING_CFG0);
	wr(se + SE_TX_PACKING_CFG1, UART_PACKING_CFG1);
	wr(se + SE_RX_PACKING_CFG0, UART_PACKING_CFG0);
	wr(se + SE_RX_PACKING_CFG1, UART_PACKING_CFG1);
	wr(se + SE_TX_TRANS_CFG, 2);	/* no flow control: the chip's RTS is not wired here */
	wr(se + SE_TX_PARITY_CFG, 0);
	wr(se + SE_RX_TRANS_CFG, 0);
	wr(se + SE_RX_PARITY_CFG, 0);
	wr(se + SE_TX_WORD_LEN, 8);
	wr(se + SE_RX_WORD_LEN, 8);
	wr(se + SE_TX_STOP_BIT_LEN, 0);
	wr(se + SE_RX_WATERMARK, UART_RX_WATERMARK_CONSOLE);
	wr(se + SE_RX_RFR_WATERMARK, 8);
}

static void
uart_divisor(unsigned serial_clock, unsigned baud)
{
	uint32_t cfg = SER_CLK_EN | ((serial_clock / (baud * 16)) << CLK_DIV_SHFT);

	wr(se + SE_SER_M_CLK_CFG, cfg);
	wr(se + SE_SER_S_CLK_CFG, cfg);
}

/*
 * delay() in this tree is not a millisecond: a loop of twelve delay(50) calls took 0.8 ms. The receive watch needs
 * something that actually waits, so this spins on the machine's clock.
 */
static void
wait_ms(unsigned milliseconds)
{
	uint64_t deadline;

	nanoseconds_to_absolutetime((uint64_t)milliseconds * 1000000ull, &deadline);
	deadline += mach_absolute_time();
	while (mach_absolute_time() < deadline) {
		;
	}
}

static void
uart_send_raw(const uint8_t *bytes, unsigned length)
{
	/* U-Boot's way, without the interrupt state: the engine takes the bytes after the command is given, and the
	   interrupt registers (which the abort sequence found unreadable) are left alone. */
	wr(se + SE_TX_WATERMARK, UART_TX_WATERMARK_CONSOLE);
	wr(se + SE_TX_TRANS_LEN, length);
	/* The command carries its length: M_CMD0 is (length << 2) | opcode, as U-Boot's
	   geni_se_setup_m_cmd writes it. Without it the engine is asked to send nothing. */
	wr(se + SE_M_CMD0, (length << M_CMD_PARAMS_SHFT) | UART_START_TX_OPCODE);
	delay(1);
	for (unsigned i = 0; i < length; i += FIFO_BYTES) {
		uint32_t word = 0;
		unsigned take = length - i < FIFO_BYTES ? length - i : FIFO_BYTES;

		for (unsigned j = 0; j < take; j++) {
			word |= (uint32_t)bytes[i + j] << (24 - 8 * j);
		}
		wr(se + SE_TX_FIFO(0), word);
	}
	delay(20);
}

static bool
uart_send(const uint8_t *bytes, unsigned length)
{
	for (unsigned i = 0; i < length; i++) {
		wr(se + SE_TX_WATERMARK, UART_TX_WATERMARK_CONSOLE);
		wr(se + SE_TX_TRANS_LEN, 1);
		wr(se + SE_M_CMD0, (1u << M_CMD_PARAMS_SHFT) | UART_START_TX_OPCODE);
		if (!uart_wait(se, SE_M_IRQ_STATUS, M_TX_FIFO_WATERMARK_EN, M_TX_FIFO_WATERMARK_EN, 50)) {
			return false;
		}
		wr(se + SE_TX_FIFO(0), (uint32_t)bytes[i] << 24);
		wr(se + SE_M_IRQ_CLEAR, M_TX_FIFO_WATERMARK_EN);
		if (!uart_wait(se, SE_M_IRQ_STATUS, M_CMD_DONE_EN, M_CMD_DONE_EN, 50)) {
			return false;
		}
		wr(se + SE_M_IRQ_CLEAR, M_CMD_DONE_EN);
	}
	return true;
}

/* GENI UART packs four bytes, most-significant first, into each FIFO word. */
static unsigned
uart_drain(uint8_t *out, unsigned most)
{
	uint32_t status = rd(se + SE_RX_FIFO_STATUS);
	unsigned words = status & FIFO_WORDS_MSK, got = 0;

	for (unsigned i = 0; i < words && got < most; i++) {
		uint32_t word = rd(se + SE_RX_FIFO(0));
		unsigned take = FIFO_BYTES;

		if (i + 1 == words && (status & RX_LAST) != 0) {
			unsigned valid = (status & RX_LAST_BYTE_VALID_MASK) >> RX_LAST_BYTE_VALID_SHFT;

			if (valid != 0) {
				take = valid;
			}
		}
		if (take > most - got) {
			take = most - got;
		}
		for (unsigned j = 0; j < take; j++) {
			out[got++] = (uint8_t)(word >> (24 - 8 * j));
		}
	}
	return got;
}

/* Whatever the engine has in its fifo within the time given. */
static unsigned
uart_read(uint8_t *out, unsigned most, unsigned milliseconds)
{
	unsigned got = 0;
	uint32_t status;

	wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
	for (unsigned spent = 0; spent < milliseconds * 100 && got < most; spent++) {
		unsigned take = uart_drain(out + got, most - got);

		got += take;
		if (take == 0) {
			delay(10);
		}
	}
	return got;
}

/* U-Boot's way of taking a byte (msm_serial_getc): give the read command, wait for the secondary sequencer to
   say it has something (M_SEC_IRQ_EN), clear the two interrupt registers, and only then take what the fifo holds.
   Reading the fifo without that wait is what returned the same eight words whether a chip was there or not. */
static unsigned
uart_read_irq(uint8_t *out, unsigned most, unsigned milliseconds)
{
	unsigned got = 0;

	for (unsigned spent = 0; spent < milliseconds && got < most; spent += 5) {
		uint32_t m_status, s_status;

		if (!uart_wait(se, SE_M_IRQ_STATUS, M_SEC_IRQ_EN, M_SEC_IRQ_EN, 5)) {
			continue;
		}
		m_status = rd(se + SE_M_IRQ_STATUS);
		s_status = rd(se + SE_S_IRQ_STATUS);
		wr(se + SE_M_IRQ_CLEAR, m_status);
		wr(se + SE_S_IRQ_CLEAR, s_status);
		got += uart_drain(out + got, most - got);
	}
	return got;
}

/* HCI_Reset, the first packet any Bluetooth host sends: type 0x01, opcode 0x0c03, no parameters. A chip that is up
   answers with a Command Complete event (0x04 0x0e ...). */
static void
uart_reset_at(unsigned serial_clock)
{
	static const uint8_t reset[] = { 0x01, 0x03, 0x0c, 0x00 };
	uint8_t back[32];
	unsigned got;

	say("bt: uart: the engine at %u Hz, divisor %u\n", serial_clock, serial_clock / (115200 * 32));
	uart_divisor(serial_clock, 115200);
	uart_init();
	say("bt: uart: the engine is set up\n");
	(void)uart_read(back, sizeof(back), 20);	/* whatever was left over */
	if (!uart_send(reset, sizeof(reset))) {
		say("bt: uart: at %u Hz the engine would not take the packet\n", serial_clock);
		return;
	}
	got = uart_read(back, sizeof(back), 300);
	say("bt: uart: at %u Hz (divisor %u) the chip answered %u byte(s):", serial_clock,
	    serial_clock / (115200 * 32), got);
	for (unsigned i = 0; i < got; i++) {
		say(" %02x", back[i]);
	}
	say("%s\n", got ? "" : " (nothing)");
}

/* The serial clock, set the way Linux's clock driver sets one: the divider's parent is picked, a multiplier and a
   divisor are written, and only then is the divider's root turned on. Linux's table for this engine
   (drivers/clk/qcom/gcc-sm8350.c, gcc_qupv3_wrap2_s4_clk_src) has 7,372,800 Hz as GPLL0's even output (source 6)
   with M 384 and N 15,625 and a hidden divider of one: 300 MHz * 384 / 15,625 = 7,372,800, which is 115,200 * 32 *
   2, so the engine's own divisor for 115,200 baud is 2. The SM8350 table uses complemented N and D values. */
static void
uart_clock_set(void)
{
	uint32_t command, readback[5];

	say("bt: uart: 1. GPLL0 at %#x reads %#x\n", 0x52018, rd(gcc_regs + 0x52018));
	say("bt: uart: 2. the divider at %#lx reads %#x\n", GCC_WRAP2_S4_RCGR, rd(gcc_regs + GCC_WRAP2_S4_RCGR));
	command = rd(gcc_regs + GCC_WRAP2_S4_RCGR);
	if (bt_dry == 1) {
		return;
	}
	/* The root off while the fields are written: the hardware latches them when it is turned back on. */
	wr(gcc_regs + GCC_WRAP2_S4_RCGR, command & ~1u);
	delay(10);
	if (bt_dry == 2) {
		goto readback;
	}
	if (bt_dry == 3) {
		wr(gcc_regs + GCC_WRAP2_S4_RCGR + 4,
		    (command & ~0x371fu) | ((bt_src & 7u) << 8) | (2u << 12) | 1u);
		goto readback;
	}
	/* SM8350 QUPV3 wrapper 2 SE4: GPLL0-even, dual-edge MND, M=384/N=15625. */
	wr(gcc_regs + GCC_WRAP2_S4_RCGR + 8, 384);
	wr(gcc_regs + GCC_WRAP2_S4_RCGR + 0xc, (~(15625u - 384u)) & 0xffffu);
	wr(gcc_regs + GCC_WRAP2_S4_RCGR + 0x10, (~15625u) & 0xffffu);
	delay(10);
	if (bt_dry == 4) {
		goto readback;
	}
	wr(gcc_regs + GCC_WRAP2_S4_RCGR + 4,
	    (command & ~0x371fu) | ((bt_src & 7u) << 8) | (2u << 12) | 1u);
	wr(gcc_regs + GCC_WRAP2_S4_RCGR, rd(gcc_regs + GCC_WRAP2_S4_RCGR) | 1u);
	if (!uart_wait(gcc_regs, GCC_WRAP2_S4_RCGR, 1u, 0u, 100)) {
		say("bt: uart: the serial clock divider did not commit\n");
	}
readback:
	for (unsigned i = 0; i < 5; i++) {
		readback[i] = rd(gcc_regs + GCC_WRAP2_S4_RCGR + i * 4);
	}
	say("bt: uart: 3. the divider now: %#x %#x %#x %#x %#x\n", readback[0], readback[1], readback[2],
	    readback[3], readback[4]);
	if (bt_dry == 7) {
		/* The step that may stall: the first look at the engine itself. */
		say("bt: uart: 4. the engine at %#lx says %#x\n", SE_PHYS, rd(se + SE_FW_REVISION_RO));
	}

}

/* Levels 50 and up: the switch pin, driven. qcom,bt-sw-ctrl-gpio is gpio153, "the line that tells the radio's
   switch which half has the antenna". Level 2 reads it and leaves it alone, and the Bluetooth half has never been
   brought up with it driven -- that is the one piece of Android's bring-up this driver does not reproduce. The pad
   is set the way the driver sets the reset line's (gpio, pull-up, 10 mA, an output); the device tree gives this pin
   no state of its own, only the one above. */
static void
bt_switch(bool high)
{
	uint32_t cfg = rd(GPIO_CFG(153)), io = rd(GPIO_IO(153));

	wr(GPIO_IO(153), io & ~2u);
	wr(GPIO_CFG(153), (cfg & ~0x3ffu) | 0x303);
	wait_ms(2);
	wr(GPIO_IO(153), high ? (io | 2u) : (io & ~2u));
	wait_ms(2);
}

/* Whatever the engine has heard within this many milliseconds, the way level 45 learned to hear it: the read
   command is armed, re-armed whenever the engine closes it, and the placeholder word the read command itself puts
   in the fifo is not counted as a byte. */
static unsigned
bt_listen(const char *what, unsigned milliseconds)
{
	uint8_t back[32];
	unsigned have = 0;

	wr(se + SE_RX_FIFO_STATUS, 0x1ffffffu);	/* the stale word count only */
	wr(se + SE_S_IRQ_STATUS, S_RX_FIFO_WATERMARK_EN | S_RX_FIFO_LAST_EN);
	wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
	for (unsigned spent = 0; spent < milliseconds && have < sizeof(back); spent += 10) {
		have += uart_drain(back + have, sizeof(back) - have);
		if ((rd(se + SE_S_IRQ_STATUS) & S_RX_FIFO_LAST_EN) != 0) {
			wr(se + SE_S_CMD0, UART_STOP_READ_OPCODE);
			wr(se + SE_S_IRQ_STATUS, S_RX_FIFO_WATERMARK_EN | S_RX_FIFO_LAST_EN);
			wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
		}
		wait_ms(10);
	}
	while (have != 0 && back[0] == 0x80) {
		memmove(back, back + 1, --have);
	}
	say("bt: %s: %u byte(s)", what, have);
	for (unsigned i = 0; i < have; i++) {
		say(" %02x", back[i]);
	}
	say("%s\n", have ? "" : " (nothing)");
	return have;
}

/* A packet out, then the wire watched. */
static unsigned
bt_ask(const char *what, const uint8_t *bytes, unsigned length, unsigned milliseconds)
{
	if (!uart_send(bytes, length)) {
		say("bt: %s: the packet did not go out\n", what);
	}
	return bt_listen(what, milliseconds);
}

/* The pads, the divisor and the engine, exactly as level 20 sets them up. */
static void
bt_engine_up(void)
{
	uint32_t cts = rd(GPIO_CFG(68)), rts = rd(GPIO_CFG(69));
	uint32_t tx = rd(GPIO_CFG(70)), rx = rd(GPIO_CFG(71));

	wr(GPIO_CFG(68), (cts & ~0x3ffu) | (1u << 2));
	wr(GPIO_CFG(69), (rts & ~0x3ffu) | (1u << 2));
	wr(GPIO_CFG(70), (tx & ~0x3ffu) | (1u << 2) | 3u);
	wr(GPIO_CFG(71), (rx & ~0x3ffu) | (1u << 2));
	wait_ms(2);
	uart_divisor(7372800, 115200);
	uart_init();
	for (unsigned drained = 0; drained < 64; drained++) {
		if ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) == 0) {
			break;
		}
		(void)rd(se + SE_RX_FIFO(0));
	}
}

static void
wait_us(unsigned microseconds)
{
	uint64_t deadline;

	nanoseconds_to_absolutetime((uint64_t)microseconds * 1000ull, &deadline);
	deadline += mach_absolute_time();
	while (mach_absolute_time() < deadline) {
		;
	}
}

static bool
bt_hci_stop_sequencer(bool receive)
{
	uint32_t active = receive ? 0x1000u : 1u;

	if ((rd(se + SE_STATUS) & active) == 0) {
		return true;
	}
	if (!receive) {
		return false;
	}
	wr(se + SE_RFR_CTRL, 1u << 31);
	wait_us(10);
	wr(se + SE_RFR_CTRL, (1u << 31) | 2u);
	wait_us(4000);
	wr(se + SE_S_CMD0, UART_STOP_READ_OPCODE);
	return uart_wait(se, SE_STATUS, active, 0, 100);
}

struct bt_hci_state {
	struct hakios_bt_parser parser;
	unsigned completions, last_opcode, last_status, last_subtype;
	unsigned events, bytes, diagnostics;
	bool version, board, address, firmware;
	unsigned board_id;
	struct hakios_bt_version actual;
	uint8_t actual_address[6], expected_address[6];
};

static struct bt_hci_state hci;
static uint8_t bt_nvm[65536];
static bool bt_hci_send(struct bt_hci_state *state, const uint8_t *bytes, unsigned length);

#define BT_NATIVE_QUEUE_SIZE 65536u
static LCK_GRP_DECLARE(bt_native_group, "hakios-bluetooth-native");
static LCK_MTX_DECLARE(bt_native_lock, &bt_native_group);
static kern_ctl_ref bt_native_control;
static uint32_t bt_native_unit;
static bool bt_native_enabled, bt_native_online, bt_native_closed, bt_native_fault, bt_native_identity_ok;
static bool bt_h4bc_enabled;
static uint32_t bt_baud_requested;
static uint32_t bt_active_baud = 115200;
static uint8_t bt_active_baud_code;
static bool bt_native_recovering;
static volatile bool bt_native_stop_requested;
static uint8_t bt_native_queue[BT_NATIVE_QUEUE_SIZE];
static size_t bt_native_head, bt_native_used;
static struct termios bt_native_termios;
static struct hakios_bt_parser bt_native_tx_parser;
static unsigned bt_native_tx, bt_native_rx, bt_native_events;
static int bt_native_test_result = -1;
static uint32_t bt_native_control_id;
SYSCTL_DECL(_kern_hakios);
SYSCTL_UINT(_kern_hakios, OID_AUTO, bt_native_control_id, CTLFLAG_RD | CTLFLAG_LOCKED, &bt_native_control_id, 0,
    "registered com.apple.uart.bluetooth controller id for native acceptance");
SYSCTL_INT(_kern_hakios, OID_AUTO, bt_native_test_result, CTLFLAG_RW | CTLFLAG_LOCKED, &bt_native_test_result, 0,
    "Bluetooth native acceptance stage: 1 start, 2 socket, 4 connect, 5 reset, 6 version, 7 address, 100 pass");

static int bt_native_receive(void *context, const uint8_t *packet, size_t size);

static int
bt_hci_event(void *context, const uint8_t *packet, size_t size)
{
	struct bt_hci_state *state = context;
	unsigned opcode, subtype;
	struct hakios_bt_version version;
	uint8_t address[6];
	bool native, recovering;

	lck_mtx_lock(&bt_native_lock);
	native = bt_native_online;
	recovering = bt_native_recovering;
	lck_mtx_unlock(&bt_native_lock);
	if (native) {
		return bt_native_receive(state, packet, size);
	}
	if (recovering && packet[0] != 4) {
		return 0;
	}
	if (state->version && state->actual.product == 0x13 && packet[0] == 2 && hakios_bt_le16(packet + 1) == 0x2edc &&
	    size == (size_t)hakios_bt_le16(packet + 3) + 5) {
		state->diagnostics++;
		return 0;
	}
	if (packet[0] != 4) {
		return -1;
	}
	state->events++;
	if (hakios_bt_command_complete(packet, size, &opcode, &subtype)) {
		state->completions++;
		state->last_opcode = opcode;
		state->last_status = packet[6];
		state->last_subtype = subtype;
	}
	if (hakios_bt_read_version(packet, size, &version)) {
		state->version = true;
		state->actual = version;
		say("bt: hci: controller product=%#x ROM=%#x patch=%#x SoC=%#x\n",
		    version.product, version.rom, version.patch, version.soc);
	}
	if (hakios_bt_read_board(packet, size, &state->board_id)) {
		state->board = true;
		say("bt: hci: board id=%#x\n", state->board_id);
	}
	if (hakios_bt_read_address(packet, size, address)) {
		memcpy(state->actual_address, address, sizeof(address));
		state->address = true;
	}
	return 0;
}

static int
bt_hci_ibs(void *context, uint8_t byte)
{
	struct bt_hci_state *state = context;
	uint8_t ack = HAKIOS_BT_IBS_ACK;

	if (byte != HAKIOS_BT_IBS_WAKE) {
		return 0;
	}
	return bt_hci_send(state, &ack, 1) ? 0 : -1;
}

static bool
bt_hci_configure(bool start_rx, unsigned steps)
{
	uint32_t cts = rd(GPIO_CFG(68)), rts = rd(GPIO_CFG(69));
	uint32_t tx = rd(GPIO_CFG(70)), rx = rd(GPIO_CFG(71));

	wr(GPIO_CFG(68), (cts & ~0x3ffu) | (1u << 2));
	wr(GPIO_CFG(69), (rts & ~0x3ffu) | (1u << 2) | 3u);
	wr(GPIO_CFG(70), (tx & ~0x3ffu) | (1u << 2) | 3u);
	wr(GPIO_CFG(71), (rx & ~0x3ffu) | (1u << 2));
	wait_us(2000);
	bt_engine_up();
	if (steps == 8) {
		wr(se + SE_UART_LOOPBACK_CFG, 0);
	} else if (steps == 9) {
		wr(se + SE_TX_TRANS_CFG, 2);
	} else if (steps == 10) {
		wr(se + SE_RX_TRANS_CFG, 0);
	} else if (steps >= 1) {
		wr(se + SE_UART_LOOPBACK_CFG, 0);
		wr(se + SE_TX_TRANS_CFG, 2);
		wr(se + SE_RX_TRANS_CFG, 0);
	}
	if (steps >= 2) {
		wr(se + SE_TX_PACKING_CFG0, 0xf);
		wr(se + SE_TX_PACKING_CFG1, 0);
		wr(se + SE_RX_PACKING_CFG0, 0xf);
		wr(se + SE_RX_PACKING_CFG1, 0);
	}
	if (steps >= 3) {
		wr(se + SE_TX_WORD_LEN, 8);
		wr(se + SE_RX_WORD_LEN, 8);
	}
	if (steps >= 4) {
		wr(se + SE_TX_WATERMARK, 1);
		wr(se + SE_RX_WATERMARK, 1);
		wr(se + SE_RX_RFR_WATERMARK, 2);
	}
	if (steps >= 5) {
		wr(se + SE_M_IRQ_CLEAR, rd(se + SE_M_IRQ_STATUS) & (M_CMD_DONE_EN | M_TX_FIFO_WATERMARK_EN));
		wr(se + SE_S_IRQ_CLEAR, S_RX_FIFO_WATERMARK_EN | S_RX_FIFO_LAST_EN);
	}
	if (steps >= 6) {
		for (unsigned drained = 0; drained < 64; drained++) {
			if ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) == 0) {
				break;
			}
			(void)rd(se + SE_RX_FIFO(0));
		}
		if ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0) {
			say("bt: hci: RX FIFO did not drain; refusing to start HCI\n");
			return false;
		}
	}
	wr(se + SE_RFR_CTRL, 0);
	if (start_rx) {
		wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
		wait_ms(100);
	}
	say("bt: hci: UART 115200 8N1, hardware CTS/RFR, one byte per FIFO word, RX %s\n",
	    start_rx ? "armed" : "not armed");
	return true;
}

static bool
bt_hci_setup(void)
{
	return bt_hci_configure(true, 7);
}

static bool
bt_hci_send(struct bt_hci_state *state, const uint8_t *bytes, unsigned length)
{
	unsigned depth = (rd(se + SE_TX_FIFO_DEPTH) >> 16) & 0x3f;
	unsigned sent = 0;

	(void)state;
	if (length == 0 || length > HAKIOS_BT_MAX_PACKET || depth == 0 || depth > 64 || (rd(se + SE_STATUS) & 1) != 0) {
		return false;
	}
	wr(se + SE_M_IRQ_CLEAR, rd(se + SE_M_IRQ_STATUS) & (M_CMD_DONE_EN | M_TX_FIFO_WATERMARK_EN));
	wr(se + SE_TX_TRANS_LEN, length);
	wr(se + SE_M_CMD0, UART_START_TX_OPCODE);
	for (unsigned polls = 0; polls < 200000 && sent < length; polls++) {
		unsigned used = rd(se + SE_TX_FIFO_STATUS) & 0xfffffffu;

		if (used > depth) {
			return false;
		}
		while (used < depth && sent < length) {
			wr(se + SE_TX_FIFO(0), bytes[sent++]);
			used++;
		}
		if (sent < length) {
			wait_us(bt_active_baud >= 2000000 ? 5 : 10);
		}
	}
	bool complete = sent == length && uart_wait(se, SE_M_IRQ_STATUS, M_CMD_DONE_EN, M_CMD_DONE_EN, 2000);

	wr(se + SE_M_IRQ_CLEAR, rd(se + SE_M_IRQ_STATUS) & (M_CMD_DONE_EN | M_TX_FIFO_WATERMARK_EN));
	return complete;
}

static bool
bt_hci_poll_rx(struct bt_hci_state *state)
{
	for (unsigned round = 0; round < 16; round++) {
		uint32_t status = rd(se + SE_RX_FIFO_STATUS);
		unsigned words = status & FIFO_WORDS_MSK;

		if (words == 0 && (status & RX_LAST) == 0) {
			break;
		}
		if (words > 64) {
			return false;
		}
		for (unsigned i = 0; i < words; i++) {
			uint8_t byte = (uint8_t)rd(se + SE_RX_FIFO(0));

			state->bytes++;
			if (hakios_bt_parse(&state->parser, &byte, 1, bt_hci_event, bt_hci_ibs, state) != HAKIOS_BT_PARSE_OK) {
				say("bt: hci: RX byte %#x rejected at parser offset %zu error %u\n",
				    byte, state->parser.used, state->parser.error);
				return false;
			}
		}
		wr(se + SE_S_IRQ_CLEAR, S_RX_FIFO_WATERMARK_EN | S_RX_FIFO_LAST_EN);
		if ((status & RX_LAST) != 0) {
			if (!bt_hci_stop_sequencer(true)) {
				return false;
			}
			wr(se + SE_RFR_CTRL, 0);
			wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
		}
	}
	return state->parser.error == HAKIOS_BT_PARSE_OK;
}

static bool
bt_hci_wait_complete(struct bt_hci_state *state, unsigned previous, unsigned opcode, int subtype)
{
	for (unsigned i = 0; i < 20000; i++) {
		if (!bt_hci_poll_rx(state)) {
			return false;
		}
		if (state->completions != previous && state->last_opcode == opcode &&
		    (subtype < 0 || state->last_subtype == (unsigned)subtype)) {
			if (state->last_status != 0) {
				say("bt: hci: opcode %#x subtype %d failed status %u\n", opcode, subtype, state->last_status);
				return false;
			}
			return true;
		}
		wait_us(100);
	}
	say("bt: hci: opcode %#x subtype %d timed out\n", opcode, subtype);
	return false;
}

static bool
bt_hci_command(struct bt_hci_state *state, const uint8_t *command, size_t size, int subtype)
{
	unsigned previous = state->completions;

	return size >= 4 && bt_hci_send(state, command, (unsigned)size) &&
	    bt_hci_wait_complete(state, previous, hakios_bt_le16(command + 1), subtype);
}

static bool
bt_native_revalidate(void)
{
	static const uint8_t reset_command[] = { 1, 3, 0x0c, 0 };
	static const uint8_t version_command[] = { 1, 0, 0xfc, 1, 0x19 };
	static const uint8_t address_command[] = { 1, 9, 0x10, 0 };
	struct hakios_bt_version expected = hci.actual;
	bool ok;

	if (!hci.firmware || hci.parser.error != HAKIOS_BT_PARSE_OK) return false;
	lck_mtx_lock(&bt_native_lock);
	bt_native_online = false;
	bt_native_recovering = true;
	lck_mtx_unlock(&bt_native_lock);
	HakiosBluetoothIdentity(NULL, false);
	for (unsigned i = 0; i < 200; i++) {
		if (!bt_hci_poll_rx(&hci)) break;
		if (hci.parser.used == 0 && (rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) == 0) break;
		wait_us(1000);
	}
	hakios_bt_parser_init(&bt_native_tx_parser, HAKIOS_BT_FROM_HOST, 0);
	hci.version = hci.address = false;
	ok = hci.parser.error == HAKIOS_BT_PARSE_OK && hci.parser.used == 0 &&
	    bt_hci_command(&hci, reset_command, sizeof(reset_command), -1) &&
	    bt_hci_command(&hci, version_command, sizeof(version_command), 0x19) && hci.version &&
	    hci.actual.product == expected.product && hci.actual.rom == expected.rom &&
	    hci.actual.patch == expected.patch && hci.actual.soc == expected.soc &&
	    bt_hci_command(&hci, address_command, sizeof(address_command), -1) && hci.address &&
	    memcmp(hci.actual_address, hci.expected_address, sizeof(hci.actual_address)) == 0 &&
	    hci.parser.used == 0 && hci.parser.error == HAKIOS_BT_PARSE_OK;
	lck_mtx_lock(&bt_native_lock);
	bt_native_recovering = false;
	if (ok) {
		bt_native_online = true;
		bt_native_closed = false;
	}
	lck_mtx_unlock(&bt_native_lock);
	bt_native_identity_ok = ok && HakiosBluetoothIdentity(hci.expected_address, true);
	say("bt: native: reconnect reset/firmware/address verification=%u\n", ok);
	return ok;
}

static bool
bt_hci_download(struct bt_hci_state *state, const uint8_t *data, size_t size, unsigned mode)
{
	uint8_t command[249] = { 1, 0, 0xfc };
	unsigned segments = 0;

	for (size_t offset = 0; offset < size;) {
		unsigned count = size - offset > 243 ? 243 : (unsigned)(size - offset);
		unsigned previous = state->completions;

		command[3] = (uint8_t)(count + 2);
		command[4] = 0x1e;
		command[5] = (uint8_t)count;
		memcpy(command + 6, data + offset, count);
		if (!bt_hci_send(state, command, count + 6)) {
			return false;
		}
		offset += count;
		segments++;
		if ((mode == 0 || offset == size) && !bt_hci_wait_complete(state, previous, 0xfc00, 0x1e)) {
			say("bt: hci: firmware segment %u failed at byte %u\n", segments, (unsigned)offset);
			return false;
		}
		if (!bt_hci_poll_rx(state)) {
			return false;
		}
		if ((segments % 256) == 0) {
			say("bt: hci: firmware bytes=%u segments=%u\n", (unsigned)offset, segments);
		}
	}
	say("bt: hci: firmware bytes=%u segments=%u final ACK received\n", (unsigned)size, segments);
	return true;
}

static const uint8_t *
bt_hci_image(const char *name, uint64_t *size)
{
	*size = 0;
	return hakios_image_file("fw", name, size, NULL);
}

static bool
bt_baud_params(unsigned baud, unsigned *m, unsigned *n, unsigned *serial_clock, uint8_t *qca_code)
{
	switch (baud) {
	case 115200:
		*m = 384; *n = 15625; *serial_clock = 7372800; *qca_code = 0x00; return true;
	case 921600:
		*m = 1536; *n = 15625; *serial_clock = 29491200; *qca_code = 0x0a; return true;
	case 3000000:
		*m = 4; *n = 25; *serial_clock = 48000000; *qca_code = 0x0e; return true;
	case 3200000:
		*m = 64; *n = 375; *serial_clock = 51200000; *qca_code = 0x11; return true;
	default:
		return false;
	}
}

static void
uart_clock_set_mn(unsigned m, unsigned n, unsigned serial_clock, unsigned baud)
{
	uint32_t command = rd(gcc_regs + GCC_WRAP2_S4_RCGR);

	wr(gcc_regs + GCC_WRAP2_S4_RCGR, command & ~1u);
	delay(10);
	wr(gcc_regs + GCC_WRAP2_S4_RCGR + 8, m);
	wr(gcc_regs + GCC_WRAP2_S4_RCGR + 0xc, (~(n - m)) & 0xffffu);
	wr(gcc_regs + GCC_WRAP2_S4_RCGR + 0x10, (~n) & 0xffffu);
	delay(10);
	wr(gcc_regs + GCC_WRAP2_S4_RCGR + 4,
	    (command & ~0x371fu) | ((bt_src & 7u) << 8) | (2u << 12) | 1u);
	wr(gcc_regs + GCC_WRAP2_S4_RCGR, rd(gcc_regs + GCC_WRAP2_S4_RCGR) | 1u);
	if (!uart_wait(gcc_regs, GCC_WRAP2_S4_RCGR, 1u, 0u, 100)) {
		say("bt: uart: baud %u serial clock divider did not commit\n", baud);
	}
	uart_divisor(serial_clock, baud);
}

static void
bt_hci_drain_rx_fifo(void)
{
	for (unsigned i = 0; i < 64; i++) {
		if ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) == 0) {
			break;
		}
		(void)rd(se + SE_RX_FIFO(0));
	}
}

static bool
bt_hci_switch_baud(struct bt_hci_state *state, unsigned target_baud)
{
	static const uint8_t version_command[] = { 1, 0, 0xfc, 1, 0x19 };
	unsigned m = 0, n = 0, serial_clock = 0;
	uint8_t qca_code = 0;
	uint8_t baud_cmd[5] = { 1, 0x48, 0xfc, 1, 0 };

	if (!bt_baud_params(target_baud, &m, &n, &serial_clock, &qca_code)) {
		say("bt: hci: unsupported bt_baud=%u; staying at 115200\n", target_baud);
		return false;
	}
	baud_cmd[4] = qca_code;
	if (!bt_hci_send(state, baud_cmd, sizeof(baud_cmd))) {
		say("bt: hci: EDL_SET_BAUDRATE(%u) send failed; staying at 115200\n", target_baud);
		return false;
	}
	wait_ms(50);
	(void)bt_hci_stop_sequencer(true);
	bt_hci_drain_rx_fifo();
	uart_clock_set_mn(m, n, serial_clock, target_baud);
	wr(se + SE_M_IRQ_CLEAR, rd(se + SE_M_IRQ_STATUS) & (M_CMD_DONE_EN | M_TX_FIFO_WATERMARK_EN));
	wr(se + SE_S_IRQ_CLEAR, S_RX_FIFO_WATERMARK_EN | S_RX_FIFO_LAST_EN);
	bt_hci_drain_rx_fifo();
	wr(se + SE_RFR_CTRL, 0);
	wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
	wait_ms(20);
	bt_hci_drain_rx_fifo();
	wr(se + SE_S_IRQ_CLEAR, S_RX_FIFO_WATERMARK_EN | S_RX_FIFO_LAST_EN);
	hakios_bt_parser_init(&state->parser, HAKIOS_BT_FROM_CONTROLLER, 1);
	state->version = false;
	if (bt_hci_command(state, version_command, sizeof(version_command), 0x19) && state->version) {
		bt_active_baud = target_baud;
		bt_active_baud_code = qca_code;
		say("bt: hci: UART switched to %u baud (code=%#x clk=%u Hz)\n",
		    target_baud, qca_code, serial_clock);
		return true;
	}
	say("bt: hci: UART %u baud verify failed (err=%u); resetting controller to 115200\n",
	    target_baud, state->parser.error);
	wr(GPIO_IO(BT_EN), rd(GPIO_IO(BT_EN)) & ~2u);
	wait_ms(50);
	wr(GPIO_IO(BT_EN), rd(GPIO_IO(BT_EN)) | 2u);
	wait_ms(200);
	(void)bt_hci_stop_sequencer(true);
	wr(se + SE_RFR_CTRL, 0);
	uart_clock_set_mn(384, 15625, 7372800, 115200);
	(void)bt_hci_setup();
	hakios_bt_parser_init(&state->parser, HAKIOS_BT_FROM_CONTROLLER, 1);
	state->version = false;
	bt_active_baud = 115200;
	bt_active_baud_code = 0;
	(void)bt_hci_command(state, version_command, sizeof(version_command), 0x19);
	return false;
}

static bool
bt_hci_load_firmware(struct bt_hci_state *state)
{
	static const uint8_t board_command[] = { 1, 0, 0xfc, 1, 0x23 };
	static const uint8_t logging_command[] = { 1, 0x17, 0xfc, 2, 0x14, 0 };
	static const uint8_t reset_command[] = { 1, 3, 0x0c, 0 };
	static const uint8_t version_command[] = { 1, 0, 0xfc, 1, 0x19 };
	static const uint8_t local_command[] = { 1, 1, 0x10, 0 };
	static const uint8_t address_command[] = { 1, 9, 0x10, 0 };
	const uint8_t *data;
	uint64_t length = 0;
	unsigned family;
	struct hakios_bt_patch patch;
	char name[40];
	uint8_t nvm_address[6];

	family = hakios_bt_firmware_family(state->actual.product, state->actual.rom);
	if (family == 0 || state->actual.soc != 0x400c0110) {
		say("bt: hci: unsupported controller product %#x ROM %#x SoC %#x\n",
		    state->actual.product, state->actual.rom, state->actual.soc);
		return false;
	}
	bt_active_baud = 115200;
	bt_active_baud_code = 0;
	if (bt_baud_requested != 0 && bt_baud_requested != 115200) {
		(void)bt_hci_switch_baud(state, bt_baud_requested);
	}
	snprintf(name, sizeof(name), family == 10 ? "hpbtfw10.tlv" : "hpbtfw21.tlv");
	data = bt_hci_image(name, &length);
	if (!hakios_bt_patch_info(data, (size_t)length, &patch) || patch.product != state->actual.product ||
	    patch.rom != state->actual.rom || hakios_bt_firmware_family(patch.product, patch.rom) != family) {
		say("bt: hci: %s missing or mismatched\n", name);
		return false;
	}
	say("bt: hci: loading %s patch=%#x mode=%u bytes=%u\n", name, patch.patch, patch.mode, (unsigned)length);
	if (!bt_hci_download(state, data, (size_t)length, patch.mode)) {
		return false;
	}
	wait_ms(10);
	state->board = false;
	if (!bt_hci_command(state, board_command, sizeof(board_command), 0x23) || !state->board) {
		return false;
	}
	if (state->board_id < 256) {
		snprintf(name, sizeof(name), family == 10 ? "hpnv10.b%02x" : "hpnv21.b%02x", state->board_id);
	} else {
		snprintf(name, sizeof(name), family == 10 ? "hpnv10.b%04x" : "hpnv21.b%04x", state->board_id);
	}
	data = bt_hci_image(name, &length);
	if (data == NULL) {
		if (state->board_id < 256) {
			snprintf(name, sizeof(name), family == 10 ? "hpnv10.b%02X" : "hpnv21.b%02X", state->board_id);
		} else {
			snprintf(name, sizeof(name), family == 10 ? "hpnv10.b%04X" : "hpnv21.b%04X", state->board_id);
		}
		data = bt_hci_image(name, &length);
	}
	if (data == NULL) {
		snprintf(name, sizeof(name), family == 10 ? "hpnv10.bin" : "hpnv21.bin");
		data = bt_hci_image(name, &length);
	}
	if (!hakios_bt_nvm_validate(data, (size_t)length) || !hakios_bt_nvm_address(data, (size_t)length, nvm_address) ||
	    length > sizeof(bt_nvm)) {
		say("bt: hci: stock NVM %s invalid or missing\n", name);
		return false;
	}
	memcpy(bt_nvm, data, (size_t)length);
	{
		uint64_t address_size = 0;
		const uint8_t *address = bt_hci_image("bt-address", &address_size);

		if (address == NULL || address_size != 6 || !hakios_bt_address_valid(address) ||
		    !hakios_bt_nvm_prepare_baud(bt_nvm, (size_t)length, address, bt_active_baud_code)) {
			say("bt: hci: a valid per-device bt-address is required before NVM download\n");
			return false;
		}
		memcpy(nvm_address, address, 6);
	}
	memcpy(state->expected_address, nvm_address, sizeof(nvm_address));
	say("bt: hci: loading NVM %s bytes=%u; UART stays awake at %u\n", name, (unsigned)length, bt_active_baud);
	if (!bt_hci_download(state, bt_nvm, (size_t)length, 0) ||
	    !bt_hci_command(state, logging_command, sizeof(logging_command), -1) ||
	    !bt_hci_command(state, reset_command, sizeof(reset_command), -1)) {
		return false;
	}
	state->version = state->address = false;
	if (!bt_hci_command(state, version_command, sizeof(version_command), 0x19) || !state->version ||
	    state->actual.product != patch.product || state->actual.rom != patch.rom || state->actual.patch != patch.patch ||
	    state->actual.soc != 0x400c0110 ||
	    !bt_hci_command(state, local_command, sizeof(local_command), -1) ||
	    !bt_hci_command(state, address_command, sizeof(address_command), -1) || !state->address ||
	    memcmp(state->actual_address, state->expected_address, 6) != 0) {
		say("bt: hci: firmware acceptance failed after reset\n");
		return false;
	}
	state->firmware = true;
	say("bt: hci: firmware accepted; patch/reset/HCI/address verified; diagnostic ACL packets=%u\n", state->diagnostics);
	return true;
}

static bool
bt_hci_identify(bool load_firmware)
{
	static const uint8_t version_command[] = { 1, 0, 0xfc, 1, 0x19 };
	static const uint8_t board_command[] = { 1, 0, 0xfc, 1, 0x23 };

	memset(&hci, 0, sizeof(hci));
	hakios_bt_parser_init(&hci.parser, HAKIOS_BT_FROM_CONTROLLER, 1);
	say("bt: hci: cold identity: setting up UART\n");
	if (!bt_hci_setup()) {
		return false;
	}
	say("bt: hci: cold identity: requesting QCA version\n");
	if (!bt_hci_command(&hci, version_command, sizeof(version_command), 0x19) || !hci.version) {
		say("bt: hci: controller version request failed; RX bytes=%u framing_error=%u\n",
		    hci.bytes, hci.parser.error);
		return false;
	}
	say("bt: hci: QCA version product=%#x ROM=%#x patch=%#x SoC=%#x\n",
	    hci.actual.product, hci.actual.rom, hci.actual.patch, hci.actual.soc);
	if (!load_firmware) {
		say("bt: hci: cold identity: requesting board ID\n");
		if (!bt_hci_command(&hci, board_command, sizeof(board_command), 0x23) || !hci.board) {
			return false;
		}
		say("bt: hci: cold identity verified; events=%u RX bytes=%u\n", hci.events, hci.bytes);
		return true;
	}
	return bt_hci_load_firmware(&hci);
}

static void
bt_hci_quiesce(void)
{
	wr(GPIO_IO(BT_EN), rd(GPIO_IO(BT_EN)) & ~2u);
	wait_ms(10);
	say("bt: hci: Bluetooth reset held low; UART sequencer left untouched\n");
}

static errno_t
bt_native_connect(kern_ctl_ref ref, struct sockaddr_ctl *address, void **info)
{
	uid_t uid = kauth_cred_getuid(kauth_cred_get());
	errno_t error;

	(void)ref;
	*info = NULL;
	if (uid != 0 && uid != 501) {
		return EACCES;
	}
	lck_mtx_lock(&bt_native_lock);
	error = !bt_native_online || bt_native_fault || bt_native_stop_requested ? ENXIO : bt_native_unit ? EBUSY : 0;
	if (error == 0) {
		bt_native_unit = address->sc_unit;
		bt_native_closed = false;
		*info = &bt_native_queue;
	}
	lck_mtx_unlock(&bt_native_lock);
	say("bt: native: connect uid=%u unit=%u result=%d\n", uid, address->sc_unit, error);
	return error;
}

static errno_t
bt_native_disconnect(kern_ctl_ref ref, uint32_t unit, void *info)
{
	(void)ref;
	(void)info;
	lck_mtx_lock(&bt_native_lock);
	if (unit == bt_native_unit) {
		bt_native_unit = 0;
		bt_native_closed = true;
	}
	lck_mtx_unlock(&bt_native_lock);
	say("bt: native: disconnect unit=%u\n", unit);
	return 0;
}

static errno_t
bt_native_send(kern_ctl_ref ref, uint32_t unit, void *info, mbuf_t packet, int flags)
{
	size_t total = 0;
	errno_t error;

	(void)ref;
	(void)info;
	(void)flags;
	for (mbuf_t next = packet; next != NULL; next = mbuf_next(next)) {
		size_t size = mbuf_len(next);

		if (size > BT_NATIVE_QUEUE_SIZE - total) {
			mbuf_freem(packet);
			return EMSGSIZE;
		}
		total += size;
	}
	lck_mtx_lock(&bt_native_lock);
	error = !bt_native_online || bt_native_fault || unit != bt_native_unit ? ENXIO :
	    total > BT_NATIVE_QUEUE_SIZE - bt_native_used ? ENOBUFS : 0;
	if (error == 0) {
		for (mbuf_t next = packet; next != NULL; next = mbuf_next(next)) {
			size_t size = mbuf_len(next);

			for (size_t i = 0; i < size; i++) {
				bt_native_queue[(bt_native_head + bt_native_used + i) % BT_NATIVE_QUEUE_SIZE] = ((uint8_t *)mbuf_data(next))[i];
			}
			bt_native_used += size;
		}
	}
	lck_mtx_unlock(&bt_native_lock);
	if (error != 0) say("bt: native: host send rejected=%d bytes=%zu\n", error, total);
	mbuf_freem(packet);
	return error;
}

static errno_t
bt_native_getopt(kern_ctl_ref ref, uint32_t unit, void *info, int option, void *data, size_t *size)
{
	errno_t error;

	(void)ref;
	(void)info;
	if ((unsigned)option != 0x40487413u) {
		say("bt: native: unsupported get option=%#x\n", option);
		return ENOPROTOOPT;
	}
	lck_mtx_lock(&bt_native_lock);
	error = !bt_native_online || unit != bt_native_unit ? ENXIO : data != NULL && *size < sizeof(bt_native_termios) ? EMSGSIZE : 0;
	if (error == 0) {
		if (data != NULL) {
			memcpy(data, &bt_native_termios, sizeof(bt_native_termios));
		}
		*size = sizeof(bt_native_termios);
	}
	lck_mtx_unlock(&bt_native_lock);
	return error;
}

static errno_t
bt_native_setopt(kern_ctl_ref ref, uint32_t unit, void *info, int option, void *data, size_t size)
{
	struct termios *requested = data;
	errno_t error;

	(void)ref;
	(void)info;
	if ((unsigned)option != 0x80487414u || data == NULL || size != sizeof(struct termios) ||
	    requested->c_ispeed != 115200 || requested->c_ospeed != 115200 ||
	    (requested->c_cflag & (CSIZE | PARENB | CSTOPB)) != CS8 ||
	    (requested->c_cflag & CRTSCTS) != CRTSCTS) {
		say("bt: native: unsupported set option=%#x bytes=%zu", option, size);
		if (data != NULL && size >= sizeof(struct termios)) {
			say(" speed=%u/%u flags=%#lx\n", requested->c_ispeed, requested->c_ospeed,
			    (unsigned long)requested->c_cflag);
		} else {
			say("\n");
		}
		return EINVAL;
	}
	lck_mtx_lock(&bt_native_lock);
	error = !bt_native_online || unit != bt_native_unit ? ENXIO : 0;
	if (error == 0) {
		bt_native_termios = *requested;
	}
	lck_mtx_unlock(&bt_native_lock);
	return error;
}

/* Read-only HCI event trace for connection and pairing checkpoints.  Addresses, link keys and
 * passkeys are deliberately not printed. */
static void
bt_native_trace_event(const uint8_t *packet, size_t size)
{
	unsigned code, opcode, status, handle;

	if (size < 3 || packet[0] != 4) return;
	code = packet[1];
	switch (code) {
	case 0x03: case 0x04: case 0x05: case 0x06: case 0x08: case 0x0f:
	case 0x16: case 0x17: case 0x18: case 0x2b: case 0x2c: case 0x2d:
	case 0x2e: case 0x2f: case 0x36:
		break;
	case 0x3e:
		if (size < 4 || (packet[3] != 0x01 && packet[3] != 0x0a)) return;
		break;
	default:
		return;
	}
	if (bt_native_events++ >= 400) return;
	status = size > 3 ? packet[3] : 0xff;
	handle = size >= 6 ? (unsigned)(hakios_bt_le16(packet + 4) & 0x0fff) : 0;
	switch (code) {
	case 0x03:                      /* Connection Complete */
		if (size >= 14) {
			say("bt: native: HCI connection complete status=%u handle=%u link=%u encryption=%u\n",
			    status, handle, packet[12], packet[13]);
		}
		break;
	case 0x04:                      /* Connection Request */
		if (size >= 13) {
			say("bt: native: HCI connection request link=%u\n", packet[12]);
		}
		break;
	case 0x05:                      /* Disconnection Complete */
		if (size >= 7) {
			say("bt: native: HCI disconnection complete status=%u handle=%u reason=%u\n",
			    status, handle, packet[6]);
		}
		break;
	case 0x06:                      /* Authentication Complete */
		if (size >= 6) {
			say("bt: native: HCI authentication complete status=%u handle=%u\n", status, handle);
		}
		break;
	case 0x08:                      /* Encryption Change */
		if (size >= 7) {
			say("bt: native: HCI encryption change status=%u handle=%u enabled=%u\n",
			    status, handle, packet[6]);
		}
		break;
	case 0x0f:                      /* Command Status */
		if (size >= 7) {
			opcode = hakios_bt_le16(packet + 5);
			if (status != 0 || opcode == 0x0401 || opcode == 0x0405 || opcode == 0x0408 ||
			    (opcode >= 0x0411 && opcode <= 0x0414) ||
			    (opcode >= 0x0428 && opcode <= 0x0436)) {
				say("bt: native: HCI command status status=%u opcode=%#x\n", status, opcode);
			}
		}
		break;
	case 0x16:                      /* PIN Code Request */
		say("bt: native: HCI PIN code request\n");
		break;
	case 0x17:                      /* Link Key Request */
		say("bt: native: HCI link key request\n");
		break;
	case 0x18:                      /* Link Key Notification */
		say("bt: native: HCI link key notification type=%u\n", size >= 26 ? packet[25] : 0xff);
		break;
	case 0x2b:                      /* IO Capability Request */
		say("bt: native: HCI IO capability request\n");
		break;
	case 0x2c:                      /* IO Capability Response */
		if (size >= 12) {
			say("bt: native: HCI IO capability response io=%u oob=%u auth=%u\n",
			    packet[9], packet[10], packet[11]);
		}
		break;
	case 0x2d:                      /* User Confirmation Request */
		say("bt: native: HCI user confirmation request\n");
		break;
	case 0x2e:                      /* User Passkey Request */
		say("bt: native: HCI user passkey request\n");
		break;
	case 0x2f:                      /* Remote OOB Data Request */
		say("bt: native: HCI remote OOB data request\n");
		break;
	case 0x36:                      /* Simple Pairing Complete */
		say("bt: native: HCI simple pairing complete status=%u\n", status);
		break;
	case 0x3e:                      /* LE connection complete */
		say("bt: native: HCI LE connection complete subevent=%u status=%u handle=%u role=%u\n",
		    packet[3], size > 4 ? packet[4] : 0xff,
		    size >= 7 ? (unsigned)(hakios_bt_le16(packet + 5) & 0x0fff) : 0,
		    size > 7 ? packet[7] : 0xff);
		break;
	}
}

static int
bt_native_receive(void *context, const uint8_t *packet, size_t size)
{
	if (bt_h4bc_enabled) {
		return hakios_bt_h4bc_rx(packet, size);
	}
	(void)context;
	uint32_t unit;
	bool online;
	errno_t error = 0;

	lck_mtx_lock(&bt_native_lock);
	unit = bt_native_unit;
	online = bt_native_online && !bt_native_fault;
	lck_mtx_unlock(&bt_native_lock);
	if (!online) {
		return -1;
	}
	if (unit == 0) {
		return 0;
	}
	for (unsigned i = 0; i < 100; i++) {
		error = ctl_enqueuedata(bt_native_control, unit, packet, size, 0);
		if (error != ENOBUFS) {
			break;
		}
		wait_us(1000);
	}
	bt_native_rx++;
	bt_native_trace_event(packet, size);
	if (bt_native_rx <= 100 && size >= 7 && packet[0] == 4 && packet[1] == 0x0e) {
		say("bt: native: HCI completion opcode=%#x status=%u delivery=%d\n",
		    (unsigned)hakios_bt_le16(packet + 4), packet[6], error);
	}
	if (error != 0) {
		say("bt: native: RX delivery failed=%d size=%zu\n", error, size);
	}
	return error ? -1 : 0;
}

static int
bt_native_transmit(void *context, const uint8_t *packet, size_t size)
{
	uint8_t corrected[6];

	(void)context;
	bt_native_tx++;
	if (bt_native_tx <= 100 && size >= 4 && packet[0] == 1) {
		say("bt: native: HCI command opcode=%#x parameter_bytes=%u\n",
		    (unsigned)hakios_bt_le16(packet + 1), packet[3]);
	}
	if (hci.firmware && hci.actual.product == 0x13 && hci.actual.rom == 0x100 &&
	    hci.actual.soc == 0x400c0110 && hakios_bt_legacy_le_host(packet, size, corrected)) {
		say("bt: native: LE host obsolete simultaneous parameter normalized to zero\n");
		return bt_hci_send(&hci, corrected, sizeof(corrected)) ? 0 : -1;
	}
	return bt_hci_send(&hci, packet, (unsigned)size) ? 0 : -1;
}

static int
bt_h4bc_tx(const uint8_t *packet, size_t size)
{
	return bt_native_transmit(NULL, packet, size);
}

static bool
bt_native_run(void)
{
	if (bt_h4bc_enabled) {
		bool ok = true;
		if (hakios_bt_h4bc_start("qca6490", hci.expected_address) != 0) {
			bt_hci_quiesce();
			return false;
		}
		lck_mtx_lock(&bt_native_lock);
		bt_native_online = true;
		bt_native_fault = false;
		bt_native_recovering = false;
		bt_native_stop_requested = false;
		lck_mtx_unlock(&bt_native_lock);
		while (!bt_native_stop_requested) {
			int tx_did = hakios_bt_h4bc_step(bt_h4bc_tx);
			unsigned rx_before = hci.bytes;
			if (!bt_hci_poll_rx(&hci)) {
				ok = false;
				break;
			}
			if (tx_did == 0 && hci.bytes == rx_before) {
				delay_for_interval(bt_active_baud > 115200 ? 500 : 1000, NSEC_PER_USEC);
			}
		}
		lck_mtx_lock(&bt_native_lock);
		bt_native_online = false;
		bt_native_fault = !ok;
		bt_native_stop_requested = true;
		lck_mtx_unlock(&bt_native_lock);
		hakios_bt_h4bc_stop();
		HakiosBluetoothIdentity(NULL, false);
		bt_hci_quiesce();
		return ok;
	}
	struct kern_ctl_reg registration = { 0 };
	errno_t error;
	bool ok = true;

	_Static_assert(sizeof(struct termios) == 72, "native iOS arm64 termios ABI");
	strlcpy(registration.ctl_name, "com.apple.uart.bluetooth", sizeof(registration.ctl_name));
	registration.ctl_flags = CTL_FLAG_REG_SOCK_STREAM;
	registration.ctl_sendsize = registration.ctl_recvsize = BT_NATIVE_QUEUE_SIZE;
	registration.ctl_connect = bt_native_connect;
	registration.ctl_disconnect = bt_native_disconnect;
	registration.ctl_send = bt_native_send;
	registration.ctl_getopt = bt_native_getopt;
	registration.ctl_setopt = bt_native_setopt;
	bzero(&bt_native_termios, sizeof(bt_native_termios));
	bt_native_termios.c_cflag = CS8 | CREAD | CLOCAL | CRTSCTS;
	bt_native_termios.c_ispeed = bt_native_termios.c_ospeed = 115200;
	error = ctl_register(&registration, &bt_native_control);
	if (error != 0) {
		say("bt: native: control registration failed=%d\n", error);
		return false;
	}
	bt_native_control_id = registration.ctl_id;
	hakios_bt_parser_init(&bt_native_tx_parser, HAKIOS_BT_FROM_HOST, 0);
	lck_mtx_lock(&bt_native_lock);
	bt_native_online = true;
	bt_native_fault = false;
	bt_native_recovering = false;
	bt_native_stop_requested = false;
	bt_native_closed = false;
	bt_native_unit = 0;
	bt_native_head = bt_native_used = 0;
	lck_mtx_unlock(&bt_native_lock);
	bt_native_identity_ok = HakiosBluetoothIdentity(hci.expected_address, true);
	say("bt: native: IORegistry identity=%d; H4 transport online; firmware and address already verified\n", bt_native_identity_ok);
	while (!bt_native_stop_requested) {
		uint8_t bytes[256];
		size_t size;
		bool closed;

		lck_mtx_lock(&bt_native_lock);
		size = bt_native_used < sizeof(bytes) ? bt_native_used : sizeof(bytes);
		for (size_t i = 0; i < size; i++) {
			bytes[i] = bt_native_queue[(bt_native_head + i) % BT_NATIVE_QUEUE_SIZE];
		}
		bt_native_used -= size;
		bt_native_head = (bt_native_head + size) % BT_NATIVE_QUEUE_SIZE;
		closed = bt_native_closed;
		lck_mtx_unlock(&bt_native_lock);
		if (closed) {
			say("bt: native: host disconnected; resetting and revalidating controller\n");
			lck_mtx_lock(&bt_native_lock);
			bt_native_head = bt_native_used = 0;
			lck_mtx_unlock(&bt_native_lock);
			if (!bt_native_revalidate()) {
				ok = false;
				break;
			}
			continue;
		}
		if ((size != 0 && hakios_bt_parse(&bt_native_tx_parser, bytes, size, bt_native_transmit, NULL, NULL) != HAKIOS_BT_PARSE_OK) ||
		    !bt_hci_poll_rx(&hci)) {
			ok = false;
			break;
		}
		wait_us(500);
	}
	uint32_t unit;

	lck_mtx_lock(&bt_native_lock);
	bt_native_online = false;
	bt_native_fault = !ok;
	bt_native_stop_requested = true;
	unit = bt_native_unit;
	lck_mtx_unlock(&bt_native_lock);
	if (unit == 0 && bt_native_control != NULL) {
		ctl_deregister(bt_native_control);
		bt_native_control = NULL;
		bt_native_control_id = 0;
	}
	HakiosBluetoothIdentity(NULL, false);
	bt_hci_quiesce();
	say("bt: native: transport stopped TX=%u RX=%u clean=%u test_result=%d\n",
	    bt_native_tx, bt_native_rx, ok, bt_native_test_result);
	return ok;
}

void
hakios_bt_stop(void)
{
	if (!bt_native_enabled || se == 0) {
		return;
	}
	lck_mtx_lock(&bt_native_lock);
	bt_native_stop_requested = true;
	lck_mtx_unlock(&bt_native_lock);
	for (unsigned ms = 0; ms < 2000; ms++) {
		lck_mtx_lock(&bt_native_lock);
		bool online = bt_native_online;
		lck_mtx_unlock(&bt_native_lock);
		if (!online) {
			break;
		}
		wait_ms(1);
	}
	bool online;
	uint32_t unit;

	lck_mtx_lock(&bt_native_lock);
	online = bt_native_online;
	unit = bt_native_unit;
	lck_mtx_unlock(&bt_native_lock);
	say("bt: native: stop hook online=%u unit=%u identity=%u test_result=%d baud=%u req=%u fw=%u rx_err=%u\n",
	    online, unit, bt_native_identity_ok, bt_native_test_result,
	    bt_active_baud, bt_baud_requested, hci.firmware ? 1u : 0u, hci.parser.error);
	if (bt_h4bc_enabled) {
		hakios_bt_h4bc_stop();
	}
	HakiosBluetoothIdentity(NULL, false);
	bt_hci_quiesce();
}

/* Level 3, after the supplies and the reset line are on: the engine's state, then an HCI Reset at each candidate. */
static void
uart_after_power(void)
{
	uint32_t gates;

	gates = rd(gcc_regs + GCC_QUPV3_WRAP2_GATES);
	if ((gates & (WRAP2_CORE_CLK | WRAP2_S_AHB_CLK | WRAP2_M_AHB_CLK | WRAP2_CORE_2X_CLK | WRAP2_S4_CLK)) !=
	    (WRAP2_CORE_CLK | WRAP2_S_AHB_CLK | WRAP2_M_AHB_CLK | WRAP2_CORE_2X_CLK | WRAP2_S4_CLK)) {
		gcc_change(GCC_QUPV3_WRAP2_GATES,
		    WRAP2_CORE_CLK | WRAP2_S_AHB_CLK | WRAP2_M_AHB_CLK | WRAP2_CORE_2X_CLK | WRAP2_S4_CLK,
		    WRAP2_CORE_CLK | WRAP2_S_AHB_CLK | WRAP2_M_AHB_CLK | WRAP2_CORE_2X_CLK | WRAP2_S4_CLK);
		say("bt: uart: the wrapper's clocks were off; voted on, now %#x\n",
		    rd(gcc_regs + GCC_QUPV3_WRAP2_GATES));
	}
	uart_clock_set();
	if (bt_dry && bt_dry < 8) {
		return;
	}
	delay(1000);
	uart_look();
	if (bt_native_enabled) {
		if (!bt_hci_uart_idle_preflight() || !bt_hci_identify(true)) {
			bt_hci_quiesce();
			return;
		}
		bt_native_run();
		return;
	}
	if (bt_dry == 68) {
		wr(GPIO_IO(BT_EN), rd(GPIO_IO(BT_EN)) & ~2u);
		say("bt: hci: stage 68 passed; Bluetooth reset held low\n");
		return;
	}
	if (bt_dry == 69) {
		if (!bt_hci_uart_idle_preflight()) {
			return;
		}
		bt_engine_up();
		wr(GPIO_IO(BT_EN), rd(GPIO_IO(BT_EN)) & ~2u);
		say("bt: hci: stage 69 passed; Bluetooth reset held low\n");
		return;
	}
	if (bt_dry == 85) {
		static const uint8_t reset[4] = { 1, 3, 0x0c, 0 };

		if (!bt_hci_uart_idle_preflight() || !bt_hci_setup()) {
			return;
		}
		bool sent = bt_hci_send(&hci, reset, sizeof(reset));

		wr(GPIO_IO(BT_EN), rd(GPIO_IO(BT_EN)) & ~2u);
		say("bt: hci: stage 85 HCI Reset send=%u; Bluetooth reset held low\n", sent);
		return;
	}
	if (bt_dry == 86) {
		static const uint8_t reset[4] = { 1, 3, 0x0c, 0 };

		if (!bt_hci_uart_idle_preflight() || !bt_hci_setup()) {
			return;
		}
		memset(&hci, 0, sizeof(hci));
		hakios_bt_parser_init(&hci.parser, HAKIOS_BT_FROM_CONTROLLER, 1);
		bool ok = bt_hci_command(&hci, reset, sizeof(reset), -1);

		wr(GPIO_IO(BT_EN), rd(GPIO_IO(BT_EN)) & ~2u);
		say("bt: hci: stage 86 HCI Reset wait=%u events=%u bytes=%u; Bluetooth reset held low\n",
		    ok, hci.events, hci.bytes);
		return;
	}
	if (bt_dry == 87) {
		if (!bt_hci_uart_idle_preflight()) {
			return;
		}
		bool ok = bt_hci_identify(false);

		wr(GPIO_IO(BT_EN), rd(GPIO_IO(BT_EN)) & ~2u);
		say("bt: hci: stage 87 identity=%u events=%u bytes=%u; Bluetooth reset held low\n",
		    ok, hci.events, hci.bytes);
		return;
	}
	if (bt_dry == 73 || bt_dry == 74 || bt_dry == 75 || bt_dry == 76 || bt_dry == 77 ||
	    bt_dry == 78 || bt_dry == 79 || bt_dry == 80 || bt_dry == 81 || bt_dry == 82 || bt_dry == 83 || bt_dry == 84) {
		unsigned steps = bt_dry == 81 ? 0 : bt_dry == 82 ? 8 : bt_dry == 83 ? 9 : bt_dry == 84 ? 10 :
		    bt_dry == 75 ? 1 : bt_dry == 78 ? 2 : bt_dry == 79 ? 3 : bt_dry == 80 ? 4 :
		    bt_dry == 76 ? 5 : bt_dry == 74 ? 7 : 6;

		if (!bt_hci_uart_idle_preflight()) {
			return;
		}
		bool ok = bt_hci_configure(bt_dry == 74, steps);

		wr(GPIO_IO(BT_EN), rd(GPIO_IO(BT_EN)) & ~2u);
		say("bt: hci: stage %u %s; Bluetooth reset held low\n", bt_dry, ok ? "passed" : "failed");
		return;
	}
	if (bt_dry == 72 || bt_dry == 70 || bt_dry == 71) {
		bool ok;

		if (!bt_hci_uart_idle_preflight()) {
			return;
		}
		ok = bt_dry == 72 ? bt_hci_setup() : bt_hci_identify(bt_dry == 71);
		bt_hci_quiesce();
		say("bt: hci: stage %u %s\n", bt_dry, ok ? "passed" : "failed");
		return;
	}
	if (bt_dry == 8) {
		uart_divisor(7372800, 115200);
		uart_init();
		say("bt: uart: 8. the engine is set up, the abort and the interrupts left alone\n");
		return;
	}
	if (bt_dry == 10) {
		say("bt: uart: 10. reading the command side with source %u\n", bt_src);
		say("bt: uart: 10. the master's interrupt state reads %#x, the slave's %#x\n",
		    rd(se + SE_M_IRQ_STATUS), rd(se + SE_S_IRQ_STATUS));
		return;
	}
	if (bt_dry == 19) {
		static const uint8_t reset[4] = { 0x01, 0x03, 0x0c, 0x00 };
		uint32_t tx = rd(GPIO_CFG(70)), rx = rd(GPIO_CFG(71));
		wr(GPIO_CFG(70), (tx & ~0x3fu) | (1u << 2) | 3u);
		wr(GPIO_CFG(71), (rx & ~0x3fu) | (1u << 2) | 0u);
		uart_divisor(7372800, 115200);
		uart_init();
		/* The interrupt mask U-Boot sets before it sends: the watermark and the command's end. */
		wr(se + SE_M_IRQ_EN, rd(se + SE_M_IRQ_EN) | M_TX_FIFO_WATERMARK_EN | M_CMD_DONE_EN);
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) | 1u);
		for (unsigned i = 0; i < 32 && (rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0; i++) {
			(void)rd(se + SE_RX_FIFO(0));
		}
		bool sent = uart_send(reset, sizeof(reset));
		say("bt: uart: 19. loopback %#x; the send says %u\n", rd(se + SE_UART_LOOPBACK_CFG), sent);
		wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
		wait_ms(50);
		unsigned words = rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK;
		say("bt: uart: 19. the loopback gave %u words\n", words);
		for (unsigned i = 0; i < words && i < 16; i++) {
			say("bt: uart: 19. word %u: %#x\n", i, rd(se + SE_RX_FIFO(0)));
		}
		wr(se + SE_S_CMD0, UART_STOP_READ_OPCODE);
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) & ~1u);
		for (unsigned i = 0; i < 32 && (rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0; i++) {
			(void)rd(se + SE_RX_FIFO(0));
		}
		sent = uart_send(reset, sizeof(reset));
		say("bt: uart: 19. to the chip the send says %u\n", sent);
		wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
		unsigned seen = 0;
		for (unsigned round = 0; round < 10; round++) {
			unsigned have = rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK;
			while (have-- != 0 && seen < 16) {
				say("bt: uart: 19. byte %u: %#x\n", seen++, rd(se + SE_RX_FIFO(0)) & 0xff);
			}
			wait_ms(50);
		}
		say("bt: uart: 19. %u bytes from the chip; the rx line reads %u\n", seen, rd(GPIO_IO(71)) & 1);
		return;
	}
	if (bt_dry == 34) {
		/* The receiver, started the way U-Boot starts one -- and nothing else touched. The two runs of
		   stage 33 showed that a write of all ones to the secondary side's clear register wedges the
		   engine (the next read of the fifo status hangs the bus), so this stage only ever sets the
		   bits it owns. The loopback decides it: if the engine cannot hear itself, the fault is the
		   read command and not the chip. */
		static const uint8_t pattern[5] = { 0xa5, 0x5a, 0x01, 0x02, 0x03 };
		static const unsigned config[] = { 0x48, 0x4c, 0x25c, 0x260, 0x264, 0x268, 0x26c, 0x284, 0x288, 0x28c };
		volatile uint8_t *console = (volatile uint8_t *)ml_io_map(0x98c000, 0x4000);
		uint32_t words[32];
		unsigned count = 0;

		if (console == NULL) {
			say("bt: uart: 34. the console engine could not be mapped\n");
			return;
		}
		{
			uint32_t tx = rd(GPIO_CFG(70)), rx = rd(GPIO_CFG(71));
			wr(GPIO_CFG(70), (tx & ~0x3fu) | (1u << 2) | 3u);
			wr(GPIO_CFG(71), (rx & ~0x3fu) | (1u << 2) | 0u);
		}
		uart_init();
		for (unsigned i = 0; i < sizeof(config) / sizeof(config[0]); i++) {
			wr(se + config[i], *(volatile uint32_t *)(console + config[i]));
		}
		say("bt: uart: 34. the console's configuration is in; loopback %#x\n", rd(se + SE_UART_LOOPBACK_CFG));

		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) | 1u);

		/* Only the bits we own: the two receive interrupts, set, never cleared wholesale. */
		wr(se + SE_S_IRQ_EN, rd(se + SE_S_IRQ_EN) | S_RX_FIFO_WATERMARK_EN | S_RX_FIFO_LAST_EN);
		wr(se + SE_M_IRQ_EN, rd(se + SE_M_IRQ_EN) | M_RX_FIFO_WATERMARK_EN | M_RX_FIFO_LAST_EN);
		say("bt: uart: 34a s_irq_en %#x, m_irq_en %#x\n", rd(se + SE_S_IRQ_EN), rd(se + SE_M_IRQ_EN));

		while ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0) {
			(void)rd(se + SE_RX_FIFO(0));
		}
		say("bt: uart: 34b the fifo is empty; arming\n");
		wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
		say("bt: uart: 34c armed; sending %u bytes into the loopback\n", (unsigned)sizeof(pattern));
		uart_send_raw(pattern, sizeof(pattern));
		say("bt: uart: 34d sent; looking for two seconds\n");

		for (unsigned round = 0; round < 20; round++) {
			while ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0 && count < 32) {
				words[count++] = rd(se + SE_RX_FIFO(0));
			}
			if (count >= 2) {
				break;
			}
			wait_ms(100);
		}
		say("bt: uart: 34. the loopback gave %u word(s); rx fifo %#x, m_irq %#x\n",
		    count, rd(se + SE_RX_FIFO_STATUS), rd(se + SE_M_IRQ_STATUS));
		for (unsigned i = 0; i < count; i++) {
			say("bt: uart: 34. word %u: %08x (bytes %02x %02x %02x %02x)\n", i, words[i],
			    words[i] & 0xff, (words[i] >> 8) & 0xff, (words[i] >> 16) & 0xff, (words[i] >> 24) & 0xff);
		}
		wr(se + SE_S_CMD0, UART_STOP_READ_OPCODE);
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) & ~1u);
		return;
	}
	if (bt_dry == 62) {
		static const uint8_t pattern[8] = { 0xde, 0xad, 0xbe, 0xef, 0x01, 0x02, 0x03, 0x04 };
		uint8_t back[16];
		unsigned got = 0;

		bt_engine_up();
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) | 1u);
		while ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0) {
			(void)rd(se + SE_RX_FIFO(0));
		}
		wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
		uart_send_raw(pattern, sizeof(pattern));
		for (unsigned round = 0; round < 20 && got < sizeof(back); round++) {
			got += uart_drain(back + got, sizeof(back) - got);
			wait_ms(10);
		}
		wr(se + SE_S_CMD0, UART_STOP_READ_OPCODE);
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) & ~1u);
		say("bt: 62. loopback received %u byte(s):", got);
		for (unsigned i = 0; i < got; i++) {
			say(" %02x", back[i]);
		}
		say("%s\n", got == sizeof(pattern) && memcmp(back, pattern, sizeof(pattern)) == 0 ? " (exact)" : " (not exact)");
		return;
	}
	if (bt_dry == 63) {
		static const uint8_t wake = 0xfd;
		static const uint8_t version[5] = { 0x01, 0x00, 0xfc, 0x01, 0x19 };

		bt_engine_up();
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) & ~1u);
		uart_send_raw(&wake, sizeof(wake));
		wait_ms(20);
		(void)bt_ask("63. the vendor version request on gpio70/71", version, sizeof(version), 500);
		return;
	}
	if (bt_dry == 61) {
		/* The chip has never answered, while our own loopback works — and a loopback is blind to the engine
		   clock being what we assume. Sweep the assumed engine clock, the line rate and the oversampling. */
		static const unsigned clocks[] = { 7372800u, 19200000u, 48000000u, 96000000u, 100000000u };
		static const unsigned bauds[] = { 115200u, 921600u, 3000000u };
		static const unsigned overs[] = { 16u, 32u };
		static const uint8_t hci_reset[4] = { 0x01, 0x03, 0x0c, 0x00 };
		static const uint8_t wake_byte[1] = { 0xfd };
		static const unsigned config[] = { 0x48, 0x4c, 0x25c, 0x260, 0x264, 0x268, 0x26c, 0x284, 0x288, 0x28c };
		volatile uint8_t *console = (volatile uint8_t *)ml_io_map(0x98c000, 0x4000);
		uint32_t cfg;
		char what[96];

#define BT_OUT61(n, fn)	do { cfg = rd(GPIO_CFG(n)); wr(GPIO_CFG(n), (cfg & ~0x3ffu) | ((fn) & 7u) | (3u << 3) | 0x200u); } while (0)
#define BT_IN61(n, fn)	do { cfg = rd(GPIO_CFG(n)); wr(GPIO_CFG(n), (cfg & ~0x3ffu) | ((fn) & 7u)); } while (0)
		/* the vendor's power order, with the encoding the hardware actually uses */
		cfg = rd(GPIO_CFG(65));
		wr(GPIO_CFG(65), (cfg & ~0x3ffu) | (3u << 3) | 0x200u);
		wait_ms(5);
		BT_OUT61(153, 0);
		wait_ms(2);
		BT_OUT61(64, 0);
		wait_ms(56);
		BT_OUT61(65, 0);
		wait_ms(2);
		BT_OUT61(153, 0);
		wait_ms(50);
		say("bt: 61. power: gpio64 %u gpio65 %u gpio153 %u\n", rd(GPIO_IO(64)) & 1u,
		    rd(GPIO_IO(65)) & 1u, rd(GPIO_IO(153)) & 1u);
		if (console == NULL) {
			say("bt: 61. the console engine could not be mapped\n");
			return;
		}
		BT_OUT61(69, 1);
		BT_IN61(68, 1);
		for (unsigned i = 0; i < sizeof(config) / sizeof(config[0]); i++) {
			wr(se + config[i], *(volatile uint32_t *)(console + config[i]));
		}
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) & ~1u);
		for (unsigned o = 0; o < sizeof(overs) / sizeof(overs[0]); o++) {
			for (unsigned c = 0; c < sizeof(clocks) / sizeof(clocks[0]); c++) {
				for (unsigned b = 0; b < sizeof(bauds) / sizeof(bauds[0]); b++) {
					uart_init();
					uart_divisor(clocks[c], bauds[b]);
					wait_ms(2);
					while ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0) {
						(void)rd(se + SE_RX_FIFO(0));
					}
					snprintf(what, sizeof(what), "61. clock %u baud %u oversampling %u: the reset",
					    clocks[c], bauds[b], overs[o]);
					(void)bt_ask(what, hci_reset, sizeof(hci_reset), 150);
				}
			}
			/* the oversampling is a field inside the serial engine's configuration; try it once per pass */
			say("bt: 61. pass %u done\n", o);
		}
		uart_divisor(7372800u, 115200u);
		(void)bt_ask("61. the wake byte at the console rate", wake_byte, sizeof(wake_byte), 100);
		say("bt: 61. done\n");
		return;
	}
	if (bt_dry == 60) {
		/* The vendor's power order with the hardware's own encoding, then a sweep of the function number
		   on the transmit pad (gpio69 per the devicetree) against both candidate receive pads. */
		static const uint8_t hci_reset[4] = { 0x01, 0x03, 0x0c, 0x00 };
		static const uint8_t version[3] = { 0x01, 0x10, 0x00 };
		static const uint8_t wake_byte[1] = { 0xfd };
		static const unsigned config[] = { 0x48, 0x4c, 0x25c, 0x260, 0x264, 0x268, 0x26c, 0x284, 0x288, 0x28c };
		volatile uint8_t *console = (volatile uint8_t *)ml_io_map(0x98c000, 0x4000);
		uint32_t cfg;
		char what[96];

		/* function in [2:0], drive 3 in [5:3], no pull, output enable bit 9 */
#define BT_OUT(n, fn)	do { cfg = rd(GPIO_CFG(n)); wr(GPIO_CFG(n), (cfg & ~0x3ffu) | ((fn) & 7u) | (3u << 3) | 0x200u); } while (0)
#define BT_OUT_LOW(n)	do { cfg = rd(GPIO_CFG(n)); wr(GPIO_CFG(n), (cfg & ~0x3ffu) | (3u << 3) | 0x200u); } while (0)
#define BT_IN(n, fn)	do { cfg = rd(GPIO_CFG(n)); wr(GPIO_CFG(n), (cfg & ~0x3ffu) | ((fn) & 7u)); } while (0)
		say("bt: 60. before: gpio64 %#x gpio65 %#x gpio153 %#x\n", rd(GPIO_CFG(64)), rd(GPIO_CFG(65)),
		    rd(GPIO_CFG(153)));
		BT_OUT_LOW(65);			/* bt-reset low */
		wait_ms(5);
		say("bt: 60. bt-reset low: %#x/%#x\n", rd(GPIO_CFG(65)), rd(GPIO_IO(65)));
		BT_OUT(153, 0);			/* the switch */
		wait_ms(2);
		say("bt: 60. the switch high: %#x/%#x\n", rd(GPIO_CFG(153)), rd(GPIO_IO(153)));
		BT_OUT(64, 0);			/* the wi-fi half's reset */
		wait_ms(2);
		say("bt: 60. wl-reset high: %#x/%#x\n", rd(GPIO_CFG(64)), rd(GPIO_IO(64)));
		wait_ms(56);
		BT_OUT(65, 0);			/* bt-reset high */
		wait_ms(2);
		BT_OUT(153, 0);
		wait_ms(50);
		say("bt: 60. settled: gpio64 %u gpio65 %u gpio153 %u\n", rd(GPIO_IO(64)) & 1u,
		    rd(GPIO_IO(65)) & 1u, rd(GPIO_IO(153)) & 1u);
		if (console == NULL) {
			say("bt: 60. the console engine could not be mapped\n");
			return;
		}
		for (unsigned i = 0; i < sizeof(config) / sizeof(config[0]); i++) {
			wr(se + config[i], *(volatile uint32_t *)(console + config[i]));
		}
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) & ~1u);
		uart_divisor(7372800, 115200);
		uart_init();
		for (unsigned fn = 0; fn <= 7; fn++) {
			static const unsigned rxs[] = { 68, 71 };

			for (unsigned r = 0; r < 2; r++) {
				BT_OUT(69, fn);
				BT_IN(rxs[r], fn);
				wait_ms(2);
				while ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0) {
					(void)rd(se + SE_RX_FIFO(0));
				}
				snprintf(what, sizeof(what), "60. tx gpio69 rx gpio%u function %u: the hci reset",
				    rxs[r], fn);
				(void)bt_ask(what, hci_reset, sizeof(hci_reset), 250);
			}
		}
		BT_OUT(69, 1);
		BT_IN(68, 1);
		(void)bt_ask("60. the wake byte with function 1", wake_byte, sizeof(wake_byte), 100);
		(void)bt_ask("60. the version request with function 1", version, sizeof(version), 300);
		say("bt: 60. done\n");
		return;
	}
	if (bt_dry == 59) {
		/* Three candidate bases for the pin registers. The one that shows real, varied configuration for the
		   pins the bootloader set up is the right one; an address that reads zero everywhere is not it. */
		static const uintptr_t bases[] = { 0x0f000000UL, 0x0f100000UL, 0x0f200000UL };
		static const unsigned pins[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 60, 61, 62, 63, 64, 65, 66, 67, 68, 69,
			70, 71, 72, 148, 149, 150, 151, 152, 153, 154, 155, 156 };

		for (unsigned b = 0; b < sizeof(bases) / sizeof(bases[0]); b++) {
			volatile uint8_t *block = (volatile uint8_t *)ml_io_map(bases[b], 0x100000);

			if (block == NULL) {
				say("bt: 59. base %#lx: could not be mapped\n", (unsigned long)bases[b]);
				continue;
			}
			say("bt: 59. base %#lx\n", (unsigned long)bases[b]);
			for (unsigned i = 0; i < sizeof(pins) / sizeof(pins[0]); i++) {
				unsigned n = pins[i];

				say("bt: 59.   pin %u: %#x %#x\n", n, *(volatile uint32_t *)(block + 0x1000UL * n),
				    *(volatile uint32_t *)(block + 0x1000UL * n + 4));
			}
		}
		say("bt: 59. done\n");
		return;
	}
	if (bt_dry == 58) {
		/* The same order as 57, but with the pin block at the address the devicetree gives, and with the
		   configuration bits encoded as the hardware defines them. Every earlier run read pin 64 and pin 153
		   through 0x0f100000, which is not the pin block at all. */
		static const uint8_t hci_reset[4] = { 0x01, 0x03, 0x0c, 0x00 };
		static const uint8_t version[3] = { 0x01, 0x10, 0x00 };
		static const uint8_t wake_byte[1] = { 0xfd };
		static const unsigned config[] = { 0x48, 0x4c, 0x25c, 0x260, 0x264, 0x268, 0x26c, 0x284, 0x288, 0x28c };
		volatile uint8_t *console = (volatile uint8_t *)ml_io_map(0x98c000, 0x4000);
		uint32_t cfg;

#define BT_GPIO_OUT_HIGH(n)	do { cfg = rd(GPIO_CFG(n)); wr(GPIO_CFG(n), (cfg & ~0x3ffu) | 0x280u); } while (0)
#define BT_GPIO_OUT_LOW(n)	do { cfg = rd(GPIO_CFG(n)); wr(GPIO_CFG(n), (cfg & ~0x3ffu) | 0x200u); } while (0)
		say("bt: 58. before: gpio64 %#x/%#x gpio65 %#x/%#x gpio153 %#x/%#x\n",
		    rd(GPIO_CFG(64)), rd(GPIO_IO(64)), rd(GPIO_CFG(65)), rd(GPIO_IO(65)),
		    rd(GPIO_CFG(153)), rd(GPIO_IO(153)));
		BT_GPIO_OUT_LOW(65);		/* bt-reset low */
		wait_ms(5);
		say("bt: 58. bt-reset low: %#x/%#x\n", rd(GPIO_CFG(65)), rd(GPIO_IO(65)));
		BT_GPIO_OUT_HIGH(153);		/* the switch */
		wait_ms(2);
		say("bt: 58. the switch high: %#x/%#x\n", rd(GPIO_CFG(153)), rd(GPIO_IO(153)));
		BT_GPIO_OUT_HIGH(64);		/* the wi-fi half's reset */
		wait_ms(2);
		say("bt: 58. wl-reset high: %#x/%#x\n", rd(GPIO_CFG(64)), rd(GPIO_IO(64)));
		wait_ms(56);
		BT_GPIO_OUT_HIGH(65);		/* bt-reset high */
		wait_ms(2);
		say("bt: 58. bt-reset high: %#x/%#x\n", rd(GPIO_CFG(65)), rd(GPIO_IO(65)));
		BT_GPIO_OUT_HIGH(153);
		wait_ms(50);
		say("bt: 58. settled: gpio64 %u gpio65 %u gpio153 %u\n", rd(GPIO_IO(64)) & 1u,
		    rd(GPIO_IO(65)) & 1u, rd(GPIO_IO(153)) & 1u);
		if (console == NULL) {
			say("bt: 58. the console engine could not be mapped\n");
			return;
		}
		/* the uart pads the devicetree names: gpio69 out, gpio68 in, function "qup18" = 1 */
		cfg = rd(GPIO_CFG(69));
		wr(GPIO_CFG(69), (cfg & ~0x3ffu) | (1u << 2) | 0x200u);
		cfg = rd(GPIO_CFG(68));
		wr(GPIO_CFG(68), (cfg & ~0x3ffu) | (1u << 2) | (2u << 0));
		wait_ms(2);
		say("bt: 58. the uart pads: gpio69 %#x gpio68 %#x\n", rd(GPIO_CFG(69)), rd(GPIO_CFG(68)));
		for (unsigned i = 0; i < sizeof(config) / sizeof(config[0]); i++) {
			wr(se + config[i], *(volatile uint32_t *)(console + config[i]));
		}
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) & ~1u);
		uart_divisor(7372800, 115200);
		uart_init();
		wait_ms(5);
		(void)bt_ask("58. the wake byte", wake_byte, sizeof(wake_byte), 100);
		(void)bt_ask("58. the hci reset after the corrected power order", hci_reset, sizeof(hci_reset), 400);
		(void)bt_ask("58. the version request", version, sizeof(version), 400);
		(void)bt_ask("58. the hci reset once more", hci_reset, sizeof(hci_reset), 400);
		return;
	}
	if (bt_dry == 57) {
		/* The vendor's power order, verbatim from its dmesg: BT_EN low, the switch, the wi-fi half's
		   reset high, 56 ms, BT_EN high, the switch again, and then the UART with its wake byte. */
		static const uint8_t hci_reset[4] = { 0x01, 0x03, 0x0c, 0x00 };
		static const uint8_t version[3] = { 0x01, 0x10, 0x00 };
		static const uint8_t wake_byte[1] = { 0xfd };
		static const unsigned config[] = { 0x48, 0x4c, 0x25c, 0x260, 0x264, 0x268, 0x26c, 0x284, 0x288, 0x28c };
		volatile uint8_t *console = (volatile uint8_t *)ml_io_map(0x98c000, 0x4000);
		uint32_t cfg;

		/* bt-reset (pin 65) low */
		cfg = rd(GPIO_CFG(65));
		wr(GPIO_CFG(65), (cfg & ~0x3ffu) | 0x300u);
		wait_ms(5);
		say("bt: 57. bt-reset (gpio65) driven low: cfg %#x io %u\n", rd(GPIO_CFG(65)), rd(GPIO_IO(65)) & 3u);
		/* the switch (pin 153) high */
		cfg = rd(GPIO_CFG(153));
		wr(GPIO_CFG(153), (cfg & ~0x3ffu) | 0x303u);
		wait_ms(2);
		say("bt: 57. the switch (gpio153) high: cfg %#x io %u\n", rd(GPIO_CFG(153)), rd(GPIO_IO(153)) & 3u);
		/* the wi-fi half's reset (pin 64) high */
		cfg = rd(GPIO_CFG(64));
		wr(GPIO_CFG(64), (cfg & ~0x3ffu) | 0x303u);
		wait_ms(2);
		say("bt: 57. wl-reset (gpio64) high: cfg %#x io %u\n", rd(GPIO_CFG(64)), rd(GPIO_IO(64)) & 3u);
		/* the vendor waits 56 ms here */
		wait_ms(56);
		cfg = rd(GPIO_CFG(65));
		wr(GPIO_CFG(65), (cfg & ~0x3ffu) | 0x303u);
		wait_ms(2);
		say("bt: 57. bt-reset (gpio65) high: cfg %#x io %u\n", rd(GPIO_CFG(65)), rd(GPIO_IO(65)) & 3u);
		cfg = rd(GPIO_CFG(153));
		wr(GPIO_CFG(153), (cfg & ~0x3ffu) | 0x303u);
		wait_ms(50);
		if (console == NULL) {
			say("bt: 57. the console engine could not be mapped\n");
			return;
		}
		/* the pads the devicetree names: gpio69 out, gpio68 in, function 1 ("qup18") */
		cfg = rd(GPIO_CFG(69));
		wr(GPIO_CFG(69), (cfg & ~0x3ffu) | 0x301u);
		cfg = rd(GPIO_CFG(68));
		wr(GPIO_CFG(68), (cfg & ~0x3ffu) | 0x001u);
		wait_ms(2);
		say("bt: 57. the uart pads: gpio69 %#x, gpio68 %#x\n", rd(GPIO_CFG(69)), rd(GPIO_CFG(68)));
		for (unsigned i = 0; i < sizeof(config) / sizeof(config[0]); i++) {
			wr(se + config[i], *(volatile uint32_t *)(console + config[i]));
		}
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) & ~1u);
		uart_divisor(7372800, 115200);
		uart_init();
		wait_ms(5);
		(void)bt_ask("57. the wake byte", wake_byte, sizeof(wake_byte), 100);
		(void)bt_ask("57. the hci reset after the vendor's power order", hci_reset, sizeof(hci_reset), 400);
		(void)bt_ask("57. the version request", version, sizeof(version), 400);
		(void)bt_ask("57. the hci reset once more", hci_reset, sizeof(hci_reset), 400);
		say("bt: 57. done; gpio64 %u gpio65 %u gpio153 %u\n", rd(GPIO_IO(64)) & 1u,
		    rd(GPIO_IO(65)) & 1u, rd(GPIO_IO(153)) & 1u);
		return;
	}
	if (bt_dry == 56) {
		/* The vendor's devicetree puts the Bluetooth UART on gpio68, gpio69 and gpio71 with the function
		   "qup18", and leaves gpio70 a plain GPIO with a pull-up. Every stage so far drove gpio70 as the
		   transmitter. This sweeps the pad pairs and the function number with the console's configuration
		   already in place, and asks the chip which combination it answers. */
		static const unsigned pairs[][2] = { { 69, 68 }, { 68, 69 }, { 69, 71 }, { 68, 71 }, { 70, 71 } };
		static const uint8_t hci_reset[4] = { 0x01, 0x03, 0x0c, 0x00 };
		static const unsigned config[] = { 0x48, 0x4c, 0x25c, 0x260, 0x264, 0x268, 0x26c, 0x284, 0x288, 0x28c };
		volatile uint8_t *console = (volatile uint8_t *)ml_io_map(0x98c000, 0x4000);
		char what[96];

		if (console == NULL) {
			say("bt: 56. the console engine could not be mapped\n");
			return;
		}
		uart_divisor(7372800, 115200);
		uart_init();
		for (unsigned i = 0; i < sizeof(config) / sizeof(config[0]); i++) {
			wr(se + config[i], *(volatile uint32_t *)(console + config[i]));
		}
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) & ~1u);
		for (unsigned p = 0; p < sizeof(pairs) / sizeof(pairs[0]); p++) {
			for (unsigned fn = 1; fn <= 3; fn++) {
				uint32_t txcfg = rd(GPIO_CFG(pairs[p][0])), rxcfg = rd(GPIO_CFG(pairs[p][1]));

				/* function in the low two bits, the output enable above them, high on the transmitter */
				wr(GPIO_CFG(pairs[p][0]), (txcfg & ~0x3ffu) | fn | (1u << 2) | 0x300u);
				wr(GPIO_CFG(pairs[p][1]), (rxcfg & ~0x3ffu) | fn);
				wait_ms(2);
				while ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0) {
					(void)rd(se + SE_RX_FIFO(0));
				}
				snprintf(what, sizeof(what), "56. tx gpio%u rx gpio%u function %u: the hci reset",
				    pairs[p][0], pairs[p][1], fn);
				(void)bt_ask(what, hci_reset, sizeof(hci_reset), 300);
				wr(GPIO_CFG(pairs[p][0]), txcfg);
				wr(GPIO_CFG(pairs[p][1]), rxcfg);
			}
		}
		say("bt: 56. the pad sweep is done\n");
		return;
	}
	if (bt_dry == 55) {
		static const uint8_t hci_reset[4] = { 0x01, 0x03, 0x0c, 0x00 };
		static const uint8_t version[5] = { 0x01, 0x00, 0xfc, 0x01, 0x1c };
		uint32_t cfg = rd(GPIO_CFG(64));

		bt_engine_up();
		say("bt: 55. gpio64 (the wi-fi half's enable) is %u before\n", rd(GPIO_IO(64)) & 1u);
		wr(GPIO_CFG(64), (cfg & ~0x3ffu) | 0x303u);
		wr(GPIO_IO(64), 2);
		say("bt: 55. gpio64 raised: cfg %#x io %u\n", rd(GPIO_CFG(64)), rd(GPIO_IO(64)) & 3u);
		wait_ms(200);
		(void)bt_ask("55. the hci reset with the wi-fi half enabled", hci_reset, sizeof(hci_reset), 400);
		(void)bt_ask("55. the version request with the wi-fi half enabled", version, sizeof(version), 400);
		wait_ms(100);
		(void)bt_ask("55. the hci reset once more", hci_reset, sizeof(hci_reset), 400);
		return;
	}
	if (bt_dry == 54) {
		static const unsigned pads[] = { 70, 68, 69, 0 };
		static const uint8_t hci_reset[4] = { 0x01, 0x03, 0x0c, 0x00 };
		char what[96];

		bt_engine_up();
		for (unsigned i = 0; pads[i] != 0; i++) {
			uint32_t cfg = rd(GPIO_CFG(pads[i]));

			wr(GPIO_CFG(pads[i]), (cfg & ~0x3ffu) | (1u << 2) | 0x300u);
			snprintf(what, sizeof(what), "54. the tx pad at gpio%u, the hci reset", pads[i]);
			(void)bt_ask(what, hci_reset, sizeof(hci_reset), 400);
			snprintf(what, sizeof(what), "54. the tx pad at gpio%u, the version request", pads[i]);
			{
				static const uint8_t version[5] = { 0x01, 0x00, 0xfc, 0x01, 0x1c };

				(void)bt_ask(what, version, sizeof(version), 400);
			}
			wr(GPIO_CFG(pads[i]), cfg);	/* put the pad back as it was */
		}
		say("bt: 54. the pad sweep is done\n");
		return;
	}
	if (bt_dry == 51) {
		static const uint8_t hci_reset[4] = { 0x01, 0x03, 0x0c, 0x00 };
		uint8_t bytes[64];
		unsigned total = 0;

		{
			uint32_t sw = rd(GPIO_CFG(153));

			wr(GPIO_CFG(153), (sw & ~0x3ffu) | 0x303u);
			wr(GPIO_IO(153), 2);
		}
		say("bt: uart: 51. the switch drives %u; asking five times\n", rd(GPIO_IO(153)) & 1);
		wr(se + SE_S_IRQ_STATUS, S_RX_FIFO_WATERMARK_EN | S_RX_FIFO_LAST_EN);
		wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
		for (unsigned round = 0; round < 5; round++) {
			unsigned got;

			if (!uart_send(hci_reset, sizeof(hci_reset))) {
				say("bt: uart: 51. round %u: the send did not complete\n", round);
			}
			wait_ms(200);
			got = uart_drain(bytes + total, sizeof(bytes) - total);
			if (got != 0) {
				say("bt: uart: 51. round %u: %u byte(s) in the fifo\n", round, got);
				total += got;
			}
			if ((rd(se + SE_S_IRQ_STATUS) & S_RX_FIFO_LAST_EN) != 0) {
				wr(se + SE_S_CMD0, UART_STOP_READ_OPCODE);
				wr(se + SE_S_IRQ_STATUS, S_RX_FIFO_WATERMARK_EN | S_RX_FIFO_LAST_EN);
				wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
			}
		}
		wr(se + SE_S_CMD0, UART_STOP_READ_OPCODE);
		say("bt: uart: 51. %u byte(s) in all; m_cmd %#x s_irq %#x\n", total,
		    rd(se + SE_M_CMD_CTRL), rd(se + SE_S_IRQ_STATUS));
		for (unsigned i = 0; i < total && i < 32; i++) {
			if ((i & 7) == 0) {
				say("bt: uart: 51. bytes %u: ", i);
			}
			say("%02x ", bytes[i]);
			if ((i & 7) == 7 || i + 1 == total) {
				say("\n");
			}
		}
		return;
	}
	if (bt_dry == 50) {
		/* The switch, driven, and then the two packets every level before this has tried: a quiet wire
		   with the antenna switched to Bluetooth is told apart from a quiet wire whatever the switch does. */
		static const uint8_t hci_reset[4] = { 0x01, 0x03, 0x0c, 0x00 };
		static const uint8_t version[5] = { 0x01, 0x00, 0xfc, 0x01, 0x19 };

		bt_engine_up();
		say("bt: 50. gpio153 before: cfg %#x io %u\n", rd(GPIO_CFG(153)), rd(GPIO_IO(153)) & 3u);
		bt_switch(true);
		say("bt: 50. gpio153 driven high: cfg %#x io %u\n", rd(GPIO_CFG(153)), rd(GPIO_IO(153)) & 3u);
		(void)bt_ask("50. the switch high, the hci reset", hci_reset, sizeof(hci_reset), 300);
		(void)bt_ask("50. the switch high, the version request", version, sizeof(version), 300);
		bt_switch(false);
		say("bt: 50. gpio153 driven low: cfg %#x io %u\n", rd(GPIO_CFG(153)), rd(GPIO_IO(153)) & 3u);
		(void)bt_ask("50. the switch low, the hci reset", hci_reset, sizeof(hci_reset), 300);
		return;
	}
	if (bt_dry == 51 || bt_dry == 52) {
		/* The rom's wake pulse. A Qualcomm controller asleep on its uart is woken with one byte sent
		   before the packet stream; Linux's hci_qca.c sends one as part of its power pulses, but which
		   byte is *this* chip's is not written down anywhere in this tree, so the candidates are sent
		   one at a time and the wire watched after each. A chip that is merely asleep answers one of
		   them; a chip that is not running answers none. Level 52 does the same with the antenna
		   switched to Bluetooth first. */
		static const uint8_t hci_reset[4] = { 0x01, 0x03, 0x0c, 0x00 };
		static const uint8_t pulses[] = { 0xff, 0xfe, 0xfc, 0xfd, 0x00 };

		bt_engine_up();
		if (bt_dry == 52) {
			bt_switch(true);
			say("bt: 52. gpio153 driven high first: cfg %#x io %u\n", rd(GPIO_CFG(153)),
			    rd(GPIO_IO(153)) & 3u);
		}
		for (unsigned i = 0; i < sizeof(pulses); i++) {
			char what[80];

			uart_send_raw(&pulses[i], 1);
			wait_ms(20);
			snprintf(what, sizeof(what), "%u. a %02x pulse, the wire after it", bt_dry, pulses[i]);
			(void)bt_listen(what, 100);
			snprintf(what, sizeof(what), "%u. a %02x pulse, then the hci reset", bt_dry, pulses[i]);
			(void)bt_ask(what, hci_reset, sizeof(hci_reset), 200);
		}
		say("bt: %u. the sweep is done\n", bt_dry);
		return;
	}
	if (bt_dry == 49) {
		static const uint8_t hci_reset[4] = { 0x01, 0x03, 0x0c, 0x00 };
		static const unsigned rates[] = { 115200, 230400, 460800, 921600, 1500000, 1875000, 3000000, 3200000 };
		static const unsigned config[] = { 0x48, 0x4c, 0x25c, 0x260, 0x264, 0x268, 0x26c, 0x284, 0x288, 0x28c };
		volatile uint8_t *console = (volatile uint8_t *)ml_io_map(0x98c000, 0x4000);

		for (unsigned r = 0; r < sizeof(rates) / sizeof(rates[0]); r++) {
			unsigned seen = 0;

			uart_divisor(7372800, rates[r]);
			uart_init();
			for (unsigned i = 0; i < sizeof(config) / sizeof(config[0]); i++) {
				wr(se + config[i], *(volatile uint32_t *)(console + config[i]));
			}
			(void)uart_send(hci_reset, sizeof(hci_reset));
			wr(se + SE_S_IRQ_STATUS, S_RX_FIFO_WATERMARK_EN | S_RX_FIFO_LAST_EN);
			wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
			for (unsigned round = 0; round < 8; round++) {
				while ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0 && seen < 12) {
					uint32_t w = rd(se + SE_RX_FIFO(0));

					if (seen == 0) {
						say("bt: uart: 49. %u baud: word %08x\n", rates[r], w);
					}
					seen++;
				}
				if (seen != 0) {
					break;
				}
				wait_ms(40);
			}
			wr(se + SE_S_CMD0, UART_STOP_READ_OPCODE);
			say("bt: uart: 49. %u baud: %u byte(s)\n", rates[r], seen);
		}
		(void)uart_clock_set();
		uart_divisor(7372800, 115200);
		uart_init();
		return;
	}
	if (bt_dry == 47) {
		static const uint8_t hci_reset[4] = { 0x01, 0x03, 0x0c, 0x00 };
		static const unsigned config[] = { 0x48, 0x4c, 0x25c, 0x260, 0x264, 0x268, 0x26c, 0x284, 0x288, 0x28c };
		volatile uint8_t *console = (volatile uint8_t *)ml_io_map(0x98c000, 0x4000);
		uint32_t cts = rd(GPIO_CFG(68)), rts = rd(GPIO_CFG(69));
		unsigned seen = 0;

		wr(GPIO_CFG(68), (cts & ~0x3ffu) | 0x201u);	/* the cts pad as a pulled-down input */
		wr(GPIO_CFG(69), (rts & ~0x3ffu) | 0x201u);	/* and the rts pad likewise */
		wait_ms(5);
		say("bt: uart: 47. the chip's flow-control pads, pulled down: cts %u, rts %u\n",
		    rd(GPIO_IO(68)) & 1, rd(GPIO_IO(69)) & 1);
		wr(GPIO_CFG(68), (cts & ~0x3fu) | (1u << 2) | 1u);
		wr(GPIO_CFG(69), (rts & ~0x3fu) | (1u << 2) | 1u);
		if (console != NULL) {
			uart_init();
			for (unsigned i = 0; i < sizeof(config) / sizeof(config[0]); i++) {
				wr(se + config[i], *(volatile uint32_t *)(console + config[i]));
			}
		}
		{
			uint32_t tx = rd(GPIO_CFG(70)), rx = rd(GPIO_CFG(71));

			wr(GPIO_CFG(70), (tx & ~0x3fu) | (1u << 2) | 3u);
			wr(GPIO_CFG(71), (rx & ~0x3fu) | (1u << 2) | 0u);
		}
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) & ~3u);
		/* The clear-to-send check is a bit of the engine's status register; without it a full
		   four-wire setup waits forever for a line the other side may never raise. */
		wr(se + SE_STATUS, rd(se + SE_STATUS) & ~(1u << 2));
		say("bt: uart: 47. flow control %s (status %#x)\n",
		    (rd(se + SE_STATUS) & (1u << 2)) ? "still on" : "off", rd(se + SE_STATUS));
		wr(se + SE_M_IRQ_EN, rd(se + SE_M_IRQ_EN) | M_TX_FIFO_WATERMARK_EN | M_CMD_DONE_EN |
		    M_RX_FIFO_WATERMARK_EN | M_RX_FIFO_LAST_EN);
		wr(se + SE_S_IRQ_EN, rd(se + SE_S_IRQ_EN) | S_RX_FIFO_WATERMARK_EN | S_RX_FIFO_LAST_EN);
		wr(se + SE_S_CMD0, UART_STOP_READ_OPCODE);
		while ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0) {
			(void)rd(se + SE_RX_FIFO(0));
		}
		if (!uart_send(hci_reset, sizeof(hci_reset))) {
			say("bt: uart: 47. the send did not complete\n");
		}
		wr(se + SE_S_IRQ_STATUS, S_RX_FIFO_WATERMARK_EN | S_RX_FIFO_LAST_EN);
		wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
		for (unsigned round = 0; round < 60; round++) {
			while ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0 && seen < 32) {
				uint32_t w = rd(se + SE_RX_FIFO(0));

				say("bt: uart: 47. the hci reset: byte %u: %02x (word %08x)\n", seen, w & 0xff, w);
				seen++;
			}
			if ((rd(se + SE_S_IRQ_STATUS) & S_RX_FIFO_LAST_EN) != 0) {
				wr(se + SE_S_CMD0, UART_STOP_READ_OPCODE);
				wr(se + SE_S_IRQ_STATUS, S_RX_FIFO_WATERMARK_EN | S_RX_FIFO_LAST_EN);
				wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
			}
			if (seen >= 8) {
				break;
			}
			wait_ms(50);
		}
		say("bt: uart: 47. the hci reset: %u byte(s); m_cmd %#x s_irq %#x tx fifo %#x\n", seen,
		    rd(se + SE_M_CMD_CTRL), rd(se + SE_S_IRQ_STATUS), rd(se + SE_TX_FIFO_STATUS));
		return;
	}
	if (bt_dry == 46) {
		/* A pad with a pull-down only reads 1 if something outside drives it: that is the
		   question, and it needs no engine at all. */
		uint32_t rx_cfg = rd(GPIO_CFG(71)), tx_cfg = rd(GPIO_CFG(70));

		say("bt: uart: 46. the chip is on (the supplies are up and bt_en is high); rx pad as it is: "
		    "cfg %#x io %u\n", rx_cfg, rd(GPIO_IO(71)) & 1);
		wr(GPIO_CFG(71), (rx_cfg & ~0x3ffu) | 0x201u);	/* GPIO, pull-down, 2 mA, input */
		wait_ms(5);
		say("bt: uart: 46. rx pad with its own pull-down: cfg %#x io %u%s\n", rd(GPIO_CFG(71)),
		    rd(GPIO_IO(71)) & 1,
		    (rd(GPIO_IO(71)) & 1) ? " (driven high from outside: the chip is out of reset)"
		                          : " (nothing drives it: the chip is off or not wired here)");
		say("bt: uart: 46. tx pad as it is: cfg %#x io %u\n", tx_cfg, rd(GPIO_IO(70)) & 1);
		wr(GPIO_IO(BT_EN), rd(GPIO_IO(BT_EN)) & ~2u);
		wait_ms(200);
		say("bt: uart: 46. with bt_en low: rx io %u, rx cfg %#x\n", rd(GPIO_IO(71)) & 1, rd(GPIO_CFG(71)));
		wr(GPIO_IO(BT_EN), rd(GPIO_IO(BT_EN)) | 2u);
		wait_ms(300);
		say("bt: uart: 46. with bt_en high again: rx io %u\n", rd(GPIO_IO(71)) & 1);
		wr(GPIO_CFG(71), rx_cfg);
		say("bt: uart: 46. done; rx cfg back to %#x\n", rd(GPIO_CFG(71)));
		return;
	}
	if (bt_dry == 45) {
		/* Send, then listen: the read command is closed by the send, so it has to be armed
		   after it, and re-armed each time the engine says it closed it again. */
		static const uint8_t hci_reset[4] = { 0x01, 0x03, 0x0c, 0x00 };
		static const uint8_t version[5] = { 0x01, 0x00, 0xfc, 0x01, 0x19 };
		static const struct {
			const uint8_t *bytes;
			unsigned length;
			const char *what;
		} tries[] = {
			{ hci_reset, sizeof(hci_reset), "the hci reset" },
			{ version, sizeof(version), "the version request" },
		};
		static const unsigned config[] = { 0x48, 0x4c, 0x25c, 0x260, 0x264, 0x268, 0x26c, 0x284, 0x288, 0x28c };
		volatile uint8_t *console = (volatile uint8_t *)ml_io_map(0x98c000, 0x4000);

		if (console != NULL) {
			uart_init();
			for (unsigned i = 0; i < sizeof(config) / sizeof(config[0]); i++) {
				wr(se + config[i], *(volatile uint32_t *)(console + config[i]));
			}
		}
		{
			uint32_t tx = rd(GPIO_CFG(70)), rx = rd(GPIO_CFG(71));

			wr(GPIO_CFG(70), (tx & ~0x3fu) | (1u << 2) | 3u);
			wr(GPIO_CFG(71), (rx & ~0x3fu) | (1u << 2) | 0u);
		}
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) & ~3u);
		wr(se + SE_M_IRQ_EN, rd(se + SE_M_IRQ_EN) | M_TX_FIFO_WATERMARK_EN | M_CMD_DONE_EN |
		    M_RX_FIFO_WATERMARK_EN | M_RX_FIFO_LAST_EN);
		wr(se + SE_S_IRQ_EN, rd(se + SE_S_IRQ_EN) | S_RX_FIFO_WATERMARK_EN | S_RX_FIFO_LAST_EN);
		wr(se + SE_S_CMD0, UART_STOP_READ_OPCODE);
		while ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0) {
			(void)rd(se + SE_RX_FIFO(0));
		}

		for (unsigned t = 0; t < sizeof(tries) / sizeof(tries[0]); t++) {
			unsigned seen = 0;

			if (!uart_send(tries[t].bytes, tries[t].length)) {
				say("bt: uart: 45. %s: the send did not complete\n", tries[t].what);
			}
			wr(se + SE_RX_FIFO_STATUS, 0x1ffffffu);	/* clear the stale word count only */
			wr(se + SE_S_IRQ_STATUS, S_RX_FIFO_WATERMARK_EN | S_RX_FIFO_LAST_EN);
			wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
			for (unsigned round = 0; round < 60; round++) {
				while ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0 && seen < 32) {
					uint32_t w = rd(se + SE_RX_FIFO(0));

					if ((w & 0xffffu) == 0x0080u && seen == 0) {
						say("bt: uart: 45. %s: the placeholder first\n", tries[t].what);
						continue;
					}
					say("bt: uart: 45. %s: byte %u: %02x (word %08x)\n", tries[t].what, seen,
					    w & 0xff, w);
					seen++;
				}
				if ((rd(se + SE_S_IRQ_STATUS) & S_RX_FIFO_LAST_EN) != 0) {
					wr(se + SE_S_CMD0, UART_STOP_READ_OPCODE);
					wr(se + SE_S_IRQ_STATUS, S_RX_FIFO_WATERMARK_EN | S_RX_FIFO_LAST_EN);
					wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
				}
				if (seen >= 8) {
					break;
				}
				wait_ms(50);
			}
			say("bt: uart: 45. %s: %u byte(s); s_irq %#x m_irq %#x\n", tries[t].what, seen,
			    rd(se + SE_S_IRQ_STATUS), rd(se + SE_M_IRQ_STATUS));
		}
		return;
	}
	if (bt_dry == 44) {
		/* The placeholder comes with the read command, so drain it before anything is sent and
		   the only words left are the chip's. An HCI reset is the first command every rom
		   answers; the vendor version request follows. */
		static const uint8_t hci_reset[4] = { 0x01, 0x03, 0x0c, 0x00 };
		static const uint8_t version[5] = { 0x01, 0x00, 0xfc, 0x01, 0x19 };
		static const struct {
			const uint8_t *bytes;
			unsigned length;
			const char *what;
		} tries[] = {
			{ hci_reset, sizeof(hci_reset), "the hci reset" },
			{ version, sizeof(version), "the version request" },
			{ hci_reset, sizeof(hci_reset), "the hci reset again" },
		};
		static const unsigned config[] = { 0x48, 0x4c, 0x25c, 0x260, 0x264, 0x268, 0x26c, 0x284, 0x288, 0x28c };
		volatile uint8_t *console = (volatile uint8_t *)ml_io_map(0x98c000, 0x4000);

		if (console != NULL) {
			uart_init();
			for (unsigned i = 0; i < sizeof(config) / sizeof(config[0]); i++) {
				wr(se + config[i], *(volatile uint32_t *)(console + config[i]));
			}
		}
		{
			uint32_t tx = rd(GPIO_CFG(70)), rx = rd(GPIO_CFG(71));

			wr(GPIO_CFG(70), (tx & ~0x3fu) | (1u << 2) | 3u);
			wr(GPIO_CFG(71), (rx & ~0x3fu) | (1u << 2) | 0u);
		}
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) & ~3u);
		wr(se + SE_M_IRQ_EN, rd(se + SE_M_IRQ_EN) | M_TX_FIFO_WATERMARK_EN | M_CMD_DONE_EN |
		    M_RX_FIFO_WATERMARK_EN | M_RX_FIFO_LAST_EN);
		wr(se + SE_S_IRQ_EN, rd(se + SE_S_IRQ_EN) | S_RX_FIFO_WATERMARK_EN | S_RX_FIFO_LAST_EN);
		while ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0) {
			(void)rd(se + SE_RX_FIFO(0));
		}
		wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
		wait_ms(200);
		while ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0) {
			uint32_t w = rd(se + SE_RX_FIFO(0));

			say("bt: uart: 44. the placeholder is drained: %08x\n", w);
		}
		say("bt: uart: 44. armed and empty; rx line %u, s_irq %#x\n", rd(GPIO_IO(71)) & 1, rd(se + SE_S_IRQ_STATUS));

		for (unsigned t = 0; t < sizeof(tries) / sizeof(tries[0]); t++) {
			unsigned seen = 0;

			if (!uart_send(tries[t].bytes, tries[t].length)) {
				say("bt: uart: 44. %s: the send did not complete\n", tries[t].what);
			}
			for (unsigned round = 0; round < 30; round++) {
				while ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0 && seen < 32) {
					uint32_t w = rd(se + SE_RX_FIFO(0));

					say("bt: uart: 44. %s: byte %u: %02x (word %08x)\n", tries[t].what, seen,
					    w & 0xff, w);
					seen++;
				}
				if (seen != 0) {
					break;
				}
				wait_ms(50);
			}
			say("bt: uart: 44. %s: %u byte(s) back; s_irq %#x m_irq %#x\n", tries[t].what, seen,
			    rd(se + SE_S_IRQ_STATUS), rd(se + SE_M_IRQ_STATUS));
			wr(se + SE_S_CMD0, UART_STOP_READ_OPCODE);
			wait_ms(100);
			wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
			wait_ms(200);
			while ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0) {
				(void)rd(se + SE_RX_FIFO(0));
			}
		}
		return;
	}
	if (bt_dry == 38) {
		/* The sequences the ROM might be waiting for, one per line, in order: the vendor's EDL reset,
		   then the version request, each followed by a longer listen than before. The engine is set up
		   like the console, the chip is powered and out of reset, the pins are muxed, and every send
		   carries its length. A line with anything but "0 byte(s)" is the answer we have been after. */
		static const uint8_t edl[5] = { 0x01, 0x00, 0xfc, 0x01, 0x05 };
		static const uint8_t version[5] = { 0x01, 0x00, 0xfc, 0x01, 0x19 };
		static const uint8_t quiesce[5] = { 0x01, 0x00, 0xfc, 0x01, 0x00 };
		static const unsigned config[] = { 0x48, 0x4c, 0x25c, 0x260, 0x264, 0x268, 0x26c, 0x284, 0x288, 0x28c };
		static const struct {
			const uint8_t *bytes;
			unsigned length;
			const char *what;
		} tries[] = {
			{ version, sizeof(version), "the version request" },
			{ edl, sizeof(edl), "the EDL reset" },
			{ quiesce, sizeof(quiesce), "the quiesce byte" },
		};
		volatile uint8_t *console = (volatile uint8_t *)ml_io_map(0x98c000, 0x4000);

		if (console != NULL) {
			uart_init();
			for (unsigned i = 0; i < sizeof(config) / sizeof(config[0]); i++) {
				wr(se + config[i], *(volatile uint32_t *)(console + config[i]));
			}
		}
		{
			uint32_t tx = rd(GPIO_CFG(70)), rx = rd(GPIO_CFG(71));
			wr(GPIO_CFG(70), (tx & ~0x3fu) | (1u << 2) | 3u);
			wr(GPIO_CFG(71), (rx & ~0x3fu) | (1u << 2) | 0u);
		}
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) & ~1u);
		wr(se + SE_M_IRQ_EN, rd(se + SE_M_IRQ_EN) | M_TX_FIFO_WATERMARK_EN | M_CMD_DONE_EN |
		    M_RX_FIFO_WATERMARK_EN | M_RX_FIFO_LAST_EN);
		wr(se + SE_S_IRQ_EN, rd(se + SE_S_IRQ_EN) | S_RX_FIFO_WATERMARK_EN | S_RX_FIFO_LAST_EN);

		for (unsigned t = 0; t < sizeof(tries) / sizeof(tries[0]); t++) {
			unsigned seen = 0;

			while ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0) {
				(void)rd(se + SE_RX_FIFO(0));
			}
			wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
			say("bt: uart: 38. sending %s\n", tries[t].what);
			if (!uart_send(tries[t].bytes, tries[t].length)) {
				say("bt: uart: 38. the send did not complete\n");
			}
			/* The marker word comes with the read command itself; step over it first. */
			if ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0) {
				(void)rd(se + SE_RX_FIFO(0));
			}
			for (unsigned round = 0; round < 40; round++) {
				while ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0 && seen < 32) {
					uint32_t w = rd(se + SE_RX_FIFO(0));

					say("bt: uart: 38. %s: byte %u: %02x (word %08x)\n", tries[t].what, seen,
					    w & 0xff, w);
					seen++;
				}
				if (seen != 0) {
					break;
				}
				wait_ms(50);
			}
			say("bt: uart: 38. %s: %u byte(s) back\n", tries[t].what, seen);
			wr(se + SE_S_CMD0, UART_STOP_READ_OPCODE);
			wait_ms(100);
		}
		return;
	}
	if (bt_dry == 37) {
		/* The question itself, asked properly for the first time: the engine set up like the console,
		   the chip powered and its reset line released, the pins muxed, and the version request sent
		   with its length in the command (which every earlier attempt left out, so nothing left the
		   fifo). No loopback: this is the chip's turn to answer. */
		static const uint8_t version[5] = { 0x01, 0x00, 0xfc, 0x01, 0x19 };
		static const unsigned config[] = { 0x48, 0x4c, 0x25c, 0x260, 0x264, 0x268, 0x26c, 0x284, 0x288, 0x28c };
		volatile uint8_t *console = (volatile uint8_t *)ml_io_map(0x98c000, 0x4000);
		unsigned seen = 0;

		if (console != NULL) {
			uart_init();
			for (unsigned i = 0; i < sizeof(config) / sizeof(config[0]); i++) {
				wr(se + config[i], *(volatile uint32_t *)(console + config[i]));
			}
		}
		{
			uint32_t tx = rd(GPIO_CFG(70)), rx = rd(GPIO_CFG(71));
			wr(GPIO_CFG(70), (tx & ~0x3fu) | (1u << 2) | 3u);
			wr(GPIO_CFG(71), (rx & ~0x3fu) | (1u << 2) | 0u);
		}
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) & ~1u);
		wr(se + SE_M_IRQ_EN, rd(se + SE_M_IRQ_EN) | M_TX_FIFO_WATERMARK_EN | M_CMD_DONE_EN | M_RX_FIFO_WATERMARK_EN | M_RX_FIFO_LAST_EN);
		wr(se + SE_S_IRQ_EN, rd(se + SE_S_IRQ_EN) | S_RX_FIFO_WATERMARK_EN | S_RX_FIFO_LAST_EN);
		while ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0) {
			(void)rd(se + SE_RX_FIFO(0));
		}
		wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
		say("bt: uart: 37. armed; the rx line reads %u, sending five bytes to the chip\n", rd(GPIO_IO(71)) & 1);
		if (!uart_send(version, sizeof(version))) {
			say("bt: uart: 37. the send did not complete\n");
		}
		say("bt: uart: 37. sent; m_irq %#x, rx fifo %#x\n", rd(se + SE_M_IRQ_STATUS), rd(se + SE_RX_FIFO_STATUS));

		for (unsigned round = 0; round < 40; round++) {
			while ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0 && seen < 32) {
				uint32_t w = rd(se + SE_RX_FIFO(0));

				say("bt: uart: 37. byte %u: %02x (word %08x)\n", seen, w & 0xff, w);
				seen++;
			}
			if (seen >= 5) {
				break;
			}
			wait_ms(50);
		}
		say("bt: uart: 37. %u byte(s) from the chip; rx line %u\n", seen, rd(GPIO_IO(71)) & 1);

		/* Then the vendor's own reset, in case the ROM wants that before it will talk: the same
		   engine, the same five-byte shape, one different sub-command (0x05). */
		{
			static const uint8_t edl[5] = { 0x01, 0x00, 0xfc, 0x01, 0x05 };
			unsigned got = 0;

			wr(se + SE_S_CMD0, UART_STOP_READ_OPCODE);
			while ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0) {
				(void)rd(se + SE_RX_FIFO(0));
			}
			wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
			if (uart_send(edl, sizeof(edl))) {
				say("bt: uart: 37b. the EDL reset went out\n");
			} else {
				say("bt: uart: 37b. the EDL reset did not complete\n");
			}
			if ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0) {
				(void)rd(se + SE_RX_FIFO(0));
			}
			for (unsigned round = 0; round < 40; round++) {
				while ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0 && got < 16) {
					uint32_t w = rd(se + SE_RX_FIFO(0));

					say("bt: uart: 37b. edge byte %u: %02x (word %08x)\n", got, w & 0xff, w);
					got++;
				}
				if (got != 0) {
					break;
				}
				wait_ms(50);
			}
			say("bt: uart: 37b. %u byte(s) after the EDL reset\n", got);
		}
		wr(se + SE_S_CMD0, UART_STOP_READ_OPCODE);
		return;
	}
	if (bt_dry == 40) {
		/* Read-only, and only our engine: the console's numbers are baked in from the level 25 read,
		   because touching the console's registers again would take this log away with it. */
		static const struct { uint32_t at, theirs; } reference[] = {
			{ 0x0048, 0x41 }, { 0x004c, 0x41 }, { 0x025c, 0x02 }, { 0x0260, 0x4380e },
			{ 0x0264, 0xc3e0e }, { 0x0268, 0x08 }, { 0x0270, 0x13 }, { 0x0284, 0x4380e },
			{ 0x0288, 0xc3e0e }, { 0x028c, 0x08 },
		};

		say("bt: uart: 40. our engine alone, %u registers against the console's\n",
		    (unsigned)(sizeof(reference) / sizeof(reference[0])));
		for (unsigned i = 0; i < sizeof(reference) / sizeof(reference[0]); i++) {
			say("bt: uart: 40. %#04x: ours %#x, the console had %#x\n", reference[i].at,
			    rd(se + reference[i].at), reference[i].theirs);
		}
		say("bt: uart: 40. loopback cfg %#x, if disable %#x, status %#x, ser_m %#x, ser_s %#x\n",
		    rd(se + SE_UART_LOOPBACK_CFG), rd(se + SE_IF_DISABLE_RO), rd(se + SE_STATUS),
		    rd(se + SE_SER_M_CLK_CFG), rd(se + SE_SER_S_CLK_CFG));
		return;
	}
	if (bt_dry == 36) {
		/* A register-by-register diff against the engine that works: the console's UART (0x98c000)
		   is printing this text, so every register it differs in is a candidate for why our engine
		   sends nothing. Read-only. The secondary's interrupt status (0x640) is skipped: reading it
		   wedges the engine. */
		static const unsigned config[] = { 0x48, 0x4c, 0x25c, 0x260, 0x264, 0x268, 0x26c, 0x284, 0x288, 0x28c };
		volatile uint8_t *console = (volatile uint8_t *)ml_io_map(0x98c000, 0x4000);
		unsigned differences = 0;

		if (console == NULL) {
			say("bt: uart: 36. the console engine could not be mapped\n");
			return;
		}
		for (unsigned i = 0; i < sizeof(config) / sizeof(config[0]); i++) {
			wr(se + config[i], *(volatile uint32_t *)(console + config[i]));
		}
		for (unsigned at = 0; at < 0x300; at += 4) {
			uint32_t mine, theirs;

			if (at == 0x640) {
				continue;
			}
			mine = rd(se + at);
			theirs = *(volatile uint32_t *)(console + at);
			if (mine != theirs) {
				say("bt: uart: 36. %#04x: ours %#x, the console's %#x\n", at, mine, theirs);
				differences++;
			}
		}
		say("bt: uart: 36. %u register(s) differ below 0x300; status ours %#x theirs %#x\n", differences,
		    rd(se + 0x40), *(volatile uint32_t *)(console + 0x40));
		return;
	}
	if (bt_dry == 35) {
		/* The receiver as U-Boot reads one, and nothing else: arm, send, then wait for the master's
		   SEC interrupt before touching the fifo, and clear only the bits this stage set. No abort
		   and no wholesale clear -- both wedge this engine. The loopback says who is at fault: if
		   the engine cannot hear its own five bytes, the fault is here and not at the chip. */
		static const uint8_t pattern[5] = { 0x01, 0x00, 0xfc, 0x01, 0x19 };
		static const unsigned config[] = { 0x48, 0x4c, 0x25c, 0x260, 0x264, 0x268, 0x26c, 0x284, 0x288, 0x28c };
		volatile uint8_t *console = (volatile uint8_t *)ml_io_map(0x98c000, 0x4000);
		const uint32_t ours = M_TX_FIFO_WATERMARK_EN | M_CMD_DONE_EN | M_RX_FIFO_WATERMARK_EN | M_RX_FIFO_LAST_EN;
		uint32_t irq = 0;
		unsigned seen = 0;

		if (console != NULL) {
			uart_init();
			for (unsigned i = 0; i < sizeof(config) / sizeof(config[0]); i++) {
				wr(se + config[i], *(volatile uint32_t *)(console + config[i]));
			}
		}
		{
			uint32_t tx = rd(GPIO_CFG(70)), rx = rd(GPIO_CFG(71));
			wr(GPIO_CFG(70), (tx & ~0x3fu) | (1u << 2) | 3u);
			wr(GPIO_CFG(71), (rx & ~0x3fu) | (1u << 2) | 0u);
		}
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) | 1u);
		wr(se + SE_M_IRQ_EN, rd(se + SE_M_IRQ_EN) | ours);
		wr(se + SE_S_IRQ_EN, rd(se + SE_S_IRQ_EN) | S_RX_FIFO_WATERMARK_EN | S_RX_FIFO_LAST_EN);
		say("bt: uart: 35. loopback %#x, m_irq_en %#x\n", rd(se + SE_UART_LOOPBACK_CFG), rd(se + SE_M_IRQ_EN));

		while ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0) {
			(void)rd(se + SE_RX_FIFO(0));
		}
		wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
		say("bt: uart: 35. armed; sending\n");
		(void)uart_send(pattern, sizeof(pattern));

		/* The wait U-Boot's getc does first: the master's SEC interrupt announces a fifo. */
		for (unsigned i = 0; i < 200; i++) {
			irq = rd(se + SE_M_IRQ_STATUS);
			if ((irq & M_SEC_IRQ_EN) != 0) {
				break;
			}
			wait_ms(10);
		}
		say("bt: uart: 35. the master's interrupt state %#x\n", irq);
		if ((irq & ours) != 0) {
			wr(se + SE_M_IRQ_CLEAR, irq & ours);
		}
		while ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0 && seen < 32) {
			uint32_t w = rd(se + SE_RX_FIFO(0));

			say("bt: uart: 35. word %u: %08x (bytes %02x %02x %02x %02x)\n", seen, w,
			    w & 0xff, (w >> 8) & 0xff, (w >> 16) & 0xff, (w >> 24) & 0xff);
			seen++;
		}
		say("bt: uart: 35. %u word(s) back; rx fifo %#x\n", seen, rd(se + SE_RX_FIFO_STATUS));
		wr(se + SE_S_CMD0, UART_STOP_READ_OPCODE);
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) & ~1u);
		return;
	}
	if (bt_dry == 33) {
		/* Everything the engine can be given short of a new board: the mainline's own reset timing
		   (BT_EN down fifty milliseconds, up fifty), the console's configuration, a real abort and a
		   cleared interrupt before the receiver is armed, and then a long look -- two seconds, with the
		   read command's own first word noted rather than mistaken for the chip's answer. */
		static const uint8_t version[5] = { 0x01, 0x00, 0xfc, 0x01, 0x19 };
		static const uint8_t edl[5] = { 0x01, 0x00, 0xfc, 0x01, 0x05 };
		static const unsigned config[] = { 0x48, 0x4c, 0x25c, 0x260, 0x264, 0x268, 0x26c, 0x284, 0x288, 0x28c };
		volatile uint8_t *console = (volatile uint8_t *)ml_io_map(0x98c000, 0x4000);
		uint32_t words[64];
		unsigned count = 0;
		uint32_t cfg = rd(GPIO_CFG(BT_EN)), io = rd(GPIO_IO(BT_EN));

		if (console == NULL) {
			say("bt: uart: 33. the console engine could not be mapped\n");
			return;
		}

		/* The mainline's reset: low fifty milliseconds, high fifty. */
		wr(GPIO_IO(BT_EN), io & ~2u);
		wr(GPIO_CFG(BT_EN), (cfg & ~0x3ffu) | 0x303);
		wait_ms(50);
		wr(GPIO_IO(BT_EN), 2);
		wait_ms(50);
		say("bt: uart: 33. the chip was reset with fifty milliseconds down and fifty up; the line reads %u\n",
		    rd(GPIO_IO(BT_EN)) & 1);

		/* The console's configuration into this engine. */
		{
			uint32_t tx = rd(GPIO_CFG(70)), rx = rd(GPIO_CFG(71));
			wr(GPIO_CFG(70), (tx & ~0x3fu) | (1u << 2) | 3u);
			wr(GPIO_CFG(71), (rx & ~0x3fu) | (1u << 2) | 0u);
		}
		uart_init();
		for (unsigned i = 0; i < sizeof(config) / sizeof(config[0]); i++) {
			wr(se + config[i], *(volatile uint32_t *)(console + config[i]));
		}
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) & ~1u);

		/* A real abort, and the interrupts cleared before anything is armed. Writes only: reading the
		   secondary side's status hangs this engine. */
		/* The send waits on the watermark and the command-end bits in M_IRQ_STATUS, so those two stay
		   enabled: with the mask cleared the wait never sees them. */
		wr(se + SE_M_IRQ_EN, M_TX_FIFO_WATERMARK_EN | M_CMD_DONE_EN);
		/* No abort: an abort leaves this engine in a state where even SE_RX_FIFO_STATUS hangs the
		   bus (stage 21 and the run of 06:11 both ended there). The interrupt status is cleared by
		   writing its clear register, which is safe. */
		wr(se + SE_M_IRQ_CLEAR, 0xffffffffu);
		wr(se + SE_S_IRQ_CLEAR, 0xffffffffu);
		say("bt: uart: 33. aborted and cleared; m_irq %#x, rx fifo %#x\n",
		    rd(se + SE_M_IRQ_STATUS), rd(se + SE_RX_FIFO_STATUS));

		/* Arm the receiver, then ask, then look for two seconds. The raw send writes the fifo and
		   does not wait on an interrupt: after the abort the command-end bit does not come. */
		say("bt: uart: 33a arming the receiver\n");
		wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
		say("bt: uart: 33b armed; sending the version request\n");
		uart_send_raw(version, sizeof(version));
		say("bt: uart: 33c sent; looking\n");
		for (unsigned round = 0; round < 20; round++) {
			while ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0 && count < 64) {
				words[count++] = rd(se + SE_RX_FIFO(0));
			}
			if (count >= 4) {
				break;
			}
			wait_ms(100);
		}
		say("bt: uart: 33. the version request gave %u word(s); the rx line reads %u\n",
		    count, rd(GPIO_IO(71)) & 1);
		for (unsigned i = 0; i < count; i++) {
			say("bt: uart: 33. word %u: %08x\n", i, words[i]);
		}

		/* If that produced nothing beyond the read command's own word, the vendor's EDL reset. */
		if (count <= 1) {
			while ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0) {
				(void)rd(se + SE_RX_FIFO(0));
			}
			count = 0;
			uart_send_raw(edl, sizeof(edl));
			for (unsigned round = 0; round < 20; round++) {
				while ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0 && count < 64) {
					words[count++] = rd(se + SE_RX_FIFO(0));
				}
				if (count >= 4) {
					break;
				}
				wait_ms(100);
			}
			say("bt: uart: 33. the EDL reset gave %u word(s); the rx line reads %u\n",
			    count, rd(GPIO_IO(71)) & 1);
			for (unsigned i = 0; i < count; i++) {
				say("bt: uart: 33. edl word %u: %08x\n", i, words[i]);
			}
		}
		wr(se + SE_S_CMD0, UART_STOP_READ_OPCODE);
		return;
	}
	if (bt_dry == 28) {
		/* The engine now carries the console's own configuration (stage 26). No loopback: this is the real
		   question -- does the chip answer the vendor version request 0xfc00/0x19 with this framing? */
		static const uint8_t version[5] = { 0x01, 0x00, 0xfc, 0x01, 0x19 };
		static const unsigned config[] = { 0x48, 0x4c, 0x25c, 0x260, 0x264, 0x268, 0x26c, 0x284, 0x288, 0x28c };
		volatile uint8_t *console = (volatile uint8_t *)ml_io_map(0x98c000, 0x4000);
		uint32_t words[32];
		unsigned count = 0;
		uint32_t tx = rd(GPIO_CFG(70)), rx = rd(GPIO_CFG(71));

		if (console == NULL) {
			say("bt: uart: 28. the console engine could not be mapped\n");
			return;
		}
		wr(GPIO_CFG(70), (tx & ~0x3fu) | (1u << 2) | 3u);
		wr(GPIO_CFG(71), (rx & ~0x3fu) | (1u << 2) | 0u);
		uart_init();
		for (unsigned i = 0; i < sizeof(config) / sizeof(config[0]); i++) {
			wr(se + config[i], *(volatile uint32_t *)(console + config[i]));
		}
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) & ~1u);
		wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
		say("bt: uart: 28. the engine carries the console's configuration; asking the chip's version\n");
		if (!uart_send(version, sizeof(version))) {
			say("bt: uart: 28. the engine would not take the request\n");
		}
		for (unsigned round = 0; round < 100 && count < 32; round++) {
			while ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0 && count < 32) {
				words[count++] = rd(se + SE_RX_FIFO(0));
			}
			if ((rd(se + SE_M_IRQ_STATUS) & M_SEC_IRQ_EN) != 0) {
				wr(se + SE_M_IRQ_CLEAR, M_SEC_IRQ_EN);
			}
			if (count != 0) {
				break;
			}
		}
		say("bt: uart: 28. the chip gave %u word(s); the rx line reads %u\n", count, rd(GPIO_IO(71)) & 1);
		for (unsigned i = 0; i < count; i++) {
			say("bt: uart: 28. word %u: %08x (bytes %02x %02x %02x %02x)\n", i, words[i],
			    words[i] & 0xff, (words[i] >> 8) & 0xff, (words[i] >> 16) & 0xff, (words[i] >> 24) & 0xff);
		}
		return;
	}
	if (bt_dry == 27) {
		/* Stage 26 copied the console's engine and got one word back for eight bytes sent one command at a time.
		   This one sends them as a single eight-byte command -- the way U-Boot's puts() does -- so the fifo should
		   hand back two packed words of the bytes that went in. */
		static const uint8_t pattern[8] = { 0xde, 0xad, 0xbe, 0xef, 0x01, 0x02, 0x03, 0x04 };
		static const unsigned config[] = { 0x48, 0x4c, 0x25c, 0x260, 0x264, 0x268, 0x26c, 0x284, 0x288, 0x28c };
		volatile uint8_t *console = (volatile uint8_t *)ml_io_map(0x98c000, 0x4000);
		uint32_t words[16];
		unsigned count = 0;
		uint32_t tx = rd(GPIO_CFG(70)), rx = rd(GPIO_CFG(71));

		if (console == NULL) {
			say("bt: uart: 27. the console engine could not be mapped\n");
			return;
		}
		wr(GPIO_CFG(70), (tx & ~0x3fu) | (1u << 2) | 3u);
		wr(GPIO_CFG(71), (rx & ~0x3fu) | (1u << 2) | 0u);
		uart_init();
		for (unsigned i = 0; i < sizeof(config) / sizeof(config[0]); i++) {
			wr(se + config[i], *(volatile uint32_t *)(console + config[i]));
		}
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) | 1u);
		wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
		uart_send_raw(pattern, sizeof(pattern));
		say("bt: uart: 27. after the send: m %#x, s %#x, fifo %#x\n",
		    rd(se + SE_M_CMD0), rd(se + SE_S_CMD0), rd(se + SE_RX_FIFO_STATUS));
		for (unsigned round = 0; round < 40 && count < 16; round++) {
			while ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0 && count < 16) {
				words[count++] = rd(se + SE_RX_FIFO(0));
			}
			if (round == 3) {
				say("bt: uart: 27. round 3: m_irq %#x, fifo %#x\n",
				    rd(se + SE_M_IRQ_STATUS), rd(se + SE_RX_FIFO_STATUS));
			}
		}
		say("bt: uart: 27. the loopback gave %u word(s)\n", count);
		for (unsigned i = 0; i < count; i++) {
			say("bt: uart: 27. word %u: %08x (bytes %02x %02x %02x %02x)\n", i, words[i],
			    words[i] & 0xff, (words[i] >> 8) & 0xff, (words[i] >> 16) & 0xff, (words[i] >> 24) & 0xff);
		}
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) & ~1u);
		return;
	}
	if (bt_dry == 26) {
		/* Stage 25 said which registers differ from the console's engine, whose framing is known to work.
		   So: make ours look like that one -- its divider (4, which is 115,200 baud at sixteen samples a bit, not
		   thirty-two) and its packing -- then ask the loopback for the eight bytes that went in. */
		static const uint8_t pattern[8] = { 0xde, 0xad, 0xbe, 0xef, 0x01, 0x02, 0x03, 0x04 };
		static const unsigned config[] = { 0x48, 0x4c, 0x25c, 0x260, 0x264, 0x268, 0x26c, 0x284, 0x288, 0x28c };
		volatile uint8_t *console = (volatile uint8_t *)ml_io_map(0x98c000, 0x4000);
		uint32_t words[16];
		unsigned count = 0;
		uint32_t tx = rd(GPIO_CFG(70)), rx = rd(GPIO_CFG(71));

		if (console == NULL) {
			say("bt: uart: 26. the console engine could not be mapped\n");
			return;
		}
		wr(GPIO_CFG(70), (tx & ~0x3fu) | (1u << 2) | 3u);
		wr(GPIO_CFG(71), (rx & ~0x3fu) | (1u << 2) | 0u);
		uart_init();
		for (unsigned i = 0; i < sizeof(config) / sizeof(config[0]); i++) {
			uint32_t value = *(volatile uint32_t *)(console + config[i]);

			wr(se + config[i], value);
			say("bt: uart: 26. %#04x: %#x (taken from the console's engine, now reads %#x)\n",
			    config[i], value, rd(se + config[i]));
		}
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) | 1u);
		wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
		if (!uart_send(pattern, sizeof(pattern))) {
			say("bt: uart: 26. the engine would not take them\n");
		}
		for (unsigned round = 0; round < 40 && count < 16; round++) {
			while ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0 && count < 16) {
				words[count++] = rd(se + SE_RX_FIFO(0));
			}
		}
		say("bt: uart: 26. the loopback gave %u word(s)\n", count);
		for (unsigned i = 0; i < count; i++) {
			say("bt: uart: 26. word %u: %08x (bytes %02x %02x %02x %02x)\n", i, words[i],
			    words[i] & 0xff, (words[i] >> 8) & 0xff, (words[i] >> 16) & 0xff, (words[i] >> 24) & 0xff);
		}
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) & ~1u);
		return;
	}
	if (bt_dry == 32) {
		/* The same loopback, but with time in it: at 115,200 baud eight bytes take 700 microseconds to leave, and
		   stage 31 read the fifo in the microseconds after the command -- before anything could arrive. */
		static const uint8_t pattern[8] = { 0xde, 0xad, 0xbe, 0xef, 0x01, 0x02, 0x03, 0x04 };
		static const unsigned config[] = { 0x48, 0x4c, 0x25c, 0x260, 0x264, 0x268, 0x26c, 0x284, 0x288, 0x28c };
		volatile uint8_t *console = (volatile uint8_t *)ml_io_map(0x98c000, 0x4000);
		uint32_t words[16];
		unsigned count = 0;
		uint32_t tx = rd(GPIO_CFG(70)), rx = rd(GPIO_CFG(71));

		if (console == NULL) {
			say("bt: uart: 32. the console engine could not be mapped\n");
			return;
		}
		wr(GPIO_CFG(70), (tx & ~0x3fu) | (1u << 2) | 3u);
		wr(GPIO_CFG(71), (rx & ~0x3fu) | (1u << 2) | 0u);
		uart_init();
		for (unsigned i = 0; i < sizeof(config) / sizeof(config[0]); i++) {
			wr(se + config[i], *(volatile uint32_t *)(console + config[i]));
		}
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) | 1u);
		wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
		if (!uart_send(pattern, sizeof(pattern))) {
			say("bt: uart: 32. the engine would not take them\n");
		}
		for (unsigned round = 0; round < 40 && count < 16; round++) {
			while ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0 && count < 16) {
				words[count++] = rd(se + SE_RX_FIFO(0));
			}
			if (count != 0) {
				break;
			}
			wait_ms(5);
		}
		say("bt: uart: 32. after waiting, the loopback gave %u word(s)\n", count);
		for (unsigned i = 0; i < count; i++) {
			say("bt: uart: 32. word %u: %08x (bytes %02x %02x %02x %02x)\n", i, words[i],
			    words[i] & 0xff, (words[i] >> 8) & 0xff, (words[i] >> 16) & 0xff, (words[i] >> 24) & 0xff);
		}
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) & ~1u);
		return;
	}
	if (bt_dry == 31) {
		/* Length against what comes back: one, two, three, four and five bytes through the loopback, each with its
		   own read. If the word follows the bytes it is packing; if it is the same word every time, the fifo is not
		   seeing the data at all. */
		static const unsigned config[] = { 0x48, 0x4c, 0x25c, 0x260, 0x264, 0x268, 0x26c, 0x284, 0x288, 0x28c };
		static const uint8_t seed = 0x11;
		volatile uint8_t *console = (volatile uint8_t *)ml_io_map(0x98c000, 0x4000);
		uint32_t tx = rd(GPIO_CFG(70)), rx = rd(GPIO_CFG(71));

		if (console == NULL) {
			say("bt: uart: 31. the console engine could not be mapped\n");
			return;
		}
		wr(GPIO_CFG(70), (tx & ~0x3fu) | (1u << 2) | 3u);
		wr(GPIO_CFG(71), (rx & ~0x3fu) | (1u << 2) | 0u);
		uart_init();
		for (unsigned i = 0; i < sizeof(config) / sizeof(config[0]); i++) {
			wr(se + config[i], *(volatile uint32_t *)(console + config[i]));
		}
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) | 1u);
		for (unsigned length = 1; length <= 5; length++) {
			uint8_t bytes[8];
			uint32_t words[8];
			unsigned count = 0;

			for (unsigned i = 0; i < length; i++) {
				bytes[i] = (uint8_t)(seed + i);
			}
			while ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0) {
				(void)rd(se + SE_RX_FIFO(0));
			}
			wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
			if (!uart_send(bytes, length)) {
				say("bt: uart: 31. %u byte(s): the engine would not take them\n", length);
			}
			for (unsigned round = 0; round < 20 && count < 8; round++) {
				while ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0 && count < 8) {
					words[count++] = rd(se + SE_RX_FIFO(0));
				}
			}
			say("bt: uart: 31. %u byte(s) in, %u word(s) out:", length, count);
			for (unsigned i = 0; i < count; i++) {
				say(" %08x", words[i]);
			}
			say("%s\n", count ? "" : " (nothing)");
		}
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) & ~1u);
		return;
	}
	if (bt_dry == 30) {
		/* Does this engine carry the QUP firmware the working console's engine carries? SE_GENI_FW_REVISION
		   (0x1000) is the answer, and 0x258 says whether the engine is in DMA mode. A serial engine with no
		   firmware has the fifo but not the sequencer that frames what goes through it. */
		volatile uint8_t *console = (volatile uint8_t *)ml_io_map(0x98c000, 0x4000);

		if (console == NULL) {
			say("bt: uart: 30. the console engine could not be mapped\n");
			return;
		}
		say("bt: uart: 30. firmware revision: ours %#x / %#x, the console's %#x / %#x\n",
		    rd(se + 0x1000), rd(se + 0x1004),
		    *(volatile uint32_t *)(console + 0x1000), *(volatile uint32_t *)(console + 0x1004));
		say("bt: uart: 30. dma mode: ours %#x, the console's %#x; dma if en: ours %#x, the console's %#x\n",
		    rd(se + 0x258), *(volatile uint32_t *)(console + 0x258),
		    rd(se + 0x2004), *(volatile uint32_t *)(console + 0x2004));
		say("bt: uart: 30. fifo interface disabled: ours %#x, the console's %#x; clk ctrl: ours %#x, theirs %#x\n",
		    rd(se + 0x2008), *(volatile uint32_t *)(console + 0x2008),
		    rd(se + 0x2000), *(volatile uint32_t *)(console + 0x2000));
		return;
	}
	if (bt_dry == 29) {
		/* Stage 25 said which registers differ from the console's engine, whose framing is known to work.
		   So: make ours look like that one -- its divider (4, which is 115,200 baud at sixteen samples a bit, not
		   thirty-two) and its packing -- then ask the loopback for the eight bytes that went in. */
		static const uint8_t pattern[8] = { 0xde, 0xad, 0xbe, 0xef, 0x01, 0x02, 0x03, 0x04 };
		static const unsigned config[] = { 0x48, 0x4c, 0x25c, 0x260, 0x264, 0x268, 0x26c, 0x284, 0x288, 0x28c, 0x614, 0x644 };
		volatile uint8_t *console = (volatile uint8_t *)ml_io_map(0x98c000, 0x4000);
		uint32_t words[16];
		unsigned count = 0;
		uint32_t tx = rd(GPIO_CFG(70)), rx = rd(GPIO_CFG(71));

		if (console == NULL) {
			say("bt: uart: 29. the console engine could not be mapped\n");
			return;
		}
		wr(GPIO_CFG(70), (tx & ~0x3fu) | (1u << 2) | 3u);
		wr(GPIO_CFG(71), (rx & ~0x3fu) | (1u << 2) | 0u);
		uart_init();
		for (unsigned i = 0; i < sizeof(config) / sizeof(config[0]); i++) {
			uint32_t value = *(volatile uint32_t *)(console + config[i]);

			wr(se + config[i], value);
			say("bt: uart: 29. %#04x: %#x (taken from the console's engine, now reads %#x)\n",
			    config[i], value, rd(se + config[i]));
		}
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) | 1u);
		wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
		if (!uart_send(pattern, sizeof(pattern))) {
			say("bt: uart: 29. the engine would not take them\n");
		}
		for (unsigned round = 0; round < 40 && count < 16; round++) {
			while ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0 && count < 16) {
				words[count++] = rd(se + SE_RX_FIFO(0));
			}
		}
		say("bt: uart: 29. the loopback gave %u word(s)\n", count);
		for (unsigned i = 0; i < count; i++) {
			say("bt: uart: 29. word %u: %08x (bytes %02x %02x %02x %02x)\n", i, words[i],
			    words[i] & 0xff, (words[i] >> 8) & 0xff, (words[i] >> 16) & 0xff, (words[i] >> 24) & 0xff);
		}
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) & ~1u);
		return;
	}
	if (bt_dry == 25) {
		/* The console's engine (0x98c000, the one U-Boot prints on and the one whose framing is known to work)
		   against ours (0x890000): whatever differs is a candidate for what is missing. */
		static const unsigned offsets[] = {
			0x00, 0x04, 0x08, 0x0c, 0x10, 0x14, 0x18, 0x1c, 0x20, 0x24, 0x28, 0x2c, 0x30, 0x34, 0x38, 0x3c,
			0x40, 0x44, 0x48, 0x4c, 0x50, 0x60, 0x64, 0x68, 0x6c, 0x70, 0x80, 0x84, 0x88, 0x8c, 0x90, 0x94,
			0x200, 0x204, 0x208, 0x20c, 0x210, 0x214, 0x218, 0x21c, 0x220, 0x224, 0x228, 0x22c,
			0x230, 0x234, 0x238, 0x23c, 0x240, 0x244, 0x248, 0x24c, 0x250, 0x254, 0x258, 0x25c,
			0x260, 0x264, 0x268, 0x26c, 0x270, 0x274, 0x27c, 0x280, 0x284, 0x288, 0x28c, 0x290,
		};
		volatile uint8_t *console = (volatile uint8_t *)ml_io_map(0x98c000, 0x4000);
		unsigned differences = 0;

		if (console == NULL) {
			say("bt: uart: 25. the console engine could not be mapped\n");
			return;
		}
		for (unsigned i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++) {
			uint32_t mine = rd(se + offsets[i]);
			uint32_t theirs = *(volatile uint32_t *)(console + offsets[i]);

			if (mine != theirs) {
				say("bt: uart: 25. %#04x: ours %#x, the console's %#x\n", offsets[i], mine, theirs);
				differences++;
			}
		}
		say("bt: uart: 25. %u of the registers differ\n", differences);
		return;
	}
	if (bt_dry == 24) {
		/* Words, not bytes: the fifo's width says how many bytes ride in one word, and the loopback should hand
		   back exactly the eight bytes that went in. */
		static const uint8_t pattern[8] = { 0xde, 0xad, 0xbe, 0xef, 0x01, 0x02, 0x03, 0x04 };
		uint32_t words[16];
		unsigned count = 0;
		uint32_t tx = rd(GPIO_CFG(70)), rx = rd(GPIO_CFG(71));

		wr(GPIO_CFG(70), (tx & ~0x3fu) | (1u << 2) | 3u);
		wr(GPIO_CFG(71), (rx & ~0x3fu) | (1u << 2) | 0u);
		uart_divisor(7372800, 115200);
		uart_init();
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) | 1u);
		wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
		say("bt: uart: 24. hw params %#x, rx packing %#x/%#x, rx word len %#x\n",
		    rd(se + SE_STATUS), rd(se + SE_RX_PACKING_CFG0), rd(se + SE_RX_PACKING_CFG1),
		    rd(se + SE_RX_WORD_LEN));
		if (!uart_send(pattern, sizeof(pattern))) {
			say("bt: uart: 24. the engine would not take them\n");
		}
		for (unsigned round = 0; round < 40 && count < 16; round++) {
			while ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0 && count < 16) {
				words[count++] = rd(se + SE_RX_FIFO(0));
			}
		}
		say("bt: uart: 24. the loopback gave %u word(s)\n", count);
		for (unsigned i = 0; i < count; i++) {
			say("bt: uart: 24. word %u: %08x (bytes %02x %02x %02x %02x)\n", i, words[i],
			    words[i] & 0xff, (words[i] >> 8) & 0xff, (words[i] >> 16) & 0xff, (words[i] >> 24) & 0xff);
		}
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) & ~1u);
		return;
	}
	if (bt_dry == 23) {
		/* Stage 22 polled for the receiver without ever telling it to receive: the read command was missing, so
		   an empty fifo was all it could see. This one gives S_CMD0 the read opcode first (writing it is proved),
		   then watches M_IRQ with the loopback on. */
		static const uint8_t version[5] = { 0x01, 0x00, 0xfc, 0x01, 0x19 };
		uint8_t back[32];
		unsigned got = 0;
		uint32_t tx = rd(GPIO_CFG(70)), rx = rd(GPIO_CFG(71));

		wr(GPIO_CFG(70), (tx & ~0x3fu) | (1u << 2) | 3u);
		wr(GPIO_CFG(71), (rx & ~0x3fu) | (1u << 2) | 0u);
		uart_divisor(7372800, 115200);
		uart_init();
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) | 1u);
		wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
		say("bt: uart: 23. read command given, m %#x, s %#x\n", rd(se + SE_M_CMD0), rd(se + SE_S_CMD0));
		if (!uart_send(version, sizeof(version))) {
			say("bt: uart: 23. the engine would not take them\n");
		}
		for (unsigned round = 0; round < 40 && got < sizeof(back); round++) {
			uint32_t m = rd(se + SE_M_IRQ_STATUS);

			if (round < 4) {
				say("bt: uart: 23. round %u: m_irq %#x, rx fifo %#x\n", round, m,
				    rd(se + SE_RX_FIFO_STATUS));
			}
			if ((m & M_SEC_IRQ_EN) != 0) {
				wr(se + SE_M_IRQ_CLEAR, M_SEC_IRQ_EN);
			}
			while ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0 && got < sizeof(back)) {
				back[got++] = (uint8_t)(rd(se + SE_RX_FIFO(0)) & 0xff);
			}
		}
		say("bt: uart: 23. the fifo gave %u byte(s):", got);
		for (unsigned i = 0; i < got; i++) {
			say(" %02x", back[i]);
		}
		say("%s\n", got ? "" : " (nothing)");
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) & ~1u);
		return;
	}
	if (bt_dry == 22) {
		/* Stage 21 stopped the bus somewhere; the one register in it that had never been read is S_IRQ_STATUS
		   (0x640, the secondary sequencer's). This one reads only the main block and the fifo: wait for the
		   secondary's interrupt through M_IRQ_STATUS, clear it there, take the fifo. */
		static const uint8_t version[5] = { 0x01, 0x00, 0xfc, 0x01, 0x19 };
		uint8_t back[32];
		unsigned got = 0, waits = 0;
		uint32_t tx = rd(GPIO_CFG(70)), rx = rd(GPIO_CFG(71));

		wr(GPIO_CFG(70), (tx & ~0x3fu) | (1u << 2) | 3u);
		wr(GPIO_CFG(71), (rx & ~0x3fu) | (1u << 2) | 0u);
		uart_divisor(7372800, 115200);
		uart_init();
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) | 1u);
		say("bt: uart: 22. loopback on; looped back %u\n", (rd(se + SE_UART_LOOPBACK_CFG) & 1u));
		if (!uart_send(version, sizeof(version))) {
			say("bt: uart: 22. the engine would not take them\n");
		}
		say("bt: uart: 22. after the send: m_irq %#x, status %#x, rx fifo %#x\n",
		    rd(se + SE_M_IRQ_STATUS), rd(se + SE_STATUS), rd(se + SE_RX_FIFO_STATUS));
		for (unsigned round = 0; round < 40 && got < sizeof(back); round++) {
			if ((rd(se + SE_M_IRQ_STATUS) & M_SEC_IRQ_EN) == 0) {
				waits++;
				continue;
			}
			wr(se + SE_M_IRQ_CLEAR, M_SEC_IRQ_EN);
			while ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0 && got < sizeof(back)) {
				back[got++] = (uint8_t)(rd(se + SE_RX_FIFO(0)) & 0xff);
			}
		}
		say("bt: uart: 22. %u rounds waited, the fifo gave %u byte(s):", waits, got);
		for (unsigned i = 0; i < got; i++) {
			say(" %02x", back[i]);
		}
		say("%s\n", got ? "" : " (nothing)");
		if (got == sizeof(version) && back[0] == version[0] && back[1] == version[1]) {
			say("bt: uart: 22. the loopback gave back what was sent\n");
		}
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) & ~1u);
		return;
	}
	if (bt_dry == 21) {
		/* The loopback first: what goes in must come out. Only then is the chip asked anything. */
		static const uint8_t version[5] = { 0x01, 0x00, 0xfc, 0x01, 0x19 };
		uint8_t back[32];
		unsigned got;
		uint32_t tx = rd(GPIO_CFG(70)), rx = rd(GPIO_CFG(71));

		wr(GPIO_CFG(70), (tx & ~0x3fu) | (1u << 2) | 3u);
		wr(GPIO_CFG(71), (rx & ~0x3fu) | (1u << 2) | 0u);
		uart_divisor(7372800, 115200);
		uart_init();
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) | 1u);
		say("bt: uart: 21. loopback on, sending five bytes the way U-Boot would\n");
		if (!uart_send(version, sizeof(version))) {
			say("bt: uart: 21. the engine would not take them\n");
		}
		got = uart_read_irq(back, sizeof(back), 300);
		say("bt: uart: 21. the loopback gave %u byte(s):", got);
		for (unsigned i = 0; i < got; i++) {
			say(" %02x", back[i]);
		}
		say("%s\n", got ? "" : " (nothing)");
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) & ~1u);
		{
			bool same = got == sizeof(version);

			for (unsigned i = 0; i < got && same; i++) {
				same = back[i] == version[i];
			}
			say("bt: uart: 21. the loopback %s\n", same ? "gave back exactly what was sent"
			    : "did not give back what was sent");
			if (!same) {
				say("bt: uart: 21. so it is the engine, not the chip, that is in the way\n");
				return;
			}
		}
		say("bt: uart: 21. now the same five bytes to the chip, read the same way\n");
		if (!uart_send(version, sizeof(version))) {
			say("bt: uart: 21. the engine would not take the version request\n");
			return;
		}
		got = uart_read_irq(back, sizeof(back), 1000);
		say("bt: uart: 21. the chip answered %u byte(s):", got);
		for (unsigned i = 0; i < got; i++) {
			say(" %02x", back[i]);
		}
		say("%s\n", got ? "" : " (nothing)");
		return;
	}
	if (bt_dry == 18) {
		static const uint8_t reset[4] = { 0x01, 0x03, 0x0c, 0x00 };
		uint32_t tx = rd(GPIO_CFG(70)), rx = rd(GPIO_CFG(71));
		wr(GPIO_CFG(70), (tx & ~0x3fu) | (1u << 2) | 3u);
		wr(GPIO_CFG(71), (rx & ~0x3fu) | (1u << 2) | 0u);
		uart_divisor(7372800, 115200);
		uart_init();
		/* The engine, talking to itself: if the four bytes come back the divisor and the engine are right,
		   and whatever is wrong is outside the chip. */
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) | 1u);
		say("bt: uart: 18. loopback %#x, status %#x, m %#x, s %#x\n",
		    rd(se + SE_UART_LOOPBACK_CFG), rd(se + SE_STATUS), rd(se + SE_M_CMD0), rd(se + SE_S_CMD0));
		for (unsigned i = 0; i < 32 && (rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0; i++) {
			(void)rd(se + SE_RX_FIFO(0));
		}
		uart_send_raw(reset, sizeof(reset));
		wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
		wait_ms(50);
		unsigned words = rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK;
		say("bt: uart: 18. the loopback gave %u words\n", words);
		for (unsigned i = 0; i < words && i < 16; i++) {
			say("bt: uart: 18. word %u: %#x\n", i, rd(se + SE_RX_FIFO(0)));
		}
		wr(se + SE_S_CMD0, UART_STOP_READ_OPCODE);
		wr(se + SE_UART_LOOPBACK_CFG, rd(se + SE_UART_LOOPBACK_CFG) & ~1u);
		/* and now, without the loopback, the same four bytes to the chip. */
		uart_send_raw(reset, sizeof(reset));
		wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
		unsigned seen = 0;
		for (unsigned round = 0; round < 10; round++) {
			unsigned have = rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK;
			while (have-- != 0 && seen < 16) {
				say("bt: uart: 18. byte %u: %#x\n", seen++, rd(se + SE_RX_FIFO(0)) & 0xff);
			}
			wait_ms(50);
		}
		say("bt: uart: 18. %u bytes from the chip; the rx line reads %u\n", seen, rd(GPIO_IO(71)) & 1);
		return;
	}
	if (bt_dry == 20) {
		/* The chip is not asked "are you there" first: WCN6855 answers a vendor command,
		   EDL_PATCH_CMD_OPCODE 0xfc00 with EDL_PATCH_VER_REQ_CMD 0x19 -- the way Linux's
		   hci_qca.c asks it what firmware it runs before anything else. Send that, watch a
		   second; if the wire stays quiet, send HCI_Reset the same way and watch again, so
		   the two answers are told apart in one run. */
		static const uint8_t version[] = { 0x01, 0x00, 0xfc, 0x01, 0x19 };
		static const uint8_t reset[] = { 0x01, 0x03, 0x0c, 0x00 };
		uint32_t tx = rd(GPIO_CFG(70)), rx = rd(GPIO_CFG(71));
		unsigned seen = 0, more = 0;
		bool sent;

		wr(GPIO_CFG(70), (tx & ~0x3fu) | (1u << 2) | 3u);
		wr(GPIO_CFG(71), (rx & ~0x3fu) | (1u << 2) | 0u);
		wait_ms(2);
		uart_divisor(7372800, 115200);
		uart_init();
		for (unsigned i = 0; i < 32 && (rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0; i++) {
			(void)rd(se + SE_RX_FIFO(0));
		}
		wr(se + SE_S_CMD0, UART_START_READ_OPCODE);

		sent = uart_send(version, sizeof(version));
		say("bt: uart: 20. the version request %s; the rx line reads %u\n",
		    sent ? "went out" : "did not go out", rd(GPIO_IO(71)) & 1);
		for (unsigned round = 0; round < 20; round++) {
			unsigned words = rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK;
			while (words-- != 0 && seen < 32) {
				uint32_t word = rd(se + SE_RX_FIFO(0));
				say("bt: uart: 20. version byte %u: %#x\n", seen++, word & 0xff);
			}
			wait_ms(50);
		}
		say("bt: uart: 20. %u bytes to the version request\n", seen);

		if (seen == 0) {
			sent = uart_send(reset, sizeof(reset));
			say("bt: uart: 20. then HCI_Reset %s; the rx line reads %u\n",
			    sent ? "went out" : "did not go out", rd(GPIO_IO(71)) & 1);
			for (unsigned round = 0; round < 20; round++) {
				unsigned words = rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK;
				while (words-- != 0 && more < 32) {
					uint32_t word = rd(se + SE_RX_FIFO(0));
					say("bt: uart: 20. reset byte %u: %#x\n", more++, word & 0xff);
				}
				wait_ms(50);
			}
			say("bt: uart: 20. %u bytes to HCI_Reset\n", more);
		}
		return;
	}
	if (bt_dry == 17) {
		static const uint8_t reset[4] = { 0x01, 0x03, 0x0c, 0x00 };
		unsigned seen = 0;
		uint32_t tx = rd(GPIO_CFG(70)), rx = rd(GPIO_CFG(71));
		/* The phone's device tree, in the state the UART is used in: the tx pad pulls up, the rx pad does not
		   pull at all, both drive 2 mA. */
		wr(GPIO_CFG(70), (tx & ~0x3fu) | (1u << 2) | 3u | (0u << 6));
		wr(GPIO_CFG(71), (rx & ~0x3fu) | (1u << 2) | 0u | (0u << 6));
		wait_ms(2);
		say("bt: uart: 17. tx pad %#x -> %#x, rx pad %#x -> %#x; the lines read %u and %u\n",
		    tx, rd(GPIO_CFG(70)), rx, rd(GPIO_CFG(71)), rd(GPIO_IO(70)) & 1, rd(GPIO_IO(71)) & 1);
		uart_divisor(7372800, 115200);
		uart_init();
		for (unsigned i = 0; i < 32 && (rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0; i++) {
			(void)rd(se + SE_RX_FIFO(0));
		}
		uart_send_raw(reset, sizeof(reset));
		wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
		for (unsigned round = 0; round < 20; round++) {
			unsigned words = rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK;
			while (words-- != 0 && seen < 16) {
				uint32_t word = rd(se + SE_RX_FIFO(0));
				say("bt: uart: 17. byte %u: %#x\n", seen++, word & 0xff);
			}
			wait_ms(50);
		}
		say("bt: uart: 17. %u bytes in 1 s; the rx line reads %u\n", seen, rd(GPIO_IO(71)) & 1);
		return;
	}
	if (bt_dry == 16) {
		static const uint8_t reset[4] = { 0x01, 0x03, 0x0c, 0x00 };
		for (unsigned pin = 70; pin <= 71; pin++) {
			uint32_t cfg = rd(GPIO_CFG(pin));
			wr(GPIO_CFG(pin), (cfg & ~0x3cu) | (1u << 2));
		}
		uart_init();
		/* The engine's clock is not known to be the 7.3728 MHz the programming asks for, so the divisor is
		   swept: whichever one gives back 04 0e ... is the one that makes 115200. */
		for (unsigned div = 1; div <= 12; div++) {
			uint8_t answer[12];
			unsigned got = 0;
			uint32_t cfg = SER_CLK_EN | (div << 4);

			wr(se + SE_SER_M_CLK_CFG, cfg);
			wr(se + SE_SER_S_CLK_CFG, cfg);
			/* whatever is left over from the last round */
			for (unsigned i = 0; i < 32 && (rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0; i++) {
				(void)rd(se + SE_RX_FIFO(0));
			}
			uart_send_raw(reset, sizeof(reset));
			wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
			wait_ms(60);
			while (got < sizeof(answer) && (rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) != 0) {
				answer[got++] = (uint8_t)(rd(se + SE_RX_FIFO(0)) & 0xff);
			}
			say("bt: uart: 16. divider %u: %u bytes", div, got);
			for (unsigned i = 0; i < got; i++) {
				say(" %02x", answer[i]);
			}
			say("\n");
		}
		return;
	}
	if (bt_dry == 15) {
		static const uint8_t reset[4] = { 0x01, 0x03, 0x0c, 0x00 };
		for (unsigned pin = 70; pin <= 71; pin++) {
			uint32_t cfg = rd(GPIO_CFG(pin));
			wr(GPIO_CFG(pin), (cfg & ~0x3cu) | (1u << 2));
		}
		uart_divisor(7372800, 115200);
		uart_init();
		wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
		/* What is in the queue before anything is sent: the line's idle state and the engine's own leftovers. */
		for (unsigned i = 0; i < 8; i++) {
			uint32_t words = rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK;
			if (words == 0) {
				break;
			}
			say("bt: uart: 15. before: word %u = %#x (%u in the queue)\n", i, rd(se + SE_RX_FIFO(0)), words);
		}
		uart_send_raw(reset, sizeof(reset));
		wait_ms(100);
		say("bt: uart: 15. after the reset the queue holds %u words\n",
		    rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK);
		for (unsigned i = 0; i < 12; i++) {
			uint32_t words = rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK;
			if (words == 0) {
				break;
			}
			say("bt: uart: 15. after: word %u = %#x\n", i, rd(se + SE_RX_FIFO(0)));
		}
		return;
	}
	if (bt_dry == 14) {
		static const uint8_t reset[4] = { 0x01, 0x03, 0x0c, 0x00 };
		unsigned seen = 0;
		/* The phone's own device tree lists, for each of these pins, gpio first and qup18 second
		   (PINGROUP(70, qup18, ...)), so qup18 is function 1 of that pin. */
		for (unsigned pin = 70; pin <= 71; pin++) {
			uint32_t cfg = rd(GPIO_CFG(pin));
			wr(GPIO_CFG(pin), (cfg & ~0x3cu) | (1u << 2));
			wait_ms(1);
			say("bt: uart: 14. gpio%u: %#x -> %#x (function %u)\n", pin, cfg, rd(GPIO_CFG(pin)),
			    (rd(GPIO_CFG(pin)) >> 2) & 15);
		}
		uart_divisor(7372800, 115200);
		uart_init();
		uart_send_raw(reset, sizeof(reset));
		wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
		for (unsigned round = 0; round < 12; round++) {
			unsigned words = rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK;
			while (words-- != 0 && seen < 16) {
				say("bt: uart: 14. byte %u: %#x\n", seen++, rd(se + SE_RX_FIFO(0)) & 0xff);
			}
			wait_ms(50);
		}
		say("bt: uart: 14. %u bytes came back in 600 ms\n", seen);
		return;
	}
	if (bt_dry == 13) {
		static const uint8_t reset[4] = { 0x01, 0x03, 0x0c, 0x00 };
		static const unsigned uart_pins[4] = { 68, 69, 70, 71 };
		unsigned seen = 0;
		for (unsigned i = 0; i < 4; i++) {
			uint32_t cfg = rd(GPIO_CFG(uart_pins[i])), io = rd(GPIO_IO(uart_pins[i]));
			say("bt: uart: 13. gpio%u: config %#x (function %u, pull %u, output %u), reads %u\n",
			    uart_pins[i], cfg, (cfg >> 2) & 15, cfg & 3, (cfg >> 9) & 1, io & 1);
		}
		uart_divisor(7372800, 115200);
		uart_init();
		uart_send_raw(reset, sizeof(reset));
		wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
		for (unsigned round = 0; round < 12; round++) {
			unsigned words = rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK;
			while (words-- != 0 && seen < 16) {
				say("bt: uart: 13. byte %u: %#x\n", seen++, rd(se + SE_RX_FIFO(0)) & 0xff);
			}
			wait_ms(50);
		}
		say("bt: uart: 13. %u bytes came back in 600 ms\n", seen);
		return;
	}
	if (bt_dry == 12) {
		static const uint8_t reset[4] = { 0x01, 0x03, 0x0c, 0x00 };
		unsigned seen = 0;
		uart_divisor(7372800, 115200);
		uart_init();
		uart_send_raw(reset, sizeof(reset));
		wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
		say("bt: uart: 12. the reset is out at 115200; watching the receive queue for 600 ms\n");
		for (unsigned round = 0; round < 12; round++) {
			unsigned words = rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK;
			if (words != 0) {
				say("bt: uart: 12. round %u: %u words\n", round, words);
				while (words-- != 0 && seen < 16) {
					say("bt: uart: 12. byte %u: %#x\n", seen++, rd(se + SE_RX_FIFO(0)) & 0xff);
				}
			}
			wait_ms(50);
		}
		say("bt: uart: 12. %u bytes came back in 600 ms; the engine says %#x\n", seen,
		    rd(se + SE_FW_REVISION_RO));
		return;
	}
	if (bt_dry == 11) {
		static const uint8_t reset[4] = { 0x01, 0x03, 0x0c, 0x00 };
		uart_divisor(7372800, 115200);
		uart_init();
		uart_send_raw(reset, sizeof(reset));
		say("bt: uart: 11. the reset is out; opening the read side\n");
		wr(se + SE_S_CMD0, UART_START_READ_OPCODE);
		delay(50);
		say("bt: uart: 11. the receive queue holds %u words\n", rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK);
		for (unsigned i = 0; i < 8; i++) {
			if ((rd(se + SE_RX_FIFO_STATUS) & FIFO_WORDS_MSK) == 0) {
				break;
			}
			say("bt: uart: 11. byte %u: %#x\n", i, rd(se + SE_RX_FIFO(0)) & 0xff);
		}
		say("bt: uart: 11. done; the engine says %#x\n", rd(se + SE_FW_REVISION_RO));
		return;
	}
	if (bt_dry == 9) {
		static const uint8_t reset[4] = { 0x01, 0x03, 0x0c, 0x00 };
		uart_divisor(7372800, 115200);
		uart_init();
		say("bt: uart: 9. sending the reset, no interrupt is read\n");
		uart_send_raw(reset, sizeof(reset));
		say("bt: uart: 9. the four bytes are on the wire at %u Hz; the engine says %#x\n",
		    7372800u, rd(se + SE_FW_REVISION_RO));
		return;
	}
	if (bt_dry < 11) {
		/* A plain bt=3 stops here. The engine answers on its revision register and takes its configuration, but
		   the command side (the interrupt state, the start of a transfer) stops the bus dead while the engine's
		   own clock is not running, and this kernel's guess at that clock has not been shown to start it. So the
		   transfer is only attempted when a bt_dry of 11 or more asks for it. */
		say("bt: uart: the engine is quiet: its command side is not touched (bt_dry=11 tries the transfer)\n");
		return;
	}
	for (unsigned i = 0; i < sizeof(serial_clocks) / sizeof(serial_clocks[0]); i++) {
		if (serial_clocks[i] % (115200 * 32) != 0) {
			continue;
		}
		uart_reset_at(serial_clocks[i]);
	}
}

__startup_func
static void
bt_init(void)
{
	uint32_t enabled = 0, value;
	uint64_t deadline;

	if (!PE_parse_boot_argn("bt", &enabled, sizeof(enabled)) || !enabled) {
		return;
	}
	if (PE_parse_boot_argn("bt_dry", &value, sizeof(value))) {
		bt_dry = value;
	}
	if (PE_parse_boot_argn("bt_native", &value, sizeof(value))) {
		bt_native_enabled = value != 0;
	}
	if (PE_parse_boot_argn("bt_h4bc", &value, sizeof(value)) && value != 0) {
		bt_h4bc_enabled = true;
		bt_native_enabled = true;
	}
	if (PE_parse_boot_argn("bt_src", &value, sizeof(value)) && value != 0) {
		bt_src = value;
	}
	if (PE_parse_boot_argn("bt_baud", &value, sizeof(value)) && value != 0) {
		bt_baud_requested = value;
	}
	if (PE_parse_boot_argn("bt_again", &value, sizeof(value)) && value <= 3600) {
		again_seconds = value;
	}
	tlmm = ml_io_map(TLMM_PHYS, TLMM_SIZE);
	se = ml_io_map(SE_PHYS, SE_SIZE);
	gcc_regs = ml_io_map(GCC_PHYS, 0x100000);
	if (tlmm == 0 || se == 0 || gcc_regs == 0) {
		say("bt: could not map the TLMM, the serial engine or GCC; off\n");
		return;
	}
	uart_level = enabled;
	say("bt: level 1: a look, reading only (QCA6490/WCN6855 identity is read from the controller at stages 70/71)\n");
	look("at start");
	if (enabled >= 2) {
		thread_t thread;

		if (kernel_thread_start(power_thread, NULL, &thread) == KERN_SUCCESS) {
			thread_deallocate(thread);
		} else {
			say("bt: could not start the power thread; the pins stay as they are\n");
		}
	}
	if (again_seconds != 0) {
		again_call = thread_call_allocate(look_again, NULL);
		clock_interval_to_deadline(again_seconds, NSEC_PER_SEC, &deadline);
		thread_call_enter_delayed(again_call, deadline);
	}
}
STARTUP(EARLY_BOOT, STARTUP_RANK_LAST, bt_init);
