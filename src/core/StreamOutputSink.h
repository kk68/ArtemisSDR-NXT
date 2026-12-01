#pragma once

#include "StreamOutputMixer.h"
#include "StreamTiming.h"

#include <QAudioFormat>
#include <QByteArray>
#include <QObject>
#include <QPointer>
#include <QString>

#include <cstdint>
#include <vector>

class QAudioDevice;
class QAudioSink;
class QIODevice;
class QTimer;

namespace AetherSDR {

// "Stream Out" device side: a push-mode QAudioSink on its own output device
// (a virtual cable such as VB-Audio CABLE Input, which OBS captures), fed by
// a 5 ms QTimer that pulls from the owned StreamOutputMixer. Independent of
// the RX speaker sink so the operator's monitor path is untouched.
//
// Modelled on CwSidetoneQAudioSink: Float first, Int16 fallback with a
// float→int16 scratch conversion (VB-Cable's WASAPI driver only advertises
// Int16), each rung opened with a real QAudioSink::start() because
// isFormatSupported() false-negatives on WASAPI.
//
// Lives on the thread that creates it (the audio worker): the pump timer,
// the QAudioSink and every push/pull share that thread, so the mixer needs
// no locking. Never blocks the audio thread on the device — the pump only
// writes what bytesFree() reports and the mixer drops the rest.
class StreamOutputSink : public QObject {
    Q_OBJECT

public:
    explicit StreamOutputSink(QObject* parent = nullptr);
    ~StreamOutputSink() override;

    // Open the device and prepare the mixer for the given source rates.
    // A null device falls back to the system default output (reported via
    // fallbackOccurred()). Returns false and stays stopped if no rung opens.
    bool start(const QAudioDevice& device, int rxSourceRateHz, int txSourceRateHz = 24000);
    void stop();
    // Applied at the next start(); stop()/start() to change a running sink.
    void setTiming(const StreamTiming& t) { m_timing = t; }
    const StreamTiming& timing() const { return m_timing; }

    bool    isRunning() const { return m_sink != nullptr; }
    int     actualRateHz() const { return m_actualRate; }
    QString deviceDescription() const { return m_deviceDescription; }
    bool    fallbackOccurred() const { return m_fallbackOccurred; }
    QString fallbackReason() const { return m_fallbackReason; }
    QString sampleFormatName() const;

    void setIncludeTx(bool on) { m_includeTx = on; }
    bool includeTx() const { return m_includeTx; }
    void setGainDb(float db) { m_mixer.setGainDb(db); }
    void setMuted(bool muted) { m_mixer.setMuted(muted); }

    // Feed points (audio thread). pushTx is a no-op unless includeTx().
    void pushRx(const float* interleavedStereo, int frames, int rateHz);
    void pushTx(const std::int16_t* interleavedStereo, int frames, int rateHz);

    StreamOutputMixer&       mixer() { return m_mixer; }
    const StreamOutputMixer& mixer() const { return m_mixer; }

    // Frames the pump could not hand to the device (short writes).
    std::uint64_t sinkShortWriteFrames() const { return m_sinkShortWriteFrames; }

private:
    void onTimerTick();

    StreamOutputMixer    m_mixer;
    QAudioSink*          m_sink{nullptr};
    QPointer<QIODevice>  m_device;
    QTimer*              m_timer{nullptr};
    int                  m_actualRate{0};
    QString              m_deviceDescription;
    bool                 m_fallbackOccurred{false};
    QString              m_fallbackReason;
    bool                 m_includeTx{true};
    StreamTiming         m_timing{0, 60, StreamTiming::kOutDefaultRingMs};
    QAudioFormat::SampleFormat m_sampleFormat{QAudioFormat::Float};
    // Sized once at start() to the sink buffer so the pump never allocates.
    std::vector<float>   m_pullScratch;
    QByteArray           m_writeScratch;
    std::uint64_t        m_sinkShortWriteFrames{0};
};

} // namespace AetherSDR
