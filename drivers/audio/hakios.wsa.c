/*
 * The WSA883x / WSA macro / SoundWire speaker path for mars.
 *
 * The phone's own DTB has (devices/mars/prebuilt/device-tree.dtb):
 *   bolero-cdc/wsa-macro@3240000 with wsa_swr_master, and the alias swr0
 *   qcom,msm-dai-cdc-dma/qcom,msm-dai-wsa-cdc-dma-{0-rx,0-tx,1-rx,1-tx,2-tx}
 *     (device ids 0xb000, 0xb001, 0xb002, 0xb003, 0xb005; there is no 0xb004)
 *   spkr_1_sd_n on tlmm gpio 15, spkr_2_sd_n on gpio 42
 *   the LPI pin controller lpi_pinctrl@33c0000 and its slew register at 0x355a000
 *   wsa_swr_clk_data_pinctrl, qcom,lpi-gpios, qcom,tlmm-pins = <0xb3>, aud_active
 *     <clk_active data_active> / aud_sleep <clk_sleep data_sleep>; the clock is LPI
 *     gpio 10 and the data is LPI gpio 11, both function func2 (the node's own
 *     states: active drive 2, slew-rate 1, clk bias-disable / data bias-bus-hold;
 *     sleep drive 2, input-enable, bias-pull-down), with lpi offsets 0xa000 and
 *     0xb000 from qcom,lpi-offset-tbl and gpios-count 0x0f
 *
 * That dtb has been stripped of every property on the audio codec nodes: the
 * wsa-macro node is a name and a phandle, wsa_swr_master is a name, and there is
 * no wsa883x node at all.  So the numerical facts below come from the vendor
 * modules (no source) and from the repo's upstream bindings, not from the dtb:
 *
 *   wsa_macro_dlkm.ko  wsa_macro_probe() ioremaps its resource with devm_ioremap
 *                      size 0x1000, so the WSA macro window is 0x1000 bytes.
 *                      The bindings agree: reg = <0x3240000 0x1000> (sm8250).
 *                      Its MCLK is not in the macro window: wsa_macro_mclk_enable()
 *                      gets dev_get_regmap(dev->parent) and writes 0x2000/0x2004/0x2088
 *                      through bolero_clk_rsc_request_clock()/bolero_clk_rsc_fs_gen_request().
 *                      DT contract: qcom,wsa-swr-gpios, qcom,is-used-swr-gpio,
 *                      qcom,default-clk-id, qcom,mux0-clk-id, qcom,wsa-bcl-pmic-params.
 *
 *   swr_ctrl_dlkm.ko   swrm_probe() ioremaps "swrm-io-base" with size 0x1954, so the
 *                      SWR master window is 0x1954 bytes and its base comes from that
 *                      property, not from a reg resource.  It reads qcom,swr-master-version
 *                      and, when the property is absent, falls back to 0x01060000
 *                      (v1.6.0).  qcom,swr_master_id is required (probe errors without
 *                      it); qcom,swrm-hctl-reg ioremaps 4 bytes; also
 *                      qcom,swr-num-dev, qcom,swr-num-ports, qcom,swr-port-mapping,
 *                      qcom,swr-phy-dev-addr, qcom,swr-wakeup-irq,
 *                      qcom,swr-mstr-irq-wakeup-capable, qcom,dynamic-port-map-supported
 *                      (compiled default 1), qcom,is-always-on, qcom,swr-clock-stop-mode0,
 *                      qcom,disable-div2-clk-switch.
 *
 *   wsa883x_dlkm.ko    regmap: 16-bit register, 8-bit value, max_register 0x35ff,
 *                      349 default pairs (2792 bytes at .data 0x4a0), the 50-entry
 *                      reg_init at .rodata 0x1508.  Swr device id is the bare name
 *                      "wsa883x" (mfg/part ids are zero, so matching is by name,
 *                      not by id); probe programs 0x3487 and 0x3488.. with the WSA
 *                      device count, then swr_get_logical_dev_num() takes the
 *                      enumerated SoundWire address.  The DAC port index is
 *                      validated 1..8; the actual port comes from the master's
 *                      port mapping.  Supplies come from msm_cdc_get_power_supplies()
 *                      on the addressable speaker node; SD_N is qcom,spkr-sd-n-node,
 *                      plus qcom,bolero-handle and qcom,wsa-prefix.
 *
 * The vendor audio (vendor-root/etc/audio/sku_shima) reaches the speakers as
 * WSA_CDC_DMA_RX_0 with SpkrLeft/SpkrRight SWR DAC_Port switches and
 * WSA_SPKR_VI_1/2 feedback; the machine driver adds qcom,wsa-max-devs and
 * qcom,cps_wsa_vbatt_temp_reg_addr.
 *
 * PUBLIC-SOURCE CORRECTION (2026-12-03).  The mars board DTS is public in
 * LineageOS/android_kernel_xiaomi_sm8350, branch lineage-24.0:
 *   arch/arm64/boot/dts/vendor/qcom/mars-audio-overlay.dtsi
 *   arch/arm64/boot/dts/vendor/qcom/mars-sm8350.dtsi
 * It switches this whole path off: qcom,wsa-max-devs = <0>;
 * qcom,swr-dmic-max-devs = <0>; &wsa_macro { status = "disabled" };
 * wsa_swr_gpios, wsa_spkr_en1, wsa_spkr_en2, swr_dmic_01..04 and swr_haptics
 * are disabled; qcom,msm_audio_ssr_devs lists bolero and cs35l41_1/2 only.
 * mars-sm8350.dtsi carries the speaker amps on qupv3_se8_i2c: cs35l41@40 and
 * cs35l41@42 ("cirrus,cs35l41", reset-gpios tlmm 15, interrupts 44/116,
 * cirrus,is-mars-pa, sound-name-prefix "RCV" / cirrus,right-channel-amp).
 * So mars plays through the bolero codec plus two I2C cs35l41 amps, not
 * through SoundWire/WSA883x, and GPIO15 is the cs35l41 reset line, not a
 * WSA SD_N.  Everything below is kept as reference data only (upstream
 * SM8250 WSA nodes, vendor module facts); none of it is this board's wiring.
 *
 * The board overlay is still absent locally: no dtbo partition image exists under
 * /opt/hackios (searched devices/mars/prebuilt/device-tree.dtb and its nine
 * embedded DTBs, boot_a.img, vendor_boot.img, rom/vendor.img, rom/super.img), so
 * the swrm-io-base/wsa883x node/supply/bank values are not in this tree and are
 * deliberately not guessed.
 *
 * This file is still only names, addresses and the vendor's data.  Nothing is
 * mapped, no register/clock/rail/pin is written: the macro's clocks and power,
 * the SWR master and the SD_N pins belong to the audio DSP until ownership is
 * worked out.  hakios_wsa_probe() is the read-only entry; it only prints the
 * plan, the values that are now known, the DT contract that is missing, and
 * what still has to be resolved.  The redwood hakios.sound.c/hakios.speaker.c
 * path is not applicable to mars and is not used here.
 *
 * What the analysis below settles: the samples never come through this
 * processor.  They go through the DSP's AFE/ADM/ASM on port 0xb000
 * (WSA_CDC_DMA_RX_0), as the redwood path and the microphone's already do; what
 * is left for the AP here is the codec alone (macro clock, SWR master,
 * WSA883x, SD_N).  See "the samples' way" below.
 */
