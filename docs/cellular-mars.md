# The modem on mars (Xiaomi 11 Pro, SM8350): what this port knows

> **Status note (2026-12-24):** This document is the historical record of the early bring-up, last revised on 17 November 2026; its “does not work” findings below describe that earlier stage. Later isolated RAM-only experiments (Trials 52–81) merged the native QBB bridge, SM8350 IPA v4.9 fixes (`TX=2, RX=20`, `STATUS_ENDP=12`, QMAPv1 metadata `0x01000000u`, `modem_ipa_ul_fallback=1`), WDS `GetCurrentSettings` mask `0xbf1f`, `kern.hakios.cellular_*` sysctl bridge, and `pdp_ip0` unblocking. In Trial 81, `pdp_ip0` carried **27.6 MB** of live 4G LTE data (`tx=3111 rx=20527 drop=0 checksum=0`, zero SMMU faults), resolved `example.com` via carrier DNS, completed a userspace `HTTP/1.1 200 OK` request (`IP_BOUND_IF` to `pdp_ip0`), and carried stock `geod`, `WeatherWidget`, and `trustd` HTTPS connections (`ESTABLISHED`, 33–47 ms RTT) on a single tested SIM (`46011`). The other three official Chinese carrier bundles remain intact (bundle-ready, untested on physical SIMs). `CommCenter` autonomous dialing, stable signal bars, VoLTE/IMS, voice calls, SMS, and eSIM remain pending. Subsequent RAM-only Trials 82–85 validated `hakios_mpss_set_native_nas()` (real `plmn=460:11`, LTE `radio=8`, `-82..-87 dBm`, `bars=4`, `up=1` delivered to SpringBoard), `modem_pdp_keep=1` (keeps `pdp_ip0` active past `t=170s` and sends pre-shutdown `WDS 0x21` with `st=e0 ind=2`), and showed `modem_nas_lte_only=0` drops LTE registration at `t=30` when `ncmd=2` (`0x1c`) clears `5GNR`/`1X`/`EVDO` bits. Known open issue: Trials 83–86 (both `modem_pdp_keep=1` and `=0`) hung the shutdown thread inside `dsp_ask_to_stop()` while userland remained alive until watchdog reset (`android_restore=1` on all four); `modem_pdp_keep=1` is ruled out as the sole cause. Trial 86 instrumentation confirmed `smem_poke`/`IPCC_SEND` completed, SMP2P `slave-kernel` moved `0x6 -> 0x106` at `122 ms`, and the poll loop ran to `iter=15872` (`3.78 s`) without receiving `DSP_STOP_ACK (0x8)`. See [`README.md`](../README.md) and [`CHANGELOG.md`](../CHANGELOG.md).

This is the state of the modem bring-up on mars as of 17 November 2026, written down because the
findings are in the logs and in the experiments, not in the driver's comments.

## What works

* The image loads and TrustZone takes it: `SCM_PAS_INIT_IMAGE` returns 0, `SCM_PAS_MEM_SETUP`
  returns 0 for `0x8f000000` and the image's 256 MB, and `SCM_PAS_AUTH_AND_RESET` returns 0 **once
  the RMTFS buffer is shared the way TrustZone wants it**.
* The modem runs: `slave-kernel = 0x6` about 80 ms after TrustZone lets it out, GLINK's `IPCRTR`
  opens both ways, QRTR gets a HELLO from node 0, and it then tells of two services.
* It asks for its file systems and we answer: `RMTFS_OPEN` for `/boot/modem_fs1` and
  `/boot/modem_fs2` (modemst1 and modemst2, 8 MiB each) both succeed, served out of the run image
  (`fw/modem/...`) because `ufs=2` gives no storage under this port's loader
  (`ufs: no partition information in this UEFI`).
* The buffer is shared: 3 MiB at `0xFB000000`, which is the one window of DDR that is free, below
  4 GB, and acceptable to TrustZone.

## What does not work

* The modem asks for a 3 MiB RMTFS buffer (`RMTFS_ALLOC_BUFF`, request 0x4) and, once it has it,
  asks to read a sector. **Answering that read with success resets the whole machine** -- the
  watchdog of the modem, not a lock in this kernel: the screen shows the link thread turning three
  times and stopping at the top of the fourth, and no log survives.
* Answering it with a refusal does *not* reset the machine: the modem gives up on its own
  (`slave-kernel = 0x107`) and says so:
  `fs_device_efs_rmts.c:161:[6 ,3145728, -907861464] EFS: rmts_get_buffer api failed`.
* So the reset is caused by what the modem does *after* it receives the data it asked for, not by
  the copy, not by the shared window, not by answering from the receive path (all three were
  ruled out one at a time).

## Two channels that do not work, and why

* **The kernel's log** never reaches the host after such a reset: the machine comes back in Android,
  so the loader never gets to collect it, and every `logs/*-run.log` from those runs is the loader's
  own banner (680 bytes).
* **SMEM's item 421** (the modem's last words) does survive the reset, but Android boots in between
  and its own modem clears the item before anything of ours can read it: at the next U-Boot the item
  is already `not there`.

## What the experiments established, in order

1. `AUTH_AND_RESET` failed with `-3145799` (`0xffcfffb9`) while INIT and MEM_SETUP passed. The
   image, its hash table, the region, and the AOSS/RPMh order were all verified one at a time; the
   cause was the buffer: TrustZone would not share the memory we offered, and then refused to start
   the image at all.
2. `rmtfs_share()` asked for three destinations, `HLOS + MSS_MSA(15) + NAV(0x2b)`. **mars has no
   NAV**: with `modem_no_nav=1` the share is accepted (`THE MODEM MAY USE THE BUFFER`) and the
   image starts. Upstream's `docs/ru/cellular.md` does not mention this difference.
3. `sleep_ms()` overflowed above 2147 ms (`delay_for_interval(2200, NSEC_PER_MSEC)` is 2.2e9, past
   int32) and every step from 2 on stopped inside the annotation's two-second pause. Fixed by
   sleeping in one-second pieces.
4. The RMTFS answer is sent from the link thread, out of the receive path, and that is not what
   stops the machine.

## The next instrument

The screen is the only channel that survives: the kernel draws into the loader's framebuffer
(`PE_state.video.v_baseAddr`, `1440 x 3200` at `0xea600000`) and those pixels outlive the reset.
Reading them back from a photograph is unreliable (sixteen levels of grey, perspective); the two
routes that would make it readable are

* a 5x7 font in the kernel, so the words are drawn as text, or
* a write of the words into the `darwin` partition, which Android can read back with `dd` under
  `su` -- no photograph at all.

## What the night of 11-18 established

* **The refusal was ours.** The modem's `ALLOC_BUFF` was answered `NOT GIVEN` because
  `RMTFS_BUFFER_SIZE` was 2.5 MiB (`0x280000`) while the modem asks for 3 MiB (`0x300000`). With
  the size fixed the modem goes on to its first real EFS read.
* **That read, exactly.** `the read was of file 0 (count 1) from sector 1, 1 sectors, at 0xfb000200`
  -- modemst1's second 512-byte sector, the EFS superblock. The window we filled was byte for byte
  the file's own bytes.
* **What kills the phone.** Answering that read *successfully* resets the SoC within about 80 ms
  (no log at all). Answering *refused* does not: the modem gives up cleanly with
  `fs_device_efs_rmts.c:161:[6 ,3145728, -907861464] EFS: rmts_get_buffer api failed` and
  `slave-kernel = 0x107`. Ruled out one by one: the data (fake success, live), the amount
  (`max_sectors=8`, dead), the mapping (`VM_WIMG_IO`, dead). The only variable left is that we said
  success.
* **Android serves the same bytes.** The EFS is fed by the vendor daemon `vendor.rmt_storage`
  (`/vendor/bin/rmt_storage`, 42,688 B, links `libqmi_csi`, `libqmi_common_so`, `libmdmdetect`;
  no crypto of any kind). Its boot-time sequence is OPEN `modem_fs1`, OPEN `modem_fs2`,
  ALLOC 3,145,728, read `fs1` at 512 (512 B), read `fs2` at 512 (512 B), read `fs2` at 1024
  (3,144,704 B), then a 3 MiB write of each at 12.9 s and 144.5 s. So a successful read is followed
  by more reads in the same session -- which is exactly the part we never reach.
* **The partitions are containers.** `modemst1/2` and `fsg` are `IMGEFS*` images with a 472-byte
  envelope (`version 3`, payload `0x2ffe00`, high-entropy body), so "the bytes look odd" is not the
  explanation either -- Android hands the modem the same container.
* **A channel that survives.** The kernel draws its six notes on the framebuffer *and* leaves them
  in the shared memory's last page (`0x80900000 + 0x1fe000`, magic `HNOT`). The loader now answers
  `fastboot oem notes` with those six lines as `INFO` replies, so a reset no longer costs the
  evidence -- provided the notes are read on the next `xl enter`.

## The command line this needs

```
cpus=8 rd=md0 touchscreen=1 modem=1 modem_step=11 sb_delay=600 modem_ipa_fw=0 \
modem_buffer=0xFB000000 modem_no_nav=1 modem_quiet_reads=1 \
soc_ipa_base=0x1e40000 soc_gsi_base=0x1e04000 soc_ipcc=0x408000 soc_aoss=0xc300000 \
soc_rsc=0x18220000 soc_apps_smmu=0x15000000 soc_smem=0x80900000 soc_imem=0x14600000 \
soc_ipa_stream=0x5c0 soc_ipa_stream_uc=0x5c2 soc_ipa_fw=ipa_fws \
soc_mpss_mem=0x8f000000 soc_mpss_size=0x10000000
```

Without `soc_ipcc` there is no IPC: GLINK never comes up, `IPCRTR` is never opened, and the modem
dies before it says a word to us. That is not a subtlety of the modem -- it is a missing argument,
and it silently produced six runs of "the modem says nothing".

`xl` does not append `devices/mars/soc.args`, the kernel's boot-argument buffer is 607 characters,
and `PE_parse_boot_argn` takes the last occurrence of a name -- so the `soc_*` arguments above have
to be passed by hand and never twice.

## What the same night established afterwards (it corrects the line above)

The first summary of the night blamed "saying success" as such. Two experiments afterwards narrowed
it down, and the narrower answer is a different question to ask next.

* **A refused superblock is survivable; a valid one is not.** With `modem_rmtfs_blank=1` (the window
  is zeroed and the read is answered *successfully*) the phone lives: the modem reads an invalid
  superblock, gives up with `fs_rmts_pm.c:1009:[5, 6] rmts_read_iovec failed`, and everything is in
  the log. So a successful answer does not by itself reset the machine -- the *content* it accepts
  does.
