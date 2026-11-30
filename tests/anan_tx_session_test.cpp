// anan_tx_session_test — the serialized transmit session controller with a
// recording (offline) transport: step order, intents, rollback on failure,
// stop from every fault hook, the network/offline gate, live drive update.

#include "core/backends/anan/AnanTxSessionController.h"

#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

using namespace AetherSDR::anan;

namespace {

int g_failed = 0;

void check(bool condition, const char* message)
{
    std::cout << (condition ? "[ OK ] " : "[FAIL] ") << message << '\n';
    if (!condition) ++g_failed;
}

std::string describe(const TxStep& s)
{
    switch (s.kind) {
    case TxStep::Kind::TxFrequency: return "freq:" + std::to_string(static_cast<long long>(s.hz));
    case TxStep::Kind::Drive: return "drive:" + std::to_string(s.drive);
    case TxStep::Kind::PaEnable: return s.on ? "pa:on" : "pa:off";
    case TxStep::Kind::Ptt: return s.on ? "ptt:on" : "ptt:off";
    }
    return "?";
}

class RecordingTransport final : public IAnanTxTransport {
public:
    bool network = false;
    int failAtStep = -1;   // index in `steps` at which submit() returns false
    std::vector<std::string> steps;
    bool isNetworkCapable() const noexcept override { return network; }
    bool submit(const TxStep& step) override
    {
        steps.push_back(describe(step));
        return failAtStep < 0 || static_cast<int>(steps.size()) - 1 != failAtStep;
    }
};

class RecordingRuntime final : public IAnanTxSessionRuntime {
public:
    std::vector<std::string> log;
    bool failPrepare = false;
    bool failAdmit = false;
    bool prepareAndFlush() override { log.push_back("prepare"); return !failPrepare; }
    bool beginZeroIqReadiness() override { log.push_back("zero"); return true; }
    bool admitModulatedIq() override { log.push_back("admit"); return !failAdmit; }
    void muteToZeroIq() noexcept override { log.push_back("mute"); }
    bool stopDrainAndFlush() noexcept override { log.push_back("stop"); return true; }
};

TxSessionPlan plan(double hz = 7'074'000.0, std::uint8_t drive = 25, bool tune = false)
{
    TxSessionPlan p;
    p.carrierHz = hz;
    p.rawDrive = drive;
    p.paEnabled = true;
    p.tune = tune;
    return p;
}

} // namespace

