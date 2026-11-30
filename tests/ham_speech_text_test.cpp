// Send Assist text preparation: what the operator types versus what the
// synthesizer is handed. Every rule here is a thing a ham says differently
// from a narrator, so each is pinned by an example.

#include "tts/HamSpeechText.h"

#include <cstdio>

namespace AetherSDR {

static int g_failures = 0;
static void check(bool ok, const char* what)
{
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", what); ++g_failures; }
}
static void expect(const QString& in, const QString& want, const HamSpeechOptions& opt = {})
{
    const QString got = hamSpeechPrepare(in, opt);
    if (got != want) {
        std::fprintf(stderr, "FAIL: %s\n  got:  %s\n  want: %s\n",
                     qPrintable(in), qPrintable(got), qPrintable(want));
        ++g_failures;
    }
}

static void testCallsigns()
{
    expect(QStringLiteral("W1AW"), QStringLiteral("Whiskey one Alpha Whiskey"));
    expect(QStringLiteral("KK68"), QStringLiteral("Kilo Kilo six eight"));
    expect(QStringLiteral("this is W1AW,"),
           QStringLiteral("this is Whiskey one Alpha Whiskey,"));
    expect(QStringLiteral("VE3/W1AW"),
           QStringLiteral("Victor Echo three stroke Whiskey one Alpha Whiskey"));
    expect(QStringLiteral("W1AW/P"), QStringLiteral("Whiskey one Alpha Whiskey stroke Papa"));
    // Lower-case alphanumerics are prose, not callsigns.
    expect(QStringLiteral("the mp3 file"), QStringLiteral("the mp3 file"));
    expect(QStringLiteral("3rd time"), QStringLiteral("3rd time"));
    // Off switch.
    HamSpeechOptions noPhon;
    noPhon.phoneticCallsigns = false;
    expect(QStringLiteral("W1AW"), QStringLiteral("W1AW"), noPhon);
    // Niner.
    HamSpeechOptions niner;
    niner.niner = true;
    expect(QStringLiteral("K9AA"), QStringLiteral("Kilo niner Alpha Alpha"), niner);
}

static void testNumbers()
{
    expect(QStringLiteral("on 7.188"), QStringLiteral("on seven point one eight eight"));
    expect(QStringLiteral("7188 kHz"), QStringLiteral("seven one eight eight kilohertz"));
    expect(QStringLiteral("14.250 MHz."), QStringLiteral("one four point two five zero megahertz."));
    // Short numbers stay words for the model.
    expect(QStringLiteral("40 meters"), QStringLiteral("40 meters"));
    expect(QStringLiteral("5 watts"), QStringLiteral("5 watts"));
    // Signal reports next to a cue are digits.
    expect(QStringLiteral("you're 59 in Boston"), QStringLiteral("you're five nine in Boston"));
    expect(QStringLiteral("you are 57"), QStringLiteral("you are five seven"));
    expect(QStringLiteral("RST 59"), QStringLiteral("ar ess tee five nine"));
    expect(QStringLiteral("signal 44,"), QStringLiteral("signal four four,"));
    HamSpeechOptions noDigits;
    noDigits.spokenDigits = false;
    expect(QStringLiteral("on 7.188"), QStringLiteral("on 7.188"), noDigits);
}

static void testInitialisms()
{
    expect(QStringLiteral("CQ CQ CQ"), QStringLiteral("see cue see cue see cue"));
    expect(QStringLiteral("QSL?"), QStringLiteral("cue ess ell?"));
    expect(QStringLiteral("my QTH is Boston"), QStringLiteral("my cue tee aitch is Boston"));
    expect(QStringLiteral("73 and 88"), QStringLiteral("seventy-three and eighty-eight"));
    expect(QStringLiteral("running SSB on HF"), QStringLiteral("running ess ess bee on aitch eff"));
    HamSpeechOptions noSpell;
    noSpell.spellInitialisms = false;
    expect(QStringLiteral("CQ DX"), QStringLiteral("CQ DX"), noSpell);
}

static void testHamPronunciation()
{
    expect("QRZ please? This is K0KOZ.", "cue ar zet please? This is Kilo zero Kilo Oscar Zulu.");
    expect("qrz? Q.R.Z. Q-R-Z! QRZ.com", "cue ar zet? cue ar zet. cue ar zet! cue ar zet dot com");
    expect("QRM QRN QSB QSY QRP QRT QRX QRL QRV QRO",
           "cue ar em cue ar en cue ess bee cue ess why cue ar pee cue ar tee cue ar ex cue ar ell cue ar vee cue ar oh");
    expect("QRA QRG QRH QRQ QRS QRU QSA QSK QSP QST QSX QTC QTR",
           "cue ar ay cue ar gee cue ar aitch cue ar cue cue ar ess cue ar you cue ess ay cue ess kay cue ess pee cue ess tee cue ess ex cue tee see cue tee ar");
    expect("QNZ QRK", "cue en zet cue ar kay");
    expect("QSLs and QSOs", "cue ess ells and cue ess ohs");
    expect("JT65 Q65 MSK144", "jay tee sixty-five cue sixty-five em ess kay one forty-four");
    expect("FT8 FT4 PSK31 WSPR", "eff tee eight eff tee four pee ess kay thirty-one whisper");
    expect("14.250MHz 100W 1kW 40m", "one four point two five zero megahertz 100 watts 1 kilowatt 40 meters");
    expect("S9 S9+20 TX RX VOX", "ess nine ess nine plus 20 tee ex ar ex vox");
    expect("report 59+20", "report five nine plus 20");
    expect("I am fine if you are. My pa said hi.", "I am fine if you are. My pa said hi.");
    expect("SRI AGN TNX TU", "sorry again thanks thank you");
    HamSpeechOptions custom;
    QString error;
    check(hamParsePronunciations("# Personal choices\nQRZ = cue ar zed\nK0KOZ = kay zero kay oh zet",
                                &custom.pronunciations, &error), "custom pronunciation rules parse");
    expect("QRZ? K0KOZ, qrz!", "cue ar zed? kay zero kay oh zet, cue ar zed!", custom);
    custom.spellInitialisms = false;
    expect("QRZ", "cue ar zed", custom);
    const auto before = custom.pronunciations;
    for (const QString& bad : {QString("QRZ"), QString("QRZ ="), QString("Q.* = words"),
                               QString("QRZ = one\nqrz = two"), QString(8193, 'a')}) {
        check(!hamParsePronunciations(bad, &custom.pronunciations, &error), "invalid rules rejected");
        check(custom.pronunciations == before, "invalid rules leave valid map intact");
    }
    check(hamParsePronunciations("", &custom.pronunciations), "empty rules restore defaults");
    custom.spellInitialisms = true;
    expect("QRZ", "cue ar zet", custom);
}

static void testProsePassesThrough()
{
    expect(QStringLiteral("Good morning, the weather here is fine."),
           QStringLiteral("Good morning, the weather here is fine."));
    expect(QStringLiteral("  spaced   out  "), QStringLiteral("spaced out"));
    expect(QString(), QString());
    // A whole over.
    expect(QStringLiteral("CQ CQ CQ, this is KK68 calling CQ on 7.188 and standing by."),
           QStringLiteral("see cue see cue see cue, this is Kilo Kilo six eight calling see cue on "
                          "seven point one eight eight and standing by."));
}

} // namespace AetherSDR

int main()
{
    using namespace AetherSDR;
    testCallsigns();
    testNumbers();
    testInitialisms();
    testHamPronunciation();
    testProsePassesThrough();
    if (g_failures == 0) {
        std::printf("ham_speech_text_test: all passed\n");
    }
    return g_failures == 0 ? 0 : 1;
}