* **It is the very first read, not the second.** `modem_rmtfs_silent_after=N` means "answer N reads,
  then go silent" (the counter is checked before the reply is built). `N=1` therefore answers
  *nothing*: the modem's dog fires (`dog_hal_common.c:177:DOG detects stalled initialization, triage
  with IMAGE OWNER`), `slave-kernel = 0x107`, and the phone lives. `N=2` answers exactly the first
  read -- modemst1's superblock -- and the phone resets within about 80 ms, before the modem asks for
  anything else. So the reset follows the modem *accepting* the first superblock, and no further
  request of ours is involved.
* **The data is genuine.** The four file systems are read at run time from the phone's own
  partitions (`hakios_ufs_read_partition()`; the `fw/modem` image fallback never triggers), and the
  `fsg` checksum the kernel computes (`FNV-1a`, `0x9d4f9e3b04b30f44`) is byte for byte what `dd` on
  the phone gives. `modemst1/2` are rewritten by Android's modem at 12.9 s and 144.5 s after boot,
  so cross-boot checksums of those two mean nothing.
* **Echoing the iovec back does not help** (`answer[]` grown to 256, TLV `0x10` with the pieces
  copied in): still a reset. **`memcpy` instead of the byte loop does not help** either, and neither
  does a 4 KiB-granular `settle()` -- so "we are too slow for the modem's timeout" is not shown.

### What the freeze ladder settled (18 Nov, afternoon)

The live log was lying about *where* it looked: the loader chose the newest window of
the kernel's ring and then indexed it `(from + i) % total`, so every log came back as
the **first** 192 KB with a tail of stale bytes, and nothing the kernel said after about
117 s (the modem up, the four RMTFS requests, the give-up) was ever read. Indexed
absolutely, one late fetch carries the whole exchange.

With that channel working the question "does the modem pull the phone down, or does our
code die?" could be answered by making our side do *nothing at all*:

| what the kernel does after the answer | what happens |
|---|---|
| refuses the read (`modem_rmtfs_rw_off=1`) | lives; the modem gives up 45 ms later (`0x107`, `fs_rmts_pm.c:1009:[5, 6] rmts_read_iovec failed`) |
| answers read 1, then **freezes** (`modem_rmtfs_halt=1`) | lives to the deadline: the first answer is acceptable to it |
| answers reads 1 and 2, then **freezes** (`modem_rmtfs_halt=2`) | the phone is gone, and no log survives |

A frozen kernel sends nothing, touches no MMIO and reads no storage, so the 80 ms that
follow the second answer are the modem's own doing: it **asserts and pulls PS_HOLD**.
Consistently, a window of zeroes is refused cleanly (`rmts_read_iovec failed`, phone
alive) while a window holding the real container sends it down: it is parsing the EFS
container and failing inside itself.

Two dead ends measured the same afternoon:

* **A header with a zero body** (`modem_rmtfs_zero_after=0x1d8`): still a reset. The
  container's 472-byte header alone is enough to send it down that path.
* **The buffer at 0x9c700000** (the CDSP image, where the phone's own heap falls):
  TrustZone *shares* it now that the share names two destinations, and then
  `SCM_PAS_AUTH_AND_RESET` answers `-3145796` — that address sits inside the modem's own
  0x8f000000+0x10000000 region, so the image and the buffer collide. The address is not
  free to choose; 0xFB000000 stays.

What is left, and the order to test it in:

1. **A valid magic with a zero body.** Serve the superblock's first bytes and nothing else: if the
   phone lives, the modem is parsing deeper into EFS; if it dies, a magic alone is enough to send it
   down the fatal path.
2. **Tell a modem assert from a kernel panic.** The PMIC's PON block (`pon_pbs@800`, `pon_hlos@1300`
   on `pmk8350`) keeps the reset reason across a reset; reading it in the loader (or in the kernel at
   the next boot) says whether `PS_HOLD` was pulled or the AP died. `ro.boot.bootreason` is useless
   here -- it reads `bootloader` because the loader was entered through `fastboot boot`.
3. **Compare the two superblocks.** `modemst1` and `modemst2` are written three minutes apart; if the
   modem insists that both carry the same generation and we hand it a pair from two different
   generations, that is a plausible reason for it to die on the first valid read. Waiting past the
   144 s write before starting a run is the cheap half of this experiment.

## The buffer address was the whole story (19 Nov, 01:00)

The modem did not reset the phone because it disliked an answer. It reset the phone because the buffer we
handed it was not a buffer its EFS code can use.

`rmt_storage` on this phone maps a UIO device called `rmtfs`: physical **0xD6A00000**, size **0x300000** --
exactly the 3,145,728 bytes the modem asks for in `ALLOC_BUFF`. We had been handing it `0xFB000000`, a hole in
DRAM between the ramdisk and the resident image: writable, shared with the modem by TrustZone, and useless to
the modem's EFS code, which faulted and took the machine down with it. Every observation that made this look
like a protocol problem is explained by that: all zeros in the window survived (nothing to parse), a real IMGE
header killed the machine (it parsed it), answering the first read and then freezing survived, answering the
second did not, and serving fs1's bytes for fs2 did not help either -- the bytes were never the point.

With 0xD6A00000 the exchange completes and the machine stays up (`logs/004228-run.log`):

    mpss: rmtfs: the modem opens /boot/modem_fs1 (modemst1, 8388608 bytes): caller 1
    mpss: rmtfs: the modem opens /boot/modem_fs2 (modemst2, 8388608 bytes): caller 2
    mpss: rmtfs: the modem asks for a buffer of 3145728 bytes: given ours at 0xd6a00000
    mpss: rmtfs: the modem reads 1 pieces of modemst1: served
    mpss: rmtfs: the modem reads 1 pieces of modemst2: served
    mpss: link: the read was of file 1 (count 1) from sector 2, 6142 sectors, at 0xd6a00400
    mpss: link: rmtfs: 6 requests, 3 reads (6144 sectors), 0 writes, 0 refused
    mpss: link: down; GLINK said 178 and heard 201 messages, QRTR sent 89 and received 75 datagrams

What is left is the modem's own state: its entry still says 0x107 rather than "up", so DMS and NAS are not
started. `devices/mars/run.sh` now carries `MODEM_BUFFER=modem_buffer=0xd6a00000` for every modem experiment,
and the driver's default is that address.

## The IPA's firmware, and what happened once it started (19 Nov, 01:30)

The modem's own last words named the next thing: `ipa_hal.c:7446:IPA Assert: GSI_STATUS_SUCCESS == errval
failed: Failed to initialize GSI channel: CHID 1 IPA EPID 6 errval 5`. That is the modem's IPA, which needs the
IPA's firmware before the modem starts. It was not in our image: the phone keeps it at
`/vendor/firmware/ipa_fws.{mdt,b00..b04}` (7,020 bytes of header and five segments), and `fw-modem/image/`
had never been filled. `userland/build.sh` now puts it in the small image as `fw/image/ipa_fws.*`, the
driver's default name is `ipa_fws` (it was `yupik_ipa_fws`), and the loader looks for it through
`image_file()` -- the small image first, then `/fw` on the root -- so it can be loaded without rebuilding the
2.7 GB system image.

With it there, the IPA comes up (`logs/012034-run.log`):

    mpss: 7: the IPA's image: 3 segments to load, 0x7000 bytes from 0x8b710000
    mpss: 7: THE IPA'S FIRMWARE IS LOADED AND STARTED (image 15, 3 segments)
    mpss: 7: GSI_CFG 0x205 (bit 0 GSI enable, 1 MCS enable, ...), MCS_CFG 0x1 (bit 0: the sequencer runs)
    mpss: 7: THE MODEM SAYS IT IS UP: "slave-kernel" says 0x6, 74.521 ms after TrustZone started it

and the machine stays alive through step 8, where the IPA is shut down again and the SMMU reports that it
refused the IPA nothing.

What is left: a full run (`modem_step=11`) with the IPA up stalls the kernel. The IPA's own tables
(`ipa_memory_init()`, `ipa_hardware_init()`, `hakios_ipa_data_setup()`) are still skipped by
`modem_ipa_raw=1`; those writes are the next thing to attribute, one at a time, with `modem_ipa_quiet=1`
(the reads of the IPA's registers stall the bus when its clock is not really on).

### After the IPA's firmware: where it stops (19 Nov, 02:05)

The IPA's firmware being loaded changed the failure, and the steps say how far each run gets
(`modem_step=N` stops after step N; step 7 starts the IPA, 8 the queues, 9 the link, 10 QRTR, 11 NAS):

| run | IPA firmware | our IPA tables | stop after step | result |
|---|---|---|---|---|
| `logs/012034-run.log` | loaded | skipped (`modem_ipa_raw=1`) | 8 | finishes, the IPA is shut down again |
| `logs/014321-run.log` | loaded | skipped | 9 | finishes |
| this one | loaded | skipped | 10 | **the phone is gone, no log** |
| `logs/015441-run.log` | not loaded | skipped | 10 | finishes, but `THE MODEM DOES NOT ACKNOWLEDGE THE STOP after 5000.026 ms` (its entry 0x106) |
| this one | loaded | enabled | 10 | **the phone is gone, no log** |

So the IPA being started is what makes step 10 fatal, and it is fatal with and without our own IPA
table/hardware initialisation. In step 10 we ask the modem's IPA driver to initialise — `mpss: ipa: about to
ask the modem's IPA driver (node 0 port 28) to initialize with the IPA's memory layout (154 bytes, offset 0)`
— and with the IPA's firmware running that request takes the phone down within a few hundred milliseconds.
Without the firmware the same request leaves the modem alive but stuck (`0x106`, ignoring the stop request),
which is what a modem whose IPA cannot come up looks like from outside.

The next things to try, in order:

1. Do not send that request at all (`modem_ipa_skip_qmi=1`, to be added): if step 10 then completes with the
   IPA's firmware loaded, the request is the trigger and its 154-byte layout is wrong for this phone.
2. Program the IPA's hardware before the modem is started rather than after (the order in which Android does
   it: IPA hands its GSI/CE registers over, then the modem binds channels through QMI).
3. Compare the 154 bytes against what Android's IPA driver sends on this phone (`/sys/kernel/debug/ipa` is
   not available to us; its dmesg does print the IPA's memory layout at boot).

### The modem registers (19 Nov, 02:20)

Leaving the IPA out entirely -- no firmware for it, no INIT_DRIVER sent to it (`modem_ipa_fw=0
modem_ipa_skip_qmi=1`) -- a full run gets further than any run before (`logs/021801-run.log`):

    mpss: 11: about to ask DMS (node 0 port 70) for operating mode 0 (0 online, 1 low power): message 0x2e
    mpss: 11: mode 0: THE MODEM AGREES (result 0, error 0)
    mpss: 11: after 58047 ms: DMS there, the modem online; NAS there (node 0 port 59), asked 21 times,
             answered 22, 2 changes; REGISTERED WITH A NETWORK; signal -119 dBm (NR), 2 bars

That is the phone's own modem, taken out of reset by us, told to go online by us, and answering with a
registration and a signal reading (-119 dBm on NR, two bars).

It does not stay: twenty seconds later it gives up, and its last words say why --

    mpss: link: THE MODEM SAYS IT HAS GIVEN UP ("slave-kernel" = 0x107)
    mpss: 11: THE MODEM'S LAST WORDS (item 421, 256 bytes):
              "ipa_sio.c:2517:IPA Assert: ipa_ipfltr.init_done == TRUE failed: Init message from A7 not yet
               received, failing SIO config"

So the IPA is what keeps the modem alive: its filter tables are initialised by the application processor's
INIT_DRIVER, and without that message the modem's SIO configuration fails and it stops. Sending that message
while the IPA's firmware is running is what takes the whole phone down (the last three runs), and the IPA's
firmware starts at all only now that `fw/image/ipa_fws.*` is in the image.

What is left, then, is the IPA itself: its microcontroller's ready interrupt (`ipa3_uc_ready`, which Android
waits on through `ipa3_uc_init`), and the order Android keeps -- memory and hardware initialisation, then the
microcontroller, then INIT_DRIVER. Our `ipa_memory_init()` and `ipa_hardware_init()` run after the firmware is
already started; whether that order is what kills the phone is the next thing to settle.

### The order of the IPA's own initialisation was not it (19 Nov, 02:30)

`ipa_memory_init()` and `ipa_hardware_init()` now run before TrustZone is asked for the IPA's header, as
Android's driver has them, rather than after the microcontroller has started. With the IPA's firmware in the
image and INIT_DRIVER sent, step 10 still takes the phone down with no log, exactly as before.

So what is left is the IPA's microcontroller handshake itself -- Android waits on `ipa3_uc_ready` (its
`ipa3_uc_init` and the uC's interrupt) before it sends INIT_DRIVER, and we have no such interrupt wired.
Until that is ported, the configuration that works is the one without the IPA at all:

    modem_ipa_fw=0 modem_ipa_quiet=1 modem_ipa_skip_qmi=1 modem_buffer=0xd6a00000

which takes the modem online and registers it on a network, and loses it twenty seconds later to the assert
quoted above (`logs/021801-run.log`).

## The IPA's registers do not answer, before or after its firmware starts (19 Nov, 03:45)

Three runs settled this, each with the machine's own behaviour as the evidence:

* `modem_ipa_status_off=2` (no read at all) + the firmware started: the run gets through step 8 and returns
  (`logs/032121-run.log`, `step 8: done`, and `mpss: ipa: at the end: the SMMU has refused the IPA nothing`).
* the same run with the status read left in: **the machine hangs** (`xl: no answer`).
* a split gate (`modem_ipa_status_off=1`, which leaves out only the read taken *before* the firmware starts):
  the read after `SCM_PAS_AUTH_AND_RESET` hangs too (`logs/033537-run.log` is the last good one; the run after
  it wrote no log at all).

So the IPA's register window at `1e00000` (the address its own device tree gives it: Android's dmesg has
`ipa 1e00000.qcom,ipa:ipa_smmu_ap`) does not answer a read even with its microcontroller running. Writes do not
wait for an answer, which is why every "table written" line in earlier runs proved nothing: they were carried out
on a block nobody was serving.

That is the whole of the remaining cellular work's first step: **make the application processor's access to the
IPA's block work.** Android's driver does `clk_prepare_enable(ipa_clk)` before its first register read; ours votes
for the BCM `IP0` (`ipa_clock()`, `BCM_VOTE(on, 0x3fff)`) and the RSC command completes, but the block still does
not answer, so either that name is not the IPA's clock, or a clock's vote is not a 14-bit level (`RPMH_ARC_CLK_ON`
is one bit, not `0x3fff`). Until that is right, nothing that needs the IPA -- `INIT_DRIVER`, the GSI channels, the
microcontroller's mailbox -- can be done at all, and the modem will keep asserting with
`Failed to initialize GSI channel: CHID 1 IPA EPID 6 errval 5`.

## The IPA, from the phone's own device tree (19 Nov, 05:00)

`devices/mars/prebuilt/device-tree.dtb` holds the node, and it settles three things that were being guessed at
(`dtc -I dtb -O dts -o /tmp/mars.dts devices/mars/prebuilt/device-tree.dtb`):

    qcom,ipa@1e00000 {
        reg = <0x1e00000 0x84000  0x1e04000 0x23000>;
        reg-names = "ipa-base\0gsi-base";
        clock-names = "core_clk";
        clocks = <0x29 0x16>;          /* 0x29 = qcom,lahaina-rpmh-clk, clock 22 */
        qcom,ipa-hw-ver = <0x13>;      /* v4.11, as expected */
        ...

1. **The IPA's register window is 0x1e00000 for 0x84000 bytes**, not the 0x4000 that was mapped. The GSI is
   0x1e04000 for 0x23000. Every read past the first 16 KB was a read of an address nothing answers: on this SoC
   that stalls the bus instead of faulting, which is why "reads hang" came to be a rule. It was not a rule.
2. **The IPA's clock is an RPMh clock (rpmhcc index 22), not a GCC clock.** The command database knows a BCM
   called "IP0" at 0x5007c with the levels `40 0 8 7`, and a clock's vote carries one of those levels: a vote of
   0 asks for 0 kHz, which leaves the clock off. Two attempts were made and both hung the machine with no log
   (a vote of 300, which is not a level the database lists, and a vote of 40 with the window widened); the
   driver was put back to the committed state afterwards.
3. **The IPA's local memory is inside the IPA's own window**, at the offset the register at 0x54 gives
   (bits 31:16, in 8-byte units). There is no separate `0x1e40000` window to write to -- writes there are a data
   abort (pc `_wr`, lr `ipa_memory_init`), which is what the last several runs died of.

What is left, in order: map the IPA's window at its real size, vote IP0 with a level from its own table, then
read 0x54 and zero the local memory at that offset -- and only then the IPA's INIT_DRIVER can be answered.

## The IPA's window and its clock (19 Nov, 06:00)

Two things the device tree settles, and one that a run settled.

The window is 0x84000 bytes, not 0x4000:

    qcom,ipa@1e00000 { reg = <0x1e00000 0x84000  0x1e04000 0x23000>;
                       reg-names = "ipa-base\0gsi-base"; };

Every experiment that read past 0x4000 did not fault: it wedged the bus, which is why "reads hang, writes do not"
looked like a rule about the hardware. With the window mapped at its real size, `ipa_memory_init()` runs and the
panics that used to be at `pc _wr, lr _ipa_memory_init+0x80` are gone.

The clock does not need a vote of ours. `GSI_CFG` at 0x1e04000 reads back 0x205 with no vote at all, and the
firmware loads and starts (its three segments read back byte for byte). And a level on "IP0" -- which the command
database puts in the same slave as MC0, SH0, SN8 and ACV, the interconnect -- takes the machine down three times
out of three, with no log and no answer from the loader. `modem_ipa_clk_off=1` skips the vote; a full run then
returns (logs/055719-run.log, 221,680 bytes).

What is left is the order Android uses and we do not: the microcontroller is started first, and only once it is
running does the driver read the local-memory offset from register 0x54 and zero that memory. Our read of 0x54
comes back 0 -- the microcontroller has not written it yet -- so the offset is meaningless and the run stops at the
IPA's header. So: start the microcontroller (TrustZone's AUTH), then poll 0x54 for a non-zero offset, then zero the
local memory at that offset, then send INIT_DRIVER.

## The two orders, and why neither holds yet (19 Nov, 06:10)

Android does it in this order: start the IPA's microcontroller (TrustZone), then read the local-memory offset from
register 0x54, then zero that memory, then send INIT_DRIVER. We have now tried both halves of it:

* the memory first (the old order): the run returns, but 0x54 is still 0 -- the microcontroller has not written it
  -- so step 7 ends at the IPA's header and the modem never starts (logs/055719-run.log);
* the microcontroller first (`modem_ipa_after=1`): the run hangs, with no log and no answer from the loader.

So the missing piece is not the order but the handshake: something between "TrustZone has started the
microcontroller" and "the local memory may be written" is not done. Android decides `ipa3_uc_ready()` by reading the
microcontroller's command, response and event words in that memory; ours reads them at the wrong time, and one of
those reads is what takes the bus down.

Until that handshake exists, the configuration that works is the one without the IPA: `modem_ipa_fw=0
modem_ipa_skip_qmi=1 modem_buffer=0xd6a00000`. It brings the modem up, registers with a network
(`REGISTERED WITH A NETWORK; signal -119 dBm (NR), 2 bars`) and holds for about twenty seconds before the modem
asserts in its own IPA path (`ipa_sio.c:2517 IPA Assert: ipa_ipfltr.init_done == TRUE failed`).

## The uC's block: reached through a register, not by mapping its address (19 Nov, 06:15)

Both of our orders failed for the same reason, and Android's source says what it is. In
`drivers/platform/msm/ipa/ipa_v3/ipa_uc.c`:

    ipa3_uc_interface_init(): phys_addr = ipa_wrapper_base + ipa_reg_base_ofst +
                                          ipahal_get_reg_n_ofst(IPA_SRAM_DIRECT_ACCESS_n, 0);
                              ioremap(phys_addr, IPA_RAM_UC_SMEM_SIZE);
    send_uc_command():        shared->command = command; shared->command_param = param;
                              shared->response = 0; shared->response_param = 0;
                              write IPA_IRQ_UC.UC_INTR to tell the microcontroller.

The 128-byte block the microcontroller talks through is reached **through a register of the IPA**
(`IPAHAL_SRAM_DIRECT_ACCESS`) with an address/data pair -- not by mapping 0x1e50000 and reading it. Our mapping of
0x1e50000 and the reads at +0x00/+0x0c/+0x14/+0x1c are therefore reads of a window the IPA is not answering, which
is exactly the "reads hang the bus" behaviour that took every run down.

So the next step is not another order: it is the direct-access register pair. Read the uC's response word through
it, poll for `IPA_HW_2_CPU_RESPONSE_INIT_COMPLETED` (0x1) with a bounded wait, and only then read 0x54 and zero the
local memory.

## Two panics at the start of a function: the stack, not a register (19 Nov, 07:00)

Two runs in a row ended in `Kernel data abort` with the program counter exactly at the first instruction of a
function -- `_dsp_words` once, `_glink_put` (called from `_dsp_listen`) the next:

    panic(cpu 5 caller 0xfffffff007b1e970): Kernel data abort. at pc 0xfffffff0074e4bcc, lr 0xfffffff0074e4bb8
    panic(cpu 4 caller 0xfffffff007b1e470): Kernel data abort. at pc 0xfffffff0074e3a1c, lr 0xfffffff0074ef8c0

A fault in the prologue is a fault on the stack pointer, not on a register the function was given: both are the
`stp x29, x30, [sp, #-N]!` of the function that was entered. The modem's step thread carries `char line[400]`,
`char text[257]`, `answer[512]` and the rest of the driver's larger buffers on its own stack, and the chain
`steps_thread -> step 7 -> glink_put` is deep enough that the 16 KB kernel stack is the first suspect.

What is already fixed on the way: `smem_peek()` checked its range with 32-bit arithmetic, so an item offset near
4 GB wrapped, passed, and was read anyway; `dsp_words()` now also says what it found (`the modem's words: item 435
is not there`) instead of faulting there.

### The correction (19 Nov, 07:20)

Two more runs, one of them with the driver's larger buffers moved off the stack, ended at the same place: the program
counter inside `_glink_put`, with `_dsp_listen` as the caller, right after step 6 made the IPA's item and step 7
reported `the modem's words: item 435 is not there (at 0, 0 bytes)`. The line just before it says the link's
descriptor at `0x809df030` has every index at zero -- our queue read and written 0, the DSP's read and written 0 --
so `glink_put` is handed a channel that was never opened and computes an address from it.

So it is not the stack after all: it is that step 7 sends on a channel whose descriptor is empty. The step has to
check the descriptor before sending, or the send has to move to the step that opens the channel (step 9).

### Where it stands at 07:05: the same step, and the guard's line never printed

Four runs, all ending the same way: step 6 makes the IPA's item (497) and prints the link's descriptor
(`0x809df030`, every index zero), step 7 reports `the modem's words: item 435 is not there (at 0, 0 bytes)`, loads the
IPA's image, and then the kernel faults inside `_glink_put` with `_dsp_listen` as the caller.

Two things were added and neither moved it: `smem_peek()`'s range check is 64-bit now (a wrapped offset used to pass
it), and `glink_put()` checks that `glink.ours`/`glink.ours_size` are inside the shared memory before writing. The
guard's own line -- `glink: our queue is not where the descriptor says` -- never appeared, which says the fault is
not in the queue write but in a read that happens before it, most likely `smem_word(glink.descriptor + ...)` with a
descriptor that is not the one step 6 printed.

