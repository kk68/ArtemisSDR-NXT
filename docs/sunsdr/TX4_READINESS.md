# SunSDR2 DX TX4 dummy-load readiness

Status: **TX4 LOOPBACK GATE PASSED; LIVE DUMMY-LOAD ROW PENDING**. The operator
confirmed A2 load, visible meter, external PA disabled, and emergency power on
2026-08-27. The loopback test passes the exact 7.299 MHz / 1% / A2 entry,
continuous 5.12 ms IQ until explicit TUNE release, and RX restoration. No physical TX
command had been sent when this status was recorded.

After the first live carrier showed a packet-rate skirt, the TX path was
re-audited line-by-line against `SunSDRRadioConnection.cs` and
`SunSDRTxPacer.cs`. The certification build now matches the load-bearing
Artemis lifecycle: connected UDP 50002 socket, no active IQ before MOX,
sequence zero after MOX, synchronous native send, high-resolution Windows
waitable timer, MMCSS Pro Audio priority, 1.5 ms final spin, and absolute QPC
deadlines. All nine SunSDR tests pass; the latest loopback averaged 5.122 ms.

## Live TX4 observations

- 2026-08-27, 40 m, 7.299 MHz, LSB, ANT1/A2, external PA disabled, dummy
  load: TUNE produced a narrow, stable carrier at the displayed frequency.
  The earlier packet-rate comb disappeared after the exact Artemis pacing and
  IQ-gate port. Corrected operator measurements are approximately 1.7 W at 2%
  and 10 W at 10%. Frequency, spectral stability, monotonic low-power response,
  and the 10 W 40 m calibration anchor pass. Intermediate and upper-power
  calibration rows remain intentionally untested at this gate.

## Exact build and launch gate

Use only the canonical checkout and deployment directories:

```powershell
.\rebuild-and-launch.ps1 -Target sunsdr_tx_protocol_test -NoLaunch
.\rebuild-and-launch.ps1 -Target sunsdr_tx_session_test -NoLaunch
.\rebuild-and-launch.ps1 -Target sunsdr_tx_stream_test -NoLaunch
.\rebuild-and-launch.ps1 -Target sunsdr_tx_dsp_test -NoLaunch
.\rebuild-and-launch.ps1 -Target sunsdr_tx_simulation_backend_test -NoLaunch
.\rebuild-and-launch.ps1 -Target sunsdr_backend_test -NoLaunch
.\rebuild-and-launch.ps1 -NoLaunch
```

The hardware-test executable will be the canonical deployed
`../../output/AeatherSunSDR/AeatherSunSDR.exe`, built from the reviewed
TX4 certification commit. Do not use a developer-side alternate build tree.
The certification build exposes TX controls solely for this operator-authorized
dummy-load matrix. It is not evidence that the complete TX4 matrix has passed.

## Required hardware

- SunSDR2 DX powered from its normal rated supply and reachable at the
  operator-confirmed address.
- A correctly rated 50-ohm dummy load connected directly to the selected TX
  antenna port. Its continuous and peak ratings must exceed the radio's maximum
  possible output, even though the test starts at zero drive.
- An independent calibrated wattmeter/SWR bridge between radio and load.
- An independent receiver or spectrum analyzer, appropriately attenuated and
  isolated, for carrier frequency, sideband, occupied-bandwidth, AM, and NFM
  observations. Never connect an unprotected analyzer input to transmitter RF.
- A physical emergency means to remove PTT and radio DC power immediately.
- No antenna, external amplifier, transverter, tuner, or automatic station
  accessory in the RF path. External-PA control must be disabled.

## Minimum-drive sequence

1. Verify the dummy load and meter connections by hand. Disable all external
   PA control and select the intended HF TX port explicitly.
2. Launch the reviewed canonical build. Connect in RX and confirm normal audio,
   spectrum, waterfall, frequency, antenna, and the visible TX certification
   inhibit.
3. Set an authorized clear HF test frequency, USB mode, TX drive 0%, TUNE drive
   0%, monitor off, processor off, and no CAT/TCI clients.
4. Arm the one-session TX4 permit only after verbally confirming “dummy load,
   zero drive, external PA off.” Assert MOX for no more than one second, then
   release. Expect the TX state indication and relay transition, zero/near-zero
   forward power, and immediate return to unchanged RX state.
5. Repeat with TUNE at 1% (raw drive byte 3) for no more than two seconds.
   Verify a single carrier at the displayed frequency, stable packet cadence,
   plausible forward/reverse readings, and no unexpected output.
6. Exercise emergency abort, disconnect while keyed, simulated audio loss,
   underrun, and app close. Each must attempt PA-off if owned, MOX-off, RX
   CONFIG_BLOCK restoration, RX frequency/antenna restoration, and TX-buffer
   flush.
7. Continue through the TX plan's ordered USB, LSB, AM, CW, DIGU/DIGL, NFM,
   antenna, meter, band-change, reconnect, and cold-start matrix only when the
   preceding row passes. Stop on the first anomaly; do not compensate for a
   wrong result by increasing drive.

## Expected behavior

- TX frequency is the displayed carrier, never the RX primary-LO value with
  the 92.5 kHz offset.
- UI MOX/TUNE state follows the controller's aggregate state. Releasing one of
  multiple owners does not unkey until the final owner releases.
- IQ starts with sequence zero, remains paced at one 200-complex-sample packet
  every 5.12 ms, and is flushed at each session boundary.
- RX frequency, RX antenna, DSP, spectrum/waterfall, and audio resume exactly
  as before the session. MOX and TUNE remain off after reconnect/restart.

## Emergency abort

Release the physical PTT/MOX control first, press the application's TX abort,
then disconnect the radio session. If RF or the TX indication persists, remove
radio DC power immediately. Do not wait for software retries. Leave the radio
off and preserve the application/controller diagnostics; do not reconnect or
repeat until the failed unkey path is understood.

## First zero-drive command list

With external PA disabled, the intended first TX transaction is:

1. `0x09` — displayed TX carrier (`u64 little-endian, Hz × 10`);
2. `0x1e` — HF TX antenna preamble;
3. `0x15` — HF TX antenna selector (TX mapping, not RX mapping);
4. `0x20` — CONFIG_BLOCK with RX-state byte `0`;
5. `0x17` — raw drive `0`;
6. `0x06` — MOX/PTT assert `1`;
7. paced `0xfffd` zero/modulated IQ only after TX entry commits;
8. `0x06` — MOX/PTT release `0`;
9. `0x20` — CONFIG_BLOCK with RX-state byte `1`;
10. the captured RX `0x09`/`0x08` frequency bundle;
11. the captured RX `0x1e`/`0x15` antenna bundle and normal RX streaming.

No `0x24` command is sent because external PA is disabled. If a later,
separately approved matrix row enables external PA, `0x24=1` follows MOX assert
and `0x24=0` precedes MOX release; it is never sent unconditionally because of
the documented AM-output hazard.
