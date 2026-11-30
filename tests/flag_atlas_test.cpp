// flag_atlas_test — the bundled flag sprite sheet loads from the Qt resource
// and a flag drawn from it lands as coloured pixels, the way the spot chip
// renderer blits it.  Guards the atlas.png / atlas.json pairing in
// resources.qrc: a stale or missing asset degrades silently to text-only
// chips in the app, which nobody would notice until a screenshot.

#include "gui/FlagAtlas.h"
#include "core/CountryFlags.h"

#include <QGuiApplication>
#include <QImage>
#include <QPainter>

#include <cstdio>
#include <cstdlib>

using namespace AetherSDR;

static int g_failures = 0;

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        ++g_failures; \
    } \
} while (0)

// Count pixels of a dominant hue in the image, so a flag can be told from a
// blank or a uniform fill without pinning exact sprite bytes.
static int countPixels(const QImage& img, bool (*pred)(QRgb))
{
    int n = 0;
    for (int y = 0; y < img.height(); ++y)
        for (int x = 0; x < img.width(); ++x)
            if (pred(img.pixel(x, y))) ++n;
    return n;
}

int main(int argc, char** argv)
{
    QGuiApplication app(argc, argv);

    FlagAtlas& atlas = FlagAtlas::instance();
    CHECK(atlas.isReady());
    CHECK(atlas.flagCount() > 250);
    CHECK(atlas.pixmap().width() == 308);
    CHECK(atlas.pixmap().height() == 320);

    QRect r;
    CHECK(atlas.sourceRect(QStringLiteral("es"), &r));
    CHECK(r.width() == 22 && r.height() == 16);
    CHECK(atlas.sourceRect(QStringLiteral("ES.png"), &r));     // legacy client form
    CHECK(atlas.sourceRect(QStringLiteral("gb-sct"), &r));
    CHECK(!atlas.sourceRect(QStringLiteral("zz"), &r));
    CHECK(!atlas.sourceRect(QString(), &r));

    // Blit the Spanish flag the way drawSpotMarkers does: source rect out of
    // the shared pixmap, scaled to a chip height of 14 px.
    QImage canvas(40, 20, QImage::Format_ARGB32);
    canvas.fill(Qt::transparent);
    {
        QPainter p(&canvas);
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);
        QRect src;
        atlas.sourceRect(QStringLiteral("es"), &src);
        const int h = 14, w = qRound(22.0 / 16.0 * h);
        p.drawPixmap(QRect(2, 3, w, h), atlas.pixmap(), src);
    }
    const int opaque = countPixels(canvas, [](QRgb c) { return qAlpha(c) > 200; });
    const int reddish = countPixels(canvas, [](QRgb c) {
        return qAlpha(c) > 200 && qRed(c) > 150 && qGreen(c) < 90 && qBlue(c) < 90; });
    const int yellowish = countPixels(canvas, [](QRgb c) {
        return qAlpha(c) > 200 && qRed(c) > 180 && qGreen(c) > 150 && qBlue(c) < 110; });
    // Tiles carry soft (anti-aliased) edges, so ask for most of the
    // destination rect rather than every pixel.
    std::printf("opaque=%d reddish=%d yellowish=%d\n", opaque, reddish, yellowish);
    CHECK(opaque >= (14 * 19) * 3 / 4);
    CHECK(reddish > 40);                // top + bottom bands
    CHECK(yellowish > 40);              // middle band

    // A standalone tile for menu icons.
    const QPixmap tile = atlas.flagPixmap(QStringLiteral("in"));
    CHECK(!tile.isNull() && tile.width() == 22 && tile.height() == 16);
    CHECK(atlas.flagPixmap(QStringLiteral("nope")).isNull());

    // End to end: the callsign resolver's code is a key the atlas knows.
    CHECK(atlas.sourceRect(CountryFlags::flagCodeForCountry("Costa Rica"), &r));

    if (g_failures) {
        std::fprintf(stderr, "%d failure(s)\n", g_failures);
        return EXIT_FAILURE;
    }
    std::printf("flag_atlas_test: all checks passed\n");
    return EXIT_SUCCESS;
}
