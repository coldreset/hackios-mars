# 在小米 11 Pro（mars）上装第二套系统：抄 Skyward 的机制

Skyward（<https://github.com/kirklin/skyward>，Rust 从零写的 recovery）解决的是同一件事：**不动分区表，在手机里装第二套系统，并且切换能扛断电**。它自己写的做法（README "How dual boot works"）：

1. 第二套系统的 **rootfs 是 `/data` 里的一个文件**，不是分区；
2. 两套系统的 **boot 镜像也放在 `/data` 的一个文件**里，切换时**只重写"下一次启动那个 slot"的 `boot` 和 `init_boot`**，`vendor_boot` / `dtbo` / `recovery` / `vbmeta` / `super` / 固件都不动；
3. 每一步先写 `/metadata`，断电后下次开机接着做完；
4. 第二套系统借用已装系统的 `vendor_boot`/`dtbo`；
5. 切换回 Android 时，先把 Android 原来的 boot 镜像写回去。

## mars 上的实测约束（今天在手机上量的）

| 事实 | 数值 | 影响 |
| --- | --- | --- |
| `super` 是 **virtual A/B** | `lpdump`: `Header flags: virtual_ab_device`，`system_b`/`vendor_b`/`odm_b`… 的 Extents **全空** | 没有"slot B 的动态分区"可占 |
| `/data` | **FBE 加密**（`ro.crypto.state=encrypted`、`ro.crypto.type=file`），225 GB，剩 210 GB | 抄 `/data` 里放文件这条，必须先实现 FBE 解密（Skyward 是靠跑已装系统自己的解密程序，HakiOS 里没有这套） |
| `/metadata` | 11 MiB | 放不下 rootfs，只能放**切换状态** |
| `boot_a` / `boot_b` | **各 192 MiB**，未加密 | 现在只启动 slot A，**`boot_b` 整块空闲** |
| `vendor_boot_b` / `dtbo_b` | 96 MiB / 24 MiB | 备用空间 |
| `xnuloader` | 已经会读 GPT（`find_log_partition()` 按名字找 `logdump`，并枚举所有分区名/位置/大小） | 之后要"从分区读 payload"，loader 已经有底子 |

## 因此：抄机制，但把存储换成"slot B 的 boot 分区"

- **载荷（内核 + APFS root）就放在 `boot_b`**（192 MiB；我们的内核 15.96 MB + 最小 root 19.78 MB ≈ 36 MB，绰绰有余，全尺寸 system.apfs 2.7 GB 放不下——这是第一阶段只做"最小系统"的边界）；
- **`boot_a` 是活动槽**：既能放 Android 的 boot，也能放我们的 U-Boot（现在 `xl enter` 用的就是 `fastboot boot` 的同一份 U-Boot 镜像）；
- **切换** = 只重写"下一次启动"那一个槽的 `boot`，`vendor_boot`/`dtbo`/`super`/固件不动 —— 与 Skyward 完全一致；
- **状态写 `logdump`**（loader 已经在按名找它）或 `misc`，断电后下次开机接着做；
- **Android 的原 `boot_a` 先备份到 `boot_b` 的头部**（天空塔的"两份 boot 镜像放在文件里"在这台机器上的等价物），卸载时写回。

## 第一阶段（可以今天就开始做）：装一次，之后开机不用 USB

1. `tools/persist.sh save` —— 读出 `boot_a`（`fastboot get_staged`/`fastboot flash` 反向，或 `adb shell dd if=/dev/block/by-name/boot_a`），存到 host 的 `out/boot_a.stock.img`，并记 sha256；
2. `tools/persist.sh install <root.apfs>` —— 用 `tools/mkubootimg.py -d mars` 造一份**内嵌 payload 的 U-Boot 镜像**（内核 + 这一份 root.apfs），`fastboot flash boot_a`；
3. `fastboot reboot` —— 现在手机开机即进 HakiOS，**不再需要 `xl` 上传 2.69 GB**；
4. `tools/persist.sh uninstall` —— 把第 1 步存的 `boot_a.stock.img` 写回，回到纯 Android。

第 2 步之前必须确认：`boot_a` 的 192 MiB 够放下 `u-boot + payload`（36 MB，够），并且 `mkubootimg.py` 的镜像头是小米 bootloader 认的格式（`xl enter` 已经在用同一份 U-Boot，只是走 `fastboot boot` 而已）。

## 第二阶段：真切换（Skyward 的 dual boot）

- `boot_b` 里放"Android 原 boot 的备份 + 我们的 payload"，`boot_a` 里放 U-Boot；
- 菜单（xnuloader 现有那屏）加一项"切到 Android"：写 `boot_a=原镜像`、状态写 `logdump`、`fastboot reboot`；再一项"切到 HakiOS"：写回 U-Boot；
- 断电安全：每次只写一个分区，写前把"要写到哪个槽、写什么、sha256"记进 `logdump`，写后记"完成"；loader 起来时如果发现"未完成"，按记录的 sha256 校验并重写；
- 需要 loader 侧的新能力：**按分区名读 payload**（现在 `hakios load` 读的是 U-Boot 里内嵌的 payload；第一阶段正因如此才能零改动工作）。

