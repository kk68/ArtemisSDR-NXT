// The rigctld '+' prefix asks for an extended response for its own line only,
// as in Hamlib. Ragtime (the Data2G chat client) probes a meter with "+l" and
// then reads the dial with a plain "f", accepting only a bare number; a '+'
// that stuck for the rest of the connection hid the frequency from it. It also
// tunes with "F currVFO <hz>", which needs currVFO read as a VFO name.
#include "core/RigctlProtocol.h"

#include <QCoreApplication>
#include <cstdio>

using namespace AetherSDR;

static int g_failures = 0;

static void check(bool ok, const char* what, QString got)
{
    got.replace(QLatin1Char('\n'), QStringLiteral(R"(\n)"));
    std::printf("[%s] %s  (%s)\n", ok ? " OK " : "FAIL", what, got.toUtf8().constData());
    if (!ok)
        ++g_failures;
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    RigctlProtocol protocol(nullptr);

    QString r = protocol.handleLine(QStringLiteral(R"(\get_twiddle)"));
    check(r == QStringLiteral("0\n"), "plain command, plain answer", r);

    r = protocol.handleLine(QStringLiteral(R"(+\get_twiddle)"));
    check(r.startsWith(QStringLiteral("get_twiddle:\n")) && r.endsWith(QStringLiteral("RPRT 0\n")),
          "'+' gives the extended answer", r);

    r = protocol.handleLine(QStringLiteral(R"(\get_twiddle)"));
    check(r == QStringLiteral("0\n"), "the next plain command is plain again", r);

    r = protocol.handleLine(QStringLiteral(R"(\get_twiddle|\get_cache)"));
    check(r.startsWith(QStringLiteral("get_twiddle:|")), "pipe mode is still extended", r);

    r = protocol.handleLine(QStringLiteral(R"(\get_cache)"));
    check(r == QStringLiteral("0\n"), "and plain after a pipe line too", r);

    // currVFO is a VFO name, not the value. With no radio there is no slice,
    // so a parsed command answers -8 (RIG_ENAVAIL); before, "currVFO" was
    // taken as the frequency and the command failed to parse (-1).
    r = protocol.handleLine(QStringLiteral("F currVFO 14105000"));
    check(r == QStringLiteral("RPRT -8\n"), "F currVFO <hz> parses currVFO as the VFO", r);
    r = protocol.handleLine(QStringLiteral("F VFOA 14105000"));
    check(r == QStringLiteral("RPRT -8\n"), "F VFOA <hz> answers the same way", r);
    r = protocol.handleLine(QStringLiteral(R"(\set_freq currVFO 14105000)"));
    check(r == QStringLiteral("RPRT -8\n"), "long form set_freq currVFO too", r);

    std::printf(g_failures ? "%d FAILED\n" : "ALL PASSED\n", g_failures);
    return g_failures ? 1 : 0;
}
