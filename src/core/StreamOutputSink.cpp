#include "StreamOutputSink.h"

#include "AudioDeviceNegotiator.h"
#include "LogManager.h"

#include <QAudioDevice>
#include <QAudioFormat>
#include <QAudioSink>
#include <QIODevice>
#include <QMediaDevices>
#include <QTimer>

#include <algorithm>
#include <cstring>

namespace AetherSDR {

namespace {

// Device buffer comes from StreamTiming (default 60 ms: comfortably above
// the ~40 ms floor under which Pulse/PipeWire push mode flaps Idle/Active,
// and small enough to stay within a video frame or two of the speaker path).
constexpr int kPumpIntervalMs = 5;
constexpr int kPreferredRate = 48000;
constexpr int kChannels = 2;

} // namespace

StreamOutputSink::StreamOutputSink(QObject* parent)
    : QObject(parent)
{}

StreamOutputSink::~StreamOutputSink()
{
    stop();
}

QString StreamOutputSink::sampleFormatName() const
{
    return m_sampleFormat == QAudioFormat::Float ? QStringLiteral("Float")
                                                 : QStringLiteral("Int16");
}

bool StreamOutputSink::start(const QAudioDevice& device, int rxSourceRateHz, int txSourceRateHz)
{
    if (m_sink) {
        return true;
    }

    QAudioDevice dev = device;
    m_fallbackOccurred = false;
    m_fallbackReason.clear();
    if (dev.isNull()) {
        dev = QMediaDevices::defaultAudioOutput();
        m_fallbackOccurred = true;
        m_fallbackReason = QStringLiteral("requested output unavailable -> system default");
    }
    if (dev.isNull()) {
        qCWarning(lcAudio) << "StreamOutputSink: no audio output device";
        return false;
    }
    m_deviceDescription = dev.description();

    // The shared ladder puts the per-OS preferred rate (48 kHz on Windows)
    // first, then 44.1 kHz and the device's own preferredFormat. Only Float
    // and Int16 rungs are walked because the pump converts nothing else.
    // Each rung is a real start(): WASAPI's isFormatSupported() answers for
    // the shared-mode mix format and false-negatives on many interfaces.
    int chosenRate = 0;
    QAudioFormat::SampleFormat chosenFmt = QAudioFormat::Unknown;
    const QList<QAudioFormat> ladder = AudioDeviceNegotiator::formatLadder(
        dev, AudioFormatNegotiator::Direction::Output,
        AudioFormatNegotiator::ResamplerPolicy::PreservePan,
        AudioFormatNegotiator::hostTargetOs(), AudioFormatNegotiator::kInternalRate,
        false, m_timing.rateHz);
    for (const QAudioFormat& cand : ladder) {
        QAudioFormat c = cand;
        c.setChannelCount(kChannels);
        if (c.sampleFormat() != QAudioFormat::Float && c.sampleFormat() != QAudioFormat::Int16) {
            continue;
        }
        auto* sink = new QAudioSink(dev, c, this);
        sink->setBufferSize(c.bytesForDuration(m_timing.bufferMs * 1000));
        QIODevice* io = sink->start();
        if (!io) {
            delete sink;
            continue;
        }
        chosenRate = c.sampleRate();
        chosenFmt = c.sampleFormat();
        m_sink = sink;
        m_device = io;
        break;
    }
    if (chosenRate == 0) {
        qCWarning(lcAudio) << "StreamOutputSink: no supported Float/Int16 stereo rate on"
                           << dev.description();
        return false;
    }
    m_actualRate = chosenRate;
    m_sampleFormat = chosenFmt;
    if (m_timing.rateHz != 0 && chosenRate != m_timing.rateHz) {
        m_fallbackOccurred = true;
        m_fallbackReason = QStringLiteral("device refused %1Hz").arg(m_timing.rateHz);
    }
    const int expectedRate = m_timing.rateHz != 0 ? m_timing.rateHz : kPreferredRate;
    if (chosenRate != expectedRate || chosenFmt != QAudioFormat::Float) {
        m_fallbackOccurred = true;
        const QString detail = QStringLiteral("negotiated %1Hz %2")
            .arg(chosenRate).arg(sampleFormatName());
        m_fallbackReason = m_fallbackReason.isEmpty()
            ? detail
            : m_fallbackReason + QStringLiteral("; ") + detail;
    }

    // Scratch sized to the whole device buffer: bytesFree() can never ask
    // for more than that, so the pump stays allocation-free.
    const int bufferFrames = std::max(1, static_cast<int>(
        m_sink->bufferSize() / static_cast<int>(kChannels * sizeof(std::int16_t))));
    m_pullScratch.assign(static_cast<size_t>(bufferFrames) * kChannels, 0.0f);
    m_writeScratch.resize(bufferFrames * kChannels * static_cast<int>(sizeof(float)));
    m_sinkShortWriteFrames = 0;

    m_mixer.prepare(chosenRate, rxSourceRateHz, txSourceRateHz, m_timing.ringMs);

    if (!m_timer) {
        m_timer = new QTimer(this);
        m_timer->setTimerType(Qt::PreciseTimer);
        m_timer->setInterval(kPumpIntervalMs);
        connect(m_timer, &QTimer::timeout, this, &StreamOutputSink::onTimerTick);
    }
    m_timer->start();

    qCInfo(lcAudio) << "StreamOutputSink: started on" << m_deviceDescription
                    << "rate=" << chosenRate << "Hz"
                    << "format=" << sampleFormatName()
                    << "buffer=" << m_sink->bufferSize() << "bytes (push, 5ms timer)"
                    << "ring=" << m_timing.ringMs << "ms"
                    << "rxSource=" << rxSourceRateHz << "txSource=" << txSourceRateHz;
    return true;
}

void StreamOutputSink::pushRx(const float* interleavedStereo, int frames, int rateHz)
{
    if (!m_sink) {
        return;
    }
    m_mixer.pushRx(interleavedStereo, frames, rateHz);
}

void StreamOutputSink::pushTx(const std::int16_t* interleavedStereo, int frames, int rateHz)
{
    if (!m_sink || !m_includeTx) {
        return;
    }
    m_mixer.pushTx(interleavedStereo, frames, rateHz);
}

void StreamOutputSink::onTimerTick()
{
    if (!m_sink || !m_device) {
        return;
    }
    const qsizetype freeBytes = m_sink->bytesFree();
    if (freeBytes <= 0) {
        return;
    }
    const qsizetype frameBytes = (m_sampleFormat == QAudioFormat::Float)
                                     ? qsizetype(kChannels * sizeof(float))
                                     : qsizetype(kChannels * sizeof(std::int16_t));
    // Write only what is queued: padding with silence would sit in front of
    // the next real audio and push the stream's latency up permanently.
    const int roomFrames = static_cast<int>(freeBytes / frameBytes);
    const int scratchFrames = static_cast<int>(m_pullScratch.size() / kChannels);
    const int frames = std::min({roomFrames, m_mixer.queuedFrames(), scratchFrames});
    if (frames <= 0) {
        return;
    }

    m_mixer.pull(m_pullScratch.data(), frames);
    const int samples = frames * kChannels;
    const char* bytes = nullptr;
    if (m_sampleFormat == QAudioFormat::Float) {
        bytes = reinterpret_cast<const char*>(m_pullScratch.data());
    } else {
        auto* ibuf = reinterpret_cast<std::int16_t*>(m_writeScratch.data());
        for (int i = 0; i < samples; ++i) {
            ibuf[i] = static_cast<std::int16_t>(m_pullScratch[static_cast<size_t>(i)] * 32767.0f);
        }
        bytes = m_writeScratch.constData();
    }
    const qsizetype wanted = qsizetype(frames) * frameBytes;
    const qsizetype written = m_device->write(bytes, wanted);
    if (written < wanted) {
        // Never retry or block: the frames the device refused are gone,
        // and the counter shows up in the diagnostics.
        const qsizetype lost = (wanted - std::max<qsizetype>(0, written)) / frameBytes;
        m_sinkShortWriteFrames += static_cast<std::uint64_t>(lost);
    }
}

void StreamOutputSink::stop()
{
    if (m_timer && m_timer->isActive()) {
        m_timer->stop();
    }
    if (m_sink) {
        QAudioSink* sink = m_sink;
        m_sink = nullptr;
        m_device = nullptr;
        if (sink->state() != QAudio::StoppedState) {
            sink->stop();
        }
        sink->deleteLater();
        qCInfo(lcAudio) << "StreamOutputSink: stopped" << m_deviceDescription;
    }
    m_actualRate = 0;
    m_deviceDescription.clear();
    m_fallbackOccurred = false;
    m_fallbackReason.clear();
    m_sampleFormat = QAudioFormat::Float;
    m_pullScratch.clear();
    m_writeScratch.clear();
}

} // namespace AetherSDR