## 与 Wi-Fi/基带的关系

这条线不碰安全世界（TZ/XPU），纯宿主侧，所以不受 Wi-Fi（固件内部崩，见 `HANDOFF-wifi-2026-11-20.md`）和 IPA（`SCM_PAS_AUTH_AND_RESET` 被 TZ 拒）的影响。做完的产出是"重启后还在的 HakiOS"，也是后面所有驱动线调试成本的分母：**再也不用每次上传 2.69 GB**。

## A resident build: two boot arguments that are not optional

`loader_return_after=0` means "never hand control back", which is what a phone that is
meant to stay in HakiOS wants.  Two things then have to be in the kernel's arguments or
the result is misleading:

- **`hv_wdt_pet=1`.**  The loader arms Qualcomm's hypervisor watchdog (at most 65 s) and
  feeds it only while `seconds_since(started) < budget + 60` — with a budget of 0 that is
  the first minute only.  With `hv_wdt_pet=1` the kernel feeds it itself (`smc #0` with
  `0x86000007` every 10 s), the same arrangement the ladder runs use to last 240 s.
- **`-v`.**  Without it the kernel keeps its text off the screen (iBoot's "graphics
  mode", `v_display` in xnuloader's boot args), so the panel keeps showing the loader's
  own splash and menu while the system runs underneath: a healthy phone then looks
  exactly like one stuck at the menu.  With `-v` the kernel console stays on the panel.

Measured on the phone: with the resident arguments but no `-v`, the panel showed the
loader menu unchanged for well over a minute while the kernel was alive and process 1 was
idling — the watchdog staying fed is what proves it was alive, because a dead kernel is
reset inside 65 s.

## The boot that worked on 21 November 2026: two images, cryptexes on the flash, no host

Stage A above booted the small image as the root.  The system that draws — SpringBoard,
backboardd, 34 jobs, the Darwin volume on `sda35` as the root — needs **two** images: a
resident one (`flashboot.apfs`, the boot volume with stage0 as `/sbin/launchd`) and the
payload's ramdisk (`root.apfs`, the port's small image, which stage0 mounts on `/redwood`).
The first attempt carried the two cryptexes in the resident image too, which made it
984 MB — four times what `boot_a` (192 MiB) holds, so that boot needed a host every time.

What fits, and what the phone now boots by itself:

- `userland/flashboot.apfs` built with **`FLASHBOOT=1 CRYPTEXES=flash`**: the boot volume
  alone, **22 MB** (23,080,960 B).  The cryptexes are read from the phone's flash instead.
- the OS cryptex as its own APFS container, built from `sysimage/cryptex` with the dyld
  shared cache linked in (`System/Library/Caches/com.apple.dyld`, from
  `sysimage/20F66__iPhone10,3_6`), `mkapfs.py -z`: **1,009,278,976 B** = 246,406 blocks of
  4096.  Written with `dd` into `darwin` at **block 2,105,921** — the first block after the
  Darwin volume (8,625,852,416 B = 2,105,921 blocks) — and read back: `NXSB` at 0x20, the
  same magic at that block.  The kernel's APFS walks containers back to back
  (`apfs_vfsops.c`, the loop that reads a superblock, takes its block size and count and
  moves on), so `,c=1` of `/dev/ufs_darwin` is this container, and `init`'s
  `mount_cryptex()` finds it after `md0` answers `EINVAL` because the resident image is the
  boot volume alone (`userland/src/init.c:145`).
- `out/darwin-resident.img`, **56,424,448 B**, flashed to `boot_a`:
  `mkpayload.py` with `kernel=hakios-kernel resident=userland/flashboot.apfs
  ramdisk=userland/root.apfs` and **no `--usb`** (a payload with `--usb` waits at the
  loader's menu for a host; without it the loader takes its one-shot path and boots), then
  `mkubootimg.py -d mars -l xnuloader/loader.efi -p out/darwin-resident.bin`.
  The arguments are `cpus=8 bootcpu=7 ufs=2 root_apfs=ufs_darwin rd=md0 touchscreen=1
  sb_delay=8 loader_return_after=0 hv_wdt_pet=1 -v`.

Consequences worth knowing:

- **With no host there is no USB**: the loader only brings its fastboot interface up when a
  host talks to it, so on this boot `./xl state` answers `absent`, there is no screenshot
  and no log.  What is on the panel is the only evidence — and it was the home screen.
- The phone stays in Darwin: `loader_return_after=0` means the loader never takes control
  back.  To get Android again, power + volume down to the bootloader and
  `fastboot flash boot_a out/boot_a.stock.img` (201,326,592 B, `/data` untouched).
- `-v` keeps the kernel console on the panel over the interface; leave it off for a boot
  meant to be looked at, on when the panel is the only log there is.