Next: print `glink.descriptor`, `glink.ours`, `glink.ours_size`, `glink.theirs` and `glink.up` immediately before the
send that step 7 makes, so the next run says which of them is the odd one out.

## The command line was being cut, and the shared memory was mapped at physical zero (19 Nov, 07:15)

`mpss: the shared memory is at 0xfffffffaa2d44000, 2097152 bytes for 0` -- the second number is the physical address,
and it was zero. The kernel's boot-arg buffer is 607 bytes and the loader takes about 130 of them; this run's line
ended `... soc_mpss_size=0x10000000 $soc`, with `soc_smem=0x80900000` inside `$soc` near the end, so the buffer was cut
in the middle of that argument and `PE_parse_boot_argn("soc_smem", ...)` read `0`.

Everything that lives in the shared memory then lived at physical zero instead: the SMP2P items (`item 435 is not
there`), the GLINK queues (`our queue read to 0 and written to 0`), the IPA's item 497, the crash reason. That is the
one thing that explains why the faults moved from `dsp_words` to `glink_put` to `ipa_hardware_init` from run to run.

Two things are in now: `soc_smem` of zero is refused (the built-in `0x80900000` is kept, with a line saying the line was
cut), and the same run is the first one in a long time whose SMP2P and GLINK blocks are the real ones. The scripts must
also keep the line short enough -- `soc_smem` belongs near the front, not at the end.

## IP0 is a BCM with four levels, and it was being voted as if it were a rail (19 Nov, 07:40)

The command database's own dump (one run of `modem_dbdump=1`) gives the missing input:

    mpss: db: IPA? IP0 at 0x5007c, 8 bytes of levels: 40 0 8 7

`0x5007c` is the command address and the eight bytes are four 16-bit levels: 40, 0, 8 and 7. A BCM is not voted by
writing a frequency into the rail's command word: it is voted by sending the *index* of the level wanted, in the
BCM form of the TCS message, and the level list above is what those indexes point at. The vote that took the phone
down three times in a row (`BCM_VOTE(on, 0)` with a level of 300, then 40, then a moved commit bit) was the rail form
of that message, which is why the bus hung rather than the clock coming on.

So the next run votes index 0 (the level the modem asks for, 40) in the BCM form, and the check is the same one that
has always answered: does `GSI_CFG` still read `0x205`, and does `ipa: hardware 1` print without the bus going away.

## The vote is not what stops the registers (19 Nov, 07:45)

Three runs after the shared memory was fixed:

* `modem_ipa_clk_off=1` (no vote at all): the write to `ipa_regs.base + IPA_QSB_MAX_WRITES` in
  `ipa_hardware_init()` is a kernel data abort, immediately after `ipa: hardware 1`.
* The clock voted the Linux way (`BCM_TCS_CMD(commit=1, enable=1, vote=0)` for `IP0`, whose command database entry
  is `0x5007c` and whose level list holds one level, 40): the same data abort at the same write.
