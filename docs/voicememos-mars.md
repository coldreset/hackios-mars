# Voice Memos on Mars: stock app, service registration and microphone DMA

Status: 2026-12-21, Xiaomi 11 Pro (`mars`, SM8350) only. This page records what
was changed in this repository and distinguishes measurements from RAM trials
from the user's observations on the installed system. It is not a general
audio-quality claim or a promise for other devices.

## Result

The preinstalled Voice Memos application can start from SpringBoard, record
through its own interface, stop and play the new recording back. On the
installed HakiOS system the user recorded a 35-second memo, heard the new
recording played back without an error or a crash, rebooted normally, opened
Voice Memos again and found the same 35-second recording still present.

No replacement recorder, command-line recording probe or synthetic waveform is
part of the installed fix. The application is Apple's bundled Voice Memos from
the user's own system image. The fixes are in the service registration used
for the runtime system, the microphone and sound drivers, and the kernel I/O
mapping reserve.

## Why the original application exited

The isolated runtime root had a curated set of launch daemons but did not carry
the stock `com.apple.voicememod.plist`. The framework and its daemon binary
were present in the system image; the daemon was not being registered.

With the stock original kernel and a fresh data volume, VoiceMemos logged
repeated failed lookups for its own Mach service:

```
name = com.apple.voicememod.datastore.Cloud, requestor = VoiceMemos
```

It exited with `SIGABRT` about 21 seconds after launch. The kernel backtrace
led through Objective-C model initialization and `dispatch_once`, then into
the exception-termination path. The available console did not contain the
exception's reason string; the missing registration is established by the
controlled run with the service present, not by inventing that message.

Restoring the unmodified daemon property list registers:

- `com.apple.voicememod.datastore.Cloud`
- `com.apple.voicememod.xpc`
- `com.apple.aps.voicememod`

In the next isolated run, launchd started both VoiceMemos and `voicememod`
from the stock files. The application stayed in the foreground, showed its
Chinese welcome page, and later recorded 45.0 seconds of audio. A fresh boot
using the saved volume listed that recording as `00:44` at minute
granularity. This was a RAM trial with scripted input used as a test aid, not
the clean daily installation.

## Persistent boot and the I/O mapping reserve

On the persistent HakiOS candidate, the same application could get as far as
its recording list while the microphone bring-up failed inside `io_map` with
`KERN_NO_SPACE`. The permanent I/O mapping submap was sized at 8 MiB. The
Mars audio bring-up exhausted it before the microphone path was complete;
this was not a general shortage of physical RAM.

The exported kernel patch increases `IO_MAP_SIZE` in `osfmk/arm/io_map.c`
from 8 MiB to 64 MiB. No allocation-policy or hardware register change is
hidden in this constant. The RAM trial with the resulting kernel let the
original application open and draw its library, but a display timer alone is
not proof of capture: the kernel log reported `no memory the DSP can see` and
`BROKE OFF after 0.0 s`. That observation is why stream routing was addressed
separately below.

## Sharing the audio stream with the boot chain

The boot chain can leave the audio stream already translated and owned by an
SMMU context. On this route the driver's normal bypass setup found
`match register 11 covers the audio stream already` and correctly refused to
overwrite a mapping it did not own. The microphone callback consequently had
no DSP-visible buffer.

`drivers/audio/hakios.sound_mars.c` now has a narrow adoption path for that
already-configured stream. It saves the original SMR/S2CR settings, selects a
free audio context for its own buffer page tables, and restores the original
routing when the stream ends. It still refuses unrecognised mapping modes.
The speaker and microphone allocations in this driver are co-owned through
the reference-counted shared layout in `hakios.sound_shared.h`; they are not
arbitrary memory handed to the DSP.

The source used for the tested kernel is the version in this tree. The RAM
trial recorded non-zero raw samples from the first second onward, including
`rms 655, peak 6786` initially and further non-zero periods, with zero read
errors. It ended after 30.0 real seconds with zero frames discarded as too
late; the SMMU context was restored and the stock application persisted the
result. Exact short-term level figures are raw integer sample units from that
RAM trial, not a sound-pressure measurement or a claim about the persistent
recording's fidelity.

## Microphone and sound driver changes

The driver side is not a new audio framework. The changes retained here keep
the existing Hakios audio nodes and Apple-facing audio path:

