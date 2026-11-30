// =================================================================
// src/core/backends/anan/AnanTxSessionController.cpp  (AetherSunSDR)
// =================================================================
// See AnanTxSessionController.h.
// =================================================================

#include "AnanTxSessionController.h"

#include <cmath>
#include <exception>

namespace AetherSDR::anan {
namespace {

class NullTxSessionRuntime final : public IAnanTxSessionRuntime {
public:
    bool prepareAndFlush() override { return true; }
    bool beginZeroIqReadiness() override { return true; }
    bool admitModulatedIq() override { return true; }
    void muteToZeroIq() noexcept override {}
    bool stopDrainAndFlush() noexcept override { return true; }
};

IAnanTxSessionRuntime& nullRuntime()
{
    static NullTxSessionRuntime runtime;
    return runtime;
}

TxStep txFrequencyStep(double hz)
{
    TxStep step;
    step.kind = TxStep::Kind::TxFrequency;
    step.hz = hz;
    return step;
}

TxStep driveStep(std::uint8_t drive)
{
    TxStep step;
    step.kind = TxStep::Kind::Drive;
    step.drive = drive;
    return step;
}

TxStep paStep(bool on)
{
    TxStep step;
    step.kind = TxStep::Kind::PaEnable;
    step.on = on;
    return step;
}

TxStep pttStep(bool on)
{
    TxStep step;
    step.kind = TxStep::Kind::Ptt;
    step.on = on;
    return step;
}

} // namespace

AnanTxSessionController::AnanTxSessionController(IAnanTxTransport& transport)
    : AnanTxSessionController(transport, nullRuntime())
{
}

AnanTxSessionController::AnanTxSessionController(IAnanTxTransport& transport,
                                                 IAnanTxSessionRuntime& runtime)
    : m_transport(transport)
    , m_runtime(runtime)
{
}

AnanTxSessionController::~AnanTxSessionController()
{
    onShutdown();
}

TxSessionState AnanTxSessionController::state() const noexcept
{
    const std::scoped_lock lock(m_mutex);
    return m_state;
}

bool AnanTxSessionController::hasIntent(TxIntentSource source) const noexcept
{
    const std::scoped_lock lock(m_mutex);
    const std::size_t index = static_cast<std::size_t>(source);
    return index < m_intents.size() && m_intents[index];
}

bool AnanTxSessionController::tuneActive() const noexcept
{
    const std::scoped_lock lock(m_mutex);
    return m_state != TxSessionState::Rx && m_activePlan.tune;
}

std::string AnanTxSessionController::lastError() const
{
    const std::scoped_lock lock(m_mutex);
    return m_lastError;
}

bool AnanTxSessionController::requestSimulationIntent(
    TxIntentSource source, bool asserted, const TxSessionPlan& plan)
{
    const std::scoped_lock lock(m_mutex);
    return requestIntentLocked(source, asserted, plan, false);
}

bool AnanTxSessionController::requestHardwareCertificationIntent(
    TxIntentSource source, bool asserted, const TxSessionPlan& plan)
{
    const std::scoped_lock lock(m_mutex);
    return requestIntentLocked(source, asserted, plan, true);
}

bool AnanTxSessionController::updateDrive(std::uint8_t rawDrive)
{
    const std::scoped_lock lock(m_mutex);
    if (m_state != TxSessionState::Transmitting) {
        m_lastError = "TX drive update requires an active session";
        return false;
    }
    if (!submit(driveStep(rawDrive), "in-session drive update")) {
        clearIntents();
        rollback(m_activePlan);
        return false;
    }
    m_activePlan.rawDrive = rawDrive;
    return true;
}

bool AnanTxSessionController::requestIntentLocked(
    TxIntentSource source, bool asserted, const TxSessionPlan& plan,
    bool allowNetwork)
{
    const std::size_t index = static_cast<std::size_t>(source);
    if (index >= m_intents.size()
        || (m_transport.isNetworkCapable() && !allowNetwork)
        || (!m_transport.isNetworkCapable() && allowNetwork)) {
        m_lastError = "ANAN TX intent requires a valid source and a matching transport";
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

bool AnanTxSessionController::start(const TxSessionPlan& plan)
{
    if (m_state != TxSessionState::Rx || !std::isfinite(plan.carrierHz)
        || plan.carrierHz <= 0.0) {
        m_lastError = "ANAN TX session plan failed validation";
        return false;
    }

    m_activePlan = plan;
    m_lastError.clear();
    m_state = TxSessionState::Preparing;

    if (!m_runtime.prepareAndFlush()) {
        m_lastError = "ANAN TX DSP/stream preparation failed";
        rollback(plan);
        return false;
    }
    // Carrier and drive before PA enable, PA enable before PTT: the T/R
    // relay only follows PTT when PA_enable is set (Orion.v:2139), so the
    // radio must never see PTT with the PA still disabled or the drive
    // byte still at the previous session's value.
    if (!submit(txFrequencyStep(plan.carrierHz), "DUC frequency")
        || !submit(driveStep(plan.rawDrive), "drive")) {
        rollback(plan);
        return false;
    }
    if (plan.paEnabled) {
        // Mark before submit: a locally failed send is ambiguous, so rollback
        // must still send PA-off rather than assume the radio saw nothing.
        m_paAsserted = true;
        if (!submit(paStep(true), "PA enable")) {
            rollback(plan);
            return false;
        }
    }

    m_state = TxSessionState::Armed;
    // Silence flows on 1029 before the key goes down, so the DUC FIFO holds
    // a cushion when the first modulated packet arrives.
    if (!m_runtime.beginZeroIqReadiness()) {
        m_lastError = "ANAN TX zero-IQ readiness failed";
        rollback(plan);
        return false;
    }
    m_pttAsserted = true;
    if (!submit(pttStep(true), "PTT assert")) {
        rollback(plan);
        return false;
    }
    if (!m_runtime.admitModulatedIq()) {
        m_lastError = "ANAN TX modulation admission failed";
        rollback(plan);
        return false;
    }
    m_state = TxSessionState::Transmitting;
    return true;
}

bool AnanTxSessionController::submit(const TxStep& step, const char* what)
{
    if (!m_transport.submit(step)) {
        m_lastError = std::string("ANAN TX transaction failed at ") + what;
        return false;
    }
    return true;
}

bool AnanTxSessionController::stop() noexcept
{
    const std::scoped_lock lock(m_mutex);
    return stopLocked();
}

bool AnanTxSessionController::stopLocked() noexcept
{
    clearIntents();
    if (m_state == TxSessionState::Rx) {
        return true;
    }
    return rollback(m_activePlan);
}

bool AnanTxSessionController::rollback(const TxSessionPlan& plan) noexcept
{
    (void)plan;
    m_state = TxSessionState::Stopping;
    bool success = true;
    try {
        // Modulation off first so the last packets under the key are silence,
        // then the key, then the PA, then the stream. Release is attempted
        // even when the assertion was never recorded: an ambiguous PTT write
        // must converge on unkeyed.
        m_runtime.muteToZeroIq();
        success = submit(pttStep(false), "PTT release") && success;
        m_pttAsserted = false;
        if (m_paAsserted) {
            success = submit(paStep(false), "PA release") && success;
            m_paAsserted = false;
        }
        success = m_runtime.stopDrainAndFlush() && success;
    } catch (const std::exception& error) {
        m_lastError = std::string("ANAN TX rollback exception: ") + error.what();
        success = false;
    } catch (...) {
        m_lastError = "ANAN TX rollback unknown exception";
        success = false;
    }
    m_state = success ? TxSessionState::Rx : TxSessionState::Fault;
    return success;
}

bool AnanTxSessionController::anyIntent() const noexcept
{
    for (const bool intent : m_intents) {
        if (intent) {
            return true;
        }
    }
    return false;
}

void AnanTxSessionController::clearIntents() noexcept
{
    m_intents.fill(false);
}

void AnanTxSessionController::onDisconnect() noexcept { stop(); }
void AnanTxSessionController::onTimeout() noexcept { stop(); }
void AnanTxSessionController::onAudioLoss() noexcept { stop(); }
void AnanTxSessionController::onUnderrun() noexcept { stop(); }
void AnanTxSessionController::onShutdown() noexcept { stop(); }

} // namespace AetherSDR::anan
