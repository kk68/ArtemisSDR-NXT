#pragma once

#include "SpectrumWidget.h"
#include "core/CallsignInfo.h"

#include <QFrame>
#include <QRect>
#include <QString>
#include <QTimer>

class QLabel;

namespace AetherSDR {

// ---------------------------------------------------------------------------
// SpotInfoPopup
//
// The hover card for a spot chip on the panadapter.  Replaces QToolTip for
// spots because a QToolTip expires on its own after ~10 s even while the
// cursor sits still on the chip, and every spot-rect rebuild fought with
// it (#2553).  This is a frameless, input-transparent, never-activating
// window that the SpectrumWidget shows when the cursor enters a chip and
// hides when it leaves; it has no timeout.
//
//   ┌────────────────────────────────┐
//   │ [flag] TI2CC            USB    │   header: flag, callsign, mode chip
//   │ 21.2650 MHz · Spotter: W1AW    │   detail: the old tooltip lines
//   │ Spotted: 2026-09-23 13:40 UTC  │
//   │ ┌──┐ Carlos Mora        Extra  │   QRZ block (station spots only):
//   │ │📷│ San Jose, Costa Rica      │   photo, name, class, location,
//   │ └──┘ EJ79 · 3 881 km @ 245°    │   grid · distance @ bearing
//   └────────────────────────────────┘
//
// The QRZ block fills from CallsignLookupService: a cached record shows at
// once; otherwise, after the cursor has rested on the chip for a moment
// (so sweeping across a pileup never fires a lookup per chip), the service
// is asked and the block fills when the answer lands.  With QRZ off or the
// call unknown, the block shows the cty.dat country only.
// ---------------------------------------------------------------------------
class SpotInfoPopup : public QFrame {
    Q_OBJECT

public:
    // Sources whose "callsign" is a label, not a station (no QRZ block).
    static bool isStationSource(const QString& source);

    explicit SpotInfoPopup(QWidget* parent = nullptr);

    // Show (or re-fill) the card for `marker`, placed just below
    // `anchorGlobal` (the chip rect in global coordinates) and kept on
    // screen.  `detailHtml` is the source/spotter/comment/time block the
    // SpectrumWidget already formats.  Re-showing the same key only
    // repositions; a new key resets the QRZ block.
    void showForSpot(const SpectrumWidget::SpotMarker& marker,
                     const QString& detailHtml,
                     const QRect& anchorGlobal,
                     bool withQrz = true);

    // Move an already-visible card when the chip rect shifts (the
    // collision-nudge cascade moves chips between repaints).
    void moveToAnchor(const QRect& anchorGlobal);

    void hidePopup();

    // "callsign@freqKHz" of the spot on display; empty when hidden.
    QString currentKey() const { return m_key; }
    QString currentCall() const { return m_call; }

    // Fill the QRZ block.  Public so the lookup signals and the unit test
    // reach it; ignored when `info.call` is not the call on display.
    void applyInfo(const CallsignInfo& info);
    void applyPhoto(const QString& call, const QString& imagePath);

    // How long the cursor must rest on a chip before a network lookup.
    static constexpr int kLookupRestMs = 350;

    // The detail block under the header: frequency, spotter and source,
    // comment, spotted time (EiBi keeps its schedule lines).  Shared by the
    // panadapter chips and the SpotHub spot table.
    static QString detailHtmlFor(const SpectrumWidget::SpotMarker& marker);

private:
    void applyTheme();
    void resetQrzBlock(const QString& country);
    void requestLookup();
    void placeAt(const QRect& anchorGlobal);

    QString m_key;
    QString m_call;
    QRect   m_anchor;
    QTimer  m_lookupTimer;

    QLabel* m_flagLabel{nullptr};
    QLabel* m_callLabel{nullptr};
    QLabel* m_modeChip{nullptr};
    QLabel* m_detailLabel{nullptr};
    QWidget* m_qrzBlock{nullptr};
    QLabel* m_photoLabel{nullptr};
    QLabel* m_nameLabel{nullptr};
    QLabel* m_classChip{nullptr};
    QLabel* m_locationLabel{nullptr};
    QLabel* m_metaLabel{nullptr};
    bool    m_hasRecord{false};
};

} // namespace AetherSDR
