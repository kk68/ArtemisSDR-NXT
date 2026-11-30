// =================================================================
// src/core/backends/anan/AnanTxDsp.h  (AetherSunSDR)
// =================================================================
//
// The host modulator for the ANAN DUC: one WDSP TXA channel taking 48 kHz
// mono microphone blocks of 64 samples and producing 192 kHz complex IQ,
// 256 samples per block, which AnanTxPacketizer regroups into the 240-sample
// DUC packets. The DUC runs at 192 kHz natively, so unlike the SunSDR
// (39.0625 kHz wire) there is no rate converter between TXA and the wire.
//
// Copied in shape from sunsdr::SunSdrTxDsp (the same TXA configuration, the
// same input peak guard, the same session discipline); the differences are
// the packetizer and the absence of the VHF output profile.
//
// Modification history (AetherSunSDR):
//   2026-09-14 — Written by Kosta Kanchev (KK68) with AI-assisted
//                transformation via Anthropic Claude Code. Phase A4/T0.
// =================================================================

#pragma once

#include "core/backends/anan/AnanTxStream.h"
#include "core/dsp/TxMonitorTap.h"
#include "core/dsp/WdspChannel.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>

namespace AetherSDR::anan {

enum class AnanTxMode {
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

struct AnanTxFilter {
    double lowHz = 100.0;
    double highHz = 3000.0;
};

class AnanTxDsp final {
public:
    static constexpr std::size_t kInputSamples = 64;
    // WDSP TXA processing block at kDspRateHz; was 4096 (cmaster.c:185).
    // Each partitioned-convolution stage (bandpass, CFIR, the processor's
    // second bandpass) adds one block of latency on top of its filter's
    // group delay, and WDSP pins the TX filters at max(2048, block) taps,
    // so 1024 keeps the same skirts while cutting each stage from ~64 ms to
    // ~21 ms in PTT-to-RF and in MON (KK68, 2026-09-24). Same as SunSDR.
    static constexpr std::size_t kDspBlockSize = 1024;
    static constexpr std::size_t kOutputSamples = 256;
    static constexpr int kInputRateHz = 48'000;
    static constexpr int kDspRateHz = 96'000;
    static constexpr int kOutputRateHz = kDucRateHz;
    static constexpr double kAmCarrierLevel = 0.5;
    static constexpr double kNfmDeviationHz = 5000.0;

    using PacketHandler = AnanTxPacketizer::Handler;

    bool configure(AnanTxMode mode, AnanTxFilter filter, std::string* error = nullptr);
    bool setMode(AnanTxMode mode, AnanTxFilter filter) noexcept;
    bool setMicrophoneGain(double linearGain) noexcept;
    bool setCfirEnabled(bool enabled) noexcept;
    bool setProcessor(bool enabled, double gainDb) noexcept;
    bool setLevelerEnabled(bool enabled) noexcept;
    void setPacketHandler(PacketHandler handler);

    bool beginSession() noexcept;
    void endSession() noexcept;
    bool processMicrophone(std::span<const float> mono) noexcept;

    [[nodiscard]] bool configured() const noexcept { return bool(m_channel); }
    // The TXA channel, for PureSignal control and feedback (the calibrator
    // lives inside it). Null until configure().
    [[nodiscard]] WdspChannel* wdsp() noexcept { return m_channel.get(); }
    // The operator's MON tap on the TXA output (see TxMonitorTap.h). The
    // demodulator follows the mode set by configure()/setMode(); the backend
    // owns enable, gain and the handler.
    [[nodiscard]] AetherSDR::dsp::TxMonitorTap& monitor() noexcept { return m_monitor; }
    [[nodiscard]] static AetherSDR::dsp::TxMonitorTap::Demod monitorDemod(
        AnanTxMode mode) noexcept;
    [[nodiscard]] bool sessionActive() const noexcept { return m_sessionActive; }
    [[nodiscard]] std::uint64_t processedBlocks() const noexcept { return m_processedBlocks; }
    [[nodiscard]] std::uint64_t underruns() const noexcept { return m_underruns; }
    [[nodiscard]] std::uint64_t errors() const noexcept { return m_errors; }
    [[nodiscard]] double microphonePeakDbfs() const noexcept { return m_microphonePeakDbfs; }
    [[nodiscard]] double iqPeakDbfs() const noexcept { return m_iqPeakDbfs; }
    [[nodiscard]] static AnanTxFilter defaultFilter(AnanTxMode mode) noexcept;
    [[nodiscard]] static bool parseMode(const std::string& name, AnanTxMode& out) noexcept;

private:
    [[nodiscard]] static WdspChannel::Mode wdspMode(AnanTxMode mode) noexcept;

    std::unique_ptr<WdspChannel> m_channel;
    AnanTxPacketizer m_packetizer;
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

} // namespace AetherSDR::anan
