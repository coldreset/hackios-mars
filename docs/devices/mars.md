<!-- Made by tools/docs-gen.py from devices/mars/device.conf. Do not edit: change that, then run tools/docs-gen.py. -->


# Xiaomi 11 Pro (`mars`)

| | |
|---|---|
| Vendor | Xiaomi |
| SoC | `lahaina` |
| Configuration | `make mars_defconfig` |
| Maintainer | coldreset (README.md) |
| Repository | [`devices/mars/`](https://github.com/oosexgang/hakios-xnu-kernel/tree/main/devices/mars) |

## What works

| Part | State | |
|---|---|---|
| display | works | the panel through UEFI's framebuffer; frames drawn by the GPU with gpu=1 |
| touch | works | ST FingerTip FTM5 on SPI: taps and drags (CONFIG_HAKIOS_FOCALTECH, touchscreen=1); home-swipe classification still rough |
| cpu | works | all 8 cores (cpus=8); A78/X1 at their top OPP with cpufreq=1 |
| gpu | works | Adreno 660, all 21 bring-up steps; OpenGL ES through Mesa freedreno (gpu=1 adreno_nomeasure=1) |
| storage | partly | the system image is resident in RAM; var_store / UFS writes not enabled |
| buttons | partly | CONFIG_HAKIOS_BUTTONS reads the power and volume keys (presses, releases, hold times) but no event reaches backboardd yet; all three keys are read (power, volume up, volume down), volume up reaches backboardd as VolumeIncrement, and no volume bar appears because this port has no audio device |
| battery | works | the audio DSP's battery manager over PMIC_RTR_ADSP_APPS (adsp=1, CONFIG_HAKIOS_ADSP): capacity, voltage, current, temperature, charge and the charger's state every 10 s |
| thermal | no | CONFIG_HAKIOS_THERMAL=y and the trip points now come from the device tree, but nothing has been read on this device yet |
| wifi | works | QCA6490 over PCIe: association, DHCP, DNS and TCP verified on real hardware; long-session stability not yet measured |
| cellular | partly | China Mobile data verified end to end through en1; other carriers unverified, and VoLTE is blocked at IMS bearer provisioning |
| bluetooth | partly | UART, cold HCI identity, hpbtfw10/hpnv10 download, reset and address readback verified; no full host stack or UI yet |
| audio | no | CONFIG_HAKIOS_CS35L41 + CONFIG_HAKIOS_SOUND_MARS build: two CS35L41 on qupv3_se8_i2c (0x40 "RCV", 0x42 right, reset GPIO15, IRQs 44/116) configured for TERT_TDM_RX_0 (AFE port 0x9020, group 0x9120) through the DSP's ADM/ASM; no device run yet |
| camera | works | CONFIG_HAKIOS_CAMERA_MARS=y: the four sensors on the phone's own dtbo tables (S5KGN2 wide, C-PHY; S5K3T2 front; OV13B10 ultra-wide; OV08A10 tele) run on real hardware: cam=4 frames and cam=5 frames for Darwin (/dev/hakios-camera, libhakios.media into mediaserverd); Camera.app preview, HEIC photos (4032x3024 back, 3088x2320 front) and the Photos library verified; colour tuning and 0.5x/2x lens switching not yet |

The state is what has been seen on this device, written down in `devices/mars/device.conf`; a part the table does not name has not been looked at.
