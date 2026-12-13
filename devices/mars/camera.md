# mars (Xiaomi 11 Pro): the cameras, as the phone has them

Everything below was read off the phone, not guessed:

- **the device tree**: `dtbo.img` (25,165,824 B) off `/dev/block/sde16` (`dtbo_a`), 37 dtbs out of it.
  The header is **big-endian** (magic `0xd7b7ab1e` little-endian reads as `0x1eabb7d7`), so `split-dtbo.py`
  parses with `>8I`. The camera is in `fragment@96` (the two GPIO regulators and three flash nodes),
  `fragment@97` (sensors 0 and 1), `fragment@98` (sensors 2 and 3), `fragment@99` (the pin groups).
- **the sensor modules**: `fw-camera/com.qti.sensormodule.hakios_*.bin` (pulled earlier, already renamed),
  read by `tools/camsensor.py` into `fw-camera/camera-*.tab`.
- **the camcc offsets**: ASUS's downstream `drivers/clk/qcom/camcc-lahaina.c` (branch
  `115b6d38c5568abf7076505d0e5b16f4d47bf07c` of `alfaonyt/android_kernel_asus_sm8350`), kept as
  `/opt/hackios/camcc-lahaina.c`.

## The four sensors

| # | dtb node | part | role | csiphy | CCI | SDA/SCL | MCLK pin | reset pin | VIO | VDIG | VANA | VAF |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 0 | `cam-sensor0` | **S5KGN2** | wide, 1x (has AF) | **2** | 1 | 109/110 | **101** (mclk1) | **16** | pm8008i_l6 1.8 V | pm8008i_l2 1.05 V | **GPIO 66**, 2.8 V fixed | pm8008i_l7 2.8 V |
| 1 | `cam-sensor1` | **S5K3T2** | front | **3** | 0 | 107/108 | **100** (mclk0) | **17** | pm8008i_l6 1.8 V | pm8008i_l1 1.2 V | pm8008i_l5 2.8 V | — |
| 2 | `cam-sensor2` | **OV13B10** | ultra-wide, 0.5x | **1** | 1 | 109/110 | **103** (mclk3) | **117** | pm8008i_l6 1.8 V | pm8008i_l1 1.2 V | pm8008i_l4 2.7 V | — |
| 3 | `cam-sensor3` | **OV08A10** | tele, 5x (the dtb calls its supply `camera_macro_vdig_ldo`; it has an actuator, so it is the tele) | **0** | 0 | 107/108 | **102** (mclk2) | **106** | pm8008i_l6 1.8 V | **GPIO 74**, 1.2 V fixed | pm8008i_l3 2.8 V | pm8008i_l7 2.8 V |

The two fixed regulators are in the dtb itself: `gpio-regulator@0` = `camera_wide_vana_ldo`
(2.8 V, enabled by **GPIO 66**, ramp 135 us), `gpio-regulator@1` = `camera_macro_vdig_ldo`
(1.2 V, enabled by **GPIO 74**). The PM8008i is at I2C address 0x9; the LDO numbers above are its
`regulator@NN00` nodes (`pm8008i_l1` = 0x4000 ... `pm8008i_l7` = 0x4600).

The CCI pins come from the base tree (`/root/mars.dts`, `qcom,cci0`): `CI_I2C_DATA0/CLK0` = **107/108**,
`CCI_I2C_DATA1/CLK1` = **109/110**.

The dtb asks for **19.2 MHz** on every MCLK (`clock-rates = <0x124f800>`), which on lahaina is the crystal
itself (`ftbl_cam_cc_mclk*_clk_src`'s parent 0, `P_BI_TCXO`) — the same thing redwood's driver does, no PLL.

## The camcc offsets (lahaina, from the downstream file)

`mclk` RCGs and branches are **identical to yupik's**; the timers and the CCI PHYs are **not**.

| clock | RCG / cmd | branch / cbcr |
|---|---|---|
| mclk0 | `0xe000` | `0xe018` |
| mclk1 | `0xe01c` | `0xe034` |
| mclk2 | `0xe038` | `0xe050` |
| mclk3 | `0xe054` | `0xe06c` |
| csi0phytimer | `0xe0a8` | `0xe0c0` |
| csi1phytimer | `0xe0c8` | `0xe0e0` |
| csi2phytimer | `0xe0e8` | `0xe100` |
| csi3phytimer | `0xe10c` | `0xe124` |
| csiphy0 | — | `0xe0c4` |
| csiphy1 | — | `0xe0e4` |
| csiphy2 | — | `0xe104` |
| csiphy3 | — | `0xe128` |

(yupik has `0xe0c8`/`0xe0ec`/`0xe110`/`0xe138` for the csiphys and `0xe0ac`/`0xe0d0`/`0xe0f4`/`0xe11c` for the
timer commands — 4 bytes higher at 0 and drifting further apart. Copying redwood's numbers would write the wrong
registers.)

## What the sensor module files say

`tools/camsensor.py MODULE.bin OUT.tab`:

| part | slave | chip ID | read at | lanes | PHY | bayer | tab |
|---|---|---|---|---|---|---|---|
| S5KGN2 | 0x20 | `0x8e2` | 0x0000 | 3 trio | **C-PHY** | GBRG | `camera-s5kgn2.tab` (221,732 B) |
| OV13B10 | 0x20 | `0xd42` | 0x300b | 4 | D-PHY | BGGR | `camera-ov13b10.tab` (5,228 B) |
| OV08A10 | 0x6c | `0x841` | 0x300b | 2 | D-PHY | BGGR | `camera-ov08a10.tab` (4,244 B) |
| S5K3T2 | 0x20 | `0x3142` | 0x0000 | 4 | D-PHY | GBRG | `camera-s5k3t2.tab` (7,088 B) |

The register-set style: S5KGN2 and S5K3T2 are **SMIA** (`REGS_SMIA`); OV13B10 and OV08A10 use **16-bit
addresses** (`REGS_OV16`, the ID at 0x300b). GN2 is the only one on **C-PHY**, which the CSIPHY driver has to be
told (redwood never had a C-PHY sensor).

## What is left

1. **Written** (commit `abf86925`): `drivers/camera/hakios.camera_mars.c`, a copy of `hakios.camera.c`
   (4,309 lines) with `sensors[]` replaced by the table above and the header rewritten for this phone;
   `drivers/map` and `drivers/camera/conf` carry `CAMERA_MARS`; `CONFIG_HAKIOS_CAMERA_MARS=y`;
   `hakios.stubs.c`'s camera guard accepts the name too, so both drivers can be built. The kernel links.
2. The four `.tab` files must reach the small image's `fw/` (the driver reads them at run time, not
   from the kernel). They are in `fw-camera/`, which is gitignored exactly as redwood's are.
