#include "VstRackWidget.h"
#include "core/ThemeManager.h"
#include "core/vst/VstChain.h"
#include "core/vst/VstPluginScanner.h"

#include <QContextMenuEvent>
#include <QFontMetrics>
#include <QHelpEvent>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QTimer>
#include <QToolTip>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

namespace {

// Geometry mirrors StripChainWidget but the boxes are wider: a plug-in
// name plus a badge and a latency line need room that a 4-letter stage
// label never did.
constexpr int   kBoxW        = 128;
constexpr int   kBoxH        = 44;
constexpr int   kEndpointW   = 40;
constexpr int   kGap         = 14;
constexpr int   kMarginX     = 8;
constexpr int   kMarginY     = 4;
constexpr int   kRowGap      = 16;
constexpr int   kArrowTip    = 3;
constexpr int   kStub        = 5;
constexpr qreal kRadius      = 5.0;
constexpr int   kBadgeH      = 12;
constexpr int   kLedR        = 3;
constexpr int   kDragSlop    = 6;
constexpr int   kTickMs      = 250;

// Token accessors — same names StripChainWidget paints with so the two
// strips read as one family.
inline QColor tok(const char* name)
{
    return ThemeManager::instance().color(QLatin1String(name));
}
inline QColor kBg()            { return tok("color.background.0"); }
inline QColor kBgBox()         { return tok("color.background.0"); }
inline QColor kBgActive()      { return tok("color.background.1"); }
inline QColor kBgEndpoint()    { return tok("color.background.1"); }
inline QColor kBorderIdle()    { return tok("color.background.1"); }
inline QColor kBorderActive()  { return tok("color.accent.dim"); }
inline QColor kBorderSelect()  { return tok("color.border.accent"); }
inline QColor kBorderHover()   { return tok("color.accent.bright"); }
inline QColor kConnector()     { return tok("color.background.1"); }
inline QColor kTextLabel()     { return tok("color.text.primary"); }
inline QColor kTextSecondary() { return tok("color.text.secondary"); }
inline QColor kTextDim()       { return tok("color.text.label"); }
inline QColor kBadgeBorder()   { return tok("color.border.subtle"); }
inline QColor kLedReady()      { return tok("color.accent.success"); }
inline QColor kLedLoading()    { return tok("color.accent.warning"); }
inline QColor kLedFault()      { return tok("color.accent.danger"); }
inline QColor kLedGrey()       { return tok("color.text.disabled"); }
inline QColor kDropIndicator() { return tok("color.accent.dim"); }

QString badgeText(vst::Format format, vst::Bitness bitness)
{
    QString text = format == vst::Format::Vst2 ? QStringLiteral("VST2")
                                               : QStringLiteral("VST3");
    // Only the 32-bit case is called out: it is bridged out-of-process,
    // which the operator should be able to see at a glance.
    if (bitness == vst::Bitness::X86) text += QString::fromUtf8("\xc2\xb7" "32");
    return text;
}

} // namespace

VstRackWidget::VstRackWidget(QWidget* parent) : QWidget(parent)
{
    setMouseTracking(true);
    setFocusPolicy(Qt::ClickFocus);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setMinimumHeight(kBoxH + 2 * kMarginY);
    setAccessibleName(QStringLiteral("VST plug-in rack"));
    setAccessibleDescription(QStringLiteral(
        "Ordered plug-in modules; drag to reorder, double-click to open an editor"));

    // The per-block ms readout and the Loading pulse both live on this
    // timer; it only runs while a chain is bound so an idle rack costs
    // nothing.
    m_tick = new QTimer(this);
    m_tick->setInterval(kTickMs);
    connect(m_tick, &QTimer::timeout, this, [this]() {
        m_pulsePhase += kTickMs / 1000.0f;
        if (isVisible()) update();
    });
}

void VstRackWidget::setChain(vst::VstChain* chain)
{
    if (m_chain == chain) return;
    if (m_chain) disconnect(m_chain, nullptr, this, nullptr);
    m_chain = chain;
    m_selected = -1;
    m_hover = -1;
    if (m_chain) {
        connect(m_chain, &vst::VstChain::entriesChanged,
                this, &VstRackWidget::refreshFromChain);
        connect(m_chain, &vst::VstChain::entryStatusChanged,
                this, [this](int) { update(); });
        connect(m_chain, &vst::VstChain::mastersChanged,
                this, [this]() { update(); });
        m_tick->start();
    } else {
        m_tick->stop();
    }
    refreshFromChain();
    emit selectionChanged(m_selected);
}

