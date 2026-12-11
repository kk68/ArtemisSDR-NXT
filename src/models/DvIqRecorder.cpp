// SPDX-License-Identifier: GPL-3.0-or-later
#include "models/DvIqRecorder.h"

#include "core/LogManager.h"

#include <QDateTime>
#include <QDir>
#include <QString>

#include <algorithm>
#include <cstdint>
#include <memory>

namespace AetherSDR {

namespace {

constexpr double kPrerollSeconds = 1.0;
constexpr double kTriggerDb = 8.0;        // above the channel's noise floor
constexpr double kHoldDb = 4.0;           // still "signal" while above floor + this
constexpr double kQuietToStop = 1.5;      // seconds
constexpr double kMaxSeconds = 30.0;
constexpr double kWarmUpSeconds = 3.0;
constexpr double kHistorySeconds = 10.0;
constexpr double kSustainSeconds = 0.1;   // ignore the shortest blips; data bursts can be 0.2 s
constexpr int kMaxFiles = 20;

} // namespace

std::unique_ptr<DvIqRecorder> DvIqRecorder::fromEnvironment(const std::string& mode)
{
    if (qEnvironmentVariableIntValue("ARTEMIS_DV_CAPTURE") != 1)
        return nullptr;
    const QString base = qEnvironmentVariable("LOCALAPPDATA");
    if (base.isEmpty())
        return nullptr;
    const QString folder = base + QStringLiteral("/ArtemisSDR-NXT/dv-captures");
    QDir().mkpath(folder);
    qCInfo(lcSunSdrRx).noquote() << QString::fromStdString(mode)
                                 << "signal-triggered IQ capture on, files in" << QDir::toNativeSeparators(folder);
    return std::unique_ptr<DvIqRecorder>(
        new DvIqRecorder(mode, QDir::toNativeSeparators(folder).toStdString()));
}

DvIqRecorder::DvIqRecorder(std::string mode, std::string folder)
    : m_mode(std::move(mode))
    , m_folder(std::move(folder))
{
}

DvIqRecorder::~DvIqRecorder()
{
    finish();
}

void DvIqRecorder::writeBlock(double offset, double rate, const std::complex<float>* iq, std::size_t count)
{
    const auto n = static_cast<std::uint32_t>(count);
    std::fwrite(&offset, sizeof(offset), 1, m_file);
    std::fwrite(&rate, sizeof(rate), 1, m_file);
    std::fwrite(&n, sizeof(n), 1, m_file);
    std::fwrite(iq, sizeof(std::complex<float>), count, m_file);
}

void DvIqRecorder::finish()
{
    if (!m_file)
        return;
    std::fclose(m_file);
    m_file = nullptr;
    qCInfo(lcSunSdrRx).noquote()
        << QString::fromStdString(m_mode) << "capture saved:" << QString::fromStdString(m_path)
        << QStringLiteral("(%1 s, peak %2 dB over the noise floor)")
               .arg(m_recordedSeconds, 0, 'f', 1).arg(m_peakDb - m_floorDb, 0, 'f', 1);
}

void DvIqRecorder::feed(const std::complex<float>* iq, std::size_t count, double rate, double offset,
                        double channelPowerDb)
{
    if (rate <= 0.0 || count == 0)
        return;
    const double seconds = count / rate;

    if (m_file) {
        writeBlock(offset, rate, iq, count);
        m_recordedSeconds += seconds;
        if (channelPowerDb > m_peakDb)
            m_peakDb = channelPowerDb;
        m_quietSeconds = channelPowerDb < m_floorDb + kHoldDb ? m_quietSeconds + seconds : 0.0;
        if (m_quietSeconds >= kQuietToStop || m_recordedSeconds >= kMaxSeconds)
            finish();
        return;
    }

    // Noise floor: the 20th percentile of the channel power over the last
    // 10 s, so a transmission does not pull it up and blips do not count.
    m_runSeconds += seconds;
    m_history.emplace_back(channelPowerDb, seconds);
    m_historySeconds += seconds;
    while (m_historySeconds > kHistorySeconds && m_history.size() > 1) {
        m_historySeconds -= m_history.front().second;
        m_history.pop_front();
    }
    {
        std::vector<double> values;
        values.reserve(m_history.size());
        for (const auto& h : m_history)
            values.push_back(h.first);
        const auto nth = values.begin() + static_cast<std::ptrdiff_t>(values.size() / 5);
        std::nth_element(values.begin(), nth, values.end());
        m_floorDb = *nth;
    }

    // Keep the last second so the signal's start is in the file.
    m_preroll.push_back(Block{offset, rate, std::vector<std::complex<float>>(iq, iq + count)});
    m_prerollSeconds += seconds;
    while (m_prerollSeconds > kPrerollSeconds && m_preroll.size() > 1) {
        m_prerollSeconds -= m_preroll.front().iq.size() / m_preroll.front().rate;
        m_preroll.pop_front();
    }

    m_aboveSeconds = channelPowerDb >= m_floorDb + kTriggerDb ? m_aboveSeconds + seconds : 0.0;
    if (m_runSeconds < kWarmUpSeconds || m_files >= kMaxFiles || m_aboveSeconds < kSustainSeconds)
        return;
    m_aboveSeconds = 0.0;
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
    m_path = m_folder + "\\" + m_mode + "-" + stamp.toStdString() + ".bin";
    m_file = std::fopen(m_path.c_str(), "wb");   // NOLINT: IQ thread, plain C I/O
    if (!m_file)
        return;
    ++m_files;
    m_recordedSeconds = 0.0;
    m_quietSeconds = 0.0;
    m_peakDb = channelPowerDb;
    for (const Block& b : m_preroll) {
        writeBlock(b.offset, b.rate, b.iq.data(), b.iq.size());
        m_recordedSeconds += b.iq.size() / b.rate;
    }
    m_preroll.clear();
    m_prerollSeconds = 0.0;
    qCInfo(lcSunSdrRx).noquote() << QString::fromStdString(m_mode)
        << QStringLiteral("signal in channel (%1 dB over the noise floor), capturing to")
               .arg(channelPowerDb - m_floorDb, 0, 'f', 1)
        << QString::fromStdString(m_path);
}

} // namespace AetherSDR
