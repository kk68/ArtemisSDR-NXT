#include "SunSdrTxDsp.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace AetherSDR::sunsdr {

bool SunSdrTxDsp::configure(SunSdrTxMode mode, SunSdrTxFilter filter,
                            std::string* error)
{
    if (!std::isfinite(filter.lowHz) || !std::isfinite(filter.highHz)
        || filter.lowHz >= filter.highHz) {
        if (error != nullptr) {
            *error = "SunSDR TX filter edges are invalid";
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
    const SunSdrTxFilter outputFilter = wireFilter(mode, filter);
    m_resampler.configureForFilter(outputFilter.lowHz, outputFilter.highHz, true);
    endSession();
    return true;
}

AetherSDR::dsp::TxMonitorTap::Demod SunSdrTxDsp::monitorDemod(SunSdrTxMode mode) noexcept
{
    switch (mode) {
    case SunSdrTxMode::Am:
        return AetherSDR::dsp::TxMonitorTap::Demod::Envelope;
    case SunSdrTxMode::Nfm:
        return AetherSDR::dsp::TxMonitorTap::Demod::Fm;
    default:
        return AetherSDR::dsp::TxMonitorTap::Demod::RealLane;
    }
}

bool SunSdrTxDsp::setMode(SunSdrTxMode mode, SunSdrTxFilter filter) noexcept
{
    if (!m_channel || m_sessionActive || !m_channel->setMode(wdspMode(mode))
        || !m_channel->setFilter(filter.lowHz, filter.highHz)) {
        return false;
    }
    m_monitor.setDemod(monitorDemod(mode));
    const SunSdrTxFilter outputFilter = wireFilter(mode, filter);
    return m_resampler.configureForFilter(
        outputFilter.lowHz, outputFilter.highHz, true);
}

bool SunSdrTxDsp::setMicrophoneGain(double linearGain) noexcept
{
    if (!m_channel || !std::isfinite(linearGain) || linearGain < 0.0
        || !m_channel->setTxPanelGain(linearGain)) {
        return false;
    }
    m_microphoneGain = linearGain;
    return true;
}

bool SunSdrTxDsp::setCfirEnabled(bool enabled) noexcept
{
    return m_channel && !m_sessionActive && m_channel->setTxCfirEnabled(enabled);
}

bool SunSdrTxDsp::setCtcss(bool enabled, double toneHz) noexcept
{
    return m_channel && m_channel->setTxCtcss(enabled, toneHz);
}

bool SunSdrTxDsp::setProcessor(bool enabled, double gainDb) noexcept
{
    return m_channel && m_channel->setTxCompressor(enabled, gainDb);
}

bool SunSdrTxDsp::setLevelerEnabled(bool enabled) noexcept
{
    return m_channel && m_channel->setTxLevelerEnabled(enabled);
}

void SunSdrTxDsp::setVhfOutputProfile(bool enabled) noexcept
{
    // Old Artemis hardware calibration: WDSP NFM TUNE peaks near 0.634 on
    // 2 m, requiring 1/0.634 to reach the radio's full wire envelope. The
    // smooth phase-preserving knee is VHF-only and has a hard 1.0 backstop.
    m_resampler.setOutputGain(enabled ? (1.0 / 0.634) : 1.0, enabled);
}

void SunSdrTxDsp::setPacketHandler(PacketHandler handler)
{
    m_resampler.setPacketHandler(std::move(handler));
}

bool SunSdrTxDsp::beginSession() noexcept
{
    if (!m_channel || !m_channel->reset()) {
        return false;
    }
    m_resampler.reset();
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

void SunSdrTxDsp::endSession() noexcept
{
    m_sessionActive = false;
    m_inputI.fill(0.0F);
    m_inputQ.fill(0.0F);
    m_outputI.fill(0.0F);
    m_outputQ.fill(0.0F);
    m_complexOutput.fill({});
    m_resampler.reset();
    if (m_channel) {
        m_channel->reset();
    }
}

bool SunSdrTxDsp::processMicrophone(std::span<const float> mono) noexcept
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
    // ArtemisSDR-Next TxInputPeakGuard: predict the post-PanelGain1 peak,
    // apply one linear gain to the complete 64-sample block, attack
    // immediately, and release over 350 ms. A block-constant scale protects
    // TXA without manufacturing the harmonics produced by sample clipping.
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
        // Proven TXA convention: equal microphone samples in both lanes.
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
    // MON reads the same block the wire gets, before the rate converter:
    // what the operator hears is exactly the processed transmit signal.
    m_monitor.push(m_outputI, m_outputQ);
    m_resampler.push(m_complexOutput);
    ++m_processedBlocks;
    return true;
}

bool SunSdrTxDsp::configured() const noexcept { return bool(m_channel); }
std::uint64_t SunSdrTxDsp::processedBlocks() const noexcept { return m_processedBlocks; }
std::uint64_t SunSdrTxDsp::underruns() const noexcept { return m_underruns; }
std::uint64_t SunSdrTxDsp::errors() const noexcept { return m_errors; }
double SunSdrTxDsp::microphonePeakDbfs() const noexcept
{
    return m_microphonePeakDbfs;
}
double SunSdrTxDsp::iqPeakDbfs() const noexcept { return m_iqPeakDbfs; }

SunSdrTxFilter SunSdrTxDsp::defaultFilter(SunSdrTxMode mode) noexcept
{
    switch (mode) {
    case SunSdrTxMode::Lsb:
    case SunSdrTxMode::Digl:
        return {-3000.0, -100.0};
    case SunSdrTxMode::Usb:
    case SunSdrTxMode::Digu:
        return {100.0, 3000.0};
    case SunSdrTxMode::Cwl:
        return {-1000.0, -200.0};
    case SunSdrTxMode::Cwu:
        return {200.0, 1000.0};
    case SunSdrTxMode::Dsb:
    case SunSdrTxMode::Am:
        return {-6000.0, 6000.0};
    case SunSdrTxMode::Nfm:
        return {300.0, 3000.0};
    }
    return {100.0, 3000.0};
}

SunSdrTxFilter SunSdrTxDsp::wireFilter(
    SunSdrTxMode mode, SunSdrTxFilter audioFilter) noexcept
{
    // NFM's TXA bandpass is the modulating-audio passband, while its complex
    // output occupies deviation + audio width. Preserve that spectrum through
    // the SunSDR wire-rate converter instead of filtering it as 3 kHz audio.
    if (mode == SunSdrTxMode::Nfm) {
        return {-kNfmDeviationHz - audioFilter.highHz,
                kNfmDeviationHz + audioFilter.highHz};
    }
    return audioFilter;
}

WdspChannel::Mode SunSdrTxDsp::wdspMode(SunSdrTxMode mode) noexcept
{
    switch (mode) {
    case SunSdrTxMode::Lsb: return WdspChannel::Mode::Lsb;
    case SunSdrTxMode::Usb: return WdspChannel::Mode::Usb;
    case SunSdrTxMode::Dsb: return WdspChannel::Mode::Dsb;
    case SunSdrTxMode::Am: return WdspChannel::Mode::Am;
    case SunSdrTxMode::Cwl: return WdspChannel::Mode::Cwl;
    case SunSdrTxMode::Cwu: return WdspChannel::Mode::Cwu;
    case SunSdrTxMode::Digl: return WdspChannel::Mode::Digl;
    case SunSdrTxMode::Digu: return WdspChannel::Mode::Digu;
    case SunSdrTxMode::Nfm: return WdspChannel::Mode::Fm;
    }
    return WdspChannel::Mode::Usb;
}

} // namespace AetherSDR::sunsdr
