#pragma once

#include "core/backends/IRadioBackend.h"
#include "core/backends/TxPathCounters.h"
#include "core/backends/IcmpPinger.h"
#include "core/backends/hl2/Hl2RxDsp.h"
#include "core/backends/hl2/Hl2Spectrum.h"
#include "core/backends/StepAttenuatorController.h"
#include "core/Resampler.h"
#include "SunSdrStream.h"
#include "SunSdrTransport.h"
#include "SunSdrTxSessionController.h"
#include "SunSdrTxDsp.h"
#include "SunSdrTxStream.h"

#include <QTimer>
#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>

#include <memory>
#include <mutex>
#include <array>
#include <atomic>
#include <chrono>
#include <thread>
#include <deque>

class QThread;

namespace AetherSDR::sunsdr {

class SunSdrBackend final : public IRadioBackend,
                            private ISunSdrTxTransport,
                            private ISunSdrTxSessionRuntime {
    Q_OBJECT
public:
    explicit SunSdrBackend(QObject* parent = nullptr);
    ~SunSdrBackend() override;

    RadioCapabilities capabilities() const override;
    bool ownsRxAudio() const override { return true; }
    void applyRestoredState(const RestoredRadioState& state) override;
    RestoredRadioState currentOperatingState() const override;
    [[nodiscard]] WdspChannel::Mode appliedDspMode() const noexcept
        { return m_dsp.mode(); }
    [[nodiscard]] int appliedDspSampleRateHz() const noexcept
        { return m_dsp.activeWdspDspSampleRateHz(); }
    [[nodiscard]] double appliedDspShiftHz() const noexcept
    { return m_dsp.shiftHz(); }
    [[nodiscard]] double appliedRx2DspShiftHz() const noexcept
    { return m_rx2Dsp.shiftHz(); }
    [[nodiscard]] double appliedRx2SubDspShiftHz() const noexcept
    { return m_rx2SubDsp.shiftHz(); }
    void connectRadio(const RadioConnectRequest& request) override;
    // Second half of connectRadio, run once the receive chains are built:
    // sockets, counters, notches, AGC, Start.
    void openSession(const RadioConnectRequest& request);
    void disconnectRadio() override;
    bool isConnected() const override { return m_connected; }
    LinkStats linkStats() const override;
    void setSliceFrequency(int sliceId, double hz) override;
    void setSliceMode(int sliceId, const QString& mode) override;
    void setSliceFilter(int sliceId, int lowHz, int highHz) override;
    void setSliceAgc(int sliceId, const QString& mode, int thresholdDb) override;
    void setSliceAutoNotch(int sliceId, bool on) override;
    [[nodiscard]] bool appliedAutoNotch(int sliceId) const;
    void setSliceNoiseReduction(int sliceId, bool on, int level) override;
    [[nodiscard]] bool appliedNoiseReduction(int sliceId) const;
    void setSliceNoiseBlanker(int sliceId, bool on, int level) override;
    [[nodiscard]] bool appliedNoiseBlanker(int sliceId) const;
    void setSliceSquelch(int sliceId, bool on, int level) override;
    // FM repeater: transmit on RX ± offset with an optional CTCSS tone.
    void setSliceFmToneMode(int sliceId, const QString& mode) override;
    void setSliceFmToneValue(int sliceId, double hz) override;
    void setSliceRepeaterOffsetDir(int sliceId, const QString& direction) override;
    void setSliceFmRepeaterOffset(int sliceId, double hz) override;
    [[nodiscard]] double repeaterTxShiftHz(int sliceId) const noexcept;
    [[nodiscard]] bool appliedSquelch(int sliceId) const;
    [[nodiscard]] int appliedSquelchLevel(int sliceId) const;
    void setSliceAudioMute(int sliceId, bool mute) override;
    void setSliceAudioGain(int sliceId, int gainPercent) override;
    [[nodiscard]] int appliedAudioGainPercent(int sliceId) const;
    void setSliceAudioPan(int sliceId, int panPercent) override;
    void setActiveSlice(int sliceId) override;
    void setTxSlice(int sliceId) override;
    bool createSlice(const QString& panId, double frequencyHz) override;
    bool removeSlice(int sliceId) override;
    bool createPanadapter() override;
    bool removePanadapter(const QString& panId) override;
    void setPanCenter(const QString& panId, double hz, PanCenterIntent intent) override;
    void setPanBandwidth(const QString& panId, double hz) override;
    void setPanPreamp(const QString& panId, int step) override;
    void setPanAttenuator(const QString& panId, int step) override;
    // Test seams (offline)
    [[nodiscard]] int appliedFrontEndState() const noexcept { return m_frontEndState; }
    [[nodiscard]] int overloadLevel() const noexcept { return m_overloadLevelPublished; }
    void setPanFrameRate(const QString& panId, int fps) override;
    void createNotch(double centerHz, double widthHz) override;
    void setNotch(int notchId, const NotchDelta& delta) override;
    void removeNotch(int notchId) override;
    void setNotchesEnabled(bool on) override;
    void setSliceRxAntenna(int sliceId, const QString& antenna) override;
    void setKeying(bool key) override;
    void setTune(bool on, int tunePowerPercent = -1) override;
    void setTunePower(int percent) override;
    void setExternalPaEnabled(bool enabled) override;
    void setTxPower(int percent) override;
    void setTxFilter(int lowHz, int highHz) override;
    void setMicGain(int level) override;
    void setTxMonitor(bool on, int level) override;
    void setSpeechProcessor(bool on, int level) override;
    // Remembered and restored; the SunSDR has no VOX or AM-carrier stage yet.
    void setVox(bool on, int level, int delayMs) override;
    void setAmCarrierLevel(int level) override;
    void setMicAcc(bool on) override;
    void setSliceLocked(int sliceId, bool locked) override;
    bool supportsSliceIqTap() const override { return true; }
    bool setSliceIqTap(int sliceId, SliceIqTap tap) override;
    bool setSliceAudioSubstitute(int sliceId, SliceAudioSubstitute substitute) override;
    void submitTxAudio(const QByteArray& int16Stereo, int sampleRateHz,
                       bool clientLeveled) override;
    void invokeExtension(const QString& ns, const QString& verb,
                         quint64 requestId, const QVariant& arg) override;

signals:
    // First-connect WDSP/FFTW preparation can take tens of seconds on a clean
    // machine. These stage signals let the GUI prove the connect is advancing.
    void dspSetupProgress(const QString& stage, int done, int total);
    void dspSetupFinished();

private:
    [[nodiscard]] bool isNetworkCapable() const noexcept override { return true; }
    bool submit(const TxCommandDatagram& datagram) override;
    bool prepareAndFlush() override;
    bool beginZeroIqReadiness() override;
    bool admitModulatedIq() override;
    bool stopDrainAndFlush() noexcept override;
    TxSessionPlan makeTxSessionPlan() const;
    void startTxPacerThread();
    void resetTxAudioQueue() noexcept;
    bool enqueueTxAudioPacket(std::span<const std::complex<float>> packet) noexcept;
    bool dequeueTxAudioPacket(SunSdrTxResampler::Packet& packet) noexcept;
    void processTxSpectrum(std::span<const std::complex<float>> packet);
    void publishTxSpectrum(const std::vector<float>& wireBins);
    bool configureTxDsp();
    void tune(double hz);
    bool tuneHardwareCenter(double hz);
    bool switchRxBandPath(bool toVhf);
    [[nodiscard]] ConfigProfile rxConfigProfile() const noexcept;
    void applyMode(quint64 generation, int attemptsRemaining);
    void publishInitialState();
    bool applySliceAutoNotch(int sliceId);
    bool applySliceNoiseReduction(int sliceId);
    bool applySliceNoiseBlanker(int sliceId);
    // Pushes the slice's remembered squelch for the band it is on into its
    // receive DSP; the overload also reports the applied state in `delta`.
    bool applySliceSquelch(int sliceId);
    void applySliceSquelch(int sliceId, SliceDelta& delta);
    // Moves the slice's audio level to the band it is now on: the band being
    // left keeps the level it was left at, the band being entered recalls
    // its own. Returns true when the band changed; the overload then reports
    // the level in `delta` so the AF slider follows.
    bool applySliceAudioBand(int sliceId);
    void applySliceAudioBand(int sliceId, SliceDelta& delta);
    void applyNoiseStagePreferences();
    void applySquelchReferences();
    hl2::Hl2RxDsp* sliceRxDsp(int sliceId);
    // The operating-state band identity (txBandKeyForHz, including GEN) of
    // the frequency a slice is tuned to: the key under which its per-band
    // receive DSP preferences (ANF, squelch) are remembered.
    QString sliceBandKey(int sliceId) const;
    void applyFrontEndState(int state, bool forceWrite = false);
    void applyRxAntenna(const QString& antenna, bool forceWrite = false);
    void handleSliceAudio(int sliceId, const std::vector<float>& pcm);
    void handleRx2SliceAudio(int sliceId, const std::vector<float>& pcm);
    void handleStreamTelemetry(const QByteArray& bytes);
    void queueRxDisplayFrame(const IqDatagram& frame);
    void drainRxDisplayFrames();
    void processRxDisplayFrame(IqDatagram frame);
    void mixRx2Audio(std::vector<float>& output);
    void publishRxRealtimeState() noexcept;
    void processRx2TopologyStep();
    void completeRx2Topology(bool enabled);
    static WdspChannel::Mode dspMode(const QString& mode);
    static QByteArray floatBytes(const std::vector<float>& values);
    static QString txBandKeyForHz(double hz);
    void captureTxBandState();
    void restoreTxBandState(const QString& key);
    void restoreTxSetpoints(const QJsonObject& txSetpoints);
    QJsonObject captureTxSetpoints() const;
    [[nodiscard]] double txFrequencyHz() const noexcept;
    [[nodiscard]] double txReceiveFrequencyHz() const noexcept;
    [[nodiscard]] const QString& txMode() const noexcept;
    void applyTxCtcss();
    void emitRepeaterState(int sliceId);
    void fillRepeaterState(int sliceId, SliceDelta& delta) const;
    void syncNotchTuneFrequencies();
    void seedNotches(hl2::Hl2RxDsp& dsp, double tuneHz);
    void seedAllNotches();
    // The persisted form under rxDsp.notches: [{centerHz, widthHz, active}].
    [[nodiscard]] QJsonArray notchesJson() const;
    void restoreNotches(const QJsonArray& saved);
    [[nodiscard]] int notchIndexFor(int notchId) const;

    SunSdrTransport m_control;
    std::unique_ptr<SunSdrStream> m_stream;
    std::unique_ptr<QThread> m_rxThread;
    std::unique_ptr<QObject> m_displayWorker;
    std::unique_ptr<QThread> m_displayThread;
    SunSdrTxSessionController m_txSession;
    SunSdrTxPacketPacer m_txPacer;
    std::jthread m_txPacerThread;
    // Unkey waits for the pacer LOOP to end (no datagram after release), never
    // for the thread to exit: Windows holds thread exit (and start) while any
    // DLL is loading, and a VST plugin loading at start-up that needs the GUI
    // thread then deadlocks a GUI thread blocked in join(). 0 = not started,
    // 1 = sending, 2 = finished or cancelled before it started.
    std::atomic<int> m_txPacerState{2};
    std::vector<std::jthread> m_retiredTxPacers;
    void retireTxPacerThread();
    // connectRadio builds the four receive chains here (FFTW planning on a
    // cold machine takes long enough to freeze the GUI); openSession runs
    // when it is done. The generation orphans a setup that was disconnected
    // while running.
    std::jthread m_dspSetupThread;
    std::atomic<bool> m_dspSetupInFlight{false};
    unsigned m_dspSetupGeneration = 0;
    SunSdrTxResampler::Packet m_txPacket{};
    SunSdrTxDsp m_txDsp;
    std::unique_ptr<Resampler> m_txAudioResampler;
    std::array<float, SunSdrTxDsp::kInputSamples> m_txMicBlock{};
    std::size_t m_txMicFill = 0;
    // 5.12 ms a packet. This bounds how far a producer may run ahead of the
    // wire clock, not the latency: a live mic stays a block or two deep. 32
    // (~159 ms) was smaller than the AX.25 modem's deliberate 120 ms lead plus
    // one thread-hop stall, and a full queue drops the newest packet, which on
    // 2 m FM APRS removed whole stretches of the frame on air.
    static constexpr std::size_t kTxAudioQueueCapacity = 128;
    // Heap-held: at 128 packets the ring is ~200 KB, too large to live inside
    // an object that tests (and any caller) may construct on the stack.
    std::unique_ptr<std::array<SunSdrTxResampler::Packet, kTxAudioQueueCapacity>>
        m_txAudioQueue = std::make_unique<
            std::array<SunSdrTxResampler::Packet, kTxAudioQueueCapacity>>();
    std::atomic<std::size_t> m_txAudioWrite{0};
    std::atomic<std::size_t> m_txAudioRead{0};
    std::atomic<bool> m_txAudioAdmitted{false};
    // Per-transmission audio accounting, logged once at unkey: every place a
    // TX audio sample can be lost between submitTxAudio() and the wire.
    struct TxAudioAccounting {
        std::atomic<quint64> blockedFrames{0};   // submitted before admission / while tuning
        std::atomic<quint64> enqueued{0};        // DSP packets queued for the wire
        std::atomic<quint64> overrunDropped{0};  // DSP packets dropped: queue full
        std::atomic<quint64> sentAudio{0};       // wire packets carrying DSP output
        std::atomic<quint64> silenceBefore{0};   // zero-IQ packets before the first audio
        std::atomic<quint64> silenceGaps{0};     // zero-IQ packets after audio began
        std::atomic<int> maxDepth{0};            // deepest queue seen, packets
        std::atomic<bool> sawAudio{false};
        // Timeline, ms since prepareAndFlush (key-up start).
        std::atomic<long long> t0Ns{0};
        std::atomic<int> firstAudioMs{-1};
        std::atomic<int> lastAudioMs{-1};
        std::atomic<int> unkeyMs{-1};
        // Radio forward-power telemetry while keyed and for 1.5 s after.
        static constexpr int kRfSlots = 512;
        std::array<std::atomic<int>, kRfSlots> rfMs{};
        std::array<std::atomic<int>, kRfSlots> rfAdc{};
        std::atomic<int> rfCount{0};
        std::atomic<bool> rfRecording{false};
        void reset() noexcept
        {
            blockedFrames = 0; enqueued = 0; overrunDropped = 0; sentAudio = 0;
            silenceBefore = 0; silenceGaps = 0; maxDepth = 0; sawAudio = false;
            firstAudioMs = -1; lastAudioMs = -1; unkeyMs = -1; rfCount = 0;
            t0Ns = steadyNs();
            rfRecording = true;
        }
        static long long steadyNs() noexcept
        {
            return std::chrono::duration_cast<std::chrono::nanoseconds>(
                       std::chrono::steady_clock::now().time_since_epoch()).count();
        }
        int nowMs() const noexcept
        {
            return static_cast<int>((steadyNs() - t0Ns.load()) / 1'000'000);
        }
    } m_txAcct;
    std::atomic<bool> m_txAcctArmed{false};
    void logTxRfTimeline();
    void logTxAudioAccounting(const char* when);
    std::atomic<bool> m_rxIqEnabled{true};
    std::atomic<bool> m_firstIqPending{false};
    // sunsdr-rx thread only: once-per-second receive-health report state.
    struct RxHealth {
        std::uint64_t accepted = 0, rejected = 0;
        std::uint64_t missingRx1 = 0, missingRx2 = 0;
        std::uint64_t dropped = 0, busy = 0;
        std::uint64_t iqSamples = 0, dspBlocks = 0, audioFrames = 0;
    };
    RxHealth m_rxHealthLast;
    QElapsedTimer m_rxReportClock;
    int m_rxReportTicks = 0;
    // 60 s precise-rate window (QPC nanoseconds, not tick counts).
    QElapsedTimer m_rxRateClock;
    RxHealth m_rxRateStart;
    std::uint64_t m_rxRateStartIq1 = 0;
    std::uint64_t m_rxRateStartTelemetry = 0;
    std::uint64_t m_rxRateStartIdle = 0;
    std::uint64_t m_rxIqSamplesToDsp = 0;    // RX1 samples after resampling
    std::uint64_t m_rxAudioFramesEmitted = 0; // stereo frames on audioFrameReady
    void reportRxHealth();
    std::atomic<bool> m_rtRx2Enabled{false};
    std::atomic<bool> m_rtRx2SubSliceActive{false};
    std::atomic<bool> m_rtSubSliceActive{false};
    std::atomic<double> m_rtRx2PanCenterHz{14'200'000.0};
    std::atomic<double> m_rtRx2ViewCenterHz{14'200'000.0};
    std::atomic<double> m_rtPanCenterHz{0.0};
    std::atomic<double> m_rtViewCenterHz{0.0};
    std::atomic<double> m_rtDisplayBandwidthHz{312500.0};
    // The radio sends about 1,500 small IQ datagrams per second. Posting one
    // Qt event per datagram makes display delivery vulnerable to ordinary
    // scheduler pauses: the old 64-event queue represented only ~41 ms and a
    // short pause therefore punched a visible hole in waterfall time. Keep a
    // bounded FIFO behind one scheduled drain instead. The larger bound is
    // still below 1 MiB and absorbs transient stalls without adding steady-
    // state latency; the dedicated display thread drains it in small batches.
    std::mutex m_displayQueueMutex;
    std::deque<IqDatagram> m_displayFrames;
    bool m_displayDrainScheduled{false};
    static constexpr std::size_t kMaxPendingDisplayFrames = 512;
    static constexpr std::size_t kDisplayDrainBatchFrames = 64;
    bool m_txTuneActive = false;
    hl2::Hl2RxDsp m_dsp;
    hl2::Hl2RxDsp m_subDsp;
    hl2::Hl2RxDsp m_rx2Dsp;
    hl2::Hl2RxDsp m_rx2SubDsp;
    struct NotchRecord {
        int id = 0;
        double centerHz = 0.0;
        double widthHz = 0.0;
        bool active = true;
    };
    std::vector<NotchRecord> m_notches;
    int m_nextNotchId = 1;
    bool m_notchesEnabled = true;
    hl2::Hl2Spectrum m_nativeSpectrum;
    hl2::Hl2Spectrum m_waterfallSpectrum;
    hl2::Hl2Spectrum m_rx2NativeSpectrum;
    hl2::Hl2Spectrum m_rx2WaterfallSpectrum;
    hl2::Hl2Spectrum m_txSpectrum;
    std::vector<float> m_txSpectrumBins;
    std::vector<float> m_displayTxSpectrumBins;
    std::unique_ptr<Resampler> m_iResampler;
    std::unique_ptr<Resampler> m_qResampler;
    std::unique_ptr<Resampler> m_rx2IResampler;
    std::unique_ptr<Resampler> m_rx2QResampler;
    std::unique_ptr<QTimer> m_firstIqTimer;
    std::unique_ptr<QTimer> m_sessionKeepaliveTimer;
    // The 2 s heartbeat sends 0x18 only. 0x5A (state repeat) goes out only
    // when the 0x1F telemetry has gone quiet (kTelemetryStaleMs), or always
    // with ARTEMIS_SUNSDR_STATE_REPEAT=1 (the old behaviour, for A/B). See
    // the timer in the constructor for why.
    static constexpr qint64 kTelemetryStaleMs = 3000;
    // Host frequency calibration (Radio Setup -> Calibration, the ANAN/HL2
    // contract): the crystal error in ppb, stored per radio, applied to every
    // commanded frequency in sunsdr::encodeFrequency.
    void applyFreqCalPpb(int ppb, bool persist);
    int m_freqCalPpb = 0;
    QString m_radioSerial;
    QElapsedTimer m_lastTelemetryClock;
    bool m_alwaysStateRepeat = false;
    // Network diagnostics: SunSdrStream's per-second counters, mirrored onto
    // this thread and published once a second while connected (HL2 pattern).
    void publishLinkStats();
    LinkStats m_link;
    QTimer* m_linkStatsTimer = nullptr;
    quint64 m_linkRxPacketsAtLastTick = 0;
    // TX IQ bytes the native pacer thread put on the wire; it sends on the
    // stream's descriptor directly, so the stream cannot count them.
    std::atomic<std::uint64_t> m_txPacerBytes{0};
    // TX pacer health (packets, silence padding, lateness, send failures).
    TxPathCounters m_txPath;
    TxPathPublisher m_txPathPublisher;
    QElapsedTimer m_lastKeyedClock;   // restarted on every tick spent keyed
    // Network round trip by ICMP echo: the radio answers nothing in its own
    // protocol that could be timed (keepalive and state repeat included).
    IcmpPinger m_pinger;
    quint32 m_radioIpv4 = 0;
    bool m_rttNoReplyLogged = false;
    bool m_rttFirstLogged = false;
    std::unique_ptr<QTimer> m_txSpectrumTimer;
    std::unique_ptr<QTimer> m_rx2TopologyTimer;
    std::vector<RxTopologyStep> m_rx2TopologySteps;
    std::size_t m_rx2TopologyIndex = 0;
    bool m_rx2TopologyTarget = false;
    bool m_rx2TopologyActive = false;
    QElapsedTimer m_spectrumClock;
    std::array<QElapsedTimer, 4> m_meterClocks;
    QElapsedTimer m_rx2SpectrumClock;
    QElapsedTimer m_txMeterClock;
    QElapsedTimer m_txTelemetryLogClock;
    bool m_hardwarePttActive = false;
    qint64 m_lastSpectrumMs = 0;
    std::atomic<int> m_panFrameRateFps{60};
    std::vector<float> m_spectrumBins;
    std::vector<float> m_displaySpectrumBins;
    std::vector<float> m_waterfallBins;
    std::vector<float> m_displayWaterfallBins;
    std::vector<float> m_rx2SpectrumBins;
    std::vector<float> m_rx2DisplaySpectrumBins;
    std::vector<float> m_rx2WaterfallBins;
    qint64 m_rx2LastSpectrumMs = 0;
    std::atomic<int> m_rx2PanFrameRateFps{60};
    bool m_connected = false;
    bool m_connecting = false;
    bool m_currentBandIsVhf = false;
    bool m_rx2Enabled = false;
    bool m_rx2SubSliceActive = false;
    bool m_restoreRx2 = false;
    double m_rx2FrequencyHz = 14'200'000.0;
    double m_rx2PanCenterHz = 14'200'000.0;
    double m_rx2ViewCenterHz = 14'200'000.0;
    QString m_rx2Mode = QStringLiteral("USB");
    int m_rx2FilterLow = 100;
    int m_rx2FilterHigh = 2900;
    int m_rx2AgcThreshold = -101;
    QString m_rx2AgcMode = QStringLiteral("med");
    double m_rx2SubFrequencyHz = 14'220'000.0;
    QString m_rx2SubMode = QStringLiteral("USB");
    int m_rx2SubFilterLow = 100;
    int m_rx2SubFilterHigh = 2900;
    int m_rx2SubAgcThreshold = -101;
    QString m_rx2SubAgcMode = QStringLiteral("med");
    double m_frequencyHz = 14'200'000.0;
    double m_panCenterHz = 0.0;
    // Client viewport center. The physical IQ center above remains fixed for
    // CPAN; zoom/pan may move this frame inside that 312.5 kHz capture.
    double m_viewCenterHz = 0.0;
    QString m_mode = QStringLiteral("USB");
    int m_filterLow = 100;
    int m_filterHigh = 2900;
    int m_agcThreshold = -101;
    bool m_subSliceActive = false;
    int m_activeSliceId = 0;
    int m_txSliceId = 0;
    double m_subFrequencyHz = 14'220'000.0;
    QString m_subMode = QStringLiteral("USB");
    int m_subFilterLow = 100;
    int m_subFilterHigh = 2900;
    int m_subAgcThreshold = -101;
    QString m_subAgcMode = QStringLiteral("med");
    std::array<bool, 4> m_sliceAudioMuted{false, false, false, false};
    std::array<float, 4> m_sliceAudioGain{1.0f, 1.0f, 1.0f, 1.0f};
    std::array<int, 4> m_sliceAudioPan{50, 50, 50, 50};
    std::array<std::vector<float>, 4> m_sliceAudioPending;
    std::deque<std::vector<float>> m_rx2AudioBlocks;
    std::vector<float> m_audioMix;
    mutable std::recursive_mutex m_rxAudioStateMutex;
    quint64 m_modeGeneration = 0;
    int m_frontEndState = 2; // 0 dB bypass (wire 0x82)
    std::array<double, 4> m_sMeterDbm{-140.0, -140.0, -140.0, -140.0};
    double m_meterCalibrationTrimDb = 0.0;
    std::atomic<double> m_spectrumCalibrationDb{18.98}; // reference + front end + trim
    void updateSpectrumCalibration();
    void calibrateSpectrum(std::vector<float>& bins, int fftSize) const;
    std::array<bool, 4> m_haveSMeter{false, false, false, false};
    int m_tuningStepHz = 500;
    double m_panMinDbm = -150.0;
    double m_panMaxDbm = -30.0;
    double m_displayBandwidthHz = 312500.0;
    QString m_rxAntenna = QStringLiteral("ANT1");
    // Per slice, using the existing operating-state band identity. Preferences
    // survive mode bypass; the adaptive coefficients are never persisted.
    std::array<QJsonObject, 4> m_autoNotchBands;
    // Per slice and per band, like ANF: {"on": bool, "level": 0..100}. A
    // squelch enabled on 2 m stays on 2 m; every other band keeps its own
    // setting until the operator changes it there.
    std::array<QJsonObject, 4> m_squelchBands;
    // Slice audio level per slice and per band (band key -> gain 0..1), so a
    // level set for quiet HF SSB is not what a full-quieting 2 m FM signal
    // plays at. m_audioBandKey is the band each slice's live
    // m_sliceAudioGain belongs to. A band never visited inherits the level
    // the slice arrives with and owns it from then on. Guarded by
    // m_rxAudioStateMutex with the gains themselves.
    std::array<QJsonObject, 4> m_audioGainBands;
    std::array<QString, 4> m_audioBandKey;
    // ADC overload and auto-attenuation on the four-position front-end
    // selector. The SunSDR wire reports no overload, so the host detects it
    // from raw IQ pinned at the rail (RX1 stream, before resampling). The
    // controller's "level" is attenuation, so level = 3 - selector state:
    // 0 = +10 dB preamp, 1 = 0 dB, 2 = -10 dB, 3 = -20 dB.
    void onAutoAttTick();
    void applyFrontEndLevel(int level);
    void publishOverload();
    StepAttenuatorController m_autoAtt;
    QTimer* m_autoAttTimer = nullptr;
    int m_overloadLevelPublished = 0;
    int m_autoAttHoldSeconds = 10;
    std::atomic<std::uint32_t> m_rawClippedSamples{0};
    // Neural NR (WDSP NNR) per slice, persisted with the ANF under rxDsp.
    // The model and the stage placement are per radio, not per slice: one
    // chain layout for all four receivers.
    std::array<bool, 4> m_nbOn{false, false, false, false};
    std::array<int, 4> m_nbLevel{50, 50, 50, 50};
    std::array<bool, 4> m_nrOn{false, false, false, false};
    std::array<int, 4> m_nrLevel{50, 50, 50, 50};
    int m_nnrModel = 0;
    bool m_noiseStagesAfterAgc = false;
    QHash<QString, QJsonObject> m_txBandSettings;
    QString m_txBandKey = QStringLiteral("20m");
    int m_txDrivePercent = 1;
    int m_txTunePercent = 1;
    // Logical setpoints above remain operator-requested watts/percent and are
    // persisted. These transient values are the calibrated hardware drive.
    int m_txDriveHardwarePercent = 1;
    int m_txTuneHardwarePercent = 1;
    int m_txFilterLowHz = 100;
    int m_txFilterHighHz = 3000;
    int m_txMicGain = 50;
    int m_txMonitorLevel = 0;
    int m_txProcessorLevel = 0;
    bool m_voxEnable = false;
    int m_voxLevel = 50;
    int m_voxDelay = 50;
    int m_amCarrierLevel = 50;
    bool m_micAcc = false;
    std::array<bool, 4> m_sliceLocked{};
    // Slice A receive IQ tap (D-STAR). Swapped atomically: the IQ thread
    // reads it per block while the GUI thread installs or removes it.
    std::atomic<std::shared_ptr<const SliceIqTap>> m_sliceIqTap;
    std::atomic<std::shared_ptr<const SliceAudioSubstitute>> m_sliceAudioSubstitute;
    std::vector<float> m_substitutedAudio;   // guarded by m_rxAudioStateMutex
    static constexpr double kSliceAudioRateHz = 24000.0;   // Hl2RxDsp::Config::audioSampleRateHz
    struct RepeaterState {
        QString direction = QStringLiteral("simplex");  // simplex | up | down
        double offsetHz = 0.0;
        bool toneOn = false;
        double toneHz = 100.0;
    };
    // Remembered per receive frequency (key: kHz), persisted with the
    // operating state. A frequency never set up is simplex, no tone, so an
    // offset left on a repeater can never follow the VFO to 144.390.
    QJsonObject m_repeaterMemory;
    [[nodiscard]] double sliceRxFrequencyHz(int sliceId) const noexcept;
    [[nodiscard]] QString repeaterKey(int sliceId) const;
    [[nodiscard]] RepeaterState repeaterFor(int sliceId) const;
    void storeRepeater(int sliceId, const RepeaterState& state);
    bool m_txMonitorEnabled = false;
    bool m_txProcessorEnabled = false;
    // Push m_txMonitorEnabled/m_txMonitorLevel into the TX DSP's MON tap.
    // Called wherever those two change: the seam verb, a band restore, and
    // the reset-to-defaults path.
    void applyTxMonitor() noexcept;
    QString m_txAntenna = QStringLiteral("A2");
    bool m_externalPaEnabled = false;
    bool m_txCfirEnabled = true;
    static constexpr int kNativeSampleRate = 312500;
    // 38.1 Hz/bin across the native 312.5 kHz window. The former 1024-point
    // analyzer delivered 305 Hz/bin and visibly merged narrow HF signals.
    static constexpr int kSpectrumFftSize = 8192;
    // Overlap adjacent analyzer windows so the 8192-point resolution does not
    // impose a 38 FPS ceiling. At the native 312.5 kHz rate this 4096-sample
    // hop can supply up to ~76 fresh spectra/s while retaining the full RBW.
    static constexpr int kSpectrumHopSize = 4096;
    static constexpr int kWaterfallFftSize = 131072;
    static constexpr int kWaterfallHopSize = 8192;
    static constexpr int kDspInputRate = 192000;
    static constexpr int kTxSpectrumFftSize = 4096;
    static constexpr int kTxSpectrumHopSize = 1024;
    static constexpr double kTxWireSampleRate = 39'062.5;
    // Leave room for the widest supported receive filter at either edge.
    static constexpr double kMaxDspShiftHz =
        kDspInputRate * 0.5 - 12'000.0;
};

} // namespace AetherSDR::sunsdr
