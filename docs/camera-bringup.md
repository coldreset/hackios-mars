# Bringing the cameras up on the phone

`devices/mars/camera.md` says what the four sensors are and where every number came from. This page
is the other half: what to do at the phone, in what order, and what the console should say at each
step. Nothing here has run on the phone yet -- `cam=1` has, once, on 2026-12-03, and it is the only
step with a recorded answer.

## Build and start

The register tables and the colour tuning are made at build time from `../fw-camera`, so there is
no switch to set -- if `fw-camera/` has the four `com.qti.sensormodule.hakios_*.bin` and the
`com.qti.tuned.hakios_*.bin` beside them, the image carries `fw/camera-<sensor>.tab` and
`fw/camera-<sensor>.isp`:

```
ls ../fw-camera/          # 4 sensormodule + 1 tuned, ~17 MB
./userland/build.sh
# build.sh: fw/: ... files from ../fw-*: ... camera ...
```

The driver is `drivers/camera/hakios.camera_mars.c`, `CONFIG_HAKIOS_CAMERA_MARS=y`, and the map
entry is `drivers/map`: `camera   bsd/dev/hakios.camera_mars.c`.

Add the boot argument to the command line (`kernel.args`), then boot as usual:

```
cam=1
# or, with cam=2 and up, pick the sensor:
cam=2 cam_sensor=front
```

`cam_sensor=` is `wide` (the default), `front`, `ultra` or `tele`.

## cam=1 -- a look, reading only

