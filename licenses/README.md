# Licence texts shipped with ArtemisSDR-NXT

ArtemisSDR-NXT is licensed under the GNU General Public License v3
(`GPL-3.0.txt`, identical to `LICENSE` at the repository root). The summary of
every third-party component, with copyright holders, versions and upstream
locations, is `THIRD_PARTY_LICENSES` at the repository root. This folder holds
the full licence and notice texts those components require. The Windows
installer copies this folder to `{app}\licenses`, and `LICENSE` and
`THIRD_PARTY_LICENSES` to `{app}`.

Where the Corresponding Source is: `SOURCE-OFFER.md`.

Every file here is an unmodified copy of the upstream text, except
`FFmpeg-NOTICE.txt`, `ONNXRuntime.txt`, `SOURCE-OFFER.md` and this README, which
are ArtemisSDR-NXT notices, and `Qt-third-party-notices.txt`, which is generated
from the Qt kit's SPDX SBOMs with the licence texts appended unmodified.

## Generic licence texts

| File | Licence | Used by |
|---|---|---|
| `GPL-3.0.txt` | GPL v3 | ArtemisSDR-NXT; crdv; SmartSDR-DSP helper; Steinberg ASIO SDK (GPL v3 option); hidapi (GPL v3 option) |
| `GPL-2.0.txt` | GPL v2 (from Qt's LICENSES/GPL-2.0-only.txt) | GPL-2.0-or-later components used under GPL v3: WDSP, FFTW, Dire Wolf derivation, aether-vst-bridge |
| `LGPL-3.0.txt` | LGPL v3 (read together with `GPL-3.0.txt`) | Qt 6.11.1, QGeoView |
| `LGPL-2.1.txt` | LGPL v2.1 (from the FFmpeg 7.1.3 release) | FFmpeg 7.1.3, libspecbleach, libmspack |

## Per-component files

| Component | Files |
|---|---|
| Qt 6.11.1 and its bundled third-party code (libjpeg-turbo, libpng, libtiff, libwebp, FreeType, HarfBuzz, PCRE2, zlib, Unicode data, md4c, TLSF, dr_libs, ...) | `Qt-third-party-notices.txt` |
| FFmpeg 7.1.3 | `FFmpeg-NOTICE.txt`, `FFmpeg-LICENSE.md`, `LGPL-2.1.txt` |
| FFTW 3 | `FFTW-COPYRIGHT.txt`, `FFTW-COPYING.txt` |
| PortAudio 19.7.0 (MW0LGE variant) | `PortAudio.txt` |
| Steinberg ASIO SDK 2.3.4 (GPL v3 option) | `ASIO-SDK.txt`, `GPL-3.0.txt` |
| Steinberg VST3 SDK 3.8.0 | `VST3-SDK.txt` |
| ONNX Runtime 1.27.0 | `ONNXRuntime.txt`, `ONNXRuntime-LICENSE.txt`, `ONNXRuntime-ThirdPartyNotices.txt` |
| DeepFilterNet | `DeepFilterNet-LICENSE.md`, `DeepFilterNet-LICENSE-MIT.txt`, `DeepFilterNet-LICENSE-APACHE.txt` |
| hidapi 0.14.0 | `hidapi-LICENSE.txt`, `hidapi-LICENSE-gpl3.txt`, `hidapi-LICENSE-bsd.txt`, `hidapi-LICENSE-orig.txt` |
| QtKeychain 0.16.0 | `QtKeychain-COPYING.txt` |
| libmspack | `libmspack-COPYING.LIB.txt` |
| libmodem_core (libmodem subset) | `libmodem_core-LICENSE.txt` |
| DSEG fonts | `DSEG-OFL.txt` |
| Inter font | `Inter-OFL.txt` |
| Country flag atlas (flag-icons) | `flag-icons-LICENSE.txt` |
| WDSP 2.10 | `WDSP-LICENSE.txt` |
| RNNoise | `RNNoise-COPYING.txt` |
| libspecbleach | `libspecbleach-LICENSE.txt` |
| r8brain-free-src | `r8brain-LICENSE.txt` |
| RtMidi | `RtMidi-LICENSE.txt` |
| ggmorse | `ggmorse-LICENSE.txt` |
| Eclipse Mosquitto | `Mosquitto-LICENSE.txt`, `Mosquitto-epl-v20.txt`, `Mosquitto-edl-v10.txt` |
| RADAE | `RADAE-LICENSE.txt` |
| opus-rade | `opus-rade-LICENSE.txt` |
| zlib (in-tree, and inside the FFmpeg DLLs) | `zlib-LICENSE.txt` |
| whisper.cpp / ggml | `whisper.cpp-LICENSE.txt` |
| QGeoView | `QGeoView-LICENSE.txt` |
| crdv | `crdv-LICENSE.txt` |
| SmartSDR-DSP ThumbDV helper | `smartsdr-dsp-LICENSE.txt` |

Components with no licence text to ship: SQLite (public domain), the AD1C
`cty.dat` country file (attribution only, in `THIRD_PARTY_LICENSES`), and the
Microsoft Visual C++ runtime DLLs (redistributed under the Visual Studio licence
terms for distributable code).

## Known gaps

- `Qt-third-party-notices.txt`: Qt's LICENSES folders carry no text for three
  SPDX identifiers referenced by the SBOM: `Unlicense` (dr_libs, which is
  `Unlicense OR MIT-0`; the `MIT-0` text is included and is the option taken),
  and `BSD-Source-Code` and `ISC` (parts of FFmpeg; the ISC notices of the
  affected FFmpeg files are reproduced in `FFmpeg-NOTICE.txt`).
