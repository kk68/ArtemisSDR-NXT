// Offline UI test for CopyAssistPanel (RFC #4333, Phase 5). Runs offscreen
// (QT_QPA_PLATFORM=offscreen) and verifies the confidence color-coding (the
// ggmorse-style feature), tier selection, the enable signal, and clear.

#include "gui/CopyAssistPanel.h"

#include <QApplication>
#include <QPushButton>
#include <QSignalSpy>
#include <QTextEdit>

#include <cstdio>

using namespace AetherSDR;

namespace {

int g_failures = 0;

void expect(bool condition, const char* description)
{
    std::printf("%s %s\n", condition ? "[ OK ]" : "[FAIL]", description);
    if (!condition) {
        ++g_failures;
    }
}

QString transcriptHtml(CopyAssistPanel& panel)
{
    // The transcript is the only QTextEdit in the panel.
    QTextEdit* edit = panel.findChild<QTextEdit*>(QStringLiteral("CopyAssistTranscript"));
    return edit != nullptr ? edit->toHtml() : QString();
}

QString transcriptText(CopyAssistPanel& panel)
{
    QTextEdit* edit = panel.findChild<QTextEdit*>(QStringLiteral("CopyAssistTranscript"));
    return edit != nullptr ? edit->toPlainText() : QString();
}

} // namespace

