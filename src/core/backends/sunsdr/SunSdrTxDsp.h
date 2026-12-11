#pragma once

#include "SunSdrTxStream.h"
#include "core/dsp/TxMonitorTap.h"
#include "core/dsp/WdspChannel.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>

namespace AetherSDR::sunsdr {

enum class SunSdrTxMode {
    Lsb,
    Usb,
    Dsb,
    Am,
    Cwl,
    Cwu,
    Digl,
    Digu,
    Nfm,
};

struct SunSdrTxFilter {
    double lowHz = 100.0;
    double highHz = 3000.0;
};

class SunSdrTxDsp final {
public:
    static constexpr std::size_t kInputSamples = 64;
    // WDSP TXA processing block at kDspRateHz. Every partitioned-convolution
    // stage (the always-on bandpass, CFIR, the processor's second bandpass)
    // adds one block of latency on top of its filter's group delay, so this
    // is the biggest single term in PTT-to-RF and in the MON loopback. WDSP
    // pins the TX filters at max(2048, block) taps, so 1024 keeps the same
    // 2048-tap skirts as the cmaster reference's 4096 while cutting each
    // stage from ~64 ms to ~21 ms (KK68, 2026-09-24). Thetis exposes the
    // same knob as "TX buffer size".
    static constexpr std::size_t kDspBlockSize = 1024;
    static constexpr std::size_t kOutputSamples = 256;
    static constexpr int kInputRateHz = 48000;
    static constexpr int kDspRateHz = 96000;
    static constexpr int kOutputRateHz = 192000;
    static constexpr double kAmCarrierLevel = 0.5;
    static constexpr double kNfmDeviationHz = 5000.0;

    using PacketHandler = SunSdrTxResampler::PacketHandler;

    bool configure(SunSdrTxMode mode, SunSdrTxFilter filter,
                   std::string* error = nullptr);
    bool setMode(SunSdrTxMode mode, SunSdrTxFilter filter) noexcept;
    bool setMicrophoneGain(double linearGain) noexcept;
    bool setCfirEnabled(bool enabled) noexcept;
    bool setProcessor(bool enabled, double gainDb) noexcept;
    // FM repeater access tone; ignored by the modulator outside FM.
    bool setCtcss(bool enabled, double toneHz) noexcept;
    bool setLevelerEnabled(bool enabled) noexcept;
    void setVhfOutputProfile(bool enabled) noexcept;
    void setPacketHandler(PacketHandler handler);

    bool beginSession() noexcept;
    void endSession() noexcept;
    bool processMicrophone(std::span<const float> mono) noexcept;

    // The operator's MON tap on the TXA output (see TxMonitorTap.h). The
    // demodulator follows the mode set by configure()/setMode(); the backend
    // owns enable, gain and the handler.
    [[nodiscard]] AetherSDR::dsp::TxMonitorTap& monitor() noexcept { return m_monitor; }
    [[nodiscard]] static AetherSDR::dsp::TxMonitorTap::Demod monitorDemod(
        SunSdrTxMode mode) noexcept;

    [[nodiscard]] bool configured() const noexcept;
    [[nodiscard]] std::uint64_t processedBlocks() const noexcept;
    [[nodiscard]] std::uint64_t underruns() const noexcept;
    [[nodiscard]] std::uint64_t errors() const noexcept;
    [[nodiscard]] double microphonePeakDbfs() const noexcept;
    [[nodiscard]] double iqPeakDbfs() const noexcept;
    [[nodiscard]] static SunSdrTxFilter defaultFilter(SunSdrTxMode mode) noexcept;

private:
    [[nodiscard]] static WdspChannel::Mode wdspMode(SunSdrTxMode mode) noexcept;
    [[nodiscard]] static SunSdrTxFilter wireFilter(
        SunSdrTxMode mode, SunSdrTxFilter audioFilter) noexcept;

    std::unique_ptr<WdspChannel> m_channel;
    SunSdrTxResampler m_resampler;
    AetherSDR::dsp::TxMonitorTap m_monitor;
    std::array<float, kInputSamples> m_inputI{};
    std::array<float, kInputSamples> m_inputQ{};
    std::array<float, kOutputSamples> m_outputI{};
    std::array<float, kOutputSamples> m_outputQ{};
    std::array<std::complex<float>, kOutputSamples> m_complexOutput{};
    std::uint64_t m_processedBlocks = 0;
    std::uint64_t m_underruns = 0;
    std::uint64_t m_errors = 0;
    double m_microphonePeakDbfs = -140.0;
    double m_iqPeakDbfs = -140.0;
    bool m_sessionActive = false;
    double m_microphoneGain = 1.0;
    double m_peakGuardGain = 1.0;
};

} // namespace AetherSDR::sunsdr