* `IP0` voted `0x3fff` (what the buses on the IPA's path are voted for "on"): the whole machine hangs instead, with no
  log at all -- so `0x3fff` is not a value `IP0` accepts.

So the clock vote is not the gate on those writes. The candidates that are left, in the order worth trying:

1. the register offsets. `IPA_QSB_MAX_WRITES` and the rest were written from memory of another version's `ipa_reg.h`;
   v4.11's offsets have to be checked one by one, and a write to an offset that does not exist on this revision is an
   external abort, which is what a data abort on a mapped device register looks like;
2. the IPA's own power state ("IPA_PS"), which in Android's driver is entered through `ipa3_uc_interface_init()` --
   the direct-access pair at `0x4000 + 4n` -- and not by writing the register space at all.

## The IPA's block was never mapped (19 Nov, 07:50)

The panic in `ipa_hardware_init()` carried its address in `x0`: `0x0000000001e00074`. That is a physical address --
our own boot-arg override had been writing the physical value straight into the block's mapped base:

    ipa_regs.base = ipa_regs_base;      /* 0x1e00000 */

so `need()` saw a base that was already set and never mapped the window, and every register access went to physical
`0x1e00074` with the MMU on. That is the data abort, and it is why the offsets, the vote and the order never changed
anything.

The override now goes into `phys` and leaves `base` at zero, so the window is mapped like every other block. With that
one line the failure changes shape: the run no longer aborts, it **hangs** -- the write reaches the IPA and the block
never answers, which is what an AXI access to an unclocked or unpowered IPA looks like. So the next question is the
IPA's clock/power, and now the experiment is honest: a write either lands or the bus stops.

### What the IPA's register block actually does (19 Nov, evening)

Three things are now measured rather than assumed:

* The window is mapped and it is the right window: `0x1e00000 + 0x84000 maps to 0xfffffff8...`, and the
  device tree of this phone says exactly that size (`reg = <0x1e00000 0x84000 0x1e04000 0x23000>`).
* A **write** to `COMP_CFG` (0x1e0003c) raises a data abort within microseconds.
* A **read** of the same block does not abort: it never completes, and the bus hangs (the loader cannot be
  reached either, because it lives in the same DRAM).

With the IPA clock voted (`IP0`, the BCM that `DEFINE_CLK_RPMH_BCM(sm8350, ipa, "IP0")` in Linux names after
the IPA) the abort turns into a hang: `vote 0` -> abort, `vote 1` -> hang, `vote 40` (the level the command
database itself lists) -> hang, `vote 0x3fff` -> hang. So the vote reaches the hardware (RPMh answers
`0x10101`), and the block behaves differently with the clock on -- but it still does not answer the way a
register file should.

Two candidates remain, and they are cheap to tell apart:

1. **The block is not out of reset.** On this platform the IPA's own reset is released by TrustZone when the
   `ipa_fws` subsystem is authenticated. We load that image ourselves (`image 15`, three segments, and GSI
   answers `0x205`), so this is only half a candidate -- but `GSI_CFG` is the *gsi* window (0x1e04000), and the
   part that aborts is the *ipa-base* window (0x1e00000). The two overlap in the device tree, which means the
   AP's view of the first 0x84000 bytes is not a plain register file.
2. **The AP is not in the IPA's XPU.** Android's IPA driver runs after `ipa_fws` has been authenticated *and*
   after the IPA's SMMU contexts have been programmed; the XPU that guards the IPA's registers is configured by
   that path. Our SMMU programming for the IPA's streams does not take (`THE SMMU DID NOT TAKE WHAT WAS
   WRITTEN: streams 0x480 and 0x482 are not both going through context 7`), and our device tree has no
   `iommus` on the `ipa@1e00000` node, so 0x480/0x482 are the driver's guess while the platform's own
   `sm8350.dtsi` uses 0x5c0/0x5c2.

What is left is therefore one experiment with two outcomes: program the IPA's SMMU contexts with the streams
the platform really uses (0x5c0/0x5c2, which is what `soc_ipa_stream` already accepts) and confirm the SMMU
takes them; then read `0x1e00000` once. If that read returns, the block was never closed to us and the rest is
the usual bring-up. If it hangs again, the IPA is not meant to be driven from the AP on this phone without the
vendor's XPU setup, and the honest answer for the modem is the one we already have: it registers, and then its
own IPA assert stops it about twenty seconds later.

That experiment was run on the evening of 19 November (`logs/183611-run.log`). With `soc_ipa_stream=0x5c0`
and `soc_ipa_stream_uc=0x5c2` the SMMU takes the IPA's streams **the first time** -- the refusal we had been
reading all week ("THE SMMU DID NOT TAKE WHAT WAS WRITTEN") was our own wrong pair of stream ids, and the
default in the driver is now those two.

The write to `QSB_MAX_WRITES` still raises a data abort in the same place (`pc 0xfffffff0074e3d98`), so the
SMMU is not what closes the register block either. That leaves the two candidates above, and they are the
kind that needs the vendor's own configuration path rather than another guess from us.

### The register block does not answer the AP at all (19 Nov, 19:10)

Two more probes, both with the clock voted and the SMMU taking the platform's own streams:

* A **read** of `0x1e00000 + 0` (the base the device tree names) never completes: the run returns
  `xl: no answer -- the kernel hung` and leaves no log at all.  Writes to `+0x3c` had been aborting; a read
  simply hangs, which is what an undecoded or powered-down slave does.
* The IPA's registers may instead sit at `+0x40000` inside that window -- mainline's `ipa-reg` is
  `0x1e40000 + 0x8000`, and the phone's device tree lumps `ipa-reg`, `gsi` (`+0x4000`) and `ipa-shared`
  (`+0x50000`) into one `0x84000` range.  Writing there (`modem_ipa_regs=0x1e40000`) hangs the bus as well.

So the AP's path to the IPA's register file is closed on this phone: `gsi` answers (`GSI_CFG` reads 0x205
because the IPA's own firmware is running), and everything the modem needs from the IPA it gets from the
microcontroller, but the AP cannot program the block itself.  Program it from `gsi` alone is not a thing: the
GSI registers only configure channels, and the modem's first requirement -- `ipa_ipfltr.init_done`, the
"InIT message from A7" it names in its last words -- is set by the IPA's own filter code in that block.

What this means for the modem: the state we already had is the ceiling without the vendor's IPA bring-up.
The modem agrees, comes online, registers with a network (`REGISTERED WITH A NETWORK; signal -119 dBm (NR)`),
and about twenty seconds later its own IPA client asserts because the host never told it the filter is up.

## 2026-11-20: the IPA's firmware address is another machine's, and the ACV vote takes the phone down

Two things measured today, both with the modem ladder (step 7):

1. `ipa_fw_memory` (devices/modem/hakios.mpss.c:2385) defaulted to `0x8b710000`, and the comment
   beside it quotes another machine's dmesg (`yupik_ipa_fws: loading from 0x8b710000`). This
   phone's own device tree has `qcom,ipa_fws` with `memory-region = <&pil_ipa_gsi_region>`,
   `reg = <0x8e710000 0xa000>`, and Android's own log says `ipa_fws: loading from 0x8e710000 to
   0x8e717000`, then `ipa_fws: Brought out of reset`, `IPA FW loaded successfully`, `IPA driver is
   now in ready state`. So the IPA's microcontroller firmware has never been loaded where
   TrustZone expects it on mars.

   The obvious correction, `modem_ipa_fw_at=0x8e710000`, does not work either: the ladder reaches
   `step 7: turn the IPA's clock on (RPMh), load the IPA's firmware (image 15) into its memory and
   have TrustZone start it` and the machine then goes silent (the live log stops on that line and
   the phone comes back after the watchdog). `0x8e710000` lies outside the window the loader gives
   this kernel (`0xf4000000` plus 6 GB), so that stretch of DDR is not ours to write; a write into
   it is probably the hypervisor's to refuse. The address has to satisfy both sides: TrustZone
   accepts it, and the memory is ours. A block inside our own window (say `0xfa000000`) is the next
   thing to try, and `SCM_PAS_MEM_SETUP` is what tells TrustZone the address, so it may accept any
   DDR that we own.

2. `ipa_clock()` votes four interconnect BCMs (SN8, SH0, MC0, ACV) at a hardcoded "maximum" level
   `0x3fff`. cmd_db reports `ACV ... levels: 1`, i.e. one valid level, and the vote never came
   back: the log stops at `mpss: 7: about to ask RPMh, through TCS 0, for ACV (0x500a0) =
   0xa0003fff`, nothing more is printed and the phone is reset by the watchdog. SN8, SH0 and MC0
   all answered the same vote with `RPMh HAS DONE IT ... status 0x10101`. ACV is now left out of
   the vote list, with the reason in the code.

3. (A third, smaller thing, for the record: four runs died silently at the start of step 2 because
   `userland/root.apfs` had been replaced by the `add_fw_alt.sh` repack -- 18,493,440 bytes against
   the real image's 19,783,680, with the modem firmware truncated. Restoring `/tmp/root.apfs-full`
   made step 2 pass at once: `27 segments, 85097810 bytes of files`, the four file systems, the
   service registry.)

## 2026-11-28: GSI command completion race, and a stopped loader checkpoint

The live Android driver and mainline both wait for the GSI command-completion interrupt after
writing `EV_CH_CMD` or `CH_CMD`. HakiOS only polled the ring/channel state and immediately issued
the next command. That is a concrete ordering difference: `logs/225053-run.log` shows event ring 0
reaching `ALLOCATED`, followed by channel 5 failing with `GSI status 0x1, error log 0x3003000`
(`GSI_OUT_OF_RESOURCES`, type `GSI_ERR_TYPE_EVT`, EE 0, index 0).

`gsi_command()` now clears the completion source before the command and waits for both the
requested state and the command-completion source bit before clearing it. The kernel builds. A
single RAM-boot checkpoint was attempted with the stable `modem-mcfg.apfs` control-plane image,
but the loader did not enumerate (`xl: loader did not come up on USB (state: fastboot)`). No
further real-device attempt was made, and `fastboot reboot` returned `OKAY` without leaving
fastboot, so the checkpoint remains unverified.

The loader failure was an invocation error: `xl` defaulted to `DEVICE=redwood` because
`DEVICE=mars` was not exported. The recovery attempt also left `boot-recovery` in the misc
bootloader command area; after explicitly clearing only its first 128 bytes (with user approval),
a normal `adb reboot` booted Android from flash successfully. The full `boot_a` partition was
verified byte-for-byte against `out/boot_a.stock.img`; no boot, system, vendor, or user-data
partition was modified.

Waiting for the command-completion source register was tried with the correct `DEVICE=mars`, but
it hung the kernel before producing a log and was reverted. A 16-ring state scan and an
`modem_ipa_only` checkpoint also hung; both were removed. The known state-polling path is restored.

A rooted Android kprobe trace then measured the actual vendor mapping:

| IPA client | client ID | GSI channel | event ring | direction |
| --- | ---: | ---: | ---: | --- |
| `IPA_CLIENT_APPS_WAN_PROD` | 34 | 2 | 0 | to IPA |
| `IPA_CLIENT_APPS_WAN_LOW_LAT_PROD` | 104 | 1 | 3 | to IPA |
| `IPA_CLIENT_APPS_WAN_COAL_CONS` | 95 | 11 | 4 | from IPA |
| `IPA_CLIENT_APPS_WAN_CONS` | 35 | 12 | 4 | from IPA |
| `IPA_CLIENT_APPS_WAN_LOW_LAT_CONS` | 105 | 9 | 5 | from IPA |

HakiOS had used the generic mainline WAN channels 2/7. On mars the normal WAN GSI pair is channel
2/ring 0 and channel 12/ring 4. The numbers 34 and 35 are IPA client IDs, not hardware endpoint
register indices; using them as endpoints would program outside the endpoint register bank and is
a likely cause of the subsequent hang. A second probe captured the hardware mapping: producer
endpoint 2 and consumer endpoint 12. Both fit in the original 0x1000-byte IPA register window, so
that mapping size is unchanged. The WAN channels are initialised first; command 5 and LAN 14 keep
their mainline IDs. The temporary Android probe script was removed and the original Wi-Fi tracer
restored.
A subsequent `DEVICE=mars` checkpoint with this mapping still hung before producing a usable log,
so the data path remains unverified.

Using `bootcpu=7`, `XL_FOLLOW=1`, and the `modem_ipa_channels`, `modem_ipa_no_endpoint`, and
`modem_ipa_stop_after_channels` checkpoints, the WAN channels, all four GSI channels, all four
endpoint register blocks, channel start, and RX buffer posting were each verified independently.
The remaining isolated stage is `tables_setup()`; a checkpoint with `modem_ipa_no_attach=1` is
running to test it without entering the modem data session.

The uC response read at `0x1e50000 + 0x0c` returned random data. A live Android kprobe has now
settled the address question: the device tree and `ipahal_ctx->hw_type` both contain `0x13`
(IPA v4.9), and a probe at `ipahal_read_reg_n+0x88` read runtime table version 19, register index
63, as offset `0x10000`. With wrapper `0x1e00000` and `ipahal_get_reg_base() = 0x40000`, the
128-byte uC shared block is therefore `0x1e50000`. The earlier `0x1e47000` conclusion came from
reading the not-yet-inherited static version-10 entry (`0x7000`); that checkpoint hung and was
reverted. A second checkpoint using the DT firmware region `0x8e710000` and Android's real order
(`modem_ipa_after=1`: PIL start before SRAM/hardware initialization) also returned a random uC
response, so neither the mapping nor the pre/post initialization order explains the missing
`INIT_COMPLETED`.

## 2026-11-28: deferred QMI completion and the GSI scratch-register correction

The modem starts the IPA uC only after it accepts the AP's `INIT_DRIVER`. At that point the
modem's IPA QMI indication `0x35` arrives and the uC response at `0x1e5000c` becomes `1`.
HakiOS now waits for that indication before initializing the deferred AP tables, and sends
`INIT_COMPLETE` (`0x22`) only after those tables are installed. This replaces the earlier
incorrect order, which sent `INIT_COMPLETE` immediately after `INIT_DRIVER`.

With the order corrected, all four AP GSI channels and endpoints start, but the first immediate
command still times out with an empty event ring and a zero GSI error log. The vendor binary
shows that route/filter/header table initialization uses `ipa3_send_cmd()` and the GSI immediate
command endpoint; the SRAM mailbox in `ipa3_uc_send_cmd()` is used for other uC control commands,
so replacing the table command path with that mailbox would be wrong.

The actual discrepancy is in the GPI channel scratch registers. Mainline's
`struct gsi_channel_scratch_gpi` places `max_outstanding_tre` at byte 10 and
`outstanding_threshold` at byte 14. HakiOS wrote them at byte 0 and byte 4, leaving both effective
fields zero. The corrected writes are:

```c
gsi_wr(CH_SCRATCH(c, 0), 0);
gsi_wr(CH_SCRATCH(c, 1), 0);
gsi_wr(CH_SCRATCH(c, 2), (ch->tlv * ELEMENT_SIZE) << 16);
gsi_wr(CH_SCRATCH(c, 3), ((2 * ELEMENT_SIZE) << 16) |
    (gsi_rd(CH_SCRATCH(c, 3)) & 0xffff));
```

This explains why channel allocation/start succeeded but the sequencer never fetched the
immediate-command TRE after its doorbell.

A second discrepancy was the command channel number. Mainline's generic v4.11 table uses
channel 5, but the vendor `ipa3_ep_mapping` table on mars selects table index 15 for IPA v4.9.
Its `IPA_CLIENT_APPS_CMD_PROD` entry is endpoint 7, GSI channel 6, TLV 20, AOS 24. The
hardware-type jump table in `ipa3_get_hw_type_index()` maps `IPA_HW_v4_9` (19) to endpoint-table
index 15; the client ID is 36 in `include/uapi/linux/msm_ipa.h`. HakiOS now uses channel 6;
channel 5 was allocating and starting successfully but was not the vendor's AP command channel.

The vendor pipe-setup jump table also selects event ring 0 for `APPS_CMD_PROD`. This is the
common PROD ring already used by the WAN producer, not a private command ring. HakiOS now
shares the WAN producer's event ring 0 with the command channel instead of allocating ring 1.
The event consumer index is shared as well, so a command completion cannot be mistaken for a
WAN producer completion (or processed twice) when traffic starts.

The command TRE no longer sets `TRE_BEI`: this driver polls completions and does not need the
"no interrupt" flag, and the vendor firmware may treat it as suppressing completion reporting.

The kernel builds. The isolated checkpoint with channel 6, shared ring 0, and no `TRE_BEI`
still timed out (`logs/115845-run.log`): channel state `STARTED`, event WP at its base, zero GSI
error, TRE flags `0x30200`, and no local route-table update.

A static decode of `gsi_program_chan_ctx()` and `ipa_gsi_setup_transfer_ring()` then gave the
exact vendor command-channel QOS: WRR weight 15, prefetch mode 1 (`GSI_ESCAPE_BUF_ONLY`),
empty-level threshold 0, and `DB_IN_BYTES` set, i.e. `0x0100040f`. HakiOS had prefetch mode 0 for
the command channel (`0x0100000f`). The same vendor path leaves all four GPI scratch words at
zero; HakiOS now matches both values instead of using mainline's nonzero scratch programming.
The vendor-matched checkpoint still timed out (`logs/130429-run.log`): channel `STARTED`, event
WP at its base, zero GSI error, and no route-table update.

Mainline's v4.9 table omits `ENDP_INIT_CONN_TRACK_n`, but the vendor binary's
`ipa3_cfg_ep()` explicitly calls `ipa3_cfg_conn_track()` for the AP command endpoint and writes
the configured bypass value zero at `0x850 + 0x70 * ep`. The earlier removal was therefore
incorrect for this firmware; the zero write is restored. A checkpoint after that removal could
not run because `xl` failed to upload the new kernel, so it did not establish that the register
was unnecessary. Android was restored by RAM-booting `boot_a.img`; no partition was flashed.

The official `ipa3_cfg_ep()` source confirms `ipa3_cfg_ep_metadata_mask()` is called only for
CONS/RX endpoints, not the command TX endpoint. HakiOS therefore keeps its original RX-only
metadata-mask write; the brief TX write experiment was incorrect and has been reverted.

To separate GSI transport failure from immediate-command rejection, `modem_ipa_cmd_probe=1`
now sends one ordinary `TRE_TYPE_XFER` on the command channel before any table command. A
normal-transfer completion would prove the ring, doorbell, and event path work; another timeout
would localize the fault to GSI channel/event setup itself. The command-channel XFER timed out
(`logs/145938-run.log`), so the probe now sends the same ordinary transfer on the measured WAN
producer channel 2. This distinguishes a command-channel-specific fault from a common GSI/event
ring fault. One attempt found the uC already ready before the modem and initialized too early;
`modem_ipa_after=1` now forces deferral even in that case, so the probe consistently runs after
the modem's `0x35` indication. The next attempt was blocked by a modem-side GSI initialization
failure before the probe ran. The probe now executes immediately after AP channel start, and
`modem_ipa_pre_data=1 modem_ipa_gsi_cleanup=1` runs it before the modem starts, removing QMI/uC
timing from the experiment. The first pre-modem attempt found channel 2 still `STARTED` because
the optional cleanup issued RESET/DEALLOC without STOP. Cleanup now stops each channel first
and avoids deallocating the shared command/WAN event ring twice. Channel 2 nevertheless remained
`STARTED`, so the probe was moved back to command channel 6 and `modem_ipa_command_ring=3` now
gives it a private event ring. Completion on ring 3 would implicate the shared ring 0; another
timeout would implicate command channel 6 itself. Channel 6 also timed out on private ring 3
(`logs/153434-run.log`), so `modem_ipa_command_channel=5` now repeats the same XFER on the
mainline channel number. The modem failed its own GSI initialization before the AP probe could
run (`logs/154122-run.log`), so channel 5 remains untested. Further real-device retries were
stopped and Android was restored.

A standalone `modem_ipa_probe_only=1` mode now allocates and starts only the selected command
channel/ring, without WAN/LAN channels or modem interaction. This removes both the persistent
channel-2 state and modem timing from the XFER experiment. The first standalone run
(`logs/161323-run.log.live`) stopped responding during IPA pre-initialization before any probe
result was printed. It was terminated and Android was restored; no further real-device retry
was made.

## External reference cross-check (2026-11-28)

The official Android `kernel/msm` GSI implementation is public at commit
`3de6a5850be7e08e926a412b74ef65d34a5f32af`. Its `gsi_program_chan_ctx()`,
`gsi_prime_evt_ring()`, `gsi_ring_chan_doorbell()`, and `gsi_start_channel()` confirm the
ordering HakiOS now uses: program context and QOS, prime the event ring at its last entry,
write doorbell MSB before LSB, then submit transfers. The vendor source also clears the
per-event IEOB status during allocation; HakiOS should clear stale CH/EV/IEOB/global status
before reusing GSI contexts.

This rules out a basic doorbell-order or event-ring-layout mistake. The official IPA core calls
`gsi_configure_regs()` before loading the firmware; it programs the GSI peripheral base,
backpressure matrix, and IEP table. HakiOS had omitted that entire step. `ipa_gsi_configure()` now contains those vendor values,
but the first direct write attempt stopped the kernel before IPA logging. Disassembly of the
phone's newer `ipa3_pre_init()` shows the call is gated to `IPA_HW_v3_0` or a specific platform
mode, so the older source does not establish that v4.9 should execute it. The function is
therefore opt-in only (`modem_ipa_gsi_regs=1`) and disabled by default.

References:

- Android kernel/msm commit: `https://android.googlesource.com/kernel/msm/+/3de6a5850be7e08e926a412b74ef65d34a5f32af`
- Android GSI source: `https://android.googlesource.com/kernel/msm/+/3de6a5850be7e08e926a412b74ef65d34a5f32af/drivers/platform/msm/gsi/gsi.c`
- Mainline GSI: `https://codebrowser.dev/linux/linux/drivers/net/ipa/gsi.c.html`
- Mainline IPA endpoint: `https://codebrowser.dev/linux/linux/drivers/net/ipa/ipa_endpoint.c.html`

The vendor `gsi_ring_ch_ring_db()` and event-ring doorbell helpers program a 64-bit doorbell,
writing the high word before the low word. HakiOS wrote only the low word. For rings above 4 GB
that leaves the hardware's doorbell address with a stale high half. Channel and event doorbells
now write both words. The checkpoint still timed out (`logs/131929-run.log`): channel `STARTED`,
event WP at its base, zero GSI error, and no route-table update. The high-word fix is retained for
correctness, but it is not sufficient to make the vendor uC consume the immediate-command TRE.
Further real-device retries were stopped.

The loader memory map shows usable DDR beginning at `0x80600000`, and the IPA SMMU context
maps `0x80000000..0x280000000`. Several runs nevertheless allocated command rings and payloads
at `0x554a8000`, `0x1a7b0000`, or similar addresses below that window. `dma_page()` now rejects
and retries any allocation whose `kvtophys()` result is outside `0x80000000..0x280000000`, so
the hardware can only receive buffers covered by the SMMU mapping. A new single-command
checkpoint is running with this address-window correction. With the full corrected window, the
run allocated its tables at `0xf694c000` and TRE ring at `0xf6a84000`, both inside the SMMU map,
but the command still timed out with an empty event ring (`logs/141520-run.log`). The window fix
is retained, but it is not the remaining cause. A rooted Android register-capture attempt via
the `readtracefs` SELinux domain could read `kprobe_events`, but installing a temporary Magisk
service probe was denied by Android storage/SELinux policy; no probe or service script remains.

Loader recovery also showed that `xl` must be invoked with `DEVICE=mars`; otherwise it builds a
redwood loader image and fastboot returns `OKAY` without enumerating the mars loader. Rebuilding
the loader restored entry. The mars RMTFS assignment must include `modem_no_nav=1`: without it,
TrustZone rejects the nonexistent NAV VMID with answer `0x56`, the modem gets no EFS buffer, and it
never reaches IPA QMI initialization.

## SM8350 IPA v4.9 source cross-check (2026-11-28)

The HakiOS ports registry led to the public redwood/garnet sources and then to LineageOS's exact
SM8350 tree. The registry's status labels are not proof by themselves (the garnet repository still
marks cellular missing), but the LineageOS `ipa_utils.c`, `ipa_dp.c`, `ipa.c`, and
`ipa_qmi_service.c` expose several concrete v4.11/v4.9 mismatches in HakiOS:

