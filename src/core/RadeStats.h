#pragma once

#include <QMetaType>
#include <QString>
#include <QVector>
#include <QtGlobal>

#include <deque>

namespace AetherSDR {

// FreeDV-style receive and transmit statistics for the RADE v1 modem, the
// figures freedv-gui shows in its Stats window (sync, SNR, frequency and
// clock offset, resyncs) plus what this app can add because it owns the
// whole audio path (input level, decoder load, heard callsigns).
//
// Everything here is measured from the modem itself, on the RADE worker
// thread, and is independent of the radio family: SunSDR, ANAN, HL2 and
// Flex all feed the same decoder.
//
// The speech itself carries no check bits, but every modem frame carries a
// 3-bit unique word in its auxiliary data. The decoder counts unique-word
// errors and drops sync when more than 7 fail in a second (RADE_UW_ERROR_THRESH)
// — the RADE counterpart of FreeDV's Bits / Errs. The end-of-over callsign is
// LDPC + CRC checked and is reported as heard stations.

struct RadeHeardStation {
    QString callsign;
    qint64  timestampMs{0};    // wall clock when decoded
    float   snrDb{0.0f};       // mean receive SNR of the over that carried it
    float   snrMinDb{0.0f};    // lowest and highest SNR in that over; equal to
    float   snrMaxDb{0.0f};    // snrDb when the over was too short to average
    float   freqOffsetHz{0.0f};
};

struct RadeStatsSnapshot {
    bool   active{false};          // engine running
    qint64 timestampMs{0};         // wall clock of this snapshot

    // Receive, now.
    bool   synced{false};
    float  snrDb{0.0f};            // 3 kHz-bandwidth estimate; valid when synced
    float  freqOffsetHz{0.0f};     // valid when synced
    double syncedForSeconds{0.0};  // length of the current over so far

    // Sample clock offset between this receiver and the transmitting station,
    // from the slope of the decoder's frame timing over the current over.
    // Positive: this end takes more samples per transmitted frame, i.e. its
    // sample clock runs fast relative to the far end's.
    bool   clockOffsetValid{false};
    double clockOffsetPpm{0.0};
    double clockSpanSeconds{0.0};  // length of the timing record behind it

    // The current over or, once it ends, the last one. SNR figures skip the
    // first second, while the decoder's smoothed estimate is still settling.
    bool   overValid{false};
    bool   overActive{false};
    double overSeconds{0.0};
    float  overSnrMin{0.0f};
    float  overSnrMax{0.0f};
    double overSnrMean{0.0};
    quint64 overUwBits{0};
    quint64 overUwErrors{0};

    // Session, counted from modem frames (120 ms each), so wall-clock pauses
    // in the audio feed do not distort it.
    double  sessionSeconds{0.0};
    double  syncedSeconds{0.0};
    quint64 acquisitions{0};        // times the decoder synced
    quint64 syncLosses{0};          // overs that ended without an end-of-over:
    quint64 syncLossesUw{0};        //   dropped on unique-word errors
    quint64 syncLossesFade{0};      //   no pilots for 3 s (signal gone)
    quint64 endOfOvers{0};          // overs that ended cleanly with an EOO
    quint64 framesDecoded{0};

    // Unique-word bits checked and in error: session, and the last window.
    quint64 uwBits{0};
    quint64 uwErrors{0};
    quint64 uwBitsWindow{0};
    quint64 uwErrorsWindow{0};

    // Decoder cost per 120 ms modem frame (rade_rx plus FARGAN synthesis),
    // last snapshot window and session worst.
    double decodeMeanMs{0.0};
    double decodeMaxMs{0.0};
    double decodeSessionMaxMs{0.0};

    // Radio audio into the modem, last window. dBFS of the float stream;
    // a full-scale sample (|x| >= 0.999) counts as clipped.
    bool    rxInputValid{false};
    double  rxPeakDbfs{-150.0};
    quint64 rxClipsWindow{0};
    quint64 rxClipsTotal{0};

    // Transmit.
    bool    txActive{false};        // a modem frame was encoded this window
    quint64 txFrames{0};
    quint64 eooSent{0};
    double  txRmsDbfs{-150.0};      // modem output, last active window
    double  txPeakDbfs{-150.0};
    quint64 txClipsTotal{0};
    double  encodeMeanMs{0.0};
    double  encodeMaxMs{0.0};

    // FreeDV Reporter, filled in by the owner of the reporter client.
    // -1 off, 0 enabled but not connected, 1 connected (listening),
    // 2 connected and reporting.
    int reporterState{-1};

