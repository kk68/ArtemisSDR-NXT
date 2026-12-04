#include "NetworkDiagnosticsDialog.h"
#include "ScopedChildWidget.h"
#include "core/AudioEngine.h"
#include "core/DigitalVoiceModeRegistry.h"
#include "core/LogManager.h"
#include "core/AppSettings.h"
#include "core/TciServer.h"   // self-guards on HAVE_WEBSOCKETS
#include "models/RadioModel.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>

#include <QComboBox>
#include <QDateTime>
#include <QFileInfo>
#include <QFont>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QCheckBox>
#include <QPainter>
#include <QPainterPath>
#include <QPlainTextEdit>
#include <QPersistentModelIndex>
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QScrollBar>
#include <QSet>
#include <QSignalBlocker>
#include <QStringList>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QFileDialog>
#include <QTextStream>
#include <QTime>
#include <QMenu>
#include <QColor>
#include <QJsonArray>
#include <QStandardPaths>
#include <functional>
#include <QSyntaxHighlighter>
#include <QTreeWidget>
#include <QStackedWidget>
#include <QSplitter>
#include <QAction>
#include <QKeySequence>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QHeaderView>
#include <QAbstractItemView>
#include <QTextCharFormat>
#include <QVBoxLayout>
#include "core/ThemeManager.h"

namespace AetherSDR {

// Shown wherever a figure is displayed that THIS transport cannot produce —
// latency on a stream with no round trip to time, delivery spacing before the
// first timing window has closed. Distinct from "0" on purpose: a measurement of
// nothing and the absence of a measurement are different claims about the link.
const QString kNotMeasuredOnLink = QStringLiteral("not measured on this link");

constexpr const char* kNetworkDiagnosticsStyle = R"(
QWidget {
    color: #aeb9cc;
    background: #07101c;
    font-size: 13px;
}
QLabel {
    background: transparent;
}
QFrame#DiagnosticsPanel {
    background: qlineargradient(x1:0,y1:0,x2:0,y2:1,
        stop:0 #111d2c, stop:1 #0a1421);
    border: 1px solid #233246;
    border-radius: 7px;
}
QTreeWidget#networkDiagnosticsNavigation {
    color: {{color.text.primary}};
    background: {{color.background.1}};
    border: 1px solid {{color.background.2}};
    border-radius: 7px;
    padding: 6px;
    outline: none;
}
QTreeWidget#networkDiagnosticsNavigation::branch {
    image: none;
    border-image: none;
    background: transparent;
}
QTreeWidget#networkDiagnosticsNavigation::item {
    min-height: 38px;
    padding: 3px 9px;
    border-radius: 5px;
}
QTreeWidget#networkDiagnosticsNavigation::item:selected {
    color: {{color.background.0}};
    background: {{color.accent.bright}};
}
QTreeWidget#networkDiagnosticsNavigation::item:hover:!selected {
    color: {{color.text.primary}};
    background: {{color.background.2}};
}
QLineEdit#networkDiagnosticsSearch {
    color: {{color.text.primary}};
    background: {{color.background.1}};
    border: 2px solid {{color.background.2}};
    border-radius: 7px;
    padding: 8px 11px;
    font-size: 13px;
}
QLineEdit#networkDiagnosticsSearch:focus {
    border-color: {{color.accent.bright}};
}
QLabel#networkDiagnosticsPageTitle {
    color: {{color.text.primary}};
    font-size: 20px;
    font-weight: 700;
}
QLabel#DiagnosticsPanelTitle {
    background: transparent;
    color: #8d99ad;
    font-size: 13px;
    font-weight: 700;
}
QPushButton {
    color: #aeb9cc;
    background: qlineargradient(x1:0,y1:0,x2:0,y2:1,
        stop:0 #142235, stop:1 #0b1625);
    border: 1px solid #26374e;
    border-radius: 7px;
    padding: 8px 16px;
    font-weight: 600;
}
QPushButton:hover {
    border-color: #3c526d;
    color: #d6dfeb;
}
QPushButton:checked {
    color: #d4deea;
    border-color: #54c768;
    background: #0d1c20;
}
QPushButton:disabled {
    color: #6e7a8d;
    border-color: #1d2a3c;
    background: #0b1522;
}
QComboBox {
    color: #aeb9cc;
    background: #0b1625;
    border: 1px solid #26374e;
    border-radius: 5px;
    padding: 6px 28px 6px 10px;
}
QComboBox:hover {
    border-color: #3c526d;
}
QComboBox::drop-down {
    border: none;
    width: 20px;
}
QComboBox QAbstractItemView {
    background: #0b1625;
    color: #aeb9cc;
    border: 1px solid #26374e;
    selection-background-color: #1b3650;
    selection-color: #d4deea;
}
QCheckBox {
    background: transparent;
    color: #aeb9cc;
    spacing: 9px;
}
QCheckBox::indicator {
    width: 16px;
    height: 16px;
    border-radius: 3px;
    border: 2px solid #aeb9cc;
    background: #0d1a18;
}
QCheckBox::indicator:checked {
    background: #5ebd69;
    border-color: #5ebd69;
    image: url(:/images/checkmark.png);
}
QPlainTextEdit,
QTableWidget {
    color: #c2ccdb;
    background: #050b13;
    border: 1px solid #233246;
    selection-background-color: #1b3650;
    font-family: "SF Mono", "Menlo", "Consolas", monospace;
    font-size: 12px;
}
QTableWidget {
    gridline-color: #233246;
}
QTableWidget::item {
    padding: 4px;
}
QTableWidget::item:alternate {
    background: #0b1625;
}
QHeaderView::section {
    background: #111d2c;
    color: #8d99ad;
    border: 1px solid #233246;
    padding: 5px;
    font-weight: 700;
}
QScrollArea,
QScrollArea > QWidget > QWidget {
    background: transparent;
    border: none;
}
QScrollBar:vertical {
    background: #07101c;
    width: 12px;
    margin: 8px 2px 8px 2px;
    border-radius: 6px;
}
QScrollBar::handle:vertical {
    background: #25364d;
    border-radius: 5px;
    min-height: 34px;
}
QScrollBar::add-line:vertical,
QScrollBar::sub-line:vertical {
    height: 0px;
}
)";

static QFrame* makeDiagnosticsPanel(const QString& title, QWidget* parent = nullptr)
{
    auto* frame = new QFrame(parent);
    frame->setObjectName(QStringLiteral("DiagnosticsPanel"));
    frame->setAttribute(Qt::WA_StyledBackground, true);

    auto* layout = new QVBoxLayout(frame);
    layout->setContentsMargins(8, 5, 8, 8);
    layout->setSpacing(4);

    auto* titleLabel = new QLabel(title, frame);
    titleLabel->setObjectName(QStringLiteral("DiagnosticsPanelTitle"));
    layout->addWidget(titleLabel);

    return frame;
}

static QVBoxLayout* diagnosticsPanelLayout(QFrame* panel)
{
    return qobject_cast<QVBoxLayout*>(panel ? panel->layout() : nullptr);
}

static void addDiagnosticsPanelContent(QFrame* panel, QLayout* content)
{
    if (auto* layout = diagnosticsPanelLayout(panel)) {
        layout->addLayout(content);
        layout->addStretch(1);
    }
}

class LogSyntaxHighlighter : public QSyntaxHighlighter {
public:
    explicit LogSyntaxHighlighter(QTextDocument* parent)
        : QSyntaxHighlighter(parent)
    {
        m_timeFormat.setForeground(QColor("#8d99ad"));
        m_debugFormat.setForeground(QColor("#8d99ad"));
        m_infoFormat.setForeground(QColor("#77d8ff"));
        m_warningFormat.setForeground(QColor("#e8b977"));
        m_criticalFormat.setForeground(QColor("#ff6b6b"));
        m_categoryFormat.setForeground(QColor("#d4deea"));
        m_categoryFormat.setFontWeight(QFont::Bold);
        m_numberFormat.setForeground(QColor("#80ed91"));
        m_protocolFormat.setForeground(QColor("#d8b4ff"));
    }

protected:
    void highlightBlock(const QString& text) override
    {
        static const QRegularExpression timeRe(QStringLiteral("^\\[[^\\]]+\\]"));
        static const QRegularExpression levelRe(QStringLiteral("\\]\\s+(DBG|INF|WRN|CRT|FTL)\\s+"));
        static const QRegularExpression categoryRe(QStringLiteral("\\]\\s+(?:DBG|INF|WRN|CRT|FTL)\\s+([^:]+):"));
        static const QRegularExpression numberRe(QStringLiteral("\\b(?:0x[0-9a-fA-F]+|\\d+(?:\\.\\d+)?)\\b"));
        static const QRegularExpression protocolRe(QStringLiteral("\\b(?:C\\d+|R\\d+|S[0-9a-fA-F]+|VITA-49|UDP|TCP|RX|TX)\\b"));

        QRegularExpressionMatch match = timeRe.match(text);
        if (match.hasMatch()) {
            setFormat(match.capturedStart(), match.capturedLength(), m_timeFormat);
        }

        match = levelRe.match(text);
        if (match.hasMatch()) {
            const QString level = match.captured(1);
            QTextCharFormat levelFormat = m_debugFormat;
            if (level == "INF") {
                levelFormat = m_infoFormat;
            } else if (level == "WRN") {
                levelFormat = m_warningFormat;
            } else if (level == "CRT" || level == "FTL") {
                levelFormat = m_criticalFormat;
            }
            setFormat(match.capturedStart(1), match.capturedLength(1), levelFormat);
        }

        match = categoryRe.match(text);
        if (match.hasMatch()) {
            setFormat(match.capturedStart(1), match.capturedLength(1), m_categoryFormat);
        }

        QRegularExpressionMatchIterator it = numberRe.globalMatch(text);
        while (it.hasNext()) {
            match = it.next();
            setFormat(match.capturedStart(), match.capturedLength(), m_numberFormat);
        }

        it = protocolRe.globalMatch(text);
        while (it.hasNext()) {
            match = it.next();
            setFormat(match.capturedStart(), match.capturedLength(), m_protocolFormat);
        }
    }

private:
    QTextCharFormat m_timeFormat;
    QTextCharFormat m_debugFormat;
    QTextCharFormat m_infoFormat;
    QTextCharFormat m_warningFormat;
    QTextCharFormat m_criticalFormat;
    QTextCharFormat m_categoryFormat;
    QTextCharFormat m_numberFormat;
    QTextCharFormat m_protocolFormat;
};

// Shared amber color for all adaptive-throttle UI elements (badge, graph band, fps-cap
// trace, state label).  Matches qualityColor("Fair") in MainWindow.cpp.
static constexpr auto kThrottleAmber = "#cc9900";

class TimeSeriesGraphWidget : public QWidget {
public:
    struct Series {
        QString label;
        QColor  color;
        QVector<QPointF> points;
        QString unitSuffix;
        bool    stepFunction{false};  // draw as horizontal-then-vertical steps
        double  maxConnectGapSeconds{0.0};
    };

    struct LegendHit {
        QRect   rect;
        QString label;
    };

    explicit TimeSeriesGraphWidget(QString title, QString suffix, QWidget* parent = nullptr)
        : QWidget(parent)
        , m_title(std::move(title))
        , m_suffix(std::move(suffix))
    {
        setMinimumHeight(220);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        setCursor(Qt::PointingHandCursor);
    }

    void setTitle(const QString& title)
    {
        if (m_title == title)
            return;
        m_title = title;
        update();
    }

    void setSeries(QVector<Series> series, int rangeSeconds)
    {
        m_series = std::move(series);
        m_rangeSeconds = rangeSeconds;
        if (!m_selectedLabels.isEmpty()) {
            QSet<QString> available;
            for (const Series& series : m_series) {
                available.insert(series.label);
            }
            for (auto it = m_selectedLabels.begin(); it != m_selectedLabels.end();) {
                if (!available.contains(*it)) {
                    it = m_selectedLabels.erase(it);
                } else {
                    ++it;
                }
            }
        }
        update();
    }

    void setPrimaryAxisSeries(QString label)
    {
        m_primaryAxisSeries = std::move(label);
    }

    // Switch the y-axis to logarithmic scale.  Suitable for series whose
    // dynamic range spans multiple orders of magnitude (rate graphs:
    // RX total ~4 Mbps next to per-stream lines ~50 kbps).  Latency,
    // loss, and audio-buffer graphs stay linear — their ranges are
    // small enough that log scaling would just compress useful detail.
    void setLogScale(bool on)
    {
        if (m_logScale == on) {
            return;
        }
        m_logScale = on;
        update();
    }

    void setFixedYRange(double minimum, double maximum)
    {
        if (!std::isfinite(minimum) || !std::isfinite(maximum)
            || minimum >= maximum) {
            m_fixedMinY.reset();
            m_fixedMaxY.reset();
        } else {
            m_fixedMinY = minimum;
            m_fixedMaxY = maximum;
        }
        update();
    }

    // Highlight time spans where adaptive throttle was active.
    // Each pair is (startRatio, endRatio) in [0,1] over the visible range.
    void setThrottleSpans(QVector<QPair<double,double>> spans)
    {
        m_throttleSpans = std::move(spans);
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.fillRect(rect(), QColor("#050b13"));

        const QRectF plot = rect().adjusted(84, 30, -14, -42);
        painter.setPen(QPen(QColor("#233246"), 1));
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(rect().adjusted(0, 0, -1, -1), 7, 7);

        painter.setPen(QColor("#d4deea"));
        const QFont normalFont = painter.font();
        QFont titleFont = painter.font();
        titleFont.setBold(true);
        painter.setFont(titleFont);
        painter.drawText(QRectF(10, 6, width() - 190, 18), Qt::AlignLeft | Qt::AlignVCenter, m_title);
        painter.setFont(normalFont);
        painter.setPen(QColor("#8d99ad"));
        painter.drawText(QRectF(width() - 180, 6, 166, 18),
                         Qt::AlignRight | Qt::AlignVCenter, rangeLabel());

        const QVector<Series> visibleSeries = activeSeries();
        const bool hasPoints = std::any_of(visibleSeries.cbegin(), visibleSeries.cend(), [](const Series& series) {
            return !series.points.isEmpty();
        });
        if (!hasPoints || plot.width() < 20 || plot.height() < 20) {
            painter.setPen(QColor("#8d99ad"));
            painter.drawText(plot, Qt::AlignCenter, "Collecting graph data");
            return;
        }

        const QVector<Series> scaledSeries = axisScaledSeries(visibleSeries);
        double maxY = 1.0;
        for (const Series& series : scaledSeries) {
            for (const QPointF& point : series.points) {
                maxY = std::max(maxY, point.y());
            }
        }
        const QString axisSuffix = activeAxisSuffix(visibleSeries);

        // Log-scale path: snap maxY up to the next power of 10 and
        // anchor the floor at 1 unit (1 kbps for rate graphs) so quiet
        // streams have headroom and the low decades stay visible
        // regardless of the smallest observed sample.  Log can't plot
        // zero, but the bottom decade label is overridden to "0" below
        // so the axis reads with a familiar zero baseline.
        double minY = 0.0;
        if (m_fixedMinY.has_value() && m_fixedMaxY.has_value()) {
            minY = *m_fixedMinY;
            maxY = *m_fixedMaxY;
        } else if (m_logScale) {
            const double exactMax = std::max(maxY, 10.0);
            maxY = std::pow(10.0, std::ceil(std::log10(exactMax)));
            minY = 1.0;
            if (minY >= maxY) {
                minY = maxY / 10.0;
            }
        } else {
            maxY = niceCeiling(maxY);
        }

        // Y-axis grid + tick labels.  Linear: 4 evenly-spaced.
        // Log: one tick per decade between minY and maxY so labels
        // sit at clean 1k / 10k / 100k / 1M / 10M boundaries.
        const int yTicks = m_logScale
            ? std::max(1, static_cast<int>(std::round(std::log10(maxY / minY))))
            : 4;
        painter.setPen(QPen(QColor("#233246"), 1));
        for (int i = 0; i <= yTicks; ++i) {
            const double y = plot.bottom() - (plot.height() * i / yTicks);
            painter.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
            const double tickValue = m_logScale
                ? minY * std::pow(10.0, static_cast<double>(i) * std::log10(maxY / minY) / yTicks)
                : minY + (maxY - minY) * i / yTicks;
            // For the log path, relabel the bottom-most tick as "0" so
            // the axis reads with a familiar zero baseline — values at
            // or below the floor (~1 unit) are functionally silent and
            // already clamp to minY in the y-mapping below.
            QString label;
            if (m_logScale && i == 0) {
                label = QString("0%1").arg(axisSuffix);
            } else {
                label = formatAxisValue(tickValue, axisSuffix);
            }
            painter.setPen(QColor("#8d99ad"));
            painter.drawText(QRectF(4, y - 8, 74, 16), Qt::AlignRight | Qt::AlignVCenter,
                             label);
            painter.setPen(QPen(QColor("#233246"), 1));
        }
        for (int i = 0; i <= 4; ++i) {
            const double x = plot.left() + (plot.width() * i / 4.0);
            painter.drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));
        }

        // Amber shading for adaptive-throttle active spans
        if (!m_throttleSpans.isEmpty()) {
            QColor bandColor(kThrottleAmber);
            bandColor.setAlpha(28);
            painter.setBrush(bandColor);
            painter.setPen(Qt::NoPen);
            for (const auto& span : m_throttleSpans) {
                const double x0 = plot.left() + plot.width() * std::clamp(span.first,  0.0, 1.0);
                const double x1 = plot.left() + plot.width() * std::clamp(span.second, 0.0, 1.0);
                if (x1 > x0)
                    painter.fillRect(QRectF(x0, plot.top(), x1 - x0, plot.height()), bandColor);
            }
            painter.setBrush(Qt::NoBrush);
        }

        for (const Series& series : visibleSeries) {
            if (series.points.isEmpty()) {
                continue;
            }

            QPainterPath path;
            bool first = true;
            bool hasBucket = false;
            int bucketPixel = 0;
            int bucketCount = 0;
            QPointF bucketSum;
            auto flushBucket = [&] {
                if (!hasBucket || bucketCount <= 0) {
                    return;
                }
                const QPointF mapped = bucketSum / bucketCount;
                if (first) {
                    path.moveTo(mapped);
                    first = false;
                } else {
                    path.lineTo(mapped);
                }
                bucketSum = QPointF();
                bucketCount = 0;
            };

            auto mapPoint = [&](const QPointF& point) -> QPointF {
                const double xRatio = std::clamp(point.x() / std::max(1, m_rangeSeconds), 0.0, 1.0);
                double yRatio;
                if (m_logScale) {
                    const double clamped = std::clamp(point.y(), minY, maxY);
                    yRatio = std::log10(clamped / minY) / std::log10(maxY / minY);
                } else {
                    yRatio = std::clamp(
                        (point.y() - minY) / std::max(0.001, maxY - minY),
                        0.0,
                        1.0);
                }
                return {plot.left() + plot.width() * xRatio,
                        plot.bottom() - plot.height() * yRatio};
            };

            if (series.stepFunction) {
                // Step-function: horizontal run at current y, then vertical jump at each x
                for (int pi = 0; pi < series.points.size(); ++pi) {
                    const QPointF mapped = mapPoint(series.points[pi]);
                    if (first) {
                        path.moveTo(mapped);
                        first = false;
                    } else {
                        // Horizontal to new x, then vertical to new y
                        path.lineTo(QPointF(mapped.x(), path.currentPosition().y()));
                        path.lineTo(mapped);
                    }
                }
                // Extend last step to the right edge of the plot
                if (!first)
                    path.lineTo(QPointF(plot.right(), path.currentPosition().y()));
            } else {
                double previousSeconds = -1.0;
                for (const QPointF& point : series.points) {
                    if (series.maxConnectGapSeconds > 0.0
                        && previousSeconds >= 0.0
                        && point.x() - previousSeconds > series.maxConnectGapSeconds) {
                        flushBucket();
                        hasBucket = false;
                        first = true;
                    }
                    const QPointF mapped = mapPoint(point);
                    const int pixel = static_cast<int>(std::round(mapped.x()));
                    if (!hasBucket) {
                        hasBucket = true;
                        bucketPixel = pixel;
                    } else if (pixel != bucketPixel) {
                        flushBucket();
                        bucketPixel = pixel;
                    }
                    bucketSum += mapped;
                    ++bucketCount;
                    previousSeconds = point.x();
                }
                flushBucket();
            }
            painter.setPen(QPen(series.color, 2));
            painter.drawPath(path);
        }

        // Per-series "last sample" hints in the left gutter.  Each
        // visible series gets a colored label at the y-pixel matching
        // its most recent value; labels are spread vertically to avoid
        // overlap when several streams sit close together (e.g. RX and
        // Audio both around ~1 Mbps).
        struct ValueHint {
            double  idealY;
            double  y;
            QColor  color;
            QString text;
        };
        QVector<ValueHint> hints;
        hints.reserve(visibleSeries.size());
        for (const Series& series : visibleSeries) {
            if (series.points.isEmpty()) {
                continue;
            }
            const double v = series.points.last().y();
            double yRatio;
            if (m_logScale) {
                const double clamped = std::clamp(v, minY, maxY);
                yRatio = std::log10(clamped / minY) / std::log10(maxY / minY);
            } else {
                yRatio = std::clamp(
                    (v - minY) / std::max(0.001, maxY - minY),
                    0.0,
                    1.0);
            }
            const double y = plot.bottom() - plot.height() * yRatio;
            const QString unitSuffix = series.unitSuffix.isEmpty() ? m_suffix : series.unitSuffix;
            hints.push_back({y, y, series.color, formatAxisValue(v, unitSuffix)});
        }
        std::sort(hints.begin(), hints.end(),
                  [](const ValueHint& a, const ValueHint& b) { return a.idealY < b.idealY; });
        constexpr double kHintMinGap = 14.0;
        double prev = plot.top() - kHintMinGap;
        for (ValueHint& h : hints) {
            if (h.y < prev + kHintMinGap) h.y = prev + kHintMinGap;
            if (h.y > plot.bottom())      h.y = plot.bottom();
            prev = h.y;
        }
        double next = plot.bottom() + kHintMinGap;
        for (int i = hints.size() - 1; i >= 0; --i) {
            if (hints[i].y > next - kHintMinGap) hints[i].y = next - kHintMinGap;
            if (hints[i].y < plot.top())          hints[i].y = plot.top();
            next = hints[i].y;
        }
        for (const ValueHint& h : hints) {
            const QRectF rect(4, h.y - 10, 74, 20);
            // Vertical alpha gradient (0 → chart bg → 0) so the soft
            // top/bottom edges blend into adjacent hints rather than
            // butting them with a hard rectangle seam.  The opaque
            // middle band still hides whatever decade tick may sit at
            // the same y-coordinate.
            QLinearGradient bgGrad(rect.center().x(), rect.top(),
                                   rect.center().x(), rect.bottom());
            const QColor bgSolid("#050b13");
            QColor bgEdge = bgSolid;
            bgEdge.setAlpha(0);
            // 20 px total: 6 px fully-opaque centre band, 7 px fade
            // on each side (stops at 0.35 and 0.65 = 7/20 and 13/20).
            bgGrad.setColorAt(0.0,  bgEdge);
            bgGrad.setColorAt(0.35, bgSolid);
            bgGrad.setColorAt(0.65, bgSolid);
            bgGrad.setColorAt(1.0,  bgEdge);
            painter.fillRect(rect, bgGrad);
            painter.setPen(h.color);
            painter.drawText(rect, Qt::AlignRight | Qt::AlignVCenter, h.text);
        }

        drawLegend(&painter, plot);
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        for (const LegendHit& hit : m_legendHits) {
            if (!hit.rect.contains(event->pos())) {
                continue;
            }
            if (event->modifiers().testFlag(Qt::ControlModifier)) {
                if (m_selectedLabels.contains(hit.label)) {
                    m_selectedLabels.remove(hit.label);
                } else {
                    m_selectedLabels.insert(hit.label);
                }
            } else {
                const bool onlySelected = m_selectedLabels.size() == 1 && m_selectedLabels.contains(hit.label);
                m_selectedLabels.clear();
                if (!onlySelected) {
                    m_selectedLabels.insert(hit.label);
                }
            }
            update();
            return;
        }
        QWidget::mousePressEvent(event);
    }