3. Nothing has run on the phone yet. The order is `cam=1` (a look, reading only), `cam=2` (power up
   and the chip ID), `cam=3` (the CSID's test pattern into memory), `cam=4` (the sensor's own frames),
   `cam=5` (the same frames to Darwin). `cam_sensor=wide|front|ultra|tele` picks one; no argument
   means the wide.
4. `device.conf` says `camera partial`. It becomes `works` once `cam=2` answers on the phone.

## Cross-checked against the vendor kernel

LineageOS/android_kernel_xiaomi_sm8350 at rch/arm64/boot/dts/vendor/qcom/ carries a
mars-sm8350-camera-sensor.dtsi, and it is **not this board's**. Its four sensors sit on
csiphy 1 / 5 / 2 / 0 with MCLK 1 / 5 / 2 / 0 and CCI 1 / 0 / 0 / 1, and its wide sensor takes
cam_vana at 2.2 V from a regulator switched by GPIO 12 -- the file still carries the comment
about the module that came before it, wide OV48C 48M AVDD 2.8V. That is the Mi 11 Ultra half of
the family, which shares this phone's vendor partition (the star_* camera modules are there too).

The phone's own dtbo says otherwise, and the dtbo wins: the overlay whose qcom,board-id is
<0x10008 0x00> has

| | csiphy | CCI | MCLK pin | reset | cam_vana | cam_vdig |
|---|---|---|---|---|---|---|
| cam-sensor0 wide S5KGN2 | 2 | 1 | 101 | 16 | 

## Cross-checked against the vendor kernel

`LineageOS/android_kernel_xiaomi_sm8350`, at `arch/arm64/boot/dts/vendor/qcom/mars-sm8350-camera-sensor.dtsi`,
carries a camera description for a **different variant of this board**. Its four sensors sit on
csiphy 1 / 5 / 2 / 0 with MCLK 1 / 5 / 2 / 0 and CCI 1 / 0 / 0 / 1, and its wide sensor takes
`cam_vana` at 2.2 V from a regulator switched by GPIO 12 — the file still carries the comment about
the module that came before it, `wide OV48C 48M AVDD 2.8V`. That is the Mi 11 Ultra half of the
family, which shares this phone's vendor partition (the `star_*` camera modules are there too).

The phone's own dtbo says otherwise, and the dtbo wins. The overlay whose `qcom,board-id` is
`<0x10008 0x00>` has:

| | csiphy | CCI | MCLK pin | reset | cam_vana | cam_vdig |
|---|---|---|---|---|---|---|
| cam-sensor0, wide S5KGN2 | 2 | 1 | 101 | 16 | `0x83`, 2,800,000 uV (GPIO 66 switching a fixed 2.8 V) | `0x82` (L2), 1,056,000 uV |
| cam-sensor1, front S5K3T2 | 3 | 0 | 100 | 17 | `0x87` (L5), 2,800,000 uV | `0x86` (L1), 1,200,000 uV |
| cam-sensor2, ultra OV13B10 | 1 | 1 | 103 | 117 | `0x92` (L4), 2,704,000 uV | `0x86` (L1), 1,200,000 uV |
| cam-sensor3, tele OV08A10 | 0 | 0 | 102 | 106 | `0x98` (L3), 2,800,000 uV | `0x97` (GPIO 74 switching a fixed 1.2 V) |

`sensors[]` in `drivers/camera/hakios.camera_mars.c` matches that table item for item. The one
value that had been taken from the dtsi rather than the dtbo was the wide sensor's `cam_vdig`,
1050 mV; it is 1056 mV now, as the overlay has it. Anywhere the two sources disagree, the dtbo is
what this driver follows.
