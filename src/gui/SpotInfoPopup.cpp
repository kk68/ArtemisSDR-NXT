#include "SpotInfoPopup.h"

#include "FlagAtlas.h"
#include "core/CallsignLookupService.h"
#include "core/ThemeManager.h"

#include <QDateTime>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QLocale>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QScreen>
#include <QStringList>
#include <QTimeZone>
#include <QVBoxLayout>

namespace AetherSDR {

namespace {

constexpr int kPhotoEdge = 48;
constexpr int kMaxWidth  = 340;
constexpr int kAnchorGap = 6;

// Same wording as CallsignCard: "3 881 km @ 245°", "~" for a DXCC-centre
// estimate, locale picks the unit.
QString formatDistanceBearing(double km, double bearingDeg, bool approx)
{
    const bool imperial = QLocale().measurementSystem() != QLocale::MetricSystem;
    const double value = imperial ? km * 0.621371 : km;
    const QString unit = imperial ? QStringLiteral("mi") : QStringLiteral("km");
    return QStringLiteral("%1%L2 %3 @ %4°")
        .arg(approx ? QStringLiteral("~") : QString())
        .arg(qRound(value))
        .arg(unit)
        .arg(qRound(bearingDeg), 3, 10, QLatin1Char('0'));
}

QPixmap roundedPhoto(const QPixmap& src, int edge, int radius)
{
    const QPixmap scaled = src.scaled(edge, edge, Qt::KeepAspectRatioByExpanding,
                                      Qt::SmoothTransformation);
    QPixmap out(edge, edge);
    out.fill(Qt::transparent);
    QPainter p(&out);
    p.setRenderHint(QPainter::Antialiasing);
    QPainterPath path;
    path.addRoundedRect(0, 0, edge, edge, radius, radius);
    p.setClipPath(path);
    p.drawPixmap((edge - scaled.width()) / 2, (edge - scaled.height()) / 2, scaled);
    return out;
}

} // namespace

QString SpotInfoPopup::detailHtmlFor(const SpectrumWidget::SpotMarker& sm)
{
    if (sm.source == QStringLiteral("EiBi")) {
        QString tip = QStringLiteral("<b>%1 MHz</b>").arg(sm.freqMhz, 0, 'f', 4);
        if (!sm.comment.isEmpty()) {
            const QStringList parts = sm.comment.split(QStringLiteral(" | "));
            QStringList lines;
            lines.reserve(parts.size());
            for (const QString& part : parts)
                lines << part.toHtmlEscaped();
            if (!lines.isEmpty())
                tip += QStringLiteral("<br>") + lines.join(QStringLiteral("<br>"));
        }
        tip += QStringLiteral("<br><small style='color:%1;'>Source: EiBi Shortwave Schedules (eibispace.de)</small>")
                   .arg(ThemeManager::instance().color(QStringLiteral("color.text.label")).name());
        return tip;
    }

    QString tip = QStringLiteral("<b>%1 MHz</b>").arg(sm.freqMhz, 0, 'f', 4);
    QStringList who;
    if (!sm.spotterCallsign.isEmpty())
        who << QStringLiteral("Spotter: %1").arg(sm.spotterCallsign.toHtmlEscaped());
    if (!sm.source.isEmpty())
        who << QStringLiteral("Source: %1").arg(sm.source.toHtmlEscaped());
    if (!who.isEmpty())
        tip += QStringLiteral("<br>%1").arg(who.join(QStringLiteral(" &nbsp;&middot;&nbsp; ")));
    if (!sm.comment.isEmpty())
        tip += QStringLiteral("<br>%1").arg(sm.comment.toHtmlEscaped());
    if (sm.timestampMs > 0)
        tip += QStringLiteral("<br>Spotted: %1 UTC").arg(
            QDateTime::fromMSecsSinceEpoch(sm.timestampMs, QTimeZone::utc())
                .toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")));
    return tip;
}

bool SpotInfoPopup::isStationSource(const QString& source)
{
    return source != QLatin1String("SHistory")
        && source != QLatin1String("QRM")
        && source != QLatin1String("Memory")
        && source != QLatin1String("EiBi");
}

SpotInfoPopup::SpotInfoPopup(QWidget* parent)
    : QFrame(parent, Qt::ToolTip | Qt::FramelessWindowHint | Qt::WindowTransparentForInput
                     | Qt::WindowDoesNotAcceptFocus)
{
    setObjectName(QStringLiteral("spotInfoPopup"));
    setAttribute(Qt::WA_ShowWithoutActivating);
    setFocusPolicy(Qt::NoFocus);
    setMaximumWidth(kMaxWidth);

    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(10, 8, 10, 8);
    outer->setSpacing(4);

    // Header: flag, callsign, mode chip.
    auto* header = new QHBoxLayout;
    header->setSpacing(6);
    m_flagLabel = new QLabel(this);
    m_flagLabel->setFixedSize(22, 16);
    m_flagLabel->setScaledContents(true);
    header->addWidget(m_flagLabel);
    m_callLabel = new QLabel(this);
    m_callLabel->setObjectName(QStringLiteral("spotInfoCall"));
    header->addWidget(m_callLabel);
    header->addStretch(1);
    m_modeChip = new QLabel(this);
    m_modeChip->setObjectName(QStringLiteral("spotInfoChip"));
    header->addWidget(m_modeChip);
    outer->addLayout(header);

    // Spot detail block (frequency, source, spotter, comment, time).
    m_detailLabel = new QLabel(this);
    m_detailLabel->setObjectName(QStringLiteral("spotInfoDetail"));
    m_detailLabel->setTextFormat(Qt::RichText);
    m_detailLabel->setWordWrap(true);
    outer->addWidget(m_detailLabel);

    // QRZ block: photo left, three text rows right.
    m_qrzBlock = new QWidget(this);
    auto* qrz = new QHBoxLayout(m_qrzBlock);
    qrz->setContentsMargins(0, 4, 0, 0);
    qrz->setSpacing(8);
    m_photoLabel = new QLabel(m_qrzBlock);
    m_photoLabel->setFixedSize(kPhotoEdge, kPhotoEdge);
    m_photoLabel->setAlignment(Qt::AlignCenter);
    m_photoLabel->setObjectName(QStringLiteral("spotInfoPhoto"));
    qrz->addWidget(m_photoLabel, 0, Qt::AlignTop);
    auto* rows = new QVBoxLayout;
    rows->setContentsMargins(0, 0, 0, 0);
    rows->setSpacing(1);
    auto* nameRow = new QHBoxLayout;
    nameRow->setSpacing(6);
    m_nameLabel = new QLabel(m_qrzBlock);
    m_nameLabel->setObjectName(QStringLiteral("spotInfoName"));
    nameRow->addWidget(m_nameLabel);
    nameRow->addStretch(1);
    m_classChip = new QLabel(m_qrzBlock);
    m_classChip->setObjectName(QStringLiteral("spotInfoChip"));
    nameRow->addWidget(m_classChip);
    rows->addLayout(nameRow);
    m_locationLabel = new QLabel(m_qrzBlock);
    m_locationLabel->setObjectName(QStringLiteral("spotInfoLocation"));
    m_locationLabel->setWordWrap(true);
    rows->addWidget(m_locationLabel);
    m_metaLabel = new QLabel(m_qrzBlock);
    m_metaLabel->setObjectName(QStringLiteral("spotInfoMeta"));
    rows->addWidget(m_metaLabel);
    rows->addStretch(1);
    qrz->addLayout(rows, 1);
    outer->addWidget(m_qrzBlock);

    m_lookupTimer.setSingleShot(true);
    m_lookupTimer.setInterval(kLookupRestMs);
    connect(&m_lookupTimer, &QTimer::timeout, this, &SpotInfoPopup::requestLookup);

    auto& svc = CallsignLookupService::instance();
    connect(&svc, &CallsignLookupService::infoReady, this,
            [this](const CallsignInfo& info, bool) { applyInfo(info); });
    connect(&svc, &CallsignLookupService::photoReady, this, &SpotInfoPopup::applyPhoto);

    applyTheme();
}

void SpotInfoPopup::applyTheme()
{
    ThemeManager::instance().applyStyleSheet(this,
        "QFrame#spotInfoPopup {"
        "  background: {{color.background.0}};"
        "  border: 1px solid {{color.border.strong}};"
        "  border-radius: 4px;"
        "}"
        "QLabel { color: {{color.text.primary}}; font-size: 12px; background: transparent; }"
        "QLabel#spotInfoCall { font-size: 14px; font-weight: bold; }"
        "QLabel#spotInfoDetail { color: {{color.text.secondary}}; }"
        "QLabel#spotInfoName { font-weight: bold; }"
        "QLabel#spotInfoLocation { color: {{color.text.secondary}}; }"
        "QLabel#spotInfoMeta { color: {{color.text.label}}; font-size: 11px; }"
        "QLabel#spotInfoChip {"
        "  color: {{color.accent}};"
        "  border: 1px solid {{color.accent.dim}};"
        "  border-radius: 3px;"
        "  padding: 0px 4px;"
        "  font-size: 10px;"
        "  font-weight: bold;"
        "}"
        "QLabel#spotInfoPhoto {"
        "  background: {{color.background.2}};"
        "  border-radius: 6px;"
        "  color: {{color.text.label}};"
        "  font-size: 20px;"
        "}");
}

void SpotInfoPopup::showForSpot(const SpectrumWidget::SpotMarker& marker,
                                const QString& detailHtml,
                                const QRect& anchorGlobal,
                                bool withQrz)
{
    const QString key = marker.callsign + QChar('@')
        + QString::number(qRound(marker.freqMhz * 1000.0));
    const bool sameSpot = (key == m_key) && isVisible();
    m_key = key;
    m_anchor = anchorGlobal;

    m_callLabel->setText(marker.callsign);
    const QPixmap flag = marker.flag.isEmpty()
        ? QPixmap() : FlagAtlas::instance().flagPixmap(marker.flag);
    m_flagLabel->setPixmap(flag);
    m_flagLabel->setVisible(!flag.isNull());
    m_modeChip->setText(marker.mode.toUpper());
    m_modeChip->setVisible(!marker.mode.isEmpty());
    m_detailLabel->setText(detailHtml);
    m_detailLabel->setVisible(!detailHtml.isEmpty());

    if (!sameSpot) {
        m_lookupTimer.stop();
        m_call.clear();
        m_hasRecord = false;
        if (withQrz && isStationSource(marker.source) && !marker.callsign.trimmed().isEmpty()) {
            m_call = marker.callsign.trimmed().toUpper();
            resetQrzBlock(marker.country);
            auto& svc = CallsignLookupService::instance();
            const CallsignInfo cached = svc.cachedEntry(m_call);
            if (cached.isValid()) {
                applyInfo(cached);
                const QString photo = svc.photoPathFor(m_call);
                if (!photo.isEmpty()) applyPhoto(m_call, photo);
            }
            // Ask the network only once the cursor has rested here; the
            // service also refreshes a stale cache entry on this path.
            if (svc.enabled())
                m_lookupTimer.start();
        } else {
            m_qrzBlock->setVisible(false);
        }
    }

    adjustSize();
    placeAt(anchorGlobal);
    if (!isVisible())
        show();
}

void SpotInfoPopup::resetQrzBlock(const QString& country)
{
    m_photoLabel->setPixmap(QPixmap());
    m_photoLabel->setText(QStringLiteral("📷"));
    m_nameLabel->clear();
    m_nameLabel->setVisible(false);
    m_classChip->clear();
    m_classChip->setVisible(false);
    m_locationLabel->setText(country);
    m_locationLabel->setVisible(!country.isEmpty());
    m_metaLabel->clear();
    m_metaLabel->setVisible(false);
    m_qrzBlock->setVisible(true);
}

void SpotInfoPopup::requestLookup()
{
    if (m_call.isEmpty() || !isVisible())
        return;
    CallsignLookupService::instance().lookup(m_call);
}

void SpotInfoPopup::applyInfo(const CallsignInfo& info)
{
    if (m_call.isEmpty() || !info.isValid()
        || info.call.compare(m_call, Qt::CaseInsensitive) != 0)
        return;
    // A country-level stand-in must not overwrite a real record that a
    // cache hit already painted.
    if (info.prefixOnly && m_hasRecord)
        return;
    m_hasRecord = !info.prefixOnly;

    const QString name = info.prefixOnly ? QString() : info.displayName();
    m_nameLabel->setText(name);
    m_nameLabel->setVisible(!name.isEmpty() && name != info.call);
    m_classChip->setText(info.licenseClass);
    m_classChip->setVisible(!info.licenseClass.isEmpty());
    const QString loc = info.prefixOnly ? info.country : info.displayLocation();
    m_locationLabel->setText(loc);
    m_locationLabel->setVisible(!loc.isEmpty());

    QStringList meta;
    if (!info.grid.isEmpty()) meta << info.grid;
    if (info.distanceKm >= 0.0)
        meta << formatDistanceBearing(info.distanceKm, info.bearingDeg, info.distanceApprox);
    m_metaLabel->setText(meta.join(QStringLiteral("  ·  ")));
    m_metaLabel->setVisible(!meta.isEmpty());
    m_qrzBlock->setVisible(true);

    if (isVisible()) {
        adjustSize();
        placeAt(m_anchor);
    }
}

void SpotInfoPopup::applyPhoto(const QString& call, const QString& imagePath)
{
    if (m_call.isEmpty() || call.compare(m_call, Qt::CaseInsensitive) != 0)
        return;
    QImage img(imagePath);
    if (img.isNull())
        return;
    m_photoLabel->setText(QString());
    m_photoLabel->setPixmap(roundedPhoto(QPixmap::fromImage(img), kPhotoEdge, 6));
}

void SpotInfoPopup::moveToAnchor(const QRect& anchorGlobal)
{
    if (!isVisible() || anchorGlobal == m_anchor)
        return;
    m_anchor = anchorGlobal;
    placeAt(anchorGlobal);
}

void SpotInfoPopup::placeAt(const QRect& anchorGlobal)
{
    const QSize sz = sizeHint().expandedTo(size().boundedTo(sizeHint()));
    QPoint pos(anchorGlobal.left(), anchorGlobal.bottom() + kAnchorGap);
    QScreen* scr = QGuiApplication::screenAt(anchorGlobal.center());
    if (!scr) scr = QGuiApplication::primaryScreen();
    if (scr) {
        const QRect avail = scr->availableGeometry();
        if (pos.y() + sz.height() > avail.bottom())
            pos.setY(anchorGlobal.top() - kAnchorGap - sz.height());
        pos.setX(qBound(avail.left(), pos.x(), qMax(avail.left(), avail.right() - sz.width())));
        pos.setY(qBound(avail.top(), pos.y(), qMax(avail.top(), avail.bottom() - sz.height())));
    }
    move(pos);
}

void SpotInfoPopup::hidePopup()
{
    m_lookupTimer.stop();
    m_key.clear();
    m_call.clear();
    m_hasRecord = false;
    hide();
}

} // namespace AetherSDR
