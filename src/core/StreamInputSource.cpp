#include "StreamInputSource.h"

#include "AudioDeviceNegotiator.h"
#include "LogManager.h"
#include "Resampler.h"

#include <QAudioDevice>
#include <QAudioFormat>
#include <QAudioSource>
#include <QIODevice>
#include <QMediaDevices>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace AetherSDR {

namespace {

constexpr int kPumpIntervalMs = 5;
// Below -60 dBFS counts as the modem's idle silence. Modem signals sit around
// -20..-6 dBFS; a cable or modem can leave a faint noise/dither floor between
// transmissions (seen on-air: VARA HF via VAC never fell below -100 dBFS, so
// the ring stayed "flowing" for a whole session and prefilled only once).
constexpr float kSilencePeak = 1.0e-3f;
constexpr int kIdleAfterSilenceMs = 250;
// Clamp each conversion pass; a stalled event loop could otherwise hand us
// a whole buffer at once and the scratch would grow on the audio thread.
constexpr int kMaxFramesPerPass = 4096;

} // namespace

StreamInputSource::StreamInputSource(int outputRateHz, QObject* parent)
    : QObject(parent)
    , m_outputRate(std::max(1, outputRateHz))
{}

StreamInputSource::~StreamInputSource()
{
    stop();
}

QString StreamInputSource::sampleFormatName() const
{
    return m_sampleFormat == QAudioFormat::Float ? QStringLiteral("Float")
                                                 : QStringLiteral("Int16");
}

void StreamInputSource::setGainDb(float db)
{
    const float clamped = std::clamp(std::isfinite(db) ? db : 0.0f, -30.0f, 10.0f);
    m_gainLinear = std::pow(10.0f, clamped / 20.0f);
}

bool StreamInputSource::start(const QAudioDevice& device)
{
    if (m_source) {
        return true;
    }

    QAudioDevice dev = device;
    m_fallbackOccurred = false;
    m_fallbackReason.clear();
    if (dev.isNull()) {
        dev = QMediaDevices::defaultAudioInput();
        m_fallbackOccurred = true;
        m_fallbackReason = QStringLiteral("requested input unavailable -> system default");
    }
    if (dev.isNull()) {
        qCWarning(lcAudio) << "StreamInputSource: no audio input device";
        return false;
    }
    m_deviceDescription = dev.description();

    const QList<QAudioFormat> ladder = AudioDeviceNegotiator::formatLadder(
        dev, AudioFormatNegotiator::Direction::Input,
        AudioFormatNegotiator::ResamplerPolicy::MonoCollapse,
        AudioFormatNegotiator::hostTargetOs(), AudioFormatNegotiator::kInternalRate,
        false, m_timing.rateHz);
    for (const QAudioFormat& cand : ladder) {
        if (cand.sampleFormat() != QAudioFormat::Float
            && cand.sampleFormat() != QAudioFormat::Int16) {
            continue;
        }
        for (int channels : {2, 1}) {
            QAudioFormat c = cand;
            c.setChannelCount(channels);
            auto* source = new QAudioSource(dev, c, this);
            source->setBufferSize(c.bytesForDuration(m_timing.bufferMs * 1000));
            QIODevice* io = source->start();
            if (!io) {
                delete source;
                continue;
            }
            m_source = source;
            m_device = io;
            m_actualRate = c.sampleRate();
            m_channels = channels;
            m_sampleFormat = c.sampleFormat();
            break;
        }
        if (m_source) {
            break;
        }
    }
    if (!m_source) {
        qCWarning(lcAudio) << "StreamInputSource: no supported Float/Int16 capture format on"
                           << dev.description();
        return false;
    }
    if (m_timing.rateHz != 0 && m_actualRate != m_timing.rateHz) {
        m_fallbackOccurred = true;
        m_fallbackReason = QStringLiteral("device refused %1Hz").arg(m_timing.rateHz);
    }
    if (m_sampleFormat != QAudioFormat::Float || m_channels != 2) {
        m_fallbackOccurred = true;
        const QString detail = QStringLiteral("negotiated %1Hz %2 %3ch")
            .arg(m_actualRate).arg(sampleFormatName()).arg(m_channels);
        m_fallbackReason = m_fallbackReason.isEmpty()
            ? detail
            : m_fallbackReason + QStringLiteral("; ") + detail;
    }

    m_resampler.reset();
    if (m_actualRate != m_outputRate) {
        m_resampler = std::make_unique<Resampler>(
            static_cast<double>(m_actualRate), static_cast<double>(m_outputRate),
            kMaxFramesPerPass);
    }
    m_readScratch.reserve(kMaxFramesPerPass * 2 * static_cast<int>(sizeof(float)));
    m_stereoScratch.reserve(kMaxFramesPerPass * 2 * static_cast<int>(sizeof(float)));
    m_deliveredFrames = 0;
    m_discardedFrames = 0;
    m_idleFrames = 0;
    m_prefills = 0;
    m_ringState = RingState::Idle;
    m_silentFrames = 0;
    m_ringTargetFrames = static_cast<int>(
        static_cast<qint64>(m_outputRate) * m_timing.ringMs / 1000);
    m_ring.clear();
    // Target plus the largest resampled pass (upsampling from a low device
    // rate grows a pass), so appending never reallocates on the audio thread.
    m_ring.reserve(static_cast<size_t>(m_ringTargetFrames + 4 * kMaxFramesPerPass) * 2);
    m_ringOut.reserve(static_cast<int>(m_ring.capacity() * sizeof(float)));

    if (!m_timer) {
        m_timer = new QTimer(this);
        m_timer->setTimerType(Qt::PreciseTimer);
        m_timer->setInterval(kPumpIntervalMs);
        connect(m_timer, &QTimer::timeout, this, &StreamInputSource::onTimerTick);
    }
    m_timer->start();

    qCInfo(lcAudio) << "StreamInputSource: started on" << m_deviceDescription
                    << "rate=" << m_actualRate << "Hz"
                    << "format=" << sampleFormatName()
                    << "channels=" << m_channels
                    << "-> " << m_outputRate << "Hz stereo float"
                    << "buffer=" << m_timing.bufferMs << "ms"
                    << "prefill=" << m_timing.ringMs << "ms";
    return true;
}