#include <stdint.h>
#include <sys/systm.h>

/* ---- addresses from the DTB ---------------------------------------------------- */

#define HAKIOS_WSA_MACRO_BASE		0x3240000u	/* bolero-cdc/wsa-macro@3240000 */
#define HAKIOS_WSA_MACRO_SIZE		0x1000u		/* wsa_macro_probe: devm_ioremap size */
#define HAKIOS_WSA_SWR_SIZE		0x1954u		/* swrm_probe: devm_ioremap size */
#define HAKIOS_WSA_SWR_VERSION_DEFAULT	0x01060000u	/* swrm_probe fallback, v1.6.0 */
#define HAKIOS_WSA_DAI_RX		0xb000u		/* WSA_CDC_DMA_RX_0 */
#define HAKIOS_WSA_DAI_TX		0xb001u		/* WSA_CDC_DMA_TX_0 */
#define HAKIOS_WSA_DAI_LAST		0xb005u		/* WSA_CDC_DMA_TX_2; 0xb004 is absent */

#define HAKIOS_LPASS_LPI_TLMM_BASE	0x33c0000u	/* q6core-audio/lpi_pinctrl@33c0000 */
#define HAKIOS_LPASS_SLEW_BASE		0x355a000u	/* qcom,slew-reg of that node */
#define HAKIOS_TLMM_BASE		0xf000000u	/* the SD_N pins' controller */
#define HAKIOS_TLMM_SIZE		0x1000000u

