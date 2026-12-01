#pragma once

#include <QAudioFormat>
#include <QByteArray>
#include <QObject>
#include <QPointer>
#include <QString>

#include "StreamTiming.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

class QAudioDevice;
class QAudioSource;
class QIODevice;
class QTimer;

namespace AetherSDR {

class Resampler;

// "Stream In" device side: the capture twin of StreamOutputSink. Opens a
// QAudioSource on its own input device (a virtual cable such as VB-Audio
// "CABLE Output" or Virtual Audio Cable "Line 1", which VARA / fldigi /
// WSJT-X play into), and every 5 ms drains what the device captured,
// converts it to float32 interleaved stereo at the engine's internal rate
// (AudioEngine::DEFAULT_SAMPLE_RATE), applies the operator's gain, and hands
// it to the block callback.
//
// It never keys anything and never decides whether the audio is transmitted:
// AudioEngine owns that gate (Constitution Principle VI). While the gate is
// shut the device is still drained, so no stale audio queues up and plays out
// late on the next key-up.
//
// Same format ladder as StreamOutputSink (Float first, Int16 fallback, each
// rung opened with a real start() because WASAPI's isFormatSupported()
// false-negatives), plus a mono rung per format for single-channel cables.
//
// Prefill ring (StreamTiming::ringMs): a soundcard modem plays digital
// silence between transmissions. When non-silent audio starts, the first
// ringMs of it is held and then released in one block, so the backend's TX
// queue starts each transmission with that much cushion; after that blocks
// pass straight through. 250 ms below -60 dBFS returns to idle, and
// idle silence is not delivered at all (so the microphone is only displaced
// while the modem is actually sending).
//
// Lives on the thread that creates it (the audio worker): the timer, the
// QAudioSource and the callback all run there.
class StreamInputSource : public QObject {
    Q_OBJECT

public:
    using BlockCallback = std::function<void(const QByteArray& float32Stereo)>;

    explicit StreamInputSource(int outputRateHz, QObject* parent = nullptr);
    ~StreamInputSource() override;

    // Open the device. A null device falls back to the system default input
    // (reported via fallbackOccurred()). Returns false and stays stopped if no
    // rung opens.
    bool start(const QAudioDevice& device);
    // Applied at the next start(); stop()/start() to change a running source.
    void setTiming(const StreamTiming& t) { m_timing = t; }
    const StreamTiming& timing() const { return m_timing; }
    void stop();

    bool    isRunning() const { return m_source != nullptr; }
    int     actualRateHz() const { return m_actualRate; }
    int     channelCount() const { return m_channels; }
    QString deviceDescription() const { return m_deviceDescription; }
    bool    fallbackOccurred() const { return m_fallbackOccurred; }
    QString fallbackReason() const { return m_fallbackReason; }
    QString sampleFormatName() const;

    void setGainDb(float db);
    void setBlockCallback(BlockCallback cb) { m_callback = std::move(cb); }
    // When false, captured audio is read and discarded (device kept drained).
    void setDelivering(bool on) { m_delivering = on; }
    bool delivering() const { return m_delivering; }

    std::uint64_t deliveredFrames() const { return m_deliveredFrames; }
    std::uint64_t discardedFrames() const { return m_discardedFrames; }
    std::uint64_t idleFrames() const { return m_idleFrames; }
    std::uint64_t prefills() const { return m_prefills; }
    QString       ringStateName() const;
    // Peak of the most recent captured block, dBFS (-200 for digital silence).
    double        lastBlockPeakDbfs() const;

private:
    enum class RingState { Idle, Priming, Flowing };

    void onTimerTick();
    void routeBlock(const float* interleavedStereo, int frames);

    const int               m_outputRate;
    QAudioSource*           m_source{nullptr};
    QPointer<QIODevice>     m_device;
    QTimer*                 m_timer{nullptr};
    std::unique_ptr<Resampler> m_resampler;
    BlockCallback           m_callback;
    int                     m_actualRate{0};
    int                     m_channels{0};
    QString                 m_deviceDescription;
    bool                    m_fallbackOccurred{false};
    QString                 m_fallbackReason;
    float                   m_gainLinear{1.0f};
    bool                    m_delivering{false};
    QAudioFormat::SampleFormat m_sampleFormat{QAudioFormat::Float};
    QByteArray              m_readScratch;
    QByteArray              m_stereoScratch;
    std::uint64_t           m_deliveredFrames{0};
    std::uint64_t           m_discardedFrames{0};
    std::uint64_t           m_idleFrames{0};
    std::uint64_t           m_prefills{0};
    StreamTiming            m_timing{0, 60, StreamTiming::kInDefaultRingMs};
    RingState               m_ringState{RingState::Idle};
    std::vector<float>      m_ring;          // interleaved stereo, output rate
    QByteArray              m_ringOut;
    int                     m_ringTargetFrames{0};
    int                     m_silentFrames{0};
    float                   m_lastPeak{0.0f};
};

} // namespace AetherSDR