void StreamInputSource::onTimerTick()
{
    if (!m_source || !m_device) {
        return;
    }
    const int bytesPerSample = (m_sampleFormat == QAudioFormat::Float)
        ? static_cast<int>(sizeof(float)) : static_cast<int>(sizeof(std::int16_t));
    const int frameBytes = bytesPerSample * m_channels;

    // Drain everything the device has, in bounded passes.
    for (;;) {
        const qint64 avail = m_device->bytesAvailable();
        const int frames = static_cast<int>(
            std::min<qint64>(avail / frameBytes, kMaxFramesPerPass));
        if (frames <= 0) {
            return;
        }
        m_readScratch.resize(frames * frameBytes);
        const qint64 got = m_device->read(m_readScratch.data(), frames * frameBytes);
        const int gotFrames = got > 0 ? static_cast<int>(got / frameBytes) : 0;
        if (gotFrames <= 0) {
            return;
        }

        if (!m_delivering || !m_callback) {
            m_discardedFrames += static_cast<std::uint64_t>(gotFrames);
            continue;
        }

        // To float32 interleaved stereo, with gain; non-finite samples -> 0.
        m_stereoScratch.resize(gotFrames * 2 * static_cast<int>(sizeof(float)));
        auto* out = reinterpret_cast<float*>(m_stereoScratch.data());
        for (int f = 0; f < gotFrames; ++f) {
            float l = 0.0f;
            float r = 0.0f;
            if (m_sampleFormat == QAudioFormat::Float) {
                const auto* in = reinterpret_cast<const float*>(m_readScratch.constData());
                l = in[f * m_channels];
                r = m_channels > 1 ? in[f * m_channels + 1] : l;
            } else {
                const auto* in = reinterpret_cast<const std::int16_t*>(m_readScratch.constData());
                l = in[f * m_channels] / 32768.0f;
                r = m_channels > 1 ? in[f * m_channels + 1] / 32768.0f : l;
            }
            l = std::isfinite(l) ? std::clamp(l * m_gainLinear, -1.0f, 1.0f) : 0.0f;
            r = std::isfinite(r) ? std::clamp(r * m_gainLinear, -1.0f, 1.0f) : 0.0f;
            out[2 * f] = l;
            out[2 * f + 1] = r;
        }

        if (m_resampler) {
            const QByteArray resampled = m_resampler->processStereoToStereo(out, gotFrames);
            if (!resampled.isEmpty()) {
                routeBlock(reinterpret_cast<const float*>(resampled.constData()),
                           static_cast<int>(resampled.size() / (2 * sizeof(float))));
            }
        } else {
            routeBlock(out, gotFrames);
        }
    }
}

