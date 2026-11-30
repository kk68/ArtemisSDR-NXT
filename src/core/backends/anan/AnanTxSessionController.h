// =================================================================
// src/core/backends/anan/AnanTxSessionController.h  (AetherSunSDR)
// =================================================================
//
// The one keying path for the ANAN. Every transmit intent (UI MOX, TUNE,
// CAT, TCI, hardware PTT, digital audio, CW) is an input to this
// controller and nothing else asserts the radio's PTT. It is the SunSDR
// controller's shape (sunsdr::SunSdrTxSessionController) rewritten for the
// Protocol 2 control plane, where a transmit session is:
//
//   prepare the DSP and the DUC stream (zeros)      runtime.prepareAndFlush
//   DUC frequency, drive byte, PA enable            transport steps
//   start the DUC stream with silence               runtime.beginZeroIqReadiness
//   PTT on (high-priority [4] bit 1)                transport step
//   admit modulation or the tune carrier            runtime.admitModulatedIq
//   ...
//   silence the stream, PTT off, PA off, stop       rollback
//
// Rollback runs on every failure and on every stop, always attempts PTT
// off even when the assertion was never recorded, and ends in Rx or Fault.
//
// The transport reports whether it is network-capable. Simulation intents
// refuse a network transport; hardware-certification intents refuse an
// offline one. That is what keeps a test from keying a radio and a radio
// from being keyed by a code path that was only ever exercised offline.
//
// Modification history (AetherSunSDR):
//   2026-09-14 — Written by Kosta Kanchev (KK68) with AI-assisted
//                transformation via Anthropic Claude Code. Phase A4/T1.
// =================================================================

#pragma once

#include <array>
#include <cstdint>
#include <mutex>
#include <string>

namespace AetherSDR::anan {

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
    double carrierHz = 0.0;     // DUC frequency
    std::uint8_t rawDrive = 0;  // high-priority [345]
    bool paEnabled = true;      // general [58] bit 0 for the session
    bool tune = false;          // carrier instead of modulation
};

// One control-plane action. The backend maps each onto AnanClient.
struct TxStep {
    enum class Kind : std::uint8_t { TxFrequency, Drive, PaEnable, Ptt };
    Kind kind = Kind::Ptt;
    double hz = 0.0;       // TxFrequency
    std::uint8_t drive = 0; // Drive
    bool on = false;       // PaEnable, Ptt
};

class IAnanTxTransport {
public:
    virtual ~IAnanTxTransport() = default;
    [[nodiscard]] virtual bool isNetworkCapable() const noexcept = 0;
    virtual bool submit(const TxStep& step) = 0;
};

class IAnanTxSessionRuntime {
public:
    virtual ~IAnanTxSessionRuntime() = default;
    virtual bool prepareAndFlush() = 0;
    virtual bool beginZeroIqReadiness() = 0;
    virtual bool admitModulatedIq() = 0;
    virtual void muteToZeroIq() noexcept = 0;
    virtual bool stopDrainAndFlush() noexcept = 0;
};

class AnanTxSessionController final {
public:
    explicit AnanTxSessionController(IAnanTxTransport& transport);
    AnanTxSessionController(IAnanTxTransport& transport, IAnanTxSessionRuntime& runtime);
    ~AnanTxSessionController();

    AnanTxSessionController(const AnanTxSessionController&) = delete;
    AnanTxSessionController& operator=(const AnanTxSessionController&) = delete;

    [[nodiscard]] TxSessionState state() const noexcept;
    [[nodiscard]] bool hasIntent(TxIntentSource source) const noexcept;
    [[nodiscard]] bool tuneActive() const noexcept;
    [[nodiscard]] std::string lastError() const;

    // Offline entry point: refuses a network-capable transport.
    bool requestSimulationIntent(TxIntentSource source, bool asserted,
                                 const TxSessionPlan& plan);
    // Operator-gated live entry point: refuses an offline transport.
    bool requestHardwareCertificationIntent(TxIntentSource source, bool asserted,
                                             const TxSessionPlan& plan);
    // Drive is one high-priority byte; changing it mid-session needs no
    // re-arm. Refused outside Transmitting.
    bool updateDrive(std::uint8_t rawDrive);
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
    bool submit(const TxStep& step, const char* what);
    bool rollback(const TxSessionPlan& plan) noexcept;
    bool requestIntentLocked(TxIntentSource source, bool asserted,
                             const TxSessionPlan& plan, bool allowNetwork);
    bool stopLocked() noexcept;
    [[nodiscard]] bool anyIntent() const noexcept;
    void clearIntents() noexcept;

    IAnanTxTransport& m_transport;
    IAnanTxSessionRuntime& m_runtime;
    mutable std::mutex m_mutex;
    TxSessionState m_state = TxSessionState::Rx;
    std::array<bool, kIntentCount> m_intents{};
    TxSessionPlan m_activePlan;
    bool m_pttAsserted = false;
    bool m_paAsserted = false;
    std::string m_lastError;
};

} // namespace AetherSDR::anan
