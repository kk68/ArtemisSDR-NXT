# ANAN PureSignal (host-side, WDSP calcc)

Status: first live run 2026-09-14 on 40 m LSB into the dummy load: PS armed on 2TONE, the feedback level reached the window and "Correct" came on.
Everything below the "Bench procedure" heading is what the first live run
must confirm. Operator: KK68, ANAN-7000DLE MkII, Protocol 2 gateware 2.2.x.

## What it is

PureSignal is adaptive predistortion. While keyed, the radio streams two
signals back to the host at 192 kHz: the **exciter reference** (what the DUC
transmitted, the DAC loopback on ADC index 2) and the **PA feedback** (the
amplifier's output through the Alex directional coupler, on ADC0 behind the
PureSignal relay). WDSP's calibrator (`calcc.c`) compares them, fits the
amplifier's AM/AM and AM/PM distortion, and writes the inverse into the TX
channel's `iqc` block, which then predistorts every sample before the DUC.
The calibrator is created inside every TXA channel (`TXA.c create_calcc`),
so the host only feeds it and drives its control bits.

## Wire contract (Thetis console.cs:8265-8274, pihpsdr new_protocol.c)

While keyed with PureSignal on, the Rx-specific packet changes to:

| field | value | where |
|---|---|---|
| DDC enable | DDC0 on (DDC2 stays on for the receiver) | byte 7 |
| DDC1 synced into DDC0 | 0x02 | byte 1363 |
| DDC0 / DDC1 rate | 192 kHz, 24 bit | bytes 17.. / 23.. |
| DDC0 ADC | ADC0 (PA feedback) | adcCtrl1 bits 1:0 |
| DDC1 ADC | index 2 (exciter loopback) | adcCtrl1 bits 3:2 = 10 |

The high-priority packet tunes DDC0 and DDC1 to the TX frequency while PTT
is on (already in the codec since A1), and carries the **feedback
attenuation** on ADC0 (byte 1443) instead of the 31 dB park; the TX-specific
packet carries the same value in byte 59 so the gateware applies it on PTT.
ADC1 stays parked at 31 dB.

DDC0's packets then interleave the two streams sample by sample; the client
splits them (`deinterleaveSyncStreams`) and hands (reference = DDC1,
feedback = DDC0) to the backend, which converts to doubles and calls
`pscc(txChannel, pairs, reference, feedback)`. Unkeying restores the normal
DDC set.

## Control (pihpsdr transmitter.c / ps_menu.c, Thetis puresignal.cs)

| action | WDSP call |
|---|---|
| enable | `SetPSFeedbackRate(192000)`, `SetPSHWPeak(0.2899)`, `SetPSRunCal(1)`, then `SetPSControl(0,0,autoCal,0)` |
| auto calibrate | `SetPSControl(0,0,1,0)` (continuous) |
| single calibration | `SetPSControl(0,1,0,0)` |
| reset (drop the correction) | `SetPSControl(1,0,0,0)` |
| keyed / unkeyed | `SetPSMox(1 / 0)` |
| disable | `SetPSRunCal(0)`, `SetPSControl(1,0,0,0)` |

`0.2899` is the hardware peak for the Orion MkII family (pihpsdr
`ps_setpk` for NEW_PROTOCOL non-Saturn; Thetis and Lyra use the same).

Status every 250 ms from `GetPSInfo`: `info[4]` is the feedback level
(`256 * hw_scale / rx_scale`), `info[14]` "correcting", `info[15]` the
calibrator state (0 reset, 1 wait, 2 mox delay, ... turn-on). pihpsdr's
feedback colouring: red below 90, yellow to 128, green to 181, blue above.
Auto feedback attenuation keeps `info[4]` inside 140..165 by stepping ADC0's
keyed attenuation once a second, `20 log10(level / 152)` dB at a time,
0..31 dB, remembered per band.

## Where things live

- `WdspChannel::pureSignal*` — the WDSP wrappers (TX channels only).
- `AnanClient::setPureSignalActive / setPureSignalFeedbackAtt /
  setPureSignalPairHandler` — the wire side.
