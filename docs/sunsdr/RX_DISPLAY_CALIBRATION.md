# RX display calibration and comparisons (26.9.3.6)

SunSDR previously plotted raw FFT magnitude while ANAN applied a Thetis-style
per-Hz conversion. Their heights and labels were not comparable antenna powers.
Both RX spectra and native waterfalls now carry dBm/Hz.

## Conversion and evidence

Hl2Spectrum divides magnitude by sum(Hann)/2. Remove 6.0205999 dB and subtract
10*log10(1.5*sampleRate/(fftSize-1)), then add the radio reference, operator trim,
and front-end correction. This is two-sided complex-IQ density. Integrating its
linear power over frequency recovers total signal power. A single tone peak is
not integrated power; log averaging and peak-preserving pixel reduction remain
visual processing, not precision power integration.

ANAN retains the nominal Thetis display reference 5.259 dB cited in AnanBackend.h.
SunSDR uses the existing 18.98 dB WDSP meter anchor, with the same provenance in
SunSdrBackend.cpp, rather than choosing a new constant to match screenshots.
Its four front-end corrections (+20, +10, 0, -10 dB) match authorized
ArtemisSDR-Next `src/Artemis.UI.Avalonia/Services/SunSdrRxLevelCalibration.cs`.
These nominal references do not replace calibration on the particular radios.
There is no claim that two live traces must coincide after the software fix.

## Compare receivers

1. Use the same antenna/feed or a characterized splitter, frequency, mode and
   filter width. Compare a steady signal close in time.
2. On each radio/band open **Display → RX comparison scale**. This sets the same
   -150 to -60 dBm/Hz range and disables FFT Floor Auto. It saves through existing
   per-radio/per-band display memory. Match averaging, peak hold and waterfall
   palette/gain when comparing those visual features.
3. Read **RBW** beside the unit label. Noise density is bandwidth normalized,
   but narrow carrier peak height still depends on RBW. At 192/384 kHz ANAN uses
   about 35.2 Hz ENBW; SunSDR's spectrum uses about 57.2 Hz. Equal-power narrow
   tones can consequently differ by about 2.1 dB in peak height.
4. For audio match slice/master volume, AGC mode/threshold, filter width and DSP
   enables. SunSDR primary slice volume defaults to 50%, ANAN to 100% (6.02 dB);
   saved settings override these defaults. Both use WDSP; loudness is not receiver
   sensitivity. This release does not change audio-volume defaults.
5. Check absolute calibration with a known low-level generator at the antenna
   port, documented bandwidth and receiver below overload. Do not derive a
   calibration constant from changing SSB peaks or noise-floor screenshots.

AUTO AGC still operates in its old threshold domain: subtract the new display
shift before deriving a threshold, and add it for AGC/H guide presentation.
Saved thresholds, AUTO offsets and demodulation are unchanged.

## Verification and limits

`hl2_spectrum_test` integrates -73 dBm tones and measures -145 dBm/Hz white noise
at 96/192/312.5/384 kHz with 4096/8192/131072 FFTs, including gain/attenuation cancellation.
Backend tests cover metadata and calibration restore. Generated IQ and loopback
fake radios do not key physical hardware. Hardware listening, independent input
calibration and side-by-side visual confirmation remain operator checks.

### Recorded build verification

Canonical Windows focused builds and full application build/deployment passed.
`hl2_spectrum_test` and `anan_backend_test` passed together; the SunSDR run
passed every new calibration assertion but hit the previously observed VHF ANT2
selection assertion once. An isolated `sunsdr_backend_test` rerun passed all
assertions (35.82 s). No production antenna-routing change was made to mask it.
Engine-boundary, test-registration, colour ratchet and diff whitespace checks
passed. The hardware RX smoke is not represented by these offline results.
