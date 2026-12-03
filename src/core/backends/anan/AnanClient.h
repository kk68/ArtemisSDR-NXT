// =================================================================
// src/core/backends/anan/AnanClient.h  (AetherSunSDR)
// =================================================================
//
// The openHPSDR Protocol 2 UDP client for the Orion MkII family: one
// socket, source-port demux, per-port sequence counters, the Thetis
// bring-up and stop sequences, the general-packet keepalive that feeds
// the radio's 2 s watchdog, and the keyed-only high-priority heartbeat.
// Owns no DSP: decoded DDC samples are handed to a synchronous handler
// on the socket's thread, exactly as sunsdr::SunSdrStream hands frames
// to SunSdrBackend.
//
// Ported from NereusSDR (https://github.com/boydsoftprez/NereusSDR,
// GPL-3.0) src/core/P2RadioConnection.{h,cpp}, itself a port of Thetis
// (GPL-2.0-or-later / LGPL-2.0-or-later ChannelMaster):
//   ChannelMaster/network.c:362-376 (SendStart / SendStop),
//   :509-637 (ReadUDPFrame demux), :1417-1440 (KeepAliveLoop),
//   ChannelMaster/netInterface.c:83, :163-203 (socket setup),
//   Console/console.cs:6827-7234, 15464-15510 (Alex selection on tune)
// and NereusSDR's own bench findings, cited inline. The verbatim
// upstream licence headers reproduced in AnanProtocol.h apply here.
//
// Modification history (AetherSunSDR):
//   2026-09-11 — Ported by Kosta Kanchev (KK68) with AI-assisted
//                transformation via Anthropic Claude Code. Reduced to
//                the Orion MkII, receive-first (no DUC stream yet),
//                socket/timers/state only; DSP, models and TX safety
//                live above this class.
// Modification history (NereusSDR):
//   2026-04-27 — 3M-1a: 100 ms high-priority heartbeat, TX I/Q port fix.
//   2026-05-22 — Thetis-faithful stop: one high-priority frame with run=0.
//   2026-07-27 — heartbeat gated on MOX (Thetis never polls on RX),
//                quiesce before the stop frame, MOX-off grace window.
// =================================================================

#pragma once

#include "AnanProtocol.h"
#include "core/backends/IRadioBackend.h"
#include "core/backends/LinkGapWindow.h"

#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QObject>

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <vector>

class QTimer;
class QUdpSocket;

namespace AetherSDR::anan {

class AnanClient final : public QObject {
    Q_OBJECT
public:
    struct Endpoint {
        QHostAddress address;
        quint16 generalPort{kDiscoveryPort};   // 1024 on real hardware
        int portBase{kPortBase};               // 1025 on real hardware
    };

    struct LinkStats {
        std::uint64_t iqPackets{0};
        std::uint64_t statusPackets{0};
        std::uint64_t micPackets{0};
        std::uint32_t iqSequenceErrors{0};
        // Frames those gaps skipped (a gap of three frames is one error and
        // three missing), the packet-loss figure the diagnostics report.
        std::uint64_t iqPacketsMissing{0};
        std::uint64_t statusPacketsMissing{0};
        std::uint64_t micPacketsMissing{0};
        // Per-DDC and per-channel breakdown for the diagnostics.
        std::array<std::uint64_t, kMaxDdc> ddcPackets{};
        std::array<std::uint64_t, kMaxDdc> ddcBytes{};
        std::array<std::uint64_t, kMaxDdc> ddcMissing{};
        std::uint64_t statusBytes{0};
        std::uint64_t micBytes{0};
        std::uint32_t statusSequenceErrors{0};
        std::uint64_t bytesReceived{0};
        qint64 lastIqMs{-1};
        // Times the stream fell silent and a General was sent at once to
        // reclaim it (see onStreamWatchTick).
        std::uint64_t streamReclaims{0};
    };

    // Called on the socket's thread for every decoded DDC packet.
    using IqHandler = std::function<void(int ddc, const float* iq, int pairs)>;
    // PureSignal feedback pair from DDC0's synced packets, socket thread:
    // exciter reference (DDC1) and PA feedback (DDC0), I/Q interleaved.
    using PsPairHandler = std::function<void(const float* reference, const float* feedback, int pairs)>;

    explicit AnanClient(QObject* parent = nullptr);
    ~AnanClient() override;

