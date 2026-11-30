# ANAN transmit power model

Status: shipped 2026-09-15 after the Thetis investigation. Operator: KK68,
ANAN-7000DLE MkII, LP-500 into a dummy load.

## Why a model and not a curve

Thetis never calibrates a watts-to-drive curve. It computes the Protocol 2
drive byte from one PA gain figure per band with a fixed square law
(`console.cs` PWR slider handler, `NetworkIO.SetOutputPower`):

```
target_dBm = 10 log10(W * 1000) - PAgain(band)
volts      = sqrt(10^(target_dBm / 10) * 0.05)        # into 50 ohm
fraction   = min(volts / 0.8, 1.0) * 1.02, clamped to 1
byte       = 255 * fraction                            # high-priority [345]
```

Its 7000DLE table (`clsHardwareSpecific.cs DefaultPAGainsForBands`, shared
with the G2 / Velina Pro 3 / Red Pitaya):

| 160m | 80m | 60m | 40m | 30m | 20m | 17m | 15m | 12m | 10m | 6m |
|---|---|---|---|---|---|---|---|---|---|---|
| 47.9 | 50.5 | 50.8 | 50.8 | 50.9 | 50.9 | 50.5 | 47.0 | 47.9 | 46.5 | 44.6 |

Checked against KK68's LP-500 runs, working the formula backwards on each
band's top point:

| band | measured | implied gain | table |
|---|---|---|---|
| 40 m | 101.2 W at 23 % (byte 59) | 51.9 dB | 50.8 |
| 20 m | 76.4 W at 18 % | 52.8 dB | 50.9 |
| 17 m | 100.2 W at 24 % | 51.5 dB | 50.5 |
| 12 m | 73.2 W at 26 % | 49.5 dB | 47.9 |

The table's shape holds; this radio sits 1..2 dB above it. The model also
explains the 20 m scare: 40 % drive (byte 102) at 50.9 dB is 242 W on any
HF band of this radio, and Thetis never lets you ask for that because its
slider is watts.

## What Aether does (ANAN family only)

`src/core/AnanPaGainModel.{h,cpp}` holds the table and the formula.
`RadioModel::calibratedPowerDrive` (RF Power, Tune Pwr) and the LP-500 sweep
use it as follows:

- **Unmeasured band**: drive from the table's gain for the band plus the
  radio's offset, the mean over calibrated bands of (implied gain minus
  table gain). Nothing calibrated: offset 0. The old 0.4 derate of the
  nearest band is gone for the ANAN (it stays for a band the table has no
  entry for, i.e. GEN).
- **Measured band**: the LP-500 curve, which also carries the low-drive
  bend. Above the curve's top point, the square law from that point.
- **Ceiling**: requests on the model path cap at Thetis' calibration
  ceiling for the band (`CalibratePAGain max_pwr`): 75 W on 12 m, 10 m and
  6 m, 100 W elsewhere. The sweep's target ladder stops there too, which is
  why 12 m no longer tries to converge on 100 W.
- **Sweep**: the first carrier on an unmeasured band comes from the model
  (1 W is about 3 % drive); the square-law stepping and the 125 % abort
  ceiling are unchanged. An aborted run keeps its points.
- **Reset**: "Remove Custom Curves" returns to the model, never to 1:1.

Drive percent is `100 * fraction`; `AnanBackend::driveByteForPercent` is
`percent * 2.55`, so the byte matches Thetis'.

## Bridge power meter

`computeAlexFwdPower` has a different triplet per model. The 7000DLE row is
bridge 0.12, reference 5.0 V, ADC offset 32; the Orion MkII / 8000DLE row
is 0.08 / 5.0 / 18. This codec used the 8000DLE row until 2026-09-15 and
read 1.5x the LP-500 (ADC 2689: 132.9 W against the meter's 88.9 W; the
7000DLE row gives 87.7 W). Both models announce the same Orion MkII board,
so an 8000DLE will need a model switch in Radio Setup; for now the constants
are the 7000DLE's.

## Not done

- A per-band gain editor like Thetis' PA Settings page (the LP-500 sweep is
  the way to refine a band today).
- Thetis' optional per-band "gain adjust" offsets in 10 W steps; the
  measured curve covers the same ground on a calibrated band.
- The 8000DLE model switch for the bridge constants.
