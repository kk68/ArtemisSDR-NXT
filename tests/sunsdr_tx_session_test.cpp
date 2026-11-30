#include "core/backends/sunsdr/SunSdrTxSessionController.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <vector>

using namespace AetherSDR::sunsdr;

namespace {

void check(bool condition, const char* message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

Command opcode(const TxCommandDatagram& datagram)
{
    return datagram.command;
}

std::uint64_t get64(const std::vector<std::uint8_t>& bytes, std::size_t offset)
{
    std::uint64_t value = 0;
    for (int byte = 0; byte < 8; ++byte) {
        value |= static_cast<std::uint64_t>(bytes.at(offset + byte)) << (8 * byte);
    }
    return value;
}

class RecordingTransport final : public ISunSdrTxTransport {
public:
    [[nodiscard]] bool isNetworkCapable() const noexcept override
    {
        return networkCapable;
    }

    bool submit(const TxCommandDatagram& datagram) override
    {
        transactions.push_back(datagram);
        const std::size_t current = submitCount++;
        return current != failAt;
    }

    bool networkCapable = false;
    std::size_t failAt = std::numeric_limits<std::size_t>::max();
    std::size_t submitCount = 0;
    std::vector<TxCommandDatagram> transactions;
};

class RecordingRuntime final : public ISunSdrTxSessionRuntime {
public:
    bool prepareAndFlush() override
    {
        events.push_back(0);
        return failAt != 0;
    }

    bool beginZeroIqReadiness() override
    {
        events.push_back(1);
        return failAt != 1;
    }

    bool admitModulatedIq() override
    {
        events.push_back(2);
        return failAt != 2;
    }

    bool stopDrainAndFlush() noexcept override
    {
        events.push_back(3);
        return failAt != 3;
    }

    int failAt = -1;
    std::vector<int> events;
};

TxCommandDatagram restoreCommand(Command command, std::uint32_t value)
{
    const std::array<std::uint8_t, 4> payload{
        static_cast<std::uint8_t>(value),
        static_cast<std::uint8_t>(value >> 8),
        static_cast<std::uint8_t>(value >> 16),
        static_cast<std::uint8_t>(value >> 24),
    };
    return {command, encodeCommand(command, 0, payload)};
}

TxSessionPlan plan(bool paEnabled = true)
{
    TxSessionPlan result;
    result.displayedCarrierHz = 7'225'000.0;
    result.txAntenna = HfTxAntenna::A3;
    result.rawDrive = 1;
    result.externalPaEnabled = paEnabled;
    result.rxFrequencyRestore = {
        restoreCommand(Command::PrimaryFrequency, 1),
        restoreCommand(Command::CompanionFrequency, 2),
        restoreCommand(Command::CompanionFrequency, 3),
    };
    result.rxAntennaRestore = {
        restoreCommand(Command::AntennaPreamble, 0),
        restoreCommand(Command::RxAntenna, 3),
    };
    return result;
}

std::vector<Command> opcodes(const RecordingTransport& transport)
{
    std::vector<Command> result;
    for (const TxCommandDatagram& datagram : transport.transactions) {
        result.push_back(opcode(datagram));
    }
    return result;
}

void checkSuccessfulOrder()
{
    RecordingTransport transport;
    RecordingRuntime runtime;
    SunSdrTxSessionController controller(transport, runtime);
    check(controller.requestSimulationIntent(TxIntentSource::UiMox, true, plan()),
          "UI MOX starts simulated session");
    check(controller.state() == TxSessionState::Transmitting,
          "successful entry reaches Transmitting");
    check(runtime.events == std::vector<int>({0, 1, 2}),
          "runtime prepares, starts zero IQ, then admits modulation");

    const std::vector<Command> expectedEntry{
        Command::PrimaryFrequency,
        Command::AntennaPreamble,
        Command::RxAntenna,
        Command::ConfigBlock,
        Command::TxDrive,
        Command::Mox,
        Command::ExternalPa,
    };
    check(opcodes(transport) == expectedEntry, "exact TX entry order");

    check(controller.requestSimulationIntent(TxIntentSource::UiMox, false, plan()),
          "UI MOX release stops simulated session");
    check(controller.state() == TxSessionState::Rx, "successful stop restores Rx");
    check(runtime.events == std::vector<int>({0, 1, 2, 3}),
          "stop drains and flushes runtime before command restoration");
    const std::vector<Command> expectedAll{
        Command::PrimaryFrequency, Command::AntennaPreamble, Command::RxAntenna,
        Command::ConfigBlock, Command::TxDrive, Command::Mox, Command::ExternalPa,
        Command::ExternalPa, Command::Mox, Command::ConfigBlock,
        Command::PrimaryFrequency, Command::CompanionFrequency,
        Command::CompanionFrequency, Command::AntennaPreamble, Command::RxAntenna,
    };
    check(opcodes(transport) == expectedAll, "exact TX stop and RX restore order");
    const std::size_t count = transport.transactions.size();
    check(controller.stop(), "repeated stop succeeds");
    check(transport.transactions.size() == count, "repeated stop emits nothing");
}

void checkDisplayedCarrierIsolation()
{
    RecordingTransport transport;
    SunSdrTxSessionController controller(transport);
    TxSessionPlan splitPlan = plan(false);
    splitPlan.displayedCarrierHz = 14'205'000.0;
    splitPlan.rxFrequencyRestore = {
        encodeTxFrequency(14'107'500.0),
        encodeTxFrequency(14'200'000.0),
    };
    check(controller.requestSimulationIntent(TxIntentSource::DigitalAudio,
                                              true, splitPlan),
          "split/RIT/XIT carrier plan enters TX");
    check(get64(transport.transactions.front().bytes, 18) == 142'050'000ULL,
          "TX entry uses displayed split carrier without the RX 92.5 kHz offset");
    check(controller.requestSimulationIntent(TxIntentSource::DigitalAudio,
                                              false, splitPlan),
          "split carrier session restores distinct RX frequency bundle");
    const std::size_t count = transport.transactions.size();
    check(get64(transport.transactions[count - 4].bytes, 18) == 141'075'000ULL
              && get64(transport.transactions[count - 3].bytes, 18)
                     == 142'000'000ULL,
          "RX offset/CPAN restore values remain independent of TX carrier");
}

void checkRuntimeFailureEdges()
{
    for (int failure = 0; failure < 3; ++failure) {
        RecordingTransport transport;
        RecordingRuntime runtime;
        runtime.failAt = failure;
        SunSdrTxSessionController controller(transport, runtime);
        check(!controller.requestSimulationIntent(TxIntentSource::UiMox, true, plan(false)),
              "runtime entry failure is reported");
        check(controller.state() == TxSessionState::Rx,
              "runtime entry failure rolls back to Rx");
        const std::vector<Command> actual = opcodes(transport);
        check(std::find(actual.begin(), actual.end(), Command::Mox) != actual.end(),
              "runtime failure rollback attempts MOX release");
        check(runtime.events.back() == 3,
              "runtime failure rollback drains and flushes");
    }
}

void checkPaHazard()
{
    RecordingTransport transport;
    SunSdrTxSessionController controller(transport);
    check(controller.requestSimulationIntent(TxIntentSource::Tune, true, plan(false)),
          "TUNE starts without external PA");
    check(controller.requestSimulationIntent(TxIntentSource::Tune, false, plan(false)),
          "TUNE stops without external PA");
    check(std::none_of(transport.transactions.begin(), transport.transactions.end(),
                       [](const TxCommandDatagram& command) {
                           return command.command == Command::ExternalPa;
                       }),
          "PA command is entirely absent when external PA is disabled");
}

void checkCompetingIntentOwnership()
{
    RecordingTransport transport;
    SunSdrTxSessionController controller(transport);
    const TxSessionPlan sessionPlan = plan(false);
    check(controller.requestSimulationIntent(TxIntentSource::Cat, true, sessionPlan),
          "CAT intent starts session");
    const std::size_t entryCount = transport.transactions.size();
    check(controller.requestSimulationIntent(TxIntentSource::HardwarePtt, true, sessionPlan),
          "hardware PTT joins session");
    check(transport.transactions.size() == entryCount, "second intent does not re-enter TX");
    check(controller.requestSimulationIntent(TxIntentSource::Cat, false, sessionPlan),
          "CAT release retains hardware-owned session");
    check(controller.state() == TxSessionState::Transmitting,
          "remaining intent keeps transmitter active");
    check(transport.transactions.size() == entryCount, "partial release emits no stop");
    check(controller.requestSimulationIntent(TxIntentSource::HardwarePtt, false, sessionPlan),
          "final source release stops session");
    check(controller.state() == TxSessionState::Rx, "final release restores Rx");
}

void checkTuneMoxTransitions()
{
    RecordingTransport transport;
    RecordingRuntime runtime;
    SunSdrTxSessionController controller(transport, runtime);
    const TxSessionPlan sessionPlan = plan(false);
    check(controller.requestSimulationIntent(TxIntentSource::Tune, true, sessionPlan),
          "TUNE starts the shared session");
    const std::size_t entryCount = transport.transactions.size();
    check(controller.requestSimulationIntent(TxIntentSource::UiMox, true, sessionPlan),
          "MOX joins an active TUNE session");
    check(controller.requestSimulationIntent(TxIntentSource::Tune, false, sessionPlan),
          "TUNE releases without dropping MOX");
    check(controller.updateSimulationDrive(11),
          "controller restores voice drive during TUNE to MOX handoff");
    check(runtime.events.size() >= 7
              && std::equal(runtime.events.end() - 4, runtime.events.end(),
                            std::array<int, 4>{3, 0, 1, 2}.begin()),
          "TUNE handoff drains, flushes, re-arms zero IQ, then admits content");
    check(controller.state() == TxSessionState::Transmitting
              && transport.transactions.size() == entryCount + 1,
          "TUNE to MOX handoff does not re-enter or unkey");
    check(controller.requestSimulationIntent(TxIntentSource::UiMox, false, sessionPlan),
          "MOX release ends the handed-off session");

    const std::size_t stoppedCount = transport.transactions.size();
    check(controller.requestSimulationIntent(TxIntentSource::UiMox, true, sessionPlan),
          "MOX starts the reverse handoff");
    check(controller.requestSimulationIntent(TxIntentSource::Tune, true, sessionPlan),
          "TUNE joins active MOX");
    check(controller.updateSimulationDrive(7),
          "controller applies tune drive during MOX to TUNE handoff");
    check(runtime.events.size() >= 4
              && std::equal(runtime.events.end() - 4, runtime.events.end(),
                            std::array<int, 4>{3, 0, 1, 2}.begin()),
          "reverse handoff flushes all DSP and packet history");
    check(controller.requestSimulationIntent(TxIntentSource::UiMox, false, sessionPlan),
          "MOX releases without dropping TUNE");
    check(controller.state() == TxSessionState::Transmitting
              && transport.transactions.size() == stoppedCount + entryCount + 1,
          "MOX to TUNE handoff does not re-enter or unkey");
    check(controller.requestSimulationIntent(TxIntentSource::Tune, false, sessionPlan),
          "TUNE release ends reverse handoff");
}

void checkRollbackAtEveryEntryStep()
{
    constexpr std::size_t entrySteps = 7;
    for (std::size_t failure = 0; failure < entrySteps; ++failure) {
        RecordingTransport transport;
        transport.failAt = failure;
        SunSdrTxSessionController controller(transport);
        check(!controller.requestSimulationIntent(TxIntentSource::Tci, true, plan()),
              "injected entry failure is reported");
        check(controller.state() == TxSessionState::Rx,
              "one-shot entry failure rolls back to Rx");
        check(!controller.hasIntent(TxIntentSource::Tci),
              "failed source intent is cleared");
        const std::vector<Command> actual = opcodes(transport);
        check(std::find(actual.begin(), actual.end(), Command::Mox) != actual.end(),
              "rollback always attempts a MOX command");
        check(actual.back() == Command::RxAntenna,
              "rollback finishes with RX antenna restoration");
        if (failure == 6) {
            check(std::count(actual.begin(), actual.end(), Command::ExternalPa) == 2,
                  "ambiguous PA assertion is followed by PA release");
        }
    }
}

void checkSafetyAndFailureHooks()
{
    RecordingTransport networkTransport;
    networkTransport.networkCapable = true;
    SunSdrTxSessionController refused(networkTransport);
    check(!refused.requestSimulationIntent(TxIntentSource::UiMox, true, plan()),
          "simulation rejects network-capable transport");
    check(networkTransport.transactions.empty(), "rejected network transport sees no bytes");

    RecordingRuntime certificationRuntime;
    SunSdrTxSessionController certification(networkTransport,
                                             certificationRuntime);
    check(certification.requestHardwareCertificationIntent(
              TxIntentSource::Tune, true, plan(false)),
          "TX4 certification accepts network-capable transport explicitly");
    check(certification.state() == TxSessionState::Transmitting,
          "TX4 certification reaches transmitting state");
    check(certification.requestHardwareCertificationIntent(
              TxIntentSource::Tune, false, plan(false)),
          "TX4 certification restores RX");

    RecordingTransport offlineTransport;
    SunSdrTxSessionController wrongBoundary(offlineTransport);
    check(!wrongBoundary.requestHardwareCertificationIntent(
              TxIntentSource::Tune, true, plan(false)),
          "hardware certification rejects offline transport boundary");

    using Hook = void (SunSdrTxSessionController::*)() noexcept;
    const std::array<Hook, 5> hooks{
        &SunSdrTxSessionController::onDisconnect,
        &SunSdrTxSessionController::onTimeout,
        &SunSdrTxSessionController::onAudioLoss,
        &SunSdrTxSessionController::onUnderrun,
        &SunSdrTxSessionController::onShutdown,
    };
    for (Hook hook : hooks) {
        RecordingTransport transport;
        SunSdrTxSessionController controller(transport);
        check(controller.requestSimulationIntent(TxIntentSource::UiMox, true, plan(false)),
              "failure-hook setup enters TX");
        (controller.*hook)();
        check(controller.state() == TxSessionState::Rx, "failure hook restores Rx");
        check(opcodes(transport).at(6) == Command::Mox,
              "failure hook sends MOX release first on stop");
    }
}

} // namespace

int main()
{
    checkSuccessfulOrder();
    checkDisplayedCarrierIsolation();
    checkRuntimeFailureEdges();
    checkPaHazard();
    checkCompetingIntentOwnership();
    checkTuneMoxTransitions();
    checkRollbackAtEveryEntryStep();
    checkSafetyAndFailureHooks();
    std::cout << "SunSDR TX session tests passed\n";
    return 0;
}
