// =================================================================
// src/core/backends/anan/AnanTxDsp.cpp  (AetherSunSDR)
// =================================================================
// See AnanTxDsp.h.
// =================================================================

#include "AnanTxDsp.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <utility>

namespace AetherSDR::anan {

bool AnanTxDsp::configure(AnanTxMode mode, AnanTxFilter filter, std::string* error)
{
    if (!std::isfinite(filter.lowHz) || !std::isfinite(filter.highHz)
        || filter.lowHz >= filter.highHz) {
        if (error != nullptr) {
            *error = "ANAN TX filter edges are invalid";
        }
        return false;
    }

    WdspChannel::Config config;
    config.direction = WdspChannel::Direction::Transmit;
    config.inputBlockSize = kInputSamples;
    config.dspBlockSize = kDspBlockSize;
    config.inputSampleRate = kInputRateHz;
    config.dspSampleRate = kDspRateHz;
    config.outputSampleRate = kOutputRateHz;
    config.mode = wdspMode(mode);
    config.filterLowHz = filter.lowHz;
    config.filterHighHz = filter.highHz;
    config.blockForOutput = true;
    config.muteDelayUpSec = 0.0;
    config.muteSlewUpSec = 0.010;
    config.muteDelayDownSec = 0.0;
    config.muteSlewDownSec = 0.010;
    config.txAmCarrierLevel = kAmCarrierLevel;
    config.txFmDeviationHz = kNfmDeviationHz;
    config.txCfirEnabled = true;
    config.txEqualizerEnabled = false;
    config.txCfcEnabled = false;
    config.txAlcEnabled = true;
    config.txLevelerEnabled = true;
    config.txCompressorEnabled = false;

    std::unique_ptr<WdspChannel> channel = WdspChannel::create(config, error);
    if (!channel) {
        return false;
    }
    m_channel = std::move(channel);
    m_monitor.setDemod(monitorDemod(mode));
    m_monitor.setFmDeviationHz(kNfmDeviationHz);
    endSession();
    return true;
}

AetherSDR::dsp::TxMonitorTap::Demod AnanTxDsp::monitorDemod(AnanTxMode mode) noexcept
{
    switch (mode) {
    case AnanTxMode::Am:
        return AetherSDR::dsp::TxMonitorTap::Demod::Envelope;
    case AnanTxMode::Nfm:
        return AetherSDR::dsp::TxMonitorTap::Demod::Fm;
    default:
        return AetherSDR::dsp::TxMonitorTap::Demod::RealLane;
    }
}

bool AnanTxDsp::setMode(AnanTxMode mode, AnanTxFilter filter) noexcept
{
    if (!m_channel || m_sessionActive || !m_channel->setMode(wdspMode(mode))
        || !m_channel->setFilter(filter.lowHz, filter.highHz)) {
        return false;
    }
    m_monitor.setDemod(monitorDemod(mode));
    return true;
}

bool AnanTxDsp::setMicrophoneGain(double linearGain) noexcept
{
    if (!m_channel || !std::isfinite(linearGain) || linearGain < 0.0
        || !m_channel->setTxPanelGain(linearGain)) {
        return false;
    }
    m_microphoneGain = linearGain;
    return true;
}

bool AnanTxDsp::setCfirEnabled(bool enabled) noexcept
{
    return m_channel && !m_sessionActive && m_channel->setTxCfirEnabled(enabled);
}

bool AnanTxDsp::setProcessor(bool enabled, double gainDb) noexcept
{
    return m_channel && m_channel->setTxCompressor(enabled, gainDb);
}

bool AnanTxDsp::setLevelerEnabled(bool enabled) noexcept
{
    return m_channel && m_channel->setTxLevelerEnabled(enabled);
}

void AnanTxDsp::setPacketHandler(PacketHandler handler)
{
    m_packetizer.setHandler(std::move(handler));
}

bool AnanTxDsp::beginSession() noexcept
{
    if (!m_channel || !m_channel->reset()) {
        return false;
    }
    m_packetizer.reset();
    m_monitor.reset();
    m_inputI.fill(0.0F);
    m_inputQ.fill(0.0F);
    m_outputI.fill(0.0F);
    m_outputQ.fill(0.0F);
    m_complexOutput.fill({});
    m_processedBlocks = 0;
    m_underruns = 0;
    m_errors = 0;
    m_microphonePeakDbfs = -140.0;
    m_iqPeakDbfs = -140.0;
    m_peakGuardGain = 1.0;
    m_sessionActive = true;
    return true;
}

void AnanTxDsp::endSession() noexcept
{
    m_sessionActive = false;
    m_inputI.fill(0.0F);
    m_inputQ.fill(0.0F);
    m_outputI.fill(0.0F);
    m_outputQ.fill(0.0F);
    m_complexOutput.fill({});
    m_packetizer.reset();
    if (m_channel) {
        m_channel->reset();
    }
}

bool AnanTxDsp::processMicrophone(std::span<const float> mono) noexcept
{
    if (!m_sessionActive || !m_channel || mono.size() != kInputSamples) {
        ++m_errors;
        return false;
    }
    double rawPeak = 0.0;
    for (const float sample : mono) {
        if (std::isfinite(sample)) {
            rawPeak = std::max(rawPeak, static_cast<double>(std::abs(sample)));
        }
    }
    // The SunSDR path's input peak guard: predict the post-PanelGain1 peak,
    // apply one linear gain to the whole block, attack at once, release
    // over 350 ms. A block-constant scale protects TXA without the
    // harmonics that per-sample clipping would add.
    constexpr double targetPeak = 0.85;
    constexpr double releaseMilliseconds = 350.0;
    const double effectivePanelGain = std::max(1.0, std::abs(m_microphoneGain));
    const double requiredGain = rawPeak > 0.0
        ? std::min(1.0, targetPeak / (rawPeak * effectivePanelGain)) : 1.0;
    if (requiredGain < m_peakGuardGain) {
        m_peakGuardGain = requiredGain;
    } else {
        const double blockSeconds = static_cast<double>(kInputSamples) / kInputRateHz;
        const double releaseSeconds = releaseMilliseconds / 1000.0;
        const double releaseCoefficient = 1.0 - std::exp(-blockSeconds / releaseSeconds);
        m_peakGuardGain += (requiredGain - m_peakGuardGain) * releaseCoefficient;
        if (m_peakGuardGain > 0.999999) {
            m_peakGuardGain = 1.0;
        }
    }
    for (std::size_t sample = 0; sample < mono.size(); ++sample) {
        const float value = std::isfinite(mono[sample]) ? mono[sample] : 0.0F;
        // TXA convention: equal microphone samples in both lanes.
        m_inputI[sample] = static_cast<float>(value * m_peakGuardGain);
        m_inputQ[sample] = m_inputI[sample];
    }
    const float microphonePeak = *std::max_element(
        m_inputI.begin(), m_inputI.end(), [](float left, float right) {
            return std::abs(left) < std::abs(right);
        });
    m_microphonePeakDbfs = 20.0 * std::log10(
        std::max(1.0e-7, static_cast<double>(std::abs(microphonePeak))));

    const WdspChannel::ProcessResult result = m_channel->processIq(
        m_inputI, m_inputQ, m_outputI, m_outputQ);
    if (result == WdspChannel::ProcessResult::Underrun) {
        ++m_underruns;
        return false;
    }
    if (result != WdspChannel::ProcessResult::Ok) {
        ++m_errors;
        return false;
    }
    for (std::size_t sample = 0; sample < m_complexOutput.size(); ++sample) {
        m_complexOutput[sample] = {m_outputI[sample], m_outputQ[sample]};
    }
    double iqPeak = 0.0;
    for (const std::complex<float> sample : m_complexOutput) {
        iqPeak = std::max(iqPeak, static_cast<double>(std::abs(sample)));
    }
    m_iqPeakDbfs = 20.0 * std::log10(std::max(1.0e-7, iqPeak));
    // MON reads the same block the DUC gets: what the operator hears is
    // exactly the processed transmit signal.
    m_monitor.push(m_outputI, m_outputQ);
    m_packetizer.push(m_complexOutput);
    ++m_processedBlocks;
    return true;
}

AnanTxFilter AnanTxDsp::defaultFilter(AnanTxMode mode) noexcept
{
    switch (mode) {
    case AnanTxMode::Lsb:
    case AnanTxMode::Digl:
        return {-3000.0, -100.0};
    case AnanTxMode::Usb:
    case AnanTxMode::Digu:
        return {100.0, 3000.0};
    case AnanTxMode::Cwl:
        return {-1000.0, -200.0};
    case AnanTxMode::Cwu:
        return {200.0, 1000.0};
    case AnanTxMode::Dsb:
    case AnanTxMode::Am:
        return {-6000.0, 6000.0};
    case AnanTxMode::Nfm:
        return {300.0, 3000.0};
    }
    return {100.0, 3000.0};
}

bool AnanTxDsp::parseMode(const std::string& name, AnanTxMode& out) noexcept
{
    std::string upper;
    upper.reserve(name.size());
    for (const char c : name) {
        upper.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    }
    if (upper == "LSB") { out = AnanTxMode::Lsb; return true; }
    if (upper == "USB") { out = AnanTxMode::Usb; return true; }
    if (upper == "DSB") { out = AnanTxMode::Dsb; return true; }
    if (upper == "AM" || upper == "SAM") { out = AnanTxMode::Am; return true; }
    if (upper == "CWL") { out = AnanTxMode::Cwl; return true; }
    if (upper == "CW" || upper == "CWU") { out = AnanTxMode::Cwu; return true; }
    if (upper == "DIGL") { out = AnanTxMode::Digl; return true; }
    if (upper == "DIGU") { out = AnanTxMode::Digu; return true; }
    if (upper == "FM" || upper == "NFM") { out = AnanTxMode::Nfm; return true; }
    return false;
}

WdspChannel::Mode AnanTxDsp::wdspMode(AnanTxMode mode) noexcept
{
    switch (mode) {
    case AnanTxMode::Lsb: return WdspChannel::Mode::Lsb;
    case AnanTxMode::Usb: return WdspChannel::Mode::Usb;
    case AnanTxMode::Dsb: return WdspChannel::Mode::Dsb;
    case AnanTxMode::Am: return WdspChannel::Mode::Am;
    case AnanTxMode::Cwl: return WdspChannel::Mode::Cwl;
    case AnanTxMode::Cwu: return WdspChannel::Mode::Cwu;
    case AnanTxMode::Digl: return WdspChannel::Mode::Digl;
    case AnanTxMode::Digu: return WdspChannel::Mode::Digu;
    case AnanTxMode::Nfm: return WdspChannel::Mode::Fm;
    }
    return WdspChannel::Mode::Usb;
}

} // namespace AetherSDR::anan
