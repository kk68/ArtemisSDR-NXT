// =================================================================
// src/core/backends/anan/AnanBackend.h  (AetherSunSDR)
// =================================================================
//
// IRadioBackend for the ANAN-7000DLE (Orion MkII, openHPSDR Protocol 2).
// Two receiver windows on DDC2/DDC3, with four host WDSP demodulators
// per window and one spectrum per window (hl2::Hl2RxDsp),
// Alex band-pass/antenna/attenuator control through AnanClient. The
// shape follows sunsdr::SunSdrBackend (the newest family): the UDP
// client lives on a time-critical `anan-rx` thread and hands DDC
// samples straight to the DSP on that thread; everything above the
// seam sees only deltas.
//
// AetherSunSDR-original composition over ported parts (AnanProtocol,
// AnanClient); the Alex-on-tune policy and the S-meter calibration
// constant cite Thetis via NereusSDR. Transmit uses the serialized TX
// session controller and the explicitly selected slice. See
// docs/anan/MULTI_RX.md for allocation and shared front-end limits.
//
// Modification history (AetherSunSDR):
//   2026-09-11 — Written by Kosta Kanchev (KK68) with AI-assisted
//                transformation via Anthropic Claude Code.
// =================================================================

#pragma once

#include "core/backends/IRadioBackend.h"
#include "core/backends/TxPathCounters.h"
#include "core/backends/IcmpPinger.h"
#include "core/backends/anan/AnanClient.h"
#include "core/backends/anan/AnanProtocol.h"
#include "core/backends/anan/AnanTxDsp.h"
#include "core/backends/anan/AnanTxSessionController.h"
#include "core/backends/anan/AnanTxStream.h"
#include "core/backends/hl2/Hl2RxDsp.h"
#include "core/backends/hl2/Hl2Spectrum.h"
#include "core/backends/StepAttenuatorController.h"
#include "core/Resampler.h"

#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>

#include <array>
#include <atomic>
#include <chrono>
#include <complex>
#include <deque>
#include <memory>
#include <thread>

class QThread;

