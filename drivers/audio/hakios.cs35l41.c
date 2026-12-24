/*
 * mars's speaker amplifiers: two Cirrus Logic CS35L41 on qupv3_se8_i2c.
 *
 * The phone is the Xiaomi 11 Pro (mars, SM8350).  Its audio overlay disables the whole WSA path
 * (qcom,wsa-max-devs = <0>, &wsa_macro status = "disabled"), and mars-sm8350.dtsi puts the two
 * amplifiers on the eighth serial engine's I2C bus:
 *
 *   cs35l41@40  "RCV"    reset-gpios <&tlmm 15 0>  interrupts <44 8>   cirrus,is-mars-pa
 *   cs35l41@42  right    reset-gpios <&tlmm 15 0>  interrupts <116 8>  cirrus,right-channel-amp
 *
 * Both share the reset line (TLMM GPIO 15); each has its own interrupt (44 and 116, level low).
 * The bus is qupv3_se8_i2c: GPIO 36 data, GPIO 37 clock, function "qup8" (lahaina-pinctrl.dtsi,
 * qupv3_se8_i2c_active).  There is no QUP I2C driver here, so the bus is driven by hand on those
 * two pins, as hakios.speaker.c drives redwood's; the pins are put back as they were found after
 * every transaction.
 *
 * The chips speak the CS35L41 register protocol: a 32-bit register address and a 32-bit value,
 * both big-endian (techpack/audio/asoc/codecs/cs35l41/cs35l41-i2c.c: reg_bits 32, val_bits 32,
 * REGMAP_ENDIAN_BIG, reg_stride 4).  The addresses, bit fields and errata below are the vendor
 * driver's (cs35l41.h, cs35l41.c); the register values that depend on this board's device tree
 * are mars-sm8350.dtsi's: 4 A peak, 1000 nH, 15 uF boost (the driver derives the boost registers
 * from them), 48 kHz, 16-bit samples in two 32-bit I2S slots.
 *
 * The supplies the binding names (VA-supply, VP-supply) are absent from the mars nodes; the
 * rails are board rails that are already up, so nothing here switches a regulator.
 *
 * What this file now does: the OTP unpack is cs35l41_otp_unpack's, whole -- the 32 OTP words read from
 * the chip, the packed fields of cs35l41-tables.c's map for its OTP id written into the trim registers
 * between the test key's unlock and lock -- and the DSP image is loaded and the HALO core released the way
 * wm_adsp.c does it: the WMFW's packed PM/XM/YM blocks, the firmware id and algorithm table read back from
 * the unpacked XM window, the WMDR coefficients, then rates, stream arbiter, MPU and HALO_CORE_EN.  The
 * .wmfw/.bin files are the phone's (vendor-root/firmware); a failed step leaves the core off and is logged.
 */
#include <kern/clock.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include <sys/systm.h>
#include <sys/hakios.audio.h>

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern void loader_log_putc(char c);

#define TLMM_PHYS               0x0f100000UL
#define TLMM_SIZE               0x100000UL
#define GPIO_CFG(n)             (tlmm + 0x1000UL * (n))         /* [1:0] pull, [5:2] function, [8:6] drive, [9] output */
#define GPIO_IO(n)              (tlmm + 0x1000UL * (n) + 4)     /* bit 0 in, bit 1 out */
#define CFG_PULL_UP             3
#define CFG_OUTPUT              (1u << 9)

#define PIN_SDA                 36      /* qupv3_se8_i2c: data, then clock (lahaina-pinctrl.dtsi) */
#define PIN_SCL                 37
#define PIN_RESET               15      /* both amps' reset-gpios */

#define AMP_RCV                 0x40    /* cs35l41@40, sound-name-prefix "RCV" */
#define AMP_RIGHT               0x42    /* cs35l41@42, cirrus,right-channel-amp */
#define AMP_IRQ_RCV             44      /* cs35l41@40 interrupts <44 8> */
#define AMP_IRQ_RIGHT           116     /* cs35l41@42 interrupts <116 8> */

/* cs35l41.h */
#define CS35L41_DEVID                   0x00000000
#define CS35L41_REVID                   0x00000004
#define CS35L41_FABID                   0x00000008
#define CS35L41_RELID                   0x0000000C
#define CS35L41_TEST_KEY_CTL            0x00000040
#define CS35L41_OTPID                   0x00000010
#define CS35L41_OTP_MEM0                0x00000400
#define CS35L41_OTP_SIZE_WORDS          32
#define CS35L41_PWR_CTRL1               0x00002014
#define CS35L41_PWR_CTRL2               0x00002018
#define CS35L41_PWR_CTRL3               0x0000201C
#define CS35L41_AMP_OUT_MUTE            0x00002024
#define CS35L41_AMP_DIG_VOL_CTRL        0x00006000
#define CS35L41_AMP_EN_MASK             0x00000001      /* PWR_CTRL2 bit 0, DAPM "Main AMP" */
#define CS35L41_PWR_CTRL2_AMP_BOOST     0x00000021u     /* bit 0 AMP_EN, bits 5:4 BST_EN = 2 */
#define CS35L41_PWR_CTRL2_MONITORS      0x00003700u     /* bits 8,9,10,12,13: VPMON, VBSTMON, TEMPMON, VMON, IMON */
#define CS35L41_PWR_CTRL3_CLASSH        0x00000010u     /* bit 4, DAPM "CLASS H" (cs35l41_dapm_widgets) */
/* AUDIT 2026-12-03: DRE, the one speaker-path bit both vendor and upstream set and this file
 * never has.  cs35l41.c dre_ctrl is SOC_DAPM_SINGLE("Switch", CS35L41_PWR_CTRL3, 20, 1, 0),
 * so Linux writes PWR_CTRL3 bit 20 when the "DRE Switch" control on Android's speaker path is
 * on; the chip's reset default (cs35l41-tables.c: 0x01000010) leaves it clear.  In both audio
 * maps "DRE" hangs off "CLASS H" and feeds "Main AMP". */
#define CS35L41_PWR_CTRL3_DRE           0x00100000u     /* bit 20, DAPM "DRE" (cs35l41.c dre_ctrl) */
#define CS35L41_PLL_CLK_CTRL            0x00002C04
#define CS35L41_GLOBAL_CLK_CTRL         0x00002C0C
#define CS35L41_TST_FS_MON0             0x00002D10
#define CS35L41_FS2_WINDOW_MASK         0x00FFF800u
#define CS35L41_FS2_WINDOW_SHIFT        12
#define CS35L41_BSTCVRT_DCM_CTRL        0x0000381C
#define CS35L41_BSTCVRT_PEAK_CUR        0x00003808
#define CS35L41_BSTCVRT_COEFF           0x00003810
#define CS35L41_BSTCVRT_SLOPE_LBST      0x00003814
#define CS35L41_DTEMP_WARN_THLD         0x00004220
#define CS35L41_GPIO2_CTRL1             0x0001100C
#define CS35L41_GPIO_PAD_CONTROL        0x0000242C
#define CS35L41_SP_HIZ_CTRL             0x0000480C
#define CS35L41_VIMON_SPKMON_RESYNC     0x00004100
#define CS35L41_VPVBST_FS_SEL           0x00004400
#define CS35L41_SP_FORMAT               0x00004808
#define CS35L41_SP_ENABLES              0x00004800
#define CS35L41_ASP_RX1_EN              (1u << 16)     /* DAPM AIF_IN "ASPRX1" */
#define CS35L41_ASP_RX2_EN              (1u << 17)     /* DAPM AIF_IN "ASPRX2" */
#define CS35L41_DAC_PCM1_SRC            0x00004C00      /* "PCM Source": None 0x00, ASP 0x08, DSP 0x32 */
#define CS35L41_ASP_TX1_SRC             0x00004C20
#define CS35L41_ASP_TX2_SRC             0x00004C24
#define CS35L41_DSP1_RX2_SRC            0x00004C44
#define CS35L41_ASP_SOURCE_MASK         0x0000007F
#define CS35L41_INPUT_SRC_ASPRX1        0x08
#define CS35L41_INPUT_SRC_ASPRX2        0x09
#define CS35L41_INPUT_DSP_TX1           0x32
#define CS35L41_AMP_GAIN_CTRL           0x00006C04
#define CS35L41_AMP_GAIN_MASK           (0x1Fu << 5)
#define CS35L41_SP_FRAME_RX_SLOT        0x00004820
#define CS35L41_SP_RX_WL                0x00004840
#define CS35L41_SP_TX_WL                0x00004830      /* cs35l41.h; ASPTX word length, reset 0x18 */
#define CS35L41_ASP_TX_WL_MASK          0x0000003F
#define CS35L41_ASP_CONTROL4            0x00004854
#define CS35L41_VPBR_CFG                0x00006404
#define CS35L41_OTP_TRIM_30             0x00007418
#define CS35L41_IRQ1_STATUS1            0x00010010
#define CS35L41_IRQ1_STATUS2            0x00010014
#define CS35L41_IRQ1_STATUS3            0x00010018
#define CS35L41_IRQ1_STATUS4            0x0001001C
#define CS35L41_IRQ1_MASK1              0x00010110
#define CS35L41_IRQ1_MASK2              0x00010114
#define CS35L41_IRQ2_STATUS2            0x00010814
#define CS35L41_IRQ2_MASK2              0x00010914
#define CS35L41_IRQ1_DB3                0x00010318
#define CS35L41_IRQ2_DB3                0x00010B18
#define CS35L41_DSP_MBOX_2              0x00013004      /* CSPL_MBOX_STS */
#define CS35L41_DSP_VIRT1_MBOX_1        0x00013020      /* CSPL_MBOX_CMD_DRV */
#define CS35L41_DSP_VIRT2_MBOX_1        0x00013040      /* CSPL_MBOX_CMD_FW */
#define CS35L41_MBOX_DRV_SHIFT          20
#define CS35L41_MBOX_FW_SHIFT           21
#define CS35L41_MBOX_STS_RUNNING        0
#define CS35L41_MBOX_STS_PAUSED         1
#define CS35L41_MBOX_STS_RDY_REINIT     2
#define CS35L41_MBOX_CMD_PAUSE          1
#define CS35L41_MBOX_CMD_RESUME         2
#define CS35L41_MBOX_CMD_REINIT         3
#define CS35L41_DSP1_RX5_SRC            0x00004C50
#define CS35L41_DSP1_RX6_SRC            0x00004C54
#define CS35L41_DSP1_RX7_SRC            0x00004C58
#define CS35L41_DSP1_RX8_SRC            0x00004C5C
#define CS35L41_DSP1_XM_ACCEL_PL0_PRI   0x02BC2020
#define CS35L41_DSP1_YM_ACCEL_PL0_PRI   0x02BC20E0
#define CS35L41_OTP_BOOT_DONE           0x00000002
#define CS35L41_OTP_BOOT_ERR            0x80000000
#define CS35L41_PDN_DONE_MASK           0x00800000
#define CS35L41_INT1_MASK_DEFAULT       0x7FFCFE3F
#define CS35L41_CHIP_ID                 0x00035A40
#define CS35L41R_CHIP_ID                0x00035B40
#define CS35L41_MTLREVID_MASK           0x0F
#define CS35L41_REVID_A0                0xA0
#define CS35L41_REVID_B0                0xB0
#define CS35L41_REVID_B2                0xB2
#define CS35L41_GLOBAL_EN_MASK          0x00000001
#define CS35L41_AMP_MUTE_SHIFT          4
#define CS35L41_ASP_FMT_MASK            0x00000700
#define CS35L41_ASP_FMT_I2S             2               /* cs35l41_set_dai_fmt: DSP_A 0, I2S 2 */
#define CS35L41_SP_SCLK_MSTR_MASK       0x00000010      /* 0: SCLK in (CBS_CFS) */
#define CS35L41_SP_LRCLK_MSTR_MASK      0x00000001      /* 0: LRCLK in (CBS_CFS) */
#define CS35L41_ASP_WIDTH_RX_MASK       0xFF000000
#define CS35L41_ASP_WIDTH_RX_SHIFT      24
#define CS35L41_ASP_WIDTH_TX_MASK       0x00FF0000
#define CS35L41_ASP_WIDTH_TX_SHIFT      16
#define CS35L41_ASP_RX1_SLOT_MASK       0x0000003F
#define CS35L41_ASP_RX2_SLOT_MASK       0x00003F00
#define CS35L41_ASP_RX2_SLOT_SHIFT      8
#define CS35L41_ASP_RX_WL_MASK          0x0000003F
#define CS35L41_GLOBAL_FS_MASK          0x0000001F
#define CS35L41_PLL_CLK_SEL_MASK        0x00000007
#define CS35L41_PLL_CLK_EN_MASK         0x00000010
#define CS35L41_PLL_OPENLOOP_MASK       0x00000800
#define CS35L41_PLL_FORCE_EN_MASK       0x00010000
#define CS35L41_REFCLK_FREQ_MASK        0x000007E0
#define CS35L41_REFCLK_FREQ_SHIFT       5
#define CS35L41_PLLSRC_SCLK             0

