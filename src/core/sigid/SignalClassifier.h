// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Signal identification for a slice's channel (host-DSP radios: SunSDR).
//
// Classifier watches the channel power against a running noise floor. When a
// transmission appears it collects the channel's complex baseband (about
// 48 kS/s, +/-9 kHz) and hands a Burst to the caller: once early (after 2 s,
// `ongoing`), and again when the signal drops (or every 8 s while it stays
// on). The DMR and System Fusion receivers run alongside on the same IQ, so
// a Burst also says whether either of them found its sync or decoded a call.
//
// analyse() turns a Burst into an Analysis: what kind of signal it most
// likely is and the evidence (occupied bandwidth, FM deviation, number of
// FSK levels, symbol-rate lines, audio tones, CTCSS, decoded AX.25 packets).
// It is pure computation, meant to run off the IQ thread.
//
// Classifier is not thread-safe: one thread calls process(); callbacks run on
// that thread.

#include <complex>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace AetherSDR::sigid {

enum class Kind {
    Unknown,
    TooShort,       // not enough signal to say
    Carrier,        // unmodulated carrier
    AnalogFm,       // FM voice
    FmTone,         // FM carrying one steady audio tone
    Am,
    Afsk1200,       // 1200-baud AFSK (AX.25 packet, APRS)
    Fsk9600,        // 9600-baud FSK packet (G3RUH)
    Dmr,            // DMR sync found
    Fusion,         // Yaesu System Fusion frame decoded
    P25,            // P25 phase 1 frame sync found (C4FM)
    Fsk4_4800,      // 4-level FSK at 4800 baud, no DMR/Fusion sync (P25 phase 1 likely)
    Fsk4_2400,      // 4-level FSK at 2400 baud (NXDN 4800, dPMR)
    Gmsk4800,       // 2-level GMSK/FSK at 4800 baud (D-STAR likely)
};

const char* kindName(Kind kind);

struct Burst {
    std::vector<std::complex<float>> baseband;   // channel at 0 Hz, the slice's frequency
    double rateHz{48000.0};
    double floorPower{1e-12};   // channel noise power (linear, same scale as |baseband|^2)
    double startSeconds{0.0};   // stream time the signal appeared
    double durationSeconds{0.0};// how long it has been on (can exceed the baseband held)
    double peakDb{0.0};         // channel power over the floor, peak 10 ms block
    bool ongoing{false};

    // What the protocol receivers found while it was on.
    int dmrSyncs{0};
    int dmrVoiceBursts{0};
    std::string dmrText;        // "CC1 TS2 group call 3100001 -> 91", empty if none
    int ysfFichOk{0};
    int ysfVoiceFrames{0};
    std::string ysfText;        // "K0ABC -> ALL via ... DG-ID 0 (DN)", empty if none
};

struct Analysis {
    Kind kind{Kind::Unknown};
    int confidence{0};                   // percent
    std::string label;                   // one line for people
    std::vector<std::string> evidence;   // short lines, most telling first

    double startSeconds{0.0};
    double durationSeconds{0.0};
    double peakDb{0.0};
    double snrDb{0.0};                   // mean power over the floor while on
    bool ongoing{false};

    double bandwidthHz{0.0};             // 99 % occupied bandwidth
    double centreHz{0.0};                // signal centre relative to the slice
    double deviationRmsHz{0.0};          // FM deviation after re-centring
    double deviationPeakHz{0.0};         // 99th percentile |deviation|
    int fskLevels{0};                    // clusters in the deviation histogram: 2, 4, or 0
    double symbolRate{0.0};              // strongest symbol-rate line, 0 if none
    double ctcssHz{0.0};
    double toneHz{0.0};                  // single steady audio tone (FmTone)

    std::vector<std::vector<std::uint8_t>> packets;   // AX.25 frames without FCS

    int p25Syncs{0};                     // P25 frame syncs found
    int p25Nac{-1};                      // most common NAC, -1 if none
};

// P25 phase 1 frame syncs in an FM discriminator stream (Hz, at rateHz):
// how many, the most common NAC and a count per DUID (data unit type).
// Exposed for tests.
struct P25Scan {
    int syncs{0};
    int nac{-1};
    int nacHits{0};          // syncs carrying that NAC (random matches rarely agree)
    int duidCount[16]{};
};
P25Scan scanP25(const std::vector<float>& discriminatorHz, double rateHz);

struct Level {
    double powerDb{-200.0};     // channel power, dB full scale
    double floorDb{-200.0};
    bool signal{false};
    double signalSeconds{0.0};
};

Analysis analyse(const Burst& burst);

// AX.25 1200-baud AFSK (Bell 202) frames in an FM discriminator stream
// (Hz, at rateHz). Frames are returned without their FCS; only frames whose
// FCS checks are returned. Exposed for tests.
std::vector<std::vector<std::uint8_t>> decodeAfsk1200(const std::vector<float>& discriminatorHz,
                                                      double rateHz);

// "SRC>DEST,PATH*: info" for an AX.25 frame without FCS; non-printable info
// bytes become '.'. `aprs` (optional) says whether it is a UI frame with no
// layer 3 (PID F0), which is what APRS sends.
std::string describeAx25(const std::vector<std::uint8_t>& frame, bool* aprs = nullptr);

class Classifier {
public:
    struct Callbacks {
        std::function<void(Burst&&)> burst;
        std::function<void(const Level&)> level;   // about every 100 ms
    };

    Classifier(double inputRateHz, Callbacks callbacks);
    ~Classifier();
    Classifier(const Classifier&) = delete;
    Classifier& operator=(const Classifier&) = delete;

    // offsetHz: slice frequency minus the IQ centre frequency.
    void process(const std::complex<float>* iq, std::size_t count, double offsetHz);

    [[nodiscard]] double baseRateHz() const noexcept { return m_baseRate; }
    [[nodiscard]] double channelPowerDb() const noexcept;

private:
    struct Protocols;   // the DMR and Fusion receivers

    void onBaseband(std::complex<float> z);
    void onBlock(double power);
    void beginBurst();
    void emitBurst(bool ongoing);
    double floorPower() const;

    double m_inputRate;
    int m_decimation;
    double m_baseRate;
    Callbacks m_callbacks;

    double m_ncoPhase{0.0};
    std::vector<float> m_taps;
    std::vector<std::complex<float>> m_history;   // doubled ring
    std::size_t m_historyPos{0};
    int m_decimPhase{0};

    // 10 ms power blocks.
    int m_blockLength;
    int m_blockCount{0};
    double m_blockSum{0.0};
    double m_lastPower{1e-12};
    std::vector<double> m_blockHistory;   // last 10 s, ring
    std::size_t m_blockHistoryPos{0};
    std::size_t m_blocksSeen{0};
    double m_floor{0.0};                  // 0 = not known yet
    int m_levelTick{0};

    std::vector<std::complex<float>> m_preroll;   // ring, 250 ms
    std::size_t m_prerollPos{0};

    bool m_inBurst{false};
    int m_above{0};
    int m_below{0};
    std::vector<std::complex<float>> m_burst;
    std::int64_t m_burstBlocks{0};
    double m_burstPeak{0.0};
    bool m_earlySent{false};
    double m_burstStart{0.0};
    std::int64_t m_samplesSeen{0};   // baseband samples

    std::unique_ptr<Protocols> m_protocols;
};

} // namespace AetherSDR::sigid
