# Storage boot: UFS, the Darwin volume, and the root switch (2026-11-21)

State at the end of this session: HakiOS boots **from `boot_a`** with no host, mounts the
APFS system image written into the `darwin` partition, and **switches its root to it**:

```
apfs: volume "System" of container 0: the volume header says 4617 files, 20437 directories, 654822 blocks of 4096 used
[ ok ] mount the Darwin volume read only
[ ok ] the Darwin volume is the root, the RAM part of the boot on /private/preboot
[ ok ] shift mount points with error: 0
```

What is still missing is the handover of process 1 to that volume's launchd (init prints
`init: done; process 1 idles`), and seven of the checks `flash_root()` makes fail because the
volume we built does not have the layout they expect (`System/Library/LaunchDaemons` is the
important one).

## 1. U-Boot had no storage at all

`fastboot oem ufslist` in the loader answered `block io: status 0x800000000000000E` (EFI_NOT_FOUND),
`handles 0`, so `ufs=2` could never produce `ufs_shared_pa` and the kernel never had `/dev/ufs_*`.
U-Boot's own probe failed at four places in turn, each found with `hakios blk;` prepended to
`bootcmd` (`uefi/u-boot/files/cmd/hakios.c`, `do_hakios_blk()`):

1. `dwc_iommu_enable: Failed to find IOMMU device for 'ufshc@1d84000': -19` — U-Boot has no
   `apps_smmu` driver, so the `iommus` phandle cannot resolve. Removed from the UFS node in
   `devices/mars/u-boot/files/dts/upstream/src/arm64/qcom/sm8350-xiaomi-mars.dts`.
2. `failed to initialize clocks, err:-19`, `failed to get reset, ret:-2`,
   `cannot get reset GPIO` — the same node and `&ufs_mem_phy` had `clocks`, `clock-names`,
   `power-domains`, `resets`, `reset-names`, `reset-gpios` removed: ABL already brought the
   controller and the PHY up, and the loader only reads.
3. `ufs_qcom_probe()` treated those as fatal. `u-boot/drivers/ufs/ufs-qcom.c`: the core reset is
   optional (`no core reset (%d): the controller is left as ABL left it`, `ufs_qcom_reset()`
   returns 0 when `!priv->core_reset.dev`) and so are the clocks (`no clocks to set up (%d): the
   controller keeps ABL's`, `priv->clks.count = 0`). Safe because `ufs_qcom_setup_clocks()` only
   writes the device ref-clock bit.
4. `ufs_qcom_power_up_sequence: Unable to get QMP ufs phy, ret = -19` is a warning only.

Result (panel):

```
[RX, TX]: gear=[3, 3], lane[2, 2], pwr[FAST MODE, FAST MODE], rate = 2
Device 0: KIOXIA THGJFAT1T84BAIRB Rev 1201, Capacity: 241580.0 MB = 235.9 GB (61844480 x 4096)
Driver 1..5: 15 MB, 15 MB, 32 MB, 2348.0 MB (601088 x 4096), 32 MB
hakios: ufs devices 1, block devices 6
```

All of it is captured in `uefi/u-boot/hakios.patch` (applied by `uefi/u-boot/apply.sh`), so a
fresh U-Boot build reproduces it. A working binary was saved at `/tmp/uboot-ufs-works.bin`
(md5 `034a6d7f9b3c3514abf3f2ad678fd397`).

## 2. The kernel's storage needs the loader, and the loader needs `bootcpu=7`

`drivers/storage/hakios.ufs.c` is a proxy: reads are served by the loader through the page named
by `ufs_shared_pa=` (`block_poll()` in `xnuloader/loader.c`, called from the watcher loop at
`:2682` and `:2692`). Without `bootcpu=7` the kernel runs on the loader's own core, the loader
never returns to that loop, and every read fails with

```
ufs: no answer from the loader to request 1 in 20 s: the storage is off from now on
```

which the mount turns into EIO. `bootcpu=7` is in upstream's own recipe
(`userland/rc.jobs.flashroot`: `root_apfs=ufs_darwin ufs=2 bootcpu=7`).

## 3. The mount point has to be in the image

`mount(2)` answers **ENOENT** for a mount point that does not exist, and the root is read only, so
`mkdir("/flash")` at boot cannot work either. `userland/build.sh` therefore makes `root/flash`
(the `mkdir -p root/sbin … root/LaunchDaemons root/flash` line), and `userland/src/init.c` tries
the `mkdir` anyway and reports both errnos of a differential probe (a made-up filesystem name
answers 19 = ENODEV, `apfs` answers 5 = EIO), which is how the "is APFS even registered" question
was settled: it is (`bsd/vfs/vfs_conf.c:264`, `bsd/conf/files:212`, both `#if APFS`).

## 4. The command line that boots it

```
cpus=8 bootcpu=7 rd=md0 loader_return_after=0 hv_wdt_pet=1 sb_delay=8 -v \
  ufs=2 root_apfs=ufs_darwin root_pause=20 \
  hakiospcie_wifi=23 hakiospcie_runtime=1 hakiospcie_dma_verified=1 \
  wifi_board_cap=0 wifi_mem_real=6
```

Packed with `xnuloader/mkpayload.py` + `tools/mkubootimg.py -d mars` into
`out/diag-boot.img` (33,325,056 B) and flashed into `boot_a`. `loader_return_after=0` never hands
back, `hv_wdt_pet=1` keeps the hypervisor watchdog fed, `-v` keeps the console on the panel, and
`root_pause` holds the panel after the attempt so the lines can be photographed.

## 5. What the seven failures are

```
== 7 of 10 checks failed ==
   * a synthetic /redwood on it, for this image      (EEXIST: /flash/redwood already exists)
   * our launchd jobs, not Darwin's                  (bindfs: /flash/System/Library/LaunchDaemons missing)
   * the firmware on /fw (adsp=1, sound=N)           (EEXIST: /flash/fw already exists)
   * the first boot's applications in /Applications  (0 applications in the volume)
   * this image back on /redwood                     (bindfs /private/preboot/redwood missing)
```

The two `EEXIST` ones are idempotence bugs in the checks, not in the boot. The other three say
that the volume in `darwin` is not Apple's layout: it has no `System/Library/LaunchDaemons`, no
`Applications`, and the OS/App **cryptexes** (`/dev/md0.c:1`, `/dev/ufs_darwin.c:1`) are not
there at all — iOS 16 keeps most of the system in those two disk images, and our
`userland/system.apfs` (built by `userland/build.sh SYSTEM=1` from the extracted root) does not
carry them.

## 6. Next

1. Give the volume Apple's layout: the volume needs `System/Library/LaunchDaemons` and
   `/Applications` at least, and the two cryptexes (`System/Cryptexes/OS` and
   `System/Cryptexes/App`, which are `.c` disk images upstream keeps on the flash — see
   `CRYPTEXES=flash` in `userland/build.sh`).
2. Only then is the handover meaningful: `userland/rc.launchd` says `exec /sbin/launchd.darwin`,
   which `run_rc()` rewrites to `exec /sbin/launchd` once `flash_root_mode` is set, so process 1
   becomes the volume's own launchd.
3. Diagnostics already in the tree for that step: the last 24 failed check names are printed at
   the end of the attempt, and the handover prints `--- handing process 1 to %s ---` plus
   `[exec %s failed: %s]` on **stdout** (`build.sh QUIET=1` sends stderr to `/dev/null`, which is
   why the first attempts said nothing).