int VstRackWidget::boxCount() const
{
    int n = 0;
    for (const auto& b : m_boxes) if (!b.isEndpoint) ++n;
    return n;
}

void VstRackWidget::setSelectedIndex(int index)
{
    const int n = boxCount();
    if (index < 0 || index >= n) index = -1;
    if (index == m_selected) return;
    m_selected = index;
    update();
    emit selectionChanged(m_selected);
}

void VstRackWidget::moveEntry(int from, int to)
{
    if (!m_chain) return;
    const int n = boxCount();
    if (from < 0 || from >= n || to < 0 || to >= n || from == to) return;
    m_chain->moveEntry(from, to);
    // Keep the selection on the module the operator just moved.
    m_selected = to;
    refreshFromChain();
    emit selectionChanged(m_selected);
}

void VstRackWidget::openEditor(int index)
{
    if (!m_chain || index < 0 || index >= boxCount()) return;
    void* owner = nullptr;
#ifdef Q_OS_WIN
    // The bridge parents the plug-in window to this HWND so it floats
    // above the host instead of vanishing behind the main window.
    if (QWidget* top = window()) owner = reinterpret_cast<void*>(top->winId());
#endif
    m_chain->openEditor(index, owner);
}

vst::Bitness VstRackWidget::bitnessFor(const QString& path)
{
    // probeBitness reads the PE header from disk; cache it so a repaint
    // never touches the file system.
    auto it = m_bitness.find(path);
    if (it != m_bitness.end()) return it.value();
    const vst::Bitness b = vst::VstPluginScanner::probeBitness(path);
    m_bitness.insert(path, b);
    return b;
}

QString VstRackWidget::badgeTextFor(int index) const
{
    if (!m_chain) return {};
    const auto entries = m_chain->entries();
    if (index < 0 || index >= entries.size()) return {};
    const auto it = m_bitness.constFind(entries[index].path);
    const vst::Bitness b = it == m_bitness.constEnd() ? vst::Bitness::Unknown : it.value();
    return badgeText(entries[index].format, b);
}

QRectF VstRackWidget::boxRect(int index) const
{
    for (const auto& b : m_boxes)
        if (!b.isEndpoint && b.entryIndex == index) return b.rect;
    return {};
}

QString VstRackWidget::ledStateFor(int index) const
{
    if (!m_chain) return {};
    const auto entries = m_chain->entries();
    if (index < 0 || index >= entries.size()) return {};
    return vst::entryStatusName(entries[index].status);
}

void VstRackWidget::refreshFromChain()
{
    if (m_chain) {
        // Warm the bitness cache off the paint path.
        for (const auto& e : m_chain->entries()) bitnessFor(e.path);
    }
    if (m_selected >= boxCount()) m_selected = -1;
    rebuildLayout();
    updateGeometry();
    update();
}

void VstRackWidget::rebuildLayout()
{
    m_boxes.clear();
    const int n = m_chain ? static_cast<int>(m_chain->entries().size()) : 0;

    // Row-wrap left-to-right.  IN and OUT are narrow endpoints; each
    // module box is kBoxW wide.  A row holds as many modules as fit in
    // the current width, and the layout always yields at least one row.
    const int avail = std::max(kBoxW, width() - 2 * kMarginX);
    const int perRow = std::max(1, (avail - 2 * (kEndpointW + kGap)) / (kBoxW + kGap));

    qreal x = kMarginX;
    qreal y = kMarginY;
    int   col = 0;
    auto place = [&](int entryIndex, bool endpoint) {
        const int w = endpoint ? kEndpointW : kBoxW;
        if (!endpoint && col >= perRow) {
            col = 0;
            x = kMarginX + kEndpointW + kGap;   // align under the first module
            y += kBoxH + kRowGap;
        }
        Box b;
        b.entryIndex = entryIndex;
        b.isEndpoint = endpoint;
        b.rect = QRectF(x, y, w, kBoxH);
        m_boxes.append(b);
        x += w + kGap;
        if (!endpoint) ++col;
    };

    place(-1, true);
    for (int i = 0; i < n; ++i) place(i, false);
    place(-1, true);

    const int rows = 1 + static_cast<int>((y - kMarginY) / (kBoxH + kRowGap));
    const int desiredH = 2 * kMarginY + rows * kBoxH + (rows - 1) * kRowGap;
    if (height() != desiredH) setFixedHeight(desiredH);
}

