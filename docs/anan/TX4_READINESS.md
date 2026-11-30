# ANAN-7000DLE TX4 dummy-load readiness

Status: **TX implemented, tested, and functional.** The offline gate
(2026-09-14) is recorded below; live TX has since been exercised on the
operator's station. Keying remains an operator decision and follows the
sequence below — re-run this procedure after any TX change, station change,
or before new bands/power levels.

## What the offline gate proved

- `anan_tx_stream_test`: 800 DUC packets/s held on the wall clock for one
  second, no burst larger than four packets, int24 encoding byte-exact.
- `anan_tx_dsp_test`: a 1 kHz tone lands on the commanded sideband with the
  opposite sideband more than 40 dB down; the IQ never exceeds full scale,
  even with a microphone at four times full scale.
- `anan_tx_session_test`: the controller sends DUC frequency, drive, PA
  enable, then PTT, and admits modulation only after PTT; every failure and
  every fault hook (disconnect, timeout, audio loss, underrun, shutdown)
  ends with PTT off and PA off; a hardware intent is refused on an offline
  transport and a simulation intent on a network one.
- `anan_backend_test`: against the fake radio, TUNE sets PTT (high-priority
  `[4]` bit 1), the tune drive byte (`[345]`), PA enable (general `[58]`)
  and the Alex T/R bit; the DUC stream runs at 800/s carrying a DC carrier
  just under full scale; unkey clears PTT, disables the PA and stops the
  stream; MOX carries silence until PC audio arrives and modulation after.

## Exact build and launch gate

```powershell
.\rebuild-and-launch.ps1 -Target anan_tx_stream_test -NoLaunch
.\rebuild-and-launch.ps1 -Target anan_tx_session_test -NoLaunch
.\rebuild-and-launch.ps1 -Target anan_tx_dsp_test -NoLaunch
.\rebuild-and-launch.ps1 -Target anan_backend_test -NoLaunch
.\rebuild-and-launch.ps1 -NoLaunch
```

All four tests must pass on the build that is keyed live.

## Required hardware

- A 50 Ω dummy load rated for at least 100 W on the antenna port the
  session will use (ANT1 unless changed in the ANT tab). No antenna.
- The LP-500 in line between the radio and the load, reading forward power
  and SWR independently of Aether.
- The radio's own PA is enabled by the session (general `[58]`), so the
  amplifier is live from the first key. There is no external PA in this
  path and none must be connected.
- Radio power supply with a reachable switch: the emergency abort is
  power off.

## Minimum-drive sequence

1. Connect to the radio and confirm receive is normal on 40 m LSB.
2. In TX Controls set **RF Power to 5** and **Tune Pwr to 5**. Both persist
   per band; confirm they read back after a band change and return.
3. Confirm the ATT tab shows the intended TX antenna (ANT1) and the dummy
   load is on that port.
4. Press **TUNE**. Expected within one second: the S-meter power readout
   rises from zero, the LP-500 shows a few watts on the load, SWR near 1:1,
   and the log records `power telemetry:` lines once a second with fwdAdc
   and fwdW. Release TUNE after five seconds. Expected: power returns to
   zero on both meters, receive audio returns.
5. Repeat TUNE at 10, then 20. Record LP-500 watts against Aether's watts
   for each. The bridge scaling is Thetis's for the Orion MkII and is
   uncalibrated on this unit; a constant ratio is expected, a wildly
   non-monotonic one is a stop.
6. **MOX** at RF Power 10 with the PC microphone: speak; expect a voice
   envelope on the LP-500 and the TX:MIC meter moving. Release MOX.
7. Change band to 20 m with the load still connected, TUNE at 5 again:
   confirms the Alex TX low-pass follows the DUC frequency.

Stop the session at the first unexpected reading. Do not go above 20 on the
first session; the drive-to-watts curve is unknown until step 5's numbers
are in.

## Expected behaviour

- PTT and the PA are asserted only inside a session the controller
  started; disconnect, audio loss and pacer underrun each unkey.
- Receive audio is silenced while keyed; the spectrum keeps updating.
- The DUC stream starts with silence before PTT and stops after PTT off.
- The high-priority heartbeat runs at 100 ms while keyed and for a grace
  window after unkey so a lost PTT-off frame is repeated.

## Emergency abort

1. Release MOX/TUNE in Aether.
2. If power stays up: Disconnect in the connection panel (rollback sends
   PTT off, PA off, then the run=0 frame).
3. If power still stays up: close Aether (the watchdog clears run and PTT
   within two seconds of the last command packet).
4. Radio power off.

## Receiver protection while keyed (2026-09-14)

Both ADC step attenuators park at 31 dB for the whole keyed interval when
the PA is enabled: high-priority bytes 1442/1443 while `mox && paEnabled`,
and TX-specific bytes 58/59 whenever the PA is enabled (the gateware applies
those on its own the moment PTT goes down). This is exactly what Thetis
("ATT on TX", default 31 dB) and pihpsdr (`new_protocol.c`:
`if (xmit && local_pa_enabled)`) do. The receivers keep running behind the
thrown T/R relay, which is normal for Protocol 2 and is why the pan still
moves during MOX; the attenuation is what keeps the transmitter's leakage
off the ADC inputs. Builds before this one keyed with the receive
attenuation (typically 0 dB) still in place.

## Drive law and the calibration sweep (2026-09-14)

The drive byte scales the DAC amplitude, so output power goes with the
square of the byte (pihpsdr `calcLevel`: byte ∝ sqrt(watts); Thetis is the
same). The LP-500 sweep used to step with a linear watts-per-drive guess and
landed at (target/known)² of what it meant to: 135 W at 40 % on 40 m, 200+ W
on 20 m, where the PA gain is a few dB higher again. The sweep now steps
with an exponent of at least 2 (fitted from the band's own points when they
say the PA is steeper), so a step up can only undershoot and the retry
bisects upward. An unmeasured band seeds from the nearest calibrated band's
curve with the drive scaled to 40 % (about -8 dB), and any LP-500 reading
above 125 % of the abort limit unkeys at once instead of after the
three-second settle. Outside calibration, RF Power and Tune Pwr on a band
without a curve borrow the nearest calibrated band the same derated way
(`RadioModel::calibratedPowerDrive`), and the Power Calibration page says
so.

## Not yet verified live

- Drive byte to watts: 40 m measured 2026-09-14 (before the square-law
  sweep fix); every other band still needs its LP-500 run.
- Bridge ADC to watts (Thetis constants, uncalibrated).
- The DUC-before-PTT cushion and the unkey order on the 2.2.3 gateware.
- Hardware PTT (mic/rear jack) is not wired into the controller yet; a
  footswitch press does nothing in this build.
- PureSignal: implemented offline (docs/anan/PURESIGNAL.md); the feedback
  path (Alex PS relay to ADC0, DAC loopback on ADC index 2), the feedback
  level window and the first fit have not been seen on this unit.