- `hakios.mic.c` uses the fixed-capacity accounting in `hakios.mic_ring.h` and
  the wire-format definitions in `hakios.mic_wire.h` for the pull model. The
  ring admits full buffers without truncating them, accounts for the driver's
  own read headroom, and keeps the legacy tap limits separate from live
  capture limits. The MIC configuration depends on `ADSP`; the DSP memory
  bridge used by this Mars path is in the standard `audio.c` definitions.
- `hakios.sound_mars.c` and `hakios.sound_ring.h` keep the Mars playback ring
  and the shared DSP buffers under explicit ownership. The playback and
  microphone owners must release a shared allocation before it is reused.
- `drivers/map` exports the four small headers alongside the drivers.
  `xnu/hakios.patch` adds the I/O-map reserve change described above.

Only the source and dependency-free policy tests are committed. The packed
runtime root, APFS image, built kernel, stock property list and captured
screenshots are device/deployment artifacts and remain outside the repository.

## Checks and their limits

`tools/audio-test/run.sh` builds three host programs with the configured C
compiler and AddressSanitizer/UndefinedBehaviorSanitizer:

| check | result |
| --- | --- |
| `test_mic_ring.c`: admission, full reads, headroom, wraparound, limits | 89 checks, 0 failures |
| `test_mic_wire.c`: sample wire format and conversion edges | 168 checks, 0 failures |
| `test_sound_shared.c`: shared-block layout, ownership and release | 41 checks, 0 failures |

These are host-only policy tests. They do not exercise kernel concurrency,
real DMA, the DSP or the phone's microphone and cannot replace a device run.
The XNU export's I/O-map hunk was also checked against the pristine file in
isolation. A complete from-scratch kernel rebuild and bit-for-bit
reproduction were not part of this documentation/commit pass.

For the device behaviour, the evidence has two distinct levels:

1. **RAM trials with host capture.** Controlled original-app runs with the
   stock daemon registration established the startup difference and recorded
   45.0 seconds after stop was requested. The SMMU-adopt kernel run recorded
   non-zero samples, clean stop and saved volume generations. Earlier runs
   also showed why a timer or a saved file alone would not have been enough.
2. **Installed candidate with the user observing the phone.** The clean daily
   image was written only to `boot_b` through stock fastboot and activated.
   The host did not enumerate a debugging or screenshot interface afterwards;
   there is no host-captured persistent waveform log. The user reported the
   cold-boot desktop, opening the original icon and seeing existing memos,
   recording the new 35-second memo, playing it back as the just-recorded
   sound, and finding it after a normal reboot. Those are user observations
   of the actual stock UI, and are the acceptance basis for the installed
   system.

## Boundaries, rollback and test residue

- This result applies to the original Voice Memos path on this Mars. It does
  not quantify studio fidelity, microphone noise, long-duration soak
  behaviour, speech recognition or other apps.
- The data volume is not factory-clean. Earlier RAM and development runs left
  test entries, including audio saved from a capture attempt that produced
  no real samples and an unintended short test clip. They were deliberately
  preserved rather than silently deleting user-visible recordings. A new
  35-second entry was also created during installed-system acceptance.
- `boot_b` contains the accepted Mars candidate. `boot_a`, the stock Android
  backup and the earlier local HakiOS fallback image were not overwritten by
  this deployment. Rollback is an explicit later action using those retained
  artifacts; it is not automatic and was not exercised after final acceptance.
- The public source baseline is changed only by the commits on the preview
  branch. The original working checkout used for bring-up was not rewritten.

## v0.5 binary preview

The GitHub Release attaches the standalone Mars kernel as `hakios-kernel`,
SHA-256 `7d5f1b6fb0c59af82ca374c1c391e141be1a05181f7461bc8dc03cf14d4b44c1`.
That exact file was embedded in the candidate used for the RAM observations and
the installed-system acceptance above. The asset is a kernel for an existing
payload/image build workflow, not a boot image to flash directly and not a
complete installer.

The larger daily image is kept as a local deployment artifact. It embeds the
device-specific runtime root, the stock daemon registration and Apple's
resident user-space image. Those layers are not published in the repository or
release; supply them from your own compatible dump and follow the source
instructions. The attached kernel alone cannot restore a missing daemon
registration or create Darwin user space. The source tag, asset checksums and
the asset's own README are the authoritative description of what was published.