int VstRackWidget::hitTest(const QPointF& pos) const
{
    for (int i = 0; i < m_boxes.size(); ++i)
        if (m_boxes[i].rect.contains(pos)) return i;
    return -1;
}

int VstRackWidget::dropInsertIndex(const QPointF& pos) const
{
    // Nearest module centre decides the slot; the cursor's side of that
    // centre decides before / after.  Endpoints clamp to the ends.
    const int n = boxCount();
    if (n == 0) return 0;
    int best = -1;
    qreal bestD = std::numeric_limits<qreal>::max();
    for (int i = 0; i < m_boxes.size(); ++i) {
        if (m_boxes[i].isEndpoint) continue;
        const QPointF c = m_boxes[i].rect.center();
        const qreal d = std::hypot(pos.x() - c.x(), (pos.y() - c.y()) * 2.0);
        if (d < bestD) { bestD = d; best = i; }
    }
    if (best < 0) return 0;
    const int entry = m_boxes[best].entryIndex;
    const bool after = pos.x() > m_boxes[best].rect.center().x();
    return std::clamp(after ? entry + 1 : entry, 0, n);
}

QSize VstRackWidget::sizeHint() const
{
    const int n = std::max(1, boxCount());
    return QSize(2 * kMarginX + 2 * (kEndpointW + kGap) + n * kBoxW + (n - 1) * kGap,
                 std::max(height(), kBoxH + 2 * kMarginY));
}

void VstRackWidget::paintModule(QPainter& p, const Box& box, int entryIndex,
                                bool ghost) const
{
    const auto entries = m_chain ? m_chain->entries() : QList<vst::VstChain::Entry>{};
    if (entryIndex < 0 || entryIndex >= entries.size()) return;
    const auto& e = entries[entryIndex];
    const bool inPath = e.status == vst::EntryStatus::Ready;
    const bool selected = (entryIndex == m_selected);
    const bool hovered  = (!ghost && m_hover >= 0 && m_hover < m_boxes.size()
                           && m_boxes[m_hover].entryIndex == entryIndex);

    QColor body   = inPath ? kBgActive() : kBgBox();
    QColor border = selected ? kBorderSelect()
                  : hovered  ? kBorderHover()
                  : inPath   ? kBorderActive() : kBorderIdle();
    if (ghost) { body.setAlphaF(0.6); border.setAlphaF(0.6); }

    p.setBrush(body);
    p.setPen(QPen(border, selected ? 1.5 : 1.0));
    p.drawRoundedRect(box.rect, kRadius, kRadius);

    // Status LED, top-left.  Loading breathes between the warning colour
    // and its dimmed self so a stuck load is visibly "still trying".
    QColor led = kLedGrey();
    switch (e.status) {
    case vst::EntryStatus::Ready:    led = kLedReady(); break;
    case vst::EntryStatus::Fault:    led = kLedFault(); break;
    case vst::EntryStatus::Loading: {
        led = kLedLoading();
        const float pulse = 0.55f + 0.45f * std::sin(m_pulsePhase * 2.0f * 3.14159265f);
        led.setAlphaF(std::clamp(pulse, 0.0f, 1.0f));
        break;
    }
    case vst::EntryStatus::Off:
    case vst::EntryStatus::Bypassed: led = kLedGrey(); break;
    }
    const QPointF ledC(box.rect.left() + 8, box.rect.top() + 9);
    p.setPen(Qt::NoPen);
    p.setBrush(led);
    p.drawEllipse(ledC, kLedR, kLedR);

    // Format badge, top-right.
    QFont badgeFont = p.font();
    badgeFont.setPixelSize(8);
    badgeFont.setBold(true);
    const QString badge = badgeText(e.format, m_bitness.value(e.path, vst::Bitness::Unknown));
    const int badgeW = QFontMetrics(badgeFont).horizontalAdvance(badge) + 8;
    const QRectF badgeRect(box.rect.right() - badgeW - 4, box.rect.top() + 3, badgeW, kBadgeH);
    p.setPen(QPen(kBadgeBorder(), 1.0));
    p.setBrush(Qt::NoBrush);
    p.drawRoundedRect(badgeRect, 3.0, 3.0);
    p.setFont(badgeFont);
    p.setPen(kTextSecondary());
    p.drawText(badgeRect, Qt::AlignCenter, badge);

    // Name, elided to the space between LED and badge.
    QFont nameFont = p.font();
    nameFont.setPixelSize(11);
    nameFont.setBold(true);
    p.setFont(nameFont);
    const QRectF nameRect(box.rect.left() + 15, box.rect.top() + 2,
                          badgeRect.left() - box.rect.left() - 18, 16);
    const QString name = QFontMetrics(nameFont).elidedText(
        e.name.isEmpty() ? QStringLiteral("(unnamed)") : e.name,
        Qt::ElideRight, static_cast<int>(nameRect.width()));
    p.setPen(inPath ? kTextLabel() : kTextDim());
    p.drawText(nameRect, Qt::AlignLeft | Qt::AlignVCenter, name);

    // Second line: latency in ms at the chain's rate, then the last
    // process() cost.  A fault replaces both with its message.
    QFont subFont = p.font();
    subFont.setPixelSize(9);
    subFont.setBold(false);
    p.setFont(subFont);
    const QRectF subRect(box.rect.left() + 6, box.rect.top() + 22, box.rect.width() - 12, 16);
    QString sub;
    if (e.status == vst::EntryStatus::Fault) {
        sub = e.fault.isEmpty() ? QStringLiteral("fault") : e.fault;
        p.setPen(kLedFault());
    } else {
        const double rate = m_chain ? m_chain->sampleRate() : 0.0;
        const double latMs = rate > 0.0 ? e.latencySamples * 1000.0 / rate : 0.0;
        sub = QStringLiteral("%1 ms \xc2\xb7 %2 ms")
                  .arg(latMs, 0, 'f', 1)
                  .arg(e.lastBlockMs, 0, 'f', 2);
        p.setPen(kTextDim());
    }
    p.drawText(subRect, Qt::AlignLeft | Qt::AlignVCenter,
               QFontMetrics(subFont).elidedText(sub, Qt::ElideRight,
                                                static_cast<int>(subRect.width())));
}