private:
    static double niceCeiling(double value)
    {
        if (value <= 1.0) {
            return 1.0;
        }
        const double magnitude = std::pow(10.0, std::floor(std::log10(value)));
        const double normalized = value / magnitude;
        if (normalized <= 2.0) {
            return 2.0 * magnitude;
        }
        if (normalized <= 5.0) {
            return 5.0 * magnitude;
        }
        return 10.0 * magnitude;
    }

    QString formatAxisValue(double value, const QString& suffix) const
    {
        if (suffix.contains("ksps", Qt::CaseInsensitive)) {
            return QString("%1 ksps").arg(value, 0, 'f', 2);
        }
        // kbps already has a metric prefix baked in — scale up to
        // Mbps / Gbps when the value crosses each power of 1000 so the
        // axis reads "3.8 Mbps" rather than the confusing "3.8k kbps".
        if (suffix.contains("kbps", Qt::CaseInsensitive)) {
            if (value >= 1'000'000.0) {
                return QString("%1 Gbps").arg(value / 1'000'000.0, 0, 'f', 1);
            }
            if (value >= 1000.0) {
                return QString("%1 Mbps").arg(value / 1000.0, 0, 'f', 1);
            }
            const int precision = value >= 10.0 ? 0 : 1;
            return QString("%1 kbps").arg(value, 0, 'f', precision);
        }
        if (value >= 1000000.0) {
            return QString("%1M%2").arg(value / 1000000.0, 0, 'f', 1).arg(suffix);
        }
        if (value >= 1000.0) {
            return QString("%1k%2").arg(value / 1000.0, 0, 'f', 1).arg(suffix);
        }
        const int precision = value >= 10.0 ? 0 : 1;
        return QString("%1%2").arg(value, 0, 'f', precision).arg(suffix);
    }

    QString rangeLabel() const
    {
        if (m_rangeSeconds < 3600) {
            const int minutes = m_rangeSeconds / 60;
            return QString("Last %1 %2").arg(minutes).arg(minutes == 1 ? "minute" : "minutes");
        }
        if (m_rangeSeconds < 86400) {
            const int hours = m_rangeSeconds / 3600;
            return QString("Last %1 %2").arg(hours).arg(hours == 1 ? "hour" : "hours");
        }
        const int days = m_rangeSeconds / 86400;
        return QString("Last %1 %2").arg(days).arg(days == 1 ? "day" : "days");
    }

    QVector<Series> activeSeries() const
    {
        if (m_selectedLabels.isEmpty()) {
            return m_series;
        }

        QVector<Series> selected;
        selected.reserve(m_selectedLabels.size());
        for (const Series& series : m_series) {
            if (m_selectedLabels.contains(series.label)) {
                selected.push_back(series);
            }
        }
        return selected.isEmpty() ? m_series : selected;
    }

    QVector<Series> axisScaledSeries(const QVector<Series>& visibleSeries) const
    {
        if (!m_primaryAxisSeries.isEmpty()
            && (m_selectedLabels.isEmpty() || m_selectedLabels.contains(m_primaryAxisSeries))) {
            QVector<Series> primary;
            primary.reserve(1);
            for (const Series& series : visibleSeries) {
                if (series.label == m_primaryAxisSeries) {
                    primary.push_back(series);
                    break;
                }
            }
            if (!primary.isEmpty()) {
                return primary;
            }
        }
        return visibleSeries;
    }

    QString activeAxisSuffix(const QVector<Series>& visibleSeries) const
    {
        if (!m_primaryAxisSeries.isEmpty()
            && (m_selectedLabels.isEmpty() || m_selectedLabels.contains(m_primaryAxisSeries))) {
            for (const Series& series : m_series) {
                if (series.label == m_primaryAxisSeries) {
                    return series.unitSuffix.isEmpty() ? m_suffix : series.unitSuffix;
                }
            }
            return m_suffix;
        }

        if (m_selectedLabels.size() == 1) {
            const QString selectedLabel = *m_selectedLabels.constBegin();
            for (const Series& series : m_series) {
                if (series.label == selectedLabel) {
                    return series.unitSuffix.isEmpty() ? m_suffix : series.unitSuffix;
                }
            }
        }

        QString suffix;
        for (const Series& series : visibleSeries) {
            if (suffix.isEmpty()) {
                suffix = series.unitSuffix;
            } else if (suffix != series.unitSuffix) {
                return m_suffix;
            }
        }
        return suffix.isEmpty() ? m_suffix : suffix;
    }

    void drawLegend(QPainter* painter, const QRectF& plot)
    {
        m_legendHits.clear();
        int x = static_cast<int>(plot.left());
        int y = static_cast<int>(plot.bottom()) + 12;
        const QFontMetrics fm(painter->font());
        for (const Series& series : m_series) {
            if (series.points.isEmpty()) {
                continue;
            }
            const bool selected = m_selectedLabels.isEmpty() || m_selectedLabels.contains(series.label);
            const QColor textColor = selected ? QColor("#d4deea") : QColor("#6e7a8d");
            const QColor lineColor = selected ? series.color : QColor("#25364d");
            const int labelWidth = fm.horizontalAdvance(series.label);
            const QRect hitRect(x, y, labelWidth + 24, 18);

            painter->setPen(QPen(lineColor, selected ? 2 : 1));
            painter->drawLine(x, y + 7, x + 14, y + 7);
            painter->setPen(textColor);
            painter->drawText(x + 18, y, labelWidth + 8, 16,
                              Qt::AlignLeft | Qt::AlignVCenter, series.label);
            m_legendHits.push_back({hitRect, series.label});
            x += 30 + labelWidth;
            if (x > width() - 110) {
                break;
            }
        }
    }

    QString m_title;
    QString m_suffix;
    QString m_primaryAxisSeries;
    int m_rangeSeconds{300};
    QVector<Series> m_series;
    QSet<QString> m_selectedLabels;
    QVector<LegendHit> m_legendHits;
    bool m_logScale{false};
    std::optional<double> m_fixedMinY;
    std::optional<double> m_fixedMaxY;
    QVector<QPair<double,double>> m_throttleSpans;
};

NetworkDiagnosticsDialog::NetworkDiagnosticsDialog(RadioModel* model,
                                                   AudioEngine* audio,
                                                   NetworkDiagnosticsHistory* history,
                                                   TciServer* tci,
                                                   QWidget* parent)
    : PersistentDialog("Network Diagnostics", "NetworkDiagnosticsDialogGeometry", parent),
      m_model(model), m_audio(audio), m_history(history), m_tci(tci)
{
    theme::setContainer(this, QStringLiteral("dialog/networkDiag"));
    setMinimumSize(920, 680);
    resize(980, 760);
    AetherSDR::ThemeManager::instance().applyStyleSheet(
        bodyWidget(), QString::fromLatin1(kNetworkDiagnosticsStyle));

    auto* body = new QVBoxLayout(bodyWidget());
    body->setSpacing(8);

    auto* search = new QLineEdit;
    search->setObjectName(QStringLiteral("networkDiagnosticsSearch"));
    search->setPlaceholderText(QStringLiteral("Search diagnostics (%1)")
        .arg(QKeySequence(QKeySequence::Find).toString(QKeySequence::NativeText)));
    search->setClearButtonEnabled(true);
    search->setMinimumHeight(40);
    search->setAccessibleName(QStringLiteral("Search Network Diagnostics"));
    search->setAccessibleDescription(
        QStringLiteral("Type a symptom, stream, protocol, or measurement to filter diagnostic pages."));
    body->addWidget(search);

    auto* split = new QSplitter(Qt::Horizontal);
    split->setChildrenCollapsible(false);

    auto* navigation = new QTreeWidget;
    navigation->setObjectName(QStringLiteral("networkDiagnosticsNavigation"));
    navigation->setHeaderHidden(true);
    navigation->setRootIsDecorated(false);
    // Match Radio Setup's hierarchy cue: the child indent leaves a narrow
    // accent notch at the leading edge of the selected page.
    navigation->setIndentation(14);
    navigation->setMinimumWidth(220);
    navigation->setMaximumWidth(310);
    navigation->setAccessibleName(QStringLiteral("Network Diagnostics categories"));
    navigation->setAccessibleDescription(
        QStringLiteral("Use the arrow keys to choose a diagnostic summary, trend, log, or client page."));
    split->addWidget(navigation);

    auto* pageHost = new QWidget;
    auto* pageHostLayout = new QVBoxLayout(pageHost);
    pageHostLayout->setContentsMargins(14, 2, 2, 2);
    pageHostLayout->setSpacing(8);
    auto* pageHeader = new QHBoxLayout;
    auto* pageTitle = new QLabel;
    pageTitle->setObjectName(QStringLiteral("networkDiagnosticsPageTitle"));
    pageTitle->setAccessibleName(QStringLiteral("Current diagnostics page"));
    pageHeader->addWidget(pageTitle);
    pageHeader->addStretch();

    auto* rangeLabel = new QLabel("Timeframe");
    rangeLabel->setAccessibleName(QStringLiteral("Chart timeframe"));
    m_rangeCombo = new QComboBox(this);
    m_rangeCombo->setObjectName(QStringLiteral("networkDiagnosticsTimeframe"));
    m_rangeCombo->setAccessibleName(QStringLiteral("Chart timeframe"));
    m_rangeCombo->setAccessibleDescription(
        QStringLiteral("Choose how much recent diagnostic history the charts display."));
    m_rangeCombo->setFixedWidth(132);
    m_rangeCombo->addItem("1 minute", 60);
    m_rangeCombo->addItem("5 minutes", 5 * 60);
    m_rangeCombo->addItem("15 minutes", 15 * 60);
    m_rangeCombo->addItem("1 hour", 60 * 60);
    m_rangeCombo->addItem("1 day", 24 * 60 * 60);
    m_rangeCombo->addItem("1 week", 7 * 24 * 60 * 60);

    pageHeader->addWidget(rangeLabel);
    pageHeader->addWidget(m_rangeCombo);
    pageHostLayout->addLayout(pageHeader);

    auto* pages = new QStackedWidget;
    pages->setObjectName(QStringLiteral("networkDiagnosticsPages"));
    pages->setAccessibleName(QStringLiteral("Network Diagnostics page content"));
    pageHostLayout->addWidget(pages, 1);
    split->addWidget(pageHost);
    split->setStretchFactor(0, 0);
    split->setStretchFactor(1, 1);
    split->setSizes({245, 735});
    body->addWidget(split, 1);

    // Category headers are bold and dimmed. Source the dim colour from the same
    // ThemeManager token system that styles the rest of the tree (a bare
    // QPalette colour would be decoupled from the theme), resolved once and
    // captured by value so the lambda needn't capture `this`. The base ::item
    // QSS rule sets no colour, so this per-item foreground is honoured for the
    // non-selected header rows.
    const QColor categoryTextColor =
        AetherSDR::ThemeManager::instance().color("color.text.secondary");
    auto addCategory = [navigation, categoryTextColor](const QString& name) {
        auto* item = new QTreeWidgetItem(navigation, {name});
        item->setFlags(Qt::ItemIsEnabled);
        item->setForeground(0, categoryTextColor);
        QFont font = item->font(0);
        font.setBold(true);
        item->setFont(0, font);
        return item;
    };
    QTreeWidgetItem* statusCategory = addCategory(QStringLiteral("STATUS"));
    QTreeWidgetItem* trendsCategory = addCategory(QStringLiteral("TRENDS"));
    QTreeWidgetItem* supportCategory = addCategory(QStringLiteral("SUPPORT"));

    auto addPage = [pages](QTreeWidgetItem* category, QWidget* page,
                           const QString& name, const QString& keywords) {
        const int index = pages->addWidget(page);
        auto* item = new QTreeWidgetItem(category, {name});
        item->setData(0, Qt::UserRole, index);
        item->setData(0, Qt::UserRole + 1, keywords);
        item->setToolTip(0, keywords);
        return item;
    };
    auto* overviewPage = new QWidget(this);
    auto* overviewLayout = new QGridLayout(overviewPage);
    overviewLayout->setContentsMargins(8, 8, 8, 8);
    overviewLayout->setHorizontalSpacing(12);
    overviewLayout->setVerticalSpacing(12);
    overviewLayout->setColumnStretch(0, 1);
    overviewLayout->setColumnStretch(1, 1);
    overviewLayout->setColumnStretch(2, 1);
    overviewLayout->setColumnStretch(3, 1);
    QTreeWidgetItem* firstItem = addPage(statusCategory, overviewPage, QStringLiteral("Overview"),
        QStringLiteral("health status summary quality connection latency loss audio buffer troubleshoot"));

    auto* detailsScroll = new QScrollArea(this);
    detailsScroll->setWidgetResizable(true);
    detailsScroll->setFrameShape(QFrame::NoFrame);
    addPage(statusCategory, detailsScroll, QStringLiteral("Connection Details"),
        QStringLiteral("details route source ip tcp udp endpoint packet streams bitrate throttle support"));

    auto* content = new QWidget;
    detailsScroll->setWidget(content);
    auto* contentLayout = new QGridLayout(content);
    contentLayout->setContentsMargins(6, 6, 6, 6);
    contentLayout->setColumnStretch(0, 1);
    contentLayout->setColumnStretch(1, 1);
    contentLayout->setColumnMinimumWidth(0, 430);
    contentLayout->setColumnMinimumWidth(1, 430);
    contentLayout->setHorizontalSpacing(12);
    contentLayout->setVerticalSpacing(8);
    content->setMinimumWidth(900);

    auto makeVal = [](const QString& init = "") {
        static constexpr int kValueColumnWidth = 230;
        auto* l = new QLabel(init);
        l->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        l->setWordWrap(false);
        l->setMinimumWidth(kValueColumnWidth);
        l->setMaximumWidth(kValueColumnWidth);
        l->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        l->setMinimumHeight(l->fontMetrics().height() + 1);
        l->setStyleSheet("QLabel { color: #b9c4d7; font-weight: 600; }");
        return l;
    };

    auto makeDim = [&](const QString& init = "") {
        return makeVal(init);
    };

    auto makeNote = [](const QString& text) {
        auto* l = new QLabel(text);
        l->setWordWrap(true);
        AetherSDR::ThemeManager::instance().applyStyleSheet(l, "QLabel { color: {{color.text.secondary}}; font-size: 10px; line-height: 1.1; }");
        return l;
    };

    auto makeHealthCard = [](const QString& title, const QString& subtitle) {
        auto* card = makeDiagnosticsPanel(title);
        card->setMinimumHeight(96);
        auto* layout = diagnosticsPanelLayout(card);
        auto* value = new QLabel("--");
        value->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        value->setMinimumHeight(value->fontMetrics().height() + 4);
        AetherSDR::ThemeManager::instance().applyStyleSheet(value, "QLabel { color: {{color.text.primary}}; font-weight: 700; font-size: 18px; }");
        auto* hint = new QLabel(subtitle);
        hint->setWordWrap(true);
        AetherSDR::ThemeManager::instance().applyStyleSheet(hint, "QLabel { color: {{color.text.secondary}}; font-size: 11px; }");
        layout->addWidget(value);
        layout->addWidget(hint);
        layout->addStretch();
        return std::pair<QFrame*, QLabel*>{card, value};
    };

    const auto statusCard = makeHealthCard("Status", "Overall connection quality");
    m_overviewStatusValue = statusCard.second;
    // Throttle badge: inserted before the stretch in the Status card layout
    m_throttleBadge = new QLabel;
    m_throttleBadge->setVisible(false);
    m_throttleBadge->setWordWrap(false);
    m_throttleBadge->setStyleSheet(
        QStringLiteral("QLabel { color: %1; font-size: 10px; font-weight: 600; "
                       "background: rgba(204,153,0,0.12); border: 1px solid rgba(204,153,0,0.35); "
                       "border-radius: 3px; padding: 1px 5px; }").arg(kThrottleAmber));
    if (auto* lay = diagnosticsPanelLayout(statusCard.first)) {
        // layout indices: 0=value, 1=hint, 2=stretch — insert badge before stretch
        lay->insertWidget(2, m_throttleBadge);
    }
    overviewLayout->addWidget(statusCard.first, 0, 0);
    const auto latencyCard = makeHealthCard("Latency", "Round-trip time");
    m_overviewLatencyValue = latencyCard.second;
    overviewLayout->addWidget(latencyCard.first, 0, 1);
    const auto lossCard = makeHealthCard("Packet Loss", "Recent sequence gaps");
    m_overviewLossValue = lossCard.second;
    overviewLayout->addWidget(lossCard.first, 0, 2);
    const auto audioCard = makeHealthCard("Audio Buffer", "Current playback cushion");
    m_overviewAudioValue = audioCard.second;
    overviewLayout->addWidget(audioCard.first, 0, 3);

    // ── Network Status group ─────────────────────────────────────────────
    auto* statusGroup = makeDiagnosticsPanel("Network Status");
    statusGroup->setMinimumWidth(430);
    auto* statusGrid = new QGridLayout;
    statusGrid->setContentsMargins(0, 0, 0, 0);
    statusGrid->setColumnStretch(1, 1);
    statusGrid->setVerticalSpacing(2);
    statusGrid->setHorizontalSpacing(12);
    addDiagnosticsPanelContent(statusGroup, statusGrid);

    int row = 0;
    statusGrid->addWidget(makeNote(
        "Connection path and TCP latency. Use this to confirm the selected route "
        "to the radio is stable."), row++, 0, 1, 2);
    statusGrid->addWidget(new QLabel("Status:"), row, 0);
    m_statusLabel = makeVal();
    statusGrid->addWidget(m_statusLabel, row++, 1);

    statusGrid->addWidget(new QLabel("Target Radio IP:"), row, 0);
    m_targetIpLabel = makeVal();
    statusGrid->addWidget(m_targetIpLabel, row++, 1);

    statusGrid->addWidget(new QLabel("Selected Source:"), row, 0);
    m_sourcePathLabel = makeVal();
    m_sourcePathLabel->setWordWrap(true);
    statusGrid->addWidget(m_sourcePathLabel, row++, 1);

    statusGrid->addWidget(new QLabel("Local TCP:"), row, 0);
    m_tcpEndpointLabel = makeVal();
    statusGrid->addWidget(m_tcpEndpointLabel, row++, 1);

    statusGrid->addWidget(new QLabel("Local UDP:"), row, 0);
    m_udpEndpointLabel = makeVal();
    statusGrid->addWidget(m_udpEndpointLabel, row++, 1);

    statusGrid->addWidget(new QLabel("First UDP Packet:"), row, 0);
    m_udpSeenLabel = makeVal();
    statusGrid->addWidget(m_udpSeenLabel, row++, 1);

    statusGrid->addWidget(new QLabel("Latency (RTT):"), row, 0);
    m_rttLabel = makeVal();
    statusGrid->addWidget(m_rttLabel, row++, 1);

    statusGrid->addWidget(new QLabel("Max Latency (RTT):"), row, 0);
    m_maxRttLabel = makeVal();
    statusGrid->addWidget(m_maxRttLabel, row++, 1);

    // ── Stream Rates group ───────────────────────────────────────────────
    auto* rateGroup = makeDiagnosticsPanel("Incoming Stream Rates");
    rateGroup->setMinimumWidth(430);
    auto* rateGrid = new QGridLayout;
    rateGrid->setContentsMargins(0, 0, 0, 0);
    rateGrid->setColumnStretch(1, 1);
    rateGrid->setVerticalSpacing(2);
    rateGrid->setHorizontalSpacing(12);
    addDiagnosticsPanelContent(rateGroup, rateGrid);

    row = 0;
    m_rateNoteLabel = makeNote(
        "Current receive/transmit bitrates by stream type. Large swings can indicate "
        "bursty delivery even when no packets are lost.");
    rateGrid->addWidget(m_rateNoteLabel, row++, 0, 1, 2);
    m_rateNameLabels[0] = new QLabel("Audio:");
    rateGrid->addWidget(m_rateNameLabels[0], row, 0);
    m_audioRateLabel = makeVal();
    rateGrid->addWidget(m_audioRateLabel, row++, 1);

    m_rateNameLabels[1] = new QLabel("FFT:");
    rateGrid->addWidget(m_rateNameLabels[1], row, 0);
    m_fftRateLabel = makeVal();
    rateGrid->addWidget(m_fftRateLabel, row++, 1);

    m_rateNameLabels[2] = new QLabel("Waterfall:");
    rateGrid->addWidget(m_rateNameLabels[2], row, 0);
    m_wfRateLabel = makeVal();
    rateGrid->addWidget(m_wfRateLabel, row++, 1);

    m_rateNameLabels[3] = new QLabel("Meters:");
    rateGrid->addWidget(m_rateNameLabels[3], row, 0);
    m_meterRateLabel = makeVal();
    rateGrid->addWidget(m_meterRateLabel, row++, 1);

    m_rateNameLabels[4] = new QLabel("DAX:");
    rateGrid->addWidget(m_rateNameLabels[4], row, 0);
    m_daxRateLabel = makeDim();
    rateGrid->addWidget(m_daxRateLabel, row++, 1);

    rateGrid->addWidget(new QLabel("Total RX:"), row, 0);
    m_rxRateLabel = makeVal();
    rateGrid->addWidget(m_rxRateLabel, row++, 1);

    rateGrid->addWidget(new QLabel("Total TX:"), row, 0);
    m_txRateLabel = makeDim();
    rateGrid->addWidget(m_txRateLabel, row++, 1);

    // ── Packet Loss group ────────────────────────────────────────────────
    auto* dropGroup = makeDiagnosticsPanel("Packet Loss (Sequence Gaps)");
    dropGroup->setMinimumWidth(430);
    auto* dropGrid = new QGridLayout;
    dropGrid->setContentsMargins(0, 0, 0, 0);
    dropGrid->setColumnStretch(1, 1);
    dropGrid->setVerticalSpacing(2);
    dropGrid->setHorizontalSpacing(12);
    addDiagnosticsPanelContent(dropGroup, dropGrid);

    row = 0;
    m_dropNoteLabel = makeNote(
        "Inferred packet loss from missing VITA sequence numbers. Zero loss here does "
        "not rule out jitter or late bursts.");
    dropGrid->addWidget(m_dropNoteLabel, row++, 0, 1, 2);
    m_dropNameLabels[0] = new QLabel("Audio:");
    dropGrid->addWidget(m_dropNameLabels[0], row, 0);
    m_audioDropLabel = makeDim();
    dropGrid->addWidget(m_audioDropLabel, row++, 1);

    m_dropNameLabels[1] = new QLabel("FFT:");
    dropGrid->addWidget(m_dropNameLabels[1], row, 0);
    m_fftDropLabel = makeDim();
    dropGrid->addWidget(m_fftDropLabel, row++, 1);

    m_dropNameLabels[2] = new QLabel("Waterfall:");
    dropGrid->addWidget(m_dropNameLabels[2], row, 0);
    m_wfDropLabel = makeDim();
    dropGrid->addWidget(m_wfDropLabel, row++, 1);

    m_dropNameLabels[3] = new QLabel("Meters:");
    dropGrid->addWidget(m_dropNameLabels[3], row, 0);
    m_meterDropLabel = makeDim();
    dropGrid->addWidget(m_meterDropLabel, row++, 1);

    m_dropNameLabels[4] = new QLabel("DAX:");
    dropGrid->addWidget(m_dropNameLabels[4], row, 0);
    m_daxDropLabel = makeDim();
    dropGrid->addWidget(m_daxDropLabel, row++, 1);

    m_droppedLabel = new QLabel;
    m_droppedLabel->setAlignment(Qt::AlignCenter);
    m_droppedLabel->setWordWrap(true);
    m_droppedLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_droppedLabel->setStyleSheet("QLabel { color: #b9c4d7; font-weight: 600; }");
    dropGrid->addWidget(m_droppedLabel, row++, 0, 1, 2);

    // ── Audio Playback group ──────────────────────────────────────────────
    auto* audioGroup = makeDiagnosticsPanel("Audio Playback");
    audioGroup->setMinimumWidth(430);
    auto* audioGrid = new QGridLayout;
    audioGrid->setContentsMargins(0, 0, 0, 0);
    audioGrid->setColumnStretch(1, 1);
    audioGrid->setVerticalSpacing(2);
    audioGrid->setHorizontalSpacing(12);
    addDiagnosticsPanelContent(audioGroup, audioGrid);

    row = 0;
    m_audioNoteLabel = makeNote(
        "Radio-to-PC speaker audio health. The stream rate should stay near 24 kHz while audio is playing. "
        "The Audio Health page shows per-stream rows and timing trends.");
    audioGrid->addWidget(m_audioNoteLabel, row++, 0, 1, 2);

    audioGrid->addWidget(new QLabel("Health:"), row, 0);
    m_audioStreamHealthLabel = makeVal();
    m_audioStreamHealthLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    m_audioStreamHealthLabel->setWordWrap(true);
    m_audioStreamHealthLabel->setMinimumWidth(0);
    m_audioStreamHealthLabel->setMaximumWidth(QWIDGETSIZE_MAX);
    m_audioStreamHealthLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_audioStreamHealthLabel->setToolTip(
        "Possible values:\n"
        "- Healthy: stream is current, near 24 kHz, with no recent packet gaps or repeated late arrivals.\n"
        "- Measuring RX audio: waiting for enough packets to calculate timing.\n"
        "- No recent RX audio: the stream exists but packets stopped arriving.\n"
        "- Audio stream is arriving too slowly: feed rate is low or slow-delivery delay is building.\n"
        "- Audio packets are repeatedly late: late arrivals are recurring enough to threaten the playback buffer.\n"
        "- Audio packet gaps detected: VITA sequence numbers indicate missing audio packets.\n"
        "- Playback buffer ran low recently: local output briefly ran low, but the network stream may still be healthy.");
    audioGrid->addWidget(m_audioStreamHealthLabel, row++, 1);

    audioGrid->addWidget(new QLabel("Stream Status:"), row, 0);
    m_audioStreamLabel = makeVal();
    m_audioStreamLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    m_audioStreamLabel->setWordWrap(true);
    m_audioStreamLabel->setMinimumWidth(0);
    m_audioStreamLabel->setMaximumWidth(QWIDGETSIZE_MAX);
    m_audioStreamLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    audioGrid->addWidget(m_audioStreamLabel, row++, 1);

    audioGrid->addWidget(new QLabel("Avg Stream Rate:"), row, 0);
    m_audioFeedRateLabel = makeVal();
    audioGrid->addWidget(m_audioFeedRateLabel, row++, 1);

    audioGrid->addWidget(new QLabel("Worst Slow Delivery:"), row, 0);
    m_audioFeedDeficitLabel = makeVal();
    audioGrid->addWidget(m_audioFeedDeficitLabel, row++, 1);

    audioGrid->addWidget(new QLabel("Late Arrivals:"), row, 0);
    m_audioLateGapLabel = makeVal();
    audioGrid->addWidget(m_audioLateGapLabel, row++, 1);

    audioGrid->addWidget(new QLabel("Support Details:"), row, 0);
    m_audioStreamsDetailLabel = new QLabel;
    m_audioStreamsDetailLabel->setWordWrap(true);
    m_audioStreamsDetailLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    m_audioStreamsDetailLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_audioStreamsDetailLabel, "QLabel { color: {{color.text.secondary}}; font-size: 10px; }");
    m_audioStreamsDetailLabel->setToolTip(
        "The radio normally sends one mixed PC speaker stream. Use the Audio Health page for per-stream timing rows.");
    audioGrid->addWidget(m_audioStreamsDetailLabel, row++, 1);

    m_audioBufferNameLabel = new QLabel("RX Buffer Now:");
    audioGrid->addWidget(m_audioBufferNameLabel, row, 0);
    m_audioBufferLabel = makeVal();
    audioGrid->addWidget(m_audioBufferLabel, row++, 1);

    m_audioBufferPeakNameLabel = new QLabel("RX Buffer Peak:");
    audioGrid->addWidget(m_audioBufferPeakNameLabel, row, 0);
    m_audioBufferPeakLabel = makeVal();
    audioGrid->addWidget(m_audioBufferPeakLabel, row++, 1);

    m_audioUnderrunNameLabel = new QLabel("Playback Underruns:");
    audioGrid->addWidget(m_audioUnderrunNameLabel, row, 0);
    m_audioUnderrunLabel = makeVal();
    audioGrid->addWidget(m_audioUnderrunLabel, row++, 1);

    m_audioUnderrunRateNameLabel = new QLabel("Underruns (last sec):");
    audioGrid->addWidget(m_audioUnderrunRateNameLabel, row, 0);
    m_audioUnderrunRateLabel = makeVal();
    audioGrid->addWidget(m_audioUnderrunRateLabel, row++, 1);

    m_audioPacketGapNameLabel = new QLabel("Audio Arrival Gap:");
    audioGrid->addWidget(m_audioPacketGapNameLabel, row, 0);
    m_audioPacketGapLabel = makeVal();
    audioGrid->addWidget(m_audioPacketGapLabel, row++, 1);

    m_audioPacketGapMaxNameLabel = new QLabel("Max Arrival Gap:");
    audioGrid->addWidget(m_audioPacketGapMaxNameLabel, row, 0);
    m_audioPacketGapMaxLabel = makeVal();
    audioGrid->addWidget(m_audioPacketGapMaxLabel, row++, 1);

    m_audioJitterNameLabel = new QLabel("Network Jitter:");
    audioGrid->addWidget(m_audioJitterNameLabel, row, 0);
    m_audioJitterLabel = makeVal();
    audioGrid->addWidget(m_audioJitterLabel, row++, 1);

    // ── Transmit group (non-Flex backends) ─────────────────────────────────
    auto* txGroup = makeDiagnosticsPanel("Transmit");
    m_txPathGroup = txGroup;
    auto* txGrid = new QGridLayout;
    txGrid->setContentsMargins(0, 0, 0, 0);
    txGrid->setColumnStretch(1, 1);
    txGrid->setColumnStretch(3, 1);
    txGrid->setVerticalSpacing(2);
    txGrid->setHorizontalSpacing(12);
    addDiagnosticsPanelContent(txGroup, txGrid);
    row = 0;
    txGrid->addWidget(makeNote(
        "TX IQ as this application puts it on the wire, counted in the transmit pacer. "
        "Silence-padded packets went out empty because TX audio had not arrived in time "
        "(a few at each key-down are normal; a steady count is a TX audio dropout). "
        "Late restarts: the pacer fell more than one packet behind and restarted its schedule."),
        row++, 0, 1, 4);
    m_txPathStateLabel = makeVal();
    m_txPathRateLabel = makeVal();
    m_txPathPacketsLabel = makeVal();
    m_txPathSilenceLabel = makeVal();
    m_txPathLateLabel = makeVal();
    m_txPathWorstLateLabel = makeVal();
    m_txPathFailLabel = makeVal();
    txGrid->addWidget(new QLabel("State:"), row, 0);
    txGrid->addWidget(m_txPathStateLabel, row, 1);
    txGrid->addWidget(new QLabel("Silence Padded:"), row, 2);
    txGrid->addWidget(m_txPathSilenceLabel, row++, 3);
    txGrid->addWidget(new QLabel("Packet Rate:"), row, 0);
    txGrid->addWidget(m_txPathRateLabel, row, 1);
    txGrid->addWidget(new QLabel("Late Restarts:"), row, 2);
    txGrid->addWidget(m_txPathLateLabel, row++, 3);
    txGrid->addWidget(new QLabel("Packets Sent:"), row, 0);
    txGrid->addWidget(m_txPathPacketsLabel, row, 1);
    txGrid->addWidget(new QLabel("Worst Send Lateness:"), row, 2);
    txGrid->addWidget(m_txPathWorstLateLabel, row++, 3);
    txGrid->addWidget(new QLabel("Send Failures:"), row, 0);
    txGrid->addWidget(m_txPathFailLabel, row++, 1);
    txGroup->setVisible(false);

    contentLayout->addWidget(statusGroup, 0, 0);
    contentLayout->addWidget(rateGroup, 0, 1);
    contentLayout->addWidget(dropGroup, 1, 0);
    contentLayout->addWidget(audioGroup, 1, 1);
    contentLayout->addWidget(txGroup, 3, 0, 1, 2);   // row 2 is the throttle section

    // ── Adaptive Throttle subsection ─────────────────────────────────────
    m_throttleSection = makeDiagnosticsPanel("Adaptive Frame-Rate Throttle");
    m_throttleSection->setVisible(false);
    auto* throttleGrid = new QGridLayout;
    throttleGrid->setContentsMargins(0, 0, 0, 0);
    throttleGrid->setColumnStretch(1, 1);
    throttleGrid->setVerticalSpacing(2);
    throttleGrid->setHorizontalSpacing(12);
    addDiagnosticsPanelContent(m_throttleSection, throttleGrid);

    int throttleRow = 0;
    throttleGrid->addWidget(makeNote(
        "Adaptive throttle reduces panadapter frame rates when latency or loss is detected. "
        "The cap lifts automatically once link quality stabilises."), throttleRow++, 0, 1, 2);

    throttleGrid->addWidget(new QLabel("Current State:"), throttleRow, 0);
    m_throttleStateLabel = makeVal();
    throttleGrid->addWidget(m_throttleStateLabel, throttleRow++, 1);

    throttleGrid->addWidget(new QLabel("Pending Lift:"), throttleRow, 0);
    m_throttleDwellLabel = makeVal();
    throttleGrid->addWidget(m_throttleDwellLabel, throttleRow++, 1);

    throttleGrid->addWidget(new QLabel("Sessions This Run:"), throttleRow, 0);
    m_throttleSessionLabel = makeVal();
    throttleGrid->addWidget(m_throttleSessionLabel, throttleRow++, 1);

    contentLayout->addWidget(m_throttleSection, 2, 0, 1, 2);

    m_overviewLatencyGraph = new TimeSeriesGraphWidget("Latency and Jitter", " ms");
    m_overviewLossGraph = new TimeSeriesGraphWidget("Recent Packet Loss", "%");
    m_overviewRatesGraph = new TimeSeriesGraphWidget("Total Stream Rates", " kbps");
    m_overviewRatesGraph->setLogScale(true);
    m_overviewAudioGraph = new TimeSeriesGraphWidget("RX Audio Timing", " ms");
    m_overviewAudioGraph->setPrimaryAxisSeries("Buffer");
    overviewLayout->addWidget(m_overviewLatencyGraph, 1, 0, 1, 2);
    overviewLayout->addWidget(m_overviewLossGraph, 1, 2, 1, 2);
    overviewLayout->addWidget(m_overviewRatesGraph, 2, 0, 1, 2);
    overviewLayout->addWidget(m_overviewAudioGraph, 2, 2, 1, 2);

    auto makeGraphPage = [&addPage, trendsCategory](const QString& pageName,
                                                    const QString& keywords,
                                                    TimeSeriesGraphWidget** graph,
                                                    const QString& title,
                                                    const QString& suffix) {
        auto* page = new QWidget;
        auto* layout = new QVBoxLayout(page);
        layout->setContentsMargins(8, 8, 8, 8);
        *graph = new TimeSeriesGraphWidget(title, suffix, page);
        layout->addWidget(*graph);
        addPage(trendsCategory, page, pageName, keywords);
        return page;
    };
    makeGraphPage(QStringLiteral("Latency & Jitter"),
        QStringLiteral("latency rtt jitter arrival gap delay slow connection ping"),
        &m_latencyGraph, QStringLiteral("Latency, Arrival Gap, and Jitter"), QStringLiteral(" ms"));
    QWidget* ratesPage = makeGraphPage(QStringLiteral("Stream Rates"),
        QStringLiteral("rates bitrate bandwidth throughput rx tx fft waterfall meters dax traffic"),
        &m_ratesGraph, QStringLiteral("Incoming Stream Rates"), QStringLiteral(" kbps"));
    m_ratesGraph->setLogScale(true);
    if (auto* ratesLayout = qobject_cast<QVBoxLayout*>(ratesPage->layout())) {
        m_fpsCapGraph = new TimeSeriesGraphWidget("Adaptive Throttle — FPS Cap", " fps", ratesPage);
        m_fpsCapGraph->setMinimumHeight(120);
        m_fpsCapGraph->setMaximumHeight(160);
        ratesLayout->addWidget(m_fpsCapGraph);
    }
    makeGraphPage(QStringLiteral("Packet Loss"),
        QStringLiteral("packet loss dropped missing sequence gaps vita udp network"),
        &m_lossGraph, QStringLiteral("Packet Loss by Stream"), QStringLiteral("%"));

    QWidget* audioPage = makeGraphPage(QStringLiteral("Audio Health"),
        QStringLiteral("audio speaker buffer underrun late packets gaps stream slow delivery feed rate"),
        &m_audioGraph, QStringLiteral("RX Audio Buffer and Timing"), QStringLiteral(" ms"));
    m_audioGraph->setPrimaryAxisSeries("Buffer");
    if (auto* audioLayout = qobject_cast<QVBoxLayout*>(audioPage->layout())) {
        audioLayout->setSpacing(8);
        auto* audioNote = new QLabel(
            "PC speaker audio is normally one radio-mixed stream. If more than one transport stream appears, "
            "each row below is shown separately; slice letters list the unmuted slices feeding the speaker mix.",
            audioPage);
        m_audioPageNote = audioNote;
        audioNote->setWordWrap(true);
        AetherSDR::ThemeManager::instance().applyStyleSheet(
            audioNote, "QLabel { color: {{color.text.secondary}}; font-size: 11px; }");
        audioLayout->insertWidget(0, audioNote);

        m_audioStreamsTable = new QTableWidget(0, 9, audioPage);
        m_audioStreamsTable->setHorizontalHeaderLabels({
            "Stream", "Source", "Format", "Rate", "Slow Delivery",
            "Late", "Packet Gaps", "Worst Gap", "Last Packet"
        });
        m_audioStreamsTable->verticalHeader()->setVisible(false);
        m_audioStreamsTable->horizontalHeader()->setStretchLastSection(false);
        m_audioStreamsTable->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
        m_audioStreamsTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
        m_audioStreamsTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
        m_audioStreamsTable->setSelectionMode(QAbstractItemView::NoSelection);
        m_audioStreamsTable->setFocusPolicy(Qt::NoFocus);
        m_audioStreamsTable->setAlternatingRowColors(true);
        m_audioStreamsTable->setMinimumHeight(136);
        m_audioStreamsTable->setMaximumHeight(190);
        audioLayout->insertWidget(1, m_audioStreamsTable);

        m_audioFeedGraph = new TimeSeriesGraphWidget("RX Audio Stream Rate vs Target", " Hz", audioPage);
        audioLayout->addWidget(m_audioFeedGraph, 1);
    }

    auto* waveformScroll = new QScrollArea(this);
    waveformScroll->setObjectName(QStringLiteral("DigitalVoiceWaveformDiagnosticsTab"));
    waveformScroll->setAccessibleName(QStringLiteral("Digital voice diagnostics"));
    waveformScroll->setWidgetResizable(true);
    waveformScroll->setFrameShape(QFrame::NoFrame);
    waveformScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    waveformScroll->verticalScrollBar()->setObjectName(
        QStringLiteral("DigitalVoiceWaveformScrollBar"));
    m_digitalVoiceWaveformTab = waveformScroll;

    auto* waveformContent = new QWidget(waveformScroll);
    waveformContent->setObjectName(QStringLiteral("DigitalVoiceWaveformDiagnosticsContent"));
    waveformScroll->setWidget(waveformContent);

    auto* waveformLayout = new QVBoxLayout(waveformContent);
    waveformLayout->setContentsMargins(8, 8, 8, 8);
    waveformLayout->setSpacing(8);
    waveformLayout->setSizeConstraint(QLayout::SetMinimumSize);

    auto* waveformSummary = makeDiagnosticsPanel("Digital Voice Delivery");
    auto* waveformSummaryGrid = new QGridLayout;
    waveformSummaryGrid->setContentsMargins(0, 0, 0, 0);
    waveformSummaryGrid->setHorizontalSpacing(24);
    waveformSummaryGrid->setVerticalSpacing(3);
    for (int column = 0; column < 3; ++column) {
        waveformSummaryGrid->setColumnStretch(column, 1);
    }
    addDiagnosticsPanelContent(waveformSummary, waveformSummaryGrid);

    auto addWaveformMetric = [waveformSummaryGrid](
                                 int metricRow,
                                 int column,
                                 const QString& title,
                                 const QString& accessibleName,
                                 QLabel** valueLabel,
                                 int valueLines = 1) {
        auto* titleLabel = new QLabel(title);
        AetherSDR::ThemeManager::instance().applyStyleSheet(
            titleLabel,
            "QLabel { color: {{color.text.secondary}}; font-size: 11px; }");
        *valueLabel = new QLabel(QStringLiteral("--"));
        (*valueLabel)->setAccessibleName(accessibleName);
        (*valueLabel)->setMinimumHeight(
            (*valueLabel)->fontMetrics().lineSpacing() * valueLines + 2);
        AetherSDR::ThemeManager::instance().applyStyleSheet(
            *valueLabel,
            "QLabel { color: {{color.text.primary}}; font-weight: 700; }");
        const int row = metricRow * 2;
        waveformSummaryGrid->addWidget(titleLabel, row, column);
        waveformSummaryGrid->addWidget(*valueLabel, row + 1, column);
    };
    addWaveformMetric(0, 0, "Mode", "Active digital voice mode",
                      &m_digitalVoiceWaveformModeLabel);
    addWaveformMetric(0, 1, "Health", "Digital voice waveform health",
                      &m_digitalVoiceWaveformHealthLabel);
    addWaveformMetric(0, 2, "RX sample rate", "Digital voice waveform receive sample rate",
                      &m_digitalVoiceWaveformRateLabel);
    addWaveformMetric(1, 0, "VITA sequence gaps", "Digital voice VITA sequence gaps",
                      &m_digitalVoiceWaveformGapLabel);
    addWaveformMetric(1, 1, "Inferred source blocks", "D-STAR inferred missing source blocks",
                      &m_digitalVoiceWaveformSourceLabel);
    addWaveformMetric(1, 2, "Turnaround", "Digital voice waveform processing turnaround",
                      &m_digitalVoiceWaveformTurnaroundLabel);
    addWaveformMetric(2, 0, "RX queue depth", "Digital voice receive processing queue depth",
                      &m_digitalVoiceWaveformQueueLabel);
    addWaveformMetric(2, 1, "TX sample rate", "Digital voice transmit sample rate",
                      &m_digitalVoiceWaveformTxRateLabel);
    addWaveformMetric(2, 2, "TX encoding", "Digital voice transmit encoding quality",
                      &m_digitalVoiceWaveformTxQualityLabel, 2);
    addWaveformMetric(3, 0, "TX pre-roll / drain", "Digital voice transmit pre-roll and drain",
                      &m_digitalVoiceWaveformTxTailLabel, 2);
    waveformLayout->addWidget(waveformSummary);

    static constexpr int kDigitalVoiceGraphMinimumHeight = 190;
    m_digitalVoiceWaveformRateGraph = new TimeSeriesGraphWidget(
        "Digital Voice Waveform Rate", " ksps", waveformContent);
    m_digitalVoiceWaveformRateGraph->setMinimumHeight(kDigitalVoiceGraphMinimumHeight);
    m_digitalVoiceWaveformRateGraph->setFixedYRange(22.0, 24.5);
    m_digitalVoiceWaveformErrorGraph = new TimeSeriesGraphWidget(
        "Digital Voice Delivery Errors", "/s", waveformContent);
    m_digitalVoiceWaveformErrorGraph->setMinimumHeight(kDigitalVoiceGraphMinimumHeight);
    waveformLayout->addWidget(m_digitalVoiceWaveformRateGraph, 1);
    waveformLayout->addWidget(m_digitalVoiceWaveformErrorGraph, 1);
    m_digitalVoiceWaveformNavigationItem = addPage(
        trendsCategory,
        m_digitalVoiceWaveformTab,
        QStringLiteral("Digital Voice"),
        QStringLiteral("digital voice d-star waveform vita samples gaps delivery rx tx thumbdv"));
    m_digitalVoiceWaveformNavigationItem->setHidden(true);

    m_radeNavigationItem = addPage(
        trendsCategory,
        buildRadeTab(),
        QStringLiteral("FreeDV / RADE"),
        QStringLiteral("freedv rade digital voice modem snr sync resync frequency clock offset ppm "
                       "callsign heard end of over eoo reporter decoder encoder level clipping"));
    m_radeNavigationItem->setHidden(true);

    QWidget* logsTab = buildLogsTab();
    addPage(supportCategory, logsTab, QStringLiteral("Application Logs"),
        QStringLiteral("logs errors warnings commands status discovery support export follow live filter"));

    // TCI client list — only when a TCI server instance is available.
    QWidget* tciTab = nullptr;
