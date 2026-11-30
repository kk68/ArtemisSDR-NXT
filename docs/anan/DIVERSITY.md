# ANAN diversity receive

Status: live on the bench 2026-09-15 (KK68, ANAN-7000DLE MkII, second
antenna on RX2 IN): the pair streams, the combiner nulls, DIV and the panel
behave as described.

## What it is

Two antennas on one frequency, one per ADC, combined in software so their
amplitude and phase difference cancels a noise source or steers a null. The
same radio-side mechanism as PureSignal's feedback pair, pointed at the
receiver instead of the exciter.

## Wire (Thetis console.cs:8232-8240, pihpsdr new_protocol.c:1425-1442)

While diversity is on and the radio is not keyed with PureSignal:

| field | value |
|---|---|
| DDC enable | DDC0 on, DDC2 (the normal slice A stream) off |
| DDC1 synced into DDC0 | byte 1363 = 0x02 |
| DDC0 / DDC1 rate | the slice rate (our fixed 384 kHz) |
| DDC0 ADC | ADC0 (ANT1..3 through Alex) |
| DDC1 ADC | ADC1 (RX2 IN, the EXT input; cntrl1 bits 3:2 = 01) |
| DDC0 / DDC1 frequency | the receiver's; both follow every retune |
| Alex1 band-pass | ADC1's own, from the receiver's band |

DDC0's packets interleave the two streams sample by sample; the client
splits them (`deinterleaveSyncStreams`) and hands (ADC0, ADC1) pairs to the
backend. PureSignal owns the pair while keyed; the disarm on unkey
recomputes the assignment with diversity back in (pihpsdr: "we do not use
the diversity mixer upon transmitting").

## Combiner (pihpsdr receiver.c rx_add_div_iq_samples, radio_calc_div_params)

```
amplitude = 10^(gain_dB / 20);  c = amplitude * cos(phase);  s = amplitude * sin(phase)
out = ref + (c * I_other - s * Q_other, s * I_other + c * Q_other)
```

`combineDiversity` in AnanProtocol; the backend runs it on the receive
thread and feeds the result down the normal receive DSP. Gain -27..+27 dB,
phase -180..180 degrees, reference ADC0 or ADC1 (Thetis' Merc1/Merc2). Thetis
uses WDSP's divEXT rotator with the same math.

## Controls

- Verbs: `anan.diversity {enabled, gainDb, phaseDeg, reference}` (every
  field optional) and `anan.diversityQuery`; the status map also goes out
  unsolicited under request id `0x44490001` on every change.
- Persistence: `ext.diversity {enabled, gainDb, phaseDeg, reference,
  byBand}` (RfGain domain), restored on connect. **Per band**: every change
  is remembered for the band the receiver is on; entering a band with a
  memory recalls its gain, phase, reference and DIV state, a band without
  one carries the current settings over and starts remembering them.
- Capability: `RadioCapabilities::hasHostDiversity` (ANAN only).
- Diversity applet (side panel, tray button DIV, hardware-conditional like
  TUN/AMP): Thetis' polar picker (radius = the second antenna's relative
  gain, ring = equal, angle = phase; wheel = fine phase), gain and phase
  sliders, Enabled, reference choice, status line.
- DIV button in RX Controls beside ANT: enables diversity AND opens the
  panel; press again to disable and hide. The panel's ✕ hides it with
  diversity still running (DIV stays lit), unlike Thetis which switches
  diversity off when its window closes.

## Bench procedure (first live run)

1. Main antenna on ANT1..3 as usual; second antenna into RX2 IN.
2. Press DIV on a band with a steady local noise source (the pulsed 40 m
   QRM). The pan should look the same as before at 0 dB / 0 degrees with
   the reference on ADC0, just with the second antenna's noise added.
3. Drag the dot: the noise should swing in level as the phase passes
   through the null and the radius approaches the amplitude match. A clean
   null on a single source is 20..30 dB.
4. Retune within the band: the null holds; change band: expect to re-null.
5. Key TUNE or MOX and unkey: diversity must come back on its own.

If the pan goes silent when DIV is pressed, the pair is not streaming: the
session log's keyed/rx-specific lines and `anan_backend_test`'s wire checks
are the evidence to bring back.

## Not done

- Thetis' steering mode (antenna spacing + bearing to a frequency-independent
  null) and its calibration offset: Radio Setup → Diversity, later.
- Per-band memory of gain/phase.
- A second, independent slice on ADC1 while diversity is on (Thetis' RX2
  source options).