void VstRackWidget::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.fillRect(rect(), kBg());
    if (m_boxes.isEmpty()) rebuildLayout();

    auto arrowHead = [&](QPointF tip, QPointF from) {
        const QPointF dir = tip - from;
        const qreal len = std::hypot(dir.x(), dir.y());
        if (len < 0.01) return;
        const QPointF u(dir.x() / len, dir.y() / len);
        const QPointF perp(-u.y(), u.x());
        QPainterPath head;
        head.moveTo(tip);
        head.lineTo(tip - u * kArrowTip + perp * kArrowTip);
        head.lineTo(tip - u * kArrowTip - perp * kArrowTip);
        head.closeSubpath();
        p.setBrush(kConnector());
        p.setPen(Qt::NoPen);
        p.drawPath(head);
    };

    // Connectors.  Same row: straight arrow.  Row break: stub right,
    // drop into the row gap, run left, drop to the next box's centre.
    for (int i = 0; i + 1 < m_boxes.size(); ++i) {
        const QRectF a = m_boxes[i].rect;
        const QRectF b = m_boxes[i + 1].rect;
        p.setPen(QPen(kConnector(), 2.0));
        if (qFuzzyCompare(a.center().y(), b.center().y())) {
            const QPointF from(a.right(), a.center().y());
            const QPointF to(b.left() - 1, b.center().y());
            p.drawLine(from, to);
            arrowHead(to, from);
        } else {
            const qreal midY = a.bottom() + kRowGap / 2.0;
            const QPointF p0(a.right(), a.center().y());
            const QPointF p1(a.right() + kStub, a.center().y());
            const QPointF p2(a.right() + kStub, midY);
            const QPointF p3(b.left() - kStub, midY);
            const QPointF p4(b.left() - kStub, b.center().y());
            const QPointF p5(b.left() - 1, b.center().y());
            p.drawLine(p0, p1); p.drawLine(p1, p2); p.drawLine(p2, p3);
            p.drawLine(p3, p4); p.drawLine(p4, p5);
            arrowHead(p5, p4);
        }
    }

    QFont labelFont = p.font();
    labelFont.setPixelSize(11);
    labelFont.setBold(true);

    for (int i = 0; i < m_boxes.size(); ++i) {
        const Box& b = m_boxes[i];
        if (b.isEndpoint) {
            p.setBrush(kBgEndpoint());
            p.setPen(QPen(kBorderIdle(), 1.0));
            p.drawRoundedRect(b.rect, kRadius, kRadius);
            p.setFont(labelFont);
            p.setPen(kTextLabel());
            p.drawText(b.rect, Qt::AlignCenter, i == 0 ? QStringLiteral("IN")
                                                       : QStringLiteral("OUT"));
            continue;
        }
        if (m_dragging && i == m_pressBox) {
            // The dragged module leaves a dashed placeholder behind.
            p.setBrush(Qt::NoBrush);
            QPen pen(kBorderActive(), 1.0, Qt::DashLine);
            p.setPen(pen);
            p.drawRoundedRect(b.rect, kRadius, kRadius);
            continue;
        }
        paintModule(p, b, b.entryIndex, false);
    }

    if (m_boxes.size() == 2) {
        // Empty rack — say so between the endpoints rather than showing
        // two lonely boxes.
        QFont hint = p.font();
        hint.setPixelSize(10);
        hint.setBold(false);
        p.setFont(hint);
        p.setPen(kTextDim());
        const QRectF gap(m_boxes[0].rect.right(), m_boxes[0].rect.top(),
                         m_boxes[1].rect.left() - m_boxes[0].rect.right(), kBoxH);
        p.drawText(gap, Qt::AlignCenter, QStringLiteral("no plug-ins \xe2\x80\x94 press ADD"));
    }

    // Drop indicator — a vertical bar at the slot the drag would land in.
    if (m_dragging && m_dropIndex >= 0) {
        qreal x = 0, top = 0, bottom = 0;
        // Slot k sits between module k-1 and module k (endpoints bracket
        // the ends).  Boxes are stored IN, modules..., OUT.
        const int n = boxCount();
        const int slot = std::clamp(m_dropIndex, 0, n);
        const Box& before = m_boxes[slot];          // IN or module slot-1
        const Box& after  = m_boxes[slot + 1];      // module slot or OUT
        if (qFuzzyCompare(before.rect.center().y(), after.rect.center().y())) {
            x = (before.rect.right() + after.rect.left()) / 2.0;
        } else {
            x = after.rect.left() - kGap / 2.0;
        }
        top = after.rect.top() - 2;
        bottom = after.rect.bottom() + 2;
        p.setPen(QPen(kDropIndicator(), 3.0));
        p.drawLine(QPointF(x, top), QPointF(x, bottom));

        // Ghost of the dragged module under the cursor.
        Box ghost = m_boxes[m_pressBox];
        ghost.rect.moveCenter(m_dragPos);
        paintModule(p, ghost, ghost.entryIndex, true);
    }
}

