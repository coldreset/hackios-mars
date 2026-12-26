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