#ifdef HAVE_WEBSOCKETS
    if (m_tci) {
        tciTab = buildTciTab();
        addPage(supportCategory, tciTab, QStringLiteral("TCI Clients"),
            QStringLiteral("tci websocket clients wsjt-x skimmer iq audio monitor connections messages"));
    }
#endif

    // ── Close button ─────────────────────────────────────────────────────
    auto* closeBtn = new QPushButton("Close");
    closeBtn->setFixedWidth(80);
    auto* btnRow = new QHBoxLayout;
    btnRow->addStretch();
    btnRow->addWidget(closeBtn);
    body->addLayout(btnRow);
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::accept);

    // Refresh every second
    connect(m_rangeCombo, &QComboBox::currentIndexChanged, this, [this] {
        updateCharts();
    });
    connect(navigation, &QTreeWidget::currentItemChanged, this,
            [pages, pageTitle, rangeLabel, navigation, this, logsTab, tciTab](
                QTreeWidgetItem* current, QTreeWidgetItem* previous) {
        if (!current) {
            return;
        }
        if (!current->parent()) {
            const bool movingDown = previous && navigation->itemAbove(current) == previous;
            QTreeWidgetItem* next = movingDown ? navigation->itemBelow(current)
                                               : navigation->itemAbove(current);
            // At a list edge the directional neighbour is null (e.g. arrow-up
            // onto the first category, whose itemAbove() is null) — fall back
            // to the nearest page in the opposite direction so the highlight
            // never strands on a header with no page shown.
            if (!next || !next->parent()) {
                next = movingDown ? navigation->itemAbove(current)
                                  : navigation->itemBelow(current);
            }
            if (next && next->parent()) {
                navigation->setCurrentItem(next);
            }
            return;
        }
        const int index = current->data(0, Qt::UserRole).toInt();
        pages->setCurrentIndex(index);
        pageTitle->setText(current->text(0));
        const QWidget* page = pages->widget(index);
        const bool showTimeframe = page != logsTab && page != tciTab;
        rangeLabel->setVisible(showTimeframe);
        m_rangeCombo->setVisible(showTimeframe);
    });
    connect(search, &QLineEdit::textChanged, this, [navigation](const QString& text) {
        const QString needle = text.trimmed();
        QTreeWidgetItem* firstMatch = nullptr;
        for (int i = 0; i < navigation->topLevelItemCount(); ++i) {
            QTreeWidgetItem* category = navigation->topLevelItem(i);
            bool anyVisible = false;
            for (int j = 0; j < category->childCount(); ++j) {
                QTreeWidgetItem* item = category->child(j);
                const QString haystack = item->text(0) + QStringLiteral(" ")
                    + item->data(0, Qt::UserRole + 1).toString();
                const bool matches = needle.isEmpty()
                    || haystack.contains(needle, Qt::CaseInsensitive);
                item->setHidden(!matches);
                if (matches && !firstMatch) {
                    firstMatch = item;
                }
                anyVisible = anyVisible || matches;
            }
            category->setHidden(!anyVisible);
            category->setExpanded(true);
        }
        QTreeWidgetItem* current = navigation->currentItem();
        if (firstMatch && (!current || current->isHidden())) {
            navigation->setCurrentItem(firstMatch);
            navigation->scrollToItem(firstMatch, QAbstractItemView::PositionAtCenter);
        }
    });
    auto* findAction = new QAction(this);
    findAction->setShortcut(QKeySequence::Find);
    findAction->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    connect(findAction, &QAction::triggered, search, [search] {
        search->setFocus();
        search->selectAll();
    });
    addAction(findAction);
    navigation->expandAll();
    navigation->setCurrentItem(firstItem);
    connect(&m_refreshTimer, &QTimer::timeout, this, &NetworkDiagnosticsDialog::refresh);
    m_refreshTimer.start(1000);
    connect(&m_logRefreshTimer, &QTimer::timeout, this, &NetworkDiagnosticsDialog::appendNewLogData);
    m_logRefreshTimer.start(500);
    initializeLogTail();
    refresh();
}

#ifdef HAVE_WEBSOCKETS

// TCI carries no client-identity handshake — a client is only ever known
// by its endpoint plus the streams it subscribed to. Infer a friendly
// hint from those subscriptions rather than claiming a real identity.
static QString tciRoleHint(const TciClientInfo& c)
{
    if (c.audio) return QStringLiteral("Audio (WSJT-X / digital mode)");
    if (c.iq)    return QStringLiteral("IQ stream (panadapter / SDR client)");
    if (c.rxSensors || c.txSensors)
                 return QStringLiteral("Telemetry / monitor");
    return QStringLiteral("Control only");
}

// User-assigned client aliases are stored as ONE AppSettings value holding a
// JSON {ip: name} map. The IP must NOT be used as a settings key: AppSettings
// is XML/dotted-path backed, and an address like "10.0.0.78" is an invalid
// key (segments start with a digit, ':' in IPv6) — it gets silently dropped.
static const QString kTciAliasKey = QStringLiteral("TciClientAliases");

static QHash<QString, QString> tciAliasMap()
{
    const QString raw = AppSettings::instance()
        .value(kTciAliasKey, QString()).toString();
    QHash<QString, QString> m;
    const QJsonDocument doc = QJsonDocument::fromJson(raw.toUtf8());
    if (doc.isObject()) {
        const QJsonObject o = doc.object();
        for (auto it = o.begin(); it != o.end(); ++it)
            m.insert(it.key(), it.value().toString());
    }
    return m;
}

static void tciAliasSet(const QString& ip, const QString& name)
{
    if (ip.isEmpty())
        return;
    QHash<QString, QString> m = tciAliasMap();
    if (name.isEmpty())
        m.remove(ip);
    else
        m.insert(ip, name);
    QJsonObject o;
    for (auto it = m.constBegin(); it != m.constEnd(); ++it)
        o.insert(it.key(), it.value());
    AppSettings::instance().setValue(kTciAliasKey,
        QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact)));
    AppSettings::instance().save();
}

QWidget* NetworkDiagnosticsDialog::buildTciTab()
{
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(8);

    auto* intro = new QLabel(
        "Applications currently connected to this radio's TCI server. "
        "TCI has no client-identity handshake, so clients are listed by "
        "network endpoint and the role is inferred from the streams each "
        "client has subscribed to. You can type your own label in the "
        "Name column — it is saved locally, keyed by IP address.");
    intro->setWordWrap(true);
    AetherSDR::ThemeManager::instance().applyStyleSheet(intro, "QLabel { color: {{color.text.secondary}}; }");
    layout->addWidget(intro);

    auto* clientsHdr = new QLabel(QStringLiteral("Connected clients"));
    AetherSDR::ThemeManager::instance().applyStyleSheet(clientsHdr, "QLabel { color: {{color.text.secondary}}; font-weight: bold; "
        "letter-spacing: 0.06em; }");
    layout->addWidget(clientsHdr);

    m_tciClientSummary = new QLabel;
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_tciClientSummary, "QLabel { color: {{color.text.primary}}; font-weight: bold; }");
    layout->addWidget(m_tciClientSummary);

    m_tciClientTable = new QTableWidget(0, 7, this);
    m_tciClientTable->setHorizontalHeaderLabels(
        {QStringLiteral("Name"), QStringLiteral("Endpoint"),
         QStringLiteral("Likely role"),
         QStringLiteral("Audio"), QStringLiteral("IQ"),
         QStringLiteral("RX sensors"), QStringLiteral("TX sensors")});
    m_tciClientTable->verticalHeader()->setVisible(false);
    // Only the Name column is editable (per-item flags set in
    // refreshTciClientTable); double-click or F2 to rename.
    m_tciClientTable->setEditTriggers(QAbstractItemView::DoubleClicked |
                                      QAbstractItemView::EditKeyPressed);
    m_tciClientTable->setSelectionMode(QAbstractItemView::SingleSelection);
    m_tciClientTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    auto* hh = m_tciClientTable->horizontalHeader();
    hh->setStretchLastSection(false);
    hh->setSectionResizeMode(0, QHeaderView::Stretch);            // Name
    hh->setSectionResizeMode(1, QHeaderView::ResizeToContents);   // Endpoint
    hh->setSectionResizeMode(2, QHeaderView::Stretch);            // Likely role
    for (int c = 3; c < 7; ++c)
        hh->setSectionResizeMode(c, QHeaderView::ResizeToContents);
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_tciClientTable, "QTableWidget { background: {{color.background.0}}; color: {{color.text.primary}}; "
        "gridline-color: {{color.background.1}}; border: 1px solid {{color.background.1}}; }"
        "QTableWidget::item:selected { background: #173049; }"
        "QHeaderView::section { background: {{color.background.0}}; color: {{color.text.secondary}}; "
        "border: 1px solid {{color.background.1}}; padding: 3px 6px; font-weight: bold; }");
    // Keep the roster compact (~6 rows then scroll) so the monitor below
    // gets the bulk of the page.
    m_tciClientTable->setSizePolicy(QSizePolicy::Expanding,
                                    QSizePolicy::Fixed);
    m_tciClientTable->setMaximumHeight(196);
    layout->addWidget(m_tciClientTable, 0);

    // Persist a user-assigned alias when the Name cell is edited (stored in
    // the JSON map under one valid key, keyed by client IP held in UserRole).
    // itemChanged also fires during programmatic repopulation —
    // refreshTciClientTable blocks this signal while it runs, so anything
    // arriving here is a genuine user edit.
    connect(m_tciClientTable, &QTableWidget::itemChanged, this,
            [](QTableWidgetItem* item) {
        if (!item || item->column() != 0)
            return;
        tciAliasSet(item->data(Qt::UserRole).toString(),
                    item->text().trimmed());
    });

    refreshTciClientTable();

    // Live updates while the dialog is open. Both ends are QObjects, so Qt
    // tears the connection down automatically if either is destroyed.
    if (m_tci)
        connect(m_tci, &TciServer::clientsChanged,
                this, &NetworkDiagnosticsDialog::refreshTciClientTable);

    // ── Live traffic monitor ──────────────────────────────────────────────
    auto* monHdr = new QLabel(QStringLiteral("TCI traffic monitor"));
    AetherSDR::ThemeManager::instance().applyStyleSheet(monHdr, "QLabel { color: {{color.text.secondary}}; font-weight: bold; "
        "letter-spacing: 0.06em; }");
    layout->addWidget(monHdr);

    auto* mHelp = new QLabel(QStringLiteral(
        "Live TCI traffic (both directions). Pause, then right-click a row "
        "to suppress all messages of that command — same as the standalone "
        "TCI Monitor."));
    mHelp->setWordWrap(true);
    AetherSDR::ThemeManager::instance().applyStyleSheet(mHelp, "QLabel { color: {{color.text.secondary}}; }");
    layout->addWidget(mHelp);

    const QString btnStyle = QStringLiteral(
        "QPushButton { background: #111120; border: 1px solid #203040; "
        "border-radius: 3px; color: #c8d8e8; padding: 3px 12px; }"
        "QPushButton:hover { border-color: #00b4d8; }"
        "QPushButton:checked { background: #003040; border-color: #ffaa00; "
        "color: #ffaa00; }");

    auto* tools = new QHBoxLayout;
    tools->setSpacing(6);

    m_tciPauseBtn = new QPushButton(QStringLiteral("Pause"));
    m_tciPauseBtn->setCheckable(true);
    m_tciPauseBtn->setStyleSheet(btnStyle);
    connect(m_tciPauseBtn, &QPushButton::toggled, this, [this](bool on) {
        m_tciMonitorPaused = on;
        m_tciPauseBtn->setText(on ? QStringLiteral("Paused")
                                  : QStringLiteral("Pause"));
    });
    tools->addWidget(m_tciPauseBtn);

    auto* clearBtn = new QPushButton(QStringLiteral("Clear"));
    clearBtn->setStyleSheet(btnStyle);
    connect(clearBtn, &QPushButton::clicked, this, [this] {
        if (m_tciLogTable) m_tciLogTable->setRowCount(0);
    });
    tools->addWidget(clearBtn);

    auto* saveBtn = new QPushButton(QStringLiteral("Save log…"));
    saveBtn->setStyleSheet(btnStyle);
    connect(saveBtn, &QPushButton::clicked,
            this, &NetworkDiagnosticsDialog::onTciSaveLog);
    tools->addWidget(saveBtn);

    tools->addStretch(1);
    m_tciSuppressLabel = new QLabel;
    m_tciSuppressLabel->setStyleSheet("QLabel { color: #ffaa00; }");
    tools->addWidget(m_tciSuppressLabel);
    auto* clrSupBtn = new QPushButton(QStringLiteral("Clear suppressions"));
    clrSupBtn->setStyleSheet(btnStyle);
    connect(clrSupBtn, &QPushButton::clicked, this, [this] {
        m_tciSuppressed.clear();
        AppSettings::instance().setValue(
            QStringLiteral("TciMonitorSuppressed"), QString());
        AppSettings::instance().save();
        refreshTciSuppressLabel();
    });
    tools->addWidget(clrSupBtn);
    layout->addLayout(tools);

    // Restore persisted suppressions (JSON array under one valid key).
    {
        const QJsonDocument d = QJsonDocument::fromJson(
            AppSettings::instance()
                .value(QStringLiteral("TciMonitorSuppressed"), QString())
                .toString().toUtf8());
        if (d.isArray())
            for (const QJsonValue& v : d.array())
                m_tciSuppressed.insert(v.toString());
    }

    m_tciLogTable = new QTableWidget(0, 3, this);
    m_tciLogTable->setHorizontalHeaderLabels(
        {QStringLiteral("Time"), QStringLiteral("Dir/Cmd"),
         QStringLiteral("Message")});
    m_tciLogTable->verticalHeader()->setVisible(false);
    m_tciLogTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_tciLogTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_tciLogTable->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_tciLogTable->setShowGrid(false);
    m_tciLogTable->horizontalHeader()->setStretchLastSection(true);
    m_tciLogTable->setColumnWidth(0, 96);
    m_tciLogTable->setColumnWidth(1, 150);
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_tciLogTable, "QTableWidget { background: #07070e; color: #dde6f0; "
        "border: 1px solid {{color.background.1}}; font-family: Consolas, monospace; "
        "font-size: 11px; gridline-color: transparent; }"
        "QTableWidget::item:selected { background: #173049; }"
        "QHeaderView::section { background: {{color.background.0}}; color: {{color.text.secondary}}; "
        "border: 1px solid {{color.background.1}}; padding: 2px 6px; }");
    m_tciLogTable->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_tciLogTable, &QTableWidget::customContextMenuRequested,
            this, &NetworkDiagnosticsDialog::onTciLogContextMenu);
    layout->addWidget(m_tciLogTable, 1);

    refreshTciSuppressLabel();

    if (m_tci)
        connect(m_tci, &TciServer::tciMessage,
                this, &NetworkDiagnosticsDialog::appendTciMessage);

    return page;
}

