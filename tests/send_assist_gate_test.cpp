// SendAssistGate + SpeechChunker: the two header-only decisions behind the
// TTS indicator and the streamed over.
// Target: send_assist_gate_test. Run: build/send_assist_gate_test

#include "gui/SendAssistGate.h"
#include "tts/SpeechChunker.h"

#include <cstdio>

using namespace AetherSDR;

static int g_failed = 0;
static void report(const char* name, bool ok, const char* detail = "")
{
    std::printf("[%s] %s %s\n", ok ? " OK " : "FAIL", name, detail);
    if (!ok) {
        ++g_failed;
    }
}

int main()
{
    // Gate: connected host-audio radio, TX slice in USB -> live.
    report("host radio in voice mode is live",
           sendAssistBlocker(true, true, true, true, true) == SendAssistBlocker::None);
    // A Flex (radio-side modulator) closes the gate even in USB.
    report("radio-side modulator blocks",
           sendAssistBlocker(true, false, true, true, true) == SendAssistBlocker::NoHostTxAudio);
    // A receive-only backend blocks the same way.
    report("rx-only backend blocks",
           sendAssistBlocker(true, true, false, true, true) == SendAssistBlocker::NoHostTxAudio);
    // CW on the TX slice blocks.
    report("cw tx slice blocks",
           sendAssistBlocker(true, true, true, true, false) == SendAssistBlocker::TxModeNotVoice);
    // Disconnected: fail open so the operator can set up macros.
    report("disconnected fails open",
           sendAssistBlocker(false, false, false, false, false) == SendAssistBlocker::None);
    // No TX slice yet but connected: not a mode failure.
    report("absent tx slice is not a mode change",
           sendAssistBlocker(true, true, true, false, false) == SendAssistBlocker::None);
    report("tooltips differ",
           sendAssistIndicatorTooltip(SendAssistBlocker::None)
                   != sendAssistIndicatorTooltip(SendAssistBlocker::TxModeNotVoice)
               && sendAssistIndicatorTooltip(SendAssistBlocker::NoHostTxAudio)
                      != sendAssistIndicatorTooltip(SendAssistBlocker::TxModeNotVoice));

    // Chunker.
    {
        const QStringList c = speechChunks(QStringLiteral(
            "CQ CQ CQ, this is Kilo Kilo six eight calling CQ. "
            "The weather here is fine today! Back to you? 73."));
        report("splits at sentence ends", c.size() == 3, qPrintable(c.join(QStringLiteral(" | "))));
        report("short tail glued", c.size() == 3 && c.last().endsWith(QStringLiteral("73.")));
    }
    {
        const QStringList c = speechChunks(QStringLiteral("on seven point one eight eight and 7.188 kHz. Next one here."));
        report("decimal is not a boundary", c.size() == 2 && c.first().contains(QStringLiteral("7.188")));
    }
    {
        const QStringList c = speechChunks(QStringLiteral("first line that is long enough\nsecond line that is long enough"));
        report("newline splits long lines", c.size() == 2);
    }
    {
        QString longText;
        for (int i = 0; i < 40; ++i) {
            longText += QStringLiteral("word%1, ").arg(i);
        }
        const QStringList c = speechChunks(longText, 24, 100);
        bool bounded = !c.isEmpty();
        for (const QString& s : c) {
            bounded = bounded && s.size() <= 101;
        }
        report("run-on text cut at commas", bounded && c.size() >= 3);
    }
    report("empty in, empty out", speechChunks(QString()).isEmpty());
    report("single short sentence kept", speechChunks(QStringLiteral("QRZ?")).size() == 1);

    if (g_failed == 0) {
        std::printf("send_assist_gate_test: all passed\n");
    }
    return g_failed == 0 ? 0 : 1;
}