- AP LAN RX is GSI channel 7 / endpoint 11, not channel 14 / endpoint 9. The command endpoint's
  DMA destination and the default route must both use endpoint 11.
- DDR QMB limits are 8 writes and 16 reads of 120 beats, not 12/13.
- v4.9 uses three source groups and four destination groups. The old code programmed only the
  v4.11 group-0 limits and put DRB-IP in group 2; on v4.9 DRB-IP is group 3, while groups 1 and 2
  are DMA and uC RX. All min/max pairs are now programmed from the vendor table.
- WAN TX uses smart prefetch (mode 2, threshold 8); command and RX channels use escape-only
  prefetch (mode 1, threshold 0). Non-command WRR weight is 1.
- The v4.9 local-memory map ends at `0x4850`, not `0x3000`. Modem memory is at `0x2fe8`, quota
  statistics at `0x2510`, drop statistics at `0x2fc0`, and modem processing contexts are `0xb20`
  bytes at `0xad0`. QMI `INIT_DRIVER` now sends those values and uses APPS_WAN_CONS (endpoint 12)
  for control messages instead of the v4.11 endpoint 16.
- SRAM canaries and the SRAM mapping now follow the v4.9 map. The mapping is `0x5000` bytes so
  the uC event ring and PDN configuration regions are reachable.

These are source-confirmed configuration errors, not another blind register experiment. They
provide a coherent explanation for GSI channels reaching `STARTED` while packet processing and
immediate-command completion stall: the old resource-group setup leaves required v4.9 groups
unavailable, and the command DMA path points at the wrong LAN consumer.

Reference:
`https://github.com/LineageOS/android_kernel_xiaomi_sm8350/tree/lineage-24.0/techpack/dataipa/drivers/platform/msm/ipa`

The kernel is rebuilt with these corrections. No real-device checkpoint has been run yet; the
next run should first capture the v4.9 QSB/resource-group values, then perform one bounded
command/XFER probe, and stop immediately on a hang or USB loss.

### Checkpoint results

The first bounded run (`logs/191732-run.log.live*`) reached the modem's `INIT_DRIVER` acceptance.
The complete loader log shows the v4.9 hardware message (`QSB 8/7864336`, route register offset
`0x48`) and, after the modem's `0x35` indication, the first IPv4 route-table immediate command
completed. `modem_ipa_table_limit=1` then stopped deliberately; the local route words contained
the table's physical address. This is the first positive evidence that the v4.9 resource-group
and LAN-endpoint corrections allow GSI immediate-command completion.

The second run removed the one-command limit. The loader log reports that deferred IPA
initialization completed and `INIT_COMPLETE` (`0x22`) was sent. The modem then accepted its
configuration request but asserted in `ipa_dl_prod.c:3204` with
`pullup_len == stts_hdr_len` and gave up (`slave-kernel = 0x107`). HakiOS had disabled status on
all endpoints; the v4.9 vendor path enables status on LAN/WAN consumers and enables suppressed
exception status on APPS_WAN_PROD, targeting Q6_WAN_CONS endpoint 16. Endpoint status is now
programmed to match that source. The retest still reached `INIT_COMPLETE`, DPM Open Port, WDA Set
Data Format, WDS bind and IPv4 selection, then produced the same `pullup_len == stts_hdr_len`
assert when the data session started. Status enable/suppress alone is therefore not the fix.
Real-device retries are stopped.

A further offline comparison with `rmnet_ipa.c` found that WAN TX QMAP extended-header fields
were incomplete: the vendor config sets pad-valid, pad length 1, payload-length-includes-padding,
and 4-byte alignment. Those fields are now programmed. The kernel builds, but this correction
has not been tested on hardware. The next investigation must focus on the modem downlink
status-header/pull-up path and the missing default WAN route/header installation, not repeat
the already-proven GSI table initialization.

The exact v4.9 memory map also exposed a table-size bug: both hashed and non-hashed filter
tables are `0x78` bytes (15 entries), while HakiOS initialized only `0x20` bytes (the bitmap
plus three pointers). The modem's subsequent rule writes could therefore run into the next
region. Filter initialization now covers all 15 entries. IPA host QMI requests are also dumped
with their raw TLVs so the next checkpoint can inspect the `0x27` configuration and `0x23`
filter-rule payload instead of only logging a success response.

The final bounded run confirmed all five table commands and `THE DATA PATH IS UP`, then DPM,
WDA, WDS bind and IPv4 selection succeeded. The same `pullup_len == stts_hdr_len` assert still
occurred when WDS started the session, so the filter-table size correction was necessary but
not sufficient. The captured `0x27` request contains TLVs `0x10=3`, `0x15=6`, `0x16=0x96`,
`0x17=0x36ee8`, `0x18=7`, `0x19=0`, `0x1a=0x30`, and `0x1b=0x40`; these match the MHI-style
configuration request handled by `ipa_mhi_handle_ipa_config_req()` in the vendor tree. The
`0x23` request contains 27 uplink filter rules, which HakiOS still acknowledges without
installing. Real-device retries are stopped. Resetting the loader made USB disappear, so a
physical power cycle is required before any further run.

A no-data-session diagnostic (`modem_data_off=1 modem_ipa_table_dump=1`) then captured the
local IPA tables after the modem installed its rules. The modem populated IPv4/IPv6 route
indices 3 and 6 with local rule addresses and wrote the endpoint-2 uplink filter pointer, but
the endpoint-5 downlink filter pointer still aimed at the zero rule. That sends a filter miss
to route index 0 rather than the AP default WAN route and is consistent with the exception
path in `ipa_dl_prod_status_excep_proc()`.

The four tables now have separate DDR images (non-hashed filter `0x08`, non-hashed route
`0x80`, hashed filter `0x100`, hashed route `0x180`). A default endpoint-5 filter rule passes
to AP route table 8, whose default rule targets WAN consumer endpoint 12 with a raw QMAP
header. This correction builds but has not been tested because the loader reset made USB
disappear again.

The next run installed the default filter in both hashed and non-hashed tables and still hit
the same assert. Removing the hashed copy also did not change it. A table dump then confirmed
the non-hashed endpoint-5 pointer and route-8 pointer were present. The rule body was moved to
a 128-byte-aligned address as required by `IPA3_0_HW_TBL_SYSADDR_ALIGNMENT`; that run did not
print the old assert but the watchdog reset the kernel before WDS started. Because this path
is not yet understood, default WAN route/filter installation is now opt-in through
`modem_ipa_default_routes=1` and disabled by default. The safe baseline retains the verified
v4.9 hardware, table, status, context-DMA, and full filter-table corrections.

The vendor `hdr_tbl_lcl=false` path was then matched by adding `HDR_INIT_SYSTEM` (opcode
`0x0a`) with the DDR header-table address; the command completes. A TX-only status variant
(WAN TX exception status enabled, LAN/WAN RX status disabled) still produces the same
`pullup_len == stts_hdr_len` assert. This rules out the local/system header-table choice and
RX status enable as the sole cause. Further real-device retries are stopped; the next step is
binary/source analysis of `ipa_dl_prod_status_excep_proc()` in the modem image.

## 2026-11-29: QMAP, UL-rule and downlink-header corrections

The data path was exercised with controlled kernel-generated probes so configd/en1 DHCP was no
longer on the critical path. `modem_cell_probe=1` now sends one UDP DNS query to the carrier DNS
server; it does not use credentials. `modem_ipa_data_trace=1` records the QMAP transmit.

Confirmed corrections:

* Uplink QMAP padding and length now match vendor rmnet: `pad = (4 - length%4)%4`, the QMAP
  length includes that pad, and the TRE length includes header, payload and pad.
* `ipa_memory_init()` no longer zeroes the whole local SRAM. Vendor `_ipa_init_sram_v3()` writes
  canaries only; AP tables/headers/contexts are initialized by immediate commands. The modem-owned
  area is preserved.
* The missing vendor `ipa3_init_q6_smem()` step was added: `DMA_SHARED_MEM` clears the modem region
  `0x2fe8..0x37e8` from a zero DDR page.
* The system header table now has a real QMAP mux-1 header (`00 01 00 00`) at a separate aligned
  DDR address. The default WAN route references this header instead of an all-zero header page.
* QMI filter-rule action encoding on this modem uses `0` for routing. Its IP-family encoding is
  `0=IPv4`, `1=IPv6` (the public sunfish header has different values). The 27 rules are therefore
  16 IPv4 and 11 IPv6 rules.
* `modem_ipa_install_ul=1` translates the QMI equations with the vendor IPAHAL v4.9 algorithm,
  installs each family in a contiguous DDR rule page with a 256-byte zero prefetch tail, and points
  endpoint 2's plain filter slots at those tables. A zero-length equation body is valid; after
  fixing that check, all 27 rules install (16 IPv4, 11 IPv6).
* `FILTER_INSTALLED_NOTIF (0x24)` is sent after installation. Its mandatory empty TLV `0x03` is
  present; the modem now answers `result=0,error=0`.
* `modem_ipa_rp_ddr=1` programs the event-ring RP update word required by the mars device tree.
* WDS `GET_PACKET_STATISTICS (0x24)` was added as a diagnostic. It reports modem TX/RX packet and
  byte counters, which distinguishes “modem never saw the packet” from “AP never received it”.
* The ineffective full-GSI cleanup, global default-pipe override, endpoint-enable write and forced
  `IP_PACKET_INIT` loopback experiments were removed. The last one caused an SMMU fault and a modem
  IRQ assert; it is not a valid workaround.

Observed results:

* ICMP to the carrier gateway reproducibly triggers
  `ipa_util.c:2194: read_ptr >= circ_buf_ptr->mem_start_ptr` in the modem. UDP DNS does not trigger
  that assert.
* WDS statistics prove the UDP path in both directions at the modem:
  `TX 1 packets/57 bytes, RX 1 packets/89 bytes` (`logs/081917-run.log`,
  `logs/090958-run.log`, `logs/101932-run.log`). The 89-byte RX packet is the DNS response.
* AP-side `modem_rx` remains zero and RX event-ring WP stays at its initial base. Therefore the
  downlink packet is lost between the modem's IP stack and GSI channel 12; it is not a DNS-server
  or configd problem.
* Disabling RX aggregation, enabling DDR event RP, reinstalling default WAN filter/route after
  session up, and overriding the global default pipe did not advance the RX WP.
* Long boot-argument lists were found to truncate the trailing `soc_mpss_size=0x10000000`, causing
  unrelated step-2 “segment 13 outside DSP memory” failures. Keep test argument lists short enough
  to preserve the appended SoC arguments.

Current assessment: control plane, modem startup and IPv4 UDP uplink are stable, and the modem
produces the downlink response. The remaining blocker is the IPA route/endpoint handoff to AP WAN
consumer endpoint 12. Do not repeat loader-to-loader data tests without an Android power reset, and
do not treat `THE DATA PATH IS UP` as proof of traffic.

## 2026-11-29: default-route pointer correction

Local SRAM rule pointers are not absolute SRAM offsets. IPAHAL encodes a local pointer as
`(offset / 8) * 128 + 1`, and the v4.9 filter/route consumers add their table base again when
resolving the rule body. For example, IPv4 route pointer `0x2ef01` resolves relative offset
`0x2ef0` plus IPv4 route base `0x508`, giving SRAM rule address `0x33f8`. The dump addresses were
corrected accordingly; that rule is route index 3 and targets endpoint 12.

The post-session dump also showed that the modem replaced endpoint 5's non-hash filter pointer
with an exception rule while leaving its hash pointer aimed at the modem hash table. The opt-in
`modem_ipa_default_routes=1` reassert now sets endpoint 5's IPv4/IPv6 hash pointers to the zero
rule, its non-hash pointers to the AP default filter at `table.phys + 0x280`, and AP route index 8
at SRAM `0x548`/`0x648` to `table.phys + 0x200`, then flushes the hash caches. The reassertion is
confirmed in `logs/093040-run.log` and `logs/112027-run.log`; it was not an early-return problem
after the missing `ml_io_map()` was added.

IPA v4.9 consumer HOLB initialization now follows the vendor sequence: timer write followed by two
`HOL_BLOCK_EN` writes. This did not by itself advance RX WP. DDR event-ring RP programming also
remains opt-in for the device-tree property and did not by itself advance RX WP.

The next isolated check is the combination that has not yet been tested: a successful post-session
default-route reassert with normal RX aggregation enabled. Previous effective reassert runs also
set `modem_ipa_no_aggr=1`; a lone 89-byte DNS response may then remain buffered instead of closing
a receive TRE. The check must show either RX WP movement or a concrete endpoint/GSI error before
any further register experiments are justified.

`logs/113153-run.log` confirms the diagnostic path end to end: `ready 1 defaults 1`, SRAM mapping at
`0xfffffff5461e4000`, all six pointer writes, and the success log. The same run still reports
modem `TX 1/57, RX 1/89`, AP `from it 0`, and RX WP unchanged at `0x3d750000`. This rules out an
early return or missing boot argument as the cause.

`logs/113949-run.log` repeats the same result with normal RX aggregation enabled. Aggregation is
therefore not the leading cause.

## 2026-11-29: event WP and default-equation corrections

A vendor-source audit found one concrete rule-format bug and one register-naming false lead:

