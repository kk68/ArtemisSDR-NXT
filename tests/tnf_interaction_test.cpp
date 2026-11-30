#include "TestSettingsProfile.h"
#include "gui/SpectrumWidget.h"
#include "models/TnfModel.h"

#include <QApplication>
#include <QDir>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QSignalSpy>
#include <QTimer>
#include <QtTest>

#include <algorithm>
#include <cmath>

using namespace AetherSDR;

namespace {
void pointerEvent(SpectrumWidget& widget, QEvent::Type type, QPoint pos,
                  Qt::MouseButton button = Qt::NoButton,
                  Qt::MouseButtons buttons = Qt::NoButton)
{
    QMouseEvent event(type, pos, widget.mapToGlobal(pos), button, buttons,
                      Qt::NoModifier);
    QApplication::sendEvent(&widget, &event);
}

int xAt(const SpectrumWidget& widget, double mhz)
{
    return qRound((mhz - widget.centerMhz() + widget.bandwidthMhz() / 2.0)
                  / widget.bandwidthMhz() * widget.contentWidth());
}

void prepare(SpectrumWidget& widget, TnfModel& model)
{
    widget.resize(1036, 600);
    widget.setFrequencyRangeImmediate(7.280, 0.010);
    widget.setNotchCapabilities(1024, true, 10, 6000);
    QObject::connect(&model, &TnfModel::tnfChanged, &widget, [&] {
        QVector<SpectrumWidget::TnfMarker> markers;
        for (const TnfEntry& t : model.tnfs()) {
            markers.append({t.id, t.freqMhz, t.widthHz, t.depthDb, t.permanent});
        }
        widget.setTnfMarkers(markers);
    });
    QObject::connect(&widget, &SpectrumWidget::tnfWidthRequested,
                     &model, &TnfModel::setTnfWidth);
    QObject::connect(&widget, &SpectrumWidget::tnfMoveRequested,
                     &model, &TnfModel::setTnfFreq);
    QObject::connect(&widget, &SpectrumWidget::tnfResizeRequested,
                     &model, &TnfModel::setTnfGeometry);
    model.applyTnfStatus(1, {{"freq", "7.280000"}, {"width", "100"}});
    widget.show();
}

bool chooseWidth(SpectrumWidget& widget, QPoint pos, int width)
{
    bool found = false;
    QTimer::singleShot(0, &widget, [&] {
        auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        if (!menu) {
            return;
        }
        for (QAction* action : menu->actions()) {
            if (action->text() != "Width" || !action->menu()) {
                continue;
            }
            for (QAction* preset : action->menu()->actions()) {
                if (preset->text() == QString("%1 Hz").arg(width)) {
                    preset->trigger();
                    found = true;
                    break;
                }
            }
        }
        menu->close();
    });
    pointerEvent(widget, QEvent::MouseButtonPress, pos,
                 Qt::RightButton, Qt::RightButton);
    return found;
}

QString hoverText(SpectrumWidget& widget)
{
    for (QLabel* label : widget.findChildren<QLabel*>()) {
        if (label->text().contains("RF Tracking Notch")) {
            return label->text();
        }
    }
    return {};
}
} // namespace

// Only a widget and a model: no RadioModel, discovery or transport is created.
class TnfInteractionTest : public QObject
{
    Q_OBJECT
private slots:
    void backendReplyWins()
    {
        TnfModel model;
        model.applyTnfStatus(1, {{"freq", "7.280000"}, {"width", "500"}});
        connect(&model, &TnfModel::notchChangeRequested, &model,
                [&](int id, const NotchDelta& request) {
            NotchDelta applied = request;
            applied.widthHz = std::clamp(*request.widthHz, 200.0, 6000.0);
            model.applyNotchDelta(id, applied);
        });
        model.setTnfWidth(1, 100);
        QCOMPARE(model.tnf(1)->widthHz, 200);
        model.setTnfWidth(1, 500);
        QCOMPARE(model.tnf(1)->widthHz, 500);
        model.setTnfWidth(1, 10000);
        QCOMPARE(model.tnf(1)->widthHz, 6000);
    }