/* ---- 16-BIT WORD-LENGTH FALLBACK (run 032053) --------------------------------------------------------
 * The AFE port and this chip now run 16-bit samples in 16-bit slots: SP_FORMAT ASP_WIDTH_RX is 0x10
 * (was 0x20 for 32-bit slots), and the PLL refclk follows SCLK = 2 x 48000 x 16 = 1.536 MHz, code 0x1B
 * in cs35l41_pll_sysclk (3072000 was 0x21).  RX_WL is already 16.  To revert to the 32-bit slots of
 * run 032053: set CS35L41_ASP_RX_WIDTH back to 0x20 and CS35L41_PLL_REFCLK back to 0x21, change
 * fs_monitor's SCLK below back to 2 * 48000 * 32, and set SAMPLE_BITS back to 32 in
 * hakios.sound_mars.c.
 */
#define CS35L41_ASP_RX_WIDTH            0x10    /* was 0x20: 32-bit slots */
#define CS35L41_PLL_REFCLK              0x1B    /* was 0x21: 3.072 MHz */

static vm_offset_t tlmm;
static bool mapped, ready, started;

static int
say(const char *format, ...) __printflike(1, 2);

static int
say(const char *format, ...)
{
	char line[300];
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

static void
spin_us(uint32_t us)
{
	delay_for_interval(us, NSEC_PER_USEC);
}

/* ---- the two pins, driven by hand, and given back as found -------------------------------------------- */

static uint32_t taken_cfg[2], taken_io[2];

static void
line(unsigned pin, bool high)
{
	wr(GPIO_IO(pin), 0);
	wr(GPIO_CFG(pin), CFG_PULL_UP | (high ? 0 : CFG_OUTPUT));
}

static bool
level(unsigned pin)
{
	return (rd(GPIO_IO(pin)) & 1) != 0;
}

static void
i2c_start(void)
{
	line(PIN_SDA, true);
	line(PIN_SCL, true);
	spin_us(5);
	line(PIN_SDA, false);
	spin_us(5);
	line(PIN_SCL, false);
	spin_us(5);
}

static void
i2c_stop(void)
{
	line(PIN_SDA, false);
	spin_us(5);
	line(PIN_SCL, true);
	spin_us(5);
	line(PIN_SDA, true);
	spin_us(5);
}

static bool
i2c_bit(bool out)
{
	bool in;

	line(PIN_SDA, out);
	spin_us(5);
	line(PIN_SCL, true);
	for (unsigned stretched = 0; !level(PIN_SCL) && stretched < 100; stretched++) {
		spin_us(5);
	}
	spin_us(5);
	in = level(PIN_SDA);
	line(PIN_SCL, false);
	return in;
}

static bool
i2c_write(uint8_t byte)
{
	for (int bit = 7; bit >= 0; bit--) {
		i2c_bit((byte >> bit) & 1);
	}
	return !i2c_bit(true);
}

static uint8_t
i2c_read(bool more)
{
	uint8_t byte = 0;

	for (int bit = 7; bit >= 0; bit--) {
		byte = (uint8_t)(byte << 1 | i2c_bit(true));
	}
	i2c_bit(!more);
	return byte;
}

static bool
bus_take(void)
{
	taken_cfg[0] = rd(GPIO_CFG(PIN_SDA));
	taken_cfg[1] = rd(GPIO_CFG(PIN_SCL));
	taken_io[0] = rd(GPIO_IO(PIN_SDA));
	taken_io[1] = rd(GPIO_IO(PIN_SCL));
	line(PIN_SDA, true);
	line(PIN_SCL, true);
	spin_us(5);
	if (!level(PIN_SDA) || !level(PIN_SCL)) {
		wr(GPIO_IO(PIN_SDA), taken_io[0] & 2);
		wr(GPIO_IO(PIN_SCL), taken_io[1] & 2);
		wr(GPIO_CFG(PIN_SDA), taken_cfg[0]);
		wr(GPIO_CFG(PIN_SCL), taken_cfg[1]);
		return false;
	}
	return true;
}

static void
bus_give_back(void)
{
	wr(GPIO_IO(PIN_SDA), taken_io[0] & 2);
	wr(GPIO_IO(PIN_SCL), taken_io[1] & 2);
	wr(GPIO_CFG(PIN_SDA), taken_cfg[0]);
	wr(GPIO_CFG(PIN_SCL), taken_cfg[1]);
}

/* The CS35L41 protocol: 32-bit register, 32-bit value, most significant byte first. */
static bool
amp_write(uint8_t address, uint32_t reg, uint32_t value)
{
	bool answered;

	if (!bus_take()) {
		return false;
	}
	i2c_start();
	answered = i2c_write((uint8_t)(address << 1)) && i2c_write((uint8_t)(reg >> 24)) &&
	    i2c_write((uint8_t)(reg >> 16)) && i2c_write((uint8_t)(reg >> 8)) && i2c_write((uint8_t)reg) &&
	    i2c_write((uint8_t)(value >> 24)) && i2c_write((uint8_t)(value >> 16)) && i2c_write((uint8_t)(value >> 8)) &&
	    i2c_write((uint8_t)value);
	i2c_stop();
	bus_give_back();
	return answered;
}

static bool
amp_read(uint8_t address, uint32_t reg, uint32_t *value)
{
	bool answered;

	if (!bus_take()) {
		return false;
	}
	i2c_start();
	answered = i2c_write((uint8_t)(address << 1)) && i2c_write((uint8_t)(reg >> 24)) &&
	    i2c_write((uint8_t)(reg >> 16)) && i2c_write((uint8_t)(reg >> 8)) && i2c_write((uint8_t)reg);
	if (answered) {
		i2c_start();
		answered = i2c_write((uint8_t)(address << 1 | 1));
	}
	if (answered) {
		*value = (uint32_t)i2c_read(true) << 24;
		*value |= (uint32_t)i2c_read(true) << 16;
		*value |= (uint32_t)i2c_read(true) << 8;
		*value |= i2c_read(false);
	}
	i2c_stop();
	bus_give_back();
	return answered;
}

static bool
amp_update(uint8_t address, uint32_t reg, uint32_t mask, uint32_t value)
{
	uint32_t old;

	if (!amp_read(address, reg, &old)) {
		return false;
	}
	return amp_write(address, reg, (old & ~mask) | (value & mask));
}

/* ---- reset ----------------------------------------------------------------------------------------- */

static void
reset_line(bool out_of_reset)
{
	if (tlmm == 0) {
		tlmm = ml_io_map(TLMM_PHYS, TLMM_SIZE);
	}
	wr(GPIO_IO(PIN_RESET), out_of_reset ? 2 : 0);
	wr(GPIO_CFG(PIN_RESET), CFG_OUTPUT);    /* function 0 (gpio), 2 mA, no pull */
}

/* ---- register sequences (cs35l41.c's) --------------------------------------------------------------- */

static const struct {
	uint32_t reg, value;
} errata_a0[] = {
	{ 0x00000040, 0x00005555 }, { 0x00000040, 0x0000AAAA }, { 0x00003854, 0x05180240 },
	{ CS35L41_VIMON_SPKMON_RESYNC, 0 }, { 0x00004310, 0 }, { CS35L41_VPVBST_FS_SEL, 0 },
	{ CS35L41_OTP_TRIM_30, 0x9091A1C8 }, { 0x00003014, 0x0200EE0E }, { CS35L41_BSTCVRT_DCM_CTRL, 0x00000051 },
	{ 0x00000054, 0x00000004 }, { CS35L41_IRQ1_DB3, 0 }, { CS35L41_IRQ2_DB3, 0 },
	{ CS35L41_DSP1_YM_ACCEL_PL0_PRI, 0 }, { CS35L41_DSP1_XM_ACCEL_PL0_PRI, 0 },
	{ CS35L41_ASP_CONTROL4, 0x01010000 }, { 0x00000040, 0x0000CCCC }, { 0x00000040, 0x00003333 },
}, errata_b0[] = {
	{ 0x00000040, 0x00005555 }, { 0x00000040, 0x0000AAAA }, { CS35L41_VIMON_SPKMON_RESYNC, 0 },
	{ 0x00004310, 0 }, { CS35L41_VPVBST_FS_SEL, 0 }, { CS35L41_BSTCVRT_DCM_CTRL, 0x00000051 },
	{ CS35L41_DSP1_YM_ACCEL_PL0_PRI, 0 }, { CS35L41_DSP1_XM_ACCEL_PL0_PRI, 0 },
	{ CS35L41_ASP_CONTROL4, 0x01010000 }, { 0x00000040, 0x0000CCCC }, { 0x00000040, 0x00003333 },
}, pup_patch[] = {
	{ 0x00000040, 0x00000055 }, { 0x00000040, 0x000000AA }, { 0x00002084, 0x002F1AA0 },
	{ 0x00000040, 0x000000CC }, { 0x00000040, 0x00000033 },
}, pdn_patch[] = {
	{ 0x00000040, 0x00000055 }, { 0x00000040, 0x000000AA }, { 0x00002084, 0x002F1AA3 },
	{ 0x00000040, 0x000000CC }, { 0x00000040, 0x00000033 },
};

/* ---- OTP calibration (cs35l41.c cs35l41_otp_unpack; cs35l41-tables.c otp_map_map) ------------------- */

/*
 * The chip trims its own analog blocks from values burnt into its OTP at the factory; the driver reads
 * the 32 OTP words, splices them into fields with a map selected by the OTP id, and writes each field
 * into its trim register.  The two maps and the id table are cs35l41-tables.c's, verbatim: map 1 for
 * ids 1 and 8, map 2 for ids 2 and 6; 16 bits into word 2, 100 fields.  Nothing here is a constant of
 * this board: every value written comes out of the chip being configured, as cs35l41_probe does it.
 */

struct otp_element {
	uint32_t reg;
	uint8_t shift, size;
};

struct otp_map {
	uint32_t id;
	const struct otp_element *element;
};

#define CS35L41_NUM_OTP_ELEM     100

static const struct otp_element otp_map_1[CS35L41_NUM_OTP_ELEM] = {
	{ 0x00002030,  0,  4 }, { 0x00002030,  7,  1 }, { 0x0000208c, 24,  6 }, { 0x00002090, 14,  4 },
	{ 0x00002090, 10,  4 }, { 0x0000300c, 11,  4 }, { 0x0000394c, 23,  2 }, { 0x00003950,  0,  7 },
	{ 0x00003950,  8,  7 }, { 0x00003950, 16,  8 }, { 0x00003950, 24,  8 }, { 0x00003954,  0,  7 },
	{ 0x00003954,  8,  7 }, { 0x00003954, 16,  8 }, { 0x00003954, 24,  8 }, { 0x00003958,  0,  7 },
	{ 0x00003958,  8,  7 }, { 0x00003958, 16,  8 }, { 0x00003958, 24,  8 }, { 0x0000395c,  0,  7 },
	{ 0x0000395c,  8,  7 }, { 0x0000395c, 16,  8 }, { 0x0000395c, 24,  8 }, { 0x0000416c,  0,  8 },
	{ 0x00004160,  0,  7 }, { 0x0000416c,  8,  8 }, { 0x00004160, 16, 10 }, { 0x0000416c, 16, 12 },
	{ 0x0000416c, 28,  1 }, { 0x00004170,  0,  6 }, { 0x00004170,  6,  1 }, { 0x00004170,  8,  6 },
	{ 0x00004170, 14,  1 }, { 0x00004170, 16,  9 }, { 0x00004360,  0,  5 }, { 0x00004360,  6,  9 },
	{ 0x00004448,  0,  8 }, { 0x00004448,  8,  8 }, { 0x00004448, 16,  8 }, { 0x00004448, 24,  8 },
	{ 0x0000444c,  0,  3 }, { 0x00006e30,  0,  5 }, { 0x00006e30,  8,  5 }, { 0x00006e30, 16,  5 },
	{ 0x00006e30, 24,  5 }, { 0x00006e34,  0,  5 }, { 0x00006e34,  8,  5 }, { 0x00006e34, 16,  5 },
	{ 0x00006e34, 24,  5 }, { 0x00006e38,  0,  5 }, { 0x00006e38,  8,  5 }, { 0x00006e38, 16,  5 },
	{ 0x00006e38, 24,  5 }, { 0x00006e3c,  0,  5 }, { 0x00006e3c,  8,  5 }, { 0x00006e3c, 16,  5 },
	{ 0x00006e3c, 24,  5 }, { 0x00006e40,  0,  5 }, { 0x00006e40,  8,  5 }, { 0x00006e40, 16,  5 },
	{ 0x00006e40, 24,  5 }, { 0x00006e44,  0,  5 }, { 0x00006e48,  0, 10 }, { 0x00006e48, 10, 10 },
	{ 0x00006e48, 20, 10 }, { 0x00006e4c,  0, 10 }, { 0x00006e4c, 10, 10 }, { 0x00006e4c, 20, 10 },
	{ 0x00006e50,  0, 10 }, { 0x00006e50, 10, 10 }, { 0x00006e50, 20, 10 }, { 0x00006e54,  0, 10 },
	{ 0x00006e54, 10, 10 }, { 0x00006e54, 20, 10 }, { 0x00006e58,  0, 10 }, { 0x00006e58, 10, 10 },
	{ 0x00006e58, 20, 10 }, { 0x00006e5c,  0, 10 }, { 0x00006e5c, 10, 10 }, { 0x00006e5c, 20, 10 },
	{ 0x00006e60,  0, 10 }, { 0x00006e60, 10, 10 }, { 0x00006e60, 20, 10 }, { 0x00006e64,  0, 10 },
	{ 0x00007418,  7,  5 }, { 0x0000741c,  0,  5 }, { 0x0000741c, 11,  4 }, { 0x0000741c, 19,  4 },
	{ 0x00007434, 17,  1 }, { 0x00007434, 18,  7 }, { 0x00007068,  0,  9 }, { 0x0000410c,  7,  1 },
	{ 0x0000400c,  0,  7 }, { 0x00000000,  0,  1 }, { 0x00017040,  0,  8 }, { 0x00017040,  8,  8 },
	{ 0x00017040, 16,  8 }, { 0x00017040, 24,  8 }, { 0x00017044,  0, 24 }, { 0x00000000,  0,  0 },
};

static const struct otp_element otp_map_2[CS35L41_NUM_OTP_ELEM] = {
	{ 0x00002030,  0,  4 }, { 0x00002030,  7,  1 }, { 0x0000208c, 24,  6 }, { 0x00002090, 14,  4 },
	{ 0x00002090, 10,  4 }, { 0x0000300c, 11,  4 }, { 0x0000394c, 23,  2 }, { 0x00003950,  0,  7 },
	{ 0x00003950,  8,  7 }, { 0x00003950, 16,  8 }, { 0x00003950, 24,  8 }, { 0x00003954,  0,  7 },
	{ 0x00003954,  8,  7 }, { 0x00003954, 16,  8 }, { 0x00003954, 24,  8 }, { 0x00003958,  0,  7 },
	{ 0x00003958,  8,  7 }, { 0x00003958, 16,  8 }, { 0x00003958, 24,  8 }, { 0x0000395c,  0,  7 },
	{ 0x0000395c,  8,  7 }, { 0x0000395c, 16,  8 }, { 0x0000395c, 24,  8 }, { 0x0000416c,  0,  8 },
	{ 0x00004160,  0,  7 }, { 0x0000416c,  8,  8 }, { 0x00004160, 16, 10 }, { 0x0000416c, 16, 12 },
	{ 0x0000416c, 28,  1 }, { 0x00004170,  0,  6 }, { 0x00004170,  6,  1 }, { 0x00004170,  8,  6 },
	{ 0x00004170, 14,  1 }, { 0x00004170, 16,  9 }, { 0x00004360,  0,  5 }, { 0x00004360,  6,  9 },
	{ 0x00004448,  0,  8 }, { 0x00004448,  8,  8 }, { 0x00004448, 16,  8 }, { 0x00004448, 24,  8 },
	{ 0x0000444c,  0,  3 }, { 0x00006e30,  0,  5 }, { 0x00006e30,  8,  5 }, { 0x00006e30, 16,  5 },
	{ 0x00006e30, 24,  5 }, { 0x00006e34,  0,  5 }, { 0x00006e34,  8,  5 }, { 0x00006e34, 16,  5 },
	{ 0x00006e34, 24,  5 }, { 0x00006e38,  0,  5 }, { 0x00006e38,  8,  5 }, { 0x00006e38, 16,  5 },
	{ 0x00006e38, 24,  5 }, { 0x00006e3c,  0,  5 }, { 0x00006e3c,  8,  5 }, { 0x00006e3c, 16,  5 },
	{ 0x00006e3c, 24,  5 }, { 0x00006e40,  0,  5 }, { 0x00006e40,  8,  5 }, { 0x00006e40, 16,  5 },
	{ 0x00006e40, 24,  5 }, { 0x00006e44,  0,  5 }, { 0x00006e48,  0, 10 }, { 0x00006e48, 10, 10 },
	{ 0x00006e48, 20, 10 }, { 0x00006e4c,  0, 10 }, { 0x00006e4c, 10, 10 }, { 0x00006e4c, 20, 10 },
	{ 0x00006e50,  0, 10 }, { 0x00006e50, 10, 10 }, { 0x00006e50, 20, 10 }, { 0x00006e54,  0, 10 },
	{ 0x00006e54, 10, 10 }, { 0x00006e54, 20, 10 }, { 0x00006e58,  0, 10 }, { 0x00006e58, 10, 10 },
	{ 0x00006e58, 20, 10 }, { 0x00006e5c,  0, 10 }, { 0x00006e5c, 10, 10 }, { 0x00006e5c, 20, 10 },
	{ 0x00006e60,  0, 10 }, { 0x00006e60, 10, 10 }, { 0x00006e60, 20, 10 }, { 0x00006e64,  0, 10 },
	{ 0x00007418,  7,  5 }, { 0x0000741c,  0,  5 }, { 0x0000741c, 11,  4 }, { 0x0000741c, 19,  4 },
	{ 0x00007434, 17,  1 }, { 0x00007434, 18,  7 }, { 0x00007068,  0,  9 }, { 0x0000410c,  7,  1 },
	{ 0x0000400c,  0,  7 }, { 0x00004000, 11,  1 }, { 0x00017040,  0,  8 }, { 0x00017040,  8,  8 },
	{ 0x00017040, 16,  8 }, { 0x00017040, 24,  8 }, { 0x00017044,  0, 24 }, { 0x00000000,  0,  0 },
};

static const struct otp_map otp_maps[] = {
	{ 0x01, otp_map_1 }, { 0x08, otp_map_1 }, { 0x02, otp_map_2 }, { 0x06, otp_map_2 },
};

static uint32_t
bits(unsigned high, unsigned low)
{
	if (high < low) {
		return 0;
	}
	if (high - low + 1 >= 32) {
		return 0xffffffffu;
	}
	return ((1u << (high - low + 1)) - 1) << low;
}

static bool
otp_unpack(uint8_t address, const char *name)
{
	uint32_t id = 0, word[CS35L41_OTP_SIZE_WORDS], value;
	const struct otp_map *map = NULL;
	unsigned bit, at, trims = 0;

	if (!amp_read(address, CS35L41_OTPID, &id)) {
		say("cs35l41: %s: OTP id could not be read\n", name);
		return false;
	}
	for (unsigned i = 0; i < sizeof(otp_maps) / sizeof(otp_maps[0]); i++) {
		if (otp_maps[i].id == id) {
			map = &otp_maps[i];
			break;
		}
	}
	if (map == NULL) {
		say("cs35l41: %s: no OTP map for id %#x\n", name, id);
		return false;
	}
	for (unsigned i = 0; i < CS35L41_OTP_SIZE_WORDS; i++) {
		if (!amp_read(address, CS35L41_OTP_MEM0 + 4 * i, &word[i])) {
			say("cs35l41: %s: OTP word %u could not be read\n", name, i);
			return false;
		}
	}
	/* the test key opens the trim registers for writing (cs35l41_otp_unpack) */
	if (!amp_write(address, CS35L41_TEST_KEY_CTL, 0x00000055) ||
	    !amp_write(address, CS35L41_TEST_KEY_CTL, 0x000000AA)) {
		say("cs35l41: %s: OTP unlock failed\n", name);
		return false;
	}
	bit = 16;       /* otp_map_map: bit_offset 16, word_offset 2, for every id */
	at = 2;
	for (unsigned i = 0; i < CS35L41_NUM_OTP_ELEM; i++) {
		const struct otp_element *e = &map->element[i];

		if (bit + e->size - 1 >= 32) {
			value = (word[at] & bits(31, bit)) >> bit;
			value |= (word[++at] & bits(bit + e->size - 33, 0)) << (32 - bit);
			bit += e->size - 32;
		} else {
			value = (word[at] & bits(bit + e->size - 1, bit)) >> bit;
			bit += e->size;
		}
		if (bit == 32) {
			bit = 0;
			at++;
		}
		if (e->reg != 0) {
			if (!amp_update(address, e->reg, bits(e->shift + e->size - 1, e->shift), value << e->shift)) {
				say("cs35l41: %s: OTP trim %#x could not be written\n", name, e->reg);
				return false;
			}
			trims++;
		}
	}
	if (!amp_write(address, CS35L41_TEST_KEY_CTL, 0x000000CC) ||
	    !amp_write(address, CS35L41_TEST_KEY_CTL, 0x00000033)) {
		say("cs35l41: %s: OTP relock failed\n", name);
		return false;
	}
	say("cs35l41: %s: OTP id %#x, %u trim registers written from the chip's own OTP\n", name, id, trims);
	return true;
}

/* ---- the DSP: wm_adsp.c's WMFW loader and wm_halo's boot sequence ------------------------------------ */

/*
 * The amplifiers' DSP runs Cirrus's image.  The vendor driver hands it to wm_adsp.c; the pieces below are
 * that file's, with the register protocol the same hand-driven I2C the rest of this file uses: the WMFW's
 * blocks written to the packed memories (wm_adsp_load/wm_adsp_write_blocks), the firmware id and algorithm
 * table read back out of the unpacked XM window (wm_halo_setup_algs), the WMDR coefficients (wm_adsp_load_coeff),
 * the HALO run sequence (wm_halo_event: sample rates, stream arbiter, NMI, MPU, CORE_EN) and the mailbox acked
 * controls (wm_coeff_write_acked_control).  The files are the phone's (vendor-root/firmware); every memory
 * address here is cs35l41.h's and wm_adsp.c's, every value written to the DSP is the firmware's or the chip's.
 * The core is only enabled after the image and its coefficients are in memory; if any step fails the core is
 * left off and the log says which step, rather than starting something that was not checked.
 */

#define WMFW_HALO                       4
#define WMFW_HALO_PM_PACKED             0x10
#define WMFW_HALO_XM_PACKED             0x11
#define WMFW_HALO_YM_PACKED             0x12
#define WMFW_ADSP2_XM                   0x05
#define WMFW_ADSP2_YM                   0x06
#define WMFW_ABSOLUTE                   0xf0
#define WMFW_ALGORITHM_DATA             0xf2
#define WMFW_NAME_TEXT                  0xfe
#define WMFW_INFO_TEXT                  0xff
#define WMFW_CTL_TYPE_ACKED             0x1000
#define WMFW_CTL_TYPE_HOSTEVENT         0x1001

/* cs35l41.h's DSP1 windows, and wm_adsp.c's offsets from CS35L41_DSP1_CTRL_BASE (0x02B80000). */
#define CS35L41_DSP1_SYS_ID             0x025E0000
#define CS35L41_DSP1_XMEM_PACK_0        0x02000000
#define CS35L41_DSP1_XMEM_UNPACK24_0    0x02800000
#define CS35L41_DSP1_YMEM_PACK_0        0x02C00000
#define CS35L41_DSP1_YMEM_UNPACK24_0    0x03400000
#define CS35L41_DSP1_PMEM_0             0x03800000
#define CS35L41_DSP1_CCM_CORE_CTRL      0x02BC1000      /* base + HALO_CCM_CORE_CONTROL 0x41000 */
#define CS35L41_DSP1_SCRATCH1           0x02B805C0      /* base + HALO_SCRATCH1 0x5c0 */
#define CS35L41_DSP1_WDT_CONTROL        0x02BC7000      /* base + HALO_WDT_CONTROL 0x47000 */
#define CS35L41_DSP1_INTP_CTL_NMI       0x02BC6008      /* base + HALO_INTP_CTL_NMI_CONTROL 0x46008 */
#define CS35L41_DSP1_INTP_CTL_IRQ_FLUSH 0x02BC6020      /* base + HALO_INTP_CTL_IRQ_FLUSH 0x46020 */
#define CS35L41_DSP1_MPU_LOCK_CONFIG    0x02BC3140      /* base + HALO_MPU_LOCK_CONFIG 0x43140 */
#define CS35L41_DSP1_ARB_MSTR0          0x02BC5000      /* base + HALO_STREAM_ARB_MSTR0_CONFIG_0 0x45000 */
#define CS35L41_DSP1_ARB_TX1            0x02BC5200      /* base + HALO_STREAM_ARB_TX1_CONFIG_0 0x45200 */
#define CS35L41_DSP1_ARB_RX1            0x02BC5400      /* base + HALO_STREAM_ARB_RX1_CONFIG_0 0x45400 */
#define CS35L41_DSP1_ARB_IRQ0           0x02BC5600      /* base + HALO_STREAM_ARB_IRQ0_CONFIG_0 0x45600 */
#define CS35L41_DSP1_RATE_RX1           0x02B80080      /* base + HALO_SAMPLE_RATE_RX1 0x80 */
#define CS35L41_DSP1_RATE_TX1           0x02B80280      /* base + HALO_SAMPLE_RATE_TX1 0x280 */

#define CS35L41_DSP_PM_BYTES            0x4FECu         /* PMEM_5114: 5115 words */
#define CS35L41_DSP_XM_BYTES            0x2FF4u         /* XMEM_PACK_3068: 3069 words */
#define CS35L41_DSP_YM_BYTES            0x17F4u         /* YMEM_PACK_1532: 1533 words */
#define CS35L41_DSP_RATES               8               /* CS35L41_DSP_N_RX_RATES/TX_RATES */
#define CS35L41_DSP_MAX_ALGS            64
#define CS35L41_DSP_MAX_CTLS            96
#define CS35L41_DSP_NAME                48

#define CS35L41_HALO_CORE_EN            0x00000001u
#define CS35L41_HALO_WDT_EN             0x00000001u
#define CS35L41_HALO_RATE_MASK          0x0000001fu
#define CS35L41_HALO_ARB_SEL_DEFAULT    0xfcu
#define CS35L41_MPU_UNLOCK_0            0x00005555u
#define CS35L41_MPU_UNLOCK_1            0x0000aaaau

static uint32_t
wmfw_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint16_t
wmfw_le16(const uint8_t *p)
{
	return (uint16_t)(p[0] | p[1] << 8);
}

static uint32_t
wmfw_be32(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* regmap_raw_write at reg_stride 4: the bytes go out in order, four to a register, the address following. */
static bool
amp_write_block(uint8_t address, uint32_t reg, const uint8_t *data, uint64_t length)
{
	while (length > 0) {
		uint64_t chunk = length > 256 ? 256 : length;
		bool answered;

		if ((chunk & 3) != 0 || (reg & 3) != 0) {
			say("cs35l41: %#x: block write of %llu bytes at %#x is not word aligned\n", address,
			    (unsigned long long)length, reg);
			return false;
		}
		if (!bus_take()) {
			return false;
		}
		i2c_start();
		answered = i2c_write((uint8_t)(address << 1)) && i2c_write((uint8_t)(reg >> 24)) &&
		    i2c_write((uint8_t)(reg >> 16)) && i2c_write((uint8_t)(reg >> 8)) && i2c_write((uint8_t)reg);
		for (uint64_t i = 0; answered && i < chunk; i++) {
			answered = i2c_write(data[i]);
		}
		i2c_stop();
		bus_give_back();
		if (!answered) {
			say("cs35l41: %#x: no acknowledge writing %llu bytes at %#x\n", address,
			    (unsigned long long)chunk, reg);
			return false;
		}
		data += chunk;
		reg += (uint32_t)chunk;
		length -= chunk;
	}
	return true;
}

struct dsp_alg {
	uint32_t id, xm_base, xm_size, ym_base, ym_size;
};

struct dsp_ctl {
	uint32_t alg;
	uint16_t mem_type, offset;
	uint32_t len;
	uint16_t ctl_type, flags;
	char name[CS35L41_DSP_NAME];
};

static struct dsp_alg dsp_algs[CS35L41_DSP_MAX_ALGS];
static struct dsp_ctl dsp_ctls[CS35L41_DSP_MAX_CTLS];
static unsigned dsp_alg_count, dsp_ctl_count;
static uint32_t dsp_fw_id;
static bool dsp_running[2];

static bool
dsp_mem_write(uint8_t address, uint16_t type, uint32_t offset, const uint8_t *data, uint32_t len)
{
	uint32_t reg, base, limit;

	switch (type) {
	case WMFW_HALO_XM_PACKED:
		base = CS35L41_DSP1_XMEM_PACK_0;
		limit = base + CS35L41_DSP_XM_BYTES;
		reg = (base + offset * 3) & ~3u;                /* wm_adsp_region_to_reg */
		break;
	case WMFW_HALO_YM_PACKED:
		base = CS35L41_DSP1_YMEM_PACK_0;
		limit = base + CS35L41_DSP_YM_BYTES;
		reg = (base + offset * 3) & ~3u;
		break;
	case WMFW_HALO_PM_PACKED:
		base = CS35L41_DSP1_PMEM_0;
		limit = base + CS35L41_DSP_PM_BYTES;
		reg = base + offset * 5;
		break;
	case WMFW_ADSP2_XM:
		base = CS35L41_DSP1_XMEM_UNPACK24_0;
		limit = base + CS35L41_DSP_XM_BYTES;
		reg = base + offset * 4;
		break;
	case WMFW_ADSP2_YM:
		base = CS35L41_DSP1_YMEM_UNPACK24_0;
		limit = base + CS35L41_DSP_YM_BYTES;
		reg = base + offset * 4;
		break;
	default:
		say("cs35l41: %#x: memory region type %#x has no window\n", address, type);
		return false;
	}
	if (reg < base || reg + len > limit) {
		say("cs35l41: %#x: %u bytes at %#x leave the %#x window\n", address, len, reg, type);
		return false;
	}
	return amp_write_block(address, reg, data, len);
}

/* wm_adsp_parse_coeff: the firmware version 3 algorithm/coefficient descriptors in a 0xf2 block. */
static void
dsp_parse_ctls(const uint8_t *data, uint32_t len)
{
	const uint8_t *p = data, *end = data + len;
	uint32_t id, ncoeff, name_len, descr_len, size;
	unsigned known_name;

	if (len < 12) {
		return;
	}
	id = wmfw_le32(p);
	p += 4;
	name_len = p[0];
	p += (name_len + 1 + 3) & ~3u;
	if (p + 2 > end) {
		return;
	}
	descr_len = wmfw_le16(p);
	p += (descr_len + 2 + 3) & ~3u;
	if (p + 4 > end) {
		return;
	}
	ncoeff = wmfw_le32(p);
	p += 4;
	for (uint32_t i = 0; i < ncoeff && p + 8 <= end; i++) {
		struct dsp_ctl *ctl;
		const uint8_t *start = p, *name;
		uint16_t type = wmfw_le16(p + 2), offset = wmfw_le16(p), grp_len;

		size = wmfw_le32(p + 4);
		p += 8;
		if (p >= end) {
			return;
		}
		name_len = p[0];
		name = p + 1;
		p += (name_len + 1 + 3) & ~3u;          /* the coefficient's name, length-prefixed */
		if (p >= end) {
			return;
		}
		descr_len = p[0];
		p += (descr_len + 1 + 3) & ~3u;         /* its description */
		if (p + 2 > end) {
			return;
		}
		grp_len = wmfw_le16(p);
		p += (grp_len + 2 + 3) & ~3u;           /* its group */
		if (p + 8 > end) {
			return;
		}
		/* ctl_type at p, flags at p+2, len at p+4; the payload of `size` bytes is not a control */
		if (dsp_ctl_count < CS35L41_DSP_MAX_CTLS) {
			ctl = &dsp_ctls[dsp_ctl_count++];
			ctl->alg = id;
			ctl->mem_type = type;
			ctl->offset = offset;
			ctl->ctl_type = wmfw_le16(p);
			ctl->flags = wmfw_le16(p + 2);
			ctl->len = wmfw_le32(p + 4);
			known_name = name_len < sizeof(ctl->name) - 1 ? name_len : (unsigned)sizeof(ctl->name) - 1;
			memcpy(ctl->name, name, known_name);
			ctl->name[known_name] = 0;
		}
		p = start + 8 + size;                   /* wm_adsp: *data += sizeof(hdr) + hdr.size */
	}
}

/* wm_adsp_load: every memory block of the WMFW, in file order; the 0xf2 blocks are read, not written. */
static bool
dsp_load(uint8_t address, const char *name, const uint8_t *data, uint64_t size)
{
	uint64_t at;
	uint32_t blocks = 0;

	if (size < 0x30 || memcmp(data, "WMFW", 4) != 0 || wmfw_le32(data + 4) != 0x28 || data[10] != WMFW_HALO) {
		say("cs35l41: %s: not a HALO WMFW (magic %.4s, len %#x, core %u)\n", name, (const char *)data,
		    wmfw_le32(data + 4), data[10]);
		return false;
	}
	if (data[11] < 2) {
		say("cs35l41: %s: WMFW version %u is not the version 2/3 descriptor format\n", name, data[11]);
		return false;
	}
	say("cs35l41: %s: WMFW rev %#x, %llu bytes, %u algorithms, XM %u YM %u PM %u words\n", name,
	    data[8] | data[9] << 8, size, data[11], wmfw_le32(data + 12), wmfw_le32(data + 16), wmfw_le32(data + 20));
	at = 0x30 + wmfw_le32(data + 0x2c);
	if (at > size) {
		say("cs35l41: %s: timestamp length runs past the file\n", name);
		return false;
	}
	while (size - at >= 8) {
		uint32_t word = wmfw_le32(data + at);
		uint32_t bytes = wmfw_le32(data + at + 4);
		uint16_t type = (uint16_t)(word >> 24);
		uint32_t offset = word & 0xffffff;

		if (size - at - 8 < bytes) {
			say("cs35l41: %s: block %u at %#llx runs past the file\n", name, blocks,
			    (unsigned long long)at);
			return false;
		}
		switch (type) {
		case WMFW_HALO_PM_PACKED:
		case WMFW_HALO_XM_PACKED:
		case WMFW_HALO_YM_PACKED:
		case WMFW_ADSP2_XM:
		case WMFW_ADSP2_YM:
			if (!dsp_mem_write(address, type, offset, data + at + 8, bytes)) {
				return false;
			}
			break;
		case WMFW_ALGORITHM_DATA:
			dsp_parse_ctls(data + at + 8, bytes);
			break;
		case WMFW_NAME_TEXT:
		case WMFW_INFO_TEXT:
			break;
		default:
			/* wm_adsp_load only warns; the block is not written anywhere */
			say("cs35l41: %s: block %u at %#llx has region type %#x, skipped\n", name, blocks,
			    (unsigned long long)at, type);
			break;
		}
		at += 8 + bytes;
		blocks++;
	}
	if (at != size) {
		say("cs35l41: %s: %llu bytes after the last block\n", name, (unsigned long long)(size - at));
		return false;
	}
	say("cs35l41: %s: %u blocks written; %u coefficient controls read from the metadata\n", name, blocks,
	    dsp_ctl_count);
	return true;
}

/* wm_halo_setup_algs: the firmware id and its algorithm table, read back out of the unpacked XM window. */
static bool
dsp_read_algs(uint8_t address)
{
	uint32_t hdr[10];

	for (unsigned i = 0; i < 10; i++) {
		if (!amp_read(address, CS35L41_DSP1_XMEM_UNPACK24_0 + 4 * i, &hdr[i])) {
			say("cs35l41: %#x: the firmware id could not be read\n", address);
			return false;
		}
	}
	/* wmfw_halo_id_hdr: core_id, block_rev, vendor_id, id, ver, xm_base, xm_size, ym_base, ym_size, n_algs */
	if ((hdr[1] >> 16) != 3 || hdr[9] == 0 || hdr[9] > CS35L41_DSP_MAX_ALGS) {
		say("cs35l41: %#x: no firmware id in XM (%#x %#x %#x %#x %#x %#x %#x %#x %#x %#x)\n", address,
		    hdr[0], hdr[1], hdr[2], hdr[3], hdr[4], hdr[5], hdr[6], hdr[7], hdr[8], hdr[9]);
		return false;
	}
	dsp_fw_id = hdr[3];
	dsp_alg_count = 0;
	say("cs35l41: %#x: firmware %#x vendor %#x v%u.%u.%u, %u algorithms, XM@%#x YM@%#x\n", address, hdr[3],
	    hdr[2], (hdr[4] >> 16) & 0xff, (hdr[4] >> 8) & 0xff, hdr[4] & 0xff, hdr[9], hdr[5], hdr[7]);
	for (uint32_t i = 0; i < hdr[9]; i++) {
		/* wmfw_halo_alg_hdr, six words each, after the ten-word id header */
		uint32_t w[6];

		for (unsigned j = 0; j < 6; j++) {
			if (!amp_read(address, CS35L41_DSP1_XMEM_UNPACK24_0 + 40 + 24 * i + 4 * j, &w[j])) {
				say("cs35l41: %#x: algorithm %u could not be read\n", address, i);
				return false;
			}
		}
		dsp_algs[dsp_alg_count].id = w[0];
		dsp_algs[dsp_alg_count].xm_base = w[2];
		dsp_algs[dsp_alg_count].xm_size = w[3];
		dsp_algs[dsp_alg_count].ym_base = w[4];
		dsp_algs[dsp_alg_count].ym_size = w[5];
		dsp_alg_count++;
	}
	return true;
}

static const struct dsp_alg *
dsp_alg(uint32_t id)
{
	for (unsigned i = 0; i < dsp_alg_count; i++) {
		if (dsp_algs[i].id == id) {
			return &dsp_algs[i];
		}
	}
	return NULL;
}

/* wm_adsp_region_to_reg for an algorithm's base plus an offset, and wm_coeff_base_reg for a control. */
static bool
dsp_reg(uint16_t type, uint32_t alg, uint32_t offset, uint32_t *reg)
{
	const struct dsp_alg *a = dsp_alg(alg);

	if (a == NULL) {
		return false;
	}
	switch (type) {
	case WMFW_HALO_XM_PACKED:
		*reg = (CS35L41_DSP1_XMEM_PACK_0 + (a->xm_base + offset) * 3) & ~3u;
		break;
	case WMFW_HALO_YM_PACKED:
		*reg = (CS35L41_DSP1_YMEM_PACK_0 + (a->ym_base + offset) * 3) & ~3u;
		break;
	case WMFW_ADSP2_XM:
		*reg = CS35L41_DSP1_XMEM_UNPACK24_0 + (a->xm_base + offset) * 4;
		break;
	case WMFW_ADSP2_YM:
		*reg = CS35L41_DSP1_YMEM_UNPACK24_0 + (a->ym_base + offset) * 4;
		break;
	default:
		return false;
	}
	return true;
}

/* wm_coeff_write_acked_control: write the event, then poll the same control until the firmware clears it. */
static bool
dsp_ctl_acked(uint8_t address, uint32_t reg, uint32_t event)
{
	if (!amp_write(address, reg, event)) {
		return false;
	}
	for (unsigned poll = 0; poll < 10; poll++) {
		uint32_t value = 0;

		delay_for_interval(10, NSEC_PER_MSEC);
		if (!amp_read(address, reg, &value)) {
			return false;
		}
		if (value == 0) {
			return true;
		}
	}
	say("cs35l41: %#x: control %#x did not acknowledge %#x\n", address, reg, event);
	return false;
}

/* wm_halo_apply_calibration, as cs35l41.c does it: CAL_R, CAL_STATUS and CAL_CHECKSUM from wm_adsp's defaults. */
static void
dsp_calibration(uint8_t address, bool rcv)
{
	static const struct {
		const char *suffix;
		uint32_t value;
	} cal[] = {
		{ "CAL_R", 8392 },              /* CAL_R_DEFAULT, not CONFIG_TARGET_PRODUCT_DRACO */
		{ "CAL_STATUS", 1 },            /* CAL_STATUS_DEFAULT */
		{ "CAL_CHECKSUM", 8393 },       /* CAL_R_DEFAULT + CAL_STATUS_DEFAULT */
	};

	for (unsigned c = 0; c < sizeof(cal) / sizeof(cal[0]); c++) {
		bool found = false;

		for (unsigned i = 0; i < dsp_ctl_count; i++) {
			size_t at = strlen(dsp_ctls[i].name);
			size_t want = strlen(cal[c].suffix);

			if (at < want || strcmp(dsp_ctls[i].name + at - want, cal[c].suffix) != 0) {
				continue;
			}
			uint32_t reg;

			if (dsp_ctls[i].len != 4 || !dsp_reg(dsp_ctls[i].mem_type, dsp_ctls[i].alg,
			    dsp_ctls[i].offset, &reg)) {
				continue;
			}
			if (dsp_ctls[i].ctl_type == WMFW_CTL_TYPE_ACKED ||
			    dsp_ctls[i].ctl_type == WMFW_CTL_TYPE_HOSTEVENT) {
				found = dsp_ctl_acked(address, reg, cal[c].value);
			} else {
				found = amp_write(address, reg, cal[c].value);
			}
			if (found) {
				say("cs35l41: %#x: %s %s = %u\n", address, rcv ? "RCV" : "right", cal[c].suffix,
				    cal[c].value);
			}
			break;
		}
		if (!found) {
			say("cs35l41: %#x: no %s coefficient in the firmware\n", address, cal[c].suffix);
		}
	}
}

/* wm_adsp_load_coeff: the WMDR blocks, each into its algorithm's region. */
static bool
dsp_load_coeff(uint8_t address, const char *name, const uint8_t *data, uint64_t size)
{
	uint64_t pos, items = 0, written = 0;

	if (size < 16 || memcmp(data, "WMDR", 4) != 0) {
		say("cs35l41: %s: not a WMDR coefficient file\n", name);
		return false;
	}
	pos = wmfw_le32(data + 4);
	while (pos + 20 <= size) {
		uint16_t offset = wmfw_le16(data + pos);
		uint16_t type = wmfw_le16(data + pos + 2);
		uint32_t id = wmfw_le32(data + pos + 4);
		uint32_t len = wmfw_le32(data + pos + 16);
		const uint8_t *payload = data + pos + 20;

		if (pos + 20 + len > size) {
			say("cs35l41: %s: item %llu runs past the file\n", name, (unsigned long long)items);
			return false;
		}
		switch (type) {
		case WMFW_HALO_PM_PACKED:
		case WMFW_HALO_XM_PACKED:
		case WMFW_HALO_YM_PACKED:
		case WMFW_ADSP2_XM:
		case WMFW_ADSP2_YM: {
			uint32_t reg;

			if (!dsp_reg(type, id, 0, &reg) || !amp_write_block(address, reg + offset, payload, len)) {
				return false;
			}
			written++;
			break;
		}
		case WMFW_ABSOLUTE << 8:
			if (id == dsp_fw_id && offset == 0) {
				break;          /* a ZM global, and there is no ZM region on this part */
			}
			if (!amp_write_block(address, offset, payload, len)) {
				return false;
			}
			written++;
			break;
		case WMFW_NAME_TEXT << 8:
		case WMFW_INFO_TEXT << 8:
			break;
		default:
			/* wm_adsp_load_coeff logs unknown item types and goes on */
			say("cs35l41: %s: item %llu has type %#x, skipped\n", name, (unsigned long long)items, type);
			break;
		}
		pos += (20 + len + 3) & ~3u;
		items++;
	}
	say("cs35l41: %s: %llu items, %llu written\n", name, (unsigned long long)items, (unsigned long long)written);
	return true;
}

/* wm_halo_clear_stream_arb. */
static bool
dsp_clear_arb(uint8_t address)
{
	for (uint32_t reg = CS35L41_DSP1_ARB_MSTR0; reg <= CS35L41_DSP1_ARB_MSTR0 + 0x50; reg += 0x10) {
		if (!amp_update(address, reg, 1, 0)) {
			return false;
		}
	}
	for (uint32_t reg = CS35L41_DSP1_ARB_MSTR0; reg <= CS35L41_DSP1_ARB_MSTR0 + 0x50; reg += 0x10) {
		if (!amp_write(address, reg, 0) || !amp_write(address, reg + 4, 0) ||
		    !amp_write(address, reg + 8, 0)) {
			return false;
		}
	}
	for (unsigned i = 0; i < CS35L41_DSP_RATES; i++) {
		if (!amp_write(address, CS35L41_DSP1_ARB_TX1 + 8 * i, CS35L41_HALO_ARB_SEL_DEFAULT) ||
		    !amp_write(address, CS35L41_DSP1_ARB_RX1 + 8 * i, CS35L41_HALO_ARB_SEL_DEFAULT)) {
			return false;
		}
	}
	for (unsigned i = 0; i < CS35L41_DSP_RATES; i++) {
		if (!amp_write(address, CS35L41_DSP1_ARB_IRQ0 + 0x10 * i, CS35L41_HALO_ARB_SEL_DEFAULT) ||
		    !amp_write(address, CS35L41_DSP1_ARB_IRQ0 + 0x10 * i + 4, 0)) {
			return false;
		}
	}
	return amp_write(address, CS35L41_DSP1_INTP_CTL_IRQ_FLUSH, 0x00ffffffu);
}

/* wm_halo_configure_mpu: the bank masks come from the chip's own system information. */
static bool
dsp_configure_mpu(uint8_t address)
{
	/* wm_adsp.c's halo_mpu_access[] in register form: base + HALO_MPU_* (0x43008 .. 0x4305c) */
	static const uint32_t banks[] = {
		0x02BC3008, 0x02BC300C, 0x02BC3014, 0x02BC3018, 0x02BC301C, 0x02BC3020,
		0x02BC3024, 0x02BC302C, 0x02BC3030, 0x02BC3034, 0x02BC3038, 0x02BC303C,
		0x02BC3044, 0x02BC3048, 0x02BC304C, 0x02BC3050, 0x02BC3054, 0x02BC305C,
	};
	uint32_t xm_bank, ym_bank, xm_size, ym_size, xm_acc, ym_acc;

	if (!amp_read(address, CS35L41_DSP1_SYS_ID + 0x38, &xm_bank) ||
	    !amp_read(address, CS35L41_DSP1_SYS_ID + 0x3c, &ym_bank) ||
	    !amp_read(address, CS35L41_DSP1_SYS_ID + 0x10, &xm_size) ||
	    !amp_read(address, CS35L41_DSP1_SYS_ID + 0x18, &ym_size) || xm_bank == 0 || ym_bank == 0) {
		say("cs35l41: %#x: the XM/YM bank sizes could not be read\n", address);
		return false;
	}
	if (!amp_write(address, CS35L41_DSP1_MPU_LOCK_CONFIG, CS35L41_MPU_UNLOCK_0) ||
	    !amp_write(address, CS35L41_DSP1_MPU_LOCK_CONFIG, CS35L41_MPU_UNLOCK_1)) {
		return false;
	}
	xm_acc = (xm_size / xm_bank) >= 32 ? 0xffffffffu : (1u << (xm_size / xm_bank)) - 1;
	ym_acc = (ym_size / ym_bank) >= 32 ? 0xffffffffu : (1u << (ym_size / ym_bank)) - 1;
	if (!amp_write(address, 0x02BC3000, xm_acc) || !amp_write(address, 0x02BC3004, ym_acc)) {
		return false;
	}
	for (unsigned i = 0; i < sizeof(banks) / sizeof(banks[0]); i++) {
		if (!amp_write(address, banks[i], 0)) {
			return false;
		}
	}
	if (!amp_write(address, CS35L41_DSP1_MPU_LOCK_CONFIG, 0)) {
		return false;
	}
	say("cs35l41: %#x: MPU banks %u/%u, XM %u YM %u words, enabled %#x/%#x\n", address, xm_bank, ym_bank,
	    xm_size, ym_size, xm_acc, ym_acc);
	return true;
}

static void
dsp_show_mailbox(uint8_t address, const char *when)
{
	uint32_t scratch[4];

	for (unsigned i = 0; i < 4; i++) {
		scratch[i] = 0;
		if (!amp_read(address, CS35L41_DSP1_SCRATCH1 + 4 * i, &scratch[i])) {
			return;
		}
	}
	say("cs35l41: %#x: %s, SCRATCH %#x %#x %#x %#x\n", address, when, scratch[0], scratch[1], scratch[2],
	    scratch[3]);
}

/* cs35l41_set_csplmboxcmd: the acked mailbox.  wm_halo_event only releases the core; the POST_PMU of
 * DAPM's "Main AMP" (cs35l41_main_amp_event, event 2) then tells the running firmware to RESUME, and
 * without it the image keeps its own output muted however clean the I2S is. */
static bool
dsp_mbox_cmd(uint8_t address, uint32_t cmd, uint32_t expect)
{
	uint32_t status = 0;
	bool ack = false;

	amp_write(address, CS35L41_IRQ2_STATUS2, 1u << CS35L41_MBOX_DRV_SHIFT);
	amp_write(address, CS35L41_IRQ1_STATUS2, 1u << CS35L41_MBOX_FW_SHIFT);
	amp_update(address, CS35L41_IRQ2_MASK2, 1u << CS35L41_MBOX_DRV_SHIFT, 0);
	amp_write(address, CS35L41_DSP_VIRT1_MBOX_1, cmd);
	for (unsigned i = 0; i < 5; i++) {
		delay_for_interval(1, NSEC_PER_MSEC);
		if (!amp_read(address, CS35L41_IRQ1_STATUS2, &status)) {
			break;
		}
		if (status & (1u << CS35L41_MBOX_FW_SHIFT)) {
			amp_write(address, CS35L41_IRQ1_STATUS2, 1u << CS35L41_MBOX_FW_SHIFT);
			ack = true;
			break;
		}
	}
	amp_update(address, CS35L41_IRQ2_MASK2, 1u << CS35L41_MBOX_DRV_SHIFT,
	    1u << CS35L41_MBOX_DRV_SHIFT);
	if (!ack) {
		say("cs35l41: %#x: mailbox command %u not acknowledged\n", address, cmd);
	}
	if (!amp_read(address, CS35L41_DSP_MBOX_2, &status)) {
		return false;
	}
	say("cs35l41: %#x: mailbox command %u, firmware status %u (wanted %u)\n", address, cmd, status, expect);
	return ack && status == expect;
}

/* cs35l41_main_amp_event's second half: the firmware is up, so let it play, and unmask its mailbox
 * interrupt the way the driver leaves IRQ1_MASK2.  RESUME from RUNNING (what a fresh boot reports) or
 * from PAUSED; a firmware asking for reinit gets REINIT. */
static void
dsp_resume(uint8_t address)
{
	uint32_t status = 0;

	if (!dsp_running[address == AMP_RIGHT]) {
		return;
	}
	if (amp_read(address, CS35L41_DSP_MBOX_2, &status) &&
	    status == CS35L41_MBOX_STS_RDY_REINIT) {
		dsp_mbox_cmd(address, CS35L41_MBOX_CMD_REINIT, CS35L41_MBOX_STS_RUNNING);
	} else {
		dsp_mbox_cmd(address, CS35L41_MBOX_CMD_RESUME, CS35L41_MBOX_STS_RUNNING);
	}
	amp_write(address, CS35L41_IRQ1_MASK2, ~(1u << CS35L41_MBOX_FW_SHIFT));
}

/* cs35l41_digital_mute: AMP_DIG_VOL_CTRL, a 0x400 coefficient step down (and 30 ms) for mute, 0 for
 * play.  This is the "cs35l41_digital_mute: 0" in the Android log, after the amp's POST_PMU. */
static void
digital_mute(uint8_t address, bool mute)
{
	if (mute) {
		amp_update(address, CS35L41_AMP_DIG_VOL_CTRL, 0x7ffu << 3, (0x400u << 3) | 0x7u);
		delay_for_interval(30, NSEC_PER_MSEC);
	} else {
		amp_update(address, CS35L41_AMP_DIG_VOL_CTRL, 0x7ffu << 3, 0x4u);
	}
}

static const uint8_t *
dsp_file(const char *const *names, unsigned count, const char **found, uint64_t *size)
{
	for (unsigned i = 0; i < count; i++) {
		const uint8_t *data = hakios_adsp_fw_file(names[i], size);

		if (data != NULL) {
			*found = names[i];
			return data;
		}
	}
	return NULL;
}

/* wm_adsp_load + wm_halo_setup_algs + wm_adsp_load_coeff + wm_halo_event, for one amplifier. */
static bool
dsp_boot(uint8_t address, bool right)
{
	static const char *const revb2[] = {
		"cs35l41-dsp1-spk-prot-revb2-mars.wmfw",
		"cs35l41-dsp1-spk-prot-mars.wmfw",
		"cs35l41-dsp1-spk-prot.wmfw",
	};
	static const char *const plain[] = {
		"cs35l41-dsp1-spk-prot-mars.wmfw",
		"cs35l41-dsp1-spk-prot.wmfw",
	};
	static const char *const revb2_right[] = { "cs35l41-dsp1-spk-prot-revb2-mars.bin" };
	static const char *const revb2_rcv[] = { "cs35l41-dsp1-spk-prot-RCV-revb2-mars.bin" };
	static const char *const plain_right[] = {
		"cs35l41-dsp1-spk-prot-mars.bin",
		"cs35l41-dsp1-spk-prot.bin",
	};
	static const char *const plain_rcv[] = { "cs35l41-dsp1-spk-prot-RCV.bin" };
	const char *name = NULL;
	const uint8_t *data;
	uint64_t size = 0;
	uint32_t revid = 0;
	bool revb2_chip;

	if (!amp_read(address, CS35L41_REVID, &revid)) {
		return false;
	}
	revb2_chip = revid == CS35L41_REVID_B2;
	dsp_ctl_count = 0;
	dsp_alg_count = 0;
	data = dsp_file(revb2_chip ? revb2 : plain, revb2_chip ? 3 : 2, &name, &size);
	if (data == NULL) {
		say("cs35l41: %#x: no .wmfw in /fw; DSP stays off\n", address);
		return false;
	}
	if (!dsp_load(address, name, data, size)) {
		hakios_adsp_fw_free(data, size);
		return false;
	}
	hakios_adsp_fw_free(data, size);
	if (!dsp_read_algs(address)) {
		return false;
	}
	data = dsp_file(revb2_chip ? (right ? revb2_right : revb2_rcv) : (right ? plain_right : plain_rcv),
	    revb2_chip ? 1 : (right ? 2 : 1), &name, &size);
	if (data != NULL) {
		if (!dsp_load_coeff(address, name, data, size)) {
			hakios_adsp_fw_free(data, size);
			return false;
		}
		hakios_adsp_fw_free(data, size);
	} else {
		say("cs35l41: %#x: no coefficient .bin for this amplifier\n", address);
	}

	/* wm_halo_event, POST_PMU: what the driver does before the core is released. */
	dsp_calibration(address, !right);
	/* "DSP1: Setting RX rates/TX rates" and "Set rate 0..7 to 0x1": cs35l41_dsp_init fills both
	 * caches with 0x1, and wm_halo_set_rate_block writes it unmasked into all eight slots. */
	say("cs35l41: %#x: DSP1: Setting RX rates/TX rates\n", address);
	for (unsigned i = 0; i < CS35L41_DSP_RATES; i++) {
		if (!amp_update(address, CS35L41_DSP1_RATE_RX1 + 8 * i, CS35L41_HALO_RATE_MASK, 1) ||
		    !amp_update(address, CS35L41_DSP1_RATE_TX1 + 8 * i, CS35L41_HALO_RATE_MASK, 1)) {
			return false;
		}
	}
	delay_for_interval(300, NSEC_PER_USEC);
	if (!dsp_clear_arb(address) || !amp_write(address, CS35L41_DSP1_INTP_CTL_NMI, 0) ||
	    !dsp_configure_mpu(address)) {
		return false;
	}
	if (!amp_update(address, CS35L41_DSP1_CCM_CORE_CTRL, CS35L41_HALO_CORE_EN, CS35L41_HALO_CORE_EN)) {
		return false;
	}
	dsp_running[right ? 1 : 0] = true;
	dsp_show_mailbox(address, "core enabled");
	say("cs35l41: %#x: DSP1 %s, core released (CCM_CORE_CTRL %#x)\n", address, right ? "right" : "RCV",
	    CS35L41_HALO_CORE_EN);
	return true;
}

/* Android's "speaker" mixer path (mixer_paths_overlay_static.xml) is the one the working phone
 * plays through: "PCM Source = DSP" on both amplifiers, "DSP RX2 Source = ASPRX1" on the right
 * one, "ASP TX2 Source" (right) / "RCV ASP TX1 Source" (RCV) = DSPTX1, "AMP PCM Gain = 18".
 * cs35l41's DAPM does this with the DAC's "PCM Source" mux and the ASPTX Ref route; the register
 * defaults leave DAC_PCM1_SRC at 0x08 (ASPRX), which bypasses the running protection DSP. */
static bool
dsp_route(uint8_t address, bool right)
{
	if (!amp_update(address, CS35L41_DSP1_RX2_SRC, CS35L41_ASP_SOURCE_MASK,
	    right ? CS35L41_INPUT_SRC_ASPRX1 : CS35L41_INPUT_SRC_ASPRX2) ||
	    !amp_update(address, right ? CS35L41_ASP_TX2_SRC : CS35L41_ASP_TX1_SRC,
	    CS35L41_ASP_SOURCE_MASK, CS35L41_INPUT_DSP_TX1) ||
	    !amp_update(address, CS35L41_AMP_GAIN_CTRL, CS35L41_AMP_GAIN_MASK, 18u << 5) ||
	    !amp_update(address, CS35L41_DAC_PCM1_SRC, CS35L41_ASP_SOURCE_MASK, CS35L41_INPUT_DSP_TX1)) {
		return false;
	}
	say("cs35l41: %#x: DAC takes the DSP's TX1, RX2 = %s, ASPTX = DSPTX1, gain 18 dB\n", address,
	    right ? "ASPRX1" : "ASPRX2");
	return true;
}

static void
dsp_stop(uint8_t address, bool right)
{
	uint32_t value = 0;

	if (!dsp_running[right ? 1 : 0]) {
		return;
	}
	/* cs35l41_main_amp_event, POST_PMD (event 8): the mailbox is masked and the firmware told to
	 * PAUSE, then wm_halo_event's PRE_PMD stops the watchdog and releases the core. */
	amp_write(address, CS35L41_IRQ1_MASK2, 0xFFFFFFFF);
	dsp_mbox_cmd(address, CS35L41_MBOX_CMD_PAUSE, CS35L41_MBOX_STS_PAUSED);
	if (amp_read(address, CS35L41_DSP1_WDT_CONTROL, &value)) {
		amp_write(address, CS35L41_DSP1_WDT_CONTROL, value & ~CS35L41_HALO_WDT_EN);
	}
	dsp_show_mailbox(address, "stopping");
	amp_update(address, CS35L41_DSP1_CCM_CORE_CTRL, CS35L41_HALO_CORE_EN, 0);
	(void)dsp_clear_arb(address);
	dsp_running[right ? 1 : 0] = false;
}

static bool
write_patch(uint8_t address, const void *patch, unsigned count)
{
	const struct { uint32_t reg, value; } *p = patch;

	for (unsigned i = 0; i < count; i++) {
		if (!amp_write(address, p[i].reg, p[i].value)) {
			return false;
		}
	}
	return true;
}

#define PATCH(a) write_patch(address, a, sizeof(a) / sizeof(a[0]))

static bool
identify(uint8_t address, const char *name, uint32_t *revid)
{
	uint32_t devid, fabid, relid, mtl, expected;

	if (!amp_read(address, CS35L41_DEVID, &devid) || !amp_read(address, CS35L41_REVID, revid) ||
	    !amp_read(address, CS35L41_FABID, &fabid) || !amp_read(address, CS35L41_RELID, &relid)) {
		say("cs35l41: nobody at I2C %#x (%s): not powered, or not there\n", address, name);
		return false;
	}
	mtl = *revid & CS35L41_MTLREVID_MASK;
	expected = (mtl % 2) ? CS35L41R_CHIP_ID : CS35L41_CHIP_ID;
	say("cs35l41: %s at %#x: DEV %#x REV %#x FAB %#x REL %#x (expected DEV %#x)\n", name, address, devid, *revid, fabid,
	    relid, expected);
	return devid == expected;
}

/*
 * cs35l41_dai_set_sysclk's frame-size monitor.  The CS35L41's FS monitor recognises the ASP frame
 * rate from these windows; the DSP's speaker protection reads it, and the register is behind the
 * test key, so the vendor driver unlocks, writes, and locks.  The value is the vendor's arithmetic
 * for an SCLK at or below 6 MHz: fs1 = 3*ceil(24 MHz/SCLK)+4, fs2 = 5*ceil(24 MHz/SCLK)+4, fs2 in
 * [23:12] -- 52/84 (0x54034) at 1.536 MHz, the fallback's SCLK (28/44, 0x2C01C, at 3.072 MHz).
 * Written on every playback start, as Android does.
 */
static bool
fs_monitor(uint8_t address, const char *name, uint32_t sclk)
{
	uint32_t steps = (24000000u + sclk - 1) / sclk;
	uint32_t fs1 = 3 * steps + 4;
	uint32_t fs2 = 5 * steps + 4;
	uint32_t value = fs1 | ((fs2 << CS35L41_FS2_WINDOW_SHIFT) & CS35L41_FS2_WINDOW_MASK);

	if (!amp_write(address, CS35L41_TEST_KEY_CTL, 0x00000055) ||
	    !amp_write(address, CS35L41_TEST_KEY_CTL, 0x000000AA) ||
	    !amp_write(address, CS35L41_TST_FS_MON0, value) ||
	    !amp_write(address, CS35L41_TEST_KEY_CTL, 0x000000CC) ||
	    !amp_write(address, CS35L41_TEST_KEY_CTL, 0x00000033)) {
		say("cs35l41: %s: the frame-size monitor (%#x) could not be written\n", name, value);
		return false;
	}
	say("cs35l41: %s: frame-size monitor %#x (SCLK %u Hz)\n", name, value, sclk);
	return true;
}

/* Mars's speakers are on TERT_MI2S_RX (mixer_paths.xml), which is cs35l41.c's I2S path
 * (SND_SOC_DAIFMT_CBS_CFS | SND_SOC_DAIFMT_I2S, without CONFIG_TARGET_PRODUCT_CS35L41_TDM): ASP
 * format 2, two 16-bit slots at 48 kHz, 16-bit samples (RX_WL 16, as cs35l41_pcm_hw_params
 * uses params_width), SCLK from the DSP at
 * 2 x 48000 x 16 = 1.536 MHz (cs35l41_pll_sysclk: 1536000 = 0x1B; the fallback from 3.072 MHz/0x21). */
static bool
configure(uint8_t address, bool right)
{
	uint32_t revid = 0;

	if (!identify(address, right ? "right" : "RCV", &revid)) {
		return false;
	}
	amp_write(address, CS35L41_IRQ1_MASK1, CS35L41_INT1_MASK_DEFAULT);
	if (revid == CS35L41_REVID_A0) {
		if (!PATCH(errata_a0)) {
			return false;
		}
	} else if (revid == CS35L41_REVID_B0 || revid == CS35L41_REVID_B2) {
		if (!PATCH(errata_b0)) {
			return false;
		}
	}
	/* the chip's factory trims, unpacked into the trim registers, exactly where cs35l41_probe does it */
	if (!otp_unpack(address, right ? "right" : "RCV")) {
		return false;
	}
	/* cs35l41_probe: the DSP core is held off until wm_adsp has loaded its image */
	if (!amp_write(address, CS35L41_DSP1_CCM_CORE_CTRL, 0)) {
		return false;
	}
	/* cs35l41_dsp_init: RX1/RX2 already take ASPRX1/ASPRX2 at reset; the protection channels
	 * above them are pointed at the chip's own monitors, as the driver does at probe. */
	amp_write(address, CS35L41_DSP1_RX5_SRC, 0x28);  /* VPMON */
	amp_write(address, CS35L41_DSP1_RX6_SRC, 0x21);  /* CLASSH */
	amp_write(address, CS35L41_DSP1_RX7_SRC, 0x3A);  /* TEMPMON */
	amp_write(address, CS35L41_DSP1_RX8_SRC, 0x3B);  /* RSVD */
	/* brownout (cs35l41_probe) */
	amp_update(address, CS35L41_PWR_CTRL3, 0x1000, 0x1000);
	amp_write(address, CS35L41_VPBR_CFG, 0x0200530E);

	/* cs35l41_boost_config for mars-sm8350.dtsi: 1000 nH, 15 uF, 4 A peak.
	 * bst_lbst_val 0, bst_cbst_range 0 -> K1/K2 0x24, slope 0x75, LBST 0,
	 * IPK ((4000 - 1600) / 50) + 0x10 = 0x40. */
	amp_update(address, CS35L41_BSTCVRT_COEFF, 0x0000FFFF, 0x2424);
	amp_update(address, CS35L41_BSTCVRT_SLOPE_LBST, 0x0000FFFF, 0x7500);
	amp_update(address, CS35L41_BSTCVRT_PEAK_CUR, 0x7F, 0x40);
	/* cs35l41_component_probe: cirrus,temp-warn-threshold = 3, cirrus,asp-sdout-hiz = 3 */
	amp_update(address, CS35L41_DTEMP_WARN_THLD, 0x03, 0x03);
	amp_update(address, CS35L41_SP_HIZ_CTRL, 0x03, 0x03);
	/* cirrus,gpio-config2: gpio-src-select = 4 (active low), gpio-output-enable */
	amp_update(address, CS35L41_GPIO2_CTRL1, 0x80000000u, 0);
	amp_update(address, CS35L41_GPIO_PAD_CONTROL, 0x07000000u, 4u << 24);

	/* 48 kHz frame; the DSP is I2S master (CBS_CFS: SCLK and LRCLK in); I2S; 16-bit samples in
	 * 16-bit slots (16-bit fallback: ASP_WIDTH_RX 0x10, was 0x20; TX left at 0x20).  cs35l41_pcm_hw_params:
	 * asp_wl = params_width, asp_width = physical width. */
	amp_update(address, CS35L41_GLOBAL_CLK_CTRL, CS35L41_GLOBAL_FS_MASK, 0x03);
	amp_update(address, CS35L41_SP_FORMAT, CS35L41_ASP_WIDTH_RX_MASK,
	    (uint32_t)CS35L41_ASP_RX_WIDTH << CS35L41_ASP_WIDTH_RX_SHIFT);
	amp_update(address, CS35L41_SP_FORMAT, CS35L41_ASP_WIDTH_TX_MASK, 0x20u << CS35L41_ASP_WIDTH_TX_SHIFT);
	amp_update(address, CS35L41_SP_FORMAT, CS35L41_SP_SCLK_MSTR_MASK, 0);
	amp_update(address, CS35L41_SP_FORMAT, CS35L41_SP_LRCLK_MSTR_MASK, 0);
	amp_update(address, CS35L41_SP_FORMAT, CS35L41_ASP_FMT_MASK, CS35L41_ASP_FMT_I2S << 8);
	amp_update(address, CS35L41_SP_RX_WL, CS35L41_ASP_RX_WL_MASK, 16);
	/* AUDIT 2026-12-03: the ASPTX twin of RX_WL.  cs35l41_pcm_hw_params writes SP_TX_WL with
	 * asp_wl (params_width) on the ASPTX path; this file, like Linux on a playback-only stream,
	 * left it at the chip's reset default 0x18 (24 bits).  With DRE now on, the ASPTX side
	 * carries the DSP's DSPTX1 feedback (dsp_route), so give it the same 16-bit word as the
	 * playback stream instead of the stale 24-bit default. */
	amp_update(address, CS35L41_SP_TX_WL, CS35L41_ASP_TX_WL_MASK, 16);
	amp_update(address, CS35L41_SP_FRAME_RX_SLOT, CS35L41_ASP_RX1_SLOT_MASK, right ? 1 : 0);
	/* cs35l41_pcm_hw_params sets the second slot too, to the opposite channel: RX1 = 1/RX2 = 0
	 * for the right amp, RX1 = 0/RX2 = 1 for the RCV amp.  dsp_route then points the right
	 * amp's DSP RX2 at ASPRX1 (its own slot) and leaves the RCV amp on ASPRX2, so each
	 * protection core reads its own channel and the other one, as Android's does. */
	amp_update(address, CS35L41_SP_FRAME_RX_SLOT, CS35L41_ASP_RX2_SLOT_MASK,
	    (uint32_t)(right ? 0 : 1) << CS35L41_ASP_RX2_SLOT_SHIFT);

	/* PLL: open-loop selection of SCLK at 1.536 MHz, then closed and forced on (set_sysclk). */
	amp_update(address, CS35L41_PLL_CLK_CTRL, CS35L41_PLL_OPENLOOP_MASK, CS35L41_PLL_OPENLOOP_MASK);
	amp_update(address, CS35L41_PLL_CLK_CTRL, CS35L41_REFCLK_FREQ_MASK,
	    (uint32_t)CS35L41_PLL_REFCLK << CS35L41_REFCLK_FREQ_SHIFT);
	amp_update(address, CS35L41_PLL_CLK_CTRL, CS35L41_PLL_CLK_EN_MASK, 0);
	amp_update(address, CS35L41_PLL_CLK_CTRL, CS35L41_PLL_CLK_SEL_MASK, CS35L41_PLLSRC_SCLK);
	amp_update(address, CS35L41_PLL_CLK_CTRL, CS35L41_PLL_OPENLOOP_MASK, 0);
	amp_update(address, CS35L41_PLL_CLK_CTRL, CS35L41_PLL_CLK_EN_MASK, CS35L41_PLL_CLK_EN_MASK);
	amp_update(address, CS35L41_PLL_CLK_CTRL, CS35L41_PLL_FORCE_EN_MASK, CS35L41_PLL_FORCE_EN_MASK);
	/* the same SYSCLK the PLL was just given; without this the DSP's rate monitor sees no frame.
	 * 16-bit fallback: 2 x 48000 x 16 = 1.536 MHz (was 2 * 48000 * 32). */
	if (!fs_monitor(address, right ? "right" : "RCV", 2 * 48000 * 16)) {
		return false;
	}
	amp_update(address, CS35L41_AMP_OUT_MUTE, 1u << CS35L41_AMP_MUTE_SHIFT, 1u << CS35L41_AMP_MUTE_SHIFT);
	return true;
}

static void
power(bool on)
{
	if (!on) {
		amp_update(AMP_RIGHT, CS35L41_PWR_CTRL1, CS35L41_GLOBAL_EN_MASK, 0);
		amp_update(AMP_RCV, CS35L41_PWR_CTRL1, CS35L41_GLOBAL_EN_MASK, 0);
		delay_for_interval(2, NSEC_PER_MSEC);
		amp_write(AMP_RIGHT, CS35L41_IRQ1_STATUS1, CS35L41_PDN_DONE_MASK);
		amp_write(AMP_RCV, CS35L41_IRQ1_STATUS1, CS35L41_PDN_DONE_MASK);
		write_patch(AMP_RCV, pdn_patch, sizeof(pdn_patch) / sizeof(pdn_patch[0]));
		write_patch(AMP_RIGHT, pdn_patch, sizeof(pdn_patch) / sizeof(pdn_patch[0]));
		amp_update(AMP_RCV, CS35L41_PWR_CTRL2,
		    CS35L41_PWR_CTRL2_AMP_BOOST | CS35L41_PWR_CTRL2_MONITORS, 0);
		amp_update(AMP_RIGHT, CS35L41_PWR_CTRL2,
		    CS35L41_PWR_CTRL2_AMP_BOOST | CS35L41_PWR_CTRL2_MONITORS, 0);
		amp_update(AMP_RCV, CS35L41_PWR_CTRL3, CS35L41_PWR_CTRL3_CLASSH | CS35L41_PWR_CTRL3_DRE, 0);
		amp_update(AMP_RIGHT, CS35L41_PWR_CTRL3, CS35L41_PWR_CTRL3_CLASSH | CS35L41_PWR_CTRL3_DRE, 0);
		return;
	}
	/* DAPM's "Main AMP" widget: PWR_CTRL2 bit 0 is the output stage's own enable, and bits 5:4
	 * select the boost (BST_EN = 2); set both before the POST_PMU that raises GLOBAL_EN.
	 * GLOBAL_EN without them leaves the amplifier powered and quiet.
	 *
	 * The same DAPM pass also powers the widgets this direct path used to leave off: the five
	 * monitor ADC widgets ("VMON ADC" PWR_CTRL2 bit 12, "IMON ADC" 13, "VPMON ADC" 8,
	 * "VBSTMON ADC" 9, "TEMPMON ADC" 10; cs35l41_dapm_widgets) and "CLASS H" (PWR_CTRL3
	 * bit 4).  They are on the ASPRX1 -> DSP1 and CLASS H -> Main AMP paths, so Linux sets
	 * them on every speaker playback; cs35l41_dsp_init points DSP1 RX5..RX8 at
	 * VPMON/CLASSH/TEMPMON, and the speaker-protection firmware reads these as feedback.
	 *
	 * AUDIT 2026-12-03: PWR_CTRL3 bit 20 (DRE) is set with CLASS H, the way the vendor map's
	 * "DRE" <- "CLASS H" powers it whenever "DRE Switch" is on; this file never wrote it and
	 * the reset default (0x01000010) has it clear, so every run so far played with DRE off. */
	amp_update(AMP_RCV, CS35L41_PWR_CTRL3, CS35L41_PWR_CTRL3_CLASSH | CS35L41_PWR_CTRL3_DRE,
	    CS35L41_PWR_CTRL3_CLASSH | CS35L41_PWR_CTRL3_DRE);
	amp_update(AMP_RIGHT, CS35L41_PWR_CTRL3, CS35L41_PWR_CTRL3_CLASSH | CS35L41_PWR_CTRL3_DRE,
	    CS35L41_PWR_CTRL3_CLASSH | CS35L41_PWR_CTRL3_DRE);
	amp_update(AMP_RCV, CS35L41_PWR_CTRL2,
	    CS35L41_PWR_CTRL2_AMP_BOOST | CS35L41_PWR_CTRL2_MONITORS,
	    CS35L41_PWR_CTRL2_AMP_BOOST | CS35L41_PWR_CTRL2_MONITORS);
	amp_update(AMP_RIGHT, CS35L41_PWR_CTRL2,
	    CS35L41_PWR_CTRL2_AMP_BOOST | CS35L41_PWR_CTRL2_MONITORS,
	    CS35L41_PWR_CTRL2_AMP_BOOST | CS35L41_PWR_CTRL2_MONITORS);
	write_patch(AMP_RCV, pup_patch, sizeof(pup_patch) / sizeof(pup_patch[0]));
	write_patch(AMP_RIGHT, pup_patch, sizeof(pup_patch) / sizeof(pup_patch[0]));
	amp_update(AMP_RCV, CS35L41_PWR_CTRL1, CS35L41_GLOBAL_EN_MASK, 1);
	amp_update(AMP_RIGHT, CS35L41_PWR_CTRL1, CS35L41_GLOBAL_EN_MASK, 1);
	delay_for_interval(1100, NSEC_PER_USEC);
	dsp_resume(AMP_RCV);
	dsp_resume(AMP_RIGHT);
	amp_update(AMP_RCV, CS35L41_AMP_OUT_MUTE, 1u << CS35L41_AMP_MUTE_SHIFT, 0);
	amp_update(AMP_RIGHT, CS35L41_AMP_OUT_MUTE, 1u << CS35L41_AMP_MUTE_SHIFT, 0);
}

/* ---- what the sound driver asks of the amplifiers ---------------------------------------------------- */

/*
 * What the amplifiers see of the interface they are wired to.
 *
 * CLOCK_DETECT_1 reports the clocks the part has actually seen; the IRQ1
 * status and raw status registers report a receive error on the interface.
 * Together they separate "the DSP is sending" from "the amplifier never saw
 * a bit clock", which is the whole difference between a format problem and a
 * wire or pin problem.  Called while the port is running.
 */
void
hakios_cs35l41_status(const char *why)
{
	static const struct { uint32_t reg; const char *name; } regs[] = {
		{ 0x00000000, "DEVID" },
		{ 0x00000004, "REVID" },
		{ 0x00002014, "PWR_CTRL1" },
		{ 0x00002018, "PWR_CTRL2" },
		{ 0x0000201c, "PWR_CTRL3" },
		{ 0x00002024, "AMP_OUT_MUTE" },
		{ 0x00006000, "AMP_DIG_VOL_CTRL" },
		{ 0x00014000, "CLOCK_DETECT_1" },
		{ 0x00014004, "CLOCK_DETECT_2" },
		{ 0x00014008, "CLOCK_DETECT_3" },
		{ 0x0001400c, "CLOCK_DETECT_4" },
		{ 0x00014010, "CLOCK_DETECT_5" },
		{ 0x00004800, "ASP_CONTROL1" },
		{ 0x00004804, "ASP_CONTROL2" },
		{ 0x00004808, "ASP_CONTROL3" },
		{ 0x00004854, "ASP_CONTROL4" },
		{ 0x00011000, "GPIO_STATUS1" },
		{ 0x00010010, "IRQ1_STATUS1" },
		{ 0x00010014, "IRQ1_STATUS2" },
		{ 0x00010018, "IRQ1_STATUS3" },
		{ 0x0001001c, "IRQ1_STATUS4" },
		{ 0x00010090, "IRQ1_RAW1" },
		{ 0x00010094, "IRQ1_RAW2" },
		{ 0x00010098, "IRQ1_RAW3" },
		{ 0x0001009c, "IRQ1_RAW4" },
	};
	static const uint8_t amps[] = { 0x40, 0x42 };
	uint32_t value;

	say("cs35l41: what the amplifiers see (%s)\n", why);
	for (unsigned a = 0; a < sizeof(amps); a++) {
		for (unsigned r = 0; r < sizeof(regs) / sizeof(regs[0]); r++) {
			value = 0;
			if (!amp_read(amps[a], regs[r].reg, &value)) {
				say("cs35l41: 0x%02x %s (0x%05x): no answer\n",
				    amps[a], regs[r].name, regs[r].reg);
				continue;
			}
			say("cs35l41: 0x%02x %s (0x%05x) = 0x%08x\n",
			    amps[a], regs[r].name, regs[r].reg, value);
		}
	}
}

void
hakios_cs35l41_init(void)
{
	uint32_t probe = 0;

	if (!PE_parse_boot_argn("cs35l41", &probe, sizeof(probe)) || probe == 0) {
		return;
	}
	if (!mapped) {
		tlmm = ml_io_map(TLMM_PHYS, TLMM_SIZE);
		mapped = true;
	}
	reset_line(false);
	delay_for_interval(2, NSEC_PER_MSEC);
	reset_line(true);
	delay_for_interval(2, NSEC_PER_MSEC);
	{
		uint32_t revid = 0;
		identify(AMP_RCV, "RCV", &revid);
		identify(AMP_RIGHT, "right", &revid);
	}
}

/* Found, out of reset, told the I2S format, powered down and muted: ready for the port's clock. */
bool
hakios_cs35l41_prepare(void)
{
	uint32_t status = 0;

	if (ready) {
		return true;
	}
	if (!mapped) {
		tlmm = ml_io_map(TLMM_PHYS, TLMM_SIZE);
		mapped = true;
	}
	reset_line(false);
	delay_for_interval(2, NSEC_PER_MSEC);
	reset_line(true);
	delay_for_interval(2, NSEC_PER_MSEC);
	for (unsigned tries = 0; tries < 100; tries++) {
		if (amp_read(AMP_RCV, CS35L41_IRQ1_STATUS4, &status) && (status & CS35L41_OTP_BOOT_DONE)) {
			break;
		}
		delay_for_interval(1000, NSEC_PER_USEC);
	}
	if (!(status & CS35L41_OTP_BOOT_DONE)) {
		say("cs35l41: OTP boot did not finish (status4 %#x)\n", status);
		return false;
	}
	if (amp_read(AMP_RCV, CS35L41_IRQ1_STATUS3, &status) && (status & CS35L41_OTP_BOOT_ERR)) {
		say("cs35l41: OTP boot reported an error (%#x)\n", status);
		return false;
	}
	if (!configure(AMP_RCV, false) || !configure(AMP_RIGHT, true)) {
		return false;
	}
	power(false);
	ready = true;
	say("cs35l41: both amplifiers are configured for TERT_MI2S_RX (0x1004), I2S, two 16-bit slots at 48 kHz, "
	    "16-bit samples; mute on, waiting for the DSP's clock\n");
	return true;
}

bool
hakios_cs35l41_start(void)
{
	if (!ready) {
		return false;
	}
	/* DAPM powers the monitor ADC widgets and CLASS H before the DSP1 widget's POST_PMU run
	 * sequence, and cs35l41_dsp_init feeds DSP1 RX5..RX8 from VPMON/CLASSH/TEMPMON; the
	 * protection firmware must find its feedback there when the core is released, not later. */
	amp_update(AMP_RCV, CS35L41_PWR_CTRL2, CS35L41_PWR_CTRL2_MONITORS, CS35L41_PWR_CTRL2_MONITORS);
	amp_update(AMP_RIGHT, CS35L41_PWR_CTRL2, CS35L41_PWR_CTRL2_MONITORS, CS35L41_PWR_CTRL2_MONITORS);
	amp_update(AMP_RCV, CS35L41_PWR_CTRL3, CS35L41_PWR_CTRL3_CLASSH, CS35L41_PWR_CTRL3_CLASSH);
	amp_update(AMP_RIGHT, CS35L41_PWR_CTRL3, CS35L41_PWR_CTRL3_CLASSH, CS35L41_PWR_CTRL3_CLASSH);
	if (!dsp_boot(AMP_RCV, false) || !dsp_boot(AMP_RIGHT, true)) {
		say("cs35l41: the DSP image is not loaded; the amplifiers are left off\n");
		return false;
	}
	/* PCM Source = DSP before GLOBAL_EN: the HAL does the same from the "speaker" path, and the
	 * amplifier is still muted here, so the mux changes nothing audible. */
	if (!dsp_route(AMP_RCV, false) || !dsp_route(AMP_RIGHT, true)) {
		say("cs35l41: the DSP's PCM path could not be set; the amplifiers are left off\n");
		return false;
	}
	/* cs35l41's DAPM marks ASPRX1/ASPRX2 when "AMP Playback" is active, before the DSP1 and
	 * Main AMP widgets are powered; without these two SP_ENABLES bits the receiver is fed I2S
	 * but consumes no slot.  Same order here: the receiver first, then the output stage. */
	amp_update(AMP_RCV, CS35L41_SP_ENABLES, CS35L41_ASP_RX1_EN | CS35L41_ASP_RX2_EN,
	    CS35L41_ASP_RX1_EN | CS35L41_ASP_RX2_EN);
	amp_update(AMP_RIGHT, CS35L41_SP_ENABLES, CS35L41_ASP_RX1_EN | CS35L41_ASP_RX2_EN,
	    CS35L41_ASP_RX1_EN | CS35L41_ASP_RX2_EN);
	power(true);
	digital_mute(AMP_RCV, false);
	digital_mute(AMP_RIGHT, false);
	started = true;
	say("cs35l41: amplifiers enabled and unmuted (global enable, PA on, ASPRX1/2 on, AMP_OUT_MUTE 0, "
	    "digital mute 0)\n");
	return true;
}

void
hakios_cs35l41_stop(void)
{
	if (!started) {
		return;
	}
	/* the DAC is taken off the DSP before its core stops; then the digital/analog mutes */
	amp_update(AMP_RCV, CS35L41_DAC_PCM1_SRC, CS35L41_ASP_SOURCE_MASK, 0);
	amp_update(AMP_RIGHT, CS35L41_DAC_PCM1_SRC, CS35L41_ASP_SOURCE_MASK, 0);
	dsp_stop(AMP_RCV, false);
	dsp_stop(AMP_RIGHT, true);
	digital_mute(AMP_RCV, true);
	digital_mute(AMP_RIGHT, true);
	amp_update(AMP_RCV, CS35L41_AMP_OUT_MUTE, 1u << CS35L41_AMP_MUTE_SHIFT, 1u << CS35L41_AMP_MUTE_SHIFT);
	amp_update(AMP_RIGHT, CS35L41_AMP_OUT_MUTE, 1u << CS35L41_AMP_MUTE_SHIFT, 1u << CS35L41_AMP_MUTE_SHIFT);
	amp_update(AMP_RCV, CS35L41_SP_ENABLES, CS35L41_ASP_RX1_EN | CS35L41_ASP_RX2_EN, 0);
	amp_update(AMP_RIGHT, CS35L41_SP_ENABLES, CS35L41_ASP_RX1_EN | CS35L41_ASP_RX2_EN, 0);
	power(false);
	started = false;
	say("cs35l41: muted and powered down\n");
}

void
hakios_cs35l41_quiesce(void)
{
	if (!started) {
		return;
	}
	amp_update(AMP_RCV, CS35L41_PWR_CTRL1, CS35L41_GLOBAL_EN_MASK, 0);
	amp_update(AMP_RIGHT, CS35L41_PWR_CTRL1, CS35L41_GLOBAL_EN_MASK, 0);
	started = false;
}

bool
hakios_cs35l41_healthy(void)
{
	uint32_t status = 0;

	return !(amp_read(AMP_RCV, CS35L41_IRQ1_STATUS1, &status) && (status & CS35L41_PDN_DONE_MASK));
}
