#pragma once

#include "SunSdrProtocol.h"
#include "core/backends/IRadioBackend.h"
#include "core/backends/LinkGapWindow.h"

#include <QHostAddress>
#include <QElapsedTimer>
#include <QObject>

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <mutex>
#include <span>
#include <thread>

class QUdpSocket;

namespace AetherSDR::sunsdr {

class SunSdrStream final : public QObject {
    Q_OBJECT
public:
    using FrameHandler = std::function<void(const IqDatagram&)>;
    using TelemetryHandler = std::function<void(std::span<const std::uint8_t>)>;

    explicit SunSdrStream(QObject* parent = nullptr);
    ~SunSdrStream() override;

    bool open(const QHostAddress& radio, FrameHandler handler,
              quint16 localPort = kStreamPort,
              quint16 sourcePort = kStreamPort,
              TelemetryHandler telemetryHandler = {});
    void startIdleTraffic();
    void stopIdleTraffic();
    bool sendTxDatagram(std::span<const std::uint8_t> datagram);
    void close();
    [[nodiscard]] quint16 localPort() const noexcept;
    [[nodiscard]] qintptr socketDescriptor() const noexcept;
    [[nodiscard]] quint32 radioIpv4() const noexcept;
    [[nodiscard]] quint16 radioStreamPort() const noexcept;
    [[nodiscard]] std::uint64_t acceptedPackets() const noexcept;
    [[nodiscard]] std::uint64_t rejectedPackets() const noexcept;
    [[nodiscard]] std::uint64_t missingPackets() const noexcept;
    // Per physical receiver (0 = RX1, 1 = RX2); the total above is their sum.
    [[nodiscard]] std::uint64_t missingPackets(int receiver) const noexcept;
    // IQ datagrams per physical receiver and 0x1F telemetry frames, so a rate
    // measurement is not polluted by the telemetry share of acceptedPackets().
    [[nodiscard]] std::uint64_t iqPackets(int receiver) const noexcept;
    [[nodiscard]] std::uint64_t telemetryPackets() const noexcept;
    // Largest single sequence gap seen since the previous call, then cleared.
    // Read on the stream thread (the frame handler runs there).
    [[nodiscard]] std::uint32_t takeLargestGap() noexcept;
    [[nodiscard]] std::uint64_t idlePacketsSent() const noexcept;
    // Kernel receive buffer actually granted at open (bytes), 0 if unknown.
    [[nodiscard]] int receiveBufferBytes() const noexcept;
    // Forget the last sequence numbers before the next datagram. Callable from
    // any thread; used when RX resumes after the hardware stream was handed
    // to TX, so the restart is not counted as loss.
    void requestSequenceResync() noexcept;

signals:
    // Once per second while datagrams arrive, from the stream thread: session
    // byte/packet/loss totals plus the closed delivery-gap window. `reported`
    // and `alive` are left for the backend, which owns the connection state.
    void linkCountersUpdated(const AetherSDR::IRadioBackend::LinkStats& counters);

private slots:
    void onReadyRead();

private:
    void runIdlePacer(std::stop_token stop, qintptr descriptor) noexcept;
    // Ends the pacer thread (socket close / destruction only).
    void haltIdleThread();
    void publishLinkCountersIfDue();

    QUdpSocket* m_socket = nullptr;
    // RX-idle stream: sent from its own steadily scheduled thread, never from
    // this object's thread, which blocks inside WDSP for every audio block.
    std::jthread m_idleThread;
    // Keying only pauses the pacer: joining a thread waits for its exit,
    // and Windows holds every thread exit while any DLL is still loading
    // (a VST plugin at start-up), which froze the GUI on MOX. Held across
    // each send, so after stopIdleTraffic() returns no idle datagram follows.
    std::mutex m_idleSendMutex;
    bool m_idlePaused = false;
    QHostAddress m_radio;
    quint16 m_sourcePort = kStreamPort;
    FrameHandler m_handler;
    TelemetryHandler m_telemetryHandler;
    std::array<std::optional<std::uint16_t>, 2> m_lastSequence{};
    // Time since each receiver's previous IQ datagram. A receiver silent for
    // longer than kStreamPauseResyncMs restarted (the radio hands its stream
    // to TX while keyed), so its next datagram resyncs instead of counting
    // the sequence jump as loss. A real outage still shows as arrival gap,
    // jitter and a dead heartbeat.
    static constexpr qint64 kStreamPauseResyncMs = 250;
    std::array<QElapsedTimer, 2> m_lastIqClock{};
    std::array<std::uint64_t, 2> m_missingPerReceiver{};
    std::array<std::uint64_t, 2> m_iqPerReceiver{};
    std::uint64_t m_telemetry = 0;
    std::atomic<bool> m_resyncRequested{false};
    std::uint32_t m_largestGap = 0;
    int m_receiveBufferBytes = 0;
    std::uint64_t m_accepted = 0;
    std::uint64_t m_rejected = 0;
    std::uint64_t m_missing = 0;
    std::atomic<std::uint64_t> m_idleSent{0};
    std::atomic<std::uint64_t> m_idleLate{0};
    // Link diagnostics (stream thread only, except the TX byte counter, which
    // sendTxDatagram() and the idle pacer thread both add to).
    std::uint64_t m_rxBytes = 0;
    std::array<std::uint64_t, 2> m_iqBytesPerReceiver{};
    std::uint64_t m_telemetryBytes = 0;
    std::atomic<std::uint64_t> m_txBytes{0};
    AetherSDR::LinkGapWindow m_gapWindow;
};

} // namespace AetherSDR::sunsdr
