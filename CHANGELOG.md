# Changelog

What changed, newest first. One line a change: the part of the system, then what is different for whoever runs it.
The commits say how; `docs/` says why.

## Sources

What a build is made of, and where each part is fetched from. Nothing of these is kept in the repositories but the
changes to it; the scripts named fetch the release and put the changes on.

- the kernel: Apple's [XNU](https://github.com/apple-oss-distributions/xnu), tag `xnu-8796.121.2` (the release the Darwin 16.5 user space was built from) -- `xnu/apply.sh`, the changes in `xnu/hakios.patch` and `xnu/files/`, the drivers in `drivers/`
- the data volume: Apple's [HFS Plus](https://github.com/apple-oss-distributions/hfs), tag `hfs-627.100.6` -- `xnu/hfs/hfs.sh`, the changes in `xnu/hfs/hfs.patch`
- the boot: [U-Boot](https://source.denx.de/u-boot/u-boot) `v2026.07` -- `hakios-uefi/u-boot/apply.sh`, the changes in `hakios-uefi/u-boot/hakios.patch` and `files/`; the device's part in `hakios-sm7325/u-boot/`
- the UEFI (the other way to start): [Project Silicium's Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium) at `e51cd877e31c` -- `hakios-uefi/apply.sh`
- the GPU's OpenGL ES: [Mesa](https://archive.mesa3d.org/) 25.0.7, the freedreno driver for the Adreno -- `tools/mk-mesa.sh`, the changes in `tools/mesa/`
- the build tools: Apple's [libdispatch](https://github.com/apple-oss-distributions/libdispatch), [libpthread](https://github.com/apple-oss-distributions/libpthread) and [AvailabilityVersions](https://github.com/apple-oss-distributions/AvailabilityVersions), [bootstrap_cmds](https://github.com/markmentovai/bootstrap_cmds), [unifdef](https://github.com/fanf2/unifdef), the [macOS 13.3 SDK](https://github.com/joseluisq/macosx-sdks) and the [iPhoneOS 16.5 SDK](https://github.com/theos/sdks) -- `xnu-deps/setup.sh`
- not fetched by anything here: the Darwin 16.5 user space, which you lay out from your own IPSW (`sysimage/`), and the phone's own firmware, pulled from its Android (`fw-*`)

## 2026-12-25

- cellular diagnostics (Trial 112, pure RAM, same kernel as T111, `cmdline: 581/607`, only removed `modem_imsd_test=1`): state gate `r0==8 && bb_ia_b==0` held `WDS 0x20` while `r0=12` (`t=70..120s`) and fired cleanly once `r0=8` arrived at `t=130s`; still returned `rsn=1 vt=9 vc=1` (`IPv6 prefix unavailable`), ruling out `modem_imsd_test=1` (`770` `0x33`) as the cause of `9/1`. Shutdown timed out (`xl_run_rc=2`) after `dsp_ask_to_stop begin`, with watchdog cleanly restoring Android (`android_restore=1`).
- modem (gated `modem_ims_pdn=1`, default off; Trial 111, pure RAM, `cmdline: 599/607`, `wrapper_exit=0`, 0 SMMU faults): replace hardcoded `second == 60u` trigger in `drivers/modem/hakios.mars_qbb_reference.cpp` with explicit state gate `second >= 60u && bb_ns_r0 == 8 && bb_ia_b == 0` and log `r0/srad` directly on `[wds-ims]`. Trial 111 confirmed all preconditions met (`r0=8 srad=8 net=2`, `imsc=e0`, `imsa b=e0 ind=e0 n=2 m=0x24 r=e0 st=0 s=e0`, `QMI_IMS_DCM` `770` `0x33 -> 0`), yet `WDS 0x20` (`APN=ims`, IPv6) still returned `rsn=1 vt=9 vc=1` (`IPv6 prefix unavailable`) with no `0x20 PDP_ACTIVATE`.
- userland/cellular (`pdp_netd.m`, Trial 110, pure RAM, `XL_SECS=160`, `cmdline: 599/607`, `wrapper_exit=0`, 0 SMMU faults):
  - Publish and cleanly remove `State:/Network/Service/hakios-pdp0/com.apple.CommCenter`, `Setup:/Network/Service/hakios-pdp0/Interface`, and `Setup:/Network/Global/IPv4` `ServiceOrder` (preserving `en0`) in `userland/src/pdp_netd.m`. Verified `pdp_netd: configured pdp_ip0 (mtu=1492, cc-state=1)`, `default route rc=0`, clean teardown, and `dictionary com.apple.CommCenter in State:// is not present` dropped to `0`.
  - Android sanity check right before Trial 110 confirmed the carrier/tower itself had live `rmnet_data2` (`UP,LOWER_UP`, `MTU 1432`, global IPv6); in XNU, `mux=1` (`ctnet`) came up at `t=130/140s` (`s=e0 gs=e0`), while `mux=2` `IMS PDN` (`p2`/`IMS`/`ims`) still returned `9/1` -> `9/1` -> `2/211` — narrowing the regression squarely to the XNU/QMI side vs Trial 100/102.
- cellular diagnostics (Trial 109, pure RAM, `cmdline: 599/607`, `wrapper_exit=0`, 0 SMMU faults): tested a 3-way `IMS PDN` discriminator on confirmed LTE (`r0=8 srad=8`, `VoPS->false=0`) with `IMS/IMSA` bound (`imsc=e0`, `imsa b=e0 ind=e0 n=2 r=e0 st=0 s=e0`) and `QMI_IMS_DCM` service `770` live (`0x33 -> 0`). All three variants failed cleanly: `profile_index=2` (`TLV 0x31=2`) -> `ee 9/1`, uppercase `APN="IMS"` -> `ee 9/1`, lowercase `APN="ims"` -> `ee 2/211`; no `0x20 PDP_ACTIVATE` arrived. Also confirmed `mux=1` (`ctnet`) does not start until `t=120/130s`, independent of the `t=60s` `IMS PDN` attempt.
- modem (gated `modem_ims_pdn=1`, default off; Trials 107–108, pure RAM, `wrapper_exit=0`, 0 SMMU faults):
  - Added `IMS (0x12/0x98)` and `IMSA (0x21/0x33 TLV 0x10, 0x22, 0x20, 0x21)` bind/status sequence and `WDS 0x20` `rsn/vt/vc` call-end decoding into `drivers/modem/hakios.mars_qbb_reference.cpp`.
  - Trial 107 (`modem_ims_pdn=1`, `cmdline: 581/607`) and Trial 108 (`+ modem_imsd_test=1`, `cmdline: 599/607`, non-truncated): both returned `imsc=e0 imsa=(b=e0 ind=e0 n=2 m=0x24 r=e0 st=0 s=e0 16=2 17=1)`; Trial 108 confirmed `QMI_IMS_DCM` service `770` (`0x33 -> 0`) online alongside `IMS/IMSA` bind and `LTE` (`nas-sys radio=8`, `CommCenter kLTE=68`), yet the modem still did not emit `0x20 PDP_ACTIVATE` and `WDS 0x20` still returned `rsn=1 vt=9 vc=1` (`IPv6 prefix unavailable`), ruling out missing `IMS/IMSA` bind as the sole cause of `9/1`.
- cellular diagnostics (Trials 105–106, pure RAM, `wrapper_exit=0`, 0 SMMU faults):
  - **Trial 105 control (`cmdline: 581/607` non-truncated, `modem_ims_pdn=1` without `modem_imsd_test`)**: `IMS PDN` still returned `s=ee gs=ef`, clearing `modem_imsd_test=1` as the cause. Confirmed `CommCenter` already recognized `connection:0 pdp=0 interfaceName=pdp_ip0 apnName=CTNET`, while `[dms-tr]` showed a persistent 12 s `QMI_DMS_SET_OPERATING_MODE(RESET=4)` loop (`blk=3 -> 5 -> 8 -> 10`).
  - **Trial 106 (`modem_ims_pdn=1 modem_dms_rst_err=1`, `cmdline: 601/607`)**: stripped temporary `[wms-l]` probe, added `rsn/vt/vc` decoding to `[wds-ims]`, and tested returning local `QMI_ERR_NO_EFFECT` (`0x001a`) on `RESET(4)`. Exact `IMS PDN` failure codes captured: `t=60s` `rsn=1 vt=9 vc=1` (IPv6 prefix unavailable), `t=100s` retry `rsn=1 vt=2 vc=211`. Returning `0x001a` did not stop the 12 s `RESET(4)` loop (`blk=10`). Captured `CommCenter` `1.2 Ims Voice Support on LTE: kSupported -> kNotSupported`, `Network VoPS: true -> false`, `pnp.ctr: Baseband rejected the segment`, and `set.bb.mdl.1: FILETYPE_ATTACH_APN` immediately before `Radio Reset`.
- cellular diagnostics (Trials 103–104, pure RAM, `wrapper_exit=0`, 0 SMMU faults):
  - **`QMI_IMS_DCM` (QRTR service `770`) reverse channel on `mars`**: advertising service `770` via `modem_imsd_test=1` succeeded — the modem connected (`node 0 port 71/70`) and sent `0x33` (`SUB_DESTROY_INSTANCE`, 14 B), receiving the exact 8-zero-byte vendor response (`-> 0`). In Trial 104 (`modem_imsd_test=1 modem_imsd_reopen=1 modem_ims_pdn=1`), the modem did not issue `0x20 PDP_ACTIVATE` (note `modem_imsd_reopen` is only wired to the non-native NAS path, not `modem_native=1`), and the `mux=2` `IMS PDN` call returned `s=ee gs=ef` instead of Trial 102's `s=e0 ip6=1 pc=3 mtu=1432`; also noted `xnuloader` `BOOT_LINE_LENGTH` (`607` usable chars) trimmed the trailing flag at `cmdline_len=474`.
  - **`QMI_WMS_LIST_MESSAGES` (`0x05/0x31`, GW mode `TLV 0x11=1`)**: both `NV` and `UIM` storage returned `error=0` (count-only `n=0` at `t=70/90/110`; no message contents or numbers read/logged).
  - **`CommCenter` `context is not assigned` root-cause trace**: `46011` (`ChinaTelecom_USIM_cn.bundle`) has `AttachAPN` (`CTNET`) and `setupConfiguration` initially sets `configuration present: true` on `Internet.1`, but a subsequent `kOnline => kOffline (reset=true)` triggers `resetDataSettings`/`resetDataActivator` without re-running `setupConfiguration`; `AttachAPN.1` enters `Pushing via pushSettings` and never completes, and `DATA.pkt:0` reports `Found no interfaces` / missing `com.apple.CommCenter` in `State://`.
- release **`v0.10-mars-preview`**: clean kernel build adding QMI `IMS (0x12)`/`IMSA (0x21)` discovery, default-off gated `modem_ims_pdn=1` (`mux=2`, `APN=ims`, IPv6), `init.c` Carrier Bundles `chown(501, 501)`, and `pdp_netd` `pdp_ip0 Link` state; Trial 102 reproduced `t=60s` `IMS PDN` (`s=e0`, `gs=e0`, `ip6=1`, `pc=3`, `mtu=1432`) held 60 s (`IMSA st=0`, `WMS 0x31` `e11`), `wrapper_exit=0`, 0 IPA SMMU faults
- modem (gated `modem_ims_pdn=1`, default off): add `mux=2` `APN=ims` IPv6 PDN helper in `drivers/modem/hakios.mars_qbb_reference.cpp` (dials at `t=60s` once LTE settles, logs `ip4/ip6/pcscf/mtu` flags only, clean `WDS 0x21` release at `t>=170s`). Verified Trial 100 (`s=e0`, `gs=e0`, `ip6=1`, `pc=3`, `mtu=1432`, `st=e0`) and Trial 101 (`IMSA_INDICATION_REGISTER 0x0022` = `e0`, unsolicited `m=0x24` indications received, `0x21` `16:4=2 17:4=1`; confirmed `t=40s` `radio=12` returns `s=ee vt=9 vc=1` so waiting for `t=60s` LTE settlement is required)
- docs/branches: remove fully merged stale remote branches (`fix/mars-voicememos-audio`, `release`), keeping single `main` branch plus release tags
- userland (`ffaa1fa8`, verified in Trial 99): `chown(501, 501)` on writable Carrier Bundles directories in `userland/src/init.c` (`Operator1Bundle.bundle` symlink now resolves to `46011`, `domain=1 error=5` gone) and publish/clear `State:/Network/Interface/pdp_ip0/Link` in `userland/src/pdp_netd.m`
- modem (`142a056d`, verified in Trials 98–100): register QMI `IMS (0x12)` and `IMSA (0x21)` in `mars_qbb_coachz_services` (`15 -> 17`); read-only probes returned `error=0` for `WMS 0x34`, `VOICE 0x41`, `IMS 0x98/0x90`, and `IMSA 0x33 (TLV 0x10)/0x20/0x21`, and a `mux=2` `APN=ims` PDN test obtained real IPv6, both P-CSCF TLVs, and `MTU=1432` with clean `WDS 0x21` teardown
- release **`v0.9-mars-preview`** (`fb41e680`, Trial 95 pure RAM acceptance): enable `CONFIG_HAKIOS_TORCH=y` on `mars` (`torch=1` end-of-run replay, `torch=2` 125 mA pulse verified, `torch=3` `torch_test` `100%/25%/0%` pass in Trial 96) and queue early temporary `mode_pref=0x10` (`modem_nas_lte_only=1`, `TLV 0x17=0`) on NAS server up so `CommCenter` natively reports `4G`/`kRatLTE`/`460-11`/`attached=1`/`kNotRoaming`/`inHomeCountry=True` and NITZ time; clean build verified **27.18 MB** via `pdp_netd`, `wrapper_exit=0`, 0 IPA SMMU faults

- daily candidate (`ram-daily-v09-t1`, pure RAM): add open-source `userland/src/pdp_netd.m` + `userland/com.hakios.pdp-netd.plist` (configures `pdp_ip0`, `PF_ROUTE` default route, and `SCDynamicStore` from `kern.hakios.cellular_*` sysctls, no hardcoded IPs/carriers; verified **27.50 MB** live `geod`/`WeatherWidget` traffic, automatic cleanup on `WDS 0x21`, `up=1 registered=1 bars=4`, `wrapper_exit=0`, 0 SMMU faults), carrier-agnostic `mount_carrier_bundles()` read-only `bindfs` hook in `userland/src/init.c`, and exact `.tab` secondary video modes (`OV13B10` `4208x2368@30`, `OV08A10` `3264x1836@30`) in `userland/src/camera_device.c`. Also verified `OV13B10`/`OV08A10` standalone `cam=4` hardware frame capture (~33 fps, 0 errors)

- camera (mars, `ram-camera-jpeg-t1` pure RAM): add canonical `userland/var/mobile/Library/Preferences/com.apple.camera.plist` (`CAMUserPreferenceCaptureEncodingBehavior = 1`, Most Compatible JPEG; auto-registered by `userland/build.sh` and preserved under `var_store=1`). Verified `4032x3024` encode dropped from **10,622 ms** (SW HEVC median) to **111 ms** (72–134 ms, ~96x faster), render median **546 ms**, AK7314 wide AF active with 2 sweeps (372/348), 0 IFE/DSP SMMU faults, clean Android restore (verified in `ram-camera-jpeg-verify-t2`: `IMG_0001.JPG` `1,073,120 B` and `IMG_0002.JPG` `1,074,975 B`, JFIF header `ffd8ffe0...`, `124/158 ms` encode, `wrapper_exit=0`). Verified default-off gated `OV13B10`/`OV08A10` multi-lens registration in `ram-camera-multilens-t1` (`4 streams (wide+front+multilens)`, `IMG_0001.JPG` `1,074,633 B`, `147 ms` encode, 0 SMMU faults, `wrapper_exit=0`; secondary-lens capture pending)
- cellular (mars, offline patch): add `modem_nas_lte_only=0` boot-arg gate, `modem_pdp_keep=1` teardown guard at `t=170s`, `hakios_mpss_set_native_nas()` real QMI NAS PLMN/RSRP/RSSI sysctl bridge (type 2/4 guarded, clears stale signal when unregistered), and sync missing `ims_voice_support`/`lte_voice_domain` fields in `xnu/files/bsd/sys/hakios.nas.h`. RAM Trials 82–85 verified real `up=1 registered=1 bars=4 dbm=-82..-87 radio=8` (`plmn=460:11`, occasional `460:0` from `0x24 TLV 0x12`), 27.6 MB `pdp_ip0` `HTTP/1.1 200 OK`, and `modem_pdp_keep=1` keeping `pdp_ip0` open past `t=170s` with pre-shutdown `WDS 0x21` (`st=e0`). Fixed shutdown hang (Trials 83–86) by bounding `dsp_ask_to_stop(2000)` before the ~3.8 s SMP2P `0x106` stall; Trial 87 returned cleanly (`wrapper_exit=0`, `android_restore=1`, 0 IPA SMMU faults, `up=1 registered=1 bars=4 dbm=-84`, `27.55 MB` `pdp_ip0` `HTTP/1.1 200 OK`, pre-shutdown `WDS 0x21` `st=e0`)

## 2026-12-24

- audio (mars, `e7073faf`): set CS35L41 boost control to `0x21` and log power/volume registers during bring-up
- mars platform (`3a818d80`): consolidate button handling, PMIC shutdown, UFS write-boundary and `var_store` offset fixes, `xnuloader` and `select-system.py` updates, ringtone packaging, and daily userland service entries
- wifi (mars, `80ea797a`): add static PCIe locking, ioctl 383, RSSI sysctl, and SpringBoard status-bar signal/debounce updates
- camera (mars, `0bf8d8cd`): add AK7314 wide-camera autofocus support, parallel ISP still-image rendering, and explicit AE/AWB/AF status reporting (awaits fresh device re-test; software HEVC encoding remains slow)
- build (`9c6930cc`): register `hakios.camera_ak7314_af.h` and `hakios.pcie_mhi_protocol.h` in `drivers/map`
- docs (`a894dbde`, `628c7c07`): redact local workspace paths, device serial, legacy carrier IP, and upstream tool metadata
- cellular (mars, `18dcd8cb`, RAM Trials 52–81): merge native QBB bridge, deduplicated `hakios.mars_qbb_upstream_*.h` headers, SM8350 IPA v4.9 fixes (`TX=2, RX=20`, `STATUS_ENDP=12`, QMAPv1 `0x01000000u`, multi-mux header stride), WDS `GetCurrentSettings` mask `0xbf1f`, `hakios_mpss_set_native_data()` sysctl bridge, and `pdp_ip0` probe unblock (`drivers-check.py`: 95 files / 12 subsystems, pass). Trial 81 verified **27.6 MB** live 4G LTE traffic on `pdp_ip0` (`tx=3111 rx=20527 drop=0 checksum=0`), carrier DNS resolution (`example.com`, 2 A records), userspace `HTTP/1.1 200 OK` (511 B, `IP_BOUND_IF`), and stock `geod`/`WeatherWidget`/`trustd` TCP connections (`ESTABLISHED`, 33–47 ms RTT) on `46011` with zero SMMU faults. The other 3 Chinese carrier bundles remain packaged without physical SIM tests; `CommCenter` auto-dial takeover, signal bars, VoLTE/IMS, voice calls, SMS, and eSIM remain pending

## 2026-12-23

- cellular research (Xiaomi 11 Pro / mars): publish a reviewable Trial 50 patch archive for the native Qualcomm QBB bridge: expand the QRTR port table and the transport's port/service capacity, register additional QMI services, and let the modem-firmware reader fall back to `/redwood/fw/` when `/fw/` cannot be reached. A companion init patch mounts the experimental Mav17 preboot data read-only before the RAM-root experiment. These are archived research changes, not a new default kernel or a flashable cellular image ([patch notes](patches/cellular-trial50/README.md))
- cellular results (RAM experiment only): in the recorded Trial 50/51 runs, the stock `CommCenter` connected to the native bridge, DMS reported `ONLINE`, and NAS reported `REGISTERED`, `PS_ATTACHED` and LTE within the bounded experiment window; the phone then returned to Android. This is progress toward cellular service, not acceptance of everyday calling, SMS, mobile internet, VoLTE or eSIM ([details and limitations](README.md#已知限制))
- docs: separate the observed RAM-only results from unsupported product claims; the release does not include Darwin user space, factory services, modem firmware, SIM configuration or an installer

## 2026-12-22

- camera (Xiaomi 11 Pro / mars): publish the verification record for the stock Camera app taking wide photographs and saving real HEIC files through the Darwin path; this is a progress and evidence update, not a new kernel, image or camera-speed fix ([details](docs/camera-mars.md))
- camera diagnostics (mars): software HEVC encoding remains the dominant measured stage (typically 10–15 seconds); tested threading and quality candidates did not give a reproducible speedup and were not adopted, and read-only RAM call-stack sampling identifies active `VCPHEVC` worker threads rather than the earlier suspected `rootQueue.58` pool as the codec execution path. The device was returned to Android and the diagnostic libraries were not persisted
- docs: README now distinguishes the working basic capture path from unfinished camera features and links the measurements, limitations and follow-up questions

## 2026-12-21

- voice memos (Xiaomi 11 Pro / mars): the preinstalled app starts from SpringBoard, records, stops, saves and still has the new memo after a normal reboot once the stock `voicememod` daemon is registered and the Mars microphone path is fixed; on the installed system the 35-second acceptance memo was observed and played back by the user ([details](docs/voicememos-mars.md))
- audio (mars microphone and sound): the pull path uses explicit bounded ring accounting and shared DSP-visible memory, and can temporarily adopt an audio stream already mapped by the boot chain, restoring its original SMMU routing when finished
- kernel (arm64 I/O mappings): increase the permanent I/O mapping reserve from 8 MiB to 64 MiB so the Mars microphone bring-up does not run out of kernel virtual address space
- tools: host-only sanitizer checks for the dependency-free microphone-ring, wire-format and shared-buffer policies (`tools/audio-test/run.sh`); these do not replace device tests
- release: the v0.5 source preview also offers the verified standalone Mars kernel as a binary attachment for existing payload builders; the local daily image and Apple-derived user space stay outside the release

## 2026-11-13

- touch (the Xiaomi 11 Pro / mars, ST FTM5 on `qupv3_se11_spi`): the input pipeline now posts samples to the backboard; taps, drags and the home / app-switcher swipe work (`CONFIG_HAKIOS_FOCALTECH`, `touchscreen=1`)
- gpu (the Xiaomi 11 Pro / mars, Adreno 660): `gpu=1` starts the 3D core and registers the `HakiosGPU` service; `adreno_nomeasure=1` skips the unusable GCC debug clock counter on SM8350, all 21 bring-up steps pass, and CoreAnimation draws on the GPU (no software-renderer fallback)

## 2026-10-30

- repositories: `main` is the branch of `hakios-xnu-kernel` -- what was `hakios` and then `u-boot`; `hakios` is gone, `git clone` needs no `-b`
- site: a Changelog page, this file
- site: the commands to start with clone the public repository (`hakios-xnu-kernel`); `oosexgang/hakios` is private and cloned for nobody
- site: the documentation synced, with the guide to installing beside Android and the U-Boot page in the table of contents

## 2026-10-29

- u-boot: HakiOS's own U-Boot, started by the phone's bootloader from RAM; it starts the loader and the kernel from memory, nothing of the vendor's firmware in between
- u-boot: the loader's fastboot works under U-Boot (USB 2.0 without the link power states that dropped the cable after 3 s, endpoints and packet sizes as the loader asks, DWC3 transfers started when queued)
- u-boot: every download and every step says what it does on the screen, tagged `[oosexgang]`
- u-boot: `hakios sum` checks a flashed partition from the phone itself; `hakios reboot bootloader` gets to fastboot
- install: HakiOS beside Android: U-Boot in `boot_a`, Android in slot b untouched, a menu at every start (Android after 10 s, HakiOS (Darwin), fastboot, U-Boot's shell)
- install: choosing Android marks HakiOS's slot unbootable and lets the bootloader switch; U-Boot never changes which slot is active (changing it by hand once left every image refused with "Device Error")
- install: `tools/userdata-carve.py --wipe` makes `darwin` at the end of userdata; `tools/sparse-split.py` cuts an 8 GB image into pieces Windows fastboot can send
- storage: the data volume is HFS Plus in `darwin` after the system, about 12 GB, journaled, kept between starts; before, `/private/var` was a memory volume shown as 1 GB and empty at every start
- storage: HFS Plus built into the kernel; Apple's sources are fetched at `xnu/apply.sh`, only this port's changes are kept
- storage: the data volume's writes go straight to the flash and the cache is flushed when the journal asks (a flush and a read back after every write made the system crawl)
- storage: the loader takes any phone's `darwin` (name, type, unit, at least 20 GiB), not only the first phone's place and identifier
- storage: `tools/mkdatavol.py` makes the empty volume as a 50 KB image that leaves the system volume alone
- graphics: the installed image draws with the GPU (Mesa, `GL=1`): smooth, and the wallpaper drawn
- graphics: the system's other services and the processes that draw parts of the interface are in the image (`REST=1`): the wallpaper and the applications that need them
- graphics: frames at 120 a second (`fb_hz=120`), and `fb_measure=1` writes to the log how often the panel itself refreshes
- loader: nothing printed over the system's screen while it runs; the log still takes every line
- loader: its log written under U-Boot too; a download the computer gave up on no longer hangs it
- wifi: the Wi-Fi controller is found where the system looks for its address, so registering applications no longer waits 5 s for each (found by the ios-sapphire port)
- tree: Darwin, not iOS, in the sources, the scripts, the file names and the documentation; no file of Apple's in the repositories
- docs: installing beside Android, step by step (`docs/dual-boot.md`, in Russian too), and the U-Boot page with everything as it was done and checked
