#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/TxKeyingMarker.h"
#include "gui/SendAssistController.h"
#include "gui/SendAssistPanel.h"
#include "gui/SendAssistSettingsDialog.h"
#include "gui/SendAssistSettings.h"

#include "gui/QsoTrialDialog.h"
#include "models/QsoAssistDraft.h"
#include <QCheckBox>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QComboBox>
#include <QTest>
#include <QApplication>
#include <QGroupBox>
#include <QLabel>
#include <QLayout>
#include <QPointer>
#include <QPushButton>
#include <QSignalSpy>
#include <cstdio>
#include <cmath>
#include "tts/TtsResample.h"
#include <memory>

using namespace AetherSDR;

int main(int argc, char** argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    TestSettingsProfile profile(QStringLiteral("aether-send-assist-ui-test"));
    QApplication app(argc, argv);
    AppSettings::instance().load();
    int failures = 0;
    auto check = [&failures](bool ok, const char* message) {
        std::printf("[%s] %s\n", ok ? "OK" : "FAIL", message);
        failures += !ok;
    };
    check(qsoStrength(-79.0f) == "8" && qsoStrength(-73.0f) == "9", "HF meter supplies S8 and S9");
    check(qsoCallsignCandidates("CQ Kilo Zero Kilo Oscar Zulu", "W1AW") == QStringList{"K0KOZ"}, "phonetic callsign candidate");
    check(qsoCallsignCandidates("W1AW K0KOZ W1AW", "K0KOZ") == QStringList{"W1AW"}, "own call excluded and duplicates removed");
    check(qsoCallsignCandidates("W1AW W2XYZ", "K0KOZ").size() == 2, "multiple callers remain ambiguous");
    check(qsoCallsignCandidates("please say that again", "K0KOZ").isEmpty(), "ordinary speech is not a callsign");
    QsoTrialDialog trial;
    trial.show();
    trial.setOwnCall("K0KOZ");
    trial.setAvailable(true);
    auto* listen = trial.findChild<QPushButton*>("QsoListen");
    auto* approve = trial.findChild<QPushButton*>("QsoApprove");
    auto* confirm = trial.findChild<QCheckBox*>("QsoConfirm");
    auto* automatic = trial.findChild<QCheckBox*>("QsoAutoReply");
    auto* reply = trial.findChild<QPlainTextEdit*>("QsoReply");
    QSignalSpy approved(&trial, &QsoTrialDialog::approved);
    QSignalSpy fresh(&trial, &QsoTrialDialog::freshReceiveRequested);
    check(!automatic->isChecked() && automatic->property(kTxKeyingProperty).toBool(), "auto reply defaults off and carries TX guard");
    listen->click();
    trial.receiveText("W1AW");
    check(reply->toPlainText().isEmpty(), "stale transcript before receive barrier rejected");
    trial.receiveReady();
    trial.observeMeter(-79.0f);
    trial.receiveText("CQ this is W1AW");
    check(reply->toPlainText().contains("W1AW, this is K0KOZ"), "complete reply displayed before approval");
    check(approved.isEmpty() && !approve->isEnabled(), "receive cannot transmit with auto reply off");
    check(trial.findChild<QLineEdit*>("QsoStrength")->text() == "8", "real meter strength proposed");
    confirm->setChecked(true);
    approve->click();
    approve->click();
    check(approved.count() == 1, "approval consumed exactly once");
    trial.setBlocked(true);
    trial.receiveText("W2XYZ");
    trial.setBlocked(false);
    check(fresh.count() == 2, "return to receive requests fresh audio after TX");
    trial.receiveReady();
    automatic->setChecked(true);
    trial.receiveText("station calling, unreadable callsign");
    check(reply->toPlainText().contains("phonetically"), "unclear callsign proposes repeat request");
    for (int i = 0; i < 18; ++i) { trial.receiveActivity(true); QTest::qWait(100); }
    check(approved.count() == 1, "automatic clarification waits while speech continues");
    for (int i = 0; i < 18; ++i) { trial.receiveActivity(false); QTest::qWait(100); }
    check(approved.count() == 2, "armed clarification sends once after fresh quiet RX");
    trial.setBlocked(true); trial.setBlocked(false); trial.receiveReady();
    trial.receiveText("unreadable callsign again");
    for (int i = 0; i < 18; ++i) { trial.receiveActivity(false); QTest::qWait(100); }
    check(approved.count() == 2, "automatic repeat budget does not reset after its own TX");
    listen->click(); trial.receiveReady();
    trial.receiveText("please repeat unreadable callsign");
    reply->setPlainText("Operator edited this draft");
    for (int i = 0; i < 18; ++i) { trial.receiveActivity(false); QTest::qWait(100); }
    check(approved.count() == 2, "editing a pending automatic draft cancels its transmission");
    listen->click(); trial.receiveReady();
    trial.receiveText("no callsign copied");
    trial.receiveActivity(false);
    QTest::qWait(1800);
    check(approved.count() == 2, "stale receive activity cannot trigger automatic TX");
    trial.invalidate();
    check(!automatic->isChecked() && !approve->isEnabled(), "invalidation disarms automatic reply and approval");
    trial.hide();
    // Chunk boundaries must not reset the TX sample-rate converter.
    std::vector<float> signal(12000);
    for (size_t i = 0; i < signal.size(); ++i) {
        signal[i] = 0.2f * std::sin(static_cast<float>(i) * 0.11f);
    }
    const auto reference = ttsResampleMono(signal, 24000, 48000);
    TtsStreamResampler resampler;
    std::vector<float> streamed;
    for (size_t i = 0; i < signal.size(); i += 239) {
        const auto end = std::min(i + 239, signal.size());
        const std::vector<float> part(signal.begin() + i, signal.begin() + end);
        const auto converted = resampler.append(part, 24000);
        streamed.insert(streamed.end(), converted.begin(), converted.end());
    }
    const auto tail = resampler.finish();
    streamed.insert(streamed.end(), tail.begin(), tail.end());
    bool equal = streamed.size() == reference.size();
    for (size_t i = 0; equal && i < streamed.size(); ++i) {
        equal = std::abs(streamed[i] - reference[i]) < 0.000001f;
    }
    check(equal, "stream resampling matches complete-clip resampling at every sample");
    auto panel = std::make_unique<SendAssistPanel>();
    auto* speak = panel->findChild<QPushButton*>(QStringLiteral("SendAssistSpeak"));
    auto* preview = panel->findChild<QPushButton*>(QStringLiteral("SendAssistPreview"));
    auto* stop = panel->findChild<QPushButton*>(QStringLiteral("SendAssistStop"));
    check(speak && speak->property(kTxKeyingProperty).toBool(), "Speak carries automation TX guard");
    check(!preview->property(kTxKeyingProperty).toBool() && !stop->property(kTxKeyingProperty).toBool(),
          "Preview and Stop remain non-keying");
    for (int i = 0; i < 8; ++i) {
        check(panel->macroButton(i)->property(kTxKeyingProperty).toBool(), "macro carries automation TX guard");
    }
    panel->setTransmitAllowed(false);
    check(!speak->isEnabled() && preview->isEnabled(), "closed TX gate preserves local preview");
    panel->setTransmitAllowed(true);
    panel->setMacro(0, "CQ", "CQ test");
    QSignalSpy intent(panel.get(), &SendAssistPanel::speakRequested);
    panel->setText("Local test");
    speak->click();
    check(intent.count() == 1, "Speak emits one operator intent");
    panel->setSpeaking(true);
    check(!speak->isEnabled() && !panel->macroButton(0)->isEnabled() && stop->isEnabled(),
          "busy over disables repeat keying and enables Stop");
    panel->setSpeaking(false);

    // Speech service light + Start button: never keys TX, enabled only when
    // the service is down or failed, and carries the server's words.
    using ServiceState = SendAssistPanel::ServiceState;
    auto* led = panel->findChild<QLabel*>(QStringLiteral("SendAssistServiceLed"));
    auto* serviceText = panel->findChild<QLabel*>(QStringLiteral("SendAssistServiceState"));
    auto* startService = panel->findChild<QPushButton*>(QStringLiteral("SendAssistServiceStart"));
    check(led && serviceText && startService && !startService->property(kTxKeyingProperty).toBool(),
          "service light, label and Start button exist and never key TX");
    panel->setServiceState(ServiceState::Down, QStringLiteral("Connection refused"));
    check(startService->isEnabled() && serviceText->text().contains(QStringLiteral("down"))
              && led->toolTip().contains(QStringLiteral("Connection refused")),
          "down service enables Start and shows the reason");
    QSignalSpy startSpy(panel.get(), &SendAssistPanel::startServiceRequested);
    startService->click();
    check(startSpy.count() == 1, "Start button asks the controller to launch the service");
    panel->setServiceState(ServiceState::Starting, QString());
    check(!startService->isEnabled() && serviceText->text().contains(QStringLiteral("starting")),
          "starting service disables Start");
    panel->setServiceState(ServiceState::Ready, QStringLiteral("qwen: ready"));
    check(!startService->isEnabled() && serviceText->text().contains(QStringLiteral("ready"))
              && led->styleSheet().contains(QStringLiteral("#4caf50")),
          "ready service shows green and disables Start");
    panel->setServiceState(ServiceState::Failed, QStringLiteral("worker failed"));
    check(startService->isEnabled() && panel->serviceState() == ServiceState::Failed,
          "failed service re-enables Start");

    // No RadioModel/AudioEngine: structurally unable to key or reach a radio.
    QPointer<SendAssistController> controller = new SendAssistController(nullptr, nullptr, panel.get(), panel.get());
    auto* dialog = qobject_cast<SendAssistSettingsDialog*>(controller->settingsDialog());
    bool libraryLayout = false;
    for (auto* group : dialog->findChildren<QGroupBox*>()) {
        if (group->title() == QStringLiteral("Voice library")) {
            libraryLayout = group->layout() && group->layout()->count() == 2
                            && group->layout()->itemAt(0)->layout() != nullptr
                            && qobject_cast<QLabel*>(group->layout()->itemAt(1)->widget());
        }
    }
    check(libraryLayout, "voice controls and status share the group layout");
    auto* pronunciations = dialog->findChild<QPushButton*>(QStringLiteral("SendAssistPronunciations"));
    check(pronunciations && !pronunciations->property(kTxKeyingProperty).toBool(),
          "pronunciation editor is available without TX intent");
    dialog->setPronunciations(QStringLiteral("QRZ = cue ar zed"));
    dialog->phoneticsChanged();
    check(SendAssistSettings::value(QStringLiteral("Pronunciations")).toString() == "QRZ = cue ar zed",
          "pronunciation overrides persist in SendAssist settings");

    QSignalSpy stopped(controller, &SendAssistController::stopped);
    controller->stop();
    check(stopped.count() == 1, "Stop disarms QSO automation even when no speech is active");
    controller->setTransmitAllowed(true);
    controller->speak("Test");
    check(!controller->isSpeaking(), "missing audio engine fails closed");
    panel.reset();
    check(controller.isNull(), "closing the panel destroys its controller safely");
    return failures ? 1 : 0;
}
