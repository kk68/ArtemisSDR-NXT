#pragma once

#include <QIODevice>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <atomic>
#include <cstddef>
#include <memory>
#include <vector>

struct PaStreamCallbackTimeInfo;
typedef void PaStream;

namespace AetherSDR {

class PortAudioAsioPath final : public QIODevice {
    Q_OBJECT

public:
    struct Device {
        QString name;
        QString hostApiName;
        int hostApiType{0};
        int index{-1};
        int inputChannels{0};
        int outputChannels{0};
        double defaultSampleRate{0.0};
        long minBufferFrames{0};
        long maxBufferFrames{0};
        long preferredBufferFrames{0};
        long bufferGranularity{0};
        QStringList inputChannelNames;
        QStringList outputChannelNames;
    };

    explicit PortAudioAsioPath(QObject* parent = nullptr);
    ~PortAudioAsioPath() override;

    static bool available();
    static QList<Device> devices();
    static QString errorText();

    bool start(int hostApiType, const QString& inputDeviceName,
               const QString& outputDeviceName,
               int sampleRate, int bufferFrames,
               int inputLeft, int inputRight, int outputLeft, int outputRight,
               int ringBufferFrames, int targetBufferFrames);
    void stop();
    bool isRunning() const { return m_stream != nullptr; }
    // False when the selected device is playback-only (a virtual cable's
    // output half, say). RX plays normally; there is no TX capture source.
    bool hasInput() const { return m_hasInput; }
    int sampleRate() const { return m_sampleRate; }
    int bufferFrames() const { return m_bufferFrames; }
    qsizetype outputBytesFree() const;
    // What the producer should write now to keep the ring at the matcher's
    // target (plus two callbacks of headroom); see outputRingFillBudgetBytes.
    qsizetype outputBytesFillBudget() const;
    int outputQueuedMs() const;
    QJsonObject diagnostics() const;
    bool showControlPanel(void* parentWindow);
    void setCaptureEnabled(bool enabled) { m_captureEnabled.store(enabled); }
    void setOutputGain(float gain) { m_outputGain.store(gain); }
    void setRxOutputActive(bool active) { m_rxOutputActive.store(active); }

    bool isSequential() const override { return true; }
    qint64 bytesAvailable() const override;

protected:
    qint64 readData(char* data, qint64 maxSize) override;
    qint64 writeData(const char* data, qint64 maxSize) override;

private:
    class Ring;
    static int callback(const void* input, void* output, unsigned long frames,
                        const PaStreamCallbackTimeInfo*, unsigned long flags,
                        void* userData);
    int process(const float* input, float* output, unsigned long frames,
                unsigned long flags);
    static int findDevice(int hostApiType, const QString& name);

    std::unique_ptr<Ring> m_inputRing;
    std::unique_ptr<Ring> m_outputRing;
    PaStream* m_stream{nullptr};
    int m_inputDeviceIndex{-1};
    int m_outputDeviceIndex{-1};
    bool m_hasInput{false};
    int m_hostApiType{0};
    int m_inputStreamChannels{2};
    int m_outputStreamChannels{2};
    int m_inputLeft{0};
    int m_inputRight{1};
    int m_outputLeft{0};
    int m_outputRight{1};
    int m_sampleRate{0};
    int m_bufferFrames{0};
    std::atomic<quint64> m_callbacks{0};
    std::atomic<quint64> m_inputOverruns{0};
    std::atomic<quint64> m_outputUnderruns{0};
    std::atomic<quint64> m_statusFlags{0};
    std::atomic<bool> m_captureEnabled{false};
    std::atomic<float> m_outputGain{1.0f};
    std::atomic<bool> m_rxOutputActive{true};
    int m_targetBufferFrames{0};
    bool m_outputPrimed{false};
    double m_clockMatchAccumulator{0.0};
    // Frames per callback the producer runs fast (+) or slow (-) relative to
    // the device clock, learned over seconds. A steady mismatch is paid from
    // here, so the proportional term returns to the deadband and the ring
    // sits at the target instead of one deadband below it.
    double m_clockMatchBias{0.0};
    double m_smoothedQueuedFrames{0.0};
    std::vector<float> m_inputScratch;
    std::vector<float> m_clockMatchScratch;
    std::vector<float> m_resampleScratch;
    std::atomic<unsigned long> m_actualCallbackFrames{0};
    std::atomic<quint64> m_clockMatchDrops{0};
    std::atomic<quint64> m_clockMatchRepeats{0};
    std::atomic<quint64> m_prebufferEvents{0};
    std::atomic<quint64> m_concealedOutputFrames{0};
    std::atomic<quint64> m_outputFramesWritten{0};
    std::atomic<quint64> m_outputFramesRead{0};
    std::atomic<quint64> m_partialStarvations{0};
    std::atomic<quint64> m_emptyStarvations{0};
    std::atomic<quint64> m_lowWaterStretches{0};
    float m_lastOutputLeft{0.0f};
    float m_lastOutputRight{0.0f};
};

} // namespace AetherSDR
