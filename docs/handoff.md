# Handoff: what this project is, what works, what does not

Read this first in a new session. Everything here is verifiable from the
repository; nothing is a guess.

## The project

HackiOS on a Xiaomi 11 Pro (`mars`, M2102K1AC, SM8350 "lahaina", Adreno 660,
12 GB, 1440x3200). It boots XNU 8796.121.2 / Darwin 22.5 with the iOS 16.5
userland, **without flashing or repartitioning**: the system image is uploaded to
RAM and the kernel boots from there.

Repository: `/opt/hackios/hackios` (WSL Ubuntu, run as root). The host is
Windows; helper scripts live in
`D:\Users\Administrator\Documents\deepseek-harness\default-workspace`.
Public mirror: `coldreset/hackios-mars`, branch `main`, pushed from the local
`release` branch (`git push mars release:main`).

## How to run it

```
export DEVICE=mars            # without this: "mkubootimg.py: no u-boot.bin for redwood"
./xl reload                   # ~20 s, puts the loader on the phone
./xl ramdisk userland/system.apfs   # ~72 s for 2381 MB, RAM only
XL_SECS=150 XL_CMDLINE="debug=0x8 cpus=8 rd=md0 touchscreen=1" ./xl run
```

The kernel returns to the loader, which prints the interesting log lines on the
screen and holds a window (`loader_wait`, default 120 s). `fastboot oem done`
resets to Android immediately.

Do not use the `u-boot.bin` named `73875cf8…` (the 01:47 build): the phone
disappears from USB. The working one is `07b428b7…`.

## What works

- **Boot chain**: u-boot → `xnuloader/loader.efi` → XNU → launchd → SpringBoard.
- **Display**: 1440x3200, 60 fps; CoreAnimation runs on Adreno 660 through Mesa
  freedreno (`GL=1 ./build.sh`; `fb_ca_hz=120`, `FD_MESA_DEBUG=sysmem`).
  `gpu_recover` recovers a hung GPU block.
- **Touch**: ST FingerTip FTM5 over SPI (`drivers/input/hakios.focaltech.c`),
  works; gestures depend on the identity strings (`xnuloader/mkidentity.py`).
- **Boot menu**: drawn and functional — `fastboot oem menu up|down|select`,
  three items, the choice actually acts (`b435c27`). The phone's own keys drive it
  too: the loader reads them over SPMI (volume up/down move, power chooses). The
  first item now *boots*: it runs the payload the loader holds through the same
  `start_payload()` the host's `oem run` uses, verified to init and launchd
  (`486336` bytes of kernel log). See `docs/boot-menu.md`.
- **Keys**: the kernel reads all three (power, volume up, volume down) over
  SPMI; volume up reaches backboardd as consumer usage `0xE9` (`2ac4a2b`). The
  loader does the same two reads itself, with no PMIC driver of its own.
- **Wi-Fi up to the board-data step**: PCIe, MHI, QRTR, QMI, the memory
  handshake (firmware answers `result=0`), the regulatory database downloads in
  four acknowledged pieces.

