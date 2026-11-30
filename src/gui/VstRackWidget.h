#pragma once

#include "core/vst/VstTypes.h"

#include <QHash>
#include <QPointF>
#include <QRectF>
#include <QVector>
#include <QWidget>

class QTimer;

namespace AetherSDR {

namespace vst { class VstChain; }

// Painted plug-in rack in the StripChainWidget visual language:
//
//   [IN] ─▶ ┃ name        ┃ ─▶ ┃ name        ┃ ─▶ [OUT]
//           ┃ 1.3 ms·0.1  ┃    ┃ 0.0 ms·0.0  ┃
//
// Each module box carries the plug-in name (elided), a format badge
// (VST3 / VST2 / VST2·32), a status LED and a second line with the
// entry's latency in milliseconds at the chain's sample rate plus the
// last measured process() cost.  Drag a box to reorder (VstChain::
// moveEntry), double-click to open the native editor, right-click for
// Bypass / Open editor / Remove.  One box can be selected; the panel and
// applet act on that selection through selectionChanged().
//
// The drag is widget-internal (mouse tracking, no QDrag) so a synthetic
// press / move / release from a test reorders the chain without a nested
// drag event loop.  The widget never owns the chain; setChain(nullptr)
// paints an empty rack.
class VstRackWidget : public QWidget {
    Q_OBJECT

public:
    explicit VstRackWidget(QWidget* parent = nullptr);

    void setChain(vst::VstChain* chain);
    vst::VstChain* chain() const { return m_chain; }

    // Number of module boxes currently laid out (endpoints excluded).
    int boxCount() const;

    int  selectedIndex() const { return m_selected; }
    void setSelectedIndex(int index);

    // Reorder through the chain; kept public so callers (and tests) can
    // drive the same path the mouse drag uses.
    void moveEntry(int from, int to);

    // Opens the native editor for `index`, owned by this widget's
    // top-level window so the plug-in window stays above the host.
    void openEditor(int index);

    // Text the badge / LED show for `index` — exposed so tests can assert
    // the painted state without scraping pixels.
    QString badgeTextFor(int index) const;
    QString ledStateFor(int index) const;

    // Painted rectangle of module `index` (widget coordinates), so a test
    // can aim synthetic mouse events without duplicating the layout maths.
    QRectF boxRect(int index) const;

    QSize sizeHint() const override;

signals:
    void selectionChanged(int index);

protected:
    void paintEvent(QPaintEvent* ev) override;
    void mousePressEvent(QMouseEvent* ev) override;
    void mouseMoveEvent(QMouseEvent* ev) override;
    void mouseReleaseEvent(QMouseEvent* ev) override;
    void mouseDoubleClickEvent(QMouseEvent* ev) override;
    void contextMenuEvent(QContextMenuEvent* ev) override;
    void keyPressEvent(QKeyEvent* ev) override;
    void leaveEvent(QEvent* ev) override;
    void resizeEvent(QResizeEvent* ev) override;
    bool event(QEvent* ev) override;

private:
    struct Box {
        int    entryIndex{-1};   // -1 on the IN / OUT endpoints
        QRectF rect;
        bool   isEndpoint{false};
    };

    void rebuildLayout();
    int  hitTest(const QPointF& pos) const;         // index into m_boxes or -1
    int  dropInsertIndex(const QPointF& pos) const; // entry-list insert slot
    void refreshFromChain();
    vst::Bitness bitnessFor(const QString& path);
    void paintModule(class QPainter& p, const Box& box, int entryIndex,
                     bool ghost) const;

    vst::VstChain*  m_chain{nullptr};
    QVector<Box>    m_boxes;
    QHash<QString, vst::Bitness> m_bitness;   // probed once per plug-in path
    QTimer*         m_tick{nullptr};          // live ms readout + loading pulse
    float           m_pulsePhase{0.0f};
    int             m_selected{-1};
    int             m_hover{-1};

    // Drag state — press position and the box being dragged; the drag
    // becomes real after a few pixels of movement.
    QPoint  m_pressPos;
    int     m_pressBox{-1};
    bool    m_dragging{false};
    QPointF m_dragPos;
    int     m_dropIndex{-1};
};

} // namespace AetherSDR