#define HAKIOS_WSA_SPKR1_SD_N_GPIO	15u		/* dt: spkr_1_sd_n */
#define HAKIOS_WSA_SPKR2_SD_N_GPIO	42u		/* dt: spkr_2_sd_n */

/* ---- the SoundWire clock/data pins, from the mars board dtb --------------------- */

#define HAKIOS_WSA_SWR_PINCTRL_NODE	"q6core-audio/wsa_swr_clk_data_pinctrl"
#define HAKIOS_WSA_SWR_PINCTRL_COMPAT	"qcom,msm-cdc-pinctrl"
#define HAKIOS_WSA_SWR_LPI_GPIO_CLK	10u		/* dt: wsa_swr_clk_pin */
#define HAKIOS_WSA_SWR_LPI_GPIO_DATA	11u		/* dt: wsa_swr_data_pin */
#define HAKIOS_WSA_SWR_LPI_FUNC		"func2"		/* dt: mux function */
#define HAKIOS_WSA_SWR_LPI_CLK_OFFSET	0xa000u		/* qcom,lpi-offset-tbl[10] */
#define HAKIOS_WSA_SWR_LPI_DATA_OFFSET	0xb000u		/* qcom,lpi-offset-tbl[11] */
#define HAKIOS_WSA_SWR_LPI_GPIO_COUNT	0x0fu		/* dt: qcom,gpios-count */
#define HAKIOS_WSA_SWR_TLMM_PIN		0xb3u		/* dt: qcom,tlmm-pins */

/* ---- the codec on SoundWire, from vendor wsa883x_dlkm.ko ------------------------ */

#define HAKIOS_WSA883X_SWR_NAME		"wsa883x"	/* vendor wsa883x_swr_id */
#define HAKIOS_WSA883X_COMPATIBLE	"qcom,wsa883x"	/* vendor wsa883x_swr_dt_match */
#define HAKIOS_WSA883X_MAX_REG		0x35ffu		/* vendor wsa883x_regmap_config */
#define HAKIOS_WSA883X_REG_BITS		16u		/* vendor wsa883x_regmap_config */
#define HAKIOS_WSA883X_VAL_BITS		8u		/* vendor wsa883x_regmap_config */
#define HAKIOS_WSA883X_DEFAULTS		349u		/* reg_default pairs, .data 0x4a0 */
#define HAKIOS_WSA883X_DEV1_REG		0x3487u		/* swr_probe: device 1 present */
#define HAKIOS_WSA883X_DEVN_REG		0x3488u		/* swr_probe: devices 2.. (count-1) */
#define HAKIOS_WSA883X_DAC_PORT_MIN	1u		/* swr_probe: port-1 must be <= 7 */
#define HAKIOS_WSA883X_DAC_PORT_MAX	8u
#define HAKIOS_WSA883X_SD_N_PROP	"qcom,spkr-sd-n-node"
#define HAKIOS_WSA883X_BOLERO_PROP	"qcom,bolero-handle"
#define HAKIOS_WSA883X_PREFIX_PROP	"qcom,wsa-prefix"

/* The WSA883x power-on register table from wsa883x_dlkm.ko (reg_init, .rodata+0x1508,
 * 0xc8 bytes: 50 little-endian u16 register/value pairs).  Data only; it is not written
 * until the LPASS/WSA macro clock, the SWR master and the SD_N pins are owned. */
struct hakios_wsa_reg {
	uint16_t reg;
	uint16_t value;
};

