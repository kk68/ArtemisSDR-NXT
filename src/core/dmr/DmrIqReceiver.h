// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Host-side DMR (Tier II) receiver for radios whose DSP runs on the PC
// (SunSDR). IQ in, calls out: which time slot, colour code, talkgroup or
// target ID, and the talker's radio ID, from voice LC headers, terminators and
// (for calls joined late) the embedded LC carried in voice bursts B-E.
//
// Mix to the slice, low-pass and decimate to 48 kS/s, FM discriminator,
// root-raised-cosine matched filter, then 4FSK symbols timed from the 48-bit
// sync words. A repeater sends a burst every 30 ms, alternating slots, so once
// a sync is found every following burst position is known.
//
// No AMBE+2 codec here: voice frames are handed to the caller.
// Not thread-safe: one thread calls process(); callbacks run on that thread.

#include "core/dmr/DmrFec.h"
#include "core/fsk4/Fsk4FrontEnd.h"

#include <complex>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace AetherSDR::dmr {

struct CallEvent {
    enum class Kind { Start, Update, End };
    Kind kind{Kind::Start};
    int slot{0};               // 0 = TS1, 1 = TS2
    int colorCode{-1};
    bool hasLc{false};
    LinkControl lc;
    int voiceBursts{0};        // 60 ms of speech each
    bool terminated{false};    // End: a terminator was received (not a timeout)
    bool encrypted{false};     // a privacy (PI) header was seen
};

struct ChannelStatus {
    bool locked{false};
    bool repeater{false};      // base-station syncs (a repeater's output)
    int colorCode{-1};
    bool inverted{false};
};

struct RxStats {
    std::uint64_t syncs{0};
    std::uint64_t bursts{0};
    std::uint64_t dataBursts{0};
    std::uint64_t voiceBursts{0};
    std::uint64_t headers{0};
    std::uint64_t terminators{0};
    std::uint64_t embeddedLc{0};
    std::uint64_t idle{0};
    std::uint64_t calls{0};
    std::uint64_t locks{0};
};

class IqReceiver {
public:
    struct Callbacks {
        std::function<void(const CallEvent&)> call;
        std::function<void(int slot, const std::uint8_t* ambe9)> voice;   // 3 per burst
        std::function<void(const ChannelStatus&)> status;
    };

    IqReceiver(double inputRateHz, Callbacks callbacks);
    ~IqReceiver();
    IqReceiver(const IqReceiver&) = delete;
    IqReceiver& operator=(const IqReceiver&) = delete;

    // offsetHz: slice frequency minus the IQ centre frequency.
    void process(const std::complex<float>* iq, std::size_t count, double offsetHz);
    void reset();

    [[nodiscard]] const RxStats& stats() const noexcept { return m_stats; }
    [[nodiscard]] const ChannelStatus& status() const noexcept { return m_status; }
    [[nodiscard]] double demodRateHz() const noexcept { return m_fe.demodRateHz(); }
    [[nodiscard]] double channelPowerDb() const noexcept { return m_fe.channelPowerDb(); }

private:
    struct SyncFit {
        SyncKind kind{SyncKind::BsData};
        double quality{1e9};   // residual rms / level spread: lower is better
        double high{0.0};      // +3 level
        double low{0.0};       // -3 level
        std::int64_t at{0};    // sample of the last sync symbol
    };
    struct Slot {
        bool active{false};
        bool hasLc{false};
        bool encrypted{false};
        LinkControl lc;
        int colorCode{-1};
        int voiceIndex{-1};          // 0 = burst A (sync) .. 5 = F
        int voiceBursts{0};
        std::int64_t lastActivity{0};
        int embState{0};
        std::uint8_t emb[128]{};
        // A voice sync alone doesn't open a call: noise matches one now and
        // then. The call opens once the next voice bursts carry a valid EMB
        // with one colour code; their frames wait here until then.
        bool pending{false};
        int pendingCc{-1};
        int pendingEmbs{0};
        std::int64_t pendingAt{0};
        std::uint8_t pendingFrames[18][9]{};
        int pendingFrameCount{0};
    };

    void onSample();
    bool fitSync(std::int64_t at, SyncKind kind, SyncFit& fit) const;
    bool bestSyncAt(std::int64_t from, std::int64_t to, double maxQuality, SyncFit& best) const;
    void search();
    void lockOn(const SyncFit& fit);
    void unlock();
    void processBurst(std::int64_t syncEnd);
    void handleBurst(int slot, const std::uint8_t* bits, bool haveSync, SyncKind kind,
                     double syncQuality, std::int64_t at);
    void noteColorCode(int cc);
    void startCall(Slot& s, int slot, std::int64_t at);
    void endCall(Slot& s, int slot, bool terminated);
    void emitCall(const Slot& s, int slot, CallEvent::Kind kind, bool terminated = false);
    void setStatus(bool locked, bool repeater, int colorCode);
    float sampleAt(std::int64_t index) const;
    std::int64_t symbolSample(std::int64_t syncEnd, int symbol) const;

    fsk4::FrontEnd m_fe;       // mixer, channel filter, discriminator, RRC, ring
    double m_sps;              // samples per symbol at the demod rate
    Callbacks m_callbacks;

    // Acquisition.
    bool m_haveCandidate{false};
    SyncFit m_candidate;

    // Tracking.
    bool m_locked{false};
    double m_nextSync{0.0};          // sample of the next burst's last sync symbol
    double m_high{0.0};
    double m_low{0.0};
    int m_burstsWithoutSync{0};
    int m_slotPhase{0};              // slot of burst number 0
    std::int64_t m_burstNumber{0};
    int m_slotVotes{0};
    int m_polarity{1};
    int m_polarityVotes{0};
    bool m_polarityKnown{false};     // a data burst has decoded the right way up
    bool m_repeater{false};
    int m_ccCandidate{-1};           // colour code read, not yet confirmed
    int m_ccCandidateCount{0};
    Slot m_slots[2];

    ChannelStatus m_status;
    RxStats m_stats;
};

} // namespace AetherSDR::dmr
