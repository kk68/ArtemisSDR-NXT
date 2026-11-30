#include "gui/SpectrumPeakLabels.h"
#include "TestSettingsProfile.h"

#include <QApplication>
#include <QImage>
#include <QPainter>
#include <cmath>
#include <cstdio>

using namespace AetherSDR;

namespace {
int failures = 0;
void check(bool condition, const char* message)
{
    std::printf("%s: %s\n", condition ? "PASS" : "FAIL", message);
    if (!condition) ++failures;
}
}

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("spectrum-peak-labels-test"));
    if (!profile.isValid()) {
        return 1;
    }
    QApplication app(argc, argv);
    SpectrumPeakLabelOverlay overlay;
    overlay.resize(200, 140);
    overlay.setAgcGuides(45, -90, true, 95, -110, true);
    const auto strokePixels = [&](int centerY) {
        QImage image(overlay.size(), QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        overlay.render(&image);
        int pixels = 0;
        for (int y = centerY - 5; y <= centerY + 5; ++y) {
            for (int x = 120; x < 190; ++x) {
                if (qAlpha(image.pixel(x, y)) > 80) {
                    ++pixels;
                }
            }
        }
        return pixels;
    };
    overlay.setGuideLineWidths(1.8, 0.5, 0.5);
    const int thinG = strokePixels(45);
    const int thinH = strokePixels(95);
    overlay.setGuideLineWidths(1.8, 5.0, 0.5);
    check(strokePixels(45) > thinG * 2, "G width increases rendered stroke thickness");
    check(strokePixels(95) == thinH, "G width leaves H stroke unchanged");
    overlay.setGuideLineWidths(1.8, 5.0, 5.0);
    check(strokePixels(95) > thinH * 2, "H width independently increases stroke thickness");
    overlay.setAgcGuides(45, -90, false, 95, -110, false);
    overlay.setNoiseFloorGuide(65, -120, true);
    overlay.setGuideLineWidths(0.5, 1.4, 1.4);
    const int thinNoise = strokePixels(65);
    overlay.setGuideLineWidths(5.0, 1.4, 1.4);
    check(strokePixels(65) > thinNoise, "noise width changes the rendered guide and halo");
    overlay.setAgcGuides(45, -90, true, 95, -110, true);
    overlay.setGuideLineWidths(3.0, 3.0, 3.0);
    const auto render = [&] {
        QImage image(overlay.size(), QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        overlay.render(&image);
        return image;
    };
    const QImage themed = render();
    overlay.setGuideLineColors(Qt::blue, Qt::red, Qt::green);
    const QImage colored = render();
    const auto containsColor = [&](int centerY, const QColor& color) {
        for (int y = centerY - 2; y <= centerY + 2; ++y) {
            for (int x = 120; x < 190; ++x) {
                if (colored.pixelColor(x, y) == color) {
                    return true;
                }
            }
        }
        return false;
    };
    check(containsColor(45, Qt::red) && containsColor(95, Qt::green)
              && containsColor(65, Qt::blue),
          "G, H and noise guides render their independent selected colors");
    overlay.setGuideLineColors({}, {}, {});
    check(render() == themed, "clearing color overrides restores theme rendering");
    const QVector<float> levels{
        -130, -128, -90, -112, -118,
        -120, -75, -76, -77, -119,
        -115, -82, -116, -127, -130,
    };
    const auto peaks = selectStrongestSpectrumPeaks(levels, 2, 3, -110.0f, 1.5f);
    check(peaks.size() == 2, "returns the requested number of valid peaks");
    check(peaks.size() == 2 && peaks[0].index == 6 && peaks[1].index == 11,
          "returns strongest separated maxima in screen order");
    check(peaks.size() == 2 && std::abs(peaks[0].levelDbm + 75.0f) < 0.01f,
          "preserves the displayed dBm value");

    const QVector<float> grass{-120, -119.2f, -120, -119.1f, -120};
    check(selectStrongestSpectrumPeaks(grass, 10, 2, -130.0f, 1.5f).isEmpty(),
          "rejects low-prominence noise grass");
    check(selectStrongestSpectrumPeaks(levels, 0, 3, -130.0f, 0.0f).isEmpty(),
          "zero labels disables detection");

    const QVector<float> ramp{-100.0f, -80.0f, -60.0f};
    const auto enlarged = resampleSpectrumForPeakLabels(ramp, 5);
    check(enlarged == QVector<float>({-100.0f, -90.0f, -80.0f, -70.0f, -60.0f}),
          "peak-label resampling uses stable linear interpolation");

    const QVector<float> narrow{-100.0f, -20.0f, -100.0f, -100.0f, -100.0f};
    const auto reduced = resampleSpectrumForPeakLabels(narrow, 3);
    check(reduced == QVector<float>({-100.0f, -100.0f, -100.0f}),
          "peak-label reduction samples instead of moving bucket maxima");

    const QVector<float> viewportSource{-10.0f, -100.0f, -90.0f, -80.0f, -20.0f};
    const auto centerHalf = resampleSpectrumForPeakLabels(
        viewportSource, 3, 0.5, 0.0, -200.0f);
    check(centerHalf == QVector<float>({-100.0f, -90.0f, -80.0f}),
          "zoomed labels include only bins inside the visible viewport");

    const auto wider = resampleSpectrumForPeakLabels(
        viewportSource, 5, 2.0, 0.0, -200.0f);
    check(wider.front() == -200.0f && wider.back() == -200.0f,
          "uncovered viewport edges cannot become peak candidates");

    const QVector<float> closeStrongPeaks{
        -120.0f, -50.0f, -120.0f, -51.0f, -120.0f,
        -120.0f, -80.0f, -120.0f,
    };
    const auto literalTopTwo = selectStrongestSpectrumPeaks(
        closeStrongPeaks, 2, 1, -110.0f, 1.5f);
    check(literalTopTwo.size() == 2
              && literalTopTwo[0].index == 1
              && literalTopTwo[1].index == 3,
          "highest N does not replace a nearby strong peak with a lower one");

    return failures == 0 ? 0 : 1;
}
