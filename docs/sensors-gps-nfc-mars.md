# Mars Sensors, GPS/GNSS, and NFC Feasibility Notes

Read-only hardware and repository findings for Xiaomi 11 Pro (`mars`, SM8350). None of these three subsystems has a working Darwin driver yet.

## 1. Sensors (SLPI)

- **Android device node**: `/dev/sensors` (`234:0`, present on stock Android).
- **Important memory-map correction**: earlier notes assumed `pil_slpi_mem` at `0x88a00000` overlapped `pil_adsp_mem` (`0x86100000`, `0x3900000` / 57 MB, ending at `0x89a00000`). Read-only inspection of Android `/proc/device-tree/reserved-memory` on `mars` confirms:
  - `pil_adsp_region@86100000`
  - `pil_slpi_region@89a00000` (begins right where `pil_adsp_region` ends — **no overlap**)
  - `pil_cdsp_region@8c900000`
- **Bring-up path**: update `pil_slpi_mem` once its exact `reg` size is dumped, load the Lahaina SLPI image via SCM PAS (matching `hakios.adsp.c`), bring up QMI/QRTR + SCC/SSC FastRPC sensor registry, and bridge IMU/ALS/proximity readings into a Darwin HID/CoreMotion plug-in.

## 2. GPS / GNSS

- **Transport**: on SM8350 (`mars`), GNSS rides on the modem/MPSS (`QMI_LOC` service `0x10` over QRTR), with upstream QBB channel `14` (`"gnss"`) already cataloged in `drivers/modem/hakios.mars_qbb_upstream_channels.h`.
- **Bring-up path**: register a read-only `QMI_LOC` client alongside existing `QMI` services (`NAS`/`WDS`/`WMS`/`VOICE`/`IMS`), verify `REG_EVENTS` + `START` position/NMEA indications outdoors, and feed coordinates to `locationd` via a minimal location bridge.

## 3. NFC

- **Android device node**: `/dev/nq-nci` (`473:0`, Qualcomm/NXP `NQ`/`SN100x` NCI controller).
- **Bring-up path**: read exact I2C bus/address/reset/IRQ GPIOs from Mars `dtbo` (requiring root/dtb dump; unprivileged shell cannot read `reg` bytes), implement a minimal NCI reset/init probe driver, and verify `CORE_RESET_RSP` / `CORE_INIT_RSP`. Full Apple Pay / Secure Element remains out of scope due to Apple entitlement/SE hardware constraints.