void NetworkDiagnosticsDialog::refreshTciClientTable()
{
    if (!m_tci || !m_tciClientTable)
        return;

    const QVector<TciClientInfo> list = m_tci->connectedClients();

    // Repopulating fires itemChanged for every setItem — suppress it so the
    // alias-persist handler only ever sees real user edits.
    const QHash<QString, QString> aliases = tciAliasMap();

    QSignalBlocker block(m_tciClientTable);
    m_tciClientTable->setRowCount(list.size());

    auto readOnly = [](const QString& text, bool centre = false) {
        auto* it = new QTableWidgetItem(text);
        it->setFlags(it->flags() & ~Qt::ItemIsEditable);
        if (centre)
            it->setTextAlignment(Qt::AlignCenter);
        return it;
    };

    for (int r = 0; r < list.size(); ++r) {
        const TciClientInfo& c = list[r];

        auto* nameItem = new QTableWidgetItem(aliases.value(c.peerAddress));
        nameItem->setData(Qt::UserRole, c.peerAddress);
        nameItem->setFlags(nameItem->flags() | Qt::ItemIsEditable);
        nameItem->setToolTip(QStringLiteral(
            "Your own label for this client (saved locally, keyed by IP)"));
        m_tciClientTable->setItem(r, 0, nameItem);

        m_tciClientTable->setItem(r, 1, readOnly(
            c.peerAddress + QStringLiteral(":") + QString::number(c.peerPort)));
        m_tciClientTable->setItem(r, 2, readOnly(tciRoleHint(c)));
        const QString audio = c.audio
            ? (c.audioReceiver < 0
                   ? QStringLiteral("Yes (all RX)")
                   : QStringLiteral("Yes (RX %1)").arg(c.audioReceiver))
            : QStringLiteral("—");
        m_tciClientTable->setItem(r, 3, readOnly(audio, true));
        m_tciClientTable->setItem(r, 4, readOnly(c.iq        ? QStringLiteral("Yes") : QStringLiteral("—"), true));
        m_tciClientTable->setItem(r, 5, readOnly(c.rxSensors ? QStringLiteral("Yes") : QStringLiteral("—"), true));
        m_tciClientTable->setItem(r, 6, readOnly(c.txSensors ? QStringLiteral("Yes") : QStringLiteral("—"), true));
    }

    const int n = list.size();
    m_tciClientSummary->setText(
        n == 0 ? QStringLiteral("No TCI clients connected")
               : QStringLiteral("%1 client%2 connected")
                     .arg(n).arg(n == 1 ? QString() : QStringLiteral("s")));
}

// Colour a raw TCI line by its command family — same palette as the
// standalone TCI Monitor so the embedded view reads identically.
static QString tciLineColor(const QString& line)
{
    const int colon = line.indexOf(QLatin1Char(':'));
    const QString cmd =
        (colon < 0 ? line : line.left(colon)).trimmed().toLower();
    if (cmd == "vfo")                              return QStringLiteral("#00d8ef");
    if (cmd == "mode" || cmd == "modulation")      return QStringLiteral("#00d8ef");
    if (cmd == "spot")                             return QStringLiteral("#4cff7c");
    if (cmd == "spot_delete" || cmd == "spot_clear") return QStringLiteral("#ffaa00");
    if (cmd == "start" || cmd == "ready" || cmd == "protocol")
                                                   return QStringLiteral("#6b8099");
    if (cmd.contains("error"))                     return QStringLiteral("#ff5050");
    return QStringLiteral("#dde6f0");
}

static QString tciCmdOf(const QString& line)
{
    const int colon = line.indexOf(QLatin1Char(':'));
    return (colon < 0 ? line : line.left(colon)).trimmed().toLower();
}

void NetworkDiagnosticsDialog::appendTciMessage(const QString& direction,
                                                const QString& text)
{
    if (!m_tciLogTable || m_tciMonitorPaused)
        return;

    const QString stamp =
        QTime::currentTime().toString(QStringLiteral("HH:mm:ss.zzz"));
    const bool rx = (direction == QLatin1String("rx"));
    const QString dirTag = rx ? QStringLiteral("▶ ")   // ▶
                              : QStringLiteral("◀ ");   // ◀

    // One row per semicolon-delimited command so colour + suppression work
    // per command, exactly like the standalone monitor.
    const QStringList cmds = text.split(QLatin1Char(';'), Qt::SkipEmptyParts);
    for (const QString& raw : cmds) {
        const QString cmd = raw.trimmed();
        if (cmd.isEmpty())
            continue;
        const QString prefix = tciCmdOf(cmd);
        if (m_tciSuppressed.contains(prefix))
            continue;

        constexpr int kMaxRows = 20000;   // rolling window, bound memory
        if (m_tciLogTable->rowCount() >= kMaxRows)
            m_tciLogTable->removeRow(0);

        const int row = m_tciLogTable->rowCount();
        m_tciLogTable->insertRow(row);
        const QColor colour(tciLineColor(cmd));

        auto* tItem = new QTableWidgetItem(stamp);
        tItem->setForeground(QColor(QStringLiteral("#6b8099")));
        auto* cItem = new QTableWidgetItem(dirTag + prefix);
        cItem->setForeground(rx ? QColor(QStringLiteral("#9cff00"))
                                : QColor(QStringLiteral("#7c9cff")));
        auto* mItem = new QTableWidgetItem(cmd);
        mItem->setForeground(colour);
        m_tciLogTable->setItem(row, 0, tItem);
        m_tciLogTable->setItem(row, 1, cItem);
        m_tciLogTable->setItem(row, 2, mItem);
    }
    m_tciLogTable->scrollToBottom();
}

void NetworkDiagnosticsDialog::onTciLogContextMenu(const QPoint& pos)
{
    if (!m_tciLogTable)
        return;
    const QModelIndex idx = m_tciLogTable->indexAt(pos);
    const auto selected = m_tciLogTable->selectionModel()->selectedRows();
    QList<QPersistentModelIndex> selectedRows;
    selectedRows.reserve(selected.size());
    for (const QModelIndex& row : selected) {
        selectedRows.append(QPersistentModelIndex(row));
    }

    QString cmdHere;
    if (idx.isValid()) {
        if (auto* it = m_tciLogTable->item(idx.row(), 2))
            cmdHere = tciCmdOf(it->text());
    }

    const QPointer<NetworkDiagnosticsDialog> self(this);
    const QPointer<QTableWidget> table(m_tciLogTable);
    ScopedChildWidget<QMenu> menuOwner(this);
    QMenu& menu = *menuOwner.get();
    QAction* removeAct = nullptr;
    if (!selectedRows.isEmpty()) {
        removeAct = menu.addAction(selectedRows.size() == 1
            ? QStringLiteral("Remove this row")
            : QStringLiteral("Remove %1 selected rows").arg(selectedRows.size()));
    }
    QAction* suppressAct = nullptr;
    if (!cmdHere.isEmpty())
        suppressAct = menu.addAction(
            QStringLiteral("Suppress all '%1' messages").arg(cmdHere));
    if (!menu.actions().isEmpty())
        menu.addSeparator();
    QAction* clearAct = menu.addAction(QStringLiteral("Clear log"));

    QAction* chosen = menu.exec(m_tciLogTable->viewport()->mapToGlobal(pos));
    if (!self || !menuOwner || !table
        || self->m_tciLogTable != table.data() || !chosen) {
        return;
    }
    if (chosen == clearAct) {
        table->setRowCount(0);
    } else if (removeAct && chosen == removeAct) {
        QList<int> rows;
        for (const QPersistentModelIndex& row : selectedRows) {
            if (row.isValid() && row.model() == table->model()) {
                rows << row.row();
            }
        }
        std::sort(rows.begin(), rows.end(), std::greater<int>());
        for (int r : rows) {
            if (r >= 0 && r < table->rowCount()) {
                table->removeRow(r);
            }
        }
    } else if (suppressAct && chosen == suppressAct) {
        self->tciSuppress(cmdHere);
    }
}

void NetworkDiagnosticsDialog::tciSuppress(const QString& cmd)
{
    if (cmd.isEmpty() || !m_tciLogTable)
        return;
    m_tciSuppressed.insert(cmd);
    // Drop existing rows of this command for instant relief.
    for (int r = m_tciLogTable->rowCount() - 1; r >= 0; --r) {
        auto* it = m_tciLogTable->item(r, 2);
        if (it && tciCmdOf(it->text()) == cmd)
            m_tciLogTable->removeRow(r);
    }
    // Serialise sorted so the on-disk JSON is stable across saves
    // (QSet iteration order is not deterministic).
    QStringList sorted(m_tciSuppressed.begin(), m_tciSuppressed.end());
    sorted.sort();
    QJsonArray arr;
    for (const QString& s : sorted) arr.append(s);
    AppSettings::instance().setValue(QStringLiteral("TciMonitorSuppressed"),
        QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact)));
    AppSettings::instance().save();
    refreshTciSuppressLabel();
}

void NetworkDiagnosticsDialog::refreshTciSuppressLabel()
{
    if (!m_tciSuppressLabel)
        return;
    if (m_tciSuppressed.isEmpty()) {
        m_tciSuppressLabel->clear();
        return;
    }
    QStringList s(m_tciSuppressed.begin(), m_tciSuppressed.end());
    s.sort();
    m_tciSuppressLabel->setText(
        QStringLiteral("Suppressed: %1").arg(s.join(QStringLiteral(", "))));
}

void NetworkDiagnosticsDialog::onTciSaveLog()
{
    if (!m_tciLogTable)
        return;
    const QPointer<NetworkDiagnosticsDialog> self(this);
    const QPointer<QTableWidget> table(m_tciLogTable);
    const QString stamp =
        QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
    const QString dir =
        QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    const QString suggested =
        QStringLiteral("%1/tci-monitor-%2.log").arg(dir, stamp);
    const QString path = QFileDialog::getSaveFileName(
        this, QStringLiteral("Save TCI log"), suggested,
        QStringLiteral("Log files (*.log);;All files (*)"));
    if (!self || !table || self->m_tciLogTable != table.data() || path.isEmpty()) {
        return;
    }
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) {
        qWarning() << "TCI monitor: cannot write" << path;
        return;
    }
    QTextStream ts(&f);
    for (int r = 0; r < table->rowCount(); ++r) {
        const auto* t = table->item(r, 0);
        const auto* c = table->item(r, 1);
        const auto* m = table->item(r, 2);
        ts << (t ? t->text() : QString()) << '\t'
           << (c ? c->text() : QString()) << '\t'
           << (m ? m->text() : QString()) << '\n';
    }
}

#else  // !HAVE_WEBSOCKETS — keep symbols defined for the linker

QWidget* NetworkDiagnosticsDialog::buildTciTab() { return new QWidget(this); }
void     NetworkDiagnosticsDialog::refreshTciClientTable() {}
void     NetworkDiagnosticsDialog::appendTciMessage(const QString&,
                                                    const QString&) {}
void     NetworkDiagnosticsDialog::onTciSaveLog() {}
void     NetworkDiagnosticsDialog::onTciLogContextMenu(const QPoint&) {}
void     NetworkDiagnosticsDialog::tciSuppress(const QString&) {}
void     NetworkDiagnosticsDialog::refreshTciSuppressLabel() {}

#endif

QWidget* NetworkDiagnosticsDialog::buildLogsTab()
{
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(8);

    auto* filterGroup = makeDiagnosticsPanel("Filter Categories", page);
    auto* filterGrid = new QGridLayout;
    filterGrid->setContentsMargins(0, 0, 0, 0);
    filterGrid->setHorizontalSpacing(12);
    filterGrid->setVerticalSpacing(4);
    addDiagnosticsPanelContent(filterGroup, filterGrid);

    auto* allCategories = new QCheckBox("General", filterGroup);
    allCategories->setProperty("logCategory", QStringLiteral("default"));
    allCategories->setChecked(true);
    allCategories->setToolTip("Uncategorized Qt log output");
    filterGrid->addWidget(allCategories, 0, 0);
    m_logCategoryCheckboxes.push_back(allCategories);
    m_visibleLogCategories.insert(QStringLiteral("default"));
    connect(allCategories, &QCheckBox::toggled, this, [this](bool on) {
        if (on) {
            m_visibleLogCategories.insert(QStringLiteral("default"));
        } else {
            m_visibleLogCategories.remove(QStringLiteral("default"));
        }
        rebuildLogView();
    });

    const QList<LogManager::Category> categories = LogManager::instance().categories();
    constexpr int kColumns = 4;
    int index = 1;
    for (const LogManager::Category& category : categories) {
        auto* checkbox = new QCheckBox(category.label, filterGroup);
        checkbox->setProperty("logCategory", category.id);
        checkbox->setChecked(true);
        checkbox->setToolTip(QString("%1\nCategory: %2").arg(category.description, category.id));
        m_logCategoryCheckboxes.push_back(checkbox);
        m_visibleLogCategories.insert(category.id);
        filterGrid->addWidget(checkbox, index / kColumns, index % kColumns);
        connect(checkbox, &QCheckBox::toggled, this, [this, id = category.id](bool on) {
            if (on) {
                m_visibleLogCategories.insert(id);
            } else {
                m_visibleLogCategories.remove(id);
            }
            rebuildLogView();
        });
        ++index;
    }
    layout->addWidget(filterGroup);

    auto* filterButtonRow = new QHBoxLayout;
    auto* selectAllBtn = new QPushButton("Select All", page);
    auto* deselectAllBtn = new QPushButton("Deselect All", page);
    selectAllBtn->setMinimumHeight(32);
    deselectAllBtn->setMinimumHeight(32);
    connect(selectAllBtn, &QPushButton::clicked, this, [this]() {
        setAllLogCategoriesVisible(true);
    });
    connect(deselectAllBtn, &QPushButton::clicked, this, [this]() {
        setAllLogCategoriesVisible(false);
    });
    filterButtonRow->addWidget(selectAllBtn);
    filterButtonRow->addWidget(deselectAllBtn);
    filterButtonRow->addStretch();
    layout->addLayout(filterButtonRow);

    auto* infoRow = new QHBoxLayout;
    m_logPathLabel = new QLabel(page);
    m_logPathLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_logPathLabel, "QLabel { color: {{color.text.secondary}}; font-size: 11px; }");
    infoRow->addWidget(m_logPathLabel, 1);

    m_logLiveToggle = new QPushButton("Live", page);
    m_logLiveToggle->setCheckable(true);
    m_logLiveToggle->setChecked(true);
    m_logLiveToggle->setFixedWidth(92);
    m_logLiveToggle->setToolTip("Live follows the newest log output. Turn it off to inspect older lines.");
    connect(m_logLiveToggle, &QPushButton::toggled, this, [this](bool live) {
        setLogFollowLive(live);
    });
    infoRow->addWidget(m_logLiveToggle);
    layout->addLayout(infoRow);

    m_logViewer = new QPlainTextEdit(page);
    m_logViewer->setReadOnly(true);
    m_logViewer->setLineWrapMode(QPlainTextEdit::NoWrap);
    m_logViewer->setMaximumBlockCount(2500);
    new LogSyntaxHighlighter(m_logViewer->document());
    layout->addWidget(m_logViewer, 1);

    connect(m_logViewer->verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int value) {
        if (m_handlingLogScroll || !m_logViewer) {
            return;
        }
        if (value < m_logViewer->verticalScrollBar()->maximum()) {
            setLogFollowLive(false);
        }
    });

    return page;
}

void NetworkDiagnosticsDialog::initializeLogTail()
{
    const QString logPath = LogManager::instance().logFilePath();
    if (m_logPathLabel) {
        m_logPathLabel->setText(QString("Log: %1").arg(logPath));
    }

    m_logFile.close();
    m_logFile.setFileName(logPath);
    m_logOffset = 0;
    m_logPartialLine.clear();
    m_logLines.clear();

    if (!reopenLogFile(false)) {
        rebuildLogView();
        return;
    }

    static constexpr qint64 kInitialTailBytes = 128 * 1024;
    const qint64 size = m_logFile.size();
    if (size > kInitialTailBytes) {
        m_logFile.seek(size - kInitialTailBytes);
        m_logFile.readLine();
    }
    m_logOffset = m_logFile.pos();
    appendNewLogData();
}

bool NetworkDiagnosticsDialog::reopenLogFile(bool keepExistingLines)
{
    const QString logPath = LogManager::instance().logFilePath();
    if (m_logPathLabel) {
        m_logPathLabel->setText(QString("Log: %1").arg(logPath));
    }

    m_logFile.close();
    m_logFile.setFileName(logPath);
    m_logOffset = 0;
    m_logPartialLine.clear();
    if (!keepExistingLines) {
        m_logLines.clear();
        if (m_logViewer) {
            m_logViewer->clear();
        }
    }

    if (!m_logFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
        if (m_lastReopenFailurePath != logPath) {
            addLogLine(QString("[--:--:--.---] WRN default: Unable to open log file: %1").arg(logPath));
            m_lastReopenFailurePath = logPath;
        }
        return false;
    }

    m_lastReopenFailurePath.clear();
    return true;
}

void NetworkDiagnosticsDialog::appendNewLogData()
{
    if (!m_logViewer) {
        return;
    }

    const QString currentLogPath = LogManager::instance().logFilePath();
    if (!m_logFile.isOpen() || m_logFile.fileName() != currentLogPath) {
        if (!reopenLogFile(true)) {
            rebuildLogView();
            return;
        }
    }

    const QFileInfo pathInfo(currentLogPath);
    if (!pathInfo.exists()) {
        if (!reopenLogFile(true)) {
            rebuildLogView();
            return;
        }
    }

    const qint64 size = pathInfo.exists() ? pathInfo.size() : m_logFile.size();
    if (size < m_logOffset) {
        if (!reopenLogFile(false)) {
            rebuildLogView();
            return;
        }
        m_logFile.seek(0);
        m_logOffset = 0;
        m_logPartialLine.clear();
        addLogLine(QString("[--:--:--.---] INF default: Log file was reset; following from the beginning"));
    } else if (m_logFile.pos() != m_logOffset) {
        m_logFile.seek(m_logOffset);
    }

    const QByteArray bytes = m_logFile.readAll();
    if (bytes.isEmpty()) {
        return;
    }
    m_logOffset = m_logFile.pos();
    appendLogText(QString::fromUtf8(bytes));
}

void NetworkDiagnosticsDialog::appendLogText(const QString& text)
{
    QString pending = QString::fromUtf8(m_logPartialLine) + text;
    m_logPartialLine.clear();

    int start = 0;
    while (start < pending.size()) {
        const int newline = pending.indexOf('\n', start);
        if (newline < 0) {
            m_logPartialLine = pending.mid(start).toUtf8();
            break;
        }
        addLogLine(pending.mid(start, newline - start).trimmed());
        start = newline + 1;
    }
}

void NetworkDiagnosticsDialog::addLogLine(const QString& line)
{
    if (line.isEmpty()) {
        return;
    }

    const LogLine logLine{line, logCategoryFromLine(line)};
    m_logLines.push_back(logLine);
    static constexpr qsizetype kMaxStoredLines = 5000;
    while (m_logLines.size() > kMaxStoredLines) {
        m_logLines.removeFirst();
    }

    if (!m_logFollowLive || !logLineVisible(logLine) || !m_logViewer) {
        return;
    }

    m_logViewer->appendPlainText(logLine.text);
    m_handlingLogScroll = true;
    m_logViewer->verticalScrollBar()->setValue(m_logViewer->verticalScrollBar()->maximum());
    m_handlingLogScroll = false;
}

void NetworkDiagnosticsDialog::rebuildLogView()
{
    if (!m_logViewer) {
        return;
    }

    const bool wasFollowing = m_logFollowLive;
    m_handlingLogScroll = true;
    m_logViewer->clear();
    QStringList visibleLines;
    visibleLines.reserve(m_logLines.size());
    for (const LogLine& line : m_logLines) {
        if (logLineVisible(line)) {
            visibleLines.push_back(line.text);
        }
    }
    m_logViewer->setPlainText(visibleLines.join('\n'));
    if (wasFollowing) {
        m_logViewer->verticalScrollBar()->setValue(m_logViewer->verticalScrollBar()->maximum());
    }
    m_handlingLogScroll = false;
}

bool NetworkDiagnosticsDialog::logLineVisible(const LogLine& line) const
{
    return m_visibleLogCategories.contains(line.category);
}

QString NetworkDiagnosticsDialog::logCategoryFromLine(const QString& line) const
{
    static const QRegularExpression categoryRe(QStringLiteral("^\\[[^\\]]+\\]\\s+\\S+\\s+([^:]+):"));
    const QRegularExpressionMatch match = categoryRe.match(line);
    if (!match.hasMatch()) {
        return QStringLiteral("default");
    }

    QString category = match.captured(1).trimmed();
    if (category.isEmpty()) {
        return QStringLiteral("default");
    }
    return category;
}

void NetworkDiagnosticsDialog::setLogFollowLive(bool on)
{
    m_logFollowLive = on;
    if (m_logLiveToggle) {
        const QSignalBlocker blocker(m_logLiveToggle);
        m_logLiveToggle->setChecked(on);
        m_logLiveToggle->setText(on ? "Live" : "Paused");
        m_logLiveToggle->setToolTip(on
            ? "Live follows the newest log output. Turn it off to inspect older lines."
            : "Paused. Turn Live back on to jump to the newest log output.");
    }
    if (on && m_logViewer) {
        rebuildLogView();
        m_handlingLogScroll = true;
        m_logViewer->verticalScrollBar()->setValue(m_logViewer->verticalScrollBar()->maximum());
        m_handlingLogScroll = false;
    }
}

void NetworkDiagnosticsDialog::setAllLogCategoriesVisible(bool visible)
{
    m_visibleLogCategories.clear();
    for (QCheckBox* checkbox : m_logCategoryCheckboxes) {
        if (!checkbox) {
            continue;
        }
        const QString category = checkbox->property("logCategory").toString();
        if (visible && !category.isEmpty()) {
            m_visibleLogCategories.insert(category);
        }
        const QSignalBlocker blocker(checkbox);
        checkbox->setChecked(visible);
    }
    rebuildLogView();
}

static QString formatDrop(const PanadapterStream::CategoryStats& cs)
{
    if (cs.packets == 0) {
        return "0 / 0";
    }
    const double pct = (cs.errors * 100.0) / cs.packets;
    return QString("%1 / %2 (%3%)").arg(cs.errors).arg(cs.packets).arg(pct, 0, 'f', 2);
}

static double lossPercent(const PanadapterStream::CategoryStats& cs)
{
    if (cs.packets <= 0) {
        return 0.0;
    }
    return (cs.errors * 100.0) / cs.packets;
}

static double kbpsFromBytes(qint64 bytesDelta, double elapsedSeconds)
{
    if (bytesDelta <= 0 || elapsedSeconds <= 0.0) {
        return 0.0;
    }
    return (bytesDelta * 8.0) / (1000.0 * elapsedSeconds);
}

static double audioBufferMs(qsizetype bytes, int sampleRate)
{
    if (sampleRate <= 0) {
        return 0.0;
    }

    static constexpr int kStereoChannels = 2;
    static constexpr int kFloatBytesPerSample = 4;
    return (bytes * 1000.0) / (sampleRate * kStereoChannels * kFloatBytesPerSample);
}

static QString formatAudioBuffer(qsizetype bytes, int sampleRate)
{
    if (sampleRate <= 0) {
        return QString("%1 bytes").arg(bytes);
    }

    const double ms = audioBufferMs(bytes, sampleRate);
    return QString("%1 bytes (%2 ms)").arg(bytes).arg(ms, 0, 'f', 1);
}

static QString formatMsValue(int value)
{
    return value < 1 ? "< 1 ms" : QString("%1 ms").arg(value);
}

static QString formatPacketClassCode(quint16 pcc)
{
    return QStringLiteral("0x%1")
        .arg(QString::number(pcc, 16).toUpper().rightJustified(4, QLatin1Char('0')));
}

static QString formatAudioCodec(quint16 pcc)
{
    switch (pcc) {
    case 0x03E3u:
        return "Stereo PCM";
    case 0x0123u:
        return "Reduced PCM";
    case 0x8005u:
        return "Opus";
    default:
        return "Unknown audio";
    }
}