static const struct hakios_wsa_reg hakios_wsa883x_reg_init[] = {
	{ 0x3416, 0x0001 }, { 0x3014, 0x40e0 }, { 0x301d, 0x0202 }, { 0x3433, 0x0aff },
	{ 0x3434, 0x080f }, { 0x3435, 0xf3ff }, { 0x3436, 0x0707 }, { 0x3437, 0x79ff },
	{ 0x3438, 0x0203 }, { 0x3439, 0x0bff }, { 0x343a, 0x0203 }, { 0x343b, 0x8aff },
	{ 0x343c, 0x9bff }, { 0x343d, 0x68ff }, { 0x343e, 0x54ff }, { 0x343f, 0xf2ff },
	{ 0x3440, 0x203f }, { 0x3441, 0x83ff }, { 0x3442, 0x7fff }, { 0x3443, 0x9dff },
	{ 0x3444, 0x82ff }, { 0x3445, 0x8bff }, { 0x3446, 0x9bff }, { 0x3447, 0x3fff },
	{ 0x300d, 0x2060 }, { 0x346c, 0x90f0 }, { 0x346e, 0x0010 }, { 0x3044, 0x4078 },
	{ 0x346c, 0x0207 }, { 0x347d, 0x0f0f }, { 0x347e, 0x00ff }, { 0x347f, 0x00ff },
	{ 0x347c, 0x0101 }, { 0x3478, 0x0a0e }, { 0x3479, 0x0c0c }, { 0x347a, 0x021f },
	{ 0x3424, 0x0207 }, { 0x3425, 0x0207 }, { 0x3581, 0x49ff }, { 0x3582, 0x80c0 },
	{ 0x3583, 0xc9ff }, { 0x3584, 0x40c0 }, { 0x3478, 0x0101 }, { 0x3019, 0x0040 },
	{ 0x301e, 0x0404 }, { 0x301e, 0x0202 }, { 0x305d, 0x0060 }, { 0x346d, 0x203e },
	{ 0x305e, 0x1b1f }, { 0x3053, 0x6060 },
};

#define HAKIOS_WSA_REG_COUNT \
	((unsigned)(sizeof(hakios_wsa883x_reg_init) / sizeof(hakios_wsa883x_reg_init[0])))

/* ---- the samples' way: the DSP's AFE, not this processor ------------------------ */

/* Nothing here can carry the samples, and nothing here should try.  The CDC DMA engine that feeds
 * the SoundWire frame generator, its FIFOs and the DSP's mixing all live in LPASS, which belongs to
 * the audio DSP (hakios.adsp.c: reading an LPASS clock register ends this kernel with an external
 * abort).  So mars's playback is the same three-service path hakios.sound.c and hakios.mic.c
 * already speak, on mars's own port:
 *
 *   AFE  port 0xb000 (WSA_CDC_DMA_RX_0; the DAI ids of the DTB are the AFE's port numbers), set up
 *        with the codec DMA parameter - AFE_MODULE_AUDIO_DEV_INTERFACE 0x1020c and
 *        AFE_PARAM_ID_CODEC_DMA_CONFIG 0x102b8, module and parameter hakios.mic.c already uses for
 *        the capture port 0xb037 - 2 channels of 16 bits at 48 kHz, both slots (mask 3).  No TDM
 *        group, no bit clock, no slot map: those are the redwood 0x9000's, and shima's WSA ports
 *        take none of them.
 *   ADM  a playback device path opened on that port, no processing (topology 0x10312)
 *   ASM  session 1 / stream 1 opened for writing 16-bit linear PCM, routed through that path, fed
 *        from our memory through the SMMU (stream 0x1801), exactly as hakios.sound.c does
 *
 * The last link is already in the tree: the sink of /dev/hakios-audio (hakios.audio.c,
 * hakios_audio_set_sink()).  That is the whole Darwin side too - mediaserverd's HAL loads
 * HakiosAudio.driver (userland/src/audio_plugin.c, AudioServerPlugIn, the "Speaker" device), which
 * writes to /dev/hakios-audio; nothing there needs to know which amplifier plays.
 *
 * What this processor still owes the path is only the codec side: the LPASS audio hardware vote
 * (without it the macro block cannot be touched at all), the WSA MCLK in the bolero regmap, the
 * SWR master, the WSA883x over SoundWire, and the two SD_N pins.  There is no AP-side DMA for the
 * samples, so "direct AP WSA MMIO playback" is not a shorter path - it is not a path.
 */
