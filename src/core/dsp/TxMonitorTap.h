// =================================================================
// src/core/dsp/TxMonitorTap.h  (AetherSunSDR)
// =================================================================
//
// The host-side transmit monitor (the MON button) for radios AetherSDR
// modulates itself: SunSDR and ANAN.
//
// A Flex radio implements MON on the radio and sends the result down the
// RX audio stream. A host-modulated radio has no such stream — the only
// signal that exists is the WDSP TXA output, the 192 kHz complex IQ the
// backend is about to put on the wire. This tap reads that IQ AFTER every
// stage of TX processing (mic gain, peak guard, EQ/VST rack, compressor,
// leveler, ALC, CFIR and the bandpass) and turns it back into audio so the
// operator hears what actually goes on the air, not the microphone:
//
//   192 kHz IQ ──► mode-aware demod ──► 8:1 FIR decimate ──► DC block
//              ──► gain ──► 24 kHz mono blocks ──► handler
//
// The design is the ArtemisSDR-Next MON loopback (WdspTxChannel.EmitMonitor
// → MonitorDemod → SunSdrAudioDecimator → MonitorGate), bench-validated
// there on 2026-05-06, re-expressed for this engine: the output rate is the
// engine's native 24 kHz so the backend can hand the blocks to the ordinary
// RX audio bus (IRadioBackend::audioFrameReady), which is idle during TX on
// both families. Demod per mode, as there:
//
//   SSB / CW / DIG / DSB : Re(z). The TXA bandpass leaves one sideband at
//                          baseband, and the real lane of a one-sided
//                          spectrum is the audio that produced it. For DSB
//                          WDSP writes the audio into both lanes, so the
//                          real lane is the modulating audio as well (the
//                          envelope would be its rectified magnitude).
//   AM                   : |z|, the envelope an AM receiver hears; the
//                          carrier becomes DC and the DC blocker removes it.
//   NFM                  : phase derivative, scaled so full deviation is
//                          full scale.
//
// Everything runs on whichever thread calls the TX DSP (the GUI thread for
// voice, the ANAN pacer thread for a two-tone TUNE). No allocation after
// construction; the enable/gain/demod knobs are atomics so the applet can
// flip them from the GUI thread mid-over.
//
// Modification history (AetherSunSDR):
//   2026-09-23 — Written by Kosta Kanchev (KK68) with AI-assisted
//                transformation via Anthropic Claude Code. MON was a stored
//                flag with no audio behind it on SunSDR and ANAN.
// =================================================================

#pragma once

#include <QByteArray>

#include <array>
#include <atomic>
#include <cstddef>
#include <functional>
#include <span>

namespace AetherSDR::dsp {

class TxMonitorTap final {
public:
    enum class Demod : int {
        RealLane = 0,   // SSB, CW, DIGU/DIGL, DSB
        Envelope = 1,   // AM
        Fm = 2,         // NFM
    };

    static constexpr int kInputRateHz = 192'000;
    static constexpr int kOutputRateHz = 24'000;
    static constexpr std::size_t kDecimation = kInputRateHz / kOutputRateHz;   // 8
    // Hamming-windowed sinc, odd length for linear phase. 63 taps at 192 kHz
    // gives a ~10 kHz transition, so with the cutoff at 7 kHz the stopband
    // starts near 12 kHz: everything that could fold into the 0..5 kHz audio
    // band after 8:1 decimation (19 kHz and up) sits well inside it. Group
    // delay 31 samples = 161 µs.
    static constexpr std::size_t kTaps = 63;
    static constexpr double kCutoffHz = 7'000.0;
    // Blocks handed to the handler: 10 ms at 24 kHz. Small enough to keep
    // the monitor responsive, large enough that the RX bus is not flooded
    // with 1.3 ms fragments (one per TXA cycle).
    static constexpr std::size_t kEmitSamples = 240;
    static constexpr double kDcBlockHz = 20.0;
    static constexpr double kDefaultFmDeviationHz = 5'000.0;

    using Handler = std::function<void(std::span<const float> mono24k)>;

    TxMonitorTap();

    // The consumer of 24 kHz mono blocks. Set once, before any session.
    void setHandler(Handler handler);

    // Operator knobs, safe from any thread. Enabling from off re-arms a
    // state reset on the DSP thread so a stale decimator/FM history from
    // the previous over cannot ring into the first block.
    void setEnabled(bool on) noexcept;
    [[nodiscard]] bool enabled() const noexcept;
    void setGain(float linear) noexcept;
    [[nodiscard]] float gain() const noexcept;
    void setDemod(Demod demod) noexcept;
    [[nodiscard]] Demod demod() const noexcept;
    void setFmDeviationHz(double deviationHz) noexcept;

    // Clear every stateful stage. Called by the TX DSP at session begin.
    void reset() noexcept;

    // One TXA output block: I/Q lanes of equal length at 192 kHz. Cheap
    // no-op while disabled.
    void push(std::span<const float> i, std::span<const float> q) noexcept;

    // Pure per-block demodulators, exposed for tests.
    static void demodRealLane(std::span<const float> i, std::span<const float> q,
                              std::span<float> audio) noexcept;
    static void demodEnvelope(std::span<const float> i, std::span<const float> q,
                              std::span<float> audio) noexcept;
    static void demodFm(std::span<const float> i, std::span<const float> q,
                        std::span<float> audio, double& phasePrev,
                        double scale) noexcept;
    [[nodiscard]] static std::span<const float> coefficients() noexcept;

private:
    static constexpr std::size_t kMaxBlock = 256;   // one TXA cycle at 192 kHz

    void resetUnlocked() noexcept;
    void decimateInto(std::span<const float> audio) noexcept;
    void emitSample(float sample) noexcept;

    Handler m_handler;
    std::atomic<bool> m_enabled{false};
    std::atomic<bool> m_resetPending{false};
    std::atomic<float> m_gain{1.0F};
    std::atomic<int> m_demod{static_cast<int>(Demod::RealLane)};
    std::atomic<double> m_fmScale{0.0};

    std::array<float, kMaxBlock> m_audio{};
    std::array<float, kTaps> m_history{};
    std::size_t m_historyHead = 0;
    std::size_t m_phase = 0;
    double m_fmPhasePrev = 0.0;
    float m_dcIn = 0.0F;
    float m_dcOut = 0.0F;
    std::array<float, kEmitSamples> m_pending{};
    std::size_t m_pendingFill = 0;
};

// The RX audio bus carries interleaved stereo float32 at 24 kHz; the
// monitor is mono, so duplicate it into both channels.
[[nodiscard]] QByteArray txMonitorStereoFrame(std::span<const float> mono24k);

} // namespace AetherSDR::dsp