static QString formatStreamId(quint32 streamId)
{
    return QStringLiteral("0x%1")
        .arg(QString::number(streamId, 16).toUpper().rightJustified(8, QLatin1Char('0')));
}

static QString formatFeedRate(double hz, int streamCount = 1)
{
    if (hz <= 0.0) {
        return "Waiting for audio";
    }
    QString suffix;
    if (streamCount > 1) {
        suffix = " avg / stream";
    }
    if (hz >= 1000.0) {
        return QString("%1 kHz%2").arg(hz / 1000.0, 0, 'f', 1).arg(suffix);
    }
    return QString("%1 Hz%2").arg(hz, 0, 'f', 1).arg(suffix);
}

static QString formatFeedDeficit(double deficitMs)
{
    if (std::abs(deficitMs) < 1.0) {
        return "On time";
    }
    if (deficitMs < 0.0) {
        return QString("%1 ms ahead").arg(std::abs(deficitMs), 0, 'f', 1);
    }
    return QString("%1 ms behind").arg(deficitMs, 0, 'f', 1);
}

static QString formatLateArrivals(qint64 latePackets, double latePacketsPerSecond)
{
    if (latePackets <= 0 && latePacketsPerSecond <= 0.0) {
        return "None";
    }
    return QString("%1 late (%2/s)")
        .arg(latePackets)
        .arg(latePacketsPerSecond, 0, 'f', 1);
}

static QStringList audibleSliceLabels(const RadioModel* model)
{
    QStringList labels;
    if (!model) {
        return labels;
    }

    const QList<SliceModel*> slices = model->slices();
    for (const SliceModel* slice : slices) {
        if (!slice || slice->audioMute() || slice->audioGain() <= 0.5f) {
            continue;
        }
        labels.push_back(slice->letter());
    }
    labels.removeDuplicates();
    std::sort(labels.begin(), labels.end(), [](const QString& a, const QString& b) {
        return QString::localeAwareCompare(a, b) < 0;
    });
    return labels;
}

static QString formatSliceMix(const QStringList& sliceLabels)
{
    if (sliceLabels.isEmpty()) {
        return "no unmuted slices";
    }
    return QString("slice%1 %2")
        .arg(sliceLabels.size() == 1 ? "" : "s")
        .arg(sliceLabels.join(", "));
}

static QString formatAudioStream(const NetworkDiagnosticsSample& sample,
                                 const QStringList& sliceLabels)
{
    if (sample.audioStreamCount <= 0) {
        return "Waiting for RX audio";
    }

    const QString streamText = QString("%1 speaker stream%2")
        .arg(sample.audioStreamCount)
        .arg(sample.audioStreamCount == 1 ? "" : "s");
    return QString("%1 carrying %2, %3")
        .arg(streamText,
             formatSliceMix(sliceLabels),
             formatAudioCodec(sample.audioPacketClassCode));
}

static QString formatAudioSupportDetails(int streamCount, const QStringList& sliceLabels)
{
    if (streamCount <= 0) {
        return "No RX audio packets seen yet.";
    }
    return QString("The radio sends PC speaker audio as a mixed remote_audio_rx stream. "
                   "Slice audio is mixed before the packet stream, so per-slice packet timing is not available here. "
                   "The Audio Health page shows the transport stream rows; current mix: %1.")
        .arg(formatSliceMix(sliceLabels));
}

static QString formatAudioStreamSource(const QStringList& sliceLabels)
{
    if (sliceLabels.isEmpty()) {
        return "Speaker mix (no unmuted slices)";
    }
    return QString("Speaker mix: %1").arg(formatSliceMix(sliceLabels));
}

static QString formatAudioStreamFormat(quint16 pcc)
{
    return QString("%1 (%2)")
        .arg(formatAudioCodec(pcc),
             formatPacketClassCode(pcc));
}

enum class AudioHealthState {
    Waiting,
    NoRecentAudio,
    Measuring,
    SlowDelivery,
    RepeatedLatePackets,
    PacketGaps,
    BufferLow,
    Healthy,
};

struct AudioHealthStatus {
    AudioHealthState state{AudioHealthState::Waiting};
    QString text;
};

static AudioHealthStatus formatAudioHealth(const NetworkDiagnosticsSample& sample)
{
    if (sample.audioStreamCount <= 0) {
        return {AudioHealthState::Waiting, "Waiting for RX audio"};
    }
    if (sample.audioLastPacketAgeMs > 1000) {
        return {AudioHealthState::NoRecentAudio, "No recent RX audio"};
    }
    if (sample.audioFeedRateHz <= 0.0) {
        return {AudioHealthState::Measuring, "Measuring RX audio"};
    }

    const bool underfed = sample.audioFeedDeficitMs >= 20.0
        || sample.audioFeedRateHz < AudioEngine::DEFAULT_SAMPLE_RATE * 0.95;
    if (underfed) {
        return {AudioHealthState::SlowDelivery, "Audio stream is arriving too slowly"};
    }
    const bool recurringLatePackets = sample.audioLatePacketsPerSecond >= 2.0
        || (sample.audioLatePacketsPerSecond >= 1.0 && sample.audioFeedDeficitMs >= 10.0);
    if (recurringLatePackets) {
        return {AudioHealthState::RepeatedLatePackets, "Audio packets are repeatedly late"};
    }
    if (sample.audioPacketGaps > 0) {
        return {AudioHealthState::PacketGaps, "Audio packet gaps detected"};
    }
    if (sample.underrunsPerSecond > 0.0) {
        return {AudioHealthState::BufferLow, "Playback buffer ran low recently"};
    }
    return {AudioHealthState::Healthy, "Healthy"};
}

static QString audioHealthStyle(AudioHealthState state)
{
    switch (state) {
    case AudioHealthState::Healthy:
        return "QLabel { color: #64d36e; font-weight: 700; }";
    case AudioHealthState::SlowDelivery:
    case AudioHealthState::PacketGaps:
        return "QLabel { color: #ff6b6b; font-weight: 700; }";
    case AudioHealthState::Waiting:
    case AudioHealthState::NoRecentAudio:
    case AudioHealthState::Measuring:
        return "QLabel { color: #8d99ad; font-weight: 700; }";
    case AudioHealthState::RepeatedLatePackets:
    case AudioHealthState::BufferLow:
        return "QLabel { color: #e8b977; font-weight: 700; }";
    }
    return "QLabel { color: #8d99ad; font-weight: 700; }";
}

NetworkDiagnosticsHistory::NetworkDiagnosticsHistory(RadioModel* model, AudioEngine* audio, QObject* parent)
    : QObject(parent)
    , m_model(model)
    , m_audio(audio)
{
    m_lastRxBytes = m_model->rxBytes();
    m_lastTxBytes = m_model->txBytes();
    m_lastSampleMs = QDateTime::currentMSecsSinceEpoch();
    m_lastAudioUnderrunCount = m_audio ? m_audio->rxBufferUnderrunCount() : 0;
    for (int i = 0; i < PanadapterStream::CatCount; ++i) {
        m_lastCatBytes[i] = m_model->categoryStats(static_cast<PanadapterStream::StreamCategory>(i)).bytes;
    }

    connect(&m_sampleTimer, &QTimer::timeout, this, [this] {
        sampleNow();
    });
    m_sampleTimer.start(1000);

    connect(m_model, &RadioModel::adaptiveThrottleChanged,
            this, [this](bool active, int fpsCap) {
        m_currentFpsCap = active ? fpsCap : 0;
        ThrottleEvent ev;
        ev.timestampMs = QDateTime::currentMSecsSinceEpoch();
        ev.active      = active;
        ev.fpsCap      = fpsCap;
        m_throttleEvents.push_back(ev);
        if (active) ++m_throttleSessionCount;
    });

    // Seed adaptive-throttle state from the model in case the dialog opens
    // while throttle is already engaged; without this seed the badge,
    // step graph, and Details subsection would stay empty until the next
    // adaptiveThrottleChanged transition — which may not arrive for a while
    // on a stably-degraded link.
    m_currentFpsCap = m_model->currentAdaptiveFpsCap();
    if (m_currentFpsCap > 0) {
        ThrottleEvent ev;
        ev.timestampMs = QDateTime::currentMSecsSinceEpoch();
        ev.active      = true;
        ev.fpsCap      = m_currentFpsCap;
        m_throttleEvents.push_back(ev);
        ++m_throttleSessionCount;
    }

    sampleNow();
}

NetworkDiagnosticsSample NetworkDiagnosticsHistory::latestSample() const
{
    return m_samples.isEmpty() ? NetworkDiagnosticsSample{} : m_samples.last();
}

void NetworkDiagnosticsHistory::sampleNow()
{
    NetworkDiagnosticsSample sample;
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const double elapsedSeconds = std::max(0.001, (nowMs - m_lastSampleMs) / 1000.0);
    sample.timestampMs = nowMs;
    // -1 means "this transport has no round trip to time", so the trace can be
    // omitted rather than drawn as a flat 0 ms line. See the latency series.
    sample.rttMs = m_model->hasLinkRtt() ? m_model->lastPingRtt() : -1;
    if (m_model->linkRttUs() >= 0)
        sample.rttMsFine = m_model->linkRttUs() / 1000.0;

    static constexpr PanadapterStream::StreamCategory cats[] = {
        PanadapterStream::CatAudio, PanadapterStream::CatFFT,
        PanadapterStream::CatWaterfall, PanadapterStream::CatMeter
    };

    for (PanadapterStream::StreamCategory cat : cats) {
        PanadapterStream::CategoryStats cs = m_model->categoryStats(cat);
        const qint64 delta = std::max<qint64>(0, cs.bytes - m_lastCatBytes[cat]);
        m_lastCatBytes[cat] = cs.bytes;
        const double rateKbps = kbpsFromBytes(delta, elapsedSeconds);
        if (cat == PanadapterStream::CatAudio) {
            sample.audioKbps = rateKbps;
            sample.audioLossPct = lossPercent(cs);
        } else if (cat == PanadapterStream::CatFFT) {
            sample.fftKbps = rateKbps;
            sample.fftLossPct = lossPercent(cs);
        } else if (cat == PanadapterStream::CatWaterfall) {
            sample.waterfallKbps = rateKbps;
            sample.waterfallLossPct = lossPercent(cs);
        } else if (cat == PanadapterStream::CatMeter) {
            sample.meterKbps = rateKbps;
            sample.meterLossPct = lossPercent(cs);
        }
    }

    {
        PanadapterStream::CategoryStats cs = m_model->categoryStats(PanadapterStream::CatDAX);
        const qint64 delta = std::max<qint64>(0, cs.bytes - m_lastCatBytes[PanadapterStream::CatDAX]);
        m_lastCatBytes[PanadapterStream::CatDAX] = cs.bytes;
        sample.daxKbps = kbpsFromBytes(delta, elapsedSeconds);
        sample.daxLossPct = lossPercent(cs);
    }

    const qint64 curRx = m_model->rxBytes();
    sample.rxKbps = kbpsFromBytes(std::max<qint64>(0, curRx - m_lastRxBytes), elapsedSeconds);
    m_lastRxBytes = curRx;
    const qint64 curTx = m_model->txBytes();
    sample.txKbps = kbpsFromBytes(std::max<qint64>(0, curTx - m_lastTxBytes), elapsedSeconds);
    m_lastTxBytes = curTx;

    sample.packetLossPct = m_model->packetLossPercent();

    if (m_audio) {
        const int sampleRate = m_audio->rxBufferSampleRate();
        const quint64 underruns = m_audio->rxBufferUnderrunCount();
        quint64 underrunDelta = 0;
        if (underruns >= m_lastAudioUnderrunCount) {
            underrunDelta = underruns - m_lastAudioUnderrunCount;
        }
        m_lastAudioUnderrunCount = underruns;
        sample.audioGapMs = m_model->audioPacketGapMs();
        sample.audioJitterMs = m_model->audioPacketJitterMs();
        sample.audioBufferMs = audioBufferMs(m_audio->rxBufferBytes(), sampleRate);
        sample.underrunsPerSecond = static_cast<double>(underrunDelta) / elapsedSeconds;
    }

    const QVector<PanadapterStream::AudioStreamDiagnostics> audioStreams =
        m_model->audioStreamDiagnostics();
    sample.audioStreamCount = audioStreams.size();
    qint64 totalLatePackets = 0;
    for (const PanadapterStream::AudioStreamDiagnostics& stream : audioStreams) {
        totalLatePackets += stream.latePackets;
    }
    if (totalLatePackets >= m_lastAudioLatePackets) {
        sample.audioLatePacketsPerSecond =
            (totalLatePackets - m_lastAudioLatePackets) / elapsedSeconds;
    }
    m_lastAudioLatePackets = totalLatePackets;

    if (!audioStreams.isEmpty()) {
        double feedRateSum = 0.0;
        int feedRateCount = 0;
        qint64 primaryPackets = -1;
        sample.audioLastPacketAgeMs = std::numeric_limits<qint64>::max();
        for (const PanadapterStream::AudioStreamDiagnostics& stream : audioStreams) {
            if (stream.feedRateHz > 0.0) {
                feedRateSum += stream.feedRateHz;
                ++feedRateCount;
            }
            sample.audioFeedDeficitMs = std::max(sample.audioFeedDeficitMs,
                                                 std::max(0.0, stream.deficitMs));
            sample.audioLatePackets += stream.latePackets;
            sample.audioPacketGaps += stream.sequenceErrors;
            sample.audioLastPacketAgeMs = std::min(sample.audioLastPacketAgeMs,
                                                   stream.lastPacketAgeMs);
            if (stream.packets > primaryPackets) {
                primaryPackets = stream.packets;
                sample.audioPacketClassCode = stream.packetClassCode;
            }
        }
        if (feedRateCount > 0) {
            sample.audioFeedRateHz = feedRateSum / feedRateCount;
        }
        if (sample.audioLastPacketAgeMs == std::numeric_limits<qint64>::max()) {
            sample.audioLastPacketAgeMs = 0;
        }
    }

    // A non-Flex backend has no network audio stream: its receive audio is
    // produced locally and handed to AudioEngine. The Flex fields above are
    // then all empty, and rxBufferUnderrunCount() counts every 1 ms fallback
    // tick that finds the already-drained intermediate buffer empty (by
    // design on the arrival-driven paths). Describe what the speaker actually
    // gets instead: frames fed per second, and output-ring starvations.
    if (m_audio && m_model->hasLocalRxAudio()) {
        const AudioEngine::RxPlayoutStats p = m_audio->rxPlayoutStats();
        sample.audioStreamCount = p.fedFrames > 0 ? 1 : 0;
        sample.audioFeedRateHz = p.fedRateHz;
        sample.audioFeedDeficitMs = 0.0;
        sample.audioLatePackets = 0;
        sample.audioLatePacketsPerSecond = 0.0;
        sample.audioPacketClassCode = 0;
        sample.audioLastPacketAgeMs = p.lastFedMs >= 0
            ? std::max<qint64>(0, nowMs - p.lastFedMs) : 0;
        // A datagram lost on the wire is a hole in the demodulated audio.
        sample.audioPacketGaps = m_model->packetLossWindowDrops();
        sample.audioBufferMs = p.queuedMs >= 0 ? static_cast<double>(p.queuedMs) : 0.0;
        sample.underrunsPerSecond = p.starvationsPerSecond;
        // The mic/TX audio chain runs whether or not the radio is keyed, so
        // plot its rate only while transmitting: the line then marks the
        // key-down and shows whether TX audio kept up during it.
        sample.txAudioRateHz = m_model->linkTx().keyed ? m_model->txAudioFeed().rateHz : 0.0;
        sample.txSilencePaddedPerSecond = m_model->linkTx().silencePaddedPerSecond;
    }
    sample.adaptiveFpsCap = m_currentFpsCap;

    const DigitalVoiceWaveformHistoryReading waveformReading =
        m_digitalVoiceWaveformHistory.sample(
            m_model->digitalVoiceWaveformMetrics(), nowMs, elapsedSeconds);
    sample.digitalVoiceWaveformValid = waveformReading.valid;
    sample.digitalVoiceRxValid = waveformReading.rxValid;
    sample.digitalVoiceTxValid = waveformReading.txValid;
    if (waveformReading.rxValid) {
        sample.digitalVoiceWaveformObservationCount = 1;
        sample.digitalVoiceRxSampleRateHz = waveformReading.rxSampleRateHz;
        sample.digitalVoiceVitaGapsPerSecond = waveformReading.vitaSequenceGapsPerSecond;
        sample.digitalVoiceSourceBlocksPerSecond =
            waveformReading.sourceBlockDeficitsPerSecond;
        sample.digitalVoiceTurnaroundMeanUs = waveformReading.turnaroundMeanUs;
        sample.digitalVoiceTurnaroundMaxUs = waveformReading.turnaroundMaxUs;
        sample.digitalVoiceQueueMax = waveformReading.queueMax;
    }
    if (waveformReading.txValid) {
        sample.digitalVoiceTxObservationCount = 1;
        sample.digitalVoiceTxSampleRateHz = waveformReading.txSampleRateHz;
        sample.digitalVoiceTxVitaGapsPerSecond =
            waveformReading.txVitaSequenceGapsPerSecond;
        sample.digitalVoiceTxNullFrames = waveformReading.txNullFrames;
        sample.digitalVoiceTxPcmClips = waveformReading.txPcmClips;
        sample.digitalVoiceTxPcmInvalid = waveformReading.txPcmInvalid;
        sample.digitalVoiceTxSendFailures = waveformReading.txSendFailures;
        sample.digitalVoiceTxQueueMax = waveformReading.txQueueMax;
        sample.digitalVoiceTxTailSamples = waveformReading.txTailSamples;
        sample.digitalVoiceTxTailUs = waveformReading.txTailUs;
    }
    if (waveformReading.valid) {
        m_hasDigitalVoiceWaveformTelemetry = true;
    }

    // FreeDV / RADE: a snapshot older than a few seconds means no audio is
    // reaching the modem, so it is not sampled as current.
    const RadeStatsSnapshot& rade = m_model->radeStats();
    if (rade.active && nowMs - rade.timestampMs <= 3000) {
        m_hasRadeTelemetry = true;
        sample.radeActive = true;
        sample.radeSynced = rade.synced;
        sample.radeSnrDb = rade.snrDb;
        sample.radeFreqOffsetHz = rade.freqOffsetHz;
        sample.radeClockValid = rade.clockOffsetValid;
        sample.radeClockPpm = rade.clockOffsetPpm;
        if (rade.uwBitsWindow > 0) {
            sample.radeUwValid = true;
            sample.radeUwBerPct = 100.0 * static_cast<double>(rade.uwErrorsWindow)
                                  / static_cast<double>(rade.uwBitsWindow);
        }
    }

    m_lastSampleMs = nowMs;

    m_samples.push_back(sample);
    pruneSamples(nowMs);
}

void NetworkDiagnosticsHistory::pruneSamples(qint64 nowMs)
{
    static constexpr qint64 kMaxHistoryMs = 7LL * 24 * 60 * 60 * 1000;
    static constexpr qint64 kRawHistoryMs = 60LL * 60 * 1000;
    const qint64 cutoff = nowMs - kMaxHistoryMs;
    const qint64 rawCutoff = nowMs - kRawHistoryMs;
    QVector<NetworkDiagnosticsSample> compacted;
    compacted.reserve(m_samples.size());

    qint64 lastMinuteBucket = -1;
    int bucketSampleCount = 0;
    auto mergeAverage = [](double current, double incoming, int currentCount) {
        return ((current * currentCount) + incoming) / (currentCount + 1);
    };
    auto mergeWeightedAverage = [](double current,
                                   int currentCount,
                                   double incoming,
                                   int incomingCount) {
        const int totalCount = currentCount + incomingCount;
        return totalCount <= 0
            ? 0.0
            : ((current * currentCount) + (incoming * incomingCount))
                / totalCount;
    };
    for (const NetworkDiagnosticsSample& sample : m_samples) {
        if (sample.timestampMs < cutoff) {
            continue;
        }
        if (sample.timestampMs >= rawCutoff) {
            compacted.push_back(sample);
            lastMinuteBucket = -1;
            bucketSampleCount = 0;
            continue;
        }

        const qint64 minuteBucket = sample.timestampMs / 60000;
        if (minuteBucket != lastMinuteBucket) {
            compacted.push_back(sample);
            lastMinuteBucket = minuteBucket;
            bucketSampleCount = 1;
        } else if (!compacted.isEmpty()) {
            NetworkDiagnosticsSample& bucket = compacted.last();
            bucket.rxKbps = mergeAverage(bucket.rxKbps, sample.rxKbps, bucketSampleCount);
            bucket.txKbps = mergeAverage(bucket.txKbps, sample.txKbps, bucketSampleCount);
            bucket.audioKbps = mergeAverage(bucket.audioKbps, sample.audioKbps, bucketSampleCount);
            bucket.fftKbps = mergeAverage(bucket.fftKbps, sample.fftKbps, bucketSampleCount);
            bucket.waterfallKbps = mergeAverage(bucket.waterfallKbps, sample.waterfallKbps, bucketSampleCount);
            bucket.meterKbps = mergeAverage(bucket.meterKbps, sample.meterKbps, bucketSampleCount);
            bucket.daxKbps = mergeAverage(bucket.daxKbps, sample.daxKbps, bucketSampleCount);
            bucket.rttMs = std::max(bucket.rttMs, sample.rttMs);
            bucket.rttMsFine = std::max(bucket.rttMsFine, sample.rttMsFine);
            bucket.audioGapMs = std::max(bucket.audioGapMs, sample.audioGapMs);
            bucket.audioJitterMs = std::max(bucket.audioJitterMs, sample.audioJitterMs);
            bucket.packetLossPct = std::max(bucket.packetLossPct, sample.packetLossPct);
            bucket.audioLossPct = std::max(bucket.audioLossPct, sample.audioLossPct);
            bucket.fftLossPct = std::max(bucket.fftLossPct, sample.fftLossPct);
            bucket.waterfallLossPct = std::max(bucket.waterfallLossPct, sample.waterfallLossPct);
            bucket.meterLossPct = std::max(bucket.meterLossPct, sample.meterLossPct);
            bucket.daxLossPct = std::max(bucket.daxLossPct, sample.daxLossPct);
            bucket.audioBufferMs = sample.audioBufferMs;
            bucket.underrunsPerSecond = std::max(bucket.underrunsPerSecond, sample.underrunsPerSecond);
            if (sample.radeSynced && !bucket.radeSynced) {
                bucket.radeActive = true;
                bucket.radeSynced = true;
                bucket.radeSnrDb = sample.radeSnrDb;
                bucket.radeFreqOffsetHz = sample.radeFreqOffsetHz;
                bucket.radeClockValid = sample.radeClockValid;
                bucket.radeClockPpm = sample.radeClockPpm;
                bucket.radeUwValid = sample.radeUwValid;
                bucket.radeUwBerPct = sample.radeUwBerPct;
            }
            bucket.audioFeedRateHz =
                mergeAverage(bucket.audioFeedRateHz, sample.audioFeedRateHz, bucketSampleCount);
            bucket.audioFeedDeficitMs = std::max(bucket.audioFeedDeficitMs, sample.audioFeedDeficitMs);
            bucket.audioLatePacketsPerSecond =
                std::max(bucket.audioLatePacketsPerSecond, sample.audioLatePacketsPerSecond);
            bucket.audioLatePackets = sample.audioLatePackets;
            bucket.audioPacketGaps = sample.audioPacketGaps;
            bucket.audioLastPacketAgeMs = sample.audioLastPacketAgeMs;
            bucket.audioPacketClassCode = sample.audioPacketClassCode;
            bucket.audioStreamCount = sample.audioStreamCount;
            if (sample.digitalVoiceRxValid) {
                const int incomingCount =
                    std::max(1, sample.digitalVoiceWaveformObservationCount);
                if (!bucket.digitalVoiceRxValid) {
                    bucket.digitalVoiceWaveformValid = true;
                    bucket.digitalVoiceRxValid = true;
                    bucket.digitalVoiceWaveformObservationCount = incomingCount;
                    bucket.digitalVoiceRxSampleRateHz = sample.digitalVoiceRxSampleRateHz;
                    bucket.digitalVoiceVitaGapsPerSecond = sample.digitalVoiceVitaGapsPerSecond;
                    bucket.digitalVoiceSourceBlocksPerSecond = sample.digitalVoiceSourceBlocksPerSecond;
                    bucket.digitalVoiceTurnaroundMeanUs = sample.digitalVoiceTurnaroundMeanUs;
                    bucket.digitalVoiceTurnaroundMaxUs = sample.digitalVoiceTurnaroundMaxUs;
                    bucket.digitalVoiceQueueMax = sample.digitalVoiceQueueMax;
                } else {
                    const int currentCount =
                        std::max(1, bucket.digitalVoiceWaveformObservationCount);
                    bucket.digitalVoiceRxSampleRateHz = mergeWeightedAverage(
                        bucket.digitalVoiceRxSampleRateHz,
                        currentCount,
                        sample.digitalVoiceRxSampleRateHz,
                        incomingCount);
                    bucket.digitalVoiceVitaGapsPerSecond = mergeWeightedAverage(
                        bucket.digitalVoiceVitaGapsPerSecond,
                        currentCount,
                        sample.digitalVoiceVitaGapsPerSecond,
                        incomingCount);
                    bucket.digitalVoiceSourceBlocksPerSecond = mergeWeightedAverage(
                        bucket.digitalVoiceSourceBlocksPerSecond,
                        currentCount,
                        sample.digitalVoiceSourceBlocksPerSecond,
                        incomingCount);
                    bucket.digitalVoiceTurnaroundMeanUs = mergeWeightedAverage(
                        bucket.digitalVoiceTurnaroundMeanUs,
                        currentCount,
                        sample.digitalVoiceTurnaroundMeanUs,
                        incomingCount);
                    bucket.digitalVoiceTurnaroundMaxUs = std::max(
                        bucket.digitalVoiceTurnaroundMaxUs,
                        sample.digitalVoiceTurnaroundMaxUs);
                    bucket.digitalVoiceQueueMax = std::max(
                        bucket.digitalVoiceQueueMax,
                        sample.digitalVoiceQueueMax);
                    bucket.digitalVoiceWaveformObservationCount =
                        currentCount + incomingCount;
                }
            }
            if (sample.digitalVoiceTxValid) {
                const int incomingCount =
                    std::max(1, sample.digitalVoiceTxObservationCount);
                if (!bucket.digitalVoiceTxValid) {
                    bucket.digitalVoiceWaveformValid = true;
                    bucket.digitalVoiceTxValid = true;
                    bucket.digitalVoiceTxObservationCount = incomingCount;
                    bucket.digitalVoiceTxSampleRateHz =
                        sample.digitalVoiceTxSampleRateHz;
                    bucket.digitalVoiceTxVitaGapsPerSecond =
                        sample.digitalVoiceTxVitaGapsPerSecond;
                    bucket.digitalVoiceTxNullFrames =
                        sample.digitalVoiceTxNullFrames;
                    bucket.digitalVoiceTxPcmClips =
                        sample.digitalVoiceTxPcmClips;
                    bucket.digitalVoiceTxPcmInvalid =
                        sample.digitalVoiceTxPcmInvalid;
                    bucket.digitalVoiceTxSendFailures =
                        sample.digitalVoiceTxSendFailures;
                    bucket.digitalVoiceTxQueueMax =
                        sample.digitalVoiceTxQueueMax;
                    bucket.digitalVoiceTxTailSamples =
                        sample.digitalVoiceTxTailSamples;
                    bucket.digitalVoiceTxTailUs = sample.digitalVoiceTxTailUs;
                } else {
                    const int currentCount =
                        std::max(1, bucket.digitalVoiceTxObservationCount);
                    bucket.digitalVoiceTxSampleRateHz = mergeWeightedAverage(
                        bucket.digitalVoiceTxSampleRateHz,
                        currentCount,
                        sample.digitalVoiceTxSampleRateHz,
                        incomingCount);
                    bucket.digitalVoiceTxVitaGapsPerSecond =
                        mergeWeightedAverage(
                            bucket.digitalVoiceTxVitaGapsPerSecond,
                            currentCount,
                            sample.digitalVoiceTxVitaGapsPerSecond,
                            incomingCount);
                    bucket.digitalVoiceTxNullFrames = std::max(
                        bucket.digitalVoiceTxNullFrames,
                        sample.digitalVoiceTxNullFrames);
                    bucket.digitalVoiceTxPcmClips = std::max(
                        bucket.digitalVoiceTxPcmClips,
                        sample.digitalVoiceTxPcmClips);
                    bucket.digitalVoiceTxPcmInvalid = std::max(
                        bucket.digitalVoiceTxPcmInvalid,
                        sample.digitalVoiceTxPcmInvalid);
                    bucket.digitalVoiceTxSendFailures = std::max(
                        bucket.digitalVoiceTxSendFailures,
                        sample.digitalVoiceTxSendFailures);
                    bucket.digitalVoiceTxQueueMax = std::max(
                        bucket.digitalVoiceTxQueueMax,
                        sample.digitalVoiceTxQueueMax);
                    bucket.digitalVoiceTxTailSamples = std::max(
                        bucket.digitalVoiceTxTailSamples,
                        sample.digitalVoiceTxTailSamples);
                    bucket.digitalVoiceTxTailUs = std::max(
                        bucket.digitalVoiceTxTailUs,
                        sample.digitalVoiceTxTailUs);
                    bucket.digitalVoiceTxObservationCount =
                        currentCount + incomingCount;
                }
            }
            ++bucketSampleCount;
        }
    }
    m_samples = std::move(compacted);

    // Prune throttle events on the same window as the sample history so the
    // event vector doesn't grow unbounded during long-running sessions.
    const qint64 eventCutoff = nowMs - kMaxHistoryMs;
    m_throttleEvents.erase(
        std::remove_if(m_throttleEvents.begin(), m_throttleEvents.end(),
                       [eventCutoff](const ThrottleEvent& ev) {
                           return ev.timestampMs < eventCutoff;
                       }),
        m_throttleEvents.end());
    // Drop any leading close-events left orphaned by the pruning above.
    // This happens when a throttle session started before the cutoff (open
    // pruned) but ended after it (close survives).  The span builder skips
    // unmatched close events, but removing them keeps the vector clean and
    // the intent explicit.
    while (!m_throttleEvents.isEmpty() && !m_throttleEvents.first().active)
        m_throttleEvents.removeFirst();
}

