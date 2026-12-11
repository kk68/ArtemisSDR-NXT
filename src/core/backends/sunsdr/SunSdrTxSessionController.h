#pragma once

#include "SunSdrTxProtocol.h"

#include <array>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace AetherSDR::sunsdr {

enum class TxSessionState {
    Rx,
    Preparing,
    Armed,
    Transmitting,
    Stopping,
    Fault,
};

enum class TxIntentSource : std::uint8_t {
    UiMox,
    Tune,
    Cat,
    Tci,
    HardwarePtt,
    DigitalAudio,
    Cw,
    Count,
};

struct TxSessionPlan {
    double displayedCarrierHz = 0.0;
    // 2 m carrier register value written after MOX release; 0 means
    // displayedCarrierHz (simplex). Differs under an FM repeater offset.
    double vhfCarrierRestoreHz = 0.0;
    bool isVhf = false;
    HfTxAntenna txAntenna = HfTxAntenna::A2;
    std::uint8_t rawDrive = 0;
    bool externalPaEnabled = false;
    bool restoreRxAntenna = true;
    ConfigProfile rxConfigProfile = ConfigProfile::Wide;
    std::vector<TxCommandDatagram> rxFrequencyRestore;
    std::array<TxCommandDatagram, 2> rxAntennaRestore;
};

class ISunSdrTxSessionRuntime {
public:
    virtual ~ISunSdrTxSessionRuntime() = default;
    virtual bool prepareAndFlush() = 0;
    virtual bool beginZeroIqReadiness() = 0;
    virtual bool admitModulatedIq() = 0;
    virtual bool stopDrainAndFlush() noexcept = 0;
};

class SunSdrTxSessionController final {
public:
    explicit SunSdrTxSessionController(ISunSdrTxTransport& transport);
    SunSdrTxSessionController(ISunSdrTxTransport& transport,
                              ISunSdrTxSessionRuntime& runtime);
    ~SunSdrTxSessionController();

    SunSdrTxSessionController(const SunSdrTxSessionController&) = delete;
    SunSdrTxSessionController& operator=(const SunSdrTxSessionController&) = delete;

    [[nodiscard]] TxSessionState state() const noexcept;
    [[nodiscard]] bool hasIntent(TxIntentSource source) const noexcept;
    [[nodiscard]] std::string lastError() const;

    // TX0-TX3 simulation entry point. It refuses a network-capable transport
    // and therefore cannot key physical hardware while the global inhibit is on.
    bool requestSimulationIntent(TxIntentSource source, bool asserted,
                                 const TxSessionPlan& plan);
    // TX4 operator-gated entry point. Callers must keep product capability
    // inhibited until the dummy-load certification matrix has passed.
    bool requestHardwareCertificationIntent(TxIntentSource source, bool asserted,
                                             const TxSessionPlan& plan);
    bool updateSimulationDrive(std::uint8_t rawDrive);
    bool stop() noexcept;
    void onDisconnect() noexcept;
    void onTimeout() noexcept;
    void onAudioLoss() noexcept;
    void onUnderrun() noexcept;
    void onShutdown() noexcept;

private:
    static constexpr std::size_t kIntentCount =
        static_cast<std::size_t>(TxIntentSource::Count);

    bool start(const TxSessionPlan& plan);
    bool submit(const TxCommandDatagram& datagram, const char* step);
    bool rollback(const TxSessionPlan& plan) noexcept;
    bool requestIntentLocked(TxIntentSource source, bool asserted,
                             const TxSessionPlan& plan, bool allowNetwork);
    bool stopLocked() noexcept;
    [[nodiscard]] bool anyIntent() const noexcept;
    void clearIntents() noexcept;

    ISunSdrTxTransport& m_transport;
    ISunSdrTxSessionRuntime& m_runtime;
    mutable std::mutex m_mutex;
    TxSessionState m_state = TxSessionState::Rx;
    std::array<bool, kIntentCount> m_intents{};
    TxSessionPlan m_activePlan;
    bool m_moxAsserted = false;
    bool m_paAsserted = false;
    std::string m_lastError;
};

} // namespace AetherSDR::sunsdr