    QVector<RadeHeardStation> heard;  // newest first
};

class RadeStatsAccumulator {
public:
    static constexpr int    kFrameSamples   = 960;   // RADE_NMF at 8 kHz
    static constexpr int    kModemRate      = 8000;
    static constexpr double kFrameSeconds   = 0.12;
    static constexpr int    kClockWindowFrames = 500;  // about 60 s
    static constexpr int    kClockMinFrames    = 84;   // about 10 s
    static constexpr int    kSnrSettleFrames   = 8;    // about 1 s
    static constexpr int    kHeardMax          = 20;
    static constexpr int    kUwBitsPerFrame    = 3;    // RADE_NZMF aux bits
    static constexpr int    kUwCheckFrames     = 8;    // RADE_FS / RADE_NMF
    static constexpr int    kUwErrorThreshold  = 7;    // RADE_UW_ERROR_THRESH
    static constexpr qint64 kSnapshotIntervalMs = 1000;

    void reset(qint64 nowMs);

    // After each rade_rx() call. nin: samples that call consumed; tmax and
    // ninNext: the receiver's timing estimate and next intake after the call;
    // bufSamples: size of its receive buffer (RADE_RX_BUF_SIZE).
    struct RxFrame {
        bool  syncedBefore{false};
        bool  syncedAfter{false};
        bool  endOfOver{false};
        int   nin{kFrameSamples};
        int   ninNext{kFrameSamples};
        int   tmax{0};
        int   bufSamples{0};
        float snrDb{0.0f};
        float freqOffsetHz{0.0f};
        qint64 decodeUs{0};
        // Unique word: bits checked and in error in this frame, and whether
        // the decoder dropped sync on its once-a-second error check.
        int   uwBits{0};
        int   uwErrors{0};
        bool  uwFail{false};
    };
    void onRxFrame(const RxFrame& f);

    // Radio audio as fed to the modem (any rate, float, full scale +/-1).
    void onRxInput(const float* samples, int count);

    // One encoded modem frame and the time it took.
    void onTxFrame(const float* modem, int count, qint64 encodeUs);
    void onEooSent();

    void onCallsign(qint64 nowMs, const QString& callsign);

    [[nodiscard]] bool due(qint64 nowMs) const
    {
        return nowMs - m_lastSnapshotMs >= kSnapshotIntervalMs;
    }
    // Closes the per-window figures.
    RadeStatsSnapshot snapshot(qint64 nowMs);

    // Exposed for tests: the clock estimate from the current timing record.
    [[nodiscard]] bool clockOffset(double* ppm, double* spanSeconds) const;

private:
    qint64 m_lastSnapshotMs{0};

    // Receive state.
    bool   m_synced{false};
    float  m_snrDb{0.0f};
    float  m_freqOffsetHz{0.0f};
    quint64 m_overFrames{0};
    quint64 m_totalFrames{0};
    quint64 m_syncedFrames{0};
    quint64 m_acquisitions{0};
    quint64 m_syncLosses{0};
    quint64 m_syncLossesUw{0};
    quint64 m_syncLossesFade{0};
    quint64 m_uwBits{0};
    quint64 m_uwErrors{0};
    quint64 m_uwBitsWindow{0};
    quint64 m_uwErrorsWindow{0};
    quint64 m_overUwBits{0};
    quint64 m_overUwErrors{0};
    quint64 m_endOfOvers{0};
    quint64 m_framesDecoded{0};

    // Absolute sample position of each frame in the current over.
    qint64 m_samplesConsumed{0};
    qint64 m_overFrameIndex{0};
    struct TimingPoint { qint64 frame; qint64 position; };
    std::deque<TimingPoint> m_timing;

    // Over SNR.
    bool   m_overValid{false};
    double m_overSeconds{0.0};
    float  m_overSnrMin{0.0f};
    float  m_overSnrMax{0.0f};
    double m_overSnrSum{0.0};
    int    m_overSnrCount{0};

    // Decode cost window.
    qint64 m_decodeSumUs{0};
    qint64 m_decodeMaxUs{0};
    int    m_decodeCount{0};
    qint64 m_decodeSessionMaxUs{0};

    // Input level window.
    float   m_rxPeak{0.0f};
    bool    m_rxSeen{false};
    quint64 m_rxClipsWindow{0};
    quint64 m_rxClipsTotal{0};

    // Transmit window.
    quint64 m_txFrames{0};
    quint64 m_txFramesWindow{0};
    quint64 m_eooSent{0};
    double  m_txSumSq{0.0};
    quint64 m_txSamples{0};
    float   m_txPeak{0.0f};
    quint64 m_txClipsTotal{0};
    qint64  m_encodeSumUs{0};
    qint64  m_encodeMaxUs{0};
    double  m_lastTxRmsDbfs{-150.0};
    double  m_lastTxPeakDbfs{-150.0};
    double  m_lastEncodeMeanMs{0.0};
    double  m_lastEncodeMaxMs{0.0};

    QVector<RadeHeardStation> m_heard;
};

} // namespace AetherSDR

Q_DECLARE_METATYPE(AetherSDR::RadeStatsSnapshot)
