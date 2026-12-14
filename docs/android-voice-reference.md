# What Android does on this phone: the call and the audio reference

Recorded on 2026-12-14 19:53 from the Xiaomi 11 Pro running MIUI V14.0.13.0.TKACNXM
(Android 13). Everything here was observed, not inferred. The capture is
`callcap/` in the session workspace (`and_call_capture.sh` reproduces it).

## The call

`am start -a android.intent.action.CALL -d tel:10086` was accepted;
`dumpsys telephony.registry` went from `mCallState=0` to `mCallState=2` (OFFHOOK).

- voice service: `mVoiceRegState=0(IN_SERVICE)`, `mDataRegState=0(IN_SERVICE)`,
  `mChannelNumber=627264`, `mOperatorAlphaLong=CHN-CT`, radio technology
  `20(NR_SA)` for both voice and data.
- `ImsPhoneCallTracker: MmTel Capabilities - [Voice: true Video: true UT: true SMS: true]`,
  `isVolteEnabled=true, isVowifiEnabled=false, isUtEnabled=true`,
  `voNrAvailable=false`.
- Timeline of the IMS PDN relative to registration:
  - 19:53:59.65  service state polling reports IN_SERVICE with operator CHN-CT
  - 19:54:05.31  `DNC-0 : onSetupDataNetwork: dataProfile=[ApnSetting] IMS, 3619, 46011, ims, …`
  - 19:54:05.33  `RILJ : [0][0343]> SETUP_DATA_CALL, reason=NORMAL, accessNetworkType=NGRAN, dataProfile=… IMS …`
  - 19:54:05.46  `DataCallResponse: cause=NONE(0x0) … linkStatus=2 … ifname=rmnet_data…`
  - → **the IMS PDN is set up after the phone is IN_SERVICE and the operator name is present**, about 6 s
    after the service state settles, and completes in ~0.15 s. This is the timing
    the HakiOS IMS gate is missing: Android does not start the isolated IMS PDN
    while `operator` is still empty.

## The voice path (DAPM widget_power, `callcap/008_widgets.txt`)

Downlink (speaker/receiver):

```
VoiceMMode1 Playback
  -> VOICEMMODE1_DL
  -> TERT_TDM_RX_0_Voice Mixer
  -> TERT_TDM_RX_0
Tertiary TDM0 Playback
  -> RCV AMP Playback / RCV ASPRX1 / RCV DSP RX1 Source / RCV Main AMP
```

Uplink (microphone):

```
VoiceMMode1 Capture
  -> VOICEMMODE1_UL
  -> VoiceMMode1_Tx Mixer
  -> TERT_TDM_TX_0
TX CDC DMA3 Capture -> TX_AIF1 Capture -> TX_AIF1 CAP -> TX_MIX / TX_SMIC_MUX -> TX_SWR_INPUT -> WCD_TX_OUTPUT
```

⇒ **the call audio on this phone uses the TERTIARY TDM DAI (`TERT_TDM_RX_0` /
`TERT_TDM_TX_0`), not a MI2S DAI and not the WCD codec.** The amplifiers are
fed from `Tertiary TDM0 Playback` (the `RCV AMP`/`RCV Main AMP` widgets are
the CS35L41 pair).

## Port formats (tinymix, while in the call)

| control | value |
|---|---|
| `TERT_TDM_RX_0 Format` / `SampleRate` / `Channels` | `S24_LE` / `KHZ_96` / `Two` |
| `TERT_TDM_TX_0 Format` / `SampleRate` / `Channels` | `S24_LE` / `KHZ_96` / `Two` |
| `Cirrus SP FBPort` | `TERT_MI2S_RX` |
| `TERT_MI2S_RX Format` / `SampleRate` | `S16_LE` / `KHZ_48` |

Playback (music) likewise goes `MultiMedia5 -> TERT_TDM_RX_0(96k S24) -> BE_OUT` per the
earlier DAPM trace; `TERT_MI2S_RX` has no powered widget.

## What this means for `drivers/audio/hakios.sound_mars.c`

The driver configures `TERT_MI2S_RX` (AFE port `0x1004`) at 48 kHz / 16-bit.
Android does not use that port for playback or voice at all. The `tert` pins
are the same (`qcom,tert-mi2s-gpios = <&tert_tdm_gpios>` in
`mars-audio-overlay.dtsi`), so the hardware is shared, but the DAI is a TDM
link at 96 kHz S24 with the amplifier on `Tertiary TDM0 Playback`.

Before changing anything: the driver's own log says `Darwin wrote 0 frames`
— iOS has not yet handed PCM to the HAL. But if the port is configured as
MI2S S16/48k while the amp is wired for TDM S24/96k, the amp will not hear valid
frames even after CoreAudio starts.