namespace AetherSDR::anan {

// Transmit (A4) lives in AnanBackend_Tx.cpp: the backend is the session
// controller's transport (control-plane steps onto AnanClient) and its
// runtime (WDSP TXA, the DUC pacer thread, the audio queue).
class AnanBackend final : public IRadioBackend,
                          private IAnanTxTransport,
                          private IAnanTxSessionRuntime {
    Q_OBJECT
public:
    explicit AnanBackend(QObject* parent = nullptr);
    ~AnanBackend() override;

    RadioCapabilities capabilities() const override;
    bool ownsRxAudio() const override { return true; }
    void applyRestoredState(const RestoredRadioState& state) override;
    RestoredRadioState currentOperatingState() const override;

    void connectRadio(const RadioConnectRequest& request) override;
    void disconnectRadio() override;
    bool isConnected() const override { return m_connected; }
    LinkStats linkStats() const override;

    bool createSlice(const QString& panId, double frequencyHz) override;
    bool removeSlice(int sliceId) override;
    bool createPanadapter() override;
    bool removePanadapter(const QString& panId) override;
    void setActiveSlice(int sliceId) override;
    void setTxSlice(int sliceId) override;
    void setSliceFrequency(int sliceId, double hz) override;
    void setSliceMode(int sliceId, const QString& mode) override;
    void setSliceFilter(int sliceId, int lowHz, int highHz) override;
    void setSliceAgc(int sliceId, const QString& mode, int thresholdDb) override;
    void setSliceAutoNotch(int sliceId, bool on) override;
    // Manual (tracking) notch filters on the host receive chains, the SunSDR
    // implementation over the same Hl2RxDsp: one record list, mirrored by
    // positional index into every receiver's WDSP notch database.
    void createNotch(double centerHz, double widthHz) override;
    void setNotch(int notchId, const NotchDelta& delta) override;
    void removeNotch(int notchId) override;
    void setNotchesEnabled(bool on) override;
    void setSliceSquelch(int sliceId, bool on, int level) override;
    void setSliceNoiseReduction(int sliceId, bool on, int level) override;
    void setSliceNoiseBlanker(int sliceId, bool on, int level) override;
    void setSliceAudioMute(int sliceId, bool mute) override;
    void setSliceAudioGain(int sliceId, int gainPercent) override;
    void setSliceAudioPan(int sliceId, int panPercent) override;
    void setSliceRxAntenna(int sliceId, const QString& antenna) override;
    void setPanCenter(const QString& panId, double hz, PanCenterIntent intent) override;
    void setPanBandwidth(const QString& panId, double hz) override;
    void setPanAttenuator(const QString& panId, int step) override;
    void setPanPreamp(const QString& panId, int step) override;
    // Test seams (offline)
    [[nodiscard]] int appliedAttenuatorDb() const noexcept { return m_attenuatorDb; }
    [[nodiscard]] double appliedMeterTrimDb() const noexcept { return m_meterCalibrationTrimDb; }
    [[nodiscard]] bool pureSignalEnabled() const noexcept { return m_psEnabled; }
    [[nodiscard]] bool diversityEnabled() const noexcept { return m_divEnabled; }
    [[nodiscard]] bool hardwarePttEnabled() const noexcept { return m_hwPttEnabled; }
    [[nodiscard]] int pureSignalFeedbackAttDb() const noexcept { return m_psFeedbackAttDb; }
    [[nodiscard]] int overloadLevel() const noexcept { return m_overloadLevelPublished; }
    [[nodiscard]] AutoAttMode autoAttMode() const noexcept { return m_autoAtt.mode(); }
    void setPanFrameRate(const QString& panId, int fps) override;
    void setKeying(bool key) override;
    void setKeying(bool key, BackendKeyingSource source) override;
    void setTune(bool on, int tunePowerPercent = -1) override;
    void setTunePower(int percent) override;
    void setTuneMode(const QString& mode) override;
    void setTxPower(int percent) override;
    void setTxFilter(int lowHz, int highHz) override;
    void setMicGain(int level) override;
    void setTxMonitor(bool on, int level) override;
    void setSpeechProcessor(bool on, int level) override;
    void submitTxAudio(const QByteArray& int16Stereo, int sampleRateHz,
                       bool clientLeveled) override;
    void invokeExtension(const QString& ns, const QString& verb,
                         quint64 requestId, const QVariant& arg) override;

    // Test seams (offline)
    [[nodiscard]] TxSessionState txSessionState() const noexcept;
    [[nodiscard]] int appliedTxDrivePercent() const noexcept { return m_txDrivePercent; }
    [[nodiscard]] int appliedTunePercent() const noexcept { return m_txTunePercent; }
    [[nodiscard]] std::uint64_t ducPacketsSent() const noexcept
    {
        return m_txPacketsSent.load(std::memory_order_relaxed);
    }
    [[nodiscard]] static std::uint8_t driveByteForPercent(int percent) noexcept;
    // dB added to an Hl2Spectrum bin to put it on Thetis' panadapter scale.
    [[nodiscard]] static double spectrumDisplayOffsetDb(double sampleRateHz, int fftSize,
                                                        int attenuatorDb, double trimDb) noexcept;
    [[nodiscard]] static QString txBandKeyForHz(double hz);

    // Test seams (offline): the wire endpoint is normally 1024/1025 on the
    // discovered address; a test hands the fake radio's ports through
    // RadioConnectRequest::params "anan.generalPort" / "anan.portBase".
    [[nodiscard]] double appliedDdcCenterHz() const noexcept { return m_panCenterHz; }
    [[nodiscard]] int appliedDdcRateHz() const noexcept { return m_ddcRateHz; }
    [[nodiscard]] double appliedDisplayBandwidthHz() const noexcept { return m_displayBandwidthHz; }
    [[nodiscard]] double appliedDspShiftHz() const noexcept { return m_dsp.shiftHz(); }
    [[nodiscard]] WdspChannel::Mode appliedDspMode() const noexcept { return m_dsp.mode(); }
    // Notches WDSP holds on a receiver's channel (slice 0 is m_dsp).
    [[nodiscard]] int appliedNotchCount(int sliceId) const noexcept;
    [[nodiscard]] bool appliedNotchesEnabled() const noexcept { return m_notchesEnabled; }

private:
    static constexpr auto kPanId = "anan";
    static constexpr int kDefaultDdcRateHz = 384'000;   // fixed like the SunSDR's 312.5 kHz: no rate switch on zoom
    // "Use low bandwidth mode" (Connect to Radio, the same LowBandwidthConnect
    // key the HL2 honours): the session runs at a fixed 48 kHz instead of
    // 384 kHz, 2.3 Mbit/s instead of 18.4, for a radio behind a VPN or the
    // aether-anan-bridge. Read once when the session's state is applied.
    static constexpr int kLowBandwidthDdcRateHz = 48'000;
public:
    [[nodiscard]] static int fixedDdcRateHz(bool lowBandwidth) noexcept
    {
        return lowBandwidth ? kLowBandwidthDdcRateHz : kDefaultDdcRateHz;
    }
    [[nodiscard]] static bool lowBandwidthRequested();
    // Host frequency calibration (the Radio Setup page the HL2 uses): the
    // crystal error in ppb, stored per radio (MAC) in the "Calibration"
    // feature, applied as Thetis' correction factor to every phase word.
    // 122.88 MHz is the Orion MkII ADC/DAC clock. Thetis' "Correction
    // Factor" 1.00000373 is -3730 ppb here (factor = 1 / (1 + ppb/1e9)).
    static constexpr double kNominalClockHz = 122'880'000.0;
    [[nodiscard]] int freqCalPpb() const noexcept { return m_freqCalPpb; }
private:
    static constexpr int kDdc = kPrimaryRxDdc;
    // The gateware's decimation filter rolls off (and folds out-of-band
    // energy back in) over the outer edges of the DDC window; on the bench at
    // 192 kHz the raised edges started about 6 % in. Only this fraction is
    // offered to the display and to edge-follow tuning.
    static constexpr double kUsableFraction = 0.85;
    static constexpr double kMinDisplayBandwidthHz = 24'000.0;
    static constexpr int kRateChangeThrottleMs = 150;
    // From Thetis clsHardwareSpecific.cs:408-423 [v2.10.3.15]
    // RXMeterCalbrationOffsetDefaults, ANAN7000D/8000D/ORIONMKII: 4.841644 //DH1KLM
    // (via NereusSDR HpsdrModel.h rxMeterCalOffsetDefaultFor). Thetis applies
    // it on top of WDSP's full-scale-referenced reading, then adds the engaged
    // step attenuation (console.cs:46824).
    static constexpr double kMeterCalibrationDb = 4.841644;
    // The PANADAPTER is a different scale from the S-meter, in Thetis and in
    // Lyra-SDR-cpp alike (HardwareCatalog.cpp: rxMeterOffset 4.841644,
    // rxDisplayOffset 5.259). Thetis clsHardwareSpecific.cs
    // RXDisplayCalbrationOffsetDefaults ANAN7000D/8000D/ORIONMKII: 5.259, and
    // specHPSDR.cs:335 SetDisplayNormOneHz(disp, 0, true): the trace is noise
    // DENSITY (dBm/Hz), so the floor reads the same at every DDC rate and
    // FFT size and matches Thetis on the same antenna (KK68 bench 2026-09-14:
    // Thetis -124 on ANT2 where the per-bin scale here read -92.9).
    static constexpr double kDisplayCalibrationDb = 5.259;
    // Hl2Spectrum normalises by the window's coherent gain over 2, which sits
    // 6.02 dB above WDSP's analyzer (window scaled to sum N, power / N^2) for
    // tones and noise alike; verified numerically 2026-09-14. The shared
    // HostSpectrumCalibration now owns this conversion and the exact Hann ENBW.
    static constexpr int kMeterPublishIntervalMs = 100;

    void publishInitialState();
    void publishPanGeometry();
    void tune(double hz);
    bool applySampleRate(int rateHz);
    void applyPanBandwidth(double hz);
    void publishRealtimeGeometry() noexcept;
    [[nodiscard]] hl2::Hl2RxDsp::Config dspConfig() const;
    [[nodiscard]] static int rateForBandwidth(double hz) noexcept;
    [[nodiscard]] static double usableSpanHz(int rateHz) noexcept;
    [[nodiscard]] static bool isSupportedRate(int rateHz) noexcept;
    void applyRxAntenna(const QString& antenna);
    void pushAlexAndAntennas();
    void handleAudio(const std::vector<float>& pcm);
    void handleSpectrum(const std::vector<float>& binsDbfs);
    void handleMeter(float dbfs);
    void onFirstIq();
    void onConnectTimeout();
    void onStatus(const HighPriorityStatus& status);
    [[nodiscard]] double dbfsToDbm(double dbfs) const noexcept;
    [[nodiscard]] CommandState initialCommandState() const;
    template <typename Fn> void onClient(Fn&& fn) {
        QMetaObject::invokeMethod(m_client.get(),
            [client = m_client.get(), fn = std::forward<Fn>(fn)]() { fn(*client); }, Qt::QueuedConnection);
    }
    static WdspChannel::Mode dspMode(const QString& mode);
    static std::pair<int, int> defaultPassbandForMode(const QString& mode);
    static const QStringList& receiveModeNames();
    static QByteArray floatBytes(const std::vector<float>& values);
    static int wdspAgcMode(const QString& mode);

    // Two hardware capture windows, four host demodulators per window.
    // Slot 0 retains the established RX/TX bring-up state; slots 1..7 are
    // stable for the backend lifetime. DSP/PCM queues are consumed on anan-rx.
    static constexpr int kSliceCount = 8;
    static constexpr auto kRx2PanId = "anan-rx2";
    struct ExtraSlice {
        hl2::Hl2RxDsp dsp;
        bool enabled{false};
        std::atomic<bool> running{false};
        double frequency{7'074'000.0};
        QString mode{QStringLiteral("LSB")};
        int low{-2900}, high{-100};
        QString agc{QStringLiteral("med")};
        int threshold{-95};
        bool anf{false}, nr{false}, nb{false}, muted{false};
        int nrLevel{50}, nbLevel{50}, pan{50};
        bool sql{false};
        int sqlLevel{20};
        float gain{1.0f};
        QElapsedTimer meterClock;
        std::deque<float> audio; // RX-thread only, bounded to 100 ms
    };
    std::array<ExtraSlice, kSliceCount> m_extra;
    std::array<std::atomic<float>, kSliceCount> m_mixGain{};
    std::array<std::atomic<int>, kSliceCount> m_mixPan{};
    double m_rx2CenterHz{7'074'000.0}, m_rx2ViewHz{7'074'000.0};
    double m_rx2SpanHz{0.0}, m_rx2MinDbm{-150.0}, m_rx2MaxDbm{-30.0};
    int m_rx2Fps{25};
    std::atomic<double> m_rtRx2Center{7'074'000.0}, m_rtRx2View{7'074'000.0};
    std::atomic<double> m_rtRx2Span{0.0};
    std::atomic<double> m_rtRx2Trim{0.0};
    int m_activeSlice{0}, m_txSlice{0};
    void initializeExtraReceivers();
    bool configureExtraReceiver(int id);
    void stopExtraReceiver(int id);
    void processRxWindow(int window, const std::vector<std::complex<float>>& block);
    void publishExtraSlice(int id);
    void publishRx2Geometry(bool initial = false);
    void publishSliceAvailability();
    void syncReceiverAssignment();
    void restoreExtraReceivers(const QJsonObject& config);
    QJsonObject captureExtraReceivers() const;
    void setExtraOption(int id, const QString& option, const QVariant& value);
    bool tuneReceiverSlice(int id, double hz);
    void refreshReceiverShifts(int window);
    // Every receiver DSP, enabled or not: a notch edit reaches each one so the
    // positional indexes stay in step, and Hl2RxDsp mirrors what it is told
    // before a channel exists and replays it on configure().
    [[nodiscard]] hl2::Hl2RxDsp& receiverDsp(int id) noexcept { return id == 0 ? m_dsp : m_extra[id].dsp; }
    [[nodiscard]] const hl2::Hl2RxDsp& receiverDsp(int id) const noexcept { return id == 0 ? m_dsp : m_extra[id].dsp; }
    [[nodiscard]] int notchIndexFor(int notchId) const;
    // The notch centres are absolute RF; each DSP measures them from its
    // window's DDC centre, the same reference its slice shift uses.
    void syncNotchTuneFrequencies();
    // Replace the DSPs' notch sets with m_notches, from the reference up.
    void seedNotchesIntoDsps();
    // The persisted form under rxDsp.notches: [{centerHz, widthHz, active}].
    [[nodiscard]] QJsonArray notchesJson() const;
    void restoreNotches(const QJsonArray& saved);
    bool validSlice(int id) const;
    double sliceFrequency(int id) const;
    QString sliceMode(int id) const;
    double txFrequency() const { return sliceFrequency(m_txSlice); }
    QString txMode() const { return sliceMode(m_txSlice); }
    void updateTxSelection();
    void handleRx2Spectrum(const std::vector<float>& bins);
    void mixExtraAudio(std::vector<float>& mixed);

    std::unique_ptr<QThread> m_rxThread;
    std::unique_ptr<AnanClient> m_client;   // lives on m_rxThread
    hl2::Hl2RxDsp m_dsp;
    std::atomic<bool> m_rxEnabled{false};
    // Geometry the rx-thread spectrum slicer reads while the GUI thread
    // writes it (the SunSDR m_rt* pattern).
    std::atomic<int> m_rtRateHz{kDefaultDdcRateHz};
    std::atomic<double> m_rtPanCenterHz{7'074'000.0};
    std::atomic<double> m_rtViewCenterHz{0.0};
    std::atomic<double> m_rtDisplayBandwidthHz{0.0};
    std::vector<float> m_spectrumScratch;
    QTimer* m_rateThrottle = nullptr;
    double m_pendingBandwidthHz = 0.0;

    bool m_connected = false;
    // Network diagnostics: AnanClient's per-second counters, mirrored onto
    // this thread and published once a second while connected (HL2 pattern).
    void publishLinkStats();
    LinkStats m_link;
    QTimer* m_linkStatsTimer = nullptr;
    quint64 m_linkRxPacketsAtLastTick = 0;
    bool m_connecting = false;
    QString m_serial;
    QString m_model{QStringLiteral("ANAN-7000DLE")};

    // Operating state (client-owned; RadioStateMemory persists it)
    double m_frequencyHz = 7'074'000.0;
    double m_panCenterHz = 7'074'000.0;
    double m_viewCenterHz = 0.0;
    int m_ddcRateHz = kDefaultDdcRateHz;
    int m_sessionDdcRateHz = kDefaultDdcRateHz;   // the session's fixed rate (low bandwidth mode lowers it)
    int m_freqCalPpb = 0;
    double m_freqCalScale = 1.0;
    void applyFreqCalPpb(int ppb, bool persist);
    double m_displayBandwidthHz = 0.0;   // 0 = usable span of the rate
    QString m_mode{QStringLiteral("LSB")};
    int m_filterLow = -2900;
    int m_filterHigh = -100;
    QString m_agcMode{QStringLiteral("med")};
    int m_agcThresholdDbm = -95;
    int m_attenuatorDb = 0;
    QString m_rxAntenna{QStringLiteral("ANT1")};
    QString m_txAntenna{QStringLiteral("ANT1")};
    int m_tuningStepHz = 500;
    double m_panMinDbm = -150.0;
    double m_panMaxDbm = -30.0;
    // The operator's S-meter/spectrum trim, one value per "band|rxAntenna"
    // (different antennas have different losses, the floor differs per
    // band). m_meterCalibrationTrimDb is the ACTIVE value for the current
    // key; m_meterTrimDefaultDb the fallback for keys never trimmed (the
    // legacy single trim migrates into it).
    double m_meterCalibrationTrimDb = 0.0;
    double m_meterTrimDefaultDb = 0.0;
    QMap<QString, double> m_meterTrimByKey;
    [[nodiscard]] QString meterTrimKey() const;
    void refreshMeterTrim();
    bool m_autoNotch = false;
    // Remembered per radio under rxDsp.notches, like the squelch and AF
    // bands: a notch sits on a carrier that is still there tomorrow.
    // RadioModel drops its TNF markers on disconnect, so publishInitialState()
    // reports every record again after a connect. Ids never recycle.
    struct NotchRecord {
        int id = 0;
        double centerHz = 0.0;
        double widthHz = 0.0;
        bool active = true;
    };
    std::vector<NotchRecord> m_notches;
    int m_nextNotchId = 1;
    bool m_notchesEnabled = true;
    // Receive squelch for the primary slice, remembered PER BAND
    // (txBandKeyForHz): {"on": bool, "level": 0..100}. m_squelchOn/Level
    // mirror the entry for the band the slice is on. A squelch enabled on
    // 6 m stays on 6 m; every other band keeps its own setting.
    QJsonObject m_squelchBands;
    bool m_squelchOn = false;
    int m_squelchLevel = 20;
    void applySquelchBand();
    // Keeps every receive DSP's squelch threshold on the S-meter's dBm scale
    // (meter calibration + engaged attenuation + per band/antenna trim).
    void refreshSquelchReferences();
    // Neural NR (WDSP NNR) per the one slice; model and stage placement are
    // radio-level preferences set from Radio Setup through invokeExtension.
    bool m_nrOn = false;
    int m_nrLevel = 50;
    int m_nnrModel = 0;
    bool m_noiseStagesAfterAgc = false;
    bool m_nbOn = false;
    int m_nbLevel = 50;
    bool m_audioMuted = false;
    float m_audioGain = 1.0f;
    int m_audioPan = 50;
    // Primary slice audio level per band (txBandKeyForHz -> gain 0..1).
    // m_audioBandKey is the band the live m_audioGain belongs to; a band
    // never visited inherits the level the slice arrives with.
    QJsonObject m_audioGainBands;
    QString m_audioBandKey;
    bool applyAudioBand();
    std::vector<float> m_audioMix;

    // S-meter smoothing/publication
    double m_sMeterDbm = -140.0;
    bool m_haveSMeter = false;
    QElapsedTimer m_meterClock;
    QElapsedTimer m_overloadClock;

    // ADC0 overload and automatic attenuation. The hardware's status bit and
    // the DSP's full-scale count both feed one hysteresis counter, ticked at
    // 200 ms; the controller's target is pushed to the DAT-31 and reported
    // through the pan attenuator like an operator change would be.
    void onAutoAttTick();
    void applyAttenuatorLevel(int dB);
    void publishOverload();
    StepAttenuatorController m_autoAtt;
    QTimer* m_autoAttTimer = nullptr;
    int m_overloadLevelPublished = 0;
    int m_autoAttHoldSeconds = 10;
    bool m_preampOn = false;   // Alex 6 m preamp

    // ── Transmit (AnanBackend_Tx.cpp) ──────────────────────────────────
    // IAnanTxTransport
    [[nodiscard]] bool isNetworkCapable() const noexcept override;
    bool submit(const TxStep& step) override;
    // IAnanTxSessionRuntime
    bool prepareAndFlush() override;
    bool beginZeroIqReadiness() override;
    bool admitModulatedIq() override;
    void muteToZeroIq() noexcept override;
    bool stopDrainAndFlush() noexcept override;

    [[nodiscard]] TxSessionPlan makeTxSessionPlan() const;
    bool configureTxDsp();
    void startTxPacerThread();
    void resetTxAudioQueue() noexcept;
    bool enqueueTxAudioPacket(const DucPacket& packet) noexcept;
    bool dequeueTxAudioPacket(DucPacket& packet) noexcept;
    void captureTxBandState();
    void restoreTxBandState(const QString& key);
    void restoreTxSetpoints(const QJsonObject& txSetpoints);
    [[nodiscard]] QJsonObject captureTxSetpoints() const;
    void publishTransmitState();
    void publishTxMeterDefs();
    void applyLiveDrive();
    void traceSpectrumLevel(const std::vector<float>& bins);
    std::vector<float> m_waterfallScratch;   // full usable DDC span, dBm
    int m_panFrameRateFps = 25;
    QElapsedTimer m_traceClock;
    qint64 m_traceWindowStartMs = 0;
    float m_traceWindowSum = 0.0f;
    int m_traceWindowCount = 0;
    std::vector<float> m_traceMedians;
    void onTxBandChanged();
    void handleTxTelemetry(const HighPriorityStatus& status);
    void learnIdleDetectorAdc(const HighPriorityStatus& status);
    [[nodiscard]] static double micLinearGain(int percent) noexcept;

    AnanTxSessionController m_txSession;
    AnanTxDsp m_txDsp;

    // ── PureSignal (docs/anan/PURESIGNAL.md) ────────────────────────────
    static constexpr quint64 kPureSignalStatusRequestId = 0x50530001;   // "PS" + 1
    static constexpr int kPsFeedbackRateHz = 192'000;                     // Thetis ps_rate
    // Peak DUC envelope (1.0 = full scale; the two-tone reaches 0.98) below
    // which the calibrator's top amplitude buckets never fill and no fit can
    // complete: the badge says "low drive" so a quiet mic is not mistaken
    // for a PureSignal fault.
    static constexpr float kPsLowDrivePeak = 0.5F;
public:
    [[nodiscard]] bool txDriveCalibrated() const noexcept { return m_txDriveCalibrated; }
private:
    static constexpr double kPsHardwarePeak = 0.2899;                     // pihpsdr NEW_PROTOCOL ps_setpk (Thetis/Lyra 0.2899)
    bool m_psEnabled = false;
    bool m_psAutoCal = true;
    bool m_psAutoAtt = true;
    int m_psFeedbackAttDb = 31;
    QMap<QString, int> m_psAttByBand;
    QTimer* m_psTimer = nullptr;
    qint64 m_psLastAttStepMs = 0;
    std::array<int, 16> m_psInfo{};
    double m_psMaxTx = 0.0;
    float m_txPeakEnvelope = 0.0F;   // decaying peak of the DUC stream, TX spectrum tick
    bool m_psArmed = false;
    std::vector<double> m_psRef, m_psFb;
    // Diversity receive: the combiner's parameters (gain dB, phase degrees,
    // which ADC is the reference) and their cos/sin form for the receive
    // thread. Status under kDiversityStatusRequestId on every change.
    static constexpr quint64 kDiversityStatusRequestId = 0x44490001;   // "DI" + 1
    bool m_divEnabled = false;
    // Hardware PTT input (status packet byte 4 bit 0, Thetis network.c:686).
    // Off by default per radio so a shorted PTT line cannot key the radio the
    // moment it connects. Debounced: the bit must agree on three consecutive
    // status packets before an edge counts. hardwarePttChanged carries the
    // request up; the model keys back through setKeying(HardwarePtt).
    static constexpr int kHwPttDebouncePackets = 3;
    bool m_hwPttEnabled = false;
    bool m_hwPttActive = false;      // what we last asked the model for
    bool m_hwPttLastRaw = false;
    int m_hwPttStable = 0;
    void observeHardwarePtt(bool raw);
    void setHardwarePttEnabled(bool on, bool persist);
    double m_divGainDb = 0.0;
    double m_divPhaseDeg = 0.0;
    int m_divReference = 0;
    std::atomic<float> m_divCos{1.0F};
    std::atomic<float> m_divSin{0.0F};
    std::atomic<int> m_divRef{0};
    std::vector<std::complex<float>> m_divBlock;
    // Per band (txBandKeyForHz): a null belongs to the antennas on that band.
    // Entering a band with a memory restores it; one without keeps the
    // current settings and remembers them once the operator changes any.
    struct DiversityBandSetting { bool enabled; double gainDb; double phaseDeg; int reference; };
    QMap<QString, DiversityBandSetting> m_divByBand;
    QString m_divBandKey;
    void rememberDiversityForBand();
    void onDiversityBandChanged(const QString& key);
    void applyDiversity();
    void publishDiversityStatus(quint64 requestId);

    // ── Two-tone TUNE (Thetis 2TON) ─────────────────────────────────────
    // With tune mode "two_tone" the TUNE session runs the TX DSP with WDSP's
    // output generator instead of the DC carrier, at the Tune power; the
    // pacer drives the DSP with silence so the generator produces packets.
    static constexpr double kTwoToneF1Hz = 700.0;
    static constexpr double kTwoToneF2Hz = 1900.0;
    static constexpr double kTwoToneMagnitude = 0.49;
    // -1 on the lower-sideband modes: the post-modulator generator has no
    // sideband of its own, so the tones are mirrored to match the mode.
    double twoToneSign() const;
    bool m_txTwoTone = false;          // the requested mode
    bool m_txTwoToneSession = false;   // latched for the running session

    // ── Transmit spectrum (the outgoing DUC IQ, shown while keyed) ──────
    // The pacer copies every packet into a small ring; a 40 ms timer on
    // the backend thread runs the FFT and publishes the frame onto the RX
    // viewport the way the SunSDR does (publishTxSpectrum).
    static constexpr int kTxSpectrumFftSize = 4096;
    static constexpr int kTxSpectrumHopSize = 1024;
    static constexpr std::size_t kTxSpecRingSize = 64;
    std::array<DucPacket, kTxSpecRingSize> m_txSpecRing{};
    std::atomic<std::size_t> m_txSpecWrite{0};
    std::atomic<std::size_t> m_txSpecRead{0};
    hl2::Hl2Spectrum m_txSpectrum{kTxSpectrumFftSize, kTxSpectrumHopSize, false};
    std::vector<float> m_txSpectrumBins;
    std::vector<float> m_txDisplayBins;
    std::vector<std::complex<float>> m_txSpecScratch;
    QTimer* m_txSpectrumTimer = nullptr;
    void onTxSpectrumTick();
    void publishTxSpectrum(const std::vector<float>& wireBins);
    void applyPureSignalToChannel();
    void pureSignalArm();
    void pureSignalDisarm();
    void onPureSignalTick();
    void publishPureSignalStatus(quint64 requestId);
    void feedPureSignal(const float* reference, const float* feedback, int pairs);
    [[nodiscard]] DdcAssignment currentDdcAssignment(bool pureSignal) const;
    std::jthread m_txPacerThread;
    AnanClient::NativeDucSender m_ducSender;
    std::unique_ptr<Resampler> m_txAudioResampler;   // 24 kHz seam -> 48 kHz TXA
    std::array<float, AnanTxDsp::kInputSamples> m_txMicBlock{};
    std::size_t m_txMicFill = 0;
    static constexpr std::size_t kTxAudioQueueCapacity = 64;   // 80 ms at 192 kHz
    std::array<DucPacket, kTxAudioQueueCapacity> m_txAudioQueue{};
    std::atomic<std::size_t> m_txAudioWrite{0};
    std::atomic<std::size_t> m_txAudioRead{0};
    std::atomic<bool> m_txAudioAdmitted{false};
    std::atomic<bool> m_txCarrierOn{false};
    std::atomic<bool> m_txMuteRx{false};
    // Receive audio stays silent this long after unkey. While keyed the
    // receiver runs on the ADC behind the thrown T/R relay; the first audio
    // after unkey came out as a ~100 ms blast about 11 dB over full scale
    // (measured on TCI, 2026-12-04, at every Data2G burst end), which
    // latched Data2G's CLIP and would reach WSJT-X, fldigi or the speaker.
    static constexpr std::chrono::milliseconds kRxSettleAfterUnkey{250};
    std::atomic<std::int64_t> m_rxSettleUntilNs{0};  // steady_clock
    bool rxAudioSilenced() const noexcept;
    // MON is producing on the RX audio bus. Read on the receive thread by
    // handleAudio(), which must then stop emitting its silenced frames or
    // the two producers interleave and the monitor plays time-stretched.
    std::atomic<bool> m_txMonitorOn{false};
    std::atomic<std::uint64_t> m_txPacketsSent{0};
    std::atomic<std::uint64_t> m_txPacerUnderruns{0};
    // TX pacer health for the diagnostics, cumulative across key-downs.
    TxPathCounters m_txPath;
    TxPathPublisher m_txPathPublisher;
    // Network round trip by ICMP echo: Protocol 2 has no replies to time.
    IcmpPinger m_pinger;
    quint32 m_radioIpv4 = 0;
    bool m_rttFirstLogged = false;
    bool m_rttNoReplyLogged = false;
    bool m_txTuneActive = false;
    QElapsedTimer m_txMeterClock;
    QElapsedTimer m_txTelemetryLogClock;
    // Each PA detector's unkeyed ADC reading, learned from the radio's own
    // status packets (learnIdleDetectorAdc); seeded with the Thetis 7000DLE
    // reference offsets until the first idle sample. Never persisted.
    bool m_txIdleAdcSeeded = false;
    double m_txFwdAdcZero = 32.0;
    double m_txRevAdcZero = 28.0;

    // Operator setpoints, persisted per band under txSetpoints (the
    // SunSDR shape). TUNE/MOX state itself is never persisted.
    int m_txDrivePercent = 10;
    // What actually reaches the drive byte: the model's calibrated percent
    // (txHardwareDrivePercent / tuneHardwareDrivePercent) when a curve
    // exists for the band, else the setpoint itself. Never persisted.
    int m_txDriveHardwarePercent = 10;
    int m_txTuneHardwarePercent = 10;
    // False while the hardware percent is the 1:1 placeholder (after a
    // setpoint change, a band change or a restore) and the model has not yet
    // handed over the calibrated value for this band.
    bool m_txDriveCalibrated = false;
    int m_txTunePercent = 10;
    int m_txFilterLowHz = 100;
    int m_txFilterHighHz = 3000;
    int m_txMicGain = 50;
    bool m_txMonitorEnabled = false;
    int m_txMonitorLevel = 0;
    // Push m_txMonitorEnabled/m_txMonitorLevel into the TX DSP's MON tap and
    // m_txMonitorOn. Called from the seam verb, a band restore and configure.
    void applyTxMonitor() noexcept;
    bool m_txProcessorEnabled = false;
    int m_txProcessorLevel = 0;
    QHash<QString, QJsonObject> m_txBandSettings;
    QString m_txBandKey = QStringLiteral("40m");
};

} // namespace AetherSDR::anan
