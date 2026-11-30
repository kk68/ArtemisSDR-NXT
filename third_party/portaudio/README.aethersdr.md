# PortAudio provenance

This source tree was imported on 2026-09-02 from the authorized private
`ArtemisSDR-Next` checkout at `native/third_party/portaudio/`.

The Artemis tree records its own origin as `kk68/ArtemisSDR` commit `5c5f0fd7`:
PortAudio 19.7.0 plus the focused MW0LGE double-precision sample-format changes.
Those changes are marked `[2.10.3.11]MW0LGE portaudio` in the imported source.
The PortAudio MIT license is preserved in `LICENSE.txt`.

The Steinberg ASIO SDK is not stored in this repository. Since version 2.3.4
it is dual-licensed (Steinberg ASIO License or GPL v3); ArtemisSDR-NXT uses it
under the GPL v3 option (see THIRD_PARTY_LICENSES). On Windows, PortAudio's CMake build
downloads the SDK from Steinberg into the generated build directory when
`PA_USE_ASIO` is enabled. Generated SDK files and binaries must remain outside
Git.

AetherSDR uses this dependency only for its optional PortAudio audio path. The
existing Qt Multimedia path remains the default and continues to own normal
Windows WASAPI operation.

The inherited Artemis-only exclusion of the driver named by
`HKCU\\SOFTWARE\\ArtemisSDR\\ASIOdrivername` is removed. Artemis needs that
guard because it can run cmASIO beside PortAudio. Aether owns one native
PortAudio stream, so applying the guard here made the selected MOTU driver
impossible to enumerate or open.