static void updateAudioStreamTable(QTableWidget* table,
                                   const RadioModel* model,
                                   const QVector<PanadapterStream::AudioStreamDiagnostics>& audioStreams)
{
    if (!table) {
        return;
    }

    auto makeItem = [](const QString& text, const QColor& color = QColor("#c2ccdb")) {
        auto* item = new QTableWidgetItem(text);
        item->setForeground(color);
        return item;
    };
    auto makeNumberItem = [&](const QString& text, bool warning = false) {
        auto* item = makeItem(text, warning ? QColor("#e8b977") : QColor("#c2ccdb"));
        item->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        return item;
    };

    const QStringList sliceLabels = audibleSliceLabels(model);
    table->setRowCount(audioStreams.isEmpty()
                       ? 1
                       : static_cast<int>(audioStreams.size()));
    table->clearContents();

    if (audioStreams.isEmpty()) {
        table->setItem(0, 0, makeItem("Waiting"));
        table->setItem(0, 1, makeItem(formatAudioStreamSource(sliceLabels), QColor("#8d99ad")));
        for (int col = 2; col < table->columnCount(); ++col) {
            table->setItem(0, col, makeItem("--", QColor("#6e7a8d")));
        }
        table->resizeRowsToContents();
        return;
    }

    for (int row = 0; row < static_cast<int>(audioStreams.size()); ++row) {
        const PanadapterStream::AudioStreamDiagnostics& stream = audioStreams.at(row);
        const bool late = stream.latePackets > 0;
        const bool gaps = stream.sequenceErrors > 0;
        table->setItem(row, 0, makeItem(formatStreamId(stream.streamId)));
        table->setItem(row, 1, makeItem(formatAudioStreamSource(sliceLabels)));
        table->setItem(row, 2, makeItem(formatAudioStreamFormat(stream.packetClassCode)));
        table->setItem(row, 3, makeNumberItem(formatFeedRate(stream.feedRateHz)));
        table->setItem(row, 4, makeNumberItem(formatFeedDeficit(std::max(0.0, stream.deficitMs)),
                                              stream.deficitMs >= 20.0));
        table->setItem(row, 5, makeNumberItem(QString::number(stream.latePackets), late));
        table->setItem(row, 6, makeNumberItem(QString::number(stream.sequenceErrors), gaps));
        table->setItem(row, 7, makeNumberItem(QString("%1 ms").arg(stream.maxGapMs),
                                              stream.maxGapMs > stream.expectedPacketMs * 2.0));
        table->setItem(row, 8, makeNumberItem(QString("%1 ms ago").arg(stream.lastPacketAgeMs),
                                              stream.lastPacketAgeMs > 1000));
    }

    table->resizeRowsToContents();
}

void NetworkDiagnosticsDialog::refresh()
{
    const NetworkDiagnosticsSample sample = m_history ? m_history->latestSample() : NetworkDiagnosticsSample{};

    const bool waveformSeen =
        (m_history && m_history->hasDigitalVoiceWaveformTelemetry())
        || m_model->digitalVoiceWaveformHealth() != DigitalVoiceWaveformHealth::Inactive;
    if (m_digitalVoiceWaveformNavigationItem) {
        m_digitalVoiceWaveformNavigationItem->setHidden(!waveformSeen);
    }
    updateRadePanel();
    if (waveformSeen) {
        const DigitalVoiceWaveformMetrics& metrics = m_model->digitalVoiceWaveformMetrics();
        const DigitalVoiceWaveformHealth health = m_model->digitalVoiceWaveformHealth();
        const std::optional<DigitalVoiceModeId> mode =
            DigitalVoiceModeRegistry::modeForRadioMode(metrics.mode);
        m_digitalVoiceWaveformModeLabel->setText(
            mode.has_value()
                ? DigitalVoiceModeRegistry::descriptor(mode.value()).displayName
                : (metrics.mode.isEmpty() ? QStringLiteral("--") : metrics.mode));
        m_digitalVoiceWaveformHealthLabel->setText(m_model->digitalVoiceWaveformHealthName());
        if (isDegradedDigitalVoiceWaveformHealth(health)) {
            AetherSDR::ThemeManager::instance().applyStyleSheet(
                m_digitalVoiceWaveformHealthLabel,
                "QLabel { color: {{color.accent.warning}}; font-weight: 700; }");
        } else {
            AetherSDR::ThemeManager::instance().applyStyleSheet(
                m_digitalVoiceWaveformHealthLabel,
                "QLabel { color: {{color.text.primary}}; font-weight: 700; }");
        }

        if (sample.digitalVoiceRxValid) {
            m_digitalVoiceWaveformRateLabel->setText(
                QStringLiteral("%1 ksps")
                    .arg(sample.digitalVoiceRxSampleRateHz / 1000.0, 0, 'f', 2));
            m_digitalVoiceWaveformGapLabel->setText(
                QStringLiteral("%1 total  |  %2/s")
                    .arg(metrics.vitaSequenceGapsTotal)
                    .arg(sample.digitalVoiceVitaGapsPerSecond, 0, 'f', 1));
            m_digitalVoiceWaveformSourceLabel->setText(
                QStringLiteral("%1 total  |  %2/s")
                    .arg(metrics.sourceBlockDeficitsTotal)
                    .arg(sample.digitalVoiceSourceBlocksPerSecond, 0, 'f', 1));
            m_digitalVoiceWaveformTurnaroundLabel->setText(
                QStringLiteral("%1 us mean  |  %2 us max")
                    .arg(sample.digitalVoiceTurnaroundMeanUs, 0, 'f', 1)
                    .arg(sample.digitalVoiceTurnaroundMaxUs));
            m_digitalVoiceWaveformQueueLabel->setText(
                QString::number(sample.digitalVoiceQueueMax));
        } else {
            m_digitalVoiceWaveformRateLabel->setText(QStringLiteral("No recent data"));
            m_digitalVoiceWaveformGapLabel->setText(QStringLiteral("--"));
            m_digitalVoiceWaveformSourceLabel->setText(QStringLiteral("--"));
            m_digitalVoiceWaveformTurnaroundLabel->setText(QStringLiteral("--"));
            m_digitalVoiceWaveformQueueLabel->setText(QStringLiteral("--"));
        }
        if (sample.digitalVoiceTxValid) {
            m_digitalVoiceWaveformTxRateLabel->setText(
                sample.digitalVoiceTxSampleRateHz > 0.0
                    ? QStringLiteral("%1 ksps")
                          .arg(sample.digitalVoiceTxSampleRateHz / 1000.0,
                               0, 'f', 2)
                    : QStringLiteral("Measuring"));
            m_digitalVoiceWaveformTxQualityLabel->setText(
                QStringLiteral("%1 null  |  %2 underflow  |  %3 overflow\n"
                               "%4 clipped  |  %5 invalid  |  %6 sequence")
                    .arg(sample.digitalVoiceTxNullFrames)
                    .arg(metrics.txAmbeUnderflows)
                    .arg(metrics.txAmbeOverflows)
                    .arg(sample.digitalVoiceTxPcmClips)
                    .arg(sample.digitalVoiceTxPcmInvalid)
                    .arg(metrics.txAmbeSequenceErrors));
            m_digitalVoiceWaveformTxTailLabel->setText(
                QStringLiteral("%1 frames / %2 ms pre-roll\n"
                               "%3 frames / %4 ms drain  |  %5 timeout  |  %6 dropped")
                    .arg(metrics.txPreRollFrames)
                    .arg(metrics.txPreRollDelayMs)
                    .arg(metrics.txDrainFrames)
                    .arg(sample.digitalVoiceTxTailUs / 1000.0, 0, 'f', 1)
                    .arg(metrics.txDrainTimeouts)
                    .arg(metrics.txDrainDiscardedFrames));
        } else {
            m_digitalVoiceWaveformTxRateLabel->setText(QStringLiteral("No recent data"));
            m_digitalVoiceWaveformTxQualityLabel->setText(QStringLiteral("--"));
            m_digitalVoiceWaveformTxTailLabel->setText(QStringLiteral("--"));
        }
    }

    // Status and RTT
    m_statusLabel->setText(m_model->networkQuality());
    m_targetIpLabel->setText(m_model->targetRadioIp().isEmpty()
                                 ? "Not connected"
                                 : m_model->targetRadioIp());
    m_sourcePathLabel->setText(m_model->selectedSourcePath());
    m_tcpEndpointLabel->setText(m_model->localTcpEndpoint());
    m_udpEndpointLabel->setText(m_model->localUdpEndpoint());
    m_udpSeenLabel->setText(m_model->firstUdpPacketSeen() ? "Yes" : "No");

    // "< 1 ms" is what a zero RTT formats to, so on a transport that has no
    // round trip to time these three would advertise the best latency the app
    // can display — from a measurement nothing ever took. Say so instead.
    const bool haveRtt = m_model->hasLinkRtt();
    const int rtt = m_model->lastPingRtt();
    // A backend that times its round trip in microseconds (ICMP echo) gets
    // two decimals: a LAN radio answers well inside one millisecond.
    auto fineMs = [](int us) {
        return us < 10000 ? QStringLiteral("%1 ms").arg(us / 1000.0, 0, 'f', 2)
                          : QStringLiteral("%1 ms").arg(us / 1000);
    };
    const int rttUs = m_model->linkRttUs();
    const QString rttText = !haveRtt ? kNotMeasuredOnLink
        : rttUs >= 0 ? fineMs(rttUs)
        : (rtt < 1 ? QStringLiteral("< 1 ms") : QStringLiteral("%1 ms").arg(rtt));
    m_rttLabel->setText(rttText);
    m_overviewStatusValue->setText(m_model->networkQuality());
    m_overviewLatencyValue->setText(haveRtt ? rttText : QStringLiteral("n/a"));

    const int maxRtt = m_model->maxPingRtt();
    const int maxRttUs = m_model->linkRttMaxUs();
    m_maxRttLabel->setText(
        !haveRtt ? kNotMeasuredOnLink
        : maxRttUs >= 0 ? fineMs(maxRttUs)
        : (maxRtt < 1 ? QStringLiteral("< 1 ms") : QStringLiteral("%1 ms").arg(maxRtt)));

    // Per-category rates
    static constexpr PanadapterStream::StreamCategory cats[] = {
        PanadapterStream::CatAudio, PanadapterStream::CatFFT,
        PanadapterStream::CatWaterfall, PanadapterStream::CatMeter
    };
    QLabel* rateLabels[] = { m_audioRateLabel, m_fftRateLabel, m_wfRateLabel, m_meterRateLabel };
    QLabel* dropLabels[] = { m_audioDropLabel, m_fftDropLabel, m_wfDropLabel, m_meterDropLabel };

    // The per-category breakdown describes the VITA-49 multiplex: five
    // separately-sequenced streams sharing one socket. A transport that carries
    // everything in a single stream has no such split, and printing "0 kbps ·
    // 0 / 0 packets" on five rows reads as five dead streams rather than as a
    // distinction that does not apply to this radio. The TOTAL rx/tx rows below
    // are real on both and are left alone.
    const bool perStream = m_model->hasStreamCategoryStats();
    const QString notApplicable = QStringLiteral("n/a");
    const QList<IRadioBackend::LinkStream> linkStreams = m_model->linkStreams();
    const bool backendStreams = !perStream && !linkStreams.isEmpty();
    const bool localAudio = m_model->hasLocalRxAudio();
    applyTransportCaptions(backendStreams, localAudio);
    updateTransmitPanel();
    if (backendStreams)
        updateBackendStreamRows(linkStreams);

    for (int i = 0; i < 4 && !backendStreams; ++i) {
        if (!perStream) {
            rateLabels[i]->setText(notApplicable);
            dropLabels[i]->setText(notApplicable);
            continue;
        }
        PanadapterStream::CategoryStats cs = m_model->categoryStats(cats[i]);
        double rateKbps = 0.0;
        if (cats[i] == PanadapterStream::CatAudio) {
            rateKbps = sample.audioKbps;
        } else if (cats[i] == PanadapterStream::CatFFT) {
            rateKbps = sample.fftKbps;
        } else if (cats[i] == PanadapterStream::CatWaterfall) {
            rateKbps = sample.waterfallKbps;
        } else if (cats[i] == PanadapterStream::CatMeter) {
            rateKbps = sample.meterKbps;
        }
        rateLabels[i]->setText(QString("%1 kbps").arg(static_cast<int>(rateKbps)));
        dropLabels[i]->setText(formatDrop(cs));
    }

    // DAX traffic
    if (backendStreams) {
        // updateBackendStreamRows() owns the fifth row.
    } else if (!perStream) {
        m_daxRateLabel->setText(notApplicable);
        m_daxDropLabel->setText(notApplicable);
    } else {
        PanadapterStream::CategoryStats cs = m_model->categoryStats(PanadapterStream::CatDAX);
        m_daxRateLabel->setText(QString("%1 kbps").arg(static_cast<int>(sample.daxKbps)));
        m_daxDropLabel->setText(formatDrop(cs));
    }

    // Total RX: all UDP bytes received on our VITA-49 socket
    m_rxRateLabel->setText(QString("%1 kbps").arg(static_cast<int>(sample.rxKbps)));
    m_txRateLabel->setText(QString("%1 kbps").arg(static_cast<int>(sample.txKbps)));

    // Total dropped (across all owned streams)
    const int dropped = m_model->packetDropCount();
    const int total = m_model->packetTotalCount();
    if (total > 0) {
        const double pct = (dropped * 100.0) / total;
        const int windowPackets = m_model->packetLossWindowPackets();
        const int windowDrops = m_model->packetLossWindowDrops();
        const double windowPct = m_model->packetLossPercent();
        m_overviewLossValue->setText(QString("%1%").arg(windowPct, 0, 'f', 2));
        m_droppedLabel->setText(
            QString("Last %1s: %2 / %3 dropped (%4%)   Total: %5 / %6 dropped (%7%)")
                .arg(m_model->packetLossWindowSeconds())
                .arg(windowDrops)
                .arg(windowPackets)
                .arg(windowPct, 0, 'f', 2)
                .arg(dropped).arg(total).arg(pct, 0, 'f', 2));
    } else {
        m_droppedLabel->setText("No packets received yet");
        m_overviewLossValue->setText("0.00%");
    }

    if (m_audio) {
        const int sampleRate = m_audio->rxBufferSampleRate();
        const quint64 underruns = m_audio->rxBufferUnderrunCount();
        const QVector<PanadapterStream::AudioStreamDiagnostics> audioStreams =
            m_model->audioStreamDiagnostics();
        const QStringList sliceLabels = audibleSliceLabels(m_model);
        m_audioBufferLabel->setText(formatAudioBuffer(m_audio->rxBufferBytes(), sampleRate));
        m_overviewAudioValue->setText(QString("%1 ms").arg(audioBufferMs(m_audio->rxBufferBytes(), sampleRate), 0, 'f', 1));
        m_audioBufferPeakLabel->setText(formatAudioBuffer(m_audio->rxBufferPeakBytes(), sampleRate));
        m_audioUnderrunLabel->setText(QString::number(underruns));
        m_audioUnderrunRateLabel->setText(QString::number(sample.underrunsPerSecond, 'f', 0));

        // formatMsValue(0) is "< 1 ms", and the model clamps the seam's
        // "not measured" sentinel to 0 so the charts stay numeric — so these
        // three ask the same question the RTT rows above do before printing.
        // A backend is `reported` from its first tick, a second before its first
        // delivery-timing window closes.
        const bool haveTiming = m_model->hasLinkTiming();
        m_audioPacketGapLabel->setText(
            haveTiming ? formatMsValue(m_model->audioPacketGapMs()) : kNotMeasuredOnLink);
        m_audioPacketGapMaxLabel->setText(
            haveTiming ? formatMsValue(m_model->audioPacketGapMaxMs()) : kNotMeasuredOnLink);
        m_audioJitterLabel->setText(
            haveTiming ? formatMsValue(m_model->audioPacketJitterMs()) : kNotMeasuredOnLink);
        m_audioStreamLabel->setText(formatAudioStream(sample, sliceLabels));
        m_audioFeedRateLabel->setText(formatFeedRate(sample.audioFeedRateHz, sample.audioStreamCount));
        m_audioFeedDeficitLabel->setText(formatFeedDeficit(sample.audioFeedDeficitMs));
        m_audioLateGapLabel->setText(formatLateArrivals(sample.audioLatePackets,
                                                        sample.audioLatePacketsPerSecond));
        const AudioHealthStatus audioHealth = formatAudioHealth(sample);
        m_audioStreamHealthLabel->setText(audioHealth.text);
        m_audioStreamHealthLabel->setStyleSheet(audioHealthStyle(audioHealth.state));
        m_audioStreamsDetailLabel->setText(formatAudioSupportDetails(sample.audioStreamCount,
                                                                     sliceLabels));
        if (localAudio) {
            updateLocalAudioTable(sample);
        } else {
            if (m_audioTableLocal && m_audioStreamsTable) {
                m_audioTableLocal = false;
                m_audioStreamsTable->setHorizontalHeaderLabels({
                    "Stream", "Source", "Format", "Rate", "Slow Delivery",
                    "Late", "Packet Gaps", "Worst Gap", "Last Packet"
                });
                if (m_audioPageNote) {
                    m_audioPageNote->setText(QStringLiteral(
                        "PC speaker audio is normally one radio-mixed stream. If more than one transport stream appears, "
                        "each row below is shown separately; slice letters list the unmuted slices feeding the speaker mix."));
                }
            }
            updateAudioStreamTable(m_audioStreamsTable, m_model, audioStreams);
        }

        if (localAudio) {
            const AudioEngine::RxPlayoutStats p = m_audio->rxPlayoutStats();
            static const QString kNotMeasuredOnOutput = QStringLiteral("not measured on this output");
            if (p.portAudio && p.queuedMs >= 0) {
                m_audioBufferLabel->setText(QStringLiteral("%1 ms").arg(p.queuedMs));
                m_audioBufferPeakLabel->setText(p.targetMs >= 0
                    ? QStringLiteral("%1 ms").arg(p.targetMs) : kNotMeasuredOnOutput);
                m_overviewAudioValue->setText(QStringLiteral("%1 ms").arg(p.queuedMs));
                m_audioUnderrunLabel->setText(QString::number(p.starvations));
                m_audioUnderrunRateLabel->setText(QString::number(p.starvationsPerSecond, 'f', 0));
            } else {
                // Qt's audio sink exposes no starvation counter, and its
                // internal buffer is not ours to read.
                m_audioBufferLabel->setText(kNotMeasuredOnOutput);
                m_audioBufferPeakLabel->setText(kNotMeasuredOnOutput);
                m_overviewAudioValue->setText(notApplicable);
                m_audioUnderrunLabel->setText(kNotMeasuredOnOutput);
                m_audioUnderrunRateLabel->setText(kNotMeasuredOnOutput);
            }
            if (m_model->linkRxPaused()) {
                // RX is handed to TX: the gap window measures the handover.
                const QString paused = QStringLiteral("paused (TX)");
                m_audioPacketGapLabel->setText(paused);
                m_audioPacketGapMaxLabel->setText(paused);
                m_audioJitterLabel->setText(paused);
            }
            m_audioStreamLabel->setText(sample.audioStreamCount > 0
                ? QStringLiteral("Demodulated here from IQ, %1").arg(formatSliceMix(sliceLabels))
                : QStringLiteral("Waiting for RX audio"));
            m_audioStreamsDetailLabel->setText(
                p.portAudio
                    ? QStringLiteral("Receive audio is demodulated in this application from the radio's IQ "
                                     "and written straight to the PortAudio output ring, so there is no "
                                     "network audio stream. Starvations count output callbacks that found "
                                     "too little audio in the ring; arrival gaps are IQ delivery gaps.")
                    : QStringLiteral("Receive audio is demodulated in this application from the radio's IQ "
                                     "and played through Qt audio, which reports no starvation count. "
                                     "Select a PortAudio output to measure it; arrival gaps are IQ delivery gaps."));
        }
    } else {
        m_audioBufferLabel->setText("Unavailable");
        m_audioBufferPeakLabel->setText("Unavailable");
        m_audioUnderrunLabel->setText("Unavailable");
        m_audioUnderrunRateLabel->setText("Unavailable");
        m_audioPacketGapLabel->setText("Unavailable");
        m_audioPacketGapMaxLabel->setText("Unavailable");
        m_audioJitterLabel->setText("Unavailable");
        m_audioStreamLabel->setText("Unavailable");
        m_audioFeedRateLabel->setText("Unavailable");
        m_audioFeedDeficitLabel->setText("Unavailable");
        m_audioLateGapLabel->setText("Unavailable");
        m_audioStreamHealthLabel->setText("Unavailable");
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_audioStreamHealthLabel, "QLabel { color: {{color.text.secondary}}; font-weight: 700; }");
        m_audioStreamsDetailLabel->setText("Unavailable");
        updateAudioStreamTable(m_audioStreamsTable, m_model, {});
        m_overviewAudioValue->setText("Unavailable");
    }

    // Color the status label
    const QString q = m_model->networkQuality();
    if (q == "Excellent" || q == "Very Good") {
        m_statusLabel->setStyleSheet("QLabel { color: #64d36e; font-weight: 700; }");
        m_overviewStatusValue->setStyleSheet("QLabel { color: #64d36e; font-weight: 700; font-size: 18px; }");
    } else if (q == "Good") {
        m_statusLabel->setStyleSheet("QLabel { color: #80ed91; font-weight: 700; }");
        m_overviewStatusValue->setStyleSheet("QLabel { color: #80ed91; font-weight: 700; font-size: 18px; }");
    } else if (q == "Fair") {
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_statusLabel, "QLabel { color: {{color.accent.warning}}; font-weight: 700; }");
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_overviewStatusValue, "QLabel { color: {{color.accent.warning}}; font-weight: 700; font-size: 18px; }");
    } else if (q == "Poor") {
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_statusLabel, "QLabel { color: {{color.accent.danger}}; font-weight: 700; }");
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_overviewStatusValue, "QLabel { color: {{color.accent.danger}}; font-weight: 700; font-size: 18px; }");
    } else {
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_statusLabel, "QLabel { color: {{color.text.primary}}; font-weight: 700; }");
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_overviewStatusValue, "QLabel { color: {{color.text.primary}}; font-weight: 700; font-size: 18px; }");
    }

    // ── Adaptive throttle badge and Details subsection ───────────────────
    {
        // sampledFpsCap is up-to-1s stale (read from the 1 Hz sample history);
        // pendingLift below is read live from the model because it can flip
        // between sample boundaries.
        const int  sampledFpsCap = sample.adaptiveFpsCap;
        const bool throttleActive = sampledFpsCap > 0;
        const bool pendingLift  = throttleActive && m_model->pendingThrottleLift();

        if (m_throttleBadge) {
            m_throttleBadge->setVisible(throttleActive);
            if (throttleActive) {
                m_throttleBadge->setText(
                    QString("Adaptive throttle: %1 fps cap%2")
                        .arg(sampledFpsCap)
                        .arg(pendingLift ? QStringLiteral(" (restoring)") : QString{}));
            }
        }

        const bool everThrottled = m_history && m_history->throttleSessionCount() > 0;
        if (m_throttleSection)
            m_throttleSection->setVisible(throttleActive || everThrottled);

        if (throttleActive || everThrottled) {
            if (m_throttleStateLabel) {
                if (throttleActive) {
                    m_throttleStateLabel->setText(QString("%1 fps cap").arg(sampledFpsCap));
                    m_throttleStateLabel->setStyleSheet(
                        QStringLiteral("QLabel { color: %1; font-weight: 600; }").arg(kThrottleAmber));
                } else {
                    m_throttleStateLabel->setText("Inactive");
                    m_throttleStateLabel->setStyleSheet("QLabel { color: #b9c4d7; font-weight: 600; }");
                }
            }
            if (m_throttleDwellLabel)
                m_throttleDwellLabel->setText(pendingLift ? "Yes — stabilising" : (throttleActive ? "No" : "--"));
            if (m_throttleSessionLabel && m_history)
                m_throttleSessionLabel->setText(QString::number(m_history->throttleSessionCount()));
        }
    }

    updateCharts();
}

