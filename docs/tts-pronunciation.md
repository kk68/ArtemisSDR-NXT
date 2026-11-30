# Send Assist ham pronunciation

Send Assist prepares spoken text before synthesis. Sending bare uppercase
letters leaves pronunciation up to the voice/accent; Qwen Ryan previously
received `Q R Z`, which could produce “zee.” The built-in rule now sends
`cue ar zet`. This is deterministic text preparation, not an instruction that
requires the model to understand radio jargon. No extra inference pass is added.

## Research and decisions

- [ARRL Operating Aids](https://www.arrl.org/operating-aids) supplies the common
  Q-signal vocabulary, phonetic alphabet, and report conventions. We spell
  Q-signals by letter name; we do not replace them with their definitions.
  Its signal-report examples support reading report digits separately while
  reading the excess strength as a number, e.g. `report 59+20`.
- [Lodi ARC, March 2021, page 4](https://lodiarc.org/members/newsletter/2021-03-newsletter.pdf)
  discusses “Q-R-Zed” and distinguishes this letter name from phonetic Zulu.
  **Zet is the operator-requested default in this fork**, not a claim that all
  English-speaking amateurs use that spelling. An override can select zed or zee.
- [WSJT-X User Guide](https://wsjt.sourceforge.io/wsjtx-main_en.html) identifies
  the digital modes and explicitly gives WSPR's pronunciation as “whisper.”
  Mode names are handled before the callsign heuristic, so FT8 and Q65 do not
  become phonetic callsigns. Other mode/initialism letter-name respellings are
  implementation choices, not assertions of a mandatory worldwide accent.

Callsign phonetics stay separate: `K0KOZ` becomes
`Kilo zero Kilo Oscar Zulu`, including **Zulu** for its Z.
The existing optional niner setting still applies to callsign/report digits.

## Built-in examples

| Typed text | Text sent for synthesis |
|---|---|
| `QRZ?`, `qrz?`, `Q-R-Z?` | `cue ar zet?` |
| `QRZ.com` | `cue ar zet dot com` |
| `CQ DX` | `see cue dee ex` |
| `QSL QSO QTH` | `cue ess ell cue ess oh cue tee aitch` |
| `QRM QRN QSB` | `cue ar em cue ar en cue ess bee` |
| `QSY QRP QRT` | `cue ess why cue ar pee cue ar tee` |
| `QSLs QSOs` | `cue ess ells cue ess ohs` |
| `SSB USB LSB CW` | `ess ess bee you ess bee ell ess bee see double-you` |
| `FT8 FT4 PSK31` | `eff tee eight eff tee four pee ess kay thirty-one` |
| `JT65 Q65 WSPR` | `jay tee sixty-five cue sixty-five whisper` |
| `S9 S9+20 TX RX VOX` | `ess nine ess nine plus 20 tee ex ar ex vox` |
| `report 59+20` | `report five nine plus 20` |
| `14.250MHz` | `one four point two five zero megahertz` |
| `100W`, `1kW`, `40m` | `100 watts`, `1 kilowatt`, `40 meters` |
| `SRI AGN TNX TU` | `sorry again thanks thank you` |

All common Q-signals listed by ARRL are included. Other uppercase three-letter
Q tokens are spelled by letter name without asserting that they are valid
Q-signals. Common Q-signals accept lowercase and dotted/hyphenated forms.
The vocabulary also covers common RF/equipment initialisms and WSJT modes.
It is not an exhaustive slang dictionary. Ambiguous lowercase words such as
`am`, `if`, `pa`, and `hi` remain ordinary prose; uppercase abbreviations can be
ambiguous and should be typed deliberately or overridden. Numbers representing
power/band units remain natural numbers. Unit suffixes follow the shown casing.

## Personal pronunciation rules

Open **Send Assist settings → How text is spoken → Pronunciation overrides…**.
Enter one exact token and spoken form per line:

```text
# Optional personal choices; built-ins need not be copied here.
QRZ = cue ar zed
QTH = cue tee aitch
K0KOZ = kay zero kay oh zet
```

Save, then use the panel's **Preview** with your own text. The editor itself
never keys or plays anything. Blank contents restore built-ins. Overrides are
case-insensitive whole-token matches, preserve surrounding punctuation, and
apply before built-in preparation—even with automatic spelling disabled.
Replacement text is used literally once; rules cannot recurse. A `Z = zed`
entry affects a standalone Z, not the Z inside QRZ: override `QRZ` explicitly.

Limits: 128 unique rules, 8192 total characters, 32 characters per token,
160 per spoken form. Invalid/duplicate rules do not partially replace saved
rules. Rules persist under `SendAssist/Pronunciations` in AppSettings. Text
already queued for an over keeps its existing preparation. Changed spoken text
naturally gets a different speech-cache key.

The lexicon applies to typed Preview, Speak and macros. The voice-library's
fixed sample is independent of personal text preparation. Actual pronunciation
remains voice-dependent: these readable respellings are not a phoneme/SSML
interface, and the audio should be checked in Preview when choosing a voice.
No claim is made that every supported voice has been listening-tested.
