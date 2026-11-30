# ANAN multiple receivers — 26.9.3.8 integration trial

Implemented on `integration/upstream-26.9.3-anan-g2`; hardware validation is
pending. This expands the Orion MkII `anan` backend, not the separate G2 backend.

## Using it

1. Connect the ANAN. The existing receiver remains slice A.
2. Use **+RX** on that panadapter to add B, C and D. Each slice has its own
   frequency, mode, filter, AGC, NB/ANF/NNR, mute, volume and stereo position.
3. Use **Add Panadapter** (the plus button) and choose a two-pan layout. The
   second window starts with E; its **+RX** adds F, G and H.
4. Tune E to another band. The first window stays tuned. Select the slice
   explicitly marked **TX** to choose the single transmitter's frequency/mode;
   merely making another slice active does not move TX.
5. Close subsidiary slices or the second panadapter to release their resources.
   A is the primary audio clock and remains present. Closing E closes its window.

All slices in a window must fit inside that window's captured IQ bandwidth,
with a 12 kHz guard at either edge. A tune that would strand an existing slice
is refused and its actual frequency is restored on screen. Close an outlying
slice or use the other window for distant frequencies. Both windows use the
session's configured DDC rate (up to 384 kHz); zoom changes only the view.

The layout, active/TX selection and per-slice state persist in the radio-scoped
OperatingState document (`multiRx`, version 1). Restoring a TX selection never
restores MOX, TUNE or 2TONE. A lower-rate reconnect drops subsidiary slices that
no longer fit, rather than demodulating aliased frequencies.

## Allocation and limits

| Resource | Use |
|---|---|
| DDC2 | Window 1, four software slices A–D |
| DDC3 | Window 2, four software slices E–H |
| DDC0/1 | Existing PureSignal feedback/reference pair, or window 1 diversity pair |
| Host WDSP | One demodulator per enabled slice; one analyzer per window |
| Audible output | Bounded per-slice queues mixed on the primary receive clock, with individual mute/gain/pan |

Both ordinary windows use **ADC0 and its shared antenna, attenuation, preamp and
filter path**. This is not yet independent ADC1/antenna selection. The 6 m
preamp's existing hardware limits remain. When the two window centres require
different preselectors, receive uses BPF bypass and the LPF for the higher
frequency so the second band is not filtered out. Bypass trades preselection
for coverage; strong-signal performance must be checked at the station. Closing
the second window restores the normal primary-window filter selection.

DIV combines ADC0/ADC1 for window 1, including all its slices. Window 2 stays on
ADC0. PureSignal temporarily takes the pair during TX; unkey restores the DIV
pair and DDC3. Cross-band PS uses BPF bypass during TX to pass the feedback
signal, then restores the receive filter selection. All RX speaker audio is muted while keyed. Adding/removing slices,
retuning a slice, and changing the TX slice are refused during a TX session.
Existing intentional TX remains enabled through the serialized controller.

Eight host demodulators, especially with NNR enabled on each, increase CPU load.
This trial does not claim eight-slice real-time performance on every PC or expose
all of the FPGA's possible DDCs. Independent ADC1 routing and additional hardware
windows remain future work.

## Validation

Automated checks use a Protocol 2 fake radio bound to loopback. They cover both
hardware frequency words, eight-slice limits, per-slice controls, audio generation,
RX2 stereo mix with RX1 muted, all-slice mute, both spectra, persistence and
reconnect ordering, selected-slice TX, and repeated PS/DIV unkey with DDC3 enabled.
The settings test also traverses the actual OperatingState store/load gate.
Shared SunSDR and HL2 DSP regressions and the pan-ID mapping test are included.
No automated test keys a physical radio.

Operator RX checks on the deployed build:

- Add B–D, then E–H in the second panadapter; tune each and verify the correct
  VFO, S-meter and audio respond. Test mute and left/right position individually.
- Put windows on 40 m and 20 m; compare each against single-window reception.
  Check for overload and confirm closing RX2 restores single-window behaviour.
- Listen for five minutes with the intended number of slices and DSP stages;
  watch CPU, audio continuity and waterfall updates.
- Toggle DIV with RX2 present, close/reopen RX2, then restart and verify saved
  tuning, modes, filters, audio controls and layout without any transmission.
- Repeat normal SunSDR receive, slice creation, audio and saved-state smoke after
  the shared seam/DSP changes.

A later operator-controlled dummy-load TX check should select a slice in each
window and exercise the existing 2TONE/PS workflow, verifying RX recovery on
both windows. Hardware results must be recorded separately from offline checks.