void StreamInputSource::routeBlock(const float* in, int frames)
{
    if (frames <= 0) {
        return;
    }
    float peak = 0.0f;
    for (int i = 0; i < frames * 2; ++i) {
        peak = std::max(peak, std::abs(in[i]));
    }
    m_lastPeak = peak;
    const bool silent = peak < kSilencePeak;
    m_silentFrames = silent ? m_silentFrames + frames : 0;

    if (m_ringState == RingState::Idle) {
        if (silent) {
            m_idleFrames += static_cast<std::uint64_t>(frames);
            return;
        }
        m_ringState = RingState::Priming;
        m_ring.clear();
    }

    if (m_ringState == RingState::Priming) {
        m_ring.insert(m_ring.end(), in, in + static_cast<size_t>(frames) * 2);
        const int held = static_cast<int>(m_ring.size() / 2);
        if (held < m_ringTargetFrames) {
            return;
        }
        // Release the whole prefill in one block: the backend queues it, and
        // that queued audio is the cushion for the rest of the transmission.
        m_ringOut.resize(static_cast<int>(m_ring.size() * sizeof(float)));
        std::memcpy(m_ringOut.data(), m_ring.data(), m_ring.size() * sizeof(float));
        m_ring.clear();
        m_ringState = RingState::Flowing;
        ++m_prefills;
        m_callback(m_ringOut);
        m_deliveredFrames += static_cast<std::uint64_t>(held);
        return;
    }

    // Flowing: pass through until the modem has been silent long enough.
    if (m_silentFrames >= m_outputRate * kIdleAfterSilenceMs / 1000) {
        m_ringState = RingState::Idle;
        m_idleFrames += static_cast<std::uint64_t>(frames);
        return;
    }
    m_ringOut.resize(frames * 2 * static_cast<int>(sizeof(float)));
    std::memcpy(m_ringOut.data(), in, static_cast<size_t>(frames) * 2 * sizeof(float));
    m_callback(m_ringOut);
    m_deliveredFrames += static_cast<std::uint64_t>(frames);
}

double StreamInputSource::lastBlockPeakDbfs() const
{
    return m_lastPeak > 1.0e-10f ? 20.0 * std::log10(static_cast<double>(m_lastPeak)) : -200.0;
}

QString StreamInputSource::ringStateName() const
{
    switch (m_ringState) {
    case RingState::Idle:    return QStringLiteral("idle");
    case RingState::Priming: return QStringLiteral("prefilling");
    case RingState::Flowing: return QStringLiteral("flowing");
    }
    return {};
}

void StreamInputSource::stop()
{
    if (m_timer && m_timer->isActive()) {
        m_timer->stop();
    }
    if (m_source) {
        QAudioSource* source = m_source;
        m_source = nullptr;
        m_device = nullptr;
        if (source->state() != QAudio::StoppedState) {
            source->stop();
        }
        source->deleteLater();
        qCInfo(lcAudio) << "StreamInputSource: stopped" << m_deviceDescription;
    }
    m_resampler.reset();
    m_ring.clear();
    m_ringState = RingState::Idle;
    m_silentFrames = 0;
    m_actualRate = 0;
    m_channels = 0;
    m_deviceDescription.clear();
    m_fallbackOccurred = false;
    m_fallbackReason.clear();
    m_sampleFormat = QAudioFormat::Float;
}

} // namespace AetherSDR
