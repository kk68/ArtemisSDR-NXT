# PortAudio Windows audio path

## Scope

Windows builds expose an opt-in PortAudio PC audio path with ASIO, WASAPI,
WDM-KS, DirectSound, and MME host APIs. The existing
Qt Multimedia path remains the default and keeps its current WASAPI devices,
format negotiation, buffering, and recovery behavior.

The PortAudio path owns one persistent full-duplex callback stream. ASIO is
not implemented as independent capture and playback streams because many ASIO
drivers are single-client, and the authorized Artemis implementation records a
MOTU failure mode where an input-only stream does not pump and reopening the
driver at MOX leaves it unavailable. Capture is discarded while TX is idle and
is admitted to the existing TX voice pipeline only after that pipeline is
armed. ASIO code therefore supplies PCM; it does not key or unkey the radio.

Non-ASIO host APIs may select different input and output endpoints and any
channels exposed by those endpoints. The callback maps those channels into the
engine's stereo format without allocation. ASIO uses the same driver for both
directions, as required by PortAudio's ASIO host implementation.

The real-time callback performs only bounded lock-free ring operations, atomic
counter updates, channel mapping, gain multiplication, interpolation, and
silence fill. Independent device clocks are matched with smoothly interpolated
one-frame adjustments rather than discontinuous sample drops or repeats. Qt signaling, logging,
allocation, DSP, resampling, packetization, and radio control remain on the
AudioEngine thread.

## Operator controls

Radio Setup -> Audio provides:

- audio-path selection;
- PortAudio host-API selection;
- independent input and output device selection by stable name;
- sample rate;
- driver hardware-buffer request;
- application ring-buffer size;
- independent left/right input and output channel selectors;
- the ASIO driver's native control panel; and
- runtime callback, underrun, overrun, queue, and status-flag diagnostics.

The application ring is clamped to at least four requested hardware callbacks.
Settings are stored through `AppSettings`. Numeric PortAudio device indexes are
never persisted because enumeration order is not stable.

## Provenance and licensing

The PortAudio snapshot under `third_party/portaudio` comes from the authorized
ArtemisSDR-Next tree. Its detailed upstream commit and float-format provenance
are recorded in `third_party/portaudio/README.aethersdr.md`. PortAudio is MIT
licensed. The Steinberg ASIO SDK is deliberately excluded from Git and from the
source tree: PortAudio's CMake integration downloads it into `build-windows`
during a Windows build, subject to Steinberg's license.

No SunSDR wire behavior was inferred or changed for this feature, and no packet
capture was used.
