#pragma once

#include "SunSdrTxDsp.h"
#include "SunSdrTxSessionController.h"
#include "core/backends/IRadioBackend.h"

#include <QTimer>
#include <QHash>

#include <array>
#include <cstdint>
#include <deque>
#include <vector>

namespace AetherSDR::sunsdr {

// Offline TX3 backend. It deliberately has a separate family identity from
// the physical SunSdrBackend: canTransmit=true is therefore usable by the
// normal UI/CAT/TCI paths without ever relaxing the real radio's RX-only gate.
class SunSdrTxSimulationBackend final : public IRadioBackend {
    Q_OBJECT
public:
    explicit SunSdrTxSimulationBackend(QObject* parent = nullptr);
    ~SunSdrTxSimulationBackend() override;

    RadioCapabilities capabilities() const override;
    void applyRestoredState(const RestoredRadioState& state) override;
    RestoredRadioState currentOperatingState() const override;
    void connectRadio(const RadioConnectRequest& request) override;
    void disconnectRadio() override;
    bool isConnected() const override { return m_connected; }

    void setSliceFrequency(int sliceId, double hz) override;
    void setSliceMode(int sliceId, const QString& mode) override;
    void setSliceFilter(int sliceId, int lowHz, int highHz) override;
    void setSliceAgc(int sliceId, const QString& mode, int thresholdDb) override;
    void setPanCenter(const QString& panId, double hz,
                      PanCenterIntent intent) override;
    void setKeying(bool key) override;
    void setKeying(bool key, BackendKeyingSource source) override;
    bool reportsAuthoritativeKeyingState() const override { return true; }
    void setCwKeying(bool down, bool breakIn, int breakInDelayMs) override;
    void setTune(bool on, int tunePowerPercent = -1) override;
    void setTxPower(int percent) override;
    void setTxFilter(int lowHz, int highHz) override;
    void setMicGain(int level) override;
    void setTxMonitor(bool on, int level) override;
    void setSpeechProcessor(bool on, int level) override;
    void submitTxAudio(const QByteArray& int16Stereo, int sampleRateHz,
                       bool clientLeveled) override;
    void invokeExtension(const QString& ns, const QString& verb,
                         quint64 requestId, const QVariant& arg) override;

    [[nodiscard]] TxSessionState txState() const noexcept;
    [[nodiscard]] std::size_t recordedCommandCount() const noexcept;
    [[nodiscard]] std::size_t generatedDatagramCount() const noexcept;
    [[nodiscard]] std::vector<Command> recordedCommands() const;
    [[nodiscard]] std::vector<TxCommandDatagram> recordedDatagrams() const;
    static QString familyName();
    static QString modelName();
    static QString serial();

private:
    class OfflineTransport final : public ISunSdrTxTransport {
    public:
        bool isNetworkCapable() const noexcept override { return false; }
        bool submit(const TxCommandDatagram& datagram) override;
        std::vector<TxCommandDatagram> commands;
    };

    class Runtime final : public ISunSdrTxSessionRuntime {
    public:
        Runtime(SunSdrTxDsp& dsp, SunSdrTxPacketPacer& pacer, QTimer& timer);
        bool prepareAndFlush() override;
        bool beginZeroIqReadiness() override;
        bool admitModulatedIq() override;
        bool stopDrainAndFlush() noexcept override;
        [[nodiscard]] bool modulationAdmitted() const noexcept { return m_admitted; }

    private:
        SunSdrTxDsp& m_dsp;
        SunSdrTxPacketPacer& m_pacer;
        QTimer& m_timer;
        bool m_admitted = false;
    };

    void publishInitialState();
    void publishTxState(bool keyed, bool tuning);
    void drainDuePackets();
    void processMicBlock();
    void queueTunePackets();
    void queueCwPackets();
    [[nodiscard]] TxSessionPlan sessionPlan() const;
    [[nodiscard]] static TxIntentSource intentSource(BackendKeyingSource source);
    [[nodiscard]] static bool parseMode(const QString& text, SunSdrTxMode& mode);
    [[nodiscard]] static QString bandKeyForHz(double hz);
    [[nodiscard]] static double micGainLinear(int level) noexcept;
    [[nodiscard]] static std::uint8_t driveByte(int percent) noexcept;
    [[nodiscard]] static SunSdrTxFilter effectiveTxFilter(
        SunSdrTxMode mode, int lowCutHz, int highCutHz) noexcept;
    void captureBandState();
    void restoreBandState(const QString& bandKey);

    struct TxBandState {
        QString mode = QStringLiteral("USB");
        int drivePercent = 1;
        int tunePercent = 1;
        int filterLowHz = 100;
        int filterHighHz = 3000;
        int micGain = 50;
        int monitorLevel = 0;
        bool monitorEnabled = false;
        bool processorEnabled = false;
        int processorLevel = 0;
        HfTxAntenna antenna = HfTxAntenna::A2;
        bool externalPaEnabled = false;
    };

    static constexpr int kSliceId = 0;
    static constexpr char kPanId[] = "0xe3000000";

    SunSdrTxDsp m_dsp;
    SunSdrTxPacketPacer m_pacer;
    QTimer m_paceTimer;
    QTimer m_cwHangTimer;
    OfflineTransport m_transport;
    Runtime m_runtime;
    SunSdrTxSessionController m_controller;
    std::deque<SunSdrTxPacketPacer::Datagram> m_sinkHistory;
    std::uint64_t m_generatedDatagrams = 0;
    std::array<float, SunSdrTxDsp::kInputSamples> m_micBlock{};
    std::size_t m_micFill = 0;
    bool m_connected = false;
    bool m_tuning = false;
    bool m_cwKeyDown = false;
    bool m_cwAutoKeyed = false;
    double m_cwEnvelope = 0.0;
    double m_frequencyHz = 14'200'000.0;
    QString m_mode = QStringLiteral("USB");
    int m_filterLow = 100;
    int m_filterHigh = 3000;
    int m_txFilterLowCut = 100;
    int m_txFilterHighCut = 3000;
    int m_txPowerPercent = 1;
    int m_tunePowerPercent = 1;
    int m_micGain = 50;
    int m_monitorLevel = 0;
    bool m_monitorEnabled = false;
    bool m_processorEnabled = false;
    int m_processorLevel = 0;
    HfTxAntenna m_txAntenna = HfTxAntenna::A2;
    bool m_externalPaEnabled = false;
    QString m_currentBandKey = QStringLiteral("20m");
    QHash<QString, TxBandState> m_bandSettings;
    static constexpr std::size_t kSinkHistoryLimit = 64;
};

} // namespace AetherSDR::sunsdr