void VstRackWidget::mousePressEvent(QMouseEvent* ev)
{
    if (ev->button() != Qt::LeftButton) { QWidget::mousePressEvent(ev); return; }
    const int idx = hitTest(ev->position());
    m_pressBox = (idx >= 0 && !m_boxes[idx].isEndpoint) ? idx : -1;
    m_pressPos = ev->position().toPoint();
    m_dragging = false;
    setSelectedIndex(m_pressBox >= 0 ? m_boxes[m_pressBox].entryIndex : -1);
    ev->accept();
}

void VstRackWidget::mouseMoveEvent(QMouseEvent* ev)
{
    if (m_pressBox < 0 || !(ev->buttons() & Qt::LeftButton)) {
        const int idx = hitTest(ev->position());
        const int hover = (idx >= 0 && !m_boxes[idx].isEndpoint) ? idx : -1;
        if (hover != m_hover) { m_hover = hover; update(); }
        setCursor(hover >= 0 ? Qt::PointingHandCursor : Qt::ArrowCursor);
        QWidget::mouseMoveEvent(ev);
        return;
    }
    if (!m_dragging
        && (ev->position().toPoint() - m_pressPos).manhattanLength() < kDragSlop) return;
    m_dragging = true;
    m_dragPos = ev->position();
    m_dropIndex = dropInsertIndex(ev->position());
    setCursor(Qt::ClosedHandCursor);
    update();
}

