# The panel, and the 120 Hz that the link is not being told about

The DSI timing engine reports itself off, and the panel refreshes 61 times a second while the
window server makes frames at 120 (`MiniIOMobileFramebuffer: the panel: DSI interface's timing
engine OFF, 61 refreshes in one second`, `fb_measure=1`, `logs/052511-run.log`). Half of every
frame made is never shown. This file records what the panel is, which took a round trip through
Android to find out, and what a driver still has to do with it.

## The panel is named, and it is not in any partition we can read as a device tree

`ro.boot.oled_panel_id` on the Android side answers it in one line:

```
[ro.boot.oled_panel_id]: [K2_0A_MP]
```

K2, revision 0A, mass production. The vendor kernel has it as
`arch/arm64/boot/dts/vendor/qcom/display/dsi-panel-k2-38-08-0a-mp-dsc-cmd.dtsi` (2,707 lines),
and its own name for itself is `"xiaomi 38 08 0a cmd mode dsc dsi panel"` -- the same string the
overlays in `dtbo_a` carry, which is why the overlays looked like they might be it. They are not:
none of their `display-timings` is 1440x3200, they are 1440x2880, 1080x2400 and 720x1920. The
base device tree (`devices/mars/prebuilt/device-tree.dtb`, the same 3,230,841 bytes that sit in
`vendor_boot.img`) has no display node at all, and neither does the vendor kernel's `mars-*` set:
its `&sde_dsi` still points at `dsi_prim_sim_vid`, the simulated panel. The panel chosen for this
unit is read from the panel's own OTP at boot and the matching definition is picked by name.

## What that definition says

| | |
|---|---|
| type | `dsi_cmd_mode` (command mode, TE driven), not video mode |
| size | 1440 x 3200, 71 mm x 158 mm |
| bpp | 30, `rgb_swap_rgb`, DSC on |
| DSC | 720 x 50 slices, 2 slices per packet, 10 bits per component, 8 bits per pixel, block prediction |
| lanes | 4, `lane_map_0123`, D-PHY, `dsi-ctrl-num` 0 / `dsi-phy-num` 0 |
| traffic | `burst_mode`, `dma-trigger` software, `tx-eot-append`, `lp11-init` |
| TE | `te-pin-select` 1, `te-dcs-command` 1, `te-check-enable`, `te-using-te-pin` |
| write memory | start 0x2c, continue 0x3c |
| reset | `<0 10>, <1 10>` (low 10 ms, high 10 ms) |
| timings | three: 120 Hz, 60 Hz and 90 Hz, all at 1,360,000,000 Hz link clock |

The 120 Hz entry's timing (`timing@0`):

```
h-front-porch 32, h-back-porch 32, h-pulse-width 32, h-sync-skew 0
v-back-porch 32, v-front-porch 24, v-pulse-width 24
panel-clockrate 1360000000, mdp-transfer-time-us 6800
```

Switching the panel to 120 Hz is this, and nothing else (`timing@0`'s
`qcom,mdss-dsi-timing-switch-command`, in `dsi_lp_mode`):

```
15 00 00 00 00 00 02 60 08          /* DCS short write: 0x60 = 0x08 */
39 00 00 00 00 00 03 F0 5A 5A       /* manufacturer page unlock */
39 00 00 00 00 00 03 FC 5A 5A
15 00 00 00 00 00 02 B0 55
15 00 00 00 00 00 02 D1 0E
15 00 00 00 00 00 02 F7 07
39 00 00 00 00 00 03 FC A5 A5       /* lock again */
39 01 00 00 00 00 03 F0 A5 A5
```

The 60 Hz and 90 Hz entries are the same shape with a different 0x60 value, and each timing also
carries its own `qcom,mdss-dsi-on-command` -- the long one, starting with `15 01 ... 02 9D 01`
(compression enable) and a 0x81-byte `9E` write that is the DSC PPS byte for byte -- plus
`nolp-command` for coming out of panel sleep.

## What a driver still has to do

HakiOS has no DSI path at all: `drivers/` has no `dsi` driver, and `mdss` appears in it only in
comments. The panel link is being driven by whatever the bootloader left running, which is why the
timing engine reads as off while frames go out. Reaching 120 Hz therefore means writing the
sending side -- the DSI controller's packet path, the PHY's lane timing at the two clock rates,
DSC configuration in the encoder, and a TE callback so the commit happens on the panel's own
vblank -- not flipping a flag. The sequences above are what that driver sends; they are not the
driver.

`xnuloader/loader.c` does touch the display, but only the framebuffer the bootloader hands over;
it never speaks DSI.