- **Chinese interface**: the `.loctable` files held the translations all along, and
  `userland/mklocalizations.py` writes them into the language CoreFoundation actually
  asks for (SpringBoard's own lookup ignores `AppleLanguages`; measured). The white
  boxes that followed were a missing font face: `tools/cjkface.py` adds the Medium
  weight the interface asks for. See `docs/interface.md`.
- **Wallpaper**: Apple's poster job
  (`System/Library/LaunchAngels/com.apple.PosterBoard.plist`) is copied into the image,
  so `com.apple.posterboardservices.services` answers, `CollectionsPoster` runs and the
  home screen has its background.

## What does not work

- **Wi-Fi board data**: the radio accepts at most four `0x25` messages, 6144
  bytes each, one file per boot — 24,576 bytes — and rejects anything larger
  with `error 19`. The vendor board data is 58 KB. `docs/wifi-board-limit.md`
  has every test that led here, including what has been ruled out (chunk size,
  pacing, `total_size`, file id, BDF type, `end` flag, firmware version, real
  DMA buffers, slices, delayed path). The ROM (`/opt/hackios/rom/NON-HLOS.bin`,
  variant `lahaina.adsp.prod`) contains only `6490.wlanfw.eval_v1/v2_TOQ`, so
  there is no other firmware to try.
- **Audio**: no audio device, so the volume rocker cannot show a volume bar.
- **The switcher's cards**: white frames. No application snapshot is ever written —
  `/var/mobile/Library/SplashBoard/Snapshots` does not exist after a boot — and the
  switcher cannot be opened from a script, so its cards can only be looked at by hand.
  See `docs/interface.md`.
- **Boot without a PC**: the menu boots what a *host* staged. Nothing reads a
  payload or a system image from flash, so every session needs `xl reload` plus
  `xl ramdisk userland/system.apfs` (2381 MB, 73 s). The thyme port's design is the
  reference: a 4 GiB `darwin` partition carved off `data`, holding payload, system
  image and the `/private/var` store, read by the loader itself.
- **Metal**: `metal=3` gives backboardd a device but 24 calls are unimplemented;
  the GL path is what draws today.

## Next steps, in the order that pays off

1. **The switcher's cards** — nothing writes an application snapshot; find what should,
   or give the card a picture of its own.
2. **Wi-Fi** — blocked on understanding why the firmware stops after four
   messages. Static analysis of `amss.bin` failed: it is an ELF32/ARM image whose
   code does not disassemble (entry point is not code, Thumb `push` density is
   0.06 %, strings are mixed into executable segments). Needs the vendor's
   loader, or a different delivery mechanism.
4. **Boot without a PC** — put the payload and the 2.4 GB system image in flash
   and have the loader read them, then the boot menu is a boot menu and not a
   staging screen. Follows the thyme layout; also the prerequisite for saving
   `/private/var` between runs.

## How to work on this without wasting money

- One device round is 6–10 minutes: reload 20 s, upload 74 s, run 150–240 s,
  capture. The loader-only rounds (boot menu) are ~20 s.
- `logwords=a,b,c` is a whitelist on the loader's log screen: a new line that
  does not contain one of the words will not be shown at all. Keep the words
  narrow — a broad word like `wifi-pcie` fills the window and hides what matters.
- The screen dump shows the first 100 and last 50 matching lines when there are
  more than 150.
- **Verify the log belongs to this run** (`hakios_kver=…` and the kernel md5)
  before drawing any conclusion. Several rounds were wasted on logs that came
  from another run.
- `fastboot get_staged` must be given a `/tmp` path: the fastboot in WSL is a
  wrapper around `fastboot.exe`, which cannot write to `/mnt/d/...`.
- **The switcher cannot be opened from a script** (see `docs/interface.md`): every look at
  the cards costs a phone round and a person swiping up.
- **A screenshot is not evidence that the phone's panel shows anything.** The
  framebuffer is written through a cached mapping; only `splash_present()`
  (in `xnuloader/loader.c`) writes it back to the memory the display controller
  scans, and a grab reads back through that same cache. The boot menu passed
  "verification" this way for days while the panel was showing 花屏. For anything
  on the screen, look at the phone.
- **While a kernel runs, `./xl state` says `fastboot`** — the gadget enumerates and
  answers nothing (a `getvar` there fails with `AdbWriteEndpointSync failed`). It
  says `loader` again only after the kernel returns; then the log is held for
  `loader_wait` (120 s), and `./xl log` takes it. `oem done` resets immediately.
  Do not read "fastboot" as "the run failed": the run is in progress.
- Never build with `make kernel` outside `/opt/hackios/hackios`, and always copy
  `drivers/**` into `xnu-src/xnu-8796.121.2/bsd/dev/` afterwards — the kernel is
  compiled from `xnu-src`, not from `drivers`.
- Avoid nested quoting through `wsl.exe bash -lc "…"`: write a `.sh` or `.py`
  file and run it, or PowerShell will eat the `$( )`, the quotes and the pipes.
- After a run the phone sometimes has to be revived with 15 s on the power key.

## Repositories worth checking for progress

The user asked for these to be watched: when one of our own lines makes no
visible progress for two or three rounds, ask before going out to look, then
check these.

| repository | why |
|---|---|
| `https://github.com/Liquidation0619/hakios-thyme-mi10s` | closest sibling: Xiaomi 10S, same XNU 8796.121.2 / Darwin 22.5 / iOS 16.5, QCA6390 over PCIe/MHI/QRTR/QMI, touch, Adreno 650 on freedreno, persistence |
| `https://github.com/DBC1349/hackios-mi10ultra` | Mi 10 Ultra, the base thyme was forked from; Adreno 650 + `var_store`/`ufs_write` |
| `https://github.com/Chengdong-Yu/pong-wifi` | Nothing Phone 2, **QCA6490 on XNU**: PCIe/SMMU/MHI/QMI all up, dies in firmware RDDM |
| `https://github.com/daimile2/renoir_xnu_bluethooth` | Mi 11 Lite, same QCA6490, Bluetooth over GENI UART works |
| `https://github.com/UniXNU` | organisation: `Adreno740`, `AdrenoMetal`, `AirNir`, `GopFramebuffer`, `ArmSmmu4K`, `AdrenoPM4`, `AdrenoFirmware`, `RamBlock` |
| `https://github.com/oosexgang/hakios-sm7325` | the upstream this tree came from (POCO X5 Pro, redwood) |

Their documentation reads directly from
`https://cdn.jsdelivr.net/gh/UniXNU/UniXNU@main/docs/...`, and the Mesa patches
from `.../patches/mesa/turnip-darwin-kmd.patch`; `raw.githubusercontent.com`
and plain `git clone` are blocked from this machine, jsdelivr is not.

## 2026-12-14 04:22 — first boot to SpringBoard (mars, Xiaomi 11 Pro)

The machine reached SpringBoard at 04:22: home screen drawn, icons swipe, Settings opens,
Control Center opens. Two things had to be fixed first, and neither was a kernel bug:

1. **`xl` could not see the phone.** WSL has no USB passthrough, so the Linux `fastboot`
   installed at `/usr/local/bin/fastboot` never enumerated the device — every `xl` command
   that talks to the phone failed with `loader did not come up on USB`. `tools/wsl-fastboot-shim.sh`
   forwards to `C:\Qntool\fastboot.exe` and rewrites `/mnt/x/...` arguments to `X:\...`.
   With it, `oem ramdisk` uploads at **28 MB/s** (`3349 MB in 119 s`).

2. **Two disks are needed, not one.** `xl ramdisk userland/system.apfs` leaves the System
   volume resident in loader RAM (`md0`); `XL_RAMDISK=userland/root.apfs` then sends the 21 MB
   initsys image as the payload ramdisk, which the device tree hands to the kernel as `md1`.
   Only `root.apfs` → `[exec /sbin/launchd.darwin failed: No such file or directory]`.
   Only the resident System → `IOFindBSDRoot: md0 has not been configured`.
   Both together → launchd, then SpringBoard.

```sh
export DEVICE=mars
./xl ramdisk userland/system.apfs                       # 3349 MB, ~2 min, becomes md0
XL_RAMDISK=userland/root.apfs \
  XL_CMDLINE='debug=0x8 cpus=8 rd=md0 touchscreen=1' \
  ./xl run                                              # md1 = root.apfs
```

`XL_SECS` is the loader's return deadline (`loader_return_after`); with the default `8` the
loader takes the machine back before the UI appears. Use a large value (`7200`) when the point
is to *watch the screen*, and a small one when the point is to get the kernel log back.

**Do not `fastboot boot` a 4 MB image to get the loader back.** ABL refuses anything past its
boot-image size cap (`Failed to load/authenticate boot image: Load Error`); the working way back
is `fastboot flash boot C:\xnu3.img && fastboot reboot`.

**No screenshots while HakiOS runs.** The iOS side owns the USB controller and has no gadget
driver yet, so the device disappears from USB (`xl state` → `absent`), and there is no adb, no
`oem log`, nothing. Until the USB gadget work lands, evidence is screen photographs.

### What works / what does not (as of 04:22)

| | |
|---|---|
| SpringBoard, touch, swipe, Settings, Control Center | works |
| Frame rate | 8.2 ms a frame (`gap 8171 us`, 122 fps) on the device's own line — 120 Hz, GPU compositing |
| Wi-Fi | toggle present, stays off (no QCA6391 driver) |
| Bluetooth | icon greyed out (controller not brought up) |
| Flashlight | button absent (no LED subsystem) |

## 2026-12-14 04:39 — the device's own line verified on the phone

Booting with `devices/mars/run.sh`'s command line — `cpus=8 rd=md0 touchscreen=1
adsp=1 gpu=1 gl=1 adreno_nomeasure=1 cpufreq=1 sb_delay=600 fb_hz=120 fb_ca_hz=240` —
and the two disks (`xl ramdisk userland/system.apfs`, then `XL_RAMDISK=userland/root.apfs`)
brings up a working desktop: battery in the status bar, 120 Hz, GPU compositing.

The earlier runs of this session that "worked but felt wrong" (no battery, ~10 fps,
flat white surfaces) were exactly the line without `adsp=1`, `gpu=1`, `gl=1`,
`fb_hz` and `fb_ca_hz`. **Reading `devices/mars/run.sh` before inventing a command
line would have saved that hour** — it is the one place that says which switches
this phone needs, and it refuses to start when a piece it depends on is missing.

Two operational facts worth keeping:

- A run ends on its own when the loader's return deadline (`XL_SECS`) expires; the
  machine lands back on the U-Boot menu with `xl state` = `loader`, so the next run
  needs no power cycle as long as the deadline is long enough to see the result and
  short enough not to wait.
- While iOS runs, `xl state` = `absent` (no gadget driver), so logs are only
  readable after the run returns, from `logs/<HHMMSS>-run.log`.

## 2026-12-14 05:25 — the frame rate, measured instead of guessed

Two runs on the same phone, one boot argument apart:

| line | `MiniIOMobileFramebuffer: frame time` | a frame |
|---|---|---|
| `devices/mars/run.sh`'s line | `40 frames, gap 8171 us` | 8.2 ms — **122 fps, the panel's 120 Hz** |
| the same line plus `sound=4`, no `adreno_nomeasure` | `40 frames, gap 102564 us`, `presenter waited 94885 us` | 102 ms — 9.8 fps |

So the desktop's slowness was never the GPU. `hakios-gl` draws a frame in 5 to 16 ms
(`frame 1400: 5.4 ms`), and with the device's own line the frames reach the panel one per
refresh. What starved it was `sound=4`: its feeder thread fills a 7.3 MB ring with silence
and the window server then waits for a commit for 94 ms of every 102. The same line
without `adreno_nomeasure=1` also leaves the GPU path being probed every frame.

**Put a switch on the device line only after the line without it has been measured.**
`sound=4` is an amplifier test that plays silence on purpose (`tools/latency.py`, and
`drivers/audio/mars-sound.c`: *fed silence (never a tone: nothing is audible here, and
nothing is tested)*); it is not the way to get audio out of the system, and it costs the
compositor its deadline.

Where the 102 ms went, from `MiniIOMobileFramebuffer.cpp:1107` (`presenter()` sleeps on
`fSwapsWaiting == 0` until CoreAnimation hands a frame over) and `armVSync()`
(`NSEC_PER_SEC / refreshHz()`): the driver offers a slot every 8.3 ms, and a frame arrives
only when the window server commits one. The wait is on the submitting side, not the
drawing side.

`tools/frames.py` and `tools/latency.py` read a run made with `touch_lat=1` (`tl: p/c/g/s/v/f`
lines) and say, gesture by gesture, how much of each slow frame was draw, GPU, copy, or the
window server idling. This run carried 224 `tl:` lines and no gestures to read them against:
the next measurement needs the screen touched while the run is up.