* GSI event context registers 4/5 are the pointer the vendor interrupt handler uses as the available
  event position; registers 6/7 are the consumer doorbell position. HakiOS already read register 4
  correctly. The audit's initial claim that this was a WP/RP bug was rejected after checking
  `gsi_handle_ieob()` and `gsi_read_event_ring_rp_reg()`. Diagnostics now label the two values
  explicitly as `RX event` and `DB` instead of `WP` and `RP`.
* The default filter/route headers used `en_rule=0x3ff` but supplied no equation body. Vendor
  `ipa_fltrt_generate_hw_rule_bdy()` represents an attribute-free rule as `OFFSET_MEQ32_0`
  (`en_rule=0x20`) with a zero offset, mask and value. The default downlink filter, default WAN
  route and UL fallback now contain the required 16-byte zero body after their 8-byte headers.

The WAN consumer also now programs `ENDP_INIT_HDR_METADATA=1`; without it the generated QMAP header
could carry mux 0 even though the session uses mux 1. `modem_ipa_rx_dump=1` adds endpoint-12, GSI
channel/event context, TRE and first-buffer diagnostics after the WDS statistics response.

`logs/115229-run.log` shows the next concrete failure mode. The default-rule reassert executed and
read back the expected system pointers, but by the packet-statistics dump endpoint 5's non-hash
filter pointers had been replaced with modem-local pointers again. Endpoint 12 had also been
reprogrammed: HakiOS's setup values (`hdr=0x2800c4`, `ext=0xb`, `aggr=0x805191`, `status=0`) became
`hdr=0`, `ext=0x800`, `aggr=0xc0a1d1`, `status=0x19`. Both RX buffers remained zero and the event
position stayed at the ring base.

The opt-in reassert now restores endpoint 12's configuration as well as the filter/route pointers.
It runs once on session UP and again immediately before the delayed DNS probe, after the modem has
had time to finish its asynchronous IPA configuration.

The first live endpoint-reconfiguration attempt (`logs/120138-run.log`) asserted before the probe:
`ipa_dl_prod_status_proc: Unsupported Status opcode received 0x0`. The preceding run had the same
default rules but did not rewrite endpoint 12 and did not assert. A stop/start-wrapped retry
(`logs/121420-run.log`) produced the identical assert even though channel 12 stopped and started
successfully, so running-state reconfiguration is ruled out. Rewriting endpoint 12 itself is the
common factor and is disabled again.

The next isolated check is pointers-only: keep the second reassert immediately before the DNS
probe, but do not write any endpoint registers. This tests whether the modem's later overwrite of
endpoint 5's filter pointers was the remaining blocker while leaving the modem's endpoint-12
configuration untouched.

`logs/122303-run.log` shows the pointers-only reassert executed twice, including immediately before
the probe, and did not assert. RX still remained zero with the modem's endpoint-12 configuration,
so pointer overwrite is not the remaining blocker.

Public upstream Linux IPA sources were then used to narrow the endpoint fix. `ipa_endpoint.c`
programs header, header-ext, metadata mask, mode, aggregation, HOLB, deaggregation, resource group,
sequence and status in a defined order; its v4.9 data marks AP modem RX as QMAP, aggregated,
close-on-EOF, with status disabled. Its status opcode enum starts at 1, confirming that opcode 0 is
an invalid/zero status header. The current reassert therefore writes only the five missing WAN RX
fields (`HDR`, `HDR_EXT`, metadata mask, QMAP mux metadata and `STATUS=0`) and leaves the modem's
valid aggregation configuration untouched. The first minimal test (`logs/124357-run.log`) still
produced the opcode-0 assert. The modem's endpoint-12 value `status=0x19` means status enabled and
status endpoint 12 on an input pipe. A status-first retry (`logs/125416-run.log`) also asserted.
A closer vendor-source comparison then found that `ipa3_assign_policy()` explicitly sets
`status_en=true` for `APPS_WAN_CONS`; the upstream v4.9 data is not identical to this vendor driver.
Every asserting variant wrote `STATUS=0`, while the pointers-only variant left the modem's `0x19`
value untouched and did not assert. The reassert now leaves `ENDP_STATUS` completely untouched and
writes only the four QMAP header/metadata fields.

## 2026-11-29: WAN consumer endpoint mapping correction

Offline modem-ELF and vendor-table analysis found the principal mapping error. The exact SM8350
IPA v4.9 table in `lineage-ipa_utils.c` maps:

* `IPA_CLIENT_APPS_WAN_CONS` to IPA endpoint **20**, GSI channel **12**, TLV 9.
* `IPA_CLIENT_Q6_LAN_CONS` to IPA endpoint **12**, GSI channel **3**, TLV 9.

HakiOS had GSI channel 12 correct but used IPA endpoint 12. That meant it programmed and later
reconfigured the modem's Q6 LAN consumer, not the AP WAN consumer. This explains all three key
observations: the modem asynchronously restored endpoint 12, any endpoint-12 rewrite eventually
produced a zero status opcode assert, and pointers-only runs were stable but could never deliver to
an unconfigured AP endpoint 20.

The WAN RX channel now uses endpoint 20, the default route targets endpoint 20, and diagnostics
report the endpoint dynamically. Endpoint 12 is no longer written. The QMI endpoint advertisement
also now reports endpoint 20 to the modem.

## 2026-11-29: cellular UDP downlink verified

`logs/131514-run.log` is the first complete AP-side cellular receive:

* Endpoint 20 is programmed with the expected QMAP configuration (`hdr=0x2800c4`, `ext=0xb`,
  metadata mask `0xff000000`, aggregation `0x805191`).
* The default route targets endpoint 20 and the filter/route pointers read back correctly.
* The DNS probe is sent at `150.849914`; `DNS probe REPLY received` appears at `150.894246`.
* WDS reports `TX 1 packets/57 bytes, RX 1 packets/89 bytes`.
* AP reports `from it 1 (93 bytes)`: 4-byte QMAP header plus the 89-byte IPv4 DNS response.
* The first RX buffer begins `00 01 00 59 45 48 ...`, confirming mux 1 and an IPv4 header.
* The modem shuts down normally with no IPA assert.

This verifies real bidirectional cellular UDP traffic. `logs/132512-run.log` repeats the test without
`modem_ipa_default_routes=1`; the default is now enabled, DNS returns in about 63 ms, and no IPA
assert occurs. The next integration step is configd/DHCP on en1, followed by voice.

## 2026-11-29: Darwin user-space networking verified

The kernel link state now updates `IFF_RUNNING`, and the interface ioctl implements
`SIOCGIFFLAGS`. The default `rc.jobs` runs `net_test cell`, which recognizes both `modem=1` and
`modem_step=...`, waits for en1 to become active, asks configd's IPConfiguration plugin for DHCP,
waits for an address, and resolves `example.com`.

`logs/143824-run.log` verifies the full path without a kernel DNS probe:

* en1 becomes active after 17.6 seconds and `net_test` asks for DHCP.
* The kernel answers DHCP discover with an offer and request with an acknowledgement:
  `192.0.2.200/255.255.255.0`, router `192.0.2.1` (addresses redacted), carrier DNS servers, MTU 1500.
* User-space processes then issue DNS queries for `example.com`, Apple services and other hosts.
* TCP connections from trustd/geod and other daemons reach `ESTABLISHED`; Wi-Fi is not enabled in
  this run, so this traffic uses en1.
* The modem shuts down normally with no IPA assert.

Cellular data is now usable from Darwin user space. Voice/VoLTE/VoNR is the next functional stage.

### Carrier scope

The kernel data path is operator-neutral: NAS, UIM, WDS, IPA and QMAP do not contain a
carrier-specific APN or endpoint mapping. The staged MCFG image includes configs for CMCC, CU,
CT, CBN and many international operators. Only China Mobile (`MCC 460 / MNC 07`) has been
verified on real hardware for DHCP, DNS and TCP. Other carriers are expected to work for data
when their APN/MBN is selected, but that is not yet a verified "all-network" claim.

Voice is a separate bar: VoLTE/VoNR, SMS, emergency calling, carrier provisioning and media
routing must each be validated per carrier. The current implementation target is single-SIM,
single-carrier VoLTE on CMCC first; multi-carrier voice and emergency calling are not yet
supported or proven.

## 2026-11-29: Voice/IMS QMI discovery client and stability boundary

A read-only `hakios.voice.c` client was added for QMI Voice `0x09`, IMSA `0x21` and IMS `0x12`.
It opens one QRTR port per service, requests supported messages/config/all-call-info and IMS
registration/services status, and prints response TLVs. It does not register calls, dial, answer,
end, or change IMS settings.

The client is opt-in through `modem_voice=1`. Complete logs show the QRTR registry already contains
Voice `0x09` (version 2, instance 0, usually node 0 port 60), IMSA `0x21` (version 1, instance 0,
port 84) and IMS `0x12` (version 1, instance 0, port 86); the earlier “service absent” conclusion
was wrong. The shared-port lookup uses instance 0 and therefore matches these services. The first
poll can run before asynchronous service callbacks, while the next poll is scheduled ten seconds
later but `step_nas` exits after 7.2 seconds, so no status request may be sent. Startup prints can
also be lost to the rolling kernel-log window.

Making the client unconditional produced `logs/154915-run.log`:
`ipa_hal.c:7646:IPA Assert: status == GSI_STATUS_SUCCESS failed`. A call-chain review now shows the
Voice `0x001e/0x002f/0x0041`, IMSA `0x0020/0x0021` and IMS `0x0090` requests are independent
control-plane queries: they travel QRTR/GLINK to the modem and have no HakiOS path to
`ipa_hal_gsi_ch_init`. The assertion is a later modem-side IPA/GSI channel setup failure reported
through SMP2P item 421. Older logs show CHID 1/EPID 6 allocation errors, but no retained log proves
a Voice request triggered the failure. Unfiltered active status requests remain disabled; only the
filtered single-message checkpoints below are enabled.

`modem_qmi_trace=1` records only service, direction, transaction, message ID and result/error for
Voice, IMSA, IMS and IPA QMI datagrams; TLV payloads are not logged. On an SMP2P fatal indication,
`hakios_ipa_crash_latch()` records AP-side GSI status, error log and channel/event-ring contexts
without clearing the error. These are diagnostics only; they do not enable call control.

`adsp_apr_trace=1` records APR direction, service/domain/port, opcode, token and payload length,
without logging payload contents. The current port has QMI call control but no IMS/RTP media path;
the shortest route is to reuse the modem/ADSP CVS/CVP/MVM voice session and then bridge its PCM to
the speaker/microphone routes. The next hardware checkpoint should correlate All Call Status with
those APR services before adding any voice mixer writes.

On 2026-11-30, `logs/005524-run.log` proved the full discovery checkpoint with
`modem_no_nav=1`: RMTFS shared, IPA initialized, en1 received DHCP, NAS registered, and all three
Voice/IMSA/IMS services appeared. `logs/010353-run.log` then restricted active requests to
`modem_voice_service=0x09 modem_voice_message=0x1e`; Voice Supported Messages repeatedly returned
`result 0 error 0`, no IMSA/IMS query was sent, data remained healthy and no IPA assert occurred.
`logs/014049-run.log` repeated the same filtered test for Voice All Call Info `0x002f`, and
`logs/014716-run.log` for Voice Config `0x0041`; both again produced only successful responses,
healthy data and no assert. The earlier GSI assert is therefore not reproduced by these Voice
queries. The first filtered IMSA Registration Status `0x0020` checkpoint then hung the kernel;
the watchdog returned Android, but no new run log was produced. After readiness gating, one-shot
filtering and pre-send snapshots, `logs/022949-run.log` returned `result 1 error 70`
(`InvalidOperation`) with normal GSI state, and `logs/023736-run.log` did the same for IMSA
Services Status `0x0021`. Neither safe query hung or asserted. A subsequent one-shot IMS Services
Enabled `0x0090` query hung the kernel; the watchdog returned Android, but no new run log was
produced. IMS queries remain disabled pending initialization analysis. A one-shot IMS Bind
`0x0098` checkpoint (`logs/030639-run.log`) then returned `result 0 error 0` after MCFG and data
readiness, with normal GSI and without sending `0x0090`. A fresh boot then ran Bind first and sent
one `0x0090` only after Bind succeeded (`logs/031310-run.log`): the query returned `result 0 error 0`
and IMS service-enable TLVs, with healthy data and no assert.

`modem_ims_pdn=1` opens an isolated second WDS client on QMAP mux 2, reuses the proven DPM/WDA
embedded-port mapping, requests 3GPP Profile 2 without overriding its stored APN or PDP family,
and retrieves the assigned address and P-CSCF. It never calls `hakios_cell_session()` and mux 2 is excluded from en1, so the working
default data session is unchanged. Readiness is exposed as `kern.hakios.cellular_ims_ready` with
`cellular_ims_ip`, `cellular_ims_pcscf` and `cellular_ims_family`; IMS Bind/settings queries wait
for this PDN when the option is enabled. The option is default-off and establishes PDN/P-CSCF
only, not SIP registration or q6voice media.

Public references confirm the wire contract: Voice indication register `0x0003` (call events TLV
`0x13`), supported messages `0x001e`, all-call-info `0x002f`, config `0x0041`, dial/end/answer
`0x0020/0x0021/0x0022`; IMSA registration/services status `0x0020/0x0021` and indication register
`0x0022`; IMS enabled-setting get/set `0x0090/0x008f`. The staged CMCC `Volte_OpenMkt` MCFG was
parsed offline: `IMS_enable=1`, `ims_operation_mode=2`, `voice_domain_pref=3`, and Profile2 is
APN `ims` with IPv4v6 (`pdp_type=3`). Carrier configuration is therefore not the leading blocker.

The client now uses one shared QRTR port, discovery-only by default, and a persistent NAS-thread
poll. `modem_voice_status=1` enables one in-flight status request per service with timeout;
`modem_voice_service=0x09|0x12|0x21` restricts it to one service and
`modem_voice_message=0x....` restricts the message ID. A message filter without a service filter
is rejected. IMSA and IMS requests wait for NAS registration, default WDS data, IPA readiness
and an observed MCFG read. Explicit message-filtered queries are one-shot. IMS `0x0090` is blocked
until a one-shot IMS Bind `0x0098` (`TLV 0x01`, `uint32 0`) returns success; selecting message
`0x98` tests Bind only and never sends `0x0090`. IMSA/IMS explicit queries take a pre-send
SMP2P/GSI snapshot.
The old three-port, burst-request design is removed. `modem_voice_control=1` separately enables the
call-control API: it registers call notifications, encodes Dial `0x0020`, End `0x0021` and Answer
`0x0022`, and exposes the first reported call ID/state from All Call Status `0x002e`. The control
gate defaults off and no production caller places calls. For a bounded diagnostic, root can write
`kern.hakios.voice_dial`, `kern.hakios.voice_answer` or `kern.hakios.voice_end`; all three still
require `modem_voice_control=1`, and `kern.hakios.voice_last_result` reports the last errno.
QRTR callbacks and the persistent worker
share a lock around service state, pending requests and close/send races. `tools/voice-test/run.sh`
exercises delayed discovery, shared-port demultiplexing, timeout, malformed input, discovery-only
mode, the control gate, indication registration, call-info parsing, exact dial/answer/end bytes and
one-in-flight requests under ASan/UBSan; it passes. The public QcomBaseband bridge was also reviewed:
it implements QMUX/QRTR, IPA data and SIM/eSIM paths, but no QMI Voice/IMSA/IMS call-control
implementation.

