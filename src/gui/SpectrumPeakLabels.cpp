#include "SpectrumPeakLabels.h"

#include "core/ThemeManager.h"

#include <QFontMetrics>
#include <QPainter>
#include <algorithm>
#include <cmath>

namespace AetherSDR {

QVector<float> resampleSpectrumForPeakLabels(
    const QVector<float>& levels,
    int targetPoints,
    double sourceScale,
    double sourceOffset,
    float outsideLevel)
{
    if (levels.isEmpty() || targetPoints <= 0) return {};
    if (levels.size() == 1 || targetPoints == 1) {
        return QVector<float>(targetPoints, levels.constFirst());
    }

    QVector<float> sampled(targetPoints);
    const double sourceLast = static_cast<double>(levels.size() - 1);
    const double targetLast = static_cast<double>(targetPoints - 1);
    for (int x = 0; x < targetPoints; ++x) {
        const double displayUnit = static_cast<double>(x) / targetLast;
        const double sourceUnit = 0.5 + sourceOffset
            + (displayUnit - 0.5) * sourceScale;
        if (sourceUnit < 0.0 || sourceUnit > 1.0) {
            sampled[x] = outsideLevel;
            continue;
        }
        const double sourcePosition = sourceUnit * sourceLast;
        const int left = static_cast<int>(std::floor(sourcePosition));
        const int right = std::min(left + 1, static_cast<int>(levels.size()) - 1);
        const float fraction = static_cast<float>(sourcePosition - left);
        sampled[x] = levels[left] + (levels[right] - levels[left]) * fraction;
    }
    return sampled;
}

QVector<SpectrumPeak> selectStrongestSpectrumPeaks(
    const QVector<float>& levels,
    int count,
    int minimumSpacing,
    float minimumLevelDbm,
    float minimumProminenceDb)
{
    QVector<SpectrumPeak> candidates;
    QVector<SpectrumPeak> selected;
    if (count <= 0 || levels.size() < 3) {
        return selected;
    }

    const int radius = std::max(2, minimumSpacing / 2);
    for (int i = 1; i < levels.size() - 1; ++i) {
        const float level = levels[i];
        if (!std::isfinite(level) || level < minimumLevelDbm
            || level < levels[i - 1] || level <= levels[i + 1]) {
            continue;
        }

        float leftValley = level;
        float rightValley = level;
        const int lo = std::max(0, i - radius);
        const int hi = std::min(static_cast<int>(levels.size()) - 1, i + radius);
        for (int j = lo; j < i; ++j) {
            if (std::isfinite(levels[j])) leftValley = std::min(leftValley, levels[j]);
        }
        for (int j = i + 1; j <= hi; ++j) {
            if (std::isfinite(levels[j])) rightValley = std::min(rightValley, levels[j]);
        }
        if (level - std::max(leftValley, rightValley) >= minimumProminenceDb) {
            candidates.append({i, level});
        }
    }

    std::sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) {
        return a.levelDbm > b.levelDbm;
    });
    const int spacing = std::max(1, minimumSpacing);
    for (const SpectrumPeak& candidate : std::as_const(candidates)) {
        bool overlaps = false;
        for (const SpectrumPeak& prior : std::as_const(selected)) {
            if (std::abs(candidate.index - prior.index) < spacing) {
                overlaps = true;
                break;
            }
        }
        if (!overlaps) {
            selected.append(candidate);
            if (selected.size() >= count) break;
        }
    }
    std::sort(selected.begin(), selected.end(), [](const auto& a, const auto& b) {
        return a.index < b.index;
    });
    return selected;
}

SpectrumPeakLabelOverlay::SpectrumPeakLabelOverlay(QWidget* parent)
    : QWidget(parent)
{
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_NoSystemBackground);
    setFocusPolicy(Qt::NoFocus);
}

void SpectrumPeakLabelOverlay::setGuideLineColors(
    const QColor& noise, const QColor& threshold, const QColor& hang)
{
    m_noiseColor = noise;
    m_thresholdColor = threshold;
    m_hangColor = hang;
    update();
}

void SpectrumPeakLabelOverlay::setGuideLineWidths(double noise, double threshold, double hang)
{
    const auto bounded = [](double value, double fallback) {
        return std::isfinite(value) ? std::clamp(value, 0.5, 5.0) : fallback;
    };
    m_noiseWidth = bounded(noise, 1.8);
    m_thresholdWidth = bounded(threshold, 1.4);
    m_hangWidth = bounded(hang, 1.4);
    update();
}

void SpectrumPeakLabelOverlay::setLabels(const QVector<Label>& labels)
{
    // Coordinates must remain attached to the peak that actually won this
    // frame. Cross-frame position easing can make a newly selected label fly
    // over an unrelated, lower signal and visually falsify the ranking.
    m_labels = labels;
    setVisible(!m_labels.isEmpty() || m_noiseFloorVisible || m_agcThresholdVisible
               || m_agcHangVisible);
    update();
}

void SpectrumPeakLabelOverlay::setNoiseFloorGuide(float y,
                                                  float levelDbm,
                                                  bool visible)
{
    m_noiseFloorY = y;
    m_noiseFloorDbm = levelDbm;
    m_noiseFloorVisible = visible && std::isfinite(y)
        && std::isfinite(levelDbm);
    setVisible(!m_labels.isEmpty() || m_noiseFloorVisible || m_agcThresholdVisible
               || m_agcHangVisible);
    update();
}

