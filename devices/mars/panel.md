# The panel, and why 120 Hz is not yet a small job

The DSI timing engine reports itself off, and the panel refreshes 61 times a second while the
window server makes frames at 120 (`MiniIOMobileFramebuffer: the panel: DSI interface's timing
engine OFF, 61 refreshes in one second`, `fb_measure=1`, `logs/052511-run.log`). Half of every
frame made is never shown. This file records what is known about the panel and what is missing
before that can change.

## What the phone's own overlay carries

`dtbo_a` (25,165,824 bytes, `dd` of `/dev/block/sde16`, split with a big-endian 7-word header:
`magic d7b7ab1e`, 37 entries) holds three panel families, and every one of them has a
`display-timings` list with a 120 Hz entry and the DCS sequence that switches to it:

| overlay | panel name | timings |
|---|---|---|
| 00, 02, 03, 10, 14, 22 | `sw43404 amoled cmd mode dsi boe panel with DSC` | 30, 40, 60, 90, 120, 144 |
| 01, 06, 20, 24, 31 | `r66451 amoled video mode dsi visionox panel with DSC` | 60, 90, 120, 144 |
| 09, 11, 12, 15, 27 | `nt36672e fhd plus 144Hz video panel` | 60, 90, 120, 144 |

A 120 Hz entry looks like this (`timing@4` of the sw43404 panel):

```
qcom,mdss-dsi-panel-framerate = <0x78>;
qcom,mdss-dsi-timing-switch-command = [39 00 00 00 00 00 02 ff 10
	39 00 00 00 00 00 02 fb 01
	39 00 00 00 00 00 02 c0 83
	...
	39 00 00 00 00 00 02 16 00 39 00 00 00 00 00 02 17 10
	39 00 00 00 00 00 02 ff 26 39 00 00 00 00 00 02 fb 01
	39 00 00 00 00 00 02 60 00 39 00 00 00 00 00 02 62 03
	15 00 00 00 00 00 02 ff 10
	05 01 00 00 00 00 01 28 05 01 00 00 00 00 01 29];
```

Those are `0x39` (DCS long write), `0x15` (short write) and `0x05` (short write, no parameter)
packets with their wait counts -- the exact form a driver would put on the panel link.

## What is missing

None of the three is this phone's panel: their modes are 1440x2880, 1080x2400 and 720x1920, and
mars's is 1440x3200. The vendor kernel's 179 `arch/arm64/boot/dts/vendor/qcom/display/*.dtsi` are
named by panel code, not by phone (k1, k2, k9, l9, m20, sw43404, r66451, nt36672e, ...), and the
`mars-*` files in that tree carry no display node at all -- its `&sde_dsi` still points at
`dsi_prim_sim_vid`, the simulated panel.

So the panel in this unit still has no name here, and the sequence above cannot be used until it
does: sending another panel's timing switch to the wrong panel is how a panel gets left in a state
only a power cycle clears.

## The one cheap way to get the name

The phone's Android reads the panel at boot and says so in `dmesg`:

```
su -c 'dmesg | grep -i -e panel -e dsi'
```

That needs `boot_a` back on Android; `boot-magisk.img` (201,326,592 bytes, md5
`2f7b188435607fbb7eda8b8445dd72e3`) is the backup to flash, and the loader image to go back to
HakiOS is `C:\xnu3.img`. With the name in hand, the matching vendor `.dtsi` gives the display
timings, the on/off and timing-switch sequences, and the 120 Hz entry to switch to.