    void menuChangesWidthAndReadout()
    {
        SpectrumWidget widget;
        TnfModel model;
        prepare(widget, model);
        const QPoint pos(xAt(widget, 7.280), 110);
        pointerEvent(widget, QEvent::MouseMove, pos);
        QVERIFY(hoverText(widget).contains("100 Hz Wide"));
        for (int width : {500, 100, 500}) {
            QVERIFY(chooseWidth(widget, pos, width));
            QCOMPARE(model.tnf(1)->widthHz, width);
            // A popup owns the pointer while open; re-enter the notch after
            // closing it, as the operator must to see the hover card again.
            pointerEvent(widget, QEvent::MouseMove, pos);
            QVERIFY(hoverText(widget).contains(QString("%1 Hz Wide").arg(width)));
        }
    }

    void stationaryHoverReflectsWidthChange()
    {
        SpectrumWidget widget;
        TnfModel model;
        prepare(widget, model);
        pointerEvent(widget, QEvent::MouseMove, {xAt(widget, 7.280), 110});
        QVERIFY(hoverText(widget).contains("100 Hz Wide"));
        model.setTnfWidth(1, 500);
        QVERIFY(hoverText(widget).contains("500 Hz Wide"));
    }

    void overlappingMenuKeepsHoveredNotch()
    {
        SpectrumWidget widget;
        TnfModel model;
        prepare(widget, model);
        model.setTnfWidth(1, 500);
        model.applyTnfStatus(2, {{"freq", "7.280200"}, {"width", "100"}});
        pointerEvent(widget, QEvent::MouseMove, {xAt(widget, 7.280), 110});
        const QPoint overlap(xAt(widget, 7.280200), 110);
        pointerEvent(widget, QEvent::MouseMove, overlap);
        QVERIFY(hoverText(widget).contains("500 Hz Wide"));
        QVERIFY(chooseWidth(widget, overlap, 200));
        QCOMPARE(model.tnf(1)->widthHz, 200);
        QCOMPARE(model.tnf(2)->widthHz, 100);
    }

    void zoomedOutWidthsRenderDifferently()
    {
        SpectrumWidget widget;
        TnfModel model;
        prepare(widget, model);
        widget.setFrequencyRangeImmediate(7.280, 0.3125);
        const int center = xAt(widget, 7.280);
        const QRect sample(center - 10, 80, 21, 80);
        const QImage narrow = widget.grab(sample).toImage();
        model.setTnfWidth(1, 500);
        const QImage wide = widget.grab(sample).toImage();
        QVERIFY2(narrow != wide, "100 Hz and 500 Hz must not share a four-pixel minimum");
        const QString artifactDir = qEnvironmentVariable("AETHER_TNF_TEST_ARTIFACTS");
        if (!artifactDir.isEmpty()) {
            QVERIFY(QDir().mkpath(artifactDir));
            for (int width : {100, 500, 1500}) {
                model.setTnfWidth(1, width);
                pointerEvent(widget, QEvent::MouseMove, {center, 110});
                QVERIFY(widget.grab().save(artifactDir + QString("/tnf-%1.png").arg(width)));
            }
        }
    }

    void edgeResize_data()
    {
        QTest::addColumn<bool>("left");
        QTest::addColumn<int>("width");
        QTest::newRow("left-expand") << true << 1500;
        QTest::newRow("right-expand") << false << 1500;
        QTest::newRow("left-shrink") << true << 200;
        QTest::newRow("right-shrink") << false << 200;
    }