    // Bind the local socket. `localPort` 0 = ephemeral; the default asks
    // for 1025 and falls back to ephemeral (Zeus/NereusSDR do the same so
    // two clients on one host coexist).
    bool open(quint16 localPort = kPortBase);
    void close();
    [[nodiscard]] bool isOpen() const noexcept;
    [[nodiscard]] quint16 localPort() const noexcept;

    // Thetis SendStart (network.c:362-369): run=1, then General, Rx-specific,
    // Tx-specific, High-priority; then the 500 ms general keepalive and the
    // connect watchdog. The caller supplies the whole initial state.
    bool start(const Endpoint& radio, const CommandState& initial);
    // Thetis SendStop (network.c:372-376): one high-priority frame with
    // run=0 after a short quiesce, then silence.
    void stop();
    [[nodiscard]] bool isRunning() const noexcept { return m_running; }

    // The DUC IQ stream is paced by a dedicated thread that must not touch
    // the QUdpSocket object. This is the raw descriptor plus the radio's
    // 1029 endpoint; send() is a plain sendto(), which the OS allows from
    // any thread concurrently with the socket's owner. Fetch on the client's
    // thread (the descriptor is read from the socket), use anywhere.
    struct NativeDucSender {
        qintptr descriptor{-1};
        quint32 ipv4{0};      // host byte order
        quint16 port{0};      // host byte order (portBase + 4 = 1029)
        // The client's TX byte counter; the DUC pacer thread adds to it.
        std::atomic<std::uint64_t>* sentBytes{nullptr};
        [[nodiscard]] bool valid() const noexcept { return descriptor >= 0 && port != 0; }
        bool send(const std::uint8_t* data, std::size_t size) const noexcept;
    };
    [[nodiscard]] NativeDucSender nativeDucSender() const;

    [[nodiscard]] const CommandState& state() const noexcept { return m_state; }
    [[nodiscard]] LinkStats linkStats() const noexcept { return m_stats; }
    void setIqHandler(IqHandler handler) { m_iqHandler = std::move(handler); }
    void setPureSignalPairHandler(PsPairHandler handler) { m_psHandler = std::move(handler); }
    // While active DDC0's packets are split into the feedback pair and the
    // keyed frequency override / feedback attenuation go out (composers).
    void setPureSignalActive(bool on);
    // Diversity: DDC0 (ADC0) and DDC1 (ADC1) tuned to the receive frequency,
    // DDC1 synced into DDC0's packets; the handler gets (ADC0, ADC1) pairs.
    // The DDC assignment itself is the backend's (setDdcAssignment).
    void setDiversityActive(bool on);
    void setDiversityPairHandler(PsPairHandler handler) { m_divHandler = std::move(handler); }
    void setPureSignalFeedbackAtt(int dB);

    // ── Control (each sends the packets Thetis sends for that change) ────
    // Tune a DDC. Selects the MkII band-pass preselector for ADC0's chain
    // when `ddc` is the primary receiver, and the receive low-pass while not
    // keyed (console.cs:6827-6837, 15487-15498).
    void setDdcFrequency(int ddc, std::uint64_t hz);
    void setSecondReceiverActive(bool on);
    // Thetis' FreqCorrectionFactor: every DDC and DUC phase word is scaled by
    // it (hzToPhaseWord), so a crystal error entered once corrects receive and
    // transmit alike. Re-sent at once while running.
    void setFrequencyCorrection(double factor);
    // Tune the DUC and select the transmit low-pass (console.cs:15464-15468).
    void setTxFrequency(std::uint64_t hz);
    // Load a DDC assignment (enable mask, rates, ADC routing, sync) and send
    // the Rx-specific packet.
    void setDdcAssignment(const DdcAssignment& assignment);
    void setStepAttenuator(int adc, int dB);
    void setPreamp(bool on);
    // ANT1..3 for RX and TX, rxOnly 0 none / 1 EXT2 / 2 EXT1 / 3 XVTR, and
    // the RX-out (bypass / master-in) relay. Relays are never changed while
    // keyed: the request is held and applied on unkey.
    void setAntennas(int rxAntenna, int txAntenna, int rxOnlyAntenna, bool rxOut);
    void setDrive(int level);
    void setPaEnabled(bool on);
    // Key or unkey. Starts the 100 ms high-priority heartbeat while keyed
    // and for a grace period after unkey so a lost MOX-off frame is repeated.
    void setPtt(bool on);
    // Escape hatch for the rarer DUC-specific / CW fields: mutate the state,
    // then resend the named packets.
    enum Packet : unsigned { General = 1, HighPriority = 2, RxSpecific = 4, TxSpecific = 8 };
    void update(const std::function<void(CommandState&)>& mutate, unsigned packets);

signals:
    void firstIqReceived();
    void connectTimedOut();            // no DDC frame within the connect window
    void statusReceived(const AetherSDR::anan::HighPriorityStatus& status);
    void micReceived(const std::array<float, kMicSamplesPerPacket>& samples);
    void sequenceErrorsChanged(std::uint32_t iqErrors);
    // Once per second while datagrams arrive, from the client thread: session
    // byte/packet/loss totals plus the closed delivery-gap window. `reported`
    // and `alive` are left for the backend, which owns the connection state.
    void linkCountersUpdated(const AetherSDR::IRadioBackend::LinkStats& counters);

private slots:
    void onReadyRead();
    void onKeepAliveTick();
    void onHeartbeatTick();
    void onStreamWatchTick();
    void onConnectTimeout();

private:
    void sendGeneral();
    void sendHighPriority();
    void sendRxSpecific();
    void sendTxSpecific();
    void sendTo(const std::uint8_t* data, std::size_t size, int radioPort);
    void handleIq(std::span<const std::uint8_t> packet, int ddc);
    void handleStatus(std::span<const std::uint8_t> packet);
    void handleMic(std::span<const std::uint8_t> packet);
    void applyPendingAntennas();
    bool withinPttOffGrace() const;