#define HAKIOS_WSA_AFE_PORT		0xb000u		/* WSA_CDC_DMA_RX_0, the AFE's own number */
#define HAKIOS_WSA_AFE_CDC_DMA_MODULE	0x0001020cu	/* AFE_MODULE_AUDIO_DEV_INTERFACE */
#define HAKIOS_WSA_AFE_CDC_DMA_PARAM	0x000102b8u	/* AFE_PARAM_ID_CODEC_DMA_CONFIG */
#define HAKIOS_WSA_ADM_TOPOLOGY		0x00010312u	/* no processing */
#define HAKIOS_WSA_ASM_SESSION		1u
#define HAKIOS_WSA_ASM_STREAM_PORT	((HAKIOS_WSA_ASM_SESSION << 8) | 1u)
#define HAKIOS_WSA_PCM_RATE		48000u
#define HAKIOS_WSA_PCM_BITS		16u
#define HAKIOS_WSA_PCM_CHANNELS		2u
#define HAKIOS_WSA_PCM_MASK		0x3u		/* both channels' slots */
#define HAKIOS_WSA_SMMU_STREAM		0x1801u		/* qcom,msm-audio-ion */

/* ---- the blocks the path would use, with what the DTB does not say -------------- */

struct hakios_wsa_block {
	const char *what;
	const char *dt_path;
	uint64_t base;
	uint64_t size;			/* 0: not in this dtb (see the gaps) */
	const char *base_source;	/* where a missing base comes from */
};

static const struct hakios_wsa_block hakios_wsa_blocks[] = {
	{ "WSA macro", "bolero-cdc/wsa-macro@3240000", HAKIOS_WSA_MACRO_BASE,
	    HAKIOS_WSA_MACRO_SIZE, NULL },
	{ "WSA SWR master", "wsa-macro@3240000/wsa_swr_master (swr0)", 0,
	    HAKIOS_WSA_SWR_SIZE, "dt property swrm-io-base, absent" },
	{ "LPASS LPI TLMM", "q6core-audio/lpi_pinctrl@33c0000",
	    HAKIOS_LPASS_LPI_TLMM_BASE, 0, NULL },
	{ "LPASS LPI slew", "q6core-audio/lpi_pinctrl@33c0000 qcom,slew-reg",
	    HAKIOS_LPASS_SLEW_BASE, 0, NULL },
	{ "TLMM, the SD_N pins", "/soc/pinctrl@f000000", HAKIOS_TLMM_BASE,
	    HAKIOS_TLMM_SIZE, NULL },
};

#define HAKIOS_WSA_BLOCK_COUNT \
	((unsigned)(sizeof(hakios_wsa_blocks) / sizeof(hakios_wsa_blocks[0])))

/* ---- the CDMA DAI devices (vendor: WSA_CDC_DMA_*) ------------------------------- */

struct hakios_wsa_dai {
	const char *name;
	unsigned id;
};

static const struct hakios_wsa_dai hakios_wsa_dais[] = {
	{ "WSA_CDC_DMA_RX_0", 0xb000u },	/* dt: msm-dai-wsa-cdc-dma-0-rx */
	{ "WSA_CDC_DMA_TX_0", 0xb001u },	/* dt: msm-dai-wsa-cdc-dma-0-tx */
	{ "WSA_CDC_DMA_RX_1", 0xb002u },	/* dt: msm-dai-wsa-cdc-dma-1-rx */
	{ "WSA_CDC_DMA_TX_1", 0xb003u },	/* dt: msm-dai-wsa-cdc-dma-1-tx */
	{ "WSA_CDC_DMA_TX_2", 0xb005u },	/* dt: msm-dai-wsa-cdc-dma-2-tx; no RX_2 */
};

#define HAKIOS_WSA_DAI_COUNT \
	((unsigned)(sizeof(hakios_wsa_dais) / sizeof(hakios_wsa_dais[0])))

/* ---- the two SD_N pins, with the DTB's own pin configurations -------------------- */

struct hakios_wsa_pin {
	const char *name;
	unsigned gpio;
	unsigned active_drive;		/* dt drive-strength in the active state */
	unsigned sleep_drive;		/* dt drive-strength in the sleep state */
	const char *active;
	const char *sleep;
};

static const struct hakios_wsa_pin hakios_wsa_pins[] = {
	{ "spkr_1_sd_n", HAKIOS_WSA_SPKR1_SD_N_GPIO, 0x10, 0x02,
	    "output-high, bias-disable", "input-enable, bias-pull-down" },
	{ "spkr_2_sd_n", HAKIOS_WSA_SPKR2_SD_N_GPIO, 0x10, 0x02,
	    "output-high, bias-disable", "input-enable, bias-pull-down" },
};

