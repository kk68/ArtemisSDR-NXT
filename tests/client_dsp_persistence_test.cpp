#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/AudioEngine.h"
#include "core/ClientComp.h"
#include "core/ClientDeEss.h"
#include "core/ClientEq.h"
#include "core/ClientFinalLimiter.h"
#include "core/ClientGate.h"
#include "core/ClientPudu.h"
#include "core/ClientReverb.h"
#include "core/ClientTube.h"
#include "core/SettingsDatabase.h"
#include "core/SettingsPaths.h"
#include "core/vst/VstChain.h"
#include "models/EqualizerModel.h"
#include <QCoreApplication>
#include <QJsonDocument>
#include <cmath>
#include <cstdio>

using namespace AetherSDR;
namespace {
int failures = 0;
void check(bool condition, const char* message)
{
    std::printf("%s %s\n", condition ? "[ OK ]" : "[FAIL]", message);
    if (!condition) { ++failures; }
}
bool near(float actual, float expected) { return std::abs(actual - expected) < 0.001F; }
bool diskValue(const QString& key, const QString& expected)
{
    QString actual;
    return SettingsDatabase::readAppValueFromFile(SettingsPaths::databasePath(), key, actual)
        && actual == expected;
}
}

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("aether-client-dsp-persistence"));
    QCoreApplication app(argc, argv);
    AppSettings::instance().load();
    {
        AudioEngine audio;
        audio.clientEqTx()->setEnabled(true);
        audio.clientEqTx()->setMasterGain(0.73F);
        audio.saveClientEqSettings();
        audio.clientGateTx()->setEnabled(true);
        audio.clientGateTx()->setThresholdDb(-31.5F);
        audio.saveClientGateSettings();
        audio.clientCompTx()->setEnabled(true);
        audio.clientCompTx()->setRatio(4.25F);
        audio.saveClientCompSettings();
        audio.clientDeEssTx()->setEnabled(true);
        audio.clientDeEssTx()->setFrequencyHz(5432.0F);
        audio.saveClientDeEssSettings();
        audio.clientTubeTx()->setEnabled(true);
        audio.clientTubeTx()->setDriveDb(7.5F);
        audio.saveClientTubeSettings();
        audio.clientPuduTx()->setEnabled(true);
        audio.clientPuduTx()->setPooMix(0.42F);
        audio.saveClientPuduSettings();
        audio.clientReverbTx()->setEnabled(true);
        audio.clientReverbTx()->setMix(0.27F);
        audio.saveClientReverbSettings();
        audio.clientFinalLimiterTx()->setEnabled(true);
        audio.clientFinalLimiterTx()->setCeilingDb(-2.5F);
        audio.saveClientFinalLimiterSettings();

        audio.clientEqRx()->setEnabled(true);
        audio.clientEqRx()->setMasterGain(0.81F);
        audio.saveClientEqSettings();
        audio.clientGateRx()->setEnabled(true);
        audio.clientGateRx()->setThresholdDb(-28.5F);
        audio.saveClientGateRxSettings();
        audio.clientCompRx()->setEnabled(true);
        audio.clientCompRx()->setRatio(2.75F);
        audio.saveClientCompRxSettings();
        audio.clientDeEssRx()->setEnabled(true);
        audio.clientDeEssRx()->setFrequencyHz(4875.0F);
        audio.saveClientDeEssRxSettings();
        audio.clientTubeRx()->setEnabled(true);
        audio.clientTubeRx()->setDriveDb(4.5F);
        audio.saveClientTubeRxSettings();
        audio.clientPuduRx()->setEnabled(true);
        audio.clientPuduRx()->setPooMix(0.36F);
        audio.saveClientPuduRxSettings();
        audio.vstTx()->setEnabled(true);
        audio.vstTx()->setWetMix(0.75F);
        check(diskValue(QStringLiteral("ClientGateTxThresholdDb"), QStringLiteral("-31.5")),
              "VUDU edits are committed immediately to disk");
        audio.setTxBypassed(true);
        // A save from the other rack while TX is temporarily bypassed must
        // also retain the operator's TX enable choice.
        audio.vstRx()->setWetMix(0.5F);
        const QJsonObject savedTx = QJsonDocument::fromJson(
            AppSettings::instance().value("VstChainTx").toString().toUtf8()).object();
        check(savedTx.value("enabled").toBool(), "TX VST enable survives master bypass and unrelated saves");
        check(diskValue(QStringLiteral("VstChainTx"),
                        QString::fromUtf8(QJsonDocument(savedTx).toJson(QJsonDocument::Compact))),
              "preserved TX VST enable is committed to disk");
        check(!audio.vstTx()->isEnabled(), "master bypass still bypasses TX VST processing");
        {
            AudioEngine restartedWhileBypassed;
            check(restartedWhileBypassed.vstTx()->isEnabled(),
                  "restart during transient bypass restores TX VST enabled");
        }
        check(diskValue(QStringLiteral("ClientGateTxEnabled"), QStringLiteral("True")),
              "transient TX bypass does not overwrite saved enables");
        audio.setTxBypassed(false);
        check(audio.vstTx()->isEnabled(), "unbypass restores TX VST enable");
        audio.setRxBypassed(true);
        check(diskValue(QStringLiteral("ClientGateRxEnabled"), QStringLiteral("True")),
              "transient RX bypass does not overwrite saved enables");
        audio.setRxBypassed(false);
    }
    {
        EqualizerModel equalizer;
        equalizer.setTxEnabled(true);
        equalizer.setRxEnabled(true);
        for (int index = 0; index < EqualizerModel::BandCount; ++index) {
            const auto band = static_cast<EqualizerModel::Band>(index);
            equalizer.setTxBand(band, index - 4);
            equalizer.setRxBand(band, 4 - index);
        }
        equalizer.saveHostState();
        check(diskValue(QStringLiteral("HostVoiceGraphicEq"),
                        AppSettings::instance().value(
                            QStringLiteral("HostVoiceGraphicEq")).toString()),
              "host graphic EQ is committed immediately to disk");
    }
    {
        EqualizerModel restoredEqualizer;
        check(restoredEqualizer.restoreHostState(),
              "host graphic EQ has persisted state");
        bool bandsRestore = restoredEqualizer.txEnabled()
            && restoredEqualizer.rxEnabled();
        for (int index = 0; index < EqualizerModel::BandCount; ++index) {
            const auto band = static_cast<EqualizerModel::Band>(index);
            bandsRestore = bandsRestore
                && restoredEqualizer.txBand(band) == index - 4
                && restoredEqualizer.rxBand(band) == 4 - index;
        }
        check(bandsRestore,
              "host TX/RX graphic EQ enables and all bands restore");
    }
    {
        AudioEngine restored;
        check(restored.vstTx()->isEnabled() && near(restored.vstTx()->wetMix(), 0.75F),
              "TX VST enable and wet mix restore without toggling");
        check(restored.clientEqTx()->isEnabled() && near(restored.clientEqTx()->masterGain(), 0.73F), "TX EQ restores");
        check(restored.clientGateTx()->isEnabled() && near(restored.clientGateTx()->thresholdDb(), -31.5F), "TX Gate restores");
        check(restored.clientCompTx()->isEnabled() && near(restored.clientCompTx()->ratio(), 4.25F), "TX Compressor restores");
        check(restored.clientDeEssTx()->isEnabled() && near(restored.clientDeEssTx()->frequencyHz(), 5432.0F), "TX De-esser restores");
        check(restored.clientTubeTx()->isEnabled() && near(restored.clientTubeTx()->driveDb(), 7.5F), "TX Tube restores");
        check(restored.clientPuduTx()->isEnabled() && near(restored.clientPuduTx()->pooMix(), 0.42F), "TX PUDU restores");
        check(restored.clientReverbTx()->isEnabled() && near(restored.clientReverbTx()->mix(), 0.27F), "TX Reverb restores");
        check(restored.clientFinalLimiterTx()->isEnabled() && near(restored.clientFinalLimiterTx()->ceilingDb(), -2.5F), "TX final limiter restores");
        check(restored.clientEqRx()->isEnabled() && near(restored.clientEqRx()->masterGain(), 0.81F), "RX EQ restores");
        check(restored.clientGateRx()->isEnabled() && near(restored.clientGateRx()->thresholdDb(), -28.5F), "RX Gate restores");
        check(restored.clientCompRx()->isEnabled() && near(restored.clientCompRx()->ratio(), 2.75F), "RX Compressor restores");
        check(restored.clientDeEssRx()->isEnabled() && near(restored.clientDeEssRx()->frequencyHz(), 4875.0F), "RX De-esser restores");
        check(restored.clientTubeRx()->isEnabled() && near(restored.clientTubeRx()->driveDb(), 4.5F), "RX Tube restores");
        check(restored.clientPuduRx()->isEnabled() && near(restored.clientPuduRx()->pooMix(), 0.36F), "RX PUDU restores");
    }
    return failures == 0 ? 0 : 1;
}
