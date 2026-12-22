# Mars cellular bring-up — Trial 50 patch archive (2026-12-23)

This directory preserves changes used in the bounded, RAM-only Mars experiments that produced the
first observed LTE registration through Hakios. It is a research archive, not a supported cellular
package. The patches are provided for review and continuation; they are not merged into the default
build by this release.

## Observed result

In the Trial 50/51 records, the unmodified platform `CommCenter` connected through the native
Qualcomm QBB bridge to the modem. The bounded diagnostic output included:

- DMS mode `0` (`ONLINE`) and NAS `reg=1` (`REGISTERED`), `ps=1` (`PS_ATTACHED`), `net=2` (3GPP)
  and `r0=8` (LTE);
- modem file requests served during bring-up, including the MCFG transfer path;
- the native bridge reporting a link with dozens of QMI clients and no observed reset in the
  recorded window.

These are observations from short experiments (a 120-second run window in the final trials), not a
claim of a stable all-day connection. Reported network-access technology is not proof that a
cellular data session had an IP address or that browsing worked. No stable carrier-name/signal
display, mobile internet, VoLTE, SMS, voice-call, eSIM or voice-audio acceptance is claimed here.
After the bounded run, the phone was returned to Android.

The trial kernel is published separately on the `v0.6-mars-preview` GitHub Release as an optional
diagnostic object. Its SHA-256 is
`fb35dd7f0ce238e67b1790f85f5ea5f2fbce1c33624002e89d60580f3fa0f23a` and its uncompressed size is
16,525,648 bytes. The root APFS, resident Darwin system, loader and factory modem data used with it
are **not** in this repository or the release. The diagnostic kernel needs that particular RAM
test setup and matching factory inputs; it is not a `boot.img`, an installer, or a standalone fix
for stock Android or a stock Hakios installation.

## What the patches change

The names `01`–`06` are ordering labels for review, not one command that automatically applies all
six changes to every source tree.

| Patch | File for review | Change |
| --- | --- | --- |
| `01-qbb-transport-h.patch` | `bsd/dev/hakios.mars_qbb_transport.h` | Grow the bridged-port table (`64` to `128`) and COACHZ service capacity (`7` to `15`). |
| `02-qbb-transport-c.patch` | `bsd/dev/hakios.mars_qbb_transport.c` | Register additional upstream QMI services: DMS, WMS, VOICE, CAT, PBM, LOC, COEX and DSD alongside the services already present in the experimental transport. |
| `03-qbb-qmux-dev-h.patch` | `bsd/dev/hakios.mars_qbb_upstream_qmux.h` | Increase the client limit for the experimental QMUX path (`64` to `128`). |
| `04-qbb-qmux-kernel-h.patch` | `iokit/Kernel/hakios.mars_qbb_upstream_qmux.h` | Keep the kernel-side copy of that client limit in sync. |
| `05-mpss-qrtr-and-fw-fallback.patch` | `bsd/dev/hakios.mpss.c` | Grow the native QRTR port table (`32` to `160`); if modem firmware cannot be resolved through `/fw/`, retry through `/redwood/fw/`. The fallback was significant for loading downstream-style firmware/data from the system layout used by this experiment. |
| `06-init-mav17-ram-bindfs.patch` | `userland/src/init.c` | In the RAM experiment, bind the experimental Mav17 preboot source read-only into the firmware lookup path before RAM/flash initialization and record the result in `/private/var/run/hakios-mav17-mount.txt`. |

The listed limits and service IDs are implementation facts of this experiment, not a general QMI
specification. Several additions are explicitly for future messaging, calling or carrier features
and do not by themselves implement those end-user features. The `/redwood/fw/` fallback and the
preboot source path are specific to this bring-up layout.

## Relationship to the diagnostic kernel

These files are selected review diffs extracted from the experimental source used during the
bring-up. The published diagnostic kernel was built from the full experimental tree with its
diagnostic instrumentation and earlier follow-up changes. **The six patches are not a complete
recipe for reproducing that binary byte-for-byte, and the binary is not a substitute for merging or
reviewing these changes.** No generated firmware, Apple binaries, profiles, tokens or device
identifiers are included.

The archive is intentionally limited to source-level patches and documentation. Installing or
persisting any part of it on a phone is outside this release.

## Still open

- stable mobile internet: `pdp_ip*` session, IP/DNS/routing and actual traffic beyond registration
  and attachment;
- carrier configuration and stable stock status-bar/service presentation;
- eSIM and carrier activation review;
- SMS, voice calls, VoLTE/IMS and voice audio;
- longer-duration reliability, recovery after modem resets/radio changes, and a supported way to
  integrate the experiment rather than depending on a RAM-only harness.