## 2026-11-30: active MCFG and the stored IMS profile

The read-only PDC checkpoint in `logs/044546-run.log` proved that the modem itself selected
`Volte_OpenMkt-Commercial-CMCC`, version `0xa01201e`, size 76368. This rules out a wrong staged or
selected MCFG as the explanation for IMS activation failure.

The remaining bearer failures are specific: profile-driven Start Network failed; 3GPP Profile 2
with profile-driven family reported internal reason 208 (PDN IPv4 call disallowed); explicit
IPv6 reported reason 1 (prefix unavailable), then reason 211 (IPv6 throttled). Before another
Start Network attempt, `modem_wds_profile_query=1` now opens a separate read-only WDS QRTR client after NAS
registration, waits two seconds for the serving state to settle, and sends Get Profile Settings `0x002b` for profile type 0, index 2; if that read is refused it
retries once as EPC profile type 2. `modem_wds_profile_query=2` instead sends the same read-only
request through the already-bound default WDS client, for vendors that ignore an unbound profile
client. It does not create, modify or delete a profile, bind a mux, or start a bearer. The response
name, APN and PDP type
are logged and exposed through `kern.hakios.cellular_ims_profile_name`, `_apn`, `_pdp_type`,
`_result` and `_error`. `logs/055939-run.log` returned `result=0/error=0` for 3GPP Profile 2:
APN `ims`, PDP type 3 (IPv4v6), APN type mask 2 (IMS). The local profile therefore exists and is
correctly provisioned. `logs/061228-run.log` then activated with Profile 2 only: mux 2 bound
successfully, but Start Network returned `result=1/error=14`, call-end 1, verbose type 2 reason
208 (`PDN IPv4 call disallowed`). The driver now stops after that refusal instead of sending the
same request every six seconds. Combined with the earlier IPv6 prefix-unavailable/throttled
results, the remaining blocker is the modem/carrier's IMS address-family provisioning, not the
local APN/profile or QMAP transport. `modem_ims_family=6` is a default-off, single-shot IPv6
diagnostic; a failed Set Family or Start Network is not retried. `logs/062211-run.log` accepted
Set IP Family 6, then returned verbose type 9 reason 1 (IPv6 prefix unavailable) after the
cooldown. This rules out throttling as the explanation and ends the current bearer experiments.

### CU/CT offline carrier configuration

The staged `modem-mcfg.apfs` contains both China Unicom and China Telecom variants. Parsing the
MBNs read-only shows:

| carrier | MCFG variant | IMS enable / mode / voice domain | default APN | IMS profile |
|---|---|---|---|---|
| CU | `Commercial/OpenMkt` | `0` / absent / absent | `3GNET` | `ims`, Profile 4, IPv4v6 |
| CU | `Commercial/VoLTE` | `1` / `2` / `3` | `3GNET` | `ims`, Profile 4, IPv4v6 |
| CT | `Commercial/VoLTE_OpenMkt` | `1` / `2` / `3` | `ctnet` | `ims`, Profile 2, IPv4v6 |
| CT | `Commercial/hVoLTE_OpenMkt` | `1` / `2` / `3` | `ctnet` | `ims`, Profile 2, IPv4v6 |

`modem_ims_profile` now selects the IMS profile index; it defaults to 2 for CMCC/CT and must be
4 for CU. The modem-selected PDC MCFG must still be the VoLTE-enabled CU variant, not OpenMkt.
These are offline configuration facts only: actual CU/CT registration, APN authorization, DHCP,
DNS and VoLTE remain unverified until the corresponding SIM is inserted.

### Offline voice-media readiness

The APR transport already carries CORE, AFE, VSM, VPM, ASM, ADM, MVM, CVS and CVP service
traffic, and `hakios_adsp_apr()` provides bounded request/response plus two event handlers. The
existing playback and microphone drivers demonstrate AFE/ADM/ASM shared-memory streams, but their
port IDs and codec setup are explicitly redwood-specific; they are not yet a mars voice route.
The remaining voice-media layers are: CVS/CVP/MVM session opcodes and state, q6voice shared-memory
buffers, a PCM bridge between those buffers and mars speaker/microphone paths, and a call client.
The vendor policy confirms the AP-facing contract: `voice_tx` and `voice_rx` are PCM 16-bit streams
at 8/16/48 kHz, routed between `Telephony Tx` and `Telephony Rx`. On the shima QRD route,
`voicemmode1-call` enables `WSA_CDC_DMA_RX_0_Voice Mixer VoiceMMode1` for speaker downlink and
`VoiceMMode1_Tx Mixer TX_CDC_DMA_TX_3_MMode1` for microphone uplink; the handset variant uses
`RX_CDC_DMA_RX_0` instead of WSA. The existing HakiOS microphone driver already targets
`TX_CDC_DMA_TX_3` (AFE port `0xb037`), but its codec setup is documented as redwood-specific and
must be revalidated on mars. The existing playback driver targets `PRI_TDM_RX_0` (`0x9000`), not
the mars WSA speaker path. No voice mixer or codec writes should be enabled until the IMS
bearer/P-CSCF gate is resolved and the mars AFE port/topology is confirmed.

Public q6voice source confirms the passive VoLTE control sequence: MVM service 9, CVS service 10
and CVP service 11 on ADSP domain 4; VoLTE session index 2; session name `default volte voice`.
The ordered opcodes are MVM version-get `0x00011378`, passive MVM create `0x000110FF`, passive
CVS create `0x00011140`, MVM dual-control `0x00011327`, CVP create V2/V3 `0x000112BF`/`0x00013169`,
optional CVP set-device/topology/calibration, CVP enable `0x000100C6`, MVM attach-vocproc
`0x0001123E`, and MVM start-voice `0x00011190`. Teardown is stop-voice `0x00011192`, detach
`0x0001123F`, deregister calibration, then destroy-session `0x0001003C`. Passive VoLTE uses no
AP-to-DSP packet buffers; the two 4096-byte decoder/encoder buffers belong to full-control VoIP,
not this path.

`drivers/audio/hakios.q6voice.h` now contains bounded, host-tested payload builders for the
passive session name, dual-control flag, CVP create/set-device, vocproc attach and device
calibration registration. `hakios_apr_answer` now carries the responding DSP service/port so a
create-session response can supply its handle. Public lahaina headers identify WSA speaker RX
`0xB000`, handset RX `0xB030` and microphone TX `0xB037`; default topologies are TX none
`0x10F70` and RX default `0x10F77`. The mars speaker/handset ACDB files contain
`TX_DM_FLUENCE` (`0x10F72`) values, so the TX topology may be calibration-selected rather than
NONE. The mars CVD version and final ACDB-selected topologies/calibration remain unverified and
are deliberately not guessed or sent.

## 2026-12-01: CT IPA filter-header correction and the remaining data boundary

The first forced-install run (`logs/060944-run.log`) ended with
`ipa_ipfltr.c:1735: IPA Assert: pkt_hdr != NULL failed`. The IPA 3.0 header in
`hakios_ipa_install_ul_rules()` had four concrete encoding errors: priority started at the wrong
value and was shifted at bit 27 instead of bit 32; reserved bit 58 was set instead of
`retain_hdr` at bit 26; and the fallback rule reused priority zero. These are corrected. Rule
priority now starts at zero and increments, the fallback uses the installed-rule count, and
reserved bits remain clear. The QMI family/action mapping is unchanged because this modem uses
zero-based `0=IPv4, 1=IPv6, action 0=routing`, as already established by the captured 27 rules.

`logs/184747-run.log` reran the same CT command with the corrected kernel. All 27 rules installed
(16 IPv4, 11 IPv6), the modem registered with four bars, DHCP completed and eight DNS probes were
sent. There was no IPA assert and no modem fatal indication. WDS still reported TX 0/RX 0, AP
IPA reported 42 packets to the modem and zero from it, and no DNS reply arrived. The header fix
therefore removes the modem crash but does not complete the data path.

The 2026-11-29 CMCC success logs provide the next discriminator. `logs/131514-run.log` and
`logs/143824-run.log` used the modem's 27 rules without installing the AP copies and had a nonzero
DDR event-ring pointer. `logs/081332-run.log` also left the modem rules untouched but had
`DDR RP 0` and likewise produced WDS TX 0/RX 0. The next bounded CT checkpoint is therefore
modem-owned rules plus `modem_ipa_rp_ddr=1`, with `modem_ipa_rx_dump=1` for RX evidence. A zero
WDS count means the packet has not reached the modem data stack; it must not be described as a
carrier downlink failure.

`logs/185743-run.log` completed that checkpoint. The DDR ring pointer was nonzero, the modem's
rules were left untouched, RX buffers were empty and there was no assert, but WDS still reported
TX 0/RX 0 after eight DNS probes. The run also showed CT moving from NR (`radio 12`) to LTE
(`radio 8`) only after the original probe series had ended. The probe limit is now 24, with WDS
statistics refreshed after attempts 8, 16 and 24, so the next run can test the LTE serving state
without changing IPA rules or carrier configuration. The rebuilt kernel is 16,162,600 bytes,
SHA-256 `32c0810d6a53bae39ff5fb3fcaef8a93c8fcf56443cc98cb785f1e86f999cd85`.

`logs/190753-run.log` covered 24 probes. CT was on LTE (`radio 8`) from about 191 seconds, and WDS
still reported TX 0/RX 0 at attempts 8, 16 and 24. There was no DNS reply or assert. The AP RX
buffers did contain three IPv6 Router Advertisements (`from it 3 / 300 bytes`), so the modem-to-AP
IPA path is not completely dead. The next checkpoint keeps modem-owned rules and DDR RP but sets
`modem_ipa_default_routes=0`, testing whether the per-probe endpoint-5 default filter/route rewrite
is what prevents IPv4 uplink from reaching WDS.

`logs/191726-run.log` confirmed `defaults 0`, but WDS still reported TX 0/RX 0 at attempts 8, 16
and 24. There was no DNS reply or assert, while the AP queued 132 packets without drops. This rules
out the default filter/route rewrite as the primary IPv4 uplink blocker. The next checkpoint used
read-only `modem_ipa_tx_dump=1` to distinguish a GSI completion stall from IPA dropping the packet.

`logs/192641-run.log` settled that distinction. The final snapshot was `next 134 done 133 events 141
outstanding 1`; repeated CH2 completion events had `type 34 chid 2 code 2`, `GSI 0x1 error 0`, and the AP
queued 134 packets with no drops. WDS remained TX 0/RX 0, with no DNS reply or IPA assert. GSI transport
is therefore not the blocker: packets complete and are still not seen by the modem WDS stack. The next
checkpoint uses the existing `modem_ipa_table_dump=1` and compares CT's IPv4/IPv6 filter pointers and
route destinations against the working CU dump in `logs/115229-run.log`. The boundary is now IPA
filter/route/QMAP processing or modem-facing delivery, not a stalled TX ring. Android recovery was
verified with adb `device` and `sys.boot_completed=1`.

`logs/194008-run.log` captured that table with `modem_ipa_default_routes=0` and no AP UL-rule
installation. WDS remained TX 0/RX 0, AP queued 150 packets without drops, and the TX ring completed
normally (`next 86 done 86 events 94 outstanding 0`). Mainline `ipa_table.c` confirms that before
IPA v5.0, bitmap bit X+1 represents endpoint X, so HakiOS bitmap `0x248` orders the compact slots as
endpoints 2, 5 and 8. The first IPv4 hashed and non-hashed slots are therefore endpoint 2, not
endpoint 5: CT has `+298 = 0x809e3200` (DDR modem rule) and `+318 = 0x0002d001` (local modem rule),
rather than the AP zero/default pointers written by initialization and by the successful CU reassert
path. CT's `+3480`/`+34a0` exception-route regions are zero. The raw route-index-0 value is
`+508 = 0x1f6384000`; it was initially mislabeled as the AP zero rule, but its DDR-pointer-like encoding
requires explicit decoding before comparing it with the CU rule `0x0002ae81`. The next isolated checkpoint sets
`modem_ipa_default_routes=1`, leaves `modem_ipa_install_ul` absent, keeps the modem-owned rules and
dumps the tables again. Expected readback is `+298=table.phys`, `+318=table.phys+0x280` and
`+548=table.phys+0x200`; WDS TX becoming nonzero would identify endpoint-2 filter state as the root
cause. Android recovery for `194008` was verified with adb `device` and `sys.boot_completed=1`.


## 2026-12-01 20:00: exact endpoint-2 pointer restoration did not restore CT data

`logs/195145-run.log` used `modem_ipa_default_routes=1`, left `modem_ipa_install_ul` absent, and kept
the modem-owned rules. Readback confirmed the intended pointers exactly: `+298 = table.phys`,
`+318 = table.phys + 0x280`, `+548 = table.phys + 0x200`. Nevertheless WDS remained TX 0/RX 0 at
attempts 8, 16 and 24, with no DNS reply or IPA assert. The TX ring remained healthy (`next 133 done
132 events 140 outstanding 1`, `GSI 0x1 error 0`), and the AP queued 133 packets without drops. Exact
endpoint-2 pointer replacement therefore does not fix CT IPv4 uplink and is rejected as the root
cause.

The same run corrected the earlier route-index-0 interpretation: `+508 = table.phys` only after the
AP rewrite. The untouched `194008` value `0x1f6384000` is not proven to be AP zero and must not be used
as a CT/CU discriminator until the system/local pointer encoding is confirmed. The remaining data
boundary is actual filter/route rule content and semantics, QMAP mux selection, or modem-facing
delivery after successful GSI completion. Android recovery was verified with adb `device` and
`sys.boot_completed=1`.


## 2026-12-01 20:12: native-rule readback is inconclusive until pointer decoding is known

`logs/200554-run.log` kept `modem_ipa_default_routes=0` and added a targeted read at local offset
`0x2d00`, derived from the endpoint-2 non-hashed pointer `0x0002d001`. WDS remained TX 0/RX 0 after
24 probes, with 161 AP packets queued and no drops. The bytes at `0x2d00` do not form a valid IPA 3.0
rule header (the first qword is `0x9ddb31fa3333d4cc`, including nonzero reserved high bits), so this
readback does not prove that the modem rule is corrupt. Public SM8350 HAL source now confirms the encoding: local offset `0x2d00` is encoded as
`(offset << 4) | 1 = 0x2d001`; system addresses are unchanged 128-byte-aligned physical addresses
with bit 0 clear. The address was therefore correct, and the non-header contents remain unexplained. The raw pointer is stable across CT runs, and the old `0x2ff0`
dump was not the rule address. Do not draw route/priority conclusions from these bytes. The same HAL source confirms IPA 3.0
route `retain_hdr` is bit 47 (not bit 26); `hakios.ipa.c` has been corrected accordingly, although the
fallback-only checkpoint does not use that default route. Android recovery was verified with adb
`device` and `sys.boot_completed=1`.