void SpectrumPeakLabelOverlay::setAgcGuides(float thresholdY, float thresholdDbm,
                                             bool thresholdVisible,
                                             float hangY, float hangDbm,
                                             bool hangVisible)
{
    m_agcThresholdY = thresholdY;
    m_agcThresholdDbm = thresholdDbm;
    m_agcHangY = hangY;
    m_agcHangDbm = hangDbm;
    m_agcThresholdVisible = thresholdVisible && std::isfinite(thresholdY)
        && std::isfinite(thresholdDbm);
    m_agcHangVisible = hangVisible && std::isfinite(hangY)
        && std::isfinite(hangDbm);
    setVisible(!m_labels.isEmpty() || m_noiseFloorVisible || m_agcThresholdVisible
               || m_agcHangVisible);
    update();
}

void SpectrumPeakLabelOverlay::paintEvent(QPaintEvent*)
{
    if (m_labels.isEmpty() && !m_noiseFloorVisible && !m_agcThresholdVisible
        && !m_agcHangVisible) return;

    auto& theme = ThemeManager::instance();
    const QColor marker = theme.color(this, "color.spectrum.peakHold");
    const QColor noiseGuide = m_noiseColor.isValid() ? m_noiseColor
        : theme.color(this, "color.spectrum.noiseFloorGuide");
    const QColor thresholdGuide = m_thresholdColor.isValid() ? m_thresholdColor
        : theme.color(this, "color.spectrum.agcThresholdGuide");
    const QColor hangGuide = m_hangColor.isValid() ? m_hangColor
        : theme.color(this, "color.spectrum.agcHangGuide");
    const QColor text = theme.color(this, "color.text.primary");
    QColor badge = theme.color(this, "color.background.0");
    badge.setAlpha(210);

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    QFont font = painter.font();
    font.setPixelSize(11);
    font.setBold(true);
    painter.setFont(font);
    const QFontMetrics metrics(font);

    const auto drawAgcGuide = [&](float guideY, float dbm, const QString& tag,
                                  const QColor& color, double lineWidth) {
        const qreal y = std::floor(guideY) + 0.5;
        QPen pen(color, lineWidth);
        pen.setCosmetic(true);
        pen.setStyle(Qt::DashLine);
        painter.setPen(pen);
        painter.drawLine(QPointF(0, y), QPointF(width(), y));
        const QString value = QStringLiteral("%1 %2").arg(tag).arg(dbm, 0, 'f', 1);
        painter.drawText(QPointF(7, std::max<qreal>(metrics.ascent() + 2, y - 3)), value);
    };
    if (m_agcThresholdVisible)
        drawAgcGuide(m_agcThresholdY, m_agcThresholdDbm, QStringLiteral("-G"), thresholdGuide, m_thresholdWidth);
    if (m_agcHangVisible)
        drawAgcGuide(m_agcHangY, m_agcHangDbm, QStringLiteral("-H"), hangGuide, m_hangWidth);

    if (m_noiseFloorVisible) {
        const qreal y = std::floor(m_noiseFloorY) + 0.5;
        QColor halo(0x05, 0x0a, 0x10, 210);
        QPen haloPen(halo, m_noiseWidth + 2.0);
        QPen guidePen(noiseGuide, m_noiseWidth);
        haloPen.setCosmetic(true);
        guidePen.setCosmetic(true);
        for (int x = 0; x < width(); x += 9) {
            const int end = std::min(width(), x + 6);
            painter.setPen(haloPen);
            painter.drawLine(QPointF(x, y), QPointF(end, y));
            painter.setPen(guidePen);
            painter.drawLine(QPointF(x, y), QPointF(end, y));
        }

        const QString value = QString::number(m_noiseFloorDbm, 'f', 1);
        const int badgeWidth = metrics.horizontalAdvance(value) + 13;
        const int badgeHeight = metrics.height() + 4;
        const int badgeY = std::clamp(
            qRound(y) - badgeHeight / 2, 2,
            std::max(2, height() - badgeHeight - 2));
        const QRect badgeRect(4, badgeY, badgeWidth, badgeHeight);
        QColor badgeFill = theme.color(this, "color.background.0");
        badgeFill.setAlpha(225);
        painter.setPen(QPen(QColor(0xd4, 0xe6, 0xff, 160), 1.0));
        painter.setBrush(badgeFill);
        painter.drawRect(badgeRect);
        painter.fillRect(QRect(badgeRect.left(), badgeRect.top(), 3,
                               badgeRect.height()), noiseGuide);
        painter.setPen(noiseGuide);
        painter.drawText(badgeRect.adjusted(7, 2, -3, -2),
                         Qt::AlignLeft | Qt::AlignVCenter, value);
    }

    QPen markerPen(marker, 1.4);
    markerPen.setCosmetic(true);
    for (const Label& label : std::as_const(m_labels)) {
        const QPointF peak = label.peak;
        painter.setPen(markerPen);
        painter.setBrush(Qt::NoBrush);
        painter.drawEllipse(peak, 4.0, 4.0);

        const QString value = QString::number(label.levelDbm, 'f', 1);
        const int textWidth = metrics.horizontalAdvance(value);
        const int badgeWidth = textWidth + 8;
        const int badgeHeight = metrics.height() + 4;
        int x = qRound(peak.x()) + 7;
        if (x + badgeWidth > width() - 2) x = qRound(peak.x()) - badgeWidth - 7;
        x = std::clamp(x, 2, std::max(2, width() - badgeWidth - 2));
        int y = qRound(peak.y()) - badgeHeight / 2;
        y = std::clamp(y, 2, std::max(2, height() - badgeHeight - 2));
        const QRect badgeRect(x, y, badgeWidth, badgeHeight);
        painter.setPen(Qt::NoPen);
        painter.setBrush(badge);
        painter.drawRoundedRect(badgeRect, 3.0, 3.0);
        painter.setPen(text);
        painter.drawText(badgeRect.adjusted(4, 2, -4, -2),
                         Qt::AlignLeft | Qt::AlignVCenter, value);
    }
}

} // namespace AetherSDR