Nothing is written and no rail is switched. Four lines are expected, and their numbers are the
answer to three questions the driver could not settle from the files (see `camera.md`, "Not
verified"):

```
camera: GCC: camera AHB 0x..., camera XO 0x...
camera: camcc: titan top GDSC 0x...; the sensor's MCLK RCG cmd 0x... cfg 0x... m 0x... n 0x... d 0x..., branch 0x...
camera: gpio101 (mclk): function 1, pull 0, 4 mA, ...
camera: gpio16 (reset): ... reads ...
```

Read them like this:

| what | where it comes from | what is expected | if it is not |
|---|---|---|---|
| `GCC: camera AHB` | `gcc + 0x26004` | a running branch, bit 0 set | the offset is Yupik's, not Lahaina's -- do not go on, the rest of the clock tree is suspect too |
| `camcc: titan top GDSC` | `camcc + 0xc194` | `0x...1` (enabled) or `0x...0` (off but not collapsed) | an all-ones or an all-zeros read means the offset is wrong (Lahaina's `camcc-lahaina.c` has no GDSC table, so this one was never checked against a file) |
| `MCLK RCG cmd/cfg` | `camcc + 0xe01c` (the cmd register; its cfg is the word beside it) | `cmd` has `0x1` (enable) once `cam=2` sets it; at `cam=1` it is whatever Android left | -- |
| `gpio101 (mclk)` | TLMM `0x0f000000 + 101*0x1000` | function 1 (`cam_mclk`), 4 mA | the TLMM base is wrong: it is `0x0f000000` here, `0x0f100000` on Yupik |

If `cam=1` prints `camera: the PM8008i is held in reset`, the phone is where Android left it and
`cam=2` will let it out; if it prints `camera: the PM8008i answers: revision ...`, the camera rail
was already up and the driver reads the LDOs as they are.

## cam=2 -- power it up, read the chip ID, power it down

```
camera: the PM8350C's GPIO 3 ...
camera: the PM8008i answers: revision xx xx xx xx
camera: PM8008i LDO2 on at 1050 mV (status ...)
camera: gpio66 high: the fixed 2.8 V regulator on
camera: PM8008i LDO6 on at 1800 mV (status ...)
camera: MCLK on at 19.200 MHz (RCG cfg ..., branch ...)
camera: the wide sensor powered up (N steps)
camera: the wide sensor's chip ID: 0x08e2 (as expected)
camera: powered down
```

The chip IDs the driver wants, per sensor:

| `cam_sensor=` | sensor | slave | register | expected |
|---|---|---|---|---|
| `wide` | S5KGN2 | `0x20` | `0x0000`, 16-bit | `0x08e2` |
| `front` | S5K3T2 | `0x20` | `0x0000`, 16-bit | `0x3142` |
| `ultra` | OV13B10 | `0x20` | `0x300b`, 8-bit | `0x0d42` |
| `tele` | OV08A10 | `0x6c` | `0x300b`, 8-bit | `0x0841` |

What the failures mean, in the order they happen:

| the line | what it says | what to look at |
|---|---|---|
| `the PM8008i does not answer` | the I2C on GPIO 4/5 is not the PM8008i's, or its reset (PM8350C GPIO 3) is still low | `cam=1`'s `revision` line; the PM8350C is at `0x...` on the same bus |
| `PM8008i LDO2 not ready (status ...)` | the LDO did not come up in time, or reports over-current | the status bits: `0x80` set is over-current, and the driver stops there |
| `the titan top power domain does not come on` | the GDSC offset `0xc194` is wrong | the value printed is the raw read; compare with `0x...1` |
| `the wide sensor does not answer at 0x20` | the sensor is unpowered, out of reset, or the CCI pins are wrong | the power sequence's `N steps` line: it prints after every step |
| `the wide sensor's chip ID: 0x....(not expected)` | it answered, but the wrong part is on the bus | the number is printed; `camera_ov13b10` and `camera_s5k3t2` are `0x0d42`/`0x3142` |

`cam=2` writes nothing until every write is read back, and it powers everything down in the reverse
order at the end, so a failure leaves the phone as it was.

## cam=3 -- the CSID's test pattern, no sensor

This one brings the camera subsystem up without a sensor: the rails, camcc's PLL0, the clocks,
the SMMU's match register and context, CSID-lite 0 and IFE-lite 0 in RDI 0, then the test
generator writes a frame into the memory the loader handed over.

```
camera: camcc's PLL0 locked at 1200 MHz (mode ..., user_ctl ...)
camera: the RCG ... does not take its configuration   <- if this appears, stop
camera: RPMh took CX (...) position ... and MX (...) position ...
camera: the SMMU: scr0 ... (a stream nobody matches ...), N match registers free, ...
camera: TCS ... of the sequencer is busy (control ...)   <- if this appears, the RPMh is not ours to use
```

Then, on the host, `xl camera` reads the frame back and writes it as a PPM. A gradient or a set of
colour bars is a pass; a black frame is not (the CSID ran, the write did not).

## cam=4 -- the sensor's own frames

`cam=4` is `cam=3` plus the sensor: `cam=2`'s power-up, the sensor's mode table written through
the CCI, its CSIPHY lane configuration, and the same CSID/IFE path as `cam=3`. `xl camera` again.

Expect `the wide sensor's chip ID: 0x08e2 (as expected)` before any frame. If the frame is black
but the chip ID was right, the CSIPHY lane mapping (`sensors[]`'s `lane_assign`, `csiphy_sd`) is
the first suspect.

## After it works

`devices/mars/device.conf` says `camera partial`; it becomes `works` when a phone run has produced
a frame. `docs/devices/mars.md` and the README's status table are generated from that file
(`tools/docs-gen.py`), so change the one line and regenerate.

## cam=5 -- the frames for Darwin

`cam=5` adds `/dev/hakios-camera` for the Darwin side. `hakios_media_init`
(`libhakios.media.dylib`, injected into `mediaserverd` from the
`/etc/inject.conf` line `libhakios.media.dylib mediaserverd`) serves the camera
from `camera_device.c` over that device. The loader adds `/arm-io/isp` with
`camera-rear=1` so MobileGestalt reports the two cameras and SpringBoard shows
Camera.app.

Frames: the Darwin session rotates the capture ring at `WM0_DONE` (not
`RDI0_SOF`: on this IFE `IFESTATUS1` stays 0), writing a fresh `WM0_IMAGE_ADDR`
for each frame. The frame header carries the sensor index (0 wide S5KGN2,
1 front S5K3T2, 2 ultra OV13B10, 3 tele OV08A10); a sensor switch is a
`HAKIOS_CAMERA_SENSOR` write.

The root image needs the full launchd job set (`REST=1 ... ./build.sh`); without
`nanoregistryd`/`nanoregistrylaunchd`, `mediaserverd` stops after its HAL plugin
asks for `com.apple.nano.nanoregistry.paireddeviceregistry` and never answers
the first XPC.

Expected lines: `camera: the frames for Darwin: mode 0, 5184x3880, ...`;
`hakios: camera: frames of 5184x3880 from the kernel (the Back Camera)`;
`hakios: camera: frame 1: exposure ...`;
`hakios: camera: stream: a photograph asked for StillImageCaptureNow`;
`hakios: camera: the photograph is given (1 so far)`;
`hakios: mediaserverd: a photograph of 4032x3024 encoded in ... ms`.
`camera_avtest` lists the devices (`2 video device(s)`) and formats;
`rc.jobs.photo` drives the stock Camera.app through `rwtouch` and lists
`/private/var/mobile/Media/DCIM/100APPLE` with `vol_ls`.

Known gaps: `load_tuning` in `camera_device.c` still names the old redwood
sensors, so no colour matrix or lens shading is loaded and `tools/camtuning.py`
picks an identity CCM module; only wide and front are exposed to AVFoundation,
so Camera.app shows 1x only; night-mode/HDR bracketing, depth (portrait), audio
capture and 120 fps sensor modes are not there yet.