- `AnanBackend::pureSignalArm / pureSignalDisarm / feedPureSignal /
  onPureSignalTick` — session hooks (`prepareAndFlush` arms before PTT,
  `stopDrainAndFlush` disarms after PTT off; TUNE never arms, a carrier gives
  the calibrator nothing to fit).
- Verbs: `anan.pureSignal {enabled, autoCal, autoAtt, feedbackAttDb,
  action: calibrate | reset}` and `anan.pureSignalQuery`; the status map is
  also emitted unsolicited under request id `0x50530001` while enabled.
- Persistence: `ext.pureSignal {enabled, autoCal, autoAtt, attByBand}`
  (TxSetpoints domain).
- Radio Setup → PureSignal page (ANAN only).

## Bench procedure (first live run)

Dummy load or a well-matched antenna, LP-500 in line, SSB with a two-tone
or voice, RF Power at a level the 40 m curve already covers.

1. Radio Setup → PureSignal: Enable on, Auto calibrate on, Auto feedback
   attenuation on. Feedback attenuation starts at 31 dB.
2. Key MOX and speak or feed two-tone. Watch the feedback level: it should
   climb into the green window within a few seconds as the attenuation
   steps down. If it stays red at 0 dB attenuation, the feedback path is
   not reaching ADC0 (Alex PS relay or ADC assignment) and the session log
   lines "PureSignal: feedback level ..." plus the keyed packet log are the
   evidence to bring back.
3. "Correcting" should turn on after the first fit (a few seconds keyed).
   The 3rd-order products on the SunSDR's panadapter, listening on the
   other antenna, should drop by 20 to 30 dB.
4. Unkey, key again: the correction must persist (no reset on unkey).
5. Change band: the feedback attenuation follows its per-band memory.

## Everyday controls (TX Controls, Thetis layout)

- **PS**: the enable toggle, same state as the Setup page.
- **2TONE**: keys the radio through the normal TUNE session with WDSP's
  output generator (700 + 1900 Hz, 0.49 each) in place of the microphone,
  at Tune Pwr. The generator sits after the mic chain and before the
  PureSignal corrector (TXA.c:575-579), so a calibration fits against it
  exactly as against speech; the pacer drives the DSP with silence to make
  packets. PS arms on a two-tone TUNE, never on a carrier TUNE. The
  generator is after the modulator, so its +f tones would radiate above the
  carrier in every mode; the backend negates them on LSB / CWL / DIGL
  (pihpsdr `tx_set_twotone`), which the first live run on 40 m LSB proved
  necessary (the pair sat at +700 / +1900 Hz).
- **FB / Correct badge**: pihpsdr's feedback colouring (red, yellow, green,
  blue) with the level while fitting, "FB n low drive" when the DUC peak
  stays under half scale while keyed, "Correct n dB" (the settled feedback
  attenuation, Thetis' S-ATT) while a fit is applied, "PS off" when
  disabled. The tooltip carries band, level, attenuation and the TX peak.
  Low drive is the usual reason MOX never shows "Correct": calcc sorts
  samples into 16 amplitude buckets up to the hardware peak and only fits
  once every bucket is full, so speech 15 dB below full scale (the live
  2026-09-15 log: MOX peaks 1 W against 2TONE's 15 W at less drive) never
  completes a collection. Raise the mic / PC audio gain until speech peaks
  reach the power Tune Pwr gives.
- The pan shows the transmitted spectrum while keyed (the outgoing DUC IQ,
  parked at its carrier-relative frequencies on the receive viewport). The
  tap is after the corrector, so once "Correct" is on it shows the
  predistorted drive: the tones plus the inverse-distortion comb WDSP adds
  to cancel the PA. Thetis siphons before the corrector (clean tones) and
  can show the PA feedback instead ("Display PS-RX and PS-TX spectra");
  showing the feedback here is the candidate next step. Calibrator settings
  follow Thetis / pihpsdr: 0.2 s MOX wait, no CAL wait, no amp delay.

## Not done yet

- PureSignal on TUNE (single carrier): intentionally off.
- Thetis' "PS-A" TX antenna / RX2 grounding variants: the codec already
  sets the MkII PS bits on MOX (Alex0 bit 18, Alex1 bit 18 and bit 8).
- 2TONE's tone frequencies and level are fixed (700 / 1900 Hz, 0.49 each);
  Thetis lets you set them.