#define HAKIOS_WSA_PIN_COUNT \
	((unsigned)(sizeof(hakios_wsa_pins) / sizeof(hakios_wsa_pins[0])))

/* The SoundWire pair, with the DTB's own states.  These are LPI pins, not TLMM:
 * the node says qcom,lpi-gpios and names a single tlmm pin (0xb3) only as the
 * alternate owner.  Still data: nothing is muxed or driven here. */
struct hakios_wsa_swr_pin {
	const char *name;
	unsigned lpi_gpio;
	unsigned lpi_offset;
	unsigned active_drive;
	unsigned sleep_drive;
	const char *active;
	const char *sleep;
};

static const struct hakios_wsa_swr_pin hakios_wsa_swr_pins[] = {
	{ "wsa_swr_clk", HAKIOS_WSA_SWR_LPI_GPIO_CLK, HAKIOS_WSA_SWR_LPI_CLK_OFFSET,
	    0x02, 0x02, "slew-rate 1, bias-disable", "input-enable, bias-pull-down" },
	{ "wsa_swr_data", HAKIOS_WSA_SWR_LPI_GPIO_DATA, HAKIOS_WSA_SWR_LPI_DATA_OFFSET,
	    0x02, 0x02, "slew-rate 1, bias-bus-hold", "input-enable, bias-pull-down" },
};

#define HAKIOS_WSA_SWR_PIN_COUNT \
	((unsigned)(sizeof(hakios_wsa_swr_pins) / sizeof(hakios_wsa_swr_pins[0])))

/* The clocks the DTB ties to bolero-cdc and the LPI pin controller.  They are named,
 * not taken: requesting them is a write to the clock controller. */
static const char * const hakios_wsa_clocks[] = {
	"lpass_core_hw_vote",		/* dt: q6core-audio/vote_lpass_core_hw */
	"lpass_audio_hw_vote",		/* dt: q6core-audio/vote_lpass_audio_hw */
};

#define HAKIOS_WSA_CLOCK_COUNT \
	((unsigned)(sizeof(hakios_wsa_clocks) / sizeof(hakios_wsa_clocks[0])))

/* ---- the DT contract the vendor drivers require, none of it in the mars dtb ----- */

struct hakios_wsa_dtprop {
	const char *node;
	const char *property;
	const char *note;
};

static const struct hakios_wsa_dtprop hakios_wsa_dtprops[] = {
	{ "wsa-macro", "qcom,wsa-swr-gpios", "swr pinctrl handle" },
	{ "wsa-macro", "qcom,is-used-swr-gpio", "swr clock/data pins" },
	{ "wsa-macro", "qcom,default-clk-id", "MCLK default" },
	{ "wsa-macro", "qcom,mux0-clk-id", "MCLK mux" },
	{ "wsa-macro", "qcom,wsa-bcl-pmic-params", "battery-current limiter" },
	{ "swr master", "swrm-io-base", "register base (required)" },
	{ "swr master", "qcom,swrm-hctl-reg", "4-byte hctl register" },
	{ "swr master", "qcom,swr_master_id", "master id (required)" },
	{ "swr master", "qcom,swr-master-version", "default 0x01060000 if absent" },
	{ "swr master", "qcom,swr-num-dev", "enumerated device count" },
	{ "swr master", "qcom,swr-num-ports", "port count" },
	{ "swr master", "qcom,swr-port-mapping", "slave to master ports" },
	{ "swr master", "qcom,swr-phy-dev-addr", "phy device address" },
	{ "swr master", "qcom,swr-wakeup-irq", "wake irq" },
	{ "swr master", "qcom,swr-mstr-irq-wakeup-capable", "irq wake" },
	{ "swr master", "qcom,dynamic-port-map-supported", "default 1 if absent" },
	{ "wsa883x", "qcom,spkr-sd-n-node", "SD_N pinctrl" },
	{ "wsa883x", "qcom,bolero-handle", "macro handle" },
	{ "wsa883x", "qcom,wsa-prefix", "sound-name-prefix" },
	{ "machine", "qcom,wsa-max-devs", "0x3487/0x3488 programming" },
	{ "machine", "qcom,cps_wsa_vbatt_temp_reg_addr", "VBAT temp" },
};

#define HAKIOS_WSA_DTPROP_COUNT \
	((unsigned)(sizeof(hakios_wsa_dtprops) / sizeof(hakios_wsa_dtprops[0])))