int main(int argc, char** argv)
{
    QApplication app(argc, argv);

    CopyAssistPanel panel;

    // ---- Confidence color-coding (green=high … red=low) -------------------
    panel.appendText(QStringLiteral("high"), 0.95f);
    panel.appendText(QStringLiteral("medium"), 0.72f);
    panel.appendText(QStringLiteral("low"), 0.50f);
    panel.appendText(QStringLiteral("verylow"), 0.10f);

    const QString html = transcriptHtml(panel).toLower();
    expect(html.contains("high") && html.contains("#00ff88"), "high confidence -> green");
    expect(html.contains("medium") && html.contains("#e0e040"), "medium confidence -> yellow");
    expect(html.contains("low") && html.contains("#ff9020"), "low confidence -> orange");
    expect(html.contains("verylow") && html.contains("#ff4040"), "very low confidence -> red");

    // ---- Empty/whitespace text is ignored ---------------------------------
    const QString before = transcriptText(panel);
    panel.appendText(QStringLiteral("   "), 0.9f);
    expect(transcriptText(panel) == before, "blank utterance is not appended");

    // ---- Clear -------------------------------------------------------------
    panel.clearText();
    expect(transcriptText(panel).trimmed().isEmpty(), "clearText empties the transcript");

    // ---- Provisional (live) text: replaced in place, superseded by the final --
    {
        panel.appendText(QStringLiteral("first"), 0.9f);
        panel.setProvisionalText(QStringLiteral("sec"), 0.5f);
        expect(transcriptText(panel).simplified() == QStringLiteral("first sec"),
               "provisional text appears after the final text");
        panel.setProvisionalText(QStringLiteral("second utt"), 0.5f);
        expect(transcriptText(panel).simplified() == QStringLiteral("first second utt"),
               "provisional text is replaced, not appended");
        expect(transcriptHtml(panel).contains(QStringLiteral("italic")),
               "provisional text is rendered italic");
        panel.appendText(QStringLiteral("second utterance"), 0.9f);
        expect(transcriptText(panel).simplified() == QStringLiteral("first second utterance"),
               "the final utterance supersedes the provisional text");
        panel.setProvisionalText(QStringLiteral("gone"), 0.5f);
        panel.setProvisionalText(QString(), 0.0f);
        expect(transcriptText(panel).simplified() == QStringLiteral("first second utterance"),
               "an empty provisional withdraws the live text");
        panel.setNewlineOnSilence(true);
        panel.setProvisionalText(QStringLiteral("third"), 0.5f);
        panel.appendText(QStringLiteral("third over"), 0.9f);
        expect(transcriptText(panel).simplified()
                   == QStringLiteral("first second utterance third over"),
               "newline-on-silence: the provisional line and its break are replaced whole");
        expect(transcriptText(panel).count(QLatin1Char('\n')) == 1,
               "newline-on-silence: exactly one break precedes the final utterance");
        panel.setNewlineOnSilence(false);
        panel.clearText();
    }

    // ---- Speaker labels: a change of speaker starts a labelled new line ----
    {
        panel.appendText(QStringLiteral("hello"), 0.9f, 0);
        panel.appendText(QStringLiteral("there"), 0.9f, 0);
        expect(transcriptText(panel).simplified() == QStringLiteral("A: hello there"),
               "speaker: the same speaker continues the line under one label");
        panel.appendText(QStringLiteral("hi"), 0.9f, 1);
        expect(transcriptText(panel).simplified() == QStringLiteral("A: hello there B: hi"),
               "speaker: a new speaker gets its own label");
        expect(transcriptText(panel).count(QLatin1Char('\n')) == 1,
               "speaker: a new speaker starts a new line");
        expect(transcriptHtml(panel).contains(QStringLiteral("#4fc3f7"))
                   && transcriptHtml(panel).contains(QStringLiteral("#f48fb1")),
               "speaker: labels carry per-speaker colours");
        panel.setProvisionalText(QStringLiteral("back again"), 0.5f, 0);
        expect(transcriptText(panel).simplified() == QStringLiteral("A: hello there B: hi A: back again"),
               "speaker: live text from a returning speaker is labelled too");
        panel.appendText(QStringLiteral("back again"), 0.9f, 0);
        expect(transcriptText(panel).simplified() == QStringLiteral("A: hello there B: hi A: back again"),
               "speaker: the final replaces the live line, label included, once");
        panel.appendText(QStringLiteral("unlabelled"), 0.9f);
        expect(transcriptText(panel).simplified()
                   == QStringLiteral("A: hello there B: hi A: back again unlabelled"),
               "speaker: a final without speaker info continues the line");
        panel.clearText();
    }

    // ---- Settings (⚙) button emits its request ----------------------------
    // (Model/GPU selection now lives in CopyAssistSettingsDialog — see
    // copy_assist_settings_dialog_test.)
    QSignalSpy settingsSpy(&panel, &CopyAssistPanel::settingsRequested);
    panel.settingsButton()->click();
    expect(!settingsSpy.isEmpty(), "settingsRequested emitted on ⚙ click");

    // ---- Enable toggle emits + reflects state -----------------------------
    QSignalSpy enableSpy(&panel, &CopyAssistPanel::enableToggled);
    panel.setAsrEnabled(true);
    expect(panel.isAsrEnabled(), "setAsrEnabled reflects state");
    expect(!enableSpy.isEmpty() && enableSpy.last().at(0).toBool(),
           "enableToggled(true) emitted");

    // ---- Tuning sliders: set + emit --------------------------------------
    {
        QSignalSpy bufSpy(&panel, &CopyAssistPanel::bufferMsChanged);
        panel.setBufferMs(5000);
        expect(panel.bufferMs() == 5000, "setBufferMs sets 5 s");
        expect(!bufSpy.isEmpty() && bufSpy.last().at(0).toInt() == 5000,
               "bufferMsChanged emits milliseconds");

        QSignalSpy sensSpy(&panel, &CopyAssistPanel::sensitivityChanged);
        panel.setSensitivity(50);
        expect(panel.sensitivity() == 50, "setSensitivity sets percent");
        expect(!sensSpy.isEmpty() && sensSpy.last().at(0).toInt() == 50,
               "sensitivityChanged emits percent");

        QSignalSpy silSpy(&panel, &CopyAssistPanel::silenceMsChanged);
        panel.setSilenceMs(500);
        expect(panel.silenceMs() == 500, "setSilenceMs sets milliseconds");
        expect(!silSpy.isEmpty() && silSpy.last().at(0).toInt() == 500,
               "silenceMsChanged emits milliseconds");

        // Clamping into range.
        panel.setBufferMs(999999);
        expect(panel.bufferMs() == 20000, "buffer clamps to 20 s max");

        panel.setFontPx(20);
        expect(panel.fontPx() == 20, "setFontPx sets transcript font size");
        panel.setFontPx(99);
        expect(panel.fontPx() == 32, "font size clamps to 32 px max");
        panel.setFontPx(1);
        expect(panel.fontPx() == 8, "font size clamps to 8 px min");
    }

    std::printf(g_failures == 0 ? "\nCopy Assist panel: ALL PASS\n"
                                : "\nCopy Assist panel: %d FAILURE(S)\n",
                g_failures);
    return g_failures == 0 ? 0 : 1;
}
