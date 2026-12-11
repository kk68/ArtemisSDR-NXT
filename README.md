# ArtemisSDR-NXT

*Open source. Native protocols. One app for SunSDR2, ANAN and more.*

**Current version: v1.0.6**

⬇️ [**Download Latest Release**](https://github.com/kk68/ArtemisSDR-NXT/releases/latest)  ·  📘 [**Quick Start Guide**](START_HERE.md)  ·  📝 [What's new](CHANGELOG.md)  ·  💬 [Discussions](https://github.com/kk68/ArtemisSDR-NXT/discussions)  ·  🐛 [Issues](https://github.com/kk68/ArtemisSDR-NXT/issues)

![ArtemisSDR-NXT on 40 m — SunSDR2 DX native protocol, RX1 and RX2 panadapters with four slices (A/B on RX1, C/D on RX2)](docs/screenshot-main.png)

**A modern SDR host for the SunSDR2 DX and ANAN-7000DLE — built on AetherSDR.**
ArtemisSDR-NXT talks to the Expert Electronics **SunSDR2 DX** and the Apache
Labs **ANAN-7000DLE** (openHPSDR Protocol 2) over their native wire protocols —
no ExpertSDR proxy, no bridge, no firmware changes — with a full WDSP receive and
transmit chain, a high-resolution panadapter and waterfall, and a client-side DSP
and plug-in rack. Hermes-Lite 2 and FlexRadio support come with it.

ArtemisSDR-NXT is maintained by Kosta Kanchev (K0KOZ). It is based on
[AetherSDR](https://github.com/aethersdr/AetherSDR), the native C++20 / Qt 6 SDR
client by Jeremy (KK7GWY) and the AetherSDR contributors, and is released under
the GPL v3. It is the C++ successor to K0KOZ's Thetis-based
[ArtemisSDR](https://github.com/kk68/ArtemisSDR).

### What's new in v1.0.6

- **Digital voice receive on the SunSDR2 DX**, decoded in the app from slice
  A, with no external modem: **DMR** (Tier II: talker and talkgroup IDs, time
  slot, colour code, call log), **System Fusion** (callsigns, repeaters, DG-ID)
  and **D-STAR** (header and message). Receive only.
- **Voice through an optional codec plugin you install yourself.** The app
  ships no AMBE codec (see [Digital voice, codecs and monitoring](#digital-voice-codecs-and-monitoring)).
  While DMR or Fusion receive runs, the raw digital audio is never played:
  you hear decoded speech or silence.
- **Signal ID tab**: listens on slice A and names each transmission (FM with
  CTCSS, APRS/AX.25 with the decoded packet, DMR, Fusion, P25 phase 1 with its
  NAC, 9600-baud packet, and others), with the evidence.
- **Out-of-band (GEN) frequencies are restored at start-up** on the SunSDR,
  up to 184.32 MHz; before, anything above 148 MHz fell back to a band
  default.

### What's new in v1.0.5

- **APRS transmit works on the SunSDR2 DX**: packets were cut short at the
  end, so nothing was ever decoded. Beacons and messages now reach the APRS
  network, and IGate replies (WXBOT, SMSGTE) are received.
- **Fewer repeated APRS messages**: retries stop once the station replies or
  an IGate echoes your message back, back off (30 s, then 60 s, 3 sends at
  most), and stop when you turn the modem off.
- **FM repeaters on the SunSDR**: offset direction, offset and CTCSS tone
  work, are remembered per frequency, and the VFO shows the TX frequency
  while keyed.
- **No more freeze at start-up** when a VST plug-in loads while the radio
  connects.

### What's new in v1.0.4

- **Tools menu**: the operating tools now have their own menu between
  Profiles and View: Add Panadapter, Artemis Audio, CW Keyer, Copy Assist,
  ArtemisModem, **Configure KiwiSDR…**, SWR Scan, Callsign Lookup, PSK
  Reporter, FreeDV Reporter, Net Scheduler, Memory, Radio Health and
  Network. Entries a radio cannot use (ATU on SunSDR/ANAN, Waveforms off a
  Flex) stay hidden.
- **Artemis throughout**: the last "Aether" wording on screen and in default
  export file names now reads Artemis / ArtemisSDR-NXT.

### What's new in v1.0.3

- **FreeDV RADE works properly on the SunSDR2 DX**: the radio no longer
  drops about 0.23% of its receive samples (a 2-second heartbeat command was
  costing them), and the RADE filter now clears all of its carriers.
- **SunSDR frequency calibration**: Radio Setup → Calibration → Frequency
  Calibration now corrects the SunSDR's reference, as on the ANAN and HL2.
- **FreeDV / RADE page in Network Diagnostics**: SNR, frequency and clock
  offset, bit errors, per-over stats and a heard-stations list.
- **CAT over a COM port** (Windows, with a virtual COM pair) alongside TCP,
  Kenwood `DA` for data modes, and Ragtime working over rigctld.
- **Fixes**: ANAN receive audio stays silent 250 ms after unkey, the ANAN
  stream recovers at once from LAN scanners, no 4 fps display throttle on
  SunSDR/ANAN, and no UI freeze when RADE starts soon after launch.

### What's new in v1.0.2

- **NNR in the VFO**: the neural noise reducer's on/off and level now sit in
  the VFO DSP tab on SunSDR2 DX and ANAN, no ADSP trip needed.
- **Network Diagnostics for SunSDR2 DX and ANAN**: link quality, latency (by
  ping, to the microsecond), packet loss per stream, real speaker playout
  (rate, output ring, starvations), and a new Transmit panel (TX packet rate,
  silence-padded packets, send lateness).
  Audio Health shows RX and TX audio side by side.

### What's new in v1.0.1

- **Stream In / Stream Out**: separate virtual-cable input and output with
  their own sample rate, buffer and ring settings, for VarAC, VARA / Winlink
  and other soundcard modems. PC mute does not mute them.
- **FreeDV RADE built in** on SunSDR2 DX, ANAN and other non-Flex radios
  (receive verified on air; transmit in on-air testing), with click-to-tune
  from FreeDV Reporter.
- **TX ARMED** badge whenever an automatic transmitter is armed.
- Fixes: wrong output power until the RF slider was moved; NR4 / BNR asking
  to be downloaded again after every restart; BNR model load no longer
  stalls receive audio.

### What's new in v1.0.0

- First release under the ArtemisSDR-NXT name (formerly the private AetherSunSDR
  builds).
- Native SunSDR2 DX and ANAN-7000DLE receive **and** transmit, including ANAN
  PureSignal and diversity receive.
- SunSDR2 DX dual receive: RX1 and RX2 with up to 4 slices (2 per receiver).
- On first launch, your AetherSunSDR settings are imported automatically.
- New installer that sits side by side with any AetherSDR install.

Full history: [CHANGELOG.md](CHANGELOG.md).

### ⚠️ Disclaimer

This project is **not affiliated with, endorsed by, or sponsored by Expert
Electronics, Apache Labs, FlexRadio Systems, or the Hermes-Lite project.**
"SunSDR", "SunSDR2 DX", "ExpertSDR", "ANAN", "FlexRadio", "SmartSDR",
"Hermes-Lite" and any other product names are trademarks of their respective
owners; they appear here only to identify compatible hardware and software.

The SunSDR2 support is ported from K0KOZ's
[ArtemisSDR](https://github.com/kk68/ArtemisSDR), whose protocol knowledge was
developed for interoperability by capturing and analysing the network traffic
between ExpertSDR and the author's own, lawfully-owned SunSDR2 radio. **No
ExpertSDR source code, binaries, firmware, artwork or other Expert Electronics
assets are included in or distributed with ArtemisSDR-NXT**, and the radio's
firmware is never modified.
The ANAN support follows the public
openHPSDR Protocol 2 specification and GPL-licensed clients.

ArtemisSDR-NXT is **not an official AetherSDR build** and is not supported by the
AetherSDR project — please report problems [here](https://github.com/kk68/ArtemisSDR-NXT/issues).
It is also **not affiliated with NASA or the Artemis program**; the name is a
personal dedication by the author.

**Use at your own risk.** ArtemisSDR-NXT controls radio transmitters. It is
provided **"as is", without warranty of any kind**, as stated in sections 15–16
of the GPL v3: the authors are not liable for damage to equipment, interference,
or any other loss arising from its use. You, the licensed operator, are solely
responsible for the lawful operation of your station — frequencies, power,
emissions, and compliance with your licence and local regulations.

### Digital voice, codecs and monitoring

- **No voice codec is included.** DMR, Fusion and D-STAR speech uses AMBE /
  AMBE+2, proprietary vocoders from Digital Voice Systems, Inc. (DVSI) that
  may be covered by patents or licences where you live. ArtemisSDR-NXT ships
  only a plugin interface ([`sdk/dvcodec`](sdk/dvcodec/dvcodec_abi.h), MIT).
  The project does not distribute, build, link to, recommend or support any
  codec implementation. If you install one, **you are responsible for having
  the right to use it.** Details: [docs/dv-codec-plugins.md](docs/dv-codec-plugins.md).
  The installers and the source repository exclude codec files.
- **No ID database is included.** DMR callsigns come from a RadioID file you
  download and load yourself.
- **Encryption is never decoded or bypassed.** A DMR call that announces
  encryption (privacy header or privacy service option) is shown as encrypted,
  and its voice is not passed to any codec from that point on.
- **Receive and listen lawfully.** The digital-voice receivers and the Signal
  ID tab work on any frequency the radio can tune, including non-amateur
  services. In many countries it is restricted or illegal to listen to, record,
  repeat, publish or act on communications that are not meant for the public
  (in the US, for example, 47 U.S.C. § 605 and the Electronic Communications
  Privacy Act; some states also restrict receivers in vehicles). **You are
  responsible for what you monitor and for what you do with it.** This is not
  legal advice.

Distributed free of charge under the GNU General Public License v3 for the
amateur radio community.

---

## Contents

- [Who this is for](#who-this-is-for)
- [What works](#what-works)
- [Current limitations](#current-limitations)
- [Digital voice, codecs and monitoring](#digital-voice-codecs-and-monitoring)
- [Privacy & network activity](#privacy--network-activity)
- [Getting started](#getting-started)
- [Troubleshooting](#troubleshooting)
- [Building from source](#building-from-source)
- [For contributors](#for-contributors)
- [License](#license)
- [Acknowledgments](#acknowledgments)

## Who this is for

You'll get the most out of ArtemisSDR-NXT if:

- You own a **SunSDR2 DX** or an **ANAN-7000DLE** (or another openHPSDR Protocol 2
  radio) and want a modern, native Windows client for it.
- You're comfortable running a Windows installer, or building from source.
- You have an external wattmeter and a dummy load for the first transmit on each
  band.
- You operate with normal amateur-radio discipline: test into a dummy load, not
  onto the air.

## What works

**SunSDR2 DX**

- Discovery and direct-IP connection over the radio's native UDP protocol
- Both receivers, **RX1 and RX2**, each with its own panadapter and waterfall
- Up to **4 slices** in total, 2 per receiver (A/B on RX1, C/D on RX2)
- Full 312.5 kHz native IQ capture on the panadapter and waterfall, CPAN, zoom
- USB, LSB, DSB, AM, SAM, CW, digital, NFM and WFM receive through WDSP
- RX filters, AGC, attenuator/preamp, two HF antennas, calibrated S-meter
- Transmit in phone, CW and digital modes, TUNE, RF power control
- Per-band frequency, mode, filter, antenna and display memory

**ANAN-7000DLE (openHPSDR Protocol 2)**

- Receive and transmit, Thetis-compatible PA power model
- PureSignal predistortion
- Diversity receive (synchronised receiver pair)
- Up to two panadapter windows and eight slices
- Remote operation through a Protocol 2 UDP relay

**Digital voice and signal identification (SunSDR2 DX, slice A, receive only)**

- DMR Tier II receive: talker and talkgroup IDs, time slot, colour code, call
  log; voice with a user-installed codec plugin
- System Fusion receive: callsigns, repeaters, DG-ID; DN voice with a plugin
- D-STAR receive: header and 20-character message
- Signal ID: names FM (with CTCSS), APRS/AX.25 (decoded), DMR, Fusion,
  P25 phase 1 (detected, not decoded), 9600-baud packet and more

**Everywhere**

- Client-side noise reduction: NR2, NR4, DeepFilterNet, RNNoise, NVIDIA BNR, and more
- Artemis Audio channel strip: gate, EQ, compressor, de-esser, tube, voice processor
- VST2 / VST3 plug-in racks on receive and transmit
- Named TX profiles, transmit monitor (MON)
- CAT (Kenwood TS-2000 / Flex), Hamlib rigctld, and TCI for logging and digital-mode software
- DAX-style virtual audio, MQTT, PSK Reporter map, DX cluster / spots, propagation dashboard
- Copy Assist (speech-to-text of received audio) and Send Assist (text-to-speech voice keyer)
- KiwiSDR receivers as extra slices
- Hermes-Lite 2 and FlexRadio support inherited from AetherSDR

## Current limitations

- **Windows is the tested platform.** macOS and Linux builds come from the
  AetherSDR code base but are not tested for ArtemisSDR-NXT.
- **SunSDR2 PRO** is not supported yet; ArtemisSDR-NXT targets the SunSDR2 DX.
- **FlexRadio and Hermes-Lite 2** support is inherited and not regularly tested
  on air by the maintainer.
- First transmit on any band should always go into a dummy load with an external
  wattmeter; verify your power calibration before operating.
- **Digital voice is receive-only and SunSDR-only** (slice A). DMR is Tier II
  only: it does not follow trunked systems (Capacity Plus, Connect Plus,
  Tier III). P25 is detected, not decoded. D-STAR has no voice yet. Weak
  signals give rough speech, and the DMR IDs (which are checksum-protected)
  often don't decode at all on them.

## Privacy & network activity

ArtemisSDR-NXT has **no analytics or telemetry**. Crash dumps are written
locally and never uploaded; nothing is sent to the author. It does make the
following outbound connections, most of them only when you use the feature:

- **Update check** — asks GitHub for the latest ArtemisSDR-NXT release
  (`api.github.com/repos/kk68/ArtemisSDR-NXT`); also used by *What's New*.
- **Spots and lookups you enable** — PSK Reporter, POTA, DX cluster / spot
  servers you configure, QRZ.com callsign lookup (with your own account).
- **Propagation and maps** — hamqsl.com and NOAA SWPC solar data; OpenStreetMap
  tiles and address lookup when the map is open.
- **KiwiSDR** — the public KiwiSDR directory and the receivers you connect to.
- **On-demand downloads** — speech-recognition models (Copy Assist), DSP runtime
  packs and NVIDIA AFX are downloaded from the AetherSDR project's GitHub
  releases, Hugging Face or NVIDIA when you choose to install them.
- **FlexRadio SmartLink** — only if you sign in to SmartLink.
- **File an Issue / Send to Support** — only opens your web browser on this
  repository's issue page; you choose what to submit.

On your PC, ArtemisSDR-NXT stores:

- `%LOCALAPPDATA%\ArtemisSDR-NXT\` — settings database and backups, logs, caches,
  VST rack state, downloaded DSP packs.
- `%APPDATA%\ArtemisSDR-NXT\` — speech-recognition models, FFTW tuning data.
- `Documents\ArtemisSDR-NXT\Recordings\` — recordings you make.
- Windows Credential Manager — passwords you save (QRZ, KiwiSDR, MQTT, …).
- Windows Firewall — the installer adds one inbound rule for the D-STAR
  waveform helper, if installed.

**Digital-voice IQ captures** are off. They are written only if you start
the app with the environment variable `ARTEMIS_DV_CAPTURE=1` (a developer
aid), to `%LOCALAPPDATA%\ArtemisSDR-NXT\dv-captures\`: raw receive IQ of
what you tuned, at most 20 files of 30 s. Delete the folder when done.

**Network servers you can turn on.** CAT (rigctld / Kenwood), TCI and the KISS
TNC are **off until you enable them**. When enabled they listen on **all network
interfaces** and, like these protocols everywhere, have **no password** — any
device on your network can then control the radio, including transmitting.
Enable them only on a network you trust, and let Windows Firewall block them
from networks you don't. The automation bridge accepts connections from this PC
only.

## Getting started

The step-by-step guide is **[START_HERE.md](START_HERE.md)**: install, first
launch, connecting your SunSDR2 DX or ANAN, audio, and first transmit.

Short version:

1. Download and run the installer from the
   [Releases page](https://github.com/kk68/ArtemisSDR-NXT/releases/latest).
2. Launch ArtemisSDR-NXT. If you used AetherSunSDR before, your settings are
   imported automatically on first launch.
3. Connect the radio from the connection panel (*Settings → Connect to Radio…*).
4. Choose your audio devices, then make your first transmit into a dummy load
   at low power and check it on an external wattmeter.

## Troubleshooting

**The radio isn't found.** Make sure the radio is powered on and on the same
network as the PC, and that no other program (ExpertSDR, Thetis, another SDR
client) is connected to it. Check that Windows Firewall allows ArtemisSDR-NXT.
If discovery still fails — VPNs, routed subnets and some switches block the
broadcast — use **Connect by IP** with the radio's address.

**No receive audio.** Check *PC Audio* is on in the title bar and the right
output device is selected; check the slice volume and mute.

**No RF output.** Check RF Power isn't at zero, you're in a transmittable mode,
and the transmit antenna is correct for the band.

**Something else.** Use **Help → File an Issue** and attach the log file from that
session — see [SUPPORT.md](SUPPORT.md).

## Building from source

A pre-built Windows installer is on the
[Releases page](https://github.com/kk68/ArtemisSDR-NXT/releases/latest). To build
it yourself:

**Prerequisites**

- Windows 10 or 11, x64
- Visual Studio 2022 or newer with the **Desktop development with C++** workload
- Qt 6 for MSVC 64-bit (6.8 or newer)
- PowerShell 7, Git; Inno Setup 6 to build the installer

**Steps**

```powershell
git clone https://github.com/kk68/ArtemisSDR-NXT.git
cd ArtemisSDR-NXT
.\rebuild-and-launch.ps1            # build, deploy and launch
.\rebuild-installer-cpu.ps1         # build the CPU-only installer
```

Details, test targets and the architecture are in [TECHNICAL.md](TECHNICAL.md).

## For contributors

- Read [AGENTS.md](AGENTS.md) (conventions, build, radio-safety rules),
  [CONTRIBUTING.md](CONTRIBUTING.md) and [CONSTITUTION.md](CONSTITUTION.md).
- SunSDR2 code lives in `src/core/backends/sunsdr/`, ANAN code in
  `src/core/backends/anan/`; status is tracked in
  [docs/sunsdr/FEATURE_LEDGER.md](docs/sunsdr/FEATURE_LEDGER.md) and
  [docs/anan/README.md](docs/anan/README.md).
- Transmit safety is not negotiable: every transmit request goes through one TX
  session controller, MOX/TUNE is never persisted, and tests cannot key a real
  radio.

Pull requests against `main` are welcome.

## License

ArtemisSDR-NXT is licensed under the **GNU General Public License v3** — see
[LICENSE](LICENSE). Every distributed build is accompanied by its source.

It is derived from [AetherSDR](https://github.com/aethersdr/AetherSDR). The
inherited code remains subject to the AetherSDR contributors' copyright and the
GPL v3. K0KOZ modified it from upstream commit `586223de` (2026-08-26) onward:
native SunSDR2 DX and ANAN-7000DLE support, the associated display, persistence,
runtime-pack, audio and workflow changes, and the ArtemisSDR-NXT rebrand
(2026-11-30). Third-party components keep their own licences — see
[THIRD_PARTY_LICENSES](THIRD_PARTY_LICENSES).

## Acknowledgments

- **AetherSDR** — Jeremy (KK7GWY) and the AetherSDR contributors, for the
  application this is built on.
- **WDSP** — Warren Pratt (NR0V) and contributors, the DSP engine at the heart
  of it.
- **Thetis** — Richard Samphire (MW0LGE) and the Thetis community, and the
  openHPSDR / PowerSDR lineage, for the ANAN reference behaviour.
- The amateur radio community, for decades of making radios and software talk
  to each other.

73!