int NetworkDiagnosticsDialog::selectedRangeSeconds() const
{
    if (!m_rangeCombo) {
        return 5 * 60;
    }
    return m_rangeCombo->currentData().toInt();
}

void NetworkDiagnosticsDialog::updateCharts()
{
    const int rangeSeconds = selectedRangeSeconds();
    const qint64 bucketMs = rangeSeconds <= 5 * 60
        ? 1000
        : std::max<qint64>(5000, (static_cast<qint64>(rangeSeconds) * 1000) / 300);
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const qint64 endMs = rangeSeconds <= 5 * 60 ? nowMs : (nowMs / bucketMs) * bucketMs;
    const qint64 cutoffMs = endMs - static_cast<qint64>(rangeSeconds) * 1000;
    static const QVector<NetworkDiagnosticsSample> kEmptySamples;
    const QVector<NetworkDiagnosticsSample>& samples = m_history ? m_history->samples() : kEmptySamples;

    auto buildSeries = [&](const QString& label, const QColor& color, auto valueFor) {
        TimeSeriesGraphWidget::Series series{label, color, {}, {}};
        series.points.reserve(samples.size());
        if (bucketMs <= 1000) {
            for (const NetworkDiagnosticsSample& sample : samples) {
                if (sample.timestampMs < cutoffMs || sample.timestampMs > endMs) {
                    continue;
                }
                const double secondsFromStart = (sample.timestampMs - cutoffMs) / 1000.0;
                series.points.push_back(QPointF(secondsFromStart,
                                               std::max(0.0, static_cast<double>(valueFor(sample)))));
            }
        } else {
            qint64 currentBucket = -1;
            double bucketSum = 0.0;
            int bucketCount = 0;
            auto flushBucket = [&] {
                if (currentBucket < 0 || bucketCount <= 0) {
                    return;
                }
                const qint64 bucketCenterMs = currentBucket * bucketMs + bucketMs / 2;
                const double secondsFromStart = (bucketCenterMs - cutoffMs) / 1000.0;
                series.points.push_back(QPointF(secondsFromStart, bucketSum / bucketCount));
                bucketSum = 0.0;
                bucketCount = 0;
            };
            for (const NetworkDiagnosticsSample& sample : samples) {
                if (sample.timestampMs < cutoffMs || sample.timestampMs > endMs) {
                    continue;
                }
                const qint64 sampleBucket = sample.timestampMs / bucketMs;
                if (currentBucket != sampleBucket) {
                    flushBucket();
                    currentBucket = sampleBucket;
                }
                bucketSum += std::max(0.0, static_cast<double>(valueFor(sample)));
                ++bucketCount;
            }
            flushBucket();
        }
        return series;
    };
    auto buildSeriesWithUnit = [&](const QString& label,
                                   const QColor& color,
                                   const QString& unitSuffix,
                                   auto valueFor) {
        TimeSeriesGraphWidget::Series series = buildSeries(label, color, valueFor);
        series.unitSuffix = unitSuffix;
        return series;
    };
    // Series that may go negative (RADE SNR, frequency offset), drawn only
    // where validFor holds so gaps stay gaps.
    auto buildSignedSeries = [&](const QString& label,
                                   const QColor& color,
                                   const QString& unitSuffix,
                                   auto validFor,
                                   auto valueFor) {
        TimeSeriesGraphWidget::Series series{label, color, {}, unitSuffix};
        series.points.reserve(samples.size());
        series.maxConnectGapSeconds = std::max(
            2.5, static_cast<double>(bucketMs) / 1000.0 * 1.5);
        if (bucketMs <= 1000) {
            for (const NetworkDiagnosticsSample& sample : samples) {
                if (!validFor(sample)
                    || sample.timestampMs < cutoffMs
                    || sample.timestampMs > endMs) {
                    continue;
                }
                const double secondsFromStart =
                    (sample.timestampMs - cutoffMs) / 1000.0;
                series.points.push_back(QPointF(
                    secondsFromStart, static_cast<double>(valueFor(sample))));
            }
        } else {
            qint64 currentBucket = -1;
            double bucketSum = 0.0;
            int bucketCount = 0;
            auto flushBucket = [&] {
                if (currentBucket < 0 || bucketCount <= 0) {
                    return;
                }
                const qint64 bucketCenterMs = currentBucket * bucketMs + bucketMs / 2;
                const double secondsFromStart =
                    (bucketCenterMs - cutoffMs) / 1000.0;
                series.points.push_back(
                    QPointF(secondsFromStart, bucketSum / bucketCount));
                bucketSum = 0.0;
                bucketCount = 0;
            };
            for (const NetworkDiagnosticsSample& sample : samples) {
                if (!validFor(sample)
                    || sample.timestampMs < cutoffMs
                    || sample.timestampMs > endMs) {
                    continue;
                }
                const qint64 sampleBucket = sample.timestampMs / bucketMs;
                if (currentBucket != sampleBucket) {
                    flushBucket();
                    currentBucket = sampleBucket;
                }
                bucketSum += static_cast<double>(valueFor(sample));
                ++bucketCount;
            }
            flushBucket();
        }
        return series;
    };
    // Rates and counts never go below zero; the delivery charts clamp so a
    // stray negative delta cannot draw under the axis.
    auto buildWaveformSeries = [&](const QString& label,
                                   const QColor& color,
                                   const QString& unitSuffix,
                                   auto validFor,
                                   auto valueFor) {
        return buildSignedSeries(label, color, unitSuffix, validFor,
                                 [&valueFor](const NetworkDiagnosticsSample& sample) {
            return std::max(0.0, static_cast<double>(valueFor(sample)));
        });
    };

    // The RTT trace is OMITTED, not zeroed, on a transport with no round trip to
    // time. Samples carry -1 for "not measured", and std::max(0.0, …) inside the
    // series builders would flatten that to a confident 0 ms line running under
    // the real traces — the chart contradicting the "n/a" the latency tile
    // already shows, and the more believable of the two because it is drawn.
    QVector<TimeSeriesGraphWidget::Series> latencySeries;
    if (m_model->hasLinkRtt()) {
        latencySeries.push_back(buildSeriesWithUnit("RTT", QColor("#00b4d8"), " ms", [](const NetworkDiagnosticsSample& s) {
            return s.rttMsFine >= 0.0 ? s.rttMsFine : static_cast<double>(s.rttMs);
        }));
    }
    latencySeries.push_back(buildSeriesWithUnit("Arrival gap", QColor("#f2c94c"), " ms", [](const NetworkDiagnosticsSample& s) { return static_cast<double>(s.audioGapMs); }));
    latencySeries.push_back(buildSeriesWithUnit("Jitter", QColor("#eb5757"), " ms", [](const NetworkDiagnosticsSample& s) { return static_cast<double>(s.audioJitterMs); }));

    // Same reasoning for the per-category rate traces: five flat zero lines
    // would claim five dead streams on a transport that never had five.
    QVector<TimeSeriesGraphWidget::Series> rateSeries{
        buildSeriesWithUnit("RX total", QColor("#00b4d8"), " kbps", [](const NetworkDiagnosticsSample& s) { return s.rxKbps; })
    };
    if (m_model->hasStreamCategoryStats()) {
        rateSeries.push_back(buildSeriesWithUnit("Audio", QColor("#6fcf97"), " kbps", [](const NetworkDiagnosticsSample& s) { return s.audioKbps; }));
        rateSeries.push_back(buildSeriesWithUnit("FFT", QColor("#bb6bd9"), " kbps", [](const NetworkDiagnosticsSample& s) { return s.fftKbps; }));
        rateSeries.push_back(buildSeriesWithUnit("Waterfall", QColor("#f2994a"), " kbps", [](const NetworkDiagnosticsSample& s) { return s.waterfallKbps; }));
        rateSeries.push_back(buildSeriesWithUnit("Meters", QColor("#56ccf2"), " kbps", [](const NetworkDiagnosticsSample& s) { return s.meterKbps; }));
        rateSeries.push_back(buildSeriesWithUnit("DAX", QColor("#bdbdbd"), " kbps", [](const NetworkDiagnosticsSample& s) { return s.daxKbps; }));
    }
    // The TOTAL loss trace is real on both transports — it is the per-category
    // breakdown underneath it that only the VITA-49 multiplex has.
    QVector<TimeSeriesGraphWidget::Series> lossSeries{
        buildSeriesWithUnit("Recent total", QColor("#eb5757"), "%", [](const NetworkDiagnosticsSample& s) { return s.packetLossPct; })
    };
    if (m_model->hasStreamCategoryStats()) {
        lossSeries.push_back(buildSeriesWithUnit("Audio", QColor("#6fcf97"), "%", [](const NetworkDiagnosticsSample& s) { return s.audioLossPct; }));
        lossSeries.push_back(buildSeriesWithUnit("FFT", QColor("#bb6bd9"), "%", [](const NetworkDiagnosticsSample& s) { return s.fftLossPct; }));
        lossSeries.push_back(buildSeriesWithUnit("Waterfall", QColor("#f2994a"), "%", [](const NetworkDiagnosticsSample& s) { return s.waterfallLossPct; }));
        lossSeries.push_back(buildSeriesWithUnit("Meters", QColor("#56ccf2"), "%", [](const NetworkDiagnosticsSample& s) { return s.meterLossPct; }));
        lossSeries.push_back(buildSeriesWithUnit("DAX", QColor("#bdbdbd"), "%", [](const NetworkDiagnosticsSample& s) { return s.daxLossPct; }));
    }
    // A non-Flex backend demodulates and modulates here: its "buffer" is the
    // output ring, its underruns are ring starvations, there are no late audio
    // packets, and TX audio flows through this app too, so it gets a line.
    const bool localAudioCharts = m_model->hasLocalRxAudio();
    QVector<TimeSeriesGraphWidget::Series> audioBufferSeries;
    if (localAudioCharts) {
        audioBufferSeries = {
            buildSeriesWithUnit("Output ring", QColor("#00b4d8"), " ms", [](const NetworkDiagnosticsSample& s) { return s.audioBufferMs; }),
            buildSeriesWithUnit("Ring starvations", QColor("#eb5757"), "/s", [](const NetworkDiagnosticsSample& s) { return s.underrunsPerSecond; }),
            buildSeriesWithUnit("TX silence sent", QColor("#f2c94c"), "/s", [](const NetworkDiagnosticsSample& s) { return s.txSilencePaddedPerSecond; })
        };
    } else {
        audioBufferSeries = {
            buildSeriesWithUnit("Buffer", QColor("#00b4d8"), " ms", [](const NetworkDiagnosticsSample& s) { return s.audioBufferMs; }),
            buildSeriesWithUnit("Slow delivery", QColor("#f2c94c"), " ms", [](const NetworkDiagnosticsSample& s) { return s.audioFeedDeficitMs; }),
            buildSeriesWithUnit("Playback underruns", QColor("#eb5757"), "/s", [](const NetworkDiagnosticsSample& s) { return s.underrunsPerSecond; }),
            buildSeriesWithUnit("Late arrivals", QColor("#bb6bd9"), "/s", [](const NetworkDiagnosticsSample& s) { return s.audioLatePacketsPerSecond; })
        };
    }
    QVector<TimeSeriesGraphWidget::Series> audioFeedSeries{
        buildSeriesWithUnit(localAudioCharts ? "RX audio rate" : "Avg stream rate", QColor("#6fcf97"), " Hz",
                            [](const NetworkDiagnosticsSample& s) { return s.audioFeedRateHz; }),
        buildSeriesWithUnit("Target", QColor("#8aa8c0"), " Hz", [](const NetworkDiagnosticsSample&) {
            return static_cast<double>(AudioEngine::DEFAULT_SAMPLE_RATE);
        })
    };
    if (localAudioCharts) {
        audioFeedSeries.push_back(buildSeriesWithUnit("TX audio (keyed)", QColor("#f2994a"), " Hz",
            [](const NetworkDiagnosticsSample& s) { return s.txAudioRateHz; }));
    }
    if (m_audioFeedGraph) {
        m_audioFeedGraph->setTitle(localAudioCharts ? QStringLiteral("RX and TX Audio Rate vs Target")
                                                    : QStringLiteral("RX Audio Stream Rate vs Target"));
    }
    if (m_audioGraph) {
        m_audioGraph->setTitle(localAudioCharts ? QStringLiteral("RX Output Ring and TX Silence")
                                                : QStringLiteral("RX Audio Buffer and Timing"));
        m_audioGraph->setPrimaryAxisSeries(localAudioCharts ? QStringLiteral("Output ring")
                                                            : QStringLiteral("Buffer"));
    }
    if (m_overviewAudioGraph) {
        m_overviewAudioGraph->setPrimaryAxisSeries(localAudioCharts ? QStringLiteral("Output ring")
                                                                    : QStringLiteral("Buffer"));
    }
    QVector<TimeSeriesGraphWidget::Series> waveformRateSeries{
        buildWaveformSeries(
            "Actual RX",
            QColor("#56ccf2"),
            " ksps",
            [](const NetworkDiagnosticsSample& s) {
                return s.digitalVoiceRxValid;
            },
            [](const NetworkDiagnosticsSample& s) {
                return s.digitalVoiceRxSampleRateHz / 1000.0;
            }),
        buildWaveformSeries(
            "Actual TX",
            QColor("#f2c94c"),
            " ksps",
            [](const NetworkDiagnosticsSample& s) {
                return s.digitalVoiceTxValid
                    && s.digitalVoiceTxSampleRateHz > 0.0;
            },
            [](const NetworkDiagnosticsSample& s) {
                return s.digitalVoiceTxSampleRateHz / 1000.0;
            }),
        buildWaveformSeries(
            "24.00 ksps target",
            QColor("#8aa8c0"),
            " ksps",
            [](const NetworkDiagnosticsSample& s) {
                return s.digitalVoiceWaveformValid;
            },
            [](const NetworkDiagnosticsSample&) { return 24.0; })
    };
    QVector<TimeSeriesGraphWidget::Series> waveformErrorSeries{
        buildWaveformSeries(
            "VITA sequence gaps",
            QColor("#f2c94c"),
            "/s",
            [](const NetworkDiagnosticsSample& s) {
                return s.digitalVoiceRxValid;
            },
            [](const NetworkDiagnosticsSample& s) {
                return s.digitalVoiceVitaGapsPerSecond;
            }),
        buildWaveformSeries(
            "Inferred source blocks",
            QColor("#56ccf2"),
            "/s",
            [](const NetworkDiagnosticsSample& s) {
                return s.digitalVoiceRxValid;
            },
            [](const NetworkDiagnosticsSample& s) {
                return s.digitalVoiceSourceBlocksPerSecond;
            }),
        buildWaveformSeries(
            "TX VITA sequence gaps",
            QColor("#eb5757"),
            "/s",
            [](const NetworkDiagnosticsSample& s) {
                return s.digitalVoiceTxValid;
            },
            [](const NetworkDiagnosticsSample& s) {
                return s.digitalVoiceTxVitaGapsPerSecond;
            })
    };

    // ── Adaptive throttle spans for amber band ───────────────────────────
    QVector<QPair<double,double>> throttleSpans;
    if (m_history) {
        const auto& events = m_history->throttleEvents();
        double spanStart = -1.0;
        for (const auto& ev : events) {
            const double tSec = (ev.timestampMs - cutoffMs) / 1000.0;
            if (ev.active) {
                spanStart = std::clamp(tSec, 0.0, static_cast<double>(rangeSeconds));
            } else if (spanStart >= 0.0) {
                const double tEnd = std::clamp(tSec, 0.0, static_cast<double>(rangeSeconds));
                throttleSpans.push_back({spanStart / rangeSeconds, tEnd / rangeSeconds});
                spanStart = -1.0;
            }
        }
        // Throttle still active at "now" — span extends to right edge
        if (spanStart >= 0.0)
            throttleSpans.push_back({spanStart / rangeSeconds, 1.0});
    }

    // ── fps-cap step-function series ─────────────────────────────────────
    TimeSeriesGraphWidget::Series fpsCapSeries{"FPS cap", QColor(kThrottleAmber), {}, " fps"};
    fpsCapSeries.stepFunction = true;
    if (m_history) {
        for (const NetworkDiagnosticsSample& s : m_history->samples()) {
            if (s.timestampMs < cutoffMs || s.timestampMs > endMs) continue;
            const double x = (s.timestampMs - cutoffMs) / 1000.0;
            fpsCapSeries.points.push_back(QPointF(x, static_cast<double>(s.adaptiveFpsCap)));
        }
    }

    m_overviewLatencyGraph->setSeries(latencySeries, rangeSeconds);
    m_overviewLatencyGraph->setThrottleSpans(throttleSpans);
    m_overviewLossGraph->setSeries({lossSeries.first()}, rangeSeconds);
    m_overviewLossGraph->setThrottleSpans(throttleSpans);
    m_overviewRatesGraph->setSeries({
        buildSeriesWithUnit("RX total", QColor("#00b4d8"), " kbps", [](const NetworkDiagnosticsSample& s) { return s.rxKbps; }),
        buildSeriesWithUnit("TX total", QColor("#f2c94c"), " kbps", [](const NetworkDiagnosticsSample& s) { return s.txKbps; })
    }, rangeSeconds);
    m_overviewRatesGraph->setThrottleSpans(throttleSpans);
    m_overviewAudioGraph->setSeries(audioBufferSeries, rangeSeconds);
    m_overviewAudioGraph->setThrottleSpans(throttleSpans);
    m_latencyGraph->setSeries(latencySeries, rangeSeconds);
    m_latencyGraph->setThrottleSpans(throttleSpans);
    m_ratesGraph->setSeries(rateSeries, rangeSeconds);
    m_ratesGraph->setThrottleSpans(throttleSpans);
    m_lossGraph->setSeries(lossSeries, rangeSeconds);
    m_lossGraph->setThrottleSpans(throttleSpans);
    m_audioGraph->setSeries(audioBufferSeries, rangeSeconds);
    m_audioGraph->setThrottleSpans(throttleSpans);
    m_audioFeedGraph->setSeries(audioFeedSeries, rangeSeconds);
    m_audioFeedGraph->setThrottleSpans(throttleSpans);
    if (m_fpsCapGraph) {
        m_fpsCapGraph->setSeries({fpsCapSeries}, rangeSeconds);
    }
    if (m_digitalVoiceWaveformRateGraph) {
        m_digitalVoiceWaveformRateGraph->setSeries(waveformRateSeries, rangeSeconds);
    }
    if (m_digitalVoiceWaveformErrorGraph) {
        m_digitalVoiceWaveformErrorGraph->setSeries(waveformErrorSeries, rangeSeconds);
    }

    // RADE: plotted only while synced (SNR and offsets mean nothing while
    // searching), on a y-range fitted to the data because both go negative.
    auto radeSynced = [](const NetworkDiagnosticsSample& s) { return s.radeSynced; };
    auto fitRange = [](TimeSeriesGraphWidget* graph,
                       const QVector<TimeSeriesGraphWidget::Series>& series,
                       double floorLo, double floorHi, double step) {
        double lo = floorLo;
        double hi = floorHi;
        for (const auto& one : series) {
            for (const QPointF& p : one.points) {
                lo = std::min(lo, p.y());
                hi = std::max(hi, p.y());
            }
        }
        // The graph draws 4 equal tick intervals; pick an interval from
        // 1-2-2.5-5 x 10^n that covers the data so every tick is a round value.
        double interval = step;
        for (int guard = 0; guard < 40; ++guard) {
            const double bottom = std::floor(lo / interval) * interval;
            if (bottom + 4.0 * interval >= hi) {
                graph->setFixedYRange(bottom, bottom + 4.0 * interval);
                return;
            }
            const double magnitude = std::pow(10.0, std::floor(std::log10(interval)));
            const double mantissa = interval / magnitude;
            interval = (mantissa < 2.0 ? 2.0 : mantissa < 2.5 ? 2.5 : mantissa < 5.0 ? 5.0 : 10.0)
                       * magnitude;
        }
        graph->setFixedYRange(lo, hi);
    };
    if (m_radeSnrGraph) {
        const QVector<TimeSeriesGraphWidget::Series> snr{
            buildSignedSeries("SNR", QColor("#00b4d8"), " dB", radeSynced,
                              [](const NetworkDiagnosticsSample& s) { return s.radeSnrDb; })};
        fitRange(m_radeSnrGraph, snr, -5.0, 10.0, 5.0);
        m_radeSnrGraph->setSeries(snr, rangeSeconds);
    }
    if (m_radeOffsetGraph) {
        const QVector<TimeSeriesGraphWidget::Series> offset{
            buildSignedSeries("Frequency offset", QColor("#f2c94c"), " Hz", radeSynced,
                              [](const NetworkDiagnosticsSample& s) { return s.radeFreqOffsetHz; })};
        fitRange(m_radeOffsetGraph, offset, -10.0, 10.0, 5.0);
        m_radeOffsetGraph->setSeries(offset, rangeSeconds);
    }
    if (m_radeUwGraph) {
        const QVector<TimeSeriesGraphWidget::Series> uw{
            buildWaveformSeries("Unique-word bit errors", QColor("#eb5757"), "%",
                                [](const NetworkDiagnosticsSample& s) { return s.radeUwValid; },
                                [](const NetworkDiagnosticsSample& s) { return s.radeUwBerPct; })};
        fitRange(m_radeUwGraph, uw, 0.0, 40.0, 10.0);
        m_radeUwGraph->setSeries(uw, rangeSeconds);
    }
}

namespace {

QString radeDuration(double seconds)
{
    const qint64 total = static_cast<qint64>(std::llround(std::max(0.0, seconds)));
    if (total < 60)
        return QStringLiteral("%1 s").arg(total);
    if (total < 3600)
        return QStringLiteral("%1 m %2 s").arg(total / 60).arg(total % 60, 2, 10, QLatin1Char('0'));
    return QStringLiteral("%1 h %2 m").arg(total / 3600).arg((total % 3600) / 60, 2, 10, QLatin1Char('0'));
}

QString signedNumber(double value, int decimals)
{
    return (value > 0.0 ? QStringLiteral("+") : QString()) + QString::number(value, 'f', decimals);
}

} // namespace

QWidget* NetworkDiagnosticsDialog::buildRadeTab()
{
    auto* scroll = new QScrollArea(this);
    scroll->setObjectName(QStringLiteral("RadeDiagnosticsTab"));
    scroll->setAccessibleName(QStringLiteral("FreeDV RADE modem diagnostics"));
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    auto* content = new QWidget(scroll);
    scroll->setWidget(content);
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(8);
    layout->setSizeConstraint(QLayout::SetMinimumSize);

    auto* note = new QLabel(
        "Measured by this app's own RADE decoder and encoder, so it reads the same on every radio. "
        "These are the figures of FreeDV's Stats window. The speech carries no check bits, but every "
        "120 ms frame carries a 3-bit unique word: its errors are the bit error count, and the decoder "
        "drops sync when more than 7 fail in a second.",
        content);
    note->setWordWrap(true);
    AetherSDR::ThemeManager::instance().applyStyleSheet(
        note, "QLabel { color: {{color.text.secondary}}; font-size: 11px; }");
    layout->addWidget(note);

    auto* panel = makeDiagnosticsPanel("RADE Modem");
    auto* grid = new QGridLayout;
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(24);
    grid->setVerticalSpacing(3);
    for (int column = 0; column < 3; ++column)
        grid->setColumnStretch(column, 1);
    addDiagnosticsPanelContent(panel, grid);

    auto addMetric = [grid](int metricRow, int column, const QString& title,
                            const QString& tooltip, QLabel** valueLabel, int valueLines = 1) {
        auto* titleLabel = new QLabel(title);
        titleLabel->setToolTip(tooltip);
        AetherSDR::ThemeManager::instance().applyStyleSheet(
            titleLabel, "QLabel { color: {{color.text.secondary}}; font-size: 11px; }");
        *valueLabel = new QLabel(QStringLiteral("--"));
        (*valueLabel)->setAccessibleName(title);
        (*valueLabel)->setToolTip(tooltip);
        (*valueLabel)->setMinimumHeight(
            (*valueLabel)->fontMetrics().lineSpacing() * valueLines + 2);
        AetherSDR::ThemeManager::instance().applyStyleSheet(
            *valueLabel, "QLabel { color: {{color.text.primary}}; font-weight: 700; }");
        grid->addWidget(titleLabel, metricRow * 2, column);
        grid->addWidget(*valueLabel, metricRow * 2 + 1, column);
    };
    addMetric(0, 0, "Modem", "Synced: decoding a RADE signal. Searching: listening for one.",
              &m_radeStateLabel);
    addMetric(0, 1, "SNR (3 kHz)",
              "Receive signal-to-noise ratio in a 3 kHz bandwidth, the decoder's smoothed estimate. "
              "RADE decodes down to about -2 dB.",
              &m_radeSnrLabel);
    addMetric(0, 2, "Frequency offset",
              "How far the received signal is from where the decoder expects it. The decoder tracks it; "
              "a steady drift is the other station's or this radio's frequency drift.",
              &m_radeFreqLabel);
    addMetric(1, 0, "Bit errors (unique word)",
              "Each 120 ms frame carries 3 known bits (the unique word). Errors in them are FreeDV's "
              "Bits / Errs for RADE. More than 7 errors in a second (about 29%) and the decoder drops "
              "sync. Last second, this over and the session.",
              &m_radeUwLabel, 2);
    addMetric(1, 1, "This over",
              "The current over or, once it ends, the last one: its length and SNR minimum / average / "
              "maximum (the first second, while the estimate settles, is skipped).",
              &m_radeOverLabel, 2);
    addMetric(1, 2, "Sync",
              "Share of received modem time in sync, how many times the decoder synced, and how each "
              "over ended: dropped on unique-word errors, faded (no pilots for 3 s), or closed cleanly "
              "by an end-of-over frame.",
              &m_radeSyncLabel, 2);
    addMetric(2, 0, "Clock offset",
              "Sample clock difference between this receiver and the transmitting station, from the "
              "drift of the decoder's frame timing over the current or last over. Positive: this end's "
              "clock runs fast relative to theirs. Needs about 10 s of sync.",
              &m_radeClockLabel, 2);
    addMetric(2, 1, "Radio audio in",
              "Peak level of the receive audio fed to the modem, and full-scale (clipped) samples. "
              "Measured after the radio's AGC.",
              &m_radeInputLabel, 2);
    addMetric(2, 2, "Decoder load",
              "Time to decode one 120 ms modem frame (RADE receiver plus FARGAN speech synthesis). "
              "It must stay well under 120 ms.",
              &m_radeDecodeLabel, 2);
    addMetric(3, 0, "Transmit", "Modem frames encoded this session and end-of-over frames sent.",
              &m_radeTxLabel, 2);
    addMetric(3, 1, "TX modem level",
              "Level of the modem signal handed to the radio during the last transmission: RMS and "
              "peak in dBFS, and full-scale samples.",
              &m_radeTxLevelLabel, 2);
    addMetric(3, 2, "Encoder load",
              "Time to encode one 120 ms modem frame (LPCNet features plus RADE transmitter).",
              &m_radeEncodeLabel, 2);
    addMetric(4, 0, "FreeDV Reporter", "Connection to qso.freedv.org.", &m_radeReporterLabel);
    layout->addWidget(panel);

    static constexpr int kRadeGraphMinimumHeight = 190;
    m_radeSnrGraph = new TimeSeriesGraphWidget("RADE SNR (while synced)", " dB", content);
    m_radeSnrGraph->setMinimumHeight(kRadeGraphMinimumHeight);
    layout->addWidget(m_radeSnrGraph, 1);
    m_radeOffsetGraph = new TimeSeriesGraphWidget("RADE Frequency Offset (while synced)", " Hz", content);
    m_radeOffsetGraph->setMinimumHeight(kRadeGraphMinimumHeight);
    layout->addWidget(m_radeOffsetGraph, 1);
    m_radeUwGraph = new TimeSeriesGraphWidget(
        "RADE Unique-Word Bit Errors (sync drops above about 29%)", "%", content);
    m_radeUwGraph->setMinimumHeight(kRadeGraphMinimumHeight);
    layout->addWidget(m_radeUwGraph, 1);

    auto* heardPanel = makeDiagnosticsPanel("Heard Stations (end-of-over callsign)");
    m_radeHeardTable = new QTableWidget(0, 4, heardPanel);
    m_radeHeardTable->setObjectName(QStringLiteral("RadeHeardStationsTable"));
    m_radeHeardTable->setHorizontalHeaderLabels({"Time", "Callsign", "SNR (over avg)", "Frequency offset"});
    m_radeHeardTable->verticalHeader()->setVisible(false);
    m_radeHeardTable->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    m_radeHeardTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_radeHeardTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_radeHeardTable->setSelectionMode(QAbstractItemView::NoSelection);
    m_radeHeardTable->setFocusPolicy(Qt::NoFocus);
    m_radeHeardTable->setAlternatingRowColors(true);
    m_radeHeardTable->setWordWrap(false);
    m_radeHeardTable->setMinimumHeight(140);
    if (auto* heardLayout = diagnosticsPanelLayout(heardPanel))
        heardLayout->addWidget(m_radeHeardTable);
    layout->addWidget(heardPanel);

    return scroll;
}