void VstRackWidget::mouseReleaseEvent(QMouseEvent* ev)
{
    if (ev->button() != Qt::LeftButton) { QWidget::mouseReleaseEvent(ev); return; }
    if (m_dragging && m_pressBox >= 0 && m_dropIndex >= 0) {
        const int from = m_boxes[m_pressBox].entryIndex;
        int to = m_dropIndex;
        if (to > from) --to;              // removal shifts the insert slot
        m_dragging = false;
        m_dropIndex = -1;
        m_pressBox = -1;
        setCursor(Qt::ArrowCursor);
        moveEntry(from, to);
        update();
        ev->accept();
        return;
    }
    m_dragging = false;
    m_dropIndex = -1;
    m_pressBox = -1;
    setCursor(Qt::ArrowCursor);
    update();
}

void VstRackWidget::mouseDoubleClickEvent(QMouseEvent* ev)
{
    if (ev->button() != Qt::LeftButton) return;
    const int idx = hitTest(ev->position());
    if (idx < 0 || m_boxes[idx].isEndpoint) return;
    m_pressBox = -1;
    m_dragging = false;
    openEditor(m_boxes[idx].entryIndex);
    ev->accept();
}

void VstRackWidget::contextMenuEvent(QContextMenuEvent* ev)
{
    const int idx = hitTest(ev->pos());
    if (!m_chain || idx < 0 || m_boxes[idx].isEndpoint) {
        QWidget::contextMenuEvent(ev);
        return;
    }
    const int entry = m_boxes[idx].entryIndex;
    const auto entries = m_chain->entries();
    if (entry < 0 || entry >= entries.size()) return;
    setSelectedIndex(entry);

    QMenu menu(this);
    auto* header = menu.addAction(entries[entry].name);
    header->setEnabled(false);
    menu.addSeparator();
    auto* bypassAct = menu.addAction(entries[entry].bypassed ? QStringLiteral("Enable")
                                                             : QStringLiteral("Bypass"));
    auto* editAct   = menu.addAction(QStringLiteral("Open editor"));
    editAct->setEnabled(entries[entry].status == vst::EntryStatus::Ready
                        || entries[entry].status == vst::EntryStatus::Bypassed);
    menu.addSeparator();
    auto* removeAct = menu.addAction(QStringLiteral("Remove"));

    QAction* chosen = menu.exec(ev->globalPos());
    if (!chosen) return;
    if (chosen == bypassAct) {
        m_chain->setEntryBypassed(entry, !entries[entry].bypassed);
    } else if (chosen == editAct) {
        openEditor(entry);
    } else if (chosen == removeAct) {
        m_chain->removeEntry(entry);
    }
    update();
}

void VstRackWidget::keyPressEvent(QKeyEvent* ev)
{
    if (m_chain && m_selected >= 0 && ev->key() == Qt::Key_Delete) {
        m_chain->removeEntry(m_selected);
        ev->accept();
        return;
    }
    QWidget::keyPressEvent(ev);
}

void VstRackWidget::leaveEvent(QEvent*)
{
    if (m_hover != -1) { m_hover = -1; update(); }
    setCursor(Qt::ArrowCursor);
}

void VstRackWidget::resizeEvent(QResizeEvent* ev)
{
    QWidget::resizeEvent(ev);
    rebuildLayout();
}

bool VstRackWidget::event(QEvent* ev)
{
    if (ev->type() == QEvent::ToolTip && m_chain) {
        auto* he = static_cast<QHelpEvent*>(ev);
        const int idx = hitTest(he->pos());
        if (idx >= 0 && !m_boxes[idx].isEndpoint) {
            const auto entries = m_chain->entries();
            const int entry = m_boxes[idx].entryIndex;
            if (entry >= 0 && entry < entries.size()) {
                const auto& e = entries[entry];
                QString tip = QStringLiteral("<b>%1</b><br>%2<br>%3, %4 samples")
                    .arg(e.name.toHtmlEscaped(), e.path.toHtmlEscaped(),
                         vst::entryStatusName(e.status))
                    .arg(e.latencySamples);
                if (!e.fault.isEmpty()) tip += QStringLiteral("<br>") + e.fault.toHtmlEscaped();
                QToolTip::showText(he->globalPos(), tip, this);
                return true;
            }
        }
        QToolTip::hideText();
    }
    return QWidget::event(ev);
}

} // namespace AetherSDR