    QUdpSocket* m_socket = nullptr;
    QTimer* m_keepAlive = nullptr;      // General every 500 ms while running
    QTimer* m_heartbeat = nullptr;      // High-priority every 100 ms while keyed
    QTimer* m_connectWatchdog = nullptr;
    QTimer* m_streamWatch = nullptr;    // reclaims a stream that falls silent
    qint64 m_lastReclaimMs = -1;
    QElapsedTimer m_reclaimLogClock;
    Endpoint m_radio;
    CommandState m_state;
    bool m_running = false;
    bool m_sawIq = false;
    std::uint32_t m_seqGeneral = 0;
    std::uint32_t m_seqHighPriority = 0;
    std::uint32_t m_seqRx = 0;
    std::uint32_t m_seqTx = 0;
    bool m_secondReceiverActive{false};
    std::array<std::uint32_t, kMaxDdc> m_lastIqSeq{};
    // Sequence-gap accounting for every DDC frame, the PureSignal and
    // diversity pair included; the radio keeps counting on a disabled DDC,
    // so a stream that is (re)configured starts a fresh count.
    void trackIqSequence(int ddc);
    void resetIqSequence(int ddc) { m_lastIqSeq[static_cast<std::size_t>(ddc)] = 0; }
    std::uint32_t m_lastStatusSeq = 0;
    std::uint32_t m_lastMicSeq = 0;
    LinkStats m_stats;
    void publishLinkCountersIfDue();
    AetherSDR::LinkGapWindow m_gapWindow;
    mutable std::atomic<std::uint64_t> m_txBytes{0};   // handed to the DUC sender
    QElapsedTimer m_clock;
    QElapsedTimer m_seqErrorLogClock;
    QDeadlineTimer m_pttOffGrace;
    IqHandler m_iqHandler;
    DdcIqPacket m_iqScratch;
    PsPairHandler m_psHandler;
    bool m_psActive = false;
    std::vector<float> m_psSplit;
    PsPairHandler m_divHandler;
    bool m_divActive = false;
    struct PendingAntennas { bool pending = false; int rx = 1, tx = 1, rxOnly = 0; bool rxOut = false; };
    PendingAntennas m_pendingAntennas;

    static constexpr int kKeepAliveMs = 500;      // network.c:1428
    static constexpr int kHeartbeatMs = 100;      // NereusSDR 3M-1a
    static constexpr int kConnectTimeoutMs = 2000;
    static constexpr int kPttOffGraceMs = 1000;   // NereusSDR PR #306
    static constexpr int kStopQuiesceMs = 20;
    static constexpr int kStopDrainMs = 20;
    // Protocol 2 streams to whichever host last sent a command. A LAN scanner
    // probing port 1024 (WiFiman, KK68 2026-12-03) diverts the stream until
    // our next General, up to kKeepAliveMs later. DDC frames arrive every
    // 0.6-5 ms, so 25 ms of silence means the stream is gone: reclaim it then,
    // and retry at most every 100 ms while it stays gone.
    static constexpr int kStreamWatchMs = 10;
    static constexpr int kStreamSilenceMs = 25;
    static constexpr int kReclaimRetryMs = 100;
    static constexpr int kReclaimWindowMs = 1000;
};

} // namespace AetherSDR::anan
