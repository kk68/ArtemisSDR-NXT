# Digital-voice codec plugins

ArtemisSDR-NXT decodes DMR and System Fusion call signalling on its own:
DMR talker and talkgroup IDs, time slot and colour code; Fusion callsigns,
repeaters and DG-ID; and the start and end of each call. Hearing what is
said needs an AMBE+2 voice codec. ArtemisSDR-NXT does not
include one, and its installers never ship one.

To hear speech, you install a codec **plugin**: a small library that follows
the interface in [`sdk/dvcodec/dvcodec_abi.h`](../sdk/dvcodec/dvcodec_abi.h).
Without one, everything else in the DMR and Fusion tabs still works.

## Before you install a codec

AMBE and AMBE+2 are proprietary vocoders from Digital Voice Systems, Inc.
(DVSI). Software implementations exist. Whether you may use one can depend on
patents and licences in your country, and on when you read this. **You are
responsible for any codec you install.** The ArtemisSDR-NXT project does not
distribute, build, link to or endorse any particular implementation.

A licensed route is hardware: a DVSI AMBE-3000 vocoder chip, sold in USB
sticks for hotspot and repeater use, carries its own licence. A plugin that
drives such a chip uses the same interface as a software one.

## Installing a plugin

1. Get or build a plugin for your platform.
2. In ArtemisSDR-NXT, open **DMR** or **Fusion** and press **Open codec folder...**. On
   Windows this is `%LOCALAPPDATA%\ArtemisSDR-NXT\codecs\`.
3. Put the plugin in that folder with this name:

   | Platform | File name |
   |---|---|
   | Windows | `dvcodec.dll` |
   | Linux | `libdvcodec.so` |
   | macOS | `libdvcodec.dylib` |

4. Press **Start** on the DMR or Fusion tab again. You don't need to restart the app.
   The footer shows `Voice: <plugin name>`. If it doesn't, the session log
   has a `DMR ...` line saying why the plugin was not loaded.

A plugin next to the application binary is also used, and it is checked
first. The per-user folder is preferred because updates don't touch it.

During a call (DMR: the first time slot carrying voice; Fusion: DN mode),
decoded speech replaces slice A's audio,
which would otherwise be the raw digital buzz. Speech starts about 120 ms
after the first voice frame. Normal audio returns about 300 ms after the last
one. Volume, mute and audio routing are the slice's usual controls.

## Writing a plugin

The interface is a plain C ABI, so a plugin can be written in any language
that can export C functions. The header is MIT-licensed. You can license
your plugin however you choose.

Required exports (C linkage):

| Function | Purpose |
|---|---|
| `int dvcodec_abi(void)` | Returns `DVCODEC_ABI_VERSION` (1). |
| `const char* dvcodec_name(void)` | Name shown in the app, UTF-8. |
| `void* dvcodec_open(int mode)` | One decoder per voice stream; `NULL` if the mode is unsupported. |
| `int dvcodec_decode(void*, const unsigned char* frame, short pcm[160])` | One 20 ms frame (size by mode, below) to 160 samples, 16-bit, 8 kHz mono. Returns corrected bit errors, or -1 if the frame is unusable. |
| `void dvcodec_close(void*)` | Frees a decoder. |

Optional exports:

| Function | Purpose |
|---|---|
| `unsigned dvcodec_modes(void)` | Bitmask of supported modes, `1 << mode`. If it's absent, the app assumes DMR only. |
| `int dvcodec_encode(void*, const short pcm[160], unsigned char frame[9])` | Reserved for transmit. Not used yet. |

Modes:

- **1, DMR AMBE+2.** 9 bytes: one 72-bit voice frame exactly as it is on air: still
  interleaved and FEC-protected, in transmission order, packed MSB first.
  In a 264-bit voice burst, frame 1 is bits 0–71, frame 2 is bits 72–107
  followed by 156–191, and frame 3 is bits 192–263. The plugin does the
  deinterleaving, error correction and descrambling.
- **2, D-STAR AMBE.** 9 bytes: the 72 voice bits of one D-STAR voice
  frame. Reserved; the D-STAR receiver doesn't use plugins yet.
- **3, AMBE+2 parameters.** 7 bytes: the 49 AMBE+2 voice parameter bits
  with all channel coding already removed, in the order C0 (12), C1 (12),
  C2 (11), C3 (14), packed MSB first; the last 7 bits are zero. This is
  mbelib's `ambe_d` order. System Fusion DN mode uses it: the app undoes
  the voice channel's interleaving, whitening and bit repetition.

Advertise the modes you support with `dvcodec_modes()`. A plugin without
it is treated as DMR only, so Fusion speech needs mode 3 and
`dvcodec_modes()`.

Threading: the app calls each handle from one thread at a time. It may use
several handles at once.

### Checking a plugin

- **DMR silence frame.** `B9 E8 81 52 61 73 00 2A 6B` is the frame a DMR
  radio sends when nothing is said. A correct mode-1 decoder returns 0
  errors and output close to silence (RMS well under 50).
- **AMBE+2 silence parameters.** The same silence as mode 3 is
  `F8 01 A9 9F 8C E0 80`. A correct mode-3 decoder gives the same
  near-silence.
- **Real calls.** Each DMR call heard is logged with its voice frame count.
  With `ARTEMIS_DV_CAPTURE=1` set before launch, the DMR and Fusion tabs
  record each signal that rises 8 dB over the channel's noise floor (1 s
  of pre-roll, up to 30 s, at most 20 files) to
  `%LOCALAPPDATA%\ArtemisSDR-NXT\dv-captures\` for offline testing.
  `sigid_classifier_test <file>` identifies what is in such a file.

The repository's own test plugin,
[`tests/dvcodec_tone_plugin.c`](../tests/dvcodec_tone_plugin.c), is a
complete minimal example. It produces a tone, not speech.
`dvcodec_loader_test` uses it to check the app's loader.

## For contributors

Codec implementations, and binaries or download links for them, do not go in
this repository. `.gitignore` ignores `codecs/` and `dvcodec`/`libdvcodec`
libraries. The Windows installer and MSIX packaging exclude them even if one
is in the deploy folder. Changes to the interface go in
`sdk/dvcodec/dvcodec_abi.h`. Only additions that are optional to implement
keep ABI version 1; anything else bumps it.
