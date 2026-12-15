<!-- Made by tools/docs-gen.py from drivers/*/conf and the SoC and device repositories' drivers. Do not edit: change that, then run tools/docs-gen.py. -->


# Drivers

Every driver the kernel can be built with. `CONFIG_HAKIOS_<NAME>=y` in a defconfig builds it in; [Drivers in the configuration](../drivers-config.md) says how, and [Writing a driver](../porting/drivers.md) how to add one.

## Always built

| File | What |
|---|---|
| `hakios.audio.c` | /dev/hakios-audio, the sound Darwin plays, to whatever plays it; and where the camera, flashlight, motor and speaker drivers are started from |
| `hakios.version.c` | kern.hakios.version, and the version in the boot log |
| `hakios.platform.c` | what the drivers share (the locks of the PMIC arbiter, the always-on processor, RPMh and the SMMU), and kern.hakios.drivers, the list of the drivers built in |
| `hakios.stubs.c` | what the rest of the kernel calls in a driver that is left out: nothing, and "not there" |
| `hakios.stubs.cpp` | the same, for the calls that are C++ (the display asking whether the GPU is done with a surface) (with XNU's `iokitcpp`) |
| `hakios.input.c` | /dev/hakios-touch, the queue of touches and buttons, and where the phone's drivers are started from |
| `hakios.net.c` | en0, an interface that is Ethernet to the rest of the kernel, for whatever link carries its frames |
| `hakios.image.c` | a file of one of the RAM disks by path, for the drivers that load firmware before there is a root |
| `hakios.sparse.c` | /dev/rsp0, a block device over an image that holds only some of its blocks (apfs_sparse=) |
| `hakios.apfs_check.c` | a walk of the APFS volume on /dev/rvblk0 through VFS, to compare with tools/apfs/apfs.py (with XNU's `apfs`) |

## audio

| Driver | Files | Requires | Boot arguments | mars | qemu | redwood | |
|---|---|---|---|---|---|---|
| **`HAKIOS_ADSP`**<br>the audio DSP started and linked (adsp=1, adsp_step=N); the battery's state comes through it too. Needs the DSP's firmware from the phone (fw-audio/) | `hakios.adsp.c` |  | `adsp=`, `adsp_again=`, `adsp_apr_trace=`, `adsp_apr_wait=`, `adsp_keep=`, `adsp_listen=`, `adsp_memory=`, `adsp_new=` and 5 more | built |  | built | |
| **`HAKIOS_SPEAKER`**<br>the two speaker amplifiers on I2C, and their watch of temperature and battery | `hakios.speaker.c` |  | `speaker_probe=` |  |  | built | |
| **`HAKIOS_SOUND`**<br>redwood's sound (sound=N): what the DSP's services are told for the TDM port 0x9000, the feeder, and the speakers' guard that limits what the amplifiers get. The amplifiers are SPEAKER's; without it the port and the stream still run and Darwin's frames reach the DSP (unheard, nothing on the AP side plays them) | `hakios.sound.c`<br>`hakios.guard.c` | `HAKIOS_ADSP` | `sound=`, `sound_below=`, `sound_gain=`, `sound_guard_as=`, `sound_pause=`, `sound_secs=` |  |  | built | |
| **`HAKIOS_CS35L41`**<br>mars's two Cirrus CS35L41 speaker amplifiers on qupv3_se8_i2c (0x40 "RCV", 0x42 right, reset GPIO15, IRQs 44/116): reset, register identification and the TDM (DSP_A) format, enable/mute/stop | `hakios.cs35l41.c` |  | `cs35l41=` | built | built | built | |
| **`HAKIOS_SOUND_MARS`**<br>mars's sound (sound=N): Darwin's frames to TERT_TDM_RX_0, AFE port 0x9020 in group 0x9120 (8 x 32-bit slots at 48 kHz, two 16-bit channels), through ADM/ASM and the SMMU; the CS35L41 are enabled once the port's clock runs. No LPASS register is written: the DSP owns the interface | `hakios.sound_mars.c` | `HAKIOS_ADSP`, `HAKIOS_CS35L41` | `sound=`, `sound_pause=`, `sound_secs=` | built |  |  | |
| **`HAKIOS_WSA`**<br>RETIRED/doc-only: the WSA883x/SoundWire premise is not mars (mars-audio-overlay.dtsi disables WSA and uses CS35L41); the file records the correction and compiles no path. CONFIG_HAKIOS_WSA is not set | `hakios.wsa.c` | `HAKIOS_ADSP` |  |  | built | built | |
| **`HAKIOS_MIC`**<br>the microphones, through the audio DSP (mic=N) | `hakios.mic.c` | `HAKIOS_ADSP`, `HAKIOS_SOUND` | `mic=`, `mic_adc=`, `mic_input=`, `mic_main=`, `mic_secs=`, `mic_tap=`, `mic_test=` |  |  | built | |
| **`HAKIOS_VIRTIO_SOUND`**<br>QEMU's virtio sound device as the player of /dev/hakios-audio (virtio_sound=1). QEMU only | `hakios.virtio_sound.c` |  | `virtio_sound=` | built | built | built | |

## bluetooth

| Driver | Files | Requires | Boot arguments | mars | qemu | redwood | |
|---|---|---|---|---|---|---|
| **`HAKIOS_BT`**<br>Qualcomm QCA6490/WCN6855 Bluetooth bring-up: pin and UART diagnostics, GENI-only checkpoint (bt=3 bt_dry=69), UART/RX checkpoint (bt=3 bt_dry=72), cold identity (bt=3 bt_dry=70), and rampatch/NVM (bt=3 bt_dry=71). Firmware is staged read-only from fw-bt/; the supply vote is shared with Wi-Fi. | `hakios.bt.c`<br>`hakios.bt_identity.cpp` | `HAKIOS_WIFI_PCIE` | `bt=`, `bt_again=`, `bt_dry=`, `bt_src=` | built |  | built | |

## camera

| Driver | Files | Requires | Boot arguments | mars | qemu | redwood | |
|---|---|---|---|---|---|---|
| **`HAKIOS_CAMERA`**<br>the cameras (cam=N): the sensors on the CCI bus and the ISP's interface. The sensors, their tables (fw-camera/) and the pins are the POCO X5 Pro's | `hakios.camera.c` |  | `cam_after=`, `cam_fake=`, `cam_fake_fps=`, `cam_frames=`, `cam_gain=`, `cam_keep_mb=`, `cam_mode=`, `cam_pattern=` and 4 more |  |  | built | |
| **`HAKIOS_TORCH`**<br>the flashlight: the flash LED module of the PM8350C (torch=1); it stays off while the battery is too warm | `hakios.torch.c` |  | `torch_max_s=`, `torch_secs=` |  |  | built | |
| **`HAKIOS_CAMERA_MARS`**<br>The cameras of mars (the Xiaomi 11 Pro): boot-arg cam=N, cam_sensor=wide\|front\|ultra\|tele. | `hakios.camera_mars.c` |  | `cam_after=`, `cam_fake=`, `cam_fake_fps=`, `cam_frames=`, `cam_gain=`, `cam_handoff=`, `cam_i2c_us=`, `cam_keep_mb=` and 8 more | built |  |  | |

## core

| Driver | Files | Requires | Boot arguments | mars | qemu | redwood | |
|---|---|---|---|---|---|---|
| **`HAKIOS_SOCINFO`**<br>the chip's identity from the firmware's shared memory: kern.hakios.soc_* (socinfo=1). Any Qualcomm SoC that keeps SMEM item 137; where the shared memory is comes from soc_smem= | `hakios.socinfo.c` |  | `soc_smem=`, `soc_smem_size=`, `socinfo=` | built |  | built | |

## gpu

| Driver | Files | Requires | Boot arguments | mars | qemu | redwood | |
|---|---|---|---|---|---|---|
| **`HAKIOS_ADRENO`**<br>the Adreno 642L of the SC7280 woken step by step (adreno=N), and HakiosGPU, the IOKit service Mesa and the window server draw through (gpu=1, adreno_keep=1). Needs the GPU's firmware from the phone (fw-gpu/) | `hakios.adreno.c`<br>`hakios.gpu.cpp` |  | `adreno=`, `adreno_blind=`, `adreno_dirty=`, `adreno_fine=`, `adreno_keep=`, `adreno_nomeasure=`, `adreno_only=`, `adreno_pause=` and 14 more | built |  | built | |

## haptic

| Driver | Files | Requires | Boot arguments | mars | qemu | redwood | |
|---|---|---|---|---|---|---|
| **`HAKIOS_HAPTIC`**<br>the vibration motor: an Awinic AW86927 driving a linear resonant actuator (haptic=N), its waveforms from fw-haptic/ | `hakios.haptic.c` |  | `haptic=`, `haptic_effect=` |  |  | built | |

## input

| Driver | Files | Requires | Boot arguments | mars | qemu | redwood | |
|---|---|---|---|---|---|---|
| **`HAKIOS_VIRTIO_INPUT`**<br>QEMU's virtio tablet and keyboard as the touch screen and the buttons (virtio_input=1). QEMU only | `hakios.virtio_input.c` |  | `virtio_input=` | built | built | built | |
| **`HAKIOS_FOCALTECH`**<br>the touch screen: a FocalTech FTM5 on SPI, serial engine 11 of the SoC (touchscreen=1). The bus, pins and supplies are the Xiaomi 11 Pro's (mars); another phone with one of these controllers changes those | `hakios.focaltech.c` |  | `cpu_busy=`, `proc_cpu=`, `quiet=`, `touch_bitbang=`, `touch_diag=`, `touch_flip=`, `touch_geniprobe=`, `touch_panic_secs=` and 8 more | built | built | built | |
| **`HAKIOS_GOODIX`**<br>the touch screen: a Goodix GT9916 ("Berlin-D") or a FocalTech FT3680 on SPI (touchscreen=1). The bus, pins and supplies are the POCO X5 Pro's; another phone with one of these controllers changes those | `hakios.goodix.c` |  | `touch_flip=`, `touch_poll_us=`, `touch_rate=`, `touch_spi_hz=`, `touchscreen=` |  |  | built | |
| **`HAKIOS_BUTTONS`**<br>the power and volume keys, read from the PMIC through the SPMI arbiter (buttons=1) | `hakios.buttons.c` |  | `buttons=`, `buttons_steps=`, `press_power=`, `press_power_ms=`, `touchscreen=` | built |  | built | |

## modem

| Driver | Files | Requires | Boot arguments | mars | qemu | redwood | |
|---|---|---|---|---|---|---|
| **`HAKIOS_QMI`**<br>QMI messages over the IPC router: how the Wi-Fi firmware's service and the modem's are spoken to | `hakios.qmi.c` |  |  | built |  | built | |
| **`HAKIOS_MODEM`**<br>the modem (modem=1): started, its file systems served from the flash, the IPA's data path as en1, the SIM and the network registration. Research; needs fw-modem/ from the phone | `hakios.mpss.c`<br>`hakios.cell.c`<br>`hakios.nas.c`<br>`hakios.voice.c`<br>`hakios.ipa.c` | `HAKIOS_QMI`, `HAKIOS_UFS` | `modem_again=`, `modem_apn=`, `modem_buffer=`, `modem_cell_probe=`, `modem_cell_probe_dst=`, `modem_checkpoint=`, `modem_checkpoint_read=`, `modem_data_nobind=` and 160 more | built |  | built | |

## net

| Driver | Files | Requires | Boot arguments | mars | qemu | redwood | |
|---|---|---|---|---|---|---|
| **`HAKIOS_VIRTIO_NET`**<br>QEMU's virtio network device as the link behind en0 (virtio_net=1). QEMU only | `hakios.virtio_net.c` |  | `virtio_net=` | built | built | built | |

## power

| Driver | Files | Requires | Boot arguments | mars | qemu | redwood | |
|---|---|---|---|---|---|---|
| **`HAKIOS_BATTERY`**<br>the battery: kern.hakios.battery_*, and HakiosBattery, the IOPMPowerSource Darwin reads the charge from (the state comes from the audio DSP's battery manager, with adsp=1) | `hakios.battery.c`<br>`hakios.battery.cpp` |  | `battery_shared_pa=` | built |  | built | |
| **`HAKIOS_CPUFREQ`**<br>the clock of the cores the kernel runs on (cpufreq=1), and the memory bus's votes (ddr=) | `hakios.cpufreq.c` |  | `cpufreq=`, `cpuload=`, `ddr=`, `ddr_rest=`, `ddr_vote=`, `membench=` | built |  | built | |
| **`HAKIOS_THERMAL`**<br>the SoC's temperature sensors (thermal=1): kern.hakios.thermal_*, and the run handed back to the loader when the phone gets too hot (thermal_stop=) | `hakios.thermal.c` |  | `thermal=`, `thermal_log=`, `thermal_poll=`, `thermal_stop=`, `thermal_tm0=`, `thermal_tm1=` | built |  | built | |
| **`HAKIOS_PMIC`**<br>the blocks of the power-management chips the SPMI arbiter shows, and the PMIC's clock (pmic=1); read only | `hakios.pmic.c` |  | `pmic=`, `pmic_list=` | built |  | built | |
| **`HAKIOS_BATTGUARD`**<br>the run handed back to the loader before the battery is flat (battery_stop=<percent>) | `hakios.battguard.c` |  | `battery_stop=`, `battery_stop_poll=` | built |  | built | |

## storage

| Driver | Files | Requires | Boot arguments | mars | qemu | redwood | |
|---|---|---|---|---|---|---|
| **`HAKIOS_UFS`**<br>the phone's UFS flash: a block device for each GPT partition (ufs=1, ufs=2), and the UFS host controller driven from the kernel (ufs_native=). THE ONLY CODE OF THE KERNEL THAT MAY WRITE TO THE PHONE (ufs_write=1, the partition `darwin` only): see tools/provenance.allow | `hakios.ufs.c`<br>`hakios.ufshc.c` |  | `ufs_bench=`, `ufs_check=`, `ufs_native_bench=`, `ufs_native_buffer=`, `ufs_native_check=`, `ufs_native_hang=`, `ufs_native_leave=`, `ufs_native_slots=` and 2 more | built |  | built | |
| **`HAKIOS_VIRTIO_BLK`**<br>a disk image of the host as /dev/rvblk0 (virtio_blk=1). QEMU only | `hakios.virtio_blk.c` |  | `virtio_blk=` | built | built | built | |

## wifi

| Driver | Files | Requires | Boot arguments | mars | qemu | redwood | |
|---|---|---|---|---|---|---|
| **`HAKIOS_WIFI_STATION`**<br>The station and Apple80211 surface shared by the AHB and PCIe radios | `hakios.sta.c`<br>`hakios.apple80211.c`<br>`hakios.wlan.cpp` |  |  | built | built | built | |
| **`HAKIOS_WIFI`**<br>Wi-Fi of the WCN6750 (wifi=1, wifi_step=N): the DSP that runs the radio's firmware, Linux's ath11k (its object, made by tools/mk-ath11k.sh, is linked in only with this), a station, and the Apple80211 surface Darwin's wifid talks to. Needs fw-wifi/ from the phone | `hakios.wifi.c`<br>`hakios.wlfw.c`<br>`hakios.lx.c` | `HAKIOS_QMI`, `HAKIOS_WIFI_STATION` | `wifi=`, `wifi_again=`, `wifi_ask=`, `wifi_cal=`, `wifi_dirty=`, `wifi_file=`, `wifi_fine=`, `wifi_keep=` and 14 more |  |  | built | |
| **`HAKIOS_WIFI_PCIE`**<br>Wi-Fi of the QCA6490 on PCIe (wifipcie=1): the links the OnePlus 9 port of the same SoC has | `hakios.wifi_pcie.c`<br>`hakios.radio_pcie.c`<br>`hakios.lx_pcie.c` | `HAKIOS_QMI`, `HAKIOS_WIFI_STATION` | `board_file_id_keep=`, `board_repeat_first=`, `board_total_constant=`, `cpufreq=`, `gpu=`, `hakiospcie_dma_verified=`, `hakiospcie_runtime=`, `hakiospcie_wifi=` and 104 more | built |  | built | |

The columns on the right are the devices' defconfigs: "built" means that defconfig builds the driver in.
