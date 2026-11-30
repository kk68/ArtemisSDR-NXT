// checkbox_style_test — the app-wide checkbox look from
// ThemeManager::checkBoxIndicatorStyle() renders as a real check box:
// an unchecked box shows a visible border, a checked box is filled with the
// accent colour and carries the white check mark image from the resource.
// Guards the stylesheet + :/images/checkmark.png pairing; a tester could
// not tell on from off with the previous border-only style.

#include "core/ThemeManager.h"

#include <QApplication>
#include <QCheckBox>
#include <QImage>
#include <QPixmap>

#include <cstdio>
#include <cstdlib>

using namespace AetherSDR;

static int g_failures = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_failures; } } while (0)

static int count(const QImage& img, bool (*pred)(QRgb))
{
    int n = 0;
    for (int y = 0; y < img.height(); ++y)
        for (int x = 0; x < img.width(); ++x)
            if (pred(img.pixel(x, y))) ++n;
    return n;
}

static QImage render(bool checked)
{
    auto* cb = new QCheckBox(QStringLiteral("Enable Stream Out"));
    ThemeManager::instance().applyStyleSheet(cb,
        "QCheckBox { color: {{color.text.primary}}; font-size: 12px; spacing: 8px; }"
        + ThemeManager::checkBoxIndicatorStyle());
    cb->setChecked(checked);
    cb->resize(200, 24);
    cb->show();
    QApplication::processEvents();
    const QImage img = cb->grab().toImage().convertToFormat(QImage::Format_ARGB32);
    delete cb;
    return img;
}

int main(int argc, char** argv)
{
    QApplication app(argc, argv);

    // The resource the :checked rule points at must exist.
    CHECK(!QPixmap(QStringLiteral(":/images/checkmark.png")).isNull());

    const QImage off = render(false);
    const QImage on  = render(true);
    CHECK(!off.isNull() && !on.isNull());
    if (!off.isNull())
        off.save(QStringLiteral("checkbox_off.png"));
    if (!on.isNull())
        on.save(QStringLiteral("checkbox_on.png"));

    // Look only at the indicator area (left 20 px), not the label text.
    const QImage offBox = off.copy(0, 0, 20, off.height());
    const QImage onBox  = on.copy(0, 0, 20, on.height());

    // Unchecked: a visible box outline — a ring of light pixels around a
    // dark centre, so plenty of mid/light pixels but no accent fill.
    const int offLight = count(offBox, [](QRgb c) { return qGray(c) > 90; });
    CHECK(offLight >= 30);

    // Checked: white check-mark pixels on top of a filled box, and many
    // more non-dark pixels than the empty box had.
    const int onWhite = count(onBox, [](QRgb c) {
        return qRed(c) > 220 && qGreen(c) > 220 && qBlue(c) > 220; });
    const int onLight = count(onBox, [](QRgb c) { return qGray(c) > 90; });
    std::printf("off light=%d  on light=%d  on white=%d\n", offLight, onLight, onWhite);
    CHECK(onWhite >= 12);
    CHECK(onLight > offLight + 40);

    if (g_failures) {
        std::fprintf(stderr, "%d failure(s)\n", g_failures);
        return EXIT_FAILURE;
    }
    std::printf("checkbox_style_test: all checks passed\n");
    return EXIT_SUCCESS;
}
