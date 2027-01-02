# Mars Sensors, GPS/GNSS, Wi-Fi (WPA3/SoftAP), and NFC Feasibility Notes

Hardware and runtime findings for Xiaomi 11 Pro (`mars`, SM8350), measured directly from stock Android on device.

## 1. GPS / GNSS (`QMI_LOC`, service `0x10`)

- **Android runtime**: `android.hardware.gnss@2.1-service-qti` + `LocSvc_api_v02` (`locClientOpen`), talking directly to MPSS QRTR service **`16 (0x10)` v2** (`node 0 port 88`, already confirmed live on every `mars` HakiOS boot).
- **Darwin kernel status (opt-in `modem_gps=1`)**:
  - Implemented `QMI_LOC` v2 client in `drivers/modem/hakios.mpss.c`: `REG_EVENTS (0x0021)` (Position + SV Info + NMEA + Engine State + Fix Session State), `START (0x0022)` (periodic 1 Hz high-accuracy with intermediate reports), and clean `STOP (0x0023)` on shutdown.
  - Pure-integer IEEE-754 binary64 latitude/longitude decoder (no FP/NEON register use in kernel context).
  - Exports `kern.hakios.gps_status`, `kern.hakios.gps_nmea`, and shutdown summary `mpss: gps summary: ...`.
- **Next**: real-device pure-RAM verification (`modem_gps=1`) and minimal userland `locationd` bridge.

## 2. Wi-Fi WPA3 & Personal Hotspot (SoftAP)

- **Android runtime**: `dumpsys wifi` confirms hardware + firmware natively support **`KeyMgmt: SAE`** (WPA3-Personal), **`STA + AP Concurrency`**, and **`STA + STA Concurrency`**.
- **Darwin gap**: `drivers/wifi/hakios.apple80211.c` currently advertises WPA2 capabilities only (`has[] = { 2, 3, 6, 9, 10, 14, 17, 19 }`) and maps passphrase/PMK joins to `HAKIOS_STA_WPA2_PSK`; `drivers/wifi/hakios.sta.c` + `hakios.lx.c` need SAE (Dragonfly) + 802.11w PMF for WPA3, and SoftAP + NAT forwarding for Personal Hotspot.

## 3. Sensors & Compass (SLPI)

- **Android device node**: `/dev/sensors`, `citsensor-hal-1-1`, 72 hardware/fused sensors running on SLPI.
- **Exact hardware sensor inventory (from `dumpsys sensorservice`)**:
  - Accelerometer + Gyroscope: **STMicro `lsm6dso`** (up to 416 Hz)
  - Magnetometer (Compass): **AKM `ak0991x`** (up to 100 Hz)
  - Ambient Light + Proximity (ALS/PRX): **ams AG `TMD3719ALSPRX`**
  - Barometer / Pressure: **Bosch `bmp285`** (up to 25 Hz)
  - Fused: Qualcomm gravity, linear acceleration, rotation vector, game rotation vector, orientation
- **Memory map**: `pil_adsp_region@86100000`, `pil_slpi_region@89a00000`, `pil_cdsp_region@8c900000` (contiguous, **no overlap**).
- **Bring-up path**: dump exact `pil_slpi_region` size from `mars` FDT, boot SLPI firmware via SCM PAS (matching `hakios.adsp.c`), attach QRTR/SSC sensor registry, and bridge IMU/magnetometer/ALS into Darwin HID/CoreMotion.

## 4. NFC

- **Android device node**: `/dev/nq-nci` (`481:0`), `ro.nfc.port=I2C`, `nqnfc_2_0_hal_service` (NXP `NQ`/`SN100x` NCI controller, HCE active on Android).
- **Bring-up path**: read exact I2C bus/address/reset/IRQ GPIOs from `mars` `dtbo`, implement a minimal NCI reset/init probe driver (`CORE_RESET_RSP` / `CORE_INIT_RSP`). Full Apple Pay / Secure Element remains out of scope due to Apple SE hardware/entitlement constraints.

### Kernel `QMI_LOC` v2 Bring-Up Verified (`t155`–`t157`, `modem_gps=1`)

- Implemented opt-in `QMI_LOC` (QRTR service `0x10` v2) client in `drivers/modem/hakios.mpss.c` (`modem_gps=1`, default off) with pure-integer IEEE-754 coordinate decoding and sysctls `kern.hakios.gps_status` / `kern.hakios.gps_nmea`.
- Key `mars` finding: the SM8350 MPSS GNSS engine boots in **`ENGINE_LOCKED` (`st=7`)** state, causing `QMI_LOC_START (0x0022)` to fail with `e3` until **`QMI_LOC_SET_ENGINE_LOCK (0x003a)` = `eQMI_LOC_LOCK_NONE_V02 (1)`** is sent.
- Verified live on `mars` (`t157`): `arr=1 reg=e0 lock=e0/0 mode=e0 nt=e0 start=e0 st=1 pos=53 sv=51 nmea=51` (1 Hz periodic position, satellite info, and standard NMEA sentences active; clean `STOP (0x0023)` on shutdown).
- Remaining work: bridge kernel `QMI_LOC` fixes/NMEA into Darwin userland `locationd`.

### Kernel SLPI `PAS_ID=12` Bring-Up Verified (`t164`–`t165`, `slpi=1`)

- Implemented opt-in `slpi=1` bring-up in `drivers/audio/hakios.adsp.c` (`PAS_SLPI=12`, `pil_slpi_region@89a00000`, `span=0x2f00000`, `SMEM_SLPI=3`, `IPCC_SLPI=4`, `SMP2P=481`, `GLINK=478`, `kern.hakios.slpi_status`) and added `gpu_zap_memory` boot-arg in `drivers/gpu/hakios.adreno.c` to relocate the GPU zap shader to `mars`'s actual `pil_gpu_region@8e71a000` (avoiding overlap with `0x89a00000..0x8c900000`).
- Verified live on `mars` (`t165`): `up=1 mem=0x89a00000 span=0x2f00000 segs=24 bytes=7978289 smp2p=1(st=0) glink=1(sz=32) boot_ms=169`, clean shutdown `rc=0 ans=0`, alongside active ADSP and GPU.
- Next step: open SLPI GLINK `"IPCRTR"` channel and query Qualcomm SSC (`QMI_SNS_CLIENT`) for live accel/gyro/compass/ALS samples.
- Verified live GLINK `"IPCRTR"` + QRTR discovery on `mars` (`t170`): `glink=1/1 rx=60/19 peer=9 svcs=18 sns=9:12` — Qualcomm SSC `QMI_SNS_CLIENT` (`service 400 / 0x190`) is live at SLPI QRTR `node 9, port 12` (alongside services `66, 4100, 43, 15, 51, 24`).
- Verified live `QMI_SNS_CLIENT (0x0020 / 0x0021)` Protobuf round-trip on `mars` (`t172`): `qmi=4(e0) ind=4` (`suids=0` pending host sensor registry service for `/vendor/etc/sensors/config/*.json`).
- Verified live `t173` raw `0x0021` indication decode: SLPI returned valid `sns_suid_event` payloads for `accel`, `gyro`, `mag`, and `ambient_light` with empty SUID lists. Inspection of `sscrpcd` and `libsns_registry_skel.so` confirmed SLPI loads `/vendor/etc/sensors/config/*.json` via FastRPC (`fastrpcglink-apps-dsp`, GLINK channel 1) `apps_std` file ops; implementing a minimal kernel SLPI FastRPC server is the next step to enumerate physical sensors.
