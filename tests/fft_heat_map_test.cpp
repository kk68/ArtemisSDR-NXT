#include "gui/FftHeatMap.h"

#include <QCoreApplication>
#include <iostream>
#include <limits>

using namespace AetherSDR;

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    int failures = 0;
    const auto check = [&failures](bool ok, const char* message) {
        std::cout << (ok ? "[ OK ] " : "[FAIL] ") << message << '\n';
        if (!ok) ++failures;
    };

    const QVector<FftHeatMap::Stop> stops = FftHeatMap::parseStops(
        QStringLiteral("-120:0000FF;-60:FF0000;-90:00FF00"));
    check(stops.size() == 3 && stops[0].dbm == -60.0f
              && stops[1].dbm == -90.0f && stops[2].dbm == -120.0f,
          "sorts editable heat stops from strongest to weakest dBm");
    check(FftHeatMap::heatColorDbm(stops, -60.0f) == QColor("#ff0000"),
          "pins an exact operator color to its absolute dBm level");
    const QColor midpoint = FftHeatMap::heatColorDbm(stops, -75.0f);
    check(midpoint.red() >= 126 && midpoint.red() <= 129
              && midpoint.green() >= 126 && midpoint.green() <= 129,
          "interpolates colors between adjacent absolute dBm stops");
    check(FftHeatMap::parseStops(QStringLiteral("bad")).size() == 7,
          "falls back to the complete Artemis table for malformed input");
    check(FftHeatMap::serializeStops(stops)
              == QStringLiteral("-60:FF0000;-90:00FF00;-120:0000FF"),
          "persists a normalized portable dBm-to-color specification");
    using FftHeatMap::Anchor;
    Anchor anchor{Anchor::Auto, -140.0, -120.0};
    const auto shifted = FftHeatMap::effectiveStops(stops, anchor, -140.0);
    check(shifted[0].dbm == -80.0f && shifted[2].dbm == -140.0f,
          "Auto preserves floor offsets on a radio with a 20 dB lower floor");
    check(FftHeatMap::heatColorDbm(stops, -75.0f)
              == FftHeatMap::heatColorDbm(shifted, -95.0f),
          "equal distance above two radio floors produces the identical colour");
    anchor.mode = Anchor::Manual;
    check(FftHeatMap::effectiveStops(stops, anchor, -90.0)[0].dbm == -80.0f,
          "Manual ignores changing live noise");
    anchor.mode = Anchor::Absolute;
    check(FftHeatMap::effectiveStops(stops, anchor, -90.0)[0].dbm == -60.0f,
          "Absolute preserves legacy colours exactly");
    anchor.mode = Anchor::Auto;
    check(anchor.offset(-1000.0) == -20.0
              && anchor.offset(std::numeric_limits<double>::quiet_NaN()) == -20.0,
          "missing or invalid live floor uses the saved manual fallback");
    check(Anchor::fromJson({}).mode == Anchor::Absolute,
          "old profiles without anchor data remain Absolute");
    check(Anchor::fromJson({{"mode", "garbage"}, {"manualFloor", 5000.0}}).manualFloor == -135.0,
          "invalid saved anchor is bounded and defaults safely");
    check(Anchor::fromJson(anchor.toJson()).toJson() == anchor.toJson(),
          "anchor JSON preserves mode and floor references without live state");
    const auto fractional = FftHeatMap::parseStops(QStringLiteral("-105.5:FF0000;-130.5:00FF00"));
    check(FftHeatMap::parseStops(FftHeatMap::serializeStops(fractional))[0].dbm == -105.5f,
          "fractional floor offsets survive save and load");
    FftHeatMap::FloorTracker slow, fast;
    slow.observe(-140.0, 0.0); fast.observe(-140.0, 0.0);
    for (int i = 0; i < 10; ++i) { slow.observe(-120.0, 0.1); }
    for (int i = 0; i < 100; ++i) { fast.observe(-120.0, 0.01); }
    check(std::abs(slow.value() - fast.value()) < 1.e-6,
          "Auto smoothing is independent of FFT frame rate");
    const double before = slow.value();
    slow.observe(-1000.0, 1.0);
    check(slow.value() == before, "invalid samples never pollute the floor tracker");
    slow.reset(); slow.observe(-155.0, 0.0);
    check(slow.value() == -155.0, "source changes reacquire without old-radio floor carryover");
    return failures == 0 ? 0 : 1;
}