/* ---- what is not known yet ------------------------------------------------------ */

static const char * const hakios_wsa_gaps[] = {
	"SWR master base: swrm-io-base is absent, so the 0x1954 window has no address",
	"SWR master id: qcom,swr_master_id is absent; swrm_probe rejects a missing id",
	"SWR master hctl register: qcom,swrm-hctl-reg is absent",
	"SWR master IRQ: qcom,swr-wakeup-irq/interrupts are absent",
	"WSA883x slave id: no wsa883x node; the bus matches by name and enumerates the logical address",
	"WSA883x bank select and channel map: no qcom,port-mapping and no decoded bank register",
	"WSA macro register layout: only the 0x1000 window; MCLK is on the parent (bolero) regmap, 0x2000/0x2004/0x2088",
	"WSA macro reset and PA-on sequence: not in the 50-entry codec table",
	"LPASS clock votes and WSA MCLK rate: no clock framework here yet",
	"SD_N gpio 15/42 ownership: TLMM is not claimed by this driver",
	"SWR clk/data lpi gpio 10/11 (tlmm-pins 0xb3) ownership: neither LPI nor TLMM is claimed",
	"WSA883x supplies (VDD/VBAT/boost): msm_cdc supplies need the stripped spkr node",
	"WSA883x interrupts: wcd irqs (WSA OCP/OTP/CLIP/UVLO/Temp/CLK WD/PDM WD/PA ERR/EXT INT/SAF2WAR/WAR2SAF) need the node",
	"the PCM side is not built on mars: CONFIG_HAKIOS_SOUND is off and hakios.sound.c is redwood's (port 0x9000, amps); the port 0xb000/AFE/ADM/ASM sequence above still has no driver",
};

#define HAKIOS_WSA_GAP_COUNT \
	((unsigned)(sizeof(hakios_wsa_gaps) / sizeof(hakios_wsa_gaps[0])))

/* No ownership has been taken.  Future writes must test this, not assume it. */
int
hakios_wsa_owned(void)
{
	return 0;
}

/* The AFE port a mars sound driver has to open (hakios.sound.c's shape, this device's port); 0 while
 * nothing here owns what the port needs. */
unsigned hakios_wsa_afe_port(void);

unsigned
hakios_wsa_afe_port(void)
{
	return hakios_wsa_owned() != 0 ? HAKIOS_WSA_AFE_PORT : 0u;
}

void hakios_wsa_probe(void);