int main()
{
    // ---- happy path: order of steps and runtime hooks ----
    {
        RecordingTransport transport;
        RecordingRuntime runtime;
        AnanTxSessionController controller(transport, runtime);
        check(controller.state() == TxSessionState::Rx, "starts in Rx");
        check(controller.requestSimulationIntent(TxIntentSource::UiMox, true, plan()),
              "MOX intent starts a session on an offline transport");
        check(controller.state() == TxSessionState::Transmitting, "state is Transmitting");
        check(controller.hasIntent(TxIntentSource::UiMox) && !controller.tuneActive(), "intent recorded, not a tune");
        const std::vector<std::string> expectedSteps{"freq:7074000", "drive:25", "pa:on", "ptt:on"};
        check(transport.steps == expectedSteps, "control plane: frequency, drive, PA enable, then PTT");
        const std::vector<std::string> expectedRuntime{"prepare", "zero", "admit"};
        check(runtime.log == expectedRuntime, "runtime: prepare, silence, then admit, with PTT between");
        // Second intent joins the session without re-keying.
        check(controller.requestSimulationIntent(TxIntentSource::Cat, true, plan())
              && transport.steps.size() == 4, "a second intent does not re-run the transaction");
        // Releasing one intent keeps the session up while another holds it.
        check(controller.requestSimulationIntent(TxIntentSource::UiMox, false, plan())
              && controller.state() == TxSessionState::Transmitting, "session persists while CAT still holds it");
        transport.steps.clear();
        runtime.log.clear();
        check(controller.requestSimulationIntent(TxIntentSource::Cat, false, plan())
              && controller.state() == TxSessionState::Rx, "last intent released: back to Rx");
        const std::vector<std::string> expectedStop{"ptt:off", "pa:off"};
        check(transport.steps == expectedStop, "rollback: PTT off then PA off");
        const std::vector<std::string> expectedStopRuntime{"mute", "stop"};
        check(runtime.log == expectedStopRuntime, "rollback: silence before the key lifts, stream stops after");
    }

    // ---- tune plan ----
    {
        RecordingTransport transport;
        RecordingRuntime runtime;
        AnanTxSessionController controller(transport, runtime);
        check(controller.requestSimulationIntent(TxIntentSource::Tune, true, plan(14'200'000.0, 12, true))
              && controller.tuneActive(), "tune intent is a session with the tune flag");
        check(transport.steps[1] == "drive:12", "tune uses the tune drive byte");
        check(controller.updateDrive(40) && transport.steps.back() == "drive:40", "live drive update while transmitting");
        check(controller.stop() && controller.state() == TxSessionState::Rx && !controller.tuneActive(), "stop() ends it");
        check(!controller.updateDrive(10), "drive update refused in Rx");
    }

    // ---- failures roll back ----
    {
        RecordingTransport transport;
        transport.failAtStep = 3;   // PTT assert fails
        RecordingRuntime runtime;
        AnanTxSessionController controller(transport, runtime);
        check(!controller.requestSimulationIntent(TxIntentSource::UiMox, true, plan()), "a failed PTT step fails the request");
        check(controller.state() == TxSessionState::Rx, "and rolls back to Rx");
        check(!controller.hasIntent(TxIntentSource::UiMox), "intent cleared after failure");
        bool sawPttOff = false, sawPaOff = false;
        for (const auto& s : transport.steps) { sawPttOff = sawPttOff || s == "ptt:off"; sawPaOff = sawPaOff || s == "pa:off"; }
        check(sawPttOff && sawPaOff, "rollback still sends PTT off and PA off after an ambiguous PTT write");
        check(!controller.lastError().empty(), "error recorded");
    }
    {
        RecordingTransport transport;
        RecordingRuntime runtime;
        runtime.failPrepare = true;
        AnanTxSessionController controller(transport, runtime);
        check(!controller.requestSimulationIntent(TxIntentSource::UiMox, true, plan())
              && controller.state() == TxSessionState::Rx
              && transport.steps.size() == 1 && transport.steps[0] == "ptt:off",
              "a DSP preparation failure keys nothing: only the defensive PTT release reaches the transport");
    }
    {
        RecordingTransport transport;
        RecordingRuntime runtime;
        runtime.failAdmit = true;
        AnanTxSessionController controller(transport, runtime);
        check(!controller.requestSimulationIntent(TxIntentSource::UiMox, true, plan())
              && controller.state() == TxSessionState::Rx && transport.steps.back() == "pa:off"
              && transport.steps[transport.steps.size() - 2] == "ptt:off",
              "a modulation admission failure unkeys");
    }
    {
        RecordingTransport transport;
        RecordingRuntime runtime;
        AnanTxSessionController controller(transport, runtime);
        check(!controller.requestSimulationIntent(TxIntentSource::UiMox, true, plan(0.0)),
              "a plan without a carrier is refused");
        check(transport.steps.empty() && controller.state() == TxSessionState::Rx, "and nothing was sent");
    }

    // ---- fault hooks stop the session ----
    for (int hook = 0; hook < 5; ++hook) {
        RecordingTransport transport;
        RecordingRuntime runtime;
        AnanTxSessionController controller(transport, runtime);
        (void)controller.requestSimulationIntent(TxIntentSource::UiMox, true, plan());
        switch (hook) {
        case 0: controller.onDisconnect(); break;
        case 1: controller.onTimeout(); break;
        case 2: controller.onAudioLoss(); break;
        case 3: controller.onUnderrun(); break;
        default: controller.onShutdown(); break;
        }
        check(controller.state() == TxSessionState::Rx && transport.steps.back() == "pa:off",
              "fault hook unkeys and releases the PA");
    }

    // ---- the network/offline gate ----
    {
        RecordingTransport offline;
        AnanTxSessionController controller(offline);
        check(!controller.requestHardwareCertificationIntent(TxIntentSource::UiMox, true, plan()),
              "hardware intent refused on an offline transport");
        check(offline.steps.empty(), "nothing sent");
        RecordingTransport network;
        network.network = true;
        AnanTxSessionController live(network);
        check(!live.requestSimulationIntent(TxIntentSource::UiMox, true, plan()),
              "simulation intent refused on a network-capable transport");
        check(network.steps.empty(), "nothing sent to the network");
        check(live.requestHardwareCertificationIntent(TxIntentSource::UiMox, true, plan())
              && live.state() == TxSessionState::Transmitting, "hardware intent keys through a network transport");
        check(live.stop(), "and stops");
    }

    std::cout << (g_failed == 0 ? "anan_tx_session_test: all checks passed" : "anan_tx_session_test: FAILED") << '\n';
    return g_failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
