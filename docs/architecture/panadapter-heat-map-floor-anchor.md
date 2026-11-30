# Panadapter heat map: Floor ± dB colours

Status: implemented in private integration build **26.9.3.7**, 2026-09-17.
Branch: `integration/upstream-26.9.3-anan-g2`. Live SunSDR/ANAN visual comparison
remains an operator check; no merge to main is implied.

## Use it

Open **Display → Heat Floor ± dB Colors…** with panadapter Heat enabled.
The editor stays open while you tune. Changes take effect with **Apply**;
**Close** discards any edits made since the last Apply.

1. On the receiver whose existing colours you like, click **Use current floor
   as template reference**. Existing signal-level stops become signed offsets
   from that floor, with 0.1 dB precision. This conversion keeps their existing
   effective signal levels until you change mode. Recapturing in Auto preserves
   the currently visible relative colours.
2. Choose **Auto**, edit the offsets and colour swatches, then **Apply**.
3. **Save favourite** saves the draft offsets and colours for use on any radio.
   On the other radio, **Load favourite → Apply** uses that same relative
   template in Auto mode. It does not copy the first radio's absolute floor.
4. Use **Manual** and the floor slider/spin box when you want a steady anchor.
   Existing Display clone-to-all-pans/bands actions copy the template and mode.

| Mode | Colour anchor | Behaviour |
|---|---|---|
| Auto | Smoothed measured visual noise floor | Follows RX noise independently of FFT Floor Auto; manual value is the fallback until a valid RX floor arrives. |
| Manual | Operator-selected floor | Signal colours use the saved floor even as live noise changes. |
| Absolute | Template reference floor | Preserves the old fixed signal-level palette. |

**Offsets are dB**, not dBm. The floor uses the displayed absolute units:
currently **dBm/Hz** for calibrated SunSDR/ANAN RX since 26.9.3.6, or dBm
for other display sources. The colour controls never alter receiver gain,
AGC, audio, S-meter calibration or FFT samples. Waterfall palettes and 3D
surface colouring remain their separate Display controls.

## Template example

The original operator palette was captured at a historical displayed floor
of -124.5. Its portable representation is:

| Floor offset (dB) | Colour |
|---|---|
| +19.5 | #AA0000 |
| +14.5 | #FFFF00 |
| +4.5 | #8A55EB |
| -0.5 | #2886EB |
| -3.5 | #00C8CC |
| -5.5 | #00DE46 |

For a floor of -150 dBm/Hz, the red stop is -130.5 dBm/Hz. For a floor of
-140 dBm/Hz, it is -120.5 dBm/Hz. Both mean **Floor +19.5 dB**.
Relative colours show prominence above the local floor, not calibrated
receiver sensitivity. Equal colours do not establish equal sensitivity.
The earlier design's screenshot-derived calibration assumptions are superseded
by [RX_DISPLAY_CALIBRATION.md](../sunsdr/RX_DISPLAY_CALIBRATION.md).

## Implementation and persistence

- `FftHeatMap::Anchor` selects the floor. Effective stop = stored template stop
  + selected floor - template reference; Absolute adds zero.
- The editor exclusively shows offsets. Legacy absolute stop storage is retained
  internally, and a missing anchor defaults to Absolute, preserving old profiles.
- `FloorTracker` applies a one-second exponential time constant independent of
  FFT frame rate, after the existing visual-floor estimator. Invalid samples
  are ignored; TX samples do not update it. Band/antenna/source reacquisition
  resets the live tracker. It settles over the next few seconds, not instantly.
- GPU uniforms and CPU fill/trace interpolation use the same effective stops.
  CPU gradients interpolate the visible boundaries rather than clamping multiple
  out-of-range stops onto a single edge.
- Per-pan `DisplayHeatMap` is one JSON document containing stops plus anchor.
  The old `DisplayFftHeatMapStops` key is a read-only migration source.
- Radio-scoped band snapshots keep `fftHeatMapStops` and the grouped
  `fftHeatMapAnchor` (mode, manualFloor, referenceFloor) together. All save,
  recall and clone paths carry both. The live Auto floor is never persisted.
- `HeatMapEditor/Favourite` holds one versioned document of relative offsets
  and colours, intentionally shared across radios. Geometry uses the standard
  `PersistentDialog` persistence. An open editor refreshes when another band's
  settings are restored; drafts do not leak to the new band.

## Verification

Offline tests:
- `fft_heat_map_test`: cross-radio colour equivalence, Auto/Manual/Absolute,
  invalid floors, old-profile fallback, fractional persistence, time-based
  smoothing and source reset.
- `heat_map_editor_test`: actual editor capture/Auto recapture, signed offsets, Apply-only
  changes, cross-radio favourite, manual anchor and non-modal operation.
- `bandstack_scoped_test`: grouped anchor and template survive settings reload.

RX-only operator acceptance:
1. Capture the preferred template on SunSDR; Auto and Apply. Change band,
   antenna and attenuation; verify colours follow the floor after settling.
2. Load the favourite on ANAN. Equal distances above each floor should have
   equal colours even when the absolute floor values differ.
3. Set Manual, adjust the floor, return to Auto, and compare Absolute.
4. Recall each band and restart; check the saved template/mode/manual floor.
5. Confirm tuning, RX audio, waterfall, and the existing FFT Floor Auto control
   still behave normally. No transmission is required for these checks.