    void edgeResize()
    {
        QFETCH(bool, left);
        QFETCH(int, width);
        SpectrumWidget widget;
        TnfModel model;
        prepare(widget, model);
        model.setTnfWidth(1, 500);
        const double fixedEdge = 7.280 + (left ? 250.0 : -250.0) / 1e6;
        const double movingEdge = 7.280 + (left ? -250.0 : 250.0) / 1e6;
        const double targetEdge = fixedEdge + (left ? -width : width) / 1e6;
        const QPoint start(xAt(widget, movingEdge), 110);
        // Vertical jitter must not resize an edge drag a second way.
        const QPoint end(xAt(widget, targetEdge), 132);
        QSignalSpy tune(&widget, &SpectrumWidget::frequencyClicked);
        QSignalSpy changes(&model, &TnfModel::notchChangeRequested);
        pointerEvent(widget, QEvent::MouseMove, start);
        QCOMPARE(widget.cursor().shape(), Qt::SizeHorCursor);
        pointerEvent(widget, QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
        pointerEvent(widget, QEvent::MouseMove, end, Qt::NoButton, Qt::LeftButton);
        pointerEvent(widget, QEvent::MouseButtonRelease, end, Qt::LeftButton);
        QCOMPARE(model.tnf(1)->widthHz, width);
        const double actualFixedEdge = model.tnf(1)->freqMhz
            + (left ? width : -width) / 2e6;
        QVERIFY(std::abs(actualFixedEdge - fixedEdge) < 1e-9);
        QCOMPARE(changes.size(), 1); // one centre+width transaction per move
        QCOMPARE(tune.size(), 0);
    }

    void narrowEdgeGrabAndLimits()
    {
        SpectrumWidget widget;
        TnfModel model;
        prepare(widget, model);
        widget.setNotchCapabilities(1024, false, 200, 6000);
        widget.setFrequencyRangeImmediate(7.280, 0.3125);
        model.setTnfWidth(1, 200);
        const QPoint start(xAt(widget, 7.280) + 3, 110);
        pointerEvent(widget, QEvent::MouseMove, start);
        QCOMPARE(widget.cursor().shape(), Qt::SizeHorCursor);
        pointerEvent(widget, QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
        // No jump on press, even though the hit area exceeds the drawn width.
        pointerEvent(widget, QEvent::MouseMove, start, Qt::NoButton, Qt::LeftButton);
        QCOMPARE(model.tnf(1)->widthHz, 200);
        pointerEvent(widget, QEvent::MouseMove, start + QPoint(100, 0), Qt::NoButton, Qt::LeftButton);
        QCOMPARE(model.tnf(1)->widthHz, 6000);
        pointerEvent(widget, QEvent::MouseMove, start - QPoint(100, 0), Qt::NoButton, Qt::LeftButton);
        QCOMPARE(model.tnf(1)->widthHz, 200);
        pointerEvent(widget, QEvent::MouseButtonRelease, start, Qt::LeftButton);
    }

    void largerPresets()
    {
        SpectrumWidget widget;
        TnfModel model;
        prepare(widget, model);
        widget.setNotchCapabilities(1024, false, 200, 6000);
        const QPoint pos(xAt(widget, 7.280), 110);
        for (int width : {1000, 1500, 500}) {
            QVERIFY(chooseWidth(widget, pos, width));
            QCOMPARE(model.tnf(1)->widthHz, width);
        }
        QVERIFY(!chooseWidth(widget, pos, 100));
    }

    void bodyDragKeepsGrabOffset()
    {
        SpectrumWidget widget;
        TnfModel model;
        prepare(widget, model);
        model.setTnfWidth(1, 1000);
        const QPoint start(xAt(widget, 7.280) + 10, 110);
        pointerEvent(widget, QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
        pointerEvent(widget, QEvent::MouseMove, start, Qt::NoButton, Qt::LeftButton);
        QCOMPARE(model.tnf(1)->freqMhz, 7.280);
        const QPoint end = start + QPoint(20, -48);
        pointerEvent(widget, QEvent::MouseMove, end, Qt::NoButton, Qt::LeftButton);
        QCOMPARE(model.tnf(1)->widthHz, 2000);
        QVERIFY(std::abs(model.tnf(1)->freqMhz - 7.280200) < 1e-9);
        pointerEvent(widget, QEvent::MouseButtonRelease, end, Qt::LeftButton);
    }

    void delayedReplyStillWins()
    {
        TnfModel model;
        model.applyTnfStatus(1, {{"freq", "7.280000"}, {"width", "100"}});
        model.setTnfWidth(1, 500);
        QCOMPARE(model.tnf(1)->widthHz, 500);
        model.applyTnfStatus(1, {{"width", "450"}});
        QCOMPARE(model.tnf(1)->widthHz, 450);
        connect(&model, &TnfModel::notchChangeRequested, &model,
                [&](int id, const NotchDelta&) {
            NotchDelta applied;
            applied.centerHz = 7'281'000.0;
            applied.widthHz = 200;
            model.applyNotchDelta(id, applied);
        });
        model.setTnfGeometry(1, 7.2805, 100);
        QCOMPARE(model.tnf(1)->widthHz, 200);
        QCOMPARE(model.tnf(1)->freqMhz, 7.281);
    }
};

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("tnf-interaction-test"));
    if (!profile.isValid()) {
        return 1;
    }
    QApplication app(argc, argv);
    TnfInteractionTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tnf_interaction_test.moc"
