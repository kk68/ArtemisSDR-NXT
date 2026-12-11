// SPDX-License-Identifier: GPL-3.0-or-later
// Loads the test tone plugin through DvCodecLibrary and checks the ABI round
// trip. Exercises the plugin path without any vocoder in the repository.

#include "models/DvCodecLibrary.h"

#include <QCoreApplication>
#include <QDir>

#include <cstdio>
#include <cstdlib>

using AetherSDR::DvCodecLibrary;

namespace {

int g_failures = 0;

void check(bool ok, const char* what)
{
    std::printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        ++g_failures;
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    if (argc < 2) {
        std::printf("usage: dvcodec_loader_test <path to test plugin>\n");
        return 2;
    }
    const QString path = QString::fromLocal8Bit(argv[1]);

    QString why;
    auto lib = DvCodecLibrary::loadFrom(path, &why);
    check(lib != nullptr, "test plugin loads");
    if (!lib) {
        std::printf("  %s\n", qPrintable(why));
        return 1;
    }
    check(lib->name() == QStringLiteral("Test tone plugin"), "name reported");
    check(lib->supports(DvCodecLibrary::DmrAmbe2), "DMR mode reported");
    check(!lib->supports(DvCodecLibrary::DStarAmbe), "D-STAR mode not reported");
    check(DvCodecLibrary::open(lib, DvCodecLibrary::DStarAmbe) == nullptr, "unsupported mode not opened");

    auto decoder = DvCodecLibrary::open(lib, DvCodecLibrary::DmrAmbe2);
    check(decoder != nullptr, "DMR decoder opens");
    if (decoder) {
        unsigned char frame[9] = {16, 0, 0, 0, 0, 0, 0, 0, 0};
        short pcm[160] = {};
        check(decoder->decode(frame, pcm) == 0, "decode returns 0 errors");
        check(pcm[0] == 0 && pcm[2] == 1000 && pcm[6] == -1000 && pcm[154] == 1000,
              "160 samples written");
        frame[8] = 0xFF;
        check(decoder->decode(frame, pcm) == -1, "unusable frame returns -1");
    }
    decoder.reset();

    QString missing;
    check(DvCodecLibrary::loadFrom(QDir::temp().filePath(QStringLiteral("no-such-dvcodec.dll")), &missing) == nullptr
              && !missing.isEmpty(),
          "missing plugin reports why");
    check(!DvCodecLibrary::installFolder().isEmpty(), "install folder known");
    check(DvCodecLibrary::searchPaths().size() >= 2, "search paths listed");

    std::printf(g_failures ? "%d FAILED\n" : "ALL PASSED\n", g_failures);
    return g_failures ? 1 : 0;
}
