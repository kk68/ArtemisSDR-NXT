#pragma once

// Mini-pan re-slice: take one main-pan FFT frame and cut a narrow window out of
// it around the followed VFO's passband (see passbandCenterOffsetHz below).
//
// This is the whole mini-pan data path. There is no dedicated radio pan and no
// slice — the applet is a VIEW of bins the main pan is already streaming, so
// opening it costs the radio nothing (no pan slot, nothing to leak on quit, no
// phantom slice). Spectrum trace resolution follows the main pan's FFT feed.
// The waterfall crop uses SpectrumWidget's latest analyzer-native palette row,
// so a narrow MINI window does not inherit the main pane's display-pixel
// downsampling.
//
// Kept as a free function over plain values so the mapping can be unit-tested
// without a MainWindow, a radio, or a widget.

#include <QVector>
#include <QtTypes>

#include <algorithm>
#include <cmath>

namespace AetherSDR::MiniPan {

// `bins` spans [panLoMhz, panLoMhz + panBwMhz] linearly, bins.first() at the low
// edge. Returns `outCount` samples spanning [wantLoMhz, wantLoMhz + wantBwMhz].
//
// Samples that fall outside the source pan return `floorDbm` rather than the
// nearest edge bin: padding keeps the output's frequency axis honest, where
// clamping would smear the edge value across the gap and put a signal at a
// frequency it is not on.
//
// Interpolates linearly between adjacent source bins — when the main pan is
// narrow the window is upsampled, and nearest-neighbour stair-steps visibly on
// a filled trace.
inline QVector<float> resliceWindow(const QVector<float>& bins,
                                    double panLoMhz, double panBwMhz,
                                    double wantLoMhz, double wantBwMhz,
                                    int outCount, float floorDbm)
{
    if (bins.size() < 2 || panBwMhz <= 0.0 || wantBwMhz <= 0.0 || outCount < 2)
        return {};

    const int n = bins.size();
    QVector<float> out(outCount);
    for (int i = 0; i < outCount; ++i) {
        const double mhz = wantLoMhz + (wantBwMhz * i) / (outCount - 1);
        const double pos = (mhz - panLoMhz) / panBwMhz * (n - 1);
        if (pos < 0.0 || pos > n - 1) {
            out[i] = floorDbm;
            continue;
        }
        const int    i0 = static_cast<int>(pos);
        const int    i1 = std::min(i0 + 1, n - 1);
        const double f  = pos - i0;
        out[i] = static_cast<float>(bins[i0] * (1.0 - f) + bins[i1] * f);
    }
    return out;
}

// Palette indices are already the final output of the main waterfall's level
// transfer.  They are categorical display values, not scalar dBm samples, so
// interpolating between adjacent indices invents colours and visibly softens
// every edge.  Pick the nearest native column instead; QPainter then keeps the
// same nearest-neighbour contract when the retained row reaches the widget.
inline QVector<quint8> reslicePaletteLevels(const QVector<quint8>& levels,
                                            double sourceLoMhz,
                                            double sourceBwMhz,
                                            double wantLoMhz,
                                            double wantBwMhz,
                                            int outCount,
                                            quint8 floorLevel = 0)
{
    if (levels.size() < 2 || sourceBwMhz <= 0.0 || wantBwMhz <= 0.0
        || outCount < 2) {
        return {};
    }

    const int count = levels.size();
    QVector<quint8> out(outCount);
    for (int i = 0; i < outCount; ++i) {
        const double mhz = wantLoMhz + (wantBwMhz * i) / (outCount - 1);
        const double pos = (mhz - sourceLoMhz) / sourceBwMhz * (count - 1);
        if (pos < 0.0 || pos > count - 1) {
            out[i] = floorLevel;
            continue;
        }
        const int sourceIndex = std::clamp(
            static_cast<int>(pos + 0.5), 0, count - 1);
        out[i] = levels[sourceIndex];
    }
    return out;
}

// Increase contrast above a row's background without lifting the background
// itself.  A flat palette-index offset makes MINI's dark floor glow along with
// the wanted signal; this knee transfer leaves every value at or below the
// median background estimate byte-for-byte unchanged and expands only the
// signal excursion above it.  A small knee above the median rejects normal
// noise-floor sparkle before applying the extra contrast.
inline QVector<quint8> boostSignalLevels(const QVector<quint8>& levels,
                                         float gain = 1.75f)
{
    if (levels.isEmpty() || gain <= 1.0f) {
        return levels;
    }

    QVector<quint8> sorted = levels;
    std::sort(sorted.begin(), sorted.end());
    constexpr int kSignalKnee = 4;
    const int background = sorted[sorted.size() / 2];
    const int threshold = std::min(255, background + kSignalKnee);

    QVector<quint8> boosted = levels;
    for (qsizetype index = 0; index < boosted.size(); ++index) {
        const int value = levels[index];
        if (value <= threshold) {
            continue;
        }
        const int lifted = threshold + static_cast<int>(
            std::lround((value - threshold) * gain));
        boosted[index] = static_cast<quint8>(std::min(255, lifted));
    }
    return boosted;
}

// Output width for the re-sliced trace. Enough to render smoothly at any applet
// width; a wide main pan simply repeats its few in-range bins across it.
inline constexpr int kResliceOutputBins = 512;

// Offset of the passband centre from the VFO carrier, in Hz, given the slice's
// filter edges (Hz offsets from the carrier, e.g. USB 100..2800 → +1450).
//
// The mini-pan centres its window HERE, not on the carrier. On a single-sideband
// mode the carrier sits at the edge of the passband, so a carrier-centred view
// pushed the whole received signal into one half of an already narrow scope and
// wasted the other half on the sideband that is filtered out. Centring on the
// passband puts what the operator is actually listening to in the middle, which
// is what a tuning aid is for. Symmetric modes (AM/FM, and CW filters that
// straddle the carrier) give 0 and are unaffected.
//
// A hidden passband (hi <= lo — no slice, or filter edges not yet known) falls
// back to 0, i.e. the carrier, rather than inventing an offset.
//
// This lives here, next to the re-slice, because MainWindow uses it to pick the
// window it cuts and MiniPanScope uses it to place the carrier hairline and the
// passband wash. Two copies of this arithmetic would mean the trace and the
// chrome disagreeing about which frequency is in the middle.
inline double passbandCenterOffsetHz(int lowHz, int highHz)
{
    return highHz > lowHz ? (lowHz + highHz) / 2.0 : 0.0;
}

} // namespace AetherSDR::MiniPan
