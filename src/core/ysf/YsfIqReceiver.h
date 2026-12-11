// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Host-side Yaesu System Fusion (C4FM) receiver for radios whose DSP runs on
// the PC (SunSDR). IQ in, calls out: source and destination callsigns,
// repeater uplink/downlink, DG-ID and mode, from header and terminator frames
// and, for calls joined late, the per-frame data channel. In V/D mode 2 (DN)
// the 49-bit AMBE+2 voice parameters are handed to the caller, five per frame.
//
// Shares the 4800-baud front end with DMR. A frame (100 ms) starts with a
// 20-symbol sync; the receiver locks only once a FICH after a sync decodes
// with a good CRC, then expects a sync every 480 symbols.
//
// No codec here. Not thread-safe: one thread calls process(); callbacks run
// on that thread.

#include "core/fsk4/Fsk4FrontEnd.h"
#include "core/ysf/YsfFec.h"

#include <complex>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <string>

namespace AetherSDR::ysf {

struct CallInfo {
    std::string source;        // talker's callsign
    std::string destination;   // "ALL" for most group calls
    std::string downlink;      // repeater the signal came from
    std::string uplink;        // repeater the talker keyed
    int dataType{DtVdMode2};   // DataType: DN, VW, data, V/D mode 1
    int callMode{CmGroup1};
    int dgid{0};
    bool repeater{false};      // MR says it came through a repeater
};

struct CallEvent {
    enum class Kind { Start, Update, End };
    Kind kind{Kind::Start};
    CallInfo info;
    int frames{0};             // 100 ms communication frames heard
    bool terminated{false};    // End: a terminator frame was received
    bool fromHeader{false};    // Start: the call's header was heard
};

struct ChannelStatus {
    bool locked{false};
    bool inverted{false};
    int dgid{-1};
};

struct RxStats {
    std::uint64_t syncs{0};
    std::uint64_t frames{0};
    std::uint64_t fichOk{0};
    std::uint64_t fichBad{0};
    std::uint64_t headers{0};
    std::uint64_t terminators{0};
    std::uint64_t voiceFrames{0};   // DN voice channels (20 ms each)
    std::uint64_t dataChannels{0};
    std::uint64_t calls{0};
    std::uint64_t locks{0};
};

class IqReceiver {
public:
    struct Callbacks {
        std::function<void(const CallEvent&)> call;
        std::function<void(const std::uint8_t* ambe49)> voice;   // 7 bytes, 49 bits
        std::function<void(const ChannelStatus&)> status;
    };

    IqReceiver(double inputRateHz, Callbacks callbacks);
    IqReceiver(const IqReceiver&) = delete;
    IqReceiver& operator=(const IqReceiver&) = delete;

    // offsetHz: slice frequency minus the IQ centre frequency.
    void process(const std::complex<float>* iq, std::size_t count, double offsetHz);
    void reset();

    [[nodiscard]] const RxStats& stats() const noexcept { return m_stats; }
    [[nodiscard]] const ChannelStatus& status() const noexcept { return m_status; }
    [[nodiscard]] double channelPowerDb() const noexcept { return m_fe.channelPowerDb(); }

private:
    struct SyncFit {
        double quality{1e9};   // residual rms / level spread: lower is better
        double center{0.0};    // Hz
        double unit{0.0};      // Hz per symbol step (+3 is center + 3 * unit)
        std::int64_t at{0};    // sample of the last sync symbol
    };
    struct Call {
        bool active{false};
        CallInfo info;
        int frames{0};
        int missed{0};
    };

    void onSample();
    bool fitSync(std::int64_t at, int polarity, SyncFit& fit) const;
    bool bestSyncAt(std::int64_t from, std::int64_t to, int polarity, double maxQuality,
                    SyncFit& best) const;
    void search();
    bool readFrame(std::int64_t syncEnd, const SyncFit& levels, int polarity,
                   std::uint8_t frame[kFrameBytes], Fich& fich) const;
    void processFrame(std::int64_t predicted);
    void handleFrame(const std::uint8_t* frame, const Fich& fich);
    void startCall(bool fromHeader);
    void endCall(bool terminated);
    void emitCall(CallEvent::Kind kind, bool terminated = false, bool fromHeader = false);
    void setStatus(bool locked, int dgid);
    void unlock();
    [[nodiscard]] std::int64_t frameEnd(std::int64_t syncEnd) const;

    fsk4::FrontEnd m_fe;
    double m_sps;
    Callbacks m_callbacks;

    // Acquisition: syncs waiting for their FICH to arrive.
    struct Pending {
        SyncFit fit;
        int polarity{1};
    };
    std::deque<Pending> m_pending;
    bool m_haveCandidate{false};
    Pending m_candidate;

    // Tracking.
    bool m_locked{false};
    double m_nextSync{0.0};
    SyncFit m_levels;
    int m_polarity{1};
    int m_badFrames{0};

    Call m_call;
    ChannelStatus m_status;
    RxStats m_stats;
};

} // namespace AetherSDR::ysf
