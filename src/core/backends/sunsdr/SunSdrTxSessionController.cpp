#include "SunSdrTxSessionController.h"

#include <cmath>
#include <exception>

namespace AetherSDR::sunsdr {
namespace {

class NullTxSessionRuntime final : public ISunSdrTxSessionRuntime {
public:
    bool prepareAndFlush() override { return true; }
    bool beginZeroIqReadiness() override { return true; }
    bool admitModulatedIq() override { return true; }
    bool stopDrainAndFlush() noexcept override { return true; }
};

ISunSdrTxSessionRuntime& nullRuntime()
{
    static NullTxSessionRuntime runtime;
    return runtime;
}

} // namespace

SunSdrTxSessionController::SunSdrTxSessionController(ISunSdrTxTransport& transport)
    : SunSdrTxSessionController(transport, nullRuntime())
{
}

SunSdrTxSessionController::SunSdrTxSessionController(
    ISunSdrTxTransport& transport, ISunSdrTxSessionRuntime& runtime)
    : m_transport(transport)
    , m_runtime(runtime)
{
}

SunSdrTxSessionController::~SunSdrTxSessionController()
{
    onShutdown();
}

TxSessionState SunSdrTxSessionController::state() const noexcept
{
    const std::scoped_lock lock(m_mutex);
    return m_state;
}

bool SunSdrTxSessionController::hasIntent(TxIntentSource source) const noexcept
{
    const std::scoped_lock lock(m_mutex);
    const std::size_t index = static_cast<std::size_t>(source);
    return index < m_intents.size() && m_intents[index];
}

std::string SunSdrTxSessionController::lastError() const
{
    const std::scoped_lock lock(m_mutex);
    return m_lastError;
}

bool SunSdrTxSessionController::requestSimulationIntent(
    TxIntentSource source, bool asserted, const TxSessionPlan& plan)
{
    const std::scoped_lock lock(m_mutex);
    return requestIntentLocked(source, asserted, plan, false);
}

bool SunSdrTxSessionController::requestHardwareCertificationIntent(
    TxIntentSource source, bool asserted, const TxSessionPlan& plan)
{
    const std::scoped_lock lock(m_mutex);
    return requestIntentLocked(source, asserted, plan, true);
}

bool SunSdrTxSessionController::updateSimulationDrive(std::uint8_t rawDrive)
{
    const std::scoped_lock lock(m_mutex);
    if (m_state != TxSessionState::Transmitting
        || m_transport.isNetworkCapable()) {
        m_lastError = "TX drive update requires an active offline session";
        return false;
    }
    m_state = TxSessionState::Preparing;
    if (!m_runtime.stopDrainAndFlush()
        || !m_runtime.prepareAndFlush()
        || !m_runtime.beginZeroIqReadiness()) {
        m_lastError = "TX content transition could not flush and re-arm";
        clearIntents();
        rollback(m_activePlan);
        return false;
    }
    if (!submit(encodeDrive(rawDrive), "in-session TX drive update")) {
        clearIntents();
        rollback(m_activePlan);
        return false;
    }
    if (!m_runtime.admitModulatedIq()) {
        m_lastError = "TX content transition could not admit modulation";
        clearIntents();
        rollback(m_activePlan);
        return false;
    }
    m_activePlan.rawDrive = rawDrive;
    m_state = TxSessionState::Transmitting;
    return true;
}

bool SunSdrTxSessionController::requestIntentLocked(
    TxIntentSource source, bool asserted, const TxSessionPlan& plan,
    bool allowNetwork)
{
    const std::size_t index = static_cast<std::size_t>(source);
    if (index >= m_intents.size()
        || (m_transport.isNetworkCapable() && !allowNetwork)
        || (!m_transport.isNetworkCapable() && allowNetwork)) {
        m_lastError = "TX simulation requires a valid source and offline transport";
        return false;
    }

    const bool wasAnyIntent = anyIntent();
    m_intents[index] = asserted;
    const bool isAnyIntent = anyIntent();
    if (!wasAnyIntent && isAnyIntent) {
        if (!start(plan)) {
            clearIntents();
            return false;
        }
    } else if (wasAnyIntent && !isAnyIntent) {
        return stopLocked();
    }
    return true;
}

bool SunSdrTxSessionController::start(const TxSessionPlan& plan)
{
    if (m_state != TxSessionState::Rx || !std::isfinite(plan.displayedCarrierHz)
        || plan.displayedCarrierHz <= 0.0) {
        m_lastError = "TX session plan failed validation";
        return false;
    }

    m_activePlan = plan;
    m_lastError.clear();
    m_state = TxSessionState::Preparing;

    if (!m_runtime.prepareAndFlush()) {
        m_lastError = "SunSDR TX DSP/stream preparation failed";
        rollback(plan);
        return false;
    }

    if (!plan.isVhf
        && !submit(encodeTxFrequency(plan.displayedCarrierHz), "TX carrier")) {
        rollback(plan);
        return false;
    }
    if (!plan.isVhf) {
        const std::array<TxCommandDatagram, 2> antenna =
            encodeHfTxAntenna(plan.txAntenna);
        if (!submit(antenna[0], "TX antenna preamble")
            || !submit(antenna[1], "TX antenna selector")) {
            rollback(plan);
            return false;
        }
    }
    if (!submit(encodeConfigBlock(false), "CONFIG_BLOCK TX state")
        || (!plan.isVhf && !submit(encodeDrive(plan.rawDrive), "TX drive"))) {
        rollback(plan);
        return false;
    }

    m_state = TxSessionState::Armed;
    if (!m_runtime.beginZeroIqReadiness()) {
        m_lastError = "SunSDR TX zero-IQ readiness failed";
        rollback(plan);
        return false;
    }
    if (!submit(encodeMox(true), "MOX assert")) {
        rollback(plan);
        return false;
    }
    m_moxAsserted = true;

    // On 2 m the VHF PA-path LO correction is applied only
    // after MOX. Sending the ordinary HF carrier before MOX produces a
    // carrier 1 kHz low and can disturb the already-selected VHF path.
    if (plan.isVhf
        && !submit(encodeTxFrequency(plan.displayedCarrierHz - 1'000.0),
                   "2 m post-MOX carrier shift")) {
        rollback(plan);
        return false;
    }

    if (plan.externalPaEnabled) {
        // Mark before submit: a locally failed send is ambiguous, so rollback
        // must still attempt PA-off rather than assume the radio saw nothing.
        m_paAsserted = true;
        if (!submit(encodeExternalPa(true), "external PA assert")) {
            rollback(plan);
            return false;
        }
    }

    if (!m_runtime.admitModulatedIq()) {
        m_lastError = "SunSDR TX modulation admission failed";
        rollback(plan);
        return false;
    }
    m_state = TxSessionState::Transmitting;
    return true;
}

bool SunSdrTxSessionController::submit(const TxCommandDatagram& datagram,
                                       const char* step)
{
    if (datagram.bytes.empty() || !m_transport.submit(datagram)) {
        m_lastError = std::string("SunSDR TX transaction failed at ") + step;
        return false;
    }
    return true;
}

bool SunSdrTxSessionController::stop() noexcept
{
    const std::scoped_lock lock(m_mutex);
    return stopLocked();
}

bool SunSdrTxSessionController::stopLocked() noexcept
{
    clearIntents();
    if (m_state == TxSessionState::Rx) {
        return true;
    }
    return rollback(m_activePlan);
}

bool SunSdrTxSessionController::rollback(const TxSessionPlan& plan) noexcept
{
    m_state = TxSessionState::Stopping;
    bool success = m_runtime.stopDrainAndFlush();
    try {
        if (m_paAsserted) {
            success = submit(encodeExternalPa(false), "external PA release") && success;
            m_paAsserted = false;
        }

        // Release is deliberately attempted even if assertion was not recorded:
        // a failed/ambiguous MOX write must converge toward unkeyed state.
        success = submit(encodeMox(false), "MOX release") && success;
        m_moxAsserted = false;
        if (plan.isVhf) {
            success = submit(encodeTxFrequency(plan.vhfCarrierRestoreHz > 0.0
                                                   ? plan.vhfCarrierRestoreHz
                                                   : plan.displayedCarrierHz),
                             "2 m carrier restore") && success;
        }
        success = submit(encodeConfigBlock(true, plan.rxConfigProfile),
                         "CONFIG_BLOCK RX state") && success;
        for (const TxCommandDatagram& command : plan.rxFrequencyRestore) {
            success = submit(command, "RX frequency restore") && success;
        }
        if (plan.restoreRxAntenna) {
            for (const TxCommandDatagram& command : plan.rxAntennaRestore) {
                success = submit(command, "RX antenna restore") && success;
            }
        }
    } catch (const std::exception& error) {
        m_lastError = std::string("SunSDR TX rollback exception: ") + error.what();
        success = false;
    } catch (...) {
        m_lastError = "SunSDR TX rollback unknown exception";
        success = false;
    }

    m_state = success ? TxSessionState::Rx : TxSessionState::Fault;
    return success;
}

bool SunSdrTxSessionController::anyIntent() const noexcept
{
    for (bool intent : m_intents) {
        if (intent) {
            return true;
        }
    }
    return false;
}

void SunSdrTxSessionController::clearIntents() noexcept
{
    m_intents.fill(false);
}

void SunSdrTxSessionController::onDisconnect() noexcept { stop(); }
void SunSdrTxSessionController::onTimeout() noexcept { stop(); }
void SunSdrTxSessionController::onAudioLoss() noexcept { stop(); }
void SunSdrTxSessionController::onUnderrun() noexcept { stop(); }
void SunSdrTxSessionController::onShutdown() noexcept { stop(); }

} // namespace AetherSDR::sunsdr