void
hakios_wsa_probe(void)
{
	unsigned i;

	printf("hakios-wsa: mars WSA883x/SoundWire path, read-only plan: owner none, nothing mapped or written\n");
	printf("hakios-wsa: macro %#x window %#x; swr0 window %#x (base from swrm-io-base, absent); master version default %#x\n",
	    HAKIOS_WSA_MACRO_BASE, HAKIOS_WSA_MACRO_SIZE, HAKIOS_WSA_SWR_SIZE,
	    HAKIOS_WSA_SWR_VERSION_DEFAULT);
	printf("hakios-wsa: codec %s on swr (compatible %s), reg %u/%u bits, max reg %#x, defaults %u, reg_init %u\n",
	    HAKIOS_WSA883X_SWR_NAME, HAKIOS_WSA883X_COMPATIBLE, HAKIOS_WSA883X_REG_BITS,
	    HAKIOS_WSA883X_VAL_BITS, HAKIOS_WSA883X_MAX_REG, HAKIOS_WSA883X_DEFAULTS,
	    HAKIOS_WSA_REG_COUNT);
	printf("hakios-wsa: codec presence regs %#x (dev 1) and %#x.. (dev 2..), dac port %u..%u\n",
	    HAKIOS_WSA883X_DEV1_REG, HAKIOS_WSA883X_DEVN_REG,
	    HAKIOS_WSA883X_DAC_PORT_MIN, HAKIOS_WSA883X_DAC_PORT_MAX);

	for (i = 0; i < HAKIOS_WSA_BLOCK_COUNT; i++) {
		const struct hakios_wsa_block *b = &hakios_wsa_blocks[i];

		if (b->base != 0 && b->size != 0) {
			printf("hakios-wsa: block %s: %#llx..%#llx (%s)\n", b->what,
			    (unsigned long long)b->base,
			    (unsigned long long)(b->base + b->size), b->dt_path);
		} else if (b->size != 0) {
			printf("hakios-wsa: block %s: window %#llx, base unknown (%s), %s\n",
			    b->what, (unsigned long long)b->size, b->base_source, b->dt_path);
		} else {
			printf("hakios-wsa: block %s: size not in this dtb (gap), %s\n",
			    b->what, b->dt_path);
		}
	}

	for (i = 0; i < HAKIOS_WSA_DAI_COUNT; i++) {
		printf("hakios-wsa: dai %#x %s\n", hakios_wsa_dais[i].id, hakios_wsa_dais[i].name);
	}

	printf("hakios-wsa: pcm is the DSP's AFE, not this processor: port %#x with %#x/%#x, %u ch of %u bits at %u Hz mask %#x\n",
	    HAKIOS_WSA_AFE_PORT, HAKIOS_WSA_AFE_CDC_DMA_MODULE, HAKIOS_WSA_AFE_CDC_DMA_PARAM,
	    HAKIOS_WSA_PCM_CHANNELS, HAKIOS_WSA_PCM_BITS, HAKIOS_WSA_PCM_RATE, HAKIOS_WSA_PCM_MASK);
	printf("hakios-wsa: adm topology %#x, asm session %u port %#x, smmu stream %#x; sink /dev/hakios-audio (HakiosAudio.driver)\n",
	    HAKIOS_WSA_ADM_TOPOLOGY, HAKIOS_WSA_ASM_SESSION, HAKIOS_WSA_ASM_STREAM_PORT, HAKIOS_WSA_SMMU_STREAM);

	for (i = 0; i < HAKIOS_WSA_PIN_COUNT; i++) {
		const struct hakios_wsa_pin *p = &hakios_wsa_pins[i];

		printf("hakios-wsa: pin %s gpio %u: active %s (drive %#x), sleep %s (drive %#x)\n",
		    p->name, p->gpio, p->active, p->active_drive, p->sleep, p->sleep_drive);
	}

	for (i = 0; i < HAKIOS_WSA_SWR_PIN_COUNT; i++) {
		const struct hakios_wsa_swr_pin *p = &hakios_wsa_swr_pins[i];

		printf("hakios-wsa: pin %s lpi gpio %u (offset %#x) %s: active %s (drive %#x), sleep %s (drive %#x)\n",
		    p->name, p->lpi_gpio, p->lpi_offset, HAKIOS_WSA_SWR_LPI_FUNC,
		    p->active, p->active_drive, p->sleep, p->sleep_drive);
	}

	printf("hakios-wsa: swr pinctrl %s (%s): %u lpi gpios, alt tlmm pin %#x, aud_active/aud_sleep\n",
	    HAKIOS_WSA_SWR_PINCTRL_NODE, HAKIOS_WSA_SWR_PINCTRL_COMPAT,
	    HAKIOS_WSA_SWR_LPI_GPIO_COUNT, HAKIOS_WSA_SWR_TLMM_PIN);

	for (i = 0; i < HAKIOS_WSA_CLOCK_COUNT; i++) {
		printf("hakios-wsa: clock %s (named, not requested)\n", hakios_wsa_clocks[i]);
	}

	for (i = 0; i < HAKIOS_WSA_DTPROP_COUNT; i++) {
		const struct hakios_wsa_dtprop *p = &hakios_wsa_dtprops[i];

		printf("hakios-wsa: dt %s %s: absent in mars dtb (%s)\n",
		    p->node, p->property, p->note);
	}

	for (i = 0; i < HAKIOS_WSA_GAP_COUNT; i++) {
		printf("hakios-wsa: gap: %s\n", hakios_wsa_gaps[i]);
	}

	printf("hakios-wsa: probe done: %u blocks, %u DAIs, %u pins, %u swr pins, %u clocks, %u dt props, %u gaps; nothing touched\n",
	    HAKIOS_WSA_BLOCK_COUNT, HAKIOS_WSA_DAI_COUNT, HAKIOS_WSA_PIN_COUNT,
	    HAKIOS_WSA_SWR_PIN_COUNT, HAKIOS_WSA_CLOCK_COUNT, HAKIOS_WSA_DTPROP_COUNT,
	    HAKIOS_WSA_GAP_COUNT);
}
