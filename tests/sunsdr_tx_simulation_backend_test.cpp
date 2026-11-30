#include "core/backends/sunsdr/SunSdrTxSimulationBackend.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QJsonObject>
#include <QTimer>
#include <QVariantMap>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <vector>

using namespace AetherSDR;
using namespace AetherSDR::sunsdr;

namespace {

void check(bool condition, const char* message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

void checkEntryPrefix(const std::vector<Command>& commands)
{
    const std::vector<Command> expected{
        Command::PrimaryFrequency,
        Command::AntennaPreamble,
        Command::RxAntenna,
        Command::ConfigBlock,
        Command::TxDrive,
        Command::Mox,
    };
    check(commands.size() >= expected.size(), "simulation records complete entry");
    check(std::equal(expected.begin(), expected.end(), commands.begin()),
          "simulation uses the proven controller entry order");
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    SunSdrTxSimulationBackend simulation;
    const RadioCapabilities caps = simulation.capabilities();
    check(caps.family == QLatin1String("sunsdr-tx-sim"),
          "TX simulation has a separate backend identity");
    check(caps.canTransmit && caps.hostModulates && caps.takesTxAudioOverSeam,
          "offline simulation exercises normal host-TX integration");

    simulation.connectRadio({});
    check(simulation.isConnected(), "simulation connects without an endpoint");
    std::vector<bool> authoritativeMox;
    std::vector<bool> aggregateKeying;
    QObject::connect(&simulation, &IRadioBackend::transmitChanged,
                     [&authoritativeMox](const TransmitDelta& delta) {
        if (delta.mox.has_value()) {
            authoritativeMox.push_back(*delta.mox);
        }
    });
    QObject::connect(&simulation, &IRadioBackend::keyingStateChanged,
                     [&aggregateKeying](bool keyed) {
        aggregateKeying.push_back(keyed);
    });
    simulation.setKeying(true, BackendKeyingSource::UiMox);
    check(simulation.txState() == TxSessionState::Transmitting,
          "UI MOX reaches simulated controller");
    checkEntryPrefix(simulation.recordedCommands());

    const std::size_t entryCount = simulation.recordedCommandCount();
    simulation.setKeying(true, BackendKeyingSource::Cat);
    simulation.setKeying(false, BackendKeyingSource::UiMox);
    check(simulation.txState() == TxSessionState::Transmitting,
          "CAT ownership survives UI MOX release");
    check(simulation.recordedCommandCount() == entryCount,
          "joining and partial release do not duplicate commands");
    check(!authoritativeMox.empty() && authoritativeMox.back(),
          "partial release reports aggregate keyed state, not caller intent");
    check(!aggregateKeying.empty() && aggregateKeying.back(),
          "partial release keeps aggregate RF-keyed state true");
    simulation.setKeying(false, BackendKeyingSource::Cat);
    check(simulation.txState() == TxSessionState::Rx,
          "last source release restores RX");
    check(!aggregateKeying.empty() && !aggregateKeying.back(),
          "last source release publishes aggregate RF-unkeyed state");

    simulation.setTune(true, 1);
    check(simulation.txState() == TxSessionState::Transmitting
              && !authoritativeMox.back() && aggregateKeying.back(),
          "TUNE reports its button false for MOX while aggregate RF remains keyed");
    simulation.setTune(false, 1);
    check(simulation.txState() == TxSessionState::Rx
              && !aggregateKeying.back(),
          "TUNE release publishes aggregate RF-unkeyed state");

    simulation.setSliceMode(0, QStringLiteral("CWU"));
    simulation.setCwKeying(true, true, 0);
    check(simulation.txState() == TxSessionState::Transmitting
              && aggregateKeying.back(),
          "CW break-in enters the same serialized controller");
    simulation.setCwKeying(false, true, 0);
    QEventLoop cwReleaseLoop;
    QTimer::singleShot(20, &cwReleaseLoop, &QEventLoop::quit);
    cwReleaseLoop.exec();
    check(simulation.txState() == TxSessionState::Rx
              && !aggregateKeying.back(),
          "CW shaped release and hang return the controller to RX");
    simulation.setSliceMode(0, QStringLiteral("USB"));

    int txMeterUpdates = 0;
    int monitorFrames = 0;
    QObject::connect(&simulation, &IRadioBackend::meterUpdate,
                     [&txMeterUpdates](const QString& id, double) {
        if (id == QLatin1String("TX:MIC")
            || id == QLatin1String("TX:IQPEAK")) {
            ++txMeterUpdates;
        }
    });
    QObject::connect(&simulation, &IRadioBackend::audioFrameReady,
                     [&monitorFrames](const QByteArray& pcm) {
        if (!pcm.isEmpty()) {
            ++monitorFrames;
        }
    });
    simulation.setTxMonitor(true, 25);
    simulation.setKeying(true, BackendKeyingSource::UiMox);
    QByteArray micAudio(static_cast<qsizetype>(
        SunSdrTxDsp::kInputSamples * 2 * sizeof(std::int16_t)), '\0');
    char* micBytes = micAudio.data();
    for (qsizetype offset = 0; offset < micAudio.size(); offset += 4) {
        micBytes[offset] = static_cast<char>(0x00);
        micBytes[offset + 1] = static_cast<char>(0x20);
        micBytes[offset + 2] = static_cast<char>(0x00);
        micBytes[offset + 3] = static_cast<char>(0x20);
    }
    simulation.submitTxAudio(micAudio, SunSdrTxDsp::kInputRateHz, false);
    check(txMeterUpdates >= 2, "microphone processing publishes MIC and IQ meters");
    check(monitorFrames == 1, "enabled TX monitor publishes scaled host audio");
    simulation.setKeying(false, BackendKeyingSource::UiMox);

    simulation.setTxPower(37);
    simulation.setTune(false, 9);
    simulation.setTxFilter(200, 2800);
    simulation.setMicGain(63);
    simulation.setKeying(true, BackendKeyingSource::UiMox);
    const std::vector<TxCommandDatagram> driveCommands =
        simulation.recordedDatagrams();
    const auto driveCommand = std::find_if(
        driveCommands.rbegin(), driveCommands.rend(),
        [](const TxCommandDatagram& datagram) {
            return datagram.command == Command::TxDrive;
        });
    check(driveCommand != driveCommands.rend()
              && driveCommand->bytes.size() >= 22
              && driveCommand->bytes[18] == 94,
          "37 percent drive maps linearly onto raw byte 94");
    simulation.setKeying(false, BackendKeyingSource::UiMox);
    simulation.invokeExtension(
        QStringLiteral("sunsdr.txSimulation"),
        QStringLiteral("setBandRouting"), 0,
        QVariantMap{{QStringLiteral("antenna"), QStringLiteral("A3")},
                    {QStringLiteral("externalPaEnabled"), true}});
    const RestoredRadioState saved20m = simulation.currentOperatingState();
    const QJsonObject txSetpoints =
        saved20m.extension.value(QStringLiteral("txSetpoints")).toObject();
    const QJsonObject savedBands =
        txSetpoints.value(QStringLiteral("bands")).toObject();
    const QJsonObject saved20 = savedBands.value(QStringLiteral("20m")).toObject();
    check(saved20.value(QStringLiteral("drivePercent")).toInt() == 37
              && saved20.value(QStringLiteral("tunePercent")).toInt() == 9
              && saved20.value(QStringLiteral("micGain")).toInt() == 63
              && saved20.value(QStringLiteral("antenna")).toString()
                    == QLatin1String("A3"),
          "safe TX settings persist under the current band");
    check(!saved20.contains(QStringLiteral("mox"))
              && !saved20.contains(QStringLiteral("tuning"))
              && !saved20.contains(QStringLiteral("transmitting")),
          "active MOX/TUNE state is absent from persistence");

    simulation.setSliceFrequency(0, 7'200'000.0);
    simulation.setTxPower(12);
    simulation.setSliceFrequency(0, 14'200'000.0);
    const QJsonObject roundTrip20 = simulation.currentOperatingState()
        .extension.value(QStringLiteral("txSetpoints")).toObject()
        .value(QStringLiteral("bands")).toObject()
        .value(QStringLiteral("20m")).toObject();
    check(roundTrip20.value(QStringLiteral("drivePercent")).toInt() == 37,
          "band switching restores the 20 m drive independently");

    SunSdrTxSimulationBackend restored;
    restored.applyRestoredState(simulation.currentOperatingState());
    check(restored.txState() == TxSessionState::Rx,
          "restoring safe TX settings cannot restore active transmit");

    QByteArray hardwarePacket(22, '\0');
    hardwarePacket[0] = 0x32;
    hardwarePacket[1] = static_cast<char>(0xff);
    hardwarePacket[2] = 0x01;
    hardwarePacket[3] = 0x1f;
    hardwarePacket[18] = 0x08;
    simulation.invokeExtension(QStringLiteral("sunsdr.txSimulation"),
                               QStringLiteral("hardwarePttPacket"), 0,
                               hardwarePacket);
    check(simulation.txState() == TxSessionState::Transmitting,
          "decoded hardware PTT enters the same controller");
    hardwarePacket[18] = 0x00;
    simulation.invokeExtension(QStringLiteral("sunsdr.txSimulation"),
                               QStringLiteral("hardwarePttPacket"), 0,
                               hardwarePacket);
    check(simulation.txState() == TxSessionState::Rx,
          "decoded hardware PTT release restores RX");

    const std::array<QString, 4> failureVerbs{
        QStringLiteral("timeout"), QStringLiteral("audioLoss"),
        QStringLiteral("underrun"), QStringLiteral("shutdown"),
    };
    for (const QString& verb : failureVerbs) {
        simulation.setKeying(true, BackendKeyingSource::UiMox);
        check(simulation.txState() == TxSessionState::Transmitting,
              "failure injection begins from keyed simulation state");
        simulation.invokeExtension(QStringLiteral("sunsdr.txSimulation"),
                                   verb, 0, {});
        check(simulation.txState() == TxSessionState::Rx,
              "timeout/audio-loss/underrun/shutdown restores RX");
        check(!authoritativeMox.empty() && !authoritativeMox.back(),
              "failure cleanup publishes authoritative unkeyed state");
    }

    simulation.setKeying(true, BackendKeyingSource::Tci);
    check(simulation.txState() == TxSessionState::Transmitting,
          "TCI reaches simulated controller");
    simulation.disconnectRadio();
    check(!simulation.isConnected() && simulation.txState() == TxSessionState::Rx,
          "disconnect forces controller cleanup");
    const std::vector<Command> commands = simulation.recordedCommands();
    check(std::find(commands.rbegin(), commands.rend(), Command::Mox)
              != commands.rend(),
          "disconnect cleanup attempted MOX release");

    simulation.connectRadio({});
    simulation.setSliceFrequency(0, 18'100'000.0);
    check(simulation.isConnected()
              && simulation.currentOperatingState().rfFrequencyHz
                     == 18'100'000.0,
          "post-TX reconnect and RX control remain usable");
    simulation.disconnectRadio();

    std::cout << "SunSDR TX simulation backend tests passed\n";
    return 0;
}