The next bounded checkpoint enables `modem_ipa_install_ul=1` plus `modem_ipa_ul_fallback=1`. It
installs only one match-all filter per family, using the first QMI route index for each family (CT
IPv4 route 3, IPv6 route 1), and leaves the modem route rules untouched. If WDS TX becomes nonzero,
the native/AP rule equations are the blocker; if it remains zero, route/QMAP/modem-facing delivery
is the next boundary.

### Fallback rule-ID correction before the next checkpoint

SM8350 `ipahal_fltrt_i.h` / `ipahal_fltrt.c` confirm that the 24-byte default equation is a valid
match-all rule (`en_rule=0x20`, zero mask/value), but `rule_id=0x3ff` is the reserved filter-miss ID.
The fallback-only build running at this point used that reserved ID, so a TX=0 result cannot reject
the match-all hypothesis. The fallback and AP default-downlink filter have been corrected to normal
`rule_id=1`; the next run must use the rebuilt kernel.

Corrected fallback kernel: SHA-256 `5d4fdafe9ad43b04e712df0e950b805e5ec713b472839b44e1089eb0664f167c`.

The same assertion also rejects `rule_id=0x3ff` for IPA 3.0 route rules; the AP default route now uses
`rule_id=1` as well. Thus the final corrected kernel includes both filter and route ID fixes.

Final corrected fallback kernel (filter and route IDs): SHA-256
`e952a934624bbf8aaf71f4bd8c0039f65fb78238a6a960d5a1202e614e31aaff`; this supersedes `5d4fdafe...`.


## 2026-12-01 20:28: fallback-only run did not install any AP rules

`logs/202232-run.log` used the fallback-only spec, but contains no `UL rule`, no
`uplink rules installed ... fallback-only`, no `FILTER_INSTALLED_NOTIF`, and no changed `+310`/`+410`
pointers. The AP tables remained modem-owned (`+318=0x0002d001`). WDS was TX 0/RX 0 after 24 probes,
but this is not a match-all negative result: the installation path did not execute. Android recovery
was verified with adb `device` and `sys.boot_completed=1`. The next kernel logs whether the boot option
was parsed, whether the IPA QMI host port opened, each host request, and the install function's
ready/count/fallback state before retrying.

The diagnostic kernel was rebuilt at 20:30:05 +0800 (16,162,600 bytes), SHA-256
`cf95c5da6b62685f07b270f7d4763e85a089e815dc23073c22cdbb95bc867a36`. It supersedes the prior kernel.


## 2026-12-01 20:39: CT IPv4 data passes, then the modem's IPA asserts

`logs/203404-run.log` used the fallback-only spec and the diagnostic kernel. The AP side now has real
IPv4 end-to-end evidence: 17 TCP sockets reached `ESTABLISHED` from `<carrier-ip>` over `en1`
(CT, MCC 460 / MNC 11), with nonzero RTTs; `net: en1 so far` reports 1590 frames sent (128,024 bytes)
and 4509 received (6,029,671 bytes). This is the first CT IPv4 success, so the match-all fallback
hypothesis is confirmed for forwarding.

The modem then crashed at 208.9 s, about 5 s after TCP traffic began:

```text
mpss: link: THE MODEM SAYS IT HAS GIVEN UP ("slave-kernel" = 0x107)
ipa: crash latch (SMP2P fatal in link thread): GSI status 0x1 error log 0x3205000
    (code 5 type 3 EE 0 index 4 args 0), global 0x1 general 0 pipes 0x1f
mpss: 11: THE MODEM'S LAST WORDS (item 421, 256 bytes):
    "ipa_hal.c:7646:IPA Assert: status == GSI_STATUS_SUCCESS failed"
```

After the crash AP counters froze at the same values. The captured log is capped at 196,607 bytes and
the iOS socket log overwrote the early install lines, so this run proves the data plane but does not
preserve the `UL rule`/pointer lines. The next checkpoint must shorten the run to keep those lines and
determine whether the GSI assert is triggered by traffic through the synthetic route or by an
independent GSI completion defect.

For that checkpoint `hakios_ipa_reassert_uplink()` was added and called before each cellular probe. It
rewrites the saved IPv4/IPv6 first-rule pointers into the compact tables when the modem has replaced
them, flushes the hash tables, and prints old and target pointers. This both keeps the synthetic rules
in place and records installation success late in the log, where the early lines are not overwritten.
Kernel at 20:45:50 +0800 (16,162,648 bytes), SHA-256
`a6dff59e042379f2f945c0038fb2d02189da6ceff158d1f1b04346baa1452857`.

The same modem assertion was found in the earlier successful CU run `logs/154915-run.log`: its AP was
`192.0.2.132` (redacted), `geod`/`trustd` sockets reached `ESTABLISHED`, `en1` reached 1427 frames sent and
13,957 received (19,577,853 bytes), and the modem gave up at 167.5 s with the identical
`ipa_hal.c:7646 ... status == GSI_STATUS_SUCCESS failed`. Therefore the GSI assert is not caused by
the CT carrier, the synthetic match-all rule, or the compact-table pointer rewrite; it is a common
high-throughput GSI-path defect that also affects the already-working CU data path.

The public GSI definitions decode the latch exactly: `code 5` is `GSI_EVT_RING_EMPTY_ERR`, `type 3` is
`GSI_ERR_TYPE_EVT`, and `index 4` is the AP WAN-consumer event ring EV4. The defect is therefore in
event-ring capacity/consumption, not in IPA filter or route programming. Two differences from Linux
GSI were fixed in `hakios.ipa.c`:

- Each event ring was programmed with only `ch->slots` (64) entries even though one page holds 16 KiB.
  It is now programmed with the whole page (`PAGE_SIZE`, 1024 entries at 16 bytes each).
- After consuming events, the event-ring doorbell wrote the address of the *last processed* entry.
  Linux's `gsi_ring_evt_doorbell()` writes the *next available* entry; the doorbell now does the same.

Kernel at 20:49:52 +0800 (16,162,648 bytes), SHA-256
`398a544ef4f872ea7c332097a41b6ffb8d84b0699b213238f0416688aecd880c`. The next checkpoint must run
past the previous crash time (208 s CT, 167 s CU) without `GSI_EVT_RING_EMPTY_ERR` while data continues.


## 2026-12-01 20:54: CT data stays up past every earlier crash

`logs/204859-run.log` was launched at 20:48:59, before the event-ring-fix kernel was copied into place
at 20:49:52, so it ran the pointer-reassert kernel `a6dff59e...` with the original 64-entry event ring.
It nevertheless reached at least 413 s with `operator "CT"`, MCC 460 / MNC 11 and radio 8 (LTE):

```text
cell: so far 10351 packets to the modem, 34087 from it; dropped 0 out, 0 in;
      IPA: to the modem 10351 packets (729535 bytes, 0 dropped),
      from it 34087 (46606022 bytes), ... RX event 0x1dcc0b0 DB 0x1dcc0a0 DDR RP 0x201dcc0b0
net: en1 so far 10358 frames sent (875401 bytes), 26054 received (35591430 bytes)
```

There was no `GSI_EVT_RING_EMPTY_ERR`, no `ipa_hal.c:7646` assert, and no modem give-up through the end
of the captured data. CT IPv4 is therefore not merely working for seconds: it remained up for more
than six minutes and carried tens of megabytes. The earlier `203404` crash was not a deterministic
property of CT traffic. The event-ring fix remains to be validated for headroom, but it is not required
for this successful run.

The event-ring-fix kernel `398a544e...` was then tried as `logs/205811-run.log`. It failed during IPA
initialization, not during data: the modem answered the host requests (`0x20`, `0x35`, `0x27`) and then
gave up at 146.4 s with the same `ipa_hal.c:7646` assert. The AP crash latch was skipped because the
data path was never ready. Programming the 16 KiB page as a 1024-event ring is therefore rejected by
this GSI/modem combination. Both event-ring changes were reverted; the 64-entry ring and last-processed
doorbell are restored. The working reference remains the reassert-only kernel that produced the
six-minute CT run.

After the revert the source was rebuilt at 21:03 and run as `logs/210725-run.log`. It reached at least
423 s with `operator "CT"`, radio 8, `en1` 7358 frames sent / 20839 received (28,310,577 bytes) and
7548 sent / 20992 received (28,469,145 bytes) at 399 s, with no GSI error or modem give-up. Android
was recovered with `sys.boot_completed=1`. Rebuilt kernel SHA-256
`801a77265313b078a996c7526d878841a1f5b7d40c079b79690461e7e0ebc4ea` (16,162,648 bytes; the hash
differs from `a6dff59e...` because every link embeds a fresh build stamp, while the event-ring code
is byte-for-byte the reverted, proven path). CT data is now reproducibly stable across two runs.

## 2026-12-01 21:31: CT IMS Profile 2 fails after mux/family; Start does not yield a handle

`logs/212626-run.log` ran the isolated IMS-PDN checkpoint with a persistent IMS keepalive line. The
last state before the modem gave way at 200.8 s was:

```text
mpss: ims keepalive: ready 0 failed 1 bound 1 family 1 handle 0 mcfg 1 ip "" pcscf ""
ipa: crash latch (...): GSI status 0x1 error log 0x3205000
    (code 5 type 3 EE 0 index 4 args 0)
ipa_hal.c:7646:IPA Assert: status == GSI_STATUS_SUCCESS failed
```

Thus CT IMS reaches all preconditions: MCFG observed, WDS mux 2 bound, IP-family set. The Profile 2
Start either was refused or timed out; no handle, address or P-CSCF followed. `logs/211712-run.log`
(no keepalive diagnostic) completed cleanly to 431 s, so the failure is not deterministic per boot.
The next kernel keeps `result`, `error`, `pending` and `start-pending` in the persistent line to tell a
carrier refusal from a Start timeout/modem crash. The IPA GSI latch is the same common EV4 empty-ring
symptom seen with data traffic, not a new IMS-specific register fault.

`logs/213619-run.log` made the Start response explicit:

```text
mpss: ims keepalive: ... bound 1 family 1 handle 0 mcfg 1
    result 1 error 14 ... pending 0 start-pending 0 ip "" pcscf ""
```

QMI `result=1` is failure and `error=14` is `CALL_FAILED`: the request was accepted and reached a call
attempt, but the network/modem call setup failed. It is not a malformed request, missing profile, or a
timeout. The next kernel persists call-end and verbose reasons (`call-end`, `verbose type/reason`) so
the carrier cause (for example no service, PDP-type mismatch, or PDN throttling) is visible. Note that
QMI Set IP Family uses 4=IPv4, 6=IPv6, 8=unspecified; value 2 is not valid and was not sent.

`logs/214541-run.log` then supplied the verbose cause:

```text
mpss: ims keepalive: ... result 1 error 14 call-end 1 verbose 2/208
```

`call-end 1` is generic-unspecified and `verbose 2/208` is
`QMI_WDS_VERBOSE_CALL_END_REASON_INTERNAL_PDN_IPV4_CALL_DISALLOWED`. This is the same 208 result seen
earlier with the CMCC card (`061228`), not a malformed request or a QMAP problem. The request reaches
the modem's PDN policy and is explicitly disallowed. The next checkpoint adds `modem_pdc_query=1` and
prints the active PDC MCFG and description in the persistent line, to determine whether a CT SIM is
still running the CMCC MCFG variant. A CT VoLTE MCFG (`VoLTE_OpenMkt` or `hVoLTE_OpenMkt`) would be the
required carrier configuration if the active one is CMCC.

`logs/215500-run.log` reran with `modem_pdc_query=1`; the persistent line still reported
`result 1 error 14 call-end 1 verbose 2/208`, but `pdc "" ()`: the PDC selected-config query never
produced a result on this CT boot. Therefore this run confirms the carrier-policy 208 refusal but does
not establish whether the active MCFG is CMCC or CT. The next step is to make PDC readiness observable
(port/service/pending) or read the active configuration from Android before attempting any PDC change.

A read-only Android check on the same CT SIM gives the authoritative selection:

```text
[persist.radio.mbn_sw_sub0]: [NV#71546=7;hVoLTE_OPNMKT_CT(0x0A0113F9)]
```

So Android uses software MCFG index 7, `hVoLTE_OPNMKT_CT`, configuration ID `0x0A0113F9`. This is a CT
VoLTE-capable MCFG and matches the offline `hVoLTE_OpenMkt` row. The remaining question is whether HakiOS
boots with the same selection. The PDC diagnostic now prints port availability, port number, pending
message and done state alongside the active MCFG. Kernel SHA-256
`f0edc68e2fc1f4e2ccaf115133b205d89c286a70ce500a561039f4a56535f6d3`.

`logs/220513-run.log` shows that diagnosis:

```text
ims keepalive: ... verbose 2/208 ...
    pdc-port 1 num 26 pending 0x22 done 0 active "" desc ""
```

The PDC service and port exist (node/port 26), and the GET_SELECTED request (`0x22`) was issued, but
it never completes (`done 0`) and no active MCFG arrives. On CT the modem does not answer this PDC
read, so HakiOS cannot verify whether it selected the same index-7 `hVoLTE_OPNMKT_CT` config Android
uses. The 208 carrier-policy refusal is confirmed; the MCFG-selection question remains open rather than
resolved. No further PDC write or MCFG switch is attempted without that evidence.

`logs/222026-run.log` resolved the MCFG question with a 5-second GET_SELECTED retry and persistent MCFG
input name. The PDC query completed:

```text
pdc-port 1 num 26 pending 0x28 done 1
active "2a2c677343c6c3051589e8458d9255bd15f608bc"
desc "hVoLTE_OPNMKT_CT"
mcfg-name "/readwrite/mcfg.tmp"
```

HakiOS is therefore running the CT VoLTE MCFG, the same `hVoLTE_OPNMKT_CT` selection Android reports.
The MCFG-selection hypothesis is ruled out. CT IMS still returns `error 14`, `call-end 1`, `verbose
2/208` (`PDN_IPV4_CALL_DISALLOWED`) with this correct configuration. The next discriminator is an
explicit IPv6 IMS family request (`modem_ims_family=6`), which does not require a rebuild.

`logs/222935-run.log` accepted the IPv6 family (`family 1`) but Start still returned `error 14`,
`call-end 1`, `verbose 9/1` (`IPv6 prefix unavailable`). Both address families fail with the correct
CT VoLTE MCFG. The Android baseline was fully registered on NR SA with a non-empty operator; HakiOS
attempted the IMS Start while `operator ""` and the RAT was still settling (`radio 12`, later `radio 8`).
The next discriminator is therefore timing/RAT, not MCFG: delay the isolated IMS PDN until the operator
name is non-empty and the serving RAT/registration has been stable for a bounded interval, then retry
once with the profile-driven family.
