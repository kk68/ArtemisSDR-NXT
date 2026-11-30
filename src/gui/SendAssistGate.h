#pragma once

#include <QString>

namespace AetherSDR {

// Why the status-bar TTS (Send Assist) indicator is dimmed, or None when it
// should be live. Header-only and Widgets-free, like DvkAvailabilityGate, so
// the decision is unit-testable without MainWindow.
//
// Send Assist keys the transmit slice with host-rendered speech, so it
// follows that slice's mode exactly as CWX and DVK do, and it additionally
// needs a radio whose transmit audio comes from the host: on a Flex the
// modulator is on the radio side and the speech source has no path to it.
//
// Fail OPEN while disconnected: a default RadioCapabilities says false to
// everything, and an operator setting up macros with no radio attached must
// still be able to open the panel. Only a CONNECTED radio that reports it
// does not take host TX audio closes the gate.
enum class SendAssistBlocker {
    None,
    NoHostTxAudio,     // connected radio modulates on its own side
    TxModeNotVoice,    // TX slice is in CW / DIGx / RTTY
};

inline SendAssistBlocker sendAssistBlocker(bool connected,
                                           bool takesTxAudioOverSeam,
                                           bool canTransmit,
                                           bool haveTxSlice,
                                           bool txModeIsVoice)
{
    if (connected && !(takesTxAudioOverSeam && canTransmit)) {
        return SendAssistBlocker::NoHostTxAudio;
    }
    if (haveTxSlice && !txModeIsVoice) {
        return SendAssistBlocker::TxModeNotVoice;
    }
    return SendAssistBlocker::None;
}

inline QString sendAssistIndicatorTooltip(SendAssistBlocker blocker)
{
    switch (blocker) {
    case SendAssistBlocker::NoHostTxAudio:
        return QStringLiteral("Send Assist (text-to-speech) needs a radio that takes "
                              "transmit audio from this computer");
    case SendAssistBlocker::TxModeNotVoice:
        return QStringLiteral("Send Assist (text-to-speech) — put the transmit "
                              "slice in a voice mode");
    case SendAssistBlocker::None:
        break;
    }
    return QStringLiteral("Text-to-speech (Send Assist) — click to toggle");
}

} // namespace AetherSDR
