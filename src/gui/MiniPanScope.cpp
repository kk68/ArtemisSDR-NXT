#include "gui/MiniPanScope.h"

#include "gui/MiniPanReslice.h"
#include "gui/SliceColorManager.h"
#include "gui/SliceLabel.h"
#include "core/ThemeManager.h"

#include <QFont>
#include <QFontMetricsF>
#include <QImage>
#include <QPainter>
#include <QStringList>
#include <algorithm>
#include <cmath>

namespace AetherSDR {
namespace {
// Keep the receive filter visible as a guide without masking the narrow
// waterfall detail that MINI exists to magnify.
constexpr int kPassbandAlpha = 26;
constexpr int kHairlineAlpha = 150;
}

MiniPanScope::MiniPanScope(QWidget* parent) : QWidget(parent)
{
    setAttribute(Qt::WA_OpaquePaintEvent, true);
    setMinimumHeight(90);
    setAccessibleName(tr("Mini waterfall"));
    setAccessibleDescription(tr("Rolling narrow waterfall centred on the active VFO's receive passband, with the passband shaded and carrier marked."));
    auto& tm = ThemeManager::instance();
    tm.declareWidgetTokens(this, QStringList{
        "color.background.spectrum", "color.slice.a", "color.accent",
        "color.text.secondary", "color.text.primary",
    });
    connect(&tm, &ThemeManager::themeChanged, this, qOverload<>(&QWidget::update));
    connect(&SliceColorManager::instance(), &SliceColorManager::colorsChanged,
            this, qOverload<>(&QWidget::update));
}

void MiniPanScope::updateSpectrum(const QVector<float>& binsDbm)
{
    if (binsDbm.isEmpty()) {
        m_history.clear();
        m_historyNext = 0;
        m_historyCount = 0;
        update();
        return;
    }
    if (m_history.size() != kHistoryRows
        || (!m_history.isEmpty() && m_history.first().size() != binsDbm.size())) {
        m_history = QVector<QVector<quint8>>(kHistoryRows,
                                             QVector<quint8>(binsDbm.size()));
        m_historyNext = 0;
        m_historyCount = 0;
    }
    QVector<float> sorted = binsDbm;
    std::sort(sorted.begin(), sorted.end());
    const float noise = sorted[sorted.size() / 4];
    const qsizetype peakIndex = (std::max)(qsizetype{0}, sorted.size() - 2);
    const float peak = sorted[peakIndex];
    const float targetMin = noise - 5.0f;
    const float targetMax = (std::max)(peak + 5.0f, targetMin + 35.0f);
    if (m_historyCount == 0) {
        m_minDbm = targetMin;
        m_maxDbm = targetMax;
    } else {
        m_minDbm += (targetMin - m_minDbm) * 0.20f;
        const float factor = targetMax > m_maxDbm ? 0.70f : 0.15f;
        m_maxDbm += (targetMax - m_maxDbm) * factor;
    }
    QVector<quint8>& row = m_history[m_historyNext];
    const float range = (std::max)(1.0f, m_maxDbm - m_minDbm);
    for (int i = 0; i < binsDbm.size(); ++i) {
        const float level = std::clamp((binsDbm[i] - m_minDbm) / range,
                                       0.0f, 1.0f);
        row[i] = static_cast<quint8>(std::lround(level * 255.0f));
    }
    m_historyNext = (m_historyNext + 1) % kHistoryRows;
    m_historyCount = std::min(m_historyCount + 1, kHistoryRows);
    update();
}

void MiniPanScope::updateWaterfallLevels(const QVector<quint8>& levels)
{
    if (levels.isEmpty()) {
        updateSpectrum({});
        return;
    }
    if (m_history.size() != kHistoryRows
        || (!m_history.isEmpty() && m_history.first().size() != levels.size())) {
        m_history = QVector<QVector<quint8>>(kHistoryRows,
                                             QVector<quint8>(levels.size()));
        m_historyNext = 0;
        m_historyCount = 0;
    }
    QVector<quint8>& row = m_history[m_historyNext];
    row = MiniPan::boostSignalLevels(levels,
                                     static_cast<float>(m_signalBrightness));
    m_historyNext = (m_historyNext + 1) % kHistoryRows;
    m_historyCount = std::min(m_historyCount + 1, kHistoryRows);
    update();
}

void MiniPanScope::setDbmRange(float minDbm, float maxDbm)
{
    if (!qFuzzyCompare(m_minDbm, minDbm) || !qFuzzyCompare(m_maxDbm, maxDbm)) {
        m_minDbm = minDbm;
        m_maxDbm = maxDbm;
    }
}

void MiniPanScope::setWaterfallPalette(const QVector<QRgb>& palette)
{
    if (palette.size() == 256 && m_palette != palette) {
        m_palette = palette;
        update();
    }
}

void MiniPanScope::setSpanKHz(double kHz)
{
    if (kHz > 0.0 && !qFuzzyCompare(m_spanKHz, kHz)) {
        m_spanKHz = kHz;
        update();
    }
}

void MiniPanScope::setSignalBrightness(double gain)
{
    if (gain >= 1.0 && !qFuzzyCompare(m_signalBrightness, gain)) {
        m_signalBrightness = gain;
        // Retained rows already contain their previous contrast transfer. Clear
        // them so the newly selected level takes effect consistently at once.
        m_history.clear();
        m_historyNext = 0;
        m_historyCount = 0;
        update();
    }
}

void MiniPanScope::setVfoMhz(double mhz)
{
    if (!qFuzzyCompare(m_vfoMhz, mhz)) {
        m_vfoMhz = mhz;
        update();
    }
}

QString MiniPanScope::readoutText() const
{
    return m_vfoMhz > 0.0 ? QString::number(m_vfoMhz, 'f', 6)
                          : QStringLiteral("—.———");
}

void MiniPanScope::setPassbandHz(int lowHz, int highHz)
{
    m_pbLoHz = lowHz;
    m_pbHiHz = highHz;
    update();
}

void MiniPanScope::setSliceId(int sliceId, const QString& perClientLetter)
{
    if (m_sliceId == sliceId && m_sliceLetter == perClientLetter) return;
    m_sliceId = sliceId;
    m_sliceLetter = perClientLetter;
    update();
}

void MiniPanScope::paintEvent(QPaintEvent*)
{
    auto& tm = ThemeManager::instance();
    const auto tinted = [&tm, this](const char* token, int alpha) {
        QColor color = tm.color(this, QLatin1String(token));
        color.setAlpha(alpha);
        return color;
    };
    QPainter painter(this);
    painter.fillRect(rect(), tm.color(this, QStringLiteral("color.background.spectrum")));
    const int w = width();
    const int h = height();

    if (m_historyCount > 0 && !m_history.isEmpty() && m_palette.size() == 256) {
        const int sourceWidth = m_history.first().size();
        // Keep the source image at a constant height from the first frame.
        // Scaling a 1-, 2-, 3-... row image to the applet height caused every
        // previously painted row to move on each update, perceived as severe
        // flicker.  The main waterfall likewise has a fixed backing image and
        // advances by exactly one row per frame.
        QImage waterfall(sourceWidth, kHistoryRows, QImage::Format_ARGB32);
        waterfall.fill(m_palette[0]);
        for (int y = 0; y < m_historyCount; ++y) {
            const int historyIndex = (m_historyNext - 1 - y + kHistoryRows)
                                     % kHistoryRows;
            QRgb* pixels = reinterpret_cast<QRgb*>(waterfall.scanLine(y));
            const QVector<quint8>& levels = m_history[historyIndex];
            for (int x = 0; x < sourceWidth; ++x) {
                pixels[x] = m_palette[levels[x]];
            }
        }
        painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
        painter.drawImage(rect(), waterfall);
    }

    const double halfHz = m_spanKHz * 1000.0 / 2.0;
    const double carrierOffHz = -MiniPan::passbandCenterOffsetHz(m_pbLoHz, m_pbHiHz);
    const auto xOf = [w, halfHz](double offsetHz) {
        return w * 0.5 + (offsetHz / halfHz) * (w * 0.5);
    };
    const auto xOfCarrierRelative = [&xOf, carrierOffHz](double offsetHz) {
        return xOf(offsetHz + carrierOffHz);
    };
    if (m_pbHiHz > m_pbLoHz) {
        const double x0 = std::clamp(xOfCarrierRelative(m_pbLoHz), 0.0,
                                     static_cast<double>(w));
        const double x1 = std::clamp(xOfCarrierRelative(m_pbHiHz), 0.0,
                                     static_cast<double>(w));
        const int colourIdx = SliceLabel::displayColorIndex(m_sliceId, m_sliceLetter);
        QColor passband = SliceColorManager::instance().activeColor(colourIdx);
        passband.setAlpha(kPassbandAlpha);
        painter.fillRect(QRectF(x0, 0, x1 - x0, h), passband);
    }
    if (std::abs(carrierOffHz) <= halfHz) {
        painter.setPen(tinted("color.accent", kHairlineAlpha));
        const double x = xOf(carrierOffHz);
        painter.drawLine(QPointF(x, 0), QPointF(x, h));
    }

    QFont spanFont = painter.font();
    spanFont.setPointSizeF(9.0);
    QFont frequencyFont = painter.font();
    frequencyFont.setPointSizeF(12.0);
    frequencyFont.setBold(true);
    const QFontMetricsF spanMetrics(spanFont);
    const QFontMetricsF frequencyMetrics(frequencyFont);
    const double rowHeight = (std::max)(spanMetrics.height(),
                                        frequencyMetrics.height()) + 2.0;
    const QString half = QString::number(m_spanKHz / 2.0, 'f', 1);
    const QString lowLabel = "-" + half + " kHz";
    const QString highLabel = half + " kHz";
    const QString frequency = readoutText();
    const double spanWidth = (std::max)(spanMetrics.horizontalAdvance(lowLabel),
                                        spanMetrics.horizontalAdvance(highLabel));
    if ((w - frequencyMetrics.horizontalAdvance(frequency)) / 2.0 > spanWidth + 6.0) {
        painter.setFont(spanFont);
        painter.setPen(tm.color(this, QStringLiteral("color.text.secondary")));
        painter.drawText(QRectF(4, 1, w / 2.0 - 6, rowHeight),
                         Qt::AlignLeft | Qt::AlignVCenter, lowLabel);
        painter.drawText(QRectF(w / 2.0 + 2, 1, w / 2.0 - 6, rowHeight),
                         Qt::AlignRight | Qt::AlignVCenter, highLabel);
    }
    painter.setFont(frequencyFont);
    painter.setPen(tm.color(this, QStringLiteral("color.text.primary")));
    painter.drawText(QRectF(0, 1, w, rowHeight),
                     Qt::AlignHCenter | Qt::AlignVCenter, frequency);
}

} // namespace AetherSDR