void NetworkDiagnosticsDialog::updateRadePanel()
{
    const RadeStatsSnapshot& r = m_model->radeStats();
    const bool seen = (m_history && m_history->hasRadeTelemetry()) || r.active;
    if (m_radeNavigationItem)
        m_radeNavigationItem->setHidden(!seen);
    if (!seen || !m_radeStateLabel)
        return;

    auto style = [](QLabel* label, bool warn) {
        AetherSDR::ThemeManager::instance().applyStyleSheet(
            label, warn ? "QLabel { color: {{color.accent.warning}}; font-weight: 700; }"
                        : "QLabel { color: {{color.text.primary}}; font-weight: 700; }");
    };
    QLabel* const all[] = {m_radeStateLabel, m_radeSnrLabel, m_radeFreqLabel, m_radeClockLabel,
                           m_radeOverLabel, m_radeSyncLabel, m_radeDecodeLabel, m_radeInputLabel,
                           m_radeReporterLabel, m_radeTxLabel, m_radeTxLevelLabel, m_radeEncodeLabel,
                           m_radeUwLabel};
    for (QLabel* label : all)
        style(label, false);

    if (!r.active) {
        for (QLabel* label : all)
            label->setText(QStringLiteral("--"));
        m_radeStateLabel->setText(QStringLiteral("Off (RADE not running)"));
        m_radeHeardTable->setRowCount(0);
        return;
    }

    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const bool fresh = nowMs - r.timestampMs <= 3000;
    m_radeStateLabel->setText(!fresh        ? QStringLiteral("Idle (no audio reaching the modem)")
                              : r.txActive  ? QStringLiteral("Transmitting")
                              : r.synced    ? QStringLiteral("Synced, %1").arg(radeDuration(r.syncedForSeconds))
                                            : QStringLiteral("Searching"));
    style(m_radeStateLabel, !fresh);

    const bool synced = fresh && r.synced;
    m_radeSnrLabel->setText(synced ? QStringLiteral("%1 dB").arg(r.snrDb, 0, 'f', 1)
                                   : QStringLiteral("--"));
    style(m_radeSnrLabel, synced && r.snrDb < -2.0f);

    auto berText = [](quint64 errors, quint64 bits) {
        return bits == 0 ? QStringLiteral("--")
                         : QStringLiteral("%1%").arg(100.0 * errors / bits, 0, 'f', 1);
    };
    if (r.uwBits == 0) {
        m_radeUwLabel->setText(QStringLiteral("--\nnothing decoded yet"));
    } else {
        const QString now = fresh && r.uwBitsWindow > 0
            ? QStringLiteral("%1 of %2 bits (%3)").arg(r.uwErrorsWindow).arg(r.uwBitsWindow)
                  .arg(berText(r.uwErrorsWindow, r.uwBitsWindow))
            : QStringLiteral("not decoding now");
        m_radeUwLabel->setText(QStringLiteral("%1\nover %2, session %3 of %4 bits")
            .arg(now, berText(r.overUwErrors, r.overUwBits), berText(r.uwErrors, r.uwBits))
            .arg(r.uwBits));
        style(m_radeUwLabel, fresh && r.uwBitsWindow > 0
                                 && r.uwErrorsWindow * 100 > r.uwBitsWindow * 20);
    }
    m_radeFreqLabel->setText(synced ? QStringLiteral("%1 Hz").arg(signedNumber(r.freqOffsetHz, 1))
                                    : QStringLiteral("--"));

    if (!r.clockOffsetValid && !synced && r.overSeconds > 0.0) {
        m_radeClockLabel->setText(QStringLiteral("--\nlast over too short (%1, needs 10 s)")
            .arg(radeDuration(r.overSeconds)));
    } else if (r.clockOffsetValid) {
        m_radeClockLabel->setText(QStringLiteral("%1 ppm\nover %2%3")
            .arg(signedNumber(r.clockOffsetPpm, 1), radeDuration(r.clockSpanSeconds),
                 r.overActive ? QString() : QStringLiteral(", last over")));
    } else {
        m_radeClockLabel->setText(synced ? QStringLiteral("measuring\n(needs about 10 s of sync)")
                                         : QStringLiteral("--"));
    }

    if (r.overValid) {
        m_radeOverLabel->setText(QStringLiteral("%1 (%2)\nSNR %3 / %4 / %5 dB")
            .arg(radeDuration(r.overSeconds),
                 r.overActive ? QStringLiteral("now") : QStringLiteral("last over"))
            .arg(r.overSnrMin, 0, 'f', 1).arg(r.overSnrMean, 0, 'f', 1).arg(r.overSnrMax, 0, 'f', 1));
    } else if (r.overActive) {
        m_radeOverLabel->setText(QStringLiteral("%1 (now)\nSNR settling").arg(radeDuration(r.overSeconds)));
    } else {
        m_radeOverLabel->setText(QStringLiteral("--\nno over decoded yet"));
    }

    const double share = r.sessionSeconds > 0.0 ? 100.0 * r.syncedSeconds / r.sessionSeconds : 0.0;
    m_radeSyncLabel->setText(
        QStringLiteral("%1% of %2 in sync, %3 syncs\n%4 dropped on errors, %5 faded, %6 end-of-over")
        .arg(share, 0, 'f', share < 10.0 ? 1 : 0).arg(radeDuration(r.sessionSeconds))
        .arg(r.acquisitions).arg(r.syncLossesUw).arg(r.syncLossesFade).arg(r.endOfOvers));

    if (fresh && (r.decodeMeanMs > 0.0 || r.decodeMaxMs > 0.0)) {
        m_radeDecodeLabel->setText(QStringLiteral("%1 ms avg, %2 ms max\nsession max %3 ms (of 120)")
            .arg(r.decodeMeanMs, 0, 'f', 1).arg(r.decodeMaxMs, 0, 'f', 1)
            .arg(r.decodeSessionMaxMs, 0, 'f', 1));
        style(m_radeDecodeLabel, r.decodeMaxMs > 80.0);
    } else {
        m_radeDecodeLabel->setText(QStringLiteral("--\nsession max %1 ms").arg(r.decodeSessionMaxMs, 0, 'f', 1));
    }

    if (fresh && r.rxInputValid) {
        m_radeInputLabel->setText(QStringLiteral("peak %1 dBFS\n%2 clipped now, %3 this session")
            .arg(r.rxPeakDbfs, 0, 'f', 1).arg(r.rxClipsWindow).arg(r.rxClipsTotal));
        style(m_radeInputLabel, r.rxClipsWindow > 0);
    } else {
        m_radeInputLabel->setText(QStringLiteral("no receive audio\n%1 clipped this session").arg(r.rxClipsTotal));
    }

    switch (r.reporterState) {
    case 0:  m_radeReporterLabel->setText(QStringLiteral("Not connected")); style(m_radeReporterLabel, true); break;
    case 1:  m_radeReporterLabel->setText(QStringLiteral("Connected, listening")); break;
    case 2:  m_radeReporterLabel->setText(QStringLiteral("Connected, reporting")); break;
    default: m_radeReporterLabel->setText(QStringLiteral("Off")); break;
    }

    if (r.txFrames == 0) {
        m_radeTxLabel->setText(QStringLiteral("not yet\nthis session"));
        m_radeTxLevelLabel->setText(QStringLiteral("--"));
        m_radeEncodeLabel->setText(QStringLiteral("--"));
    } else {
        m_radeTxLabel->setText(QStringLiteral("%1 frames (%2)%3\n%4 end-of-over sent")
            .arg(r.txFrames).arg(radeDuration(r.txFrames * RadeStatsAccumulator::kFrameSeconds))
            .arg(r.txActive && fresh ? QStringLiteral(", keyed") : QString())
            .arg(r.eooSent));
        m_radeTxLevelLabel->setText(QStringLiteral("RMS %1, peak %2 dBFS\n%3 full-scale samples")
            .arg(r.txRmsDbfs, 0, 'f', 1).arg(r.txPeakDbfs, 0, 'f', 1).arg(r.txClipsTotal));
        style(m_radeTxLevelLabel, r.txClipsTotal > 0);
        m_radeEncodeLabel->setText(QStringLiteral("%1 ms avg, %2 ms max\nper 120 ms frame")
            .arg(r.encodeMeanMs, 0, 'f', 1).arg(r.encodeMaxMs, 0, 'f', 1));
        style(m_radeEncodeLabel, r.encodeMaxMs > 80.0);
    }

    m_radeHeardTable->setRowCount(static_cast<int>(r.heard.size()));
    for (int row = 0; row < r.heard.size(); ++row) {
        const RadeHeardStation& h = r.heard.at(row);
        const QString cells[] = {
            QDateTime::fromMSecsSinceEpoch(h.timestampMs).toString(QStringLiteral("HH:mm:ss")),
            h.callsign,
            QStringLiteral("%1 dB").arg(h.snrDb, 0, 'f', 1),
            QStringLiteral("%1 Hz").arg(signedNumber(h.freqOffsetHz, 1)),
        };
        for (int column = 0; column < 4; ++column) {
            auto* item = m_radeHeardTable->item(row, column);
            if (!item) {
                item = new QTableWidgetItem;
                m_radeHeardTable->setItem(row, column, item);
            }
            item->setText(cells[column]);
            item->setToolTip(column == 2
                ? QStringLiteral("Average over the whole transmission; lowest %1 dB, highest %2 dB")
                      .arg(h.snrMinDb, 0, 'f', 1).arg(h.snrMaxDb, 0, 'f', 1)
                : QString());
        }
    }
}

void NetworkDiagnosticsDialog::applyTransportCaptions(bool backendStreams, bool localAudio)
{
    static const char* const kFlexNames[5] = {"Audio:", "FFT:", "Waterfall:", "Meters:", "DAX:"};
    if (!backendStreams) {
        QLabel* rateVals[5] = {m_audioRateLabel, m_fftRateLabel, m_wfRateLabel, m_meterRateLabel, m_daxRateLabel};
        QLabel* dropVals[5] = {m_audioDropLabel, m_fftDropLabel, m_wfDropLabel, m_meterDropLabel, m_daxDropLabel};
        for (int i = 0; i < 5; ++i) {
            m_rateNameLabels[i]->setText(QString::fromLatin1(kFlexNames[i]));
            m_dropNameLabels[i]->setText(QString::fromLatin1(kFlexNames[i]));
            m_rateNameLabels[i]->setVisible(true);
            m_dropNameLabels[i]->setVisible(true);
            rateVals[i]->setVisible(true);
            dropVals[i]->setVisible(true);
        }
        m_rateNoteLabel->setText(QStringLiteral(
            "Current receive/transmit bitrates by stream type. Large swings can indicate "
            "bursty delivery even when no packets are lost."));
        m_dropNoteLabel->setText(QStringLiteral(
            "Inferred packet loss from missing VITA sequence numbers. Zero loss here does "
            "not rule out jitter or late bursts."));
    } else {
        m_rateNoteLabel->setText(QStringLiteral(
            "Bitrate of each stream the radio sends. Spectrum, waterfall, meters and audio "
            "are computed in this application from the IQ, so they do not cross the network."));
        m_dropNoteLabel->setText(QStringLiteral(
            "Loss inferred from gaps in each stream's sequence numbers. n/a: the stream "
            "carries no sequence number, so its loss cannot be measured."));
    }

    if (localAudio) {
        m_audioNoteLabel->setText(QStringLiteral(
            "Receive audio as the speaker gets it. Audio is demodulated here from IQ, so the "
            "stream rate is what the receive DSP delivers: it should stay near 24 kHz."));
        m_audioBufferNameLabel->setText(QStringLiteral("Output Ring Now:"));
        m_audioBufferPeakNameLabel->setText(QStringLiteral("Ring Target:"));
        m_audioUnderrunNameLabel->setText(QStringLiteral("Ring Starvations:"));
        m_audioUnderrunRateNameLabel->setText(QStringLiteral("Starvations (last sec):"));
        m_audioPacketGapNameLabel->setText(QStringLiteral("IQ Arrival Gap:"));
        m_audioPacketGapMaxNameLabel->setText(QStringLiteral("Max IQ Arrival Gap:"));
        m_audioJitterNameLabel->setText(QStringLiteral("IQ Delivery Jitter:"));
    } else {
        m_audioNoteLabel->setText(QStringLiteral(
            "Radio-to-PC speaker audio health. The stream rate should stay near 24 kHz while audio is playing. "
            "The Audio Health page shows per-stream rows and timing trends."));
        m_audioBufferNameLabel->setText(QStringLiteral("RX Buffer Now:"));
        m_audioBufferPeakNameLabel->setText(QStringLiteral("RX Buffer Peak:"));
        m_audioUnderrunNameLabel->setText(QStringLiteral("Playback Underruns:"));
        m_audioUnderrunRateNameLabel->setText(QStringLiteral("Underruns (last sec):"));
        m_audioPacketGapNameLabel->setText(QStringLiteral("Audio Arrival Gap:"));
        m_audioPacketGapMaxNameLabel->setText(QStringLiteral("Max Arrival Gap:"));
        m_audioJitterNameLabel->setText(QStringLiteral("Network Jitter:"));
    }
}

void NetworkDiagnosticsDialog::updateBackendStreamRows(const QList<IRadioBackend::LinkStream>& streams)
{
    QLabel* rateVals[5] = {m_audioRateLabel, m_fftRateLabel, m_wfRateLabel, m_meterRateLabel, m_daxRateLabel};
    QLabel* dropVals[5] = {m_audioDropLabel, m_fftDropLabel, m_wfDropLabel, m_meterDropLabel, m_daxDropLabel};
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    for (int i = 0; i < 5; ++i) {
        const bool used = i < streams.size();
        m_rateNameLabels[i]->setVisible(used);
        m_dropNameLabels[i]->setVisible(used);
        rateVals[i]->setVisible(used);
        dropVals[i]->setVisible(used);
        if (!used)
            continue;
        const IRadioBackend::LinkStream& st = streams.at(i);
        const QString caption = st.name + QLatin1Char(':');
        m_rateNameLabels[i]->setText(caption);
        m_dropNameLabels[i]->setText(caption);

        // Bytes only advance on a backend tick, so the interval between two
        // changes is the measurement window; differencing against this
        // dialog's own refresh would alias between 0 and twice the rate.
        LinkStreamRate& r = m_linkStreamRates[st.name];
        if (r.changedMs == 0 || st.bytes < r.bytes) {
            r = LinkStreamRate{st.bytes, nowMs, 0.0};
        } else if (st.bytes != r.bytes) {
            const qint64 dtMs = nowMs - r.changedMs;
            if (dtMs > 0)
                r.kbps = static_cast<double>(st.bytes - r.bytes) * 8.0 / static_cast<double>(dtMs);
            r.bytes = st.bytes;
            r.changedMs = nowMs;
        } else if (nowMs - r.changedMs > 3000) {
            r.kbps = 0.0;
        }
        rateVals[i]->setText(QStringLiteral("%1 kbps").arg(static_cast<int>(r.kbps)));

        if (st.lost < 0) {
            dropVals[i]->setText(QStringLiteral("n/a (not sequenced)"));
        } else {
            const double expected = static_cast<double>(st.packets) + static_cast<double>(st.lost);
            const double pct = expected > 0.0 ? 100.0 * static_cast<double>(st.lost) / expected : 0.0;
            dropVals[i]->setText(QStringLiteral("%1 / %2 lost (%3%)")
                                     .arg(st.lost)
                                     .arg(static_cast<qint64>(expected))
                                     .arg(pct, 0, 'f', 2));
        }
    }
}

void NetworkDiagnosticsDialog::updateTransmitPanel()
{
    const IRadioBackend::LinkStats::TxPath tx = m_model->linkTx();
    m_txPathGroup->setVisible(tx.measured);
    if (!tx.measured)
        return;
    m_txPathStateLabel->setText(tx.keyed ? QStringLiteral("Transmitting")
                                     : QStringLiteral("Receiving (not keyed)"));
    m_txPathRateLabel->setText(tx.keyed
        ? QStringLiteral("%1 / %2 per s").arg(tx.packetsPerSecond, 0, 'f', 1)
                                          .arg(tx.nominalPacketsPerSecond, 0, 'f', 1)
        : QStringLiteral("idle (nominal %1 per s)").arg(tx.nominalPacketsPerSecond, 0, 'f', 1));
    m_txPathPacketsLabel->setText(QString::number(tx.packets));
    m_txPathSilenceLabel->setText(QStringLiteral("%1 (%2 per s)")
                                  .arg(tx.silencePadded)
                                  .arg(tx.silencePaddedPerSecond, 0, 'f', 0));
    m_txPathLateLabel->setText(QStringLiteral("%1 (%2 per s)")
                               .arg(tx.lateResyncs)
                               .arg(tx.lateResyncsPerSecond, 0, 'f', 0));
    m_txPathWorstLateLabel->setText(tx.worstLateUs < 0
        ? QStringLiteral("nothing sent this second")
        : (tx.worstLateUs < 1000 ? QStringLiteral("%1 µs").arg(tx.worstLateUs)
                                 : QStringLiteral("%1 ms").arg(tx.worstLateUs / 1000.0, 0, 'f', 1)));
    m_txPathFailLabel->setText(QString::number(tx.sendFailures));
}

void NetworkDiagnosticsDialog::updateLocalAudioTable(const NetworkDiagnosticsSample& sample)
{
    QTableWidget* table = m_audioStreamsTable;
    if (!table || !m_audio)
        return;
    if (!m_audioTableLocal) {
        m_audioTableLocal = true;
        table->setWordWrap(false);
        table->setHorizontalHeaderLabels({
            "Stream", "Source", "Format", "Rate", "Ring Starved",
            "Silence Sent", "IQ Lost (10 s)", "Worst Gap", "Last Block"
        });
        if (m_audioPageNote) {
            m_audioPageNote->setText(QStringLiteral(
                "This radio sends IQ, not audio: receive audio is demodulated in this application "
                "and transmit audio is modulated here into TX IQ. RX speaker: what the receive DSP "
                "feeds the output (about 24 kHz while playing; it stops while keyed on radios that "
                "hand their stream to TX). TX audio: microphone/PC audio into the TX modulator."));
        }
    }

    auto makeItem = [](const QString& text, const QColor& color = QColor("#c2ccdb")) {
        auto* item = new QTableWidgetItem(text);
        item->setForeground(color);
        return item;
    };
    auto makeNumber = [&](const QString& text, bool warning = false) {
        auto* item = makeItem(text, warning ? QColor("#e8b977") : QColor("#c2ccdb"));
        item->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        return item;
    };
    const QColor dim("#6e7a8d");
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    auto ago = [nowMs](qint64 thenMs) {
        return thenMs < 0 ? QStringLiteral("none yet")
                          : QStringLiteral("%1 ms ago").arg(std::max<qint64>(0, nowMs - thenMs));
    };

    table->setRowCount(2);
    table->clearContents();

    // RX speaker
    const AudioEngine::RxPlayoutStats p = m_audio->rxPlayoutStats();
    const qint64 rxAge = p.lastFedMs < 0 ? -1 : nowMs - p.lastFedMs;
    table->setItem(0, 0, makeItem(QStringLiteral("RX speaker")));
    const IRadioBackend::LinkStats::TxPath tx = m_model->linkTx();
    const QStringList slices = audibleSliceLabels(m_model);
    // While keyed a radio either stops its RX stream (SunSDR: nothing fed)
    // or keeps demodulating but silences the speaker path, which then carries
    // zeros or the TX monitor (ANAN: still fed at 24 kHz, ring empty).
    const bool rxSilencedKeyed = tx.keyed && p.fedRateHz > 0.0;
    QTableWidgetItem* rxSource = rxSilencedKeyed
        ? makeItem(QStringLiteral("TX: silenced / MON"), QColor("#f2994a"))
        : makeItem(slices.isEmpty() ? QStringLiteral("Demod · muted")
                                    : QStringLiteral("Demod · %1").arg(slices.join(QStringLiteral(","))));
    rxSource->setToolTip(rxSilencedKeyed
        ? QStringLiteral("Keyed: the receiver keeps running but its audio is silenced; the speaker "
                         "path carries silence, or the TX monitor when MON is on.")
        : QStringLiteral("Receive audio demodulated in this application from the radio's IQ; "
                         "unmuted slices: %1").arg(slices.isEmpty() ? QStringLiteral("none")
                                                                    : slices.join(QStringLiteral(", "))));
    table->setItem(0, 1, rxSource);
    table->setItem(0, 2, makeItem(QStringLiteral("f32 24k")));
    table->item(0, 2)->setToolTip(QStringLiteral("float32 stereo, 24 kHz"));
    table->setItem(0, 3, (tx.keyed && p.fedRateHz <= 0.0)
        ? makeItem(QStringLiteral("paused (TX)"), dim)
        : makeNumber(formatFeedRate(p.fedRateHz),
                     p.fedRateHz > 0.0 && p.fedRateHz < AudioEngine::DEFAULT_SAMPLE_RATE * 0.95));
    table->setItem(0, 4, p.portAudio
        ? makeNumber(QStringLiteral("%1/s (%2)").arg(p.starvationsPerSecond, 0, 'f', 0).arg(p.starvations),
                     p.starvationsPerSecond > 0.0)
        : makeItem(QStringLiteral("n/a (Qt audio)"), dim));
    table->setItem(0, 5, makeItem(QStringLiteral("--"), dim));
    const int iqLost = m_model->packetLossWindowDrops();
    table->setItem(0, 6, makeNumber(QString::number(iqLost), iqLost > 0));
    table->setItem(0, 7, m_model->linkRxPaused()
        ? makeItem(QStringLiteral("paused (TX)"), dim)
        : (m_model->hasLinkTiming()
               ? makeNumber(QStringLiteral("%1 ms IQ").arg(m_model->audioPacketGapMaxMs()))
               : makeItem(QStringLiteral("--"), dim)));
    table->setItem(0, 8, makeNumber(ago(p.lastFedMs), rxAge > 1000 && !tx.keyed));

    // TX audio
    const RadioModel::TxAudioFeed feed = m_model->txAudioFeed();
    table->setItem(1, 0, makeItem(QStringLiteral("TX audio")));
    table->setItem(1, 1, makeItem(tx.keyed ? QStringLiteral("Mic → mod · TX")
                                           : QStringLiteral("Mic → mod · idle"),
                                  tx.keyed ? QColor("#f2994a") : dim));
    table->item(1, 1)->setToolTip(QStringLiteral(
        "Microphone/PC audio into this application's TX modulator, which turns it into TX IQ."));
    table->setItem(1, 2, makeItem(QStringLiteral("i16 24k → IQ")));
    table->item(1, 2)->setToolTip(QStringLiteral("int16 stereo, 24 kHz, modulated to TX IQ"));
    table->setItem(1, 3, makeNumber(feed.rateHz > 0.0 ? formatFeedRate(feed.rateHz)
                                                       : QStringLiteral("idle"),
                                    tx.keyed && feed.rateHz < AudioEngine::DEFAULT_SAMPLE_RATE * 0.95));
    table->setItem(1, 4, makeItem(QStringLiteral("--"), dim));
    table->setItem(1, 5, tx.measured
        ? makeNumber(QStringLiteral("%1/s (%2)").arg(tx.silencePaddedPerSecond, 0, 'f', 0)
                                                .arg(tx.silencePadded),
                     tx.keyed && tx.silencePaddedPerSecond > 0.0)
        : makeItem(QStringLiteral("not measured"), dim));
    table->setItem(1, 6, makeItem(QStringLiteral("--"), dim));
    table->setItem(1, 7, (tx.measured && tx.worstLateUs >= 0)
        ? makeNumber(tx.worstLateUs < 1000
                         ? QStringLiteral("%1 µs send").arg(tx.worstLateUs)
                         : QStringLiteral("%1 ms send").arg(tx.worstLateUs / 1000.0, 0, 'f', 1),
                     tx.worstLateUs >= 2000)
        : makeItem(QStringLiteral("--"), dim));
    table->setItem(1, 8, makeNumber(ago(feed.lastMs)));
    table->resizeRowsToContents();
    Q_UNUSED(sample);
}

} // namespace AetherSDR
