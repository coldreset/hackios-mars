# Mars Linear Haptic Motor (AW8697)

Read-only hardware probe on Xiaomi 11 Pro (`mars`, SM8350) confirmed the linear resonant actuator controller differs from the `redwood` reference driver (`drivers/haptic/hakios.haptic.c`, which targets `AW86927`, chip ID `0x9270`, `i2c@a84000`, `GPIO35`/`GPIO18`).

## Device Tree & Firmware Facts

| Property | Mars Value |
| --- | --- |
| Device tree node | `/soc/i2c@998000/aw8697_haptic@5A` |
| Compatible | `awinic,aw8697_haptic` |
| I2C bus / address | `i2c@998000`, `0x5a` |
| Reset GPIO | `GPIO155` (`0x9b`) |
| IRQ GPIO | `GPIO119` (`0x77`) |
| RAM firmware | `/vendor/firmware/aw8697_haptic.bin` (3,861 bytes) |
| RTP waveform | `/vendor/firmware/192_hapticsVideo_RTP.bin` (552,801 bytes) |

## Porting Notes

Because `AW8697` uses a different register layout and RAM waveform initialization sequence from `AW86927`, `hakios.haptic.c` cannot be enabled directly on `mars` without porting an `AW8697` register backend (reset sequence on `GPIO155`, chip ID check, RAM firmware load from staged vendor file, and short/tick playback ioctl for UI haptics).

## Driver Implementation & Verification (`drivers/haptic/hakios.haptic_mars.c`)

- **Bus & pins**: bit-banged open-drain I2C on `qupv3_se6_i2c` (`GPIO28` SDA / `GPIO29` SCL, addr `0x5a`), reset on `GPIO155`, status polled over I2C (`SYSST=0x01`, `SYSINT=0x02`, `GLB_STATE=0x46`).
- **Registers**: `CHIPID=0x97`, `SYSCTRL=0x04`, `GO=0x05`, `WAVSEQ1=0x07`, `BASE_ADDRH/L=0x21/0x22`, `DATDBG=0x39` (gain `0x80`), `BSTDBG4=0x3a` (boost `0x10`), `RAMADDRH/L=0x40/0x41`, `RAMDATA=0x42`.
- **Safety**: `BST_ERR/OV/OCD/OT` (`0xc6`) immediately hold `GPIO155` low; transient `UVLI` (`0x20`) latched during `RAMINIT` is cleared and re-checked once after `2 ms`; playback hard-capped at `1000 ms`.
- **Pure-RAM verification (`t33`–`t35`)**: `haptic=4` verified `ID=0x97`, loaded `aw8697_haptic.bin` (`3,857 B` at `0x0800`) with byte-for-byte readback, and reported `kern.hakios.haptic_status='played eff=1 gain=0x80 standby=1 ms=27 states=0x81'` (3-for-3 runs, `wrapper_exit=0`, `android_restore=1`).
- **System Actuator integration (`haptic=5`, `t36`–`t40`)**: `userland/src/audio_plugin.c` writes 1-channel int16 PCM directly to `/dev/hakios-haptic`. The driver applies a `45 ms` cooldown, upgrades sustained >`120 ms` bursts to continuous loop waveform `11`, linearly scales gain across `0x50..0x80` for peaks up to `10922`, and updates `kern.hakios.haptic_status` live. Verified in pure-RAM `t36`–`t38` (`ready taps=1 loops=5 cool=4 last_peak=17695`) and `t40` (`ready taps=3 loops=5 cool=5 last_peak=900`, camera start/stop triggers included).
