#pragma once

#include <QString>
#include <QVariant>

namespace AetherSDR {

// Send Assist (text-to-speech) settings: one AppSettings root key holding a
// nested JSON object, per Constitution Principle V. Field names are the
// keys inside that object. Everything is stored as a string ("True"/"False",
// integer strings) to match the rest of the settings store.
//
// Fields:
//   ServerUrl          http://127.0.0.1:17865
//   VoiceId, VoiceName the picked voice (name cached so the combo reads
//                      right before the library has been fetched)
//   Style              free-text delivery instructions sent with every over
//   SpeedPct           50..200
//   LevelDb            -40..0, clip gain into the strip
//   TailMs             silence held after the last clip before unkeying
//   PhoneticCallsigns, SpokenDigits, SpellInitialisms, Niner
//   Pronunciations     optional TOKEN = spoken words lines; validated, no regex
//   PanelHeight
//   Macro<N>Name, Macro<N>Text   N = 1..8
namespace SendAssistSettings {

inline QString rootKey() { return QStringLiteral("SendAssist"); }
inline constexpr int kMacroCount = 8;
inline QString macroNameField(int idx) { return QStringLiteral("Macro%1Name").arg(idx + 1); }
inline QString macroTextField(int idx) { return QStringLiteral("Macro%1Text").arg(idx + 1); }

QVariant value(const QString& field, const QVariant& defaultValue = {});
void     setValue(const QString& field, const QVariant& val);

} // namespace SendAssistSettings
} // namespace AetherSDR
