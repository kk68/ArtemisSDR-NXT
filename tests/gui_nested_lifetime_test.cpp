#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "gui/NetSchedulerDialog.h"
#include "gui/RxApplet.h"
#include "gui/VfoWidget.h"
#include "gui/HostNoiseReductionWidget.h"
#include <QComboBox>
#include <QSlider>
#include "gui/ScopedChildWidget.h"
#include "models/SliceModel.h"

#include <QAction>
#include <QApplication>
#include <QDialog>
#include <QGridLayout>
#include <QMenu>
#include <QMetaObject>
#include <QPointer>
#include <QPushButton>
#include <QSignalSpy>
#include <QSpinBox>
#include <QTableWidget>
#include <QTimer>
#include <QtTest>

#include <memory>

using namespace AetherSDR;

namespace {

QPushButton* buttonByAccessibleName(QWidget& parent, const QString& name)
{
    for (QPushButton* button : parent.findChildren<QPushButton*>()) {
        if (button->accessibleName() == name) {
            return button;
        }
    }
    return nullptr;
}

QPushButton* buttonByText(QWidget& parent, const QString& text)
{
    for (QPushButton* button : parent.findChildren<QPushButton*>()) {
        if (button->text() == text) {
            return button;
        }
    }
    return nullptr;
}

QPushButton* customFilterButton(QWidget& parent)
{
    for (QPushButton* button : parent.findChildren<QPushButton*>()) {
        if (button->contextMenuPolicy() == Qt::CustomContextMenu) {
            return button;
        }
    }
    return nullptr;
}

QMenu* activeMenu()
{
    return qobject_cast<QMenu*>(QApplication::activePopupWidget());
}

void openContextMenu(QPushButton* button)
{
    QMetaObject::invokeMethod(button, "customContextMenuRequested",
                              Qt::DirectConnection,
                              Q_ARG(QPoint, button->rect().center()));
}

} // namespace

// These are component-lifetime contracts: destruction is injected while the
// production widget owns a nested modal loop. They do not claim to reproduce
// a particular persistent-dialog shutdown path.
class GuiNestedLifetimeTest : public QObject
{
    Q_OBJECT

private slots:
    void hostNnrControlsRemainPerSlice()
    {
        SliceModel a(0), b(1);
        a.setMode("LSB"); b.setMode("USB");
        a.setNrLevel(70); b.setNrLevel(30);
        HostNoiseReductionWidget panel;
        panel.setSlices({&a, &b}, true);
        panel.show();
        auto* button = panel.findChild<QPushButton*>("dspMethodBtnNNR");
        auto* level = panel.findChild<QSlider*>("nnrLevel");
        QVERIFY(button && level);
        QCOMPARE(button->text(), QString("NNR"));
        QCOMPARE(level->value(), 70);
        button->click();
        QVERIFY(a.nrOn()); QVERIFY(!b.nrOn());
        panel.selectSlice(1);
        QCOMPARE(level->value(), 30);
        QVERIFY(!button->isChecked());
        level->setValue(82);
        QCOMPARE(b.nrLevel(), 82); QCOMPARE(a.nrLevel(), 70);
        b.setNr(true);
        QVERIFY(button->isChecked());
        panel.selectSlice(0);
        QCOMPARE(level->value(), 70);
        QVERIFY(button->isChecked());
        a.setMode("FM");
        QVERIFY(!button->isEnabled());
        a.setMode("LSB");
        QVERIFY(button->isEnabled());
        panel.setSlices({&a}, true);
        panel.selectSlice(0);
        QVERIFY(button->isChecked());
        const QString screenshot = qEnvironmentVariable("AETHER_NNR_SCREENSHOT");
        if (!screenshot.isEmpty()) {
            panel.resize(260, panel.sizeHint().height());
            QApplication::processEvents();
            QVERIFY(panel.grab().save(screenshot));
        }
        panel.setSlices({}, false);
        QVERIFY(panel.isHidden());
        QVERIFY(!button->isEnabled());
    }

    void hostNnrMovesOutOfVfoButNbRemains()
    {
        SliceModel slice(0);
        slice.setMode("LSB");
        VfoWidget vfo;
        vfo.setSlice(&slice);
        vfo.setHasRadioSideDsp(false);
        vfo.setHasHostNoiseReduction(true);
        vfo.setHasHostNoiseBlanker(true);
        auto* nr = vfo.findChild<QPushButton*>("dspNRBtn");
        auto* nb = vfo.findChild<QPushButton*>("dspNBBtn");
        QVERIFY(nr && nb);
        QVERIFY(nr->isHidden());
        QVERIFY(!nb->isHidden());
        slice.setNr(true);
        QVERIFY(nr->isHidden());
        vfo.setHasHostNoiseReduction(false);
        vfo.setHasRadioSideDsp(true);
        QVERIFY(!nr->isHidden()); // Firmware NR retains its control.
    }

    void hostNnrRowInVfoDspTab()
    {
        SliceModel slice(0);
        slice.setMode("LSB");
        VfoWidget vfo;
        vfo.setSlice(&slice);
        vfo.setHasRadioSideDsp(false);
        auto* nnr = vfo.findChild<QPushButton*>("dspNNRBtn");
        auto* level = vfo.findChild<QSlider*>("dspNnrLevel");
        auto* adsp = vfo.findChild<QPushButton*>("aetherDspBtn");
        QVERIFY(nnr && level && adsp);
        QWidget* row = nnr->parentWidget();
        QVERIFY(row->isHidden()); // No host NNR on this radio.

        vfo.setHasHostNoiseReduction(true);
        QVERIFY(!row->isHidden());
        QVERIFY(!nnr->isChecked());
        QVERIFY(!level->isEnabled()); // Level only while engaged.

        // The row sits on its own grid row directly above the ADSP launcher.
        QGridLayout* grid = nullptr;
        for (auto* g : vfo.findChildren<QGridLayout*>()) {
            if (g->indexOf(adsp) >= 0 && g->indexOf(row) >= 0) { grid = g; break; }
        }
        QVERIFY(grid);
        int rowR = 0, rowC = 0, rowRs = 0, rowCs = 0, adspR = 0, adspC = 0, rs = 0, cs = 0;
        grid->getItemPosition(grid->indexOf(row), &rowR, &rowC, &rowRs, &rowCs);
        grid->getItemPosition(grid->indexOf(adsp), &adspR, &adspC, &rs, &cs);
        QCOMPARE(rowC, 0);
        QCOMPARE(rowCs, 4);
        QCOMPARE(adspR, rowR + 1);

        nnr->click();
        QVERIFY(slice.nrOn());
        QVERIFY(level->isEnabled());
        level->setValue(73);
        QCOMPARE(slice.nrLevel(), 73);

        // Changes made elsewhere (ADSP, MIDI, profile) follow into the row.
        slice.setNrLevel(20);
        QCOMPARE(level->value(), 20);
        slice.setNr(false);
        QVERIFY(!nnr->isChecked());
        QVERIFY(!level->isEnabled());

        slice.setMode("FM");
        QVERIFY(row->isHidden());
        QCOMPARE(grid->indexOf(row), -1);
        slice.setMode("USB");
        QVERIFY(!row->isHidden());
    }

    void txAntennaMenuReturnsAfterAppletDeletion()
    {
        SliceModel slice(0);
        slice.setTxAntenna(QStringLiteral("ANT1"));
        auto rx = std::make_unique<RxApplet>();
        rx->setSlice(&slice);
        QPushButton* button = buttonByAccessibleName(*rx, QStringLiteral("TX antenna"));
        QVERIFY(button);

        QPointer<RxApplet> observer(rx.get());
        QTimer::singleShot(0, qApp, [&rx] { rx.reset(); });
        QMetaObject::invokeMethod(button, "click", Qt::DirectConnection);

        QVERIFY(observer.isNull());
        QCOMPARE(slice.txAntenna(), QStringLiteral("ANT1"));
    }

    void customFilterDialogAppliesOnlyToOriginalSlice_data()
    {
        QTest::addColumn<bool>("rebind");
        QTest::newRow("live-owner-accepts") << false;
        QTest::newRow("rebound-owner-rejects") << true;
    }

    void customFilterDialogAppliesOnlyToOriginalSlice()
    {
        QFETCH(bool, rebind);
        SliceModel original(0);
        SliceModel replacement(1);
        auto rx = std::make_unique<RxApplet>();
        rx->setSlice(&original);
        QPushButton* button = customFilterButton(*rx);
        QVERIFY(button);

        QSignalSpy originalWrites(&original, &SliceModel::filterCommandIssued);
        QSignalSpy replacementWrites(&replacement, &SliceModel::filterCommandIssued);
        bool openedDialog = false;
        QTimer::singleShot(0, qApp, [&] {
            QMenu* menu = activeMenu();
            QVERIFY(menu);
            if (!menu) {
                return;
            }
            QAction* action = nullptr;
            for (QAction* candidate : menu->actions()) {
                if (candidate->text() == QStringLiteral("Set Custom Edges...")) {
                    action = candidate;
                    break;
                }
            }
            QVERIFY(action);
            if (!action) {
                return;
            }
            menu->close();
            openedDialog = true;
            QMetaObject::invokeMethod(qApp, [&] {
                auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
                QVERIFY(dialog);
                if (!dialog) {
                    return;
                }
                const auto spinBoxes = dialog->findChildren<QSpinBox*>();
                QCOMPARE(spinBoxes.size(), 2);
                if (spinBoxes.size() != 2) {
                    return;
                }
                spinBoxes.at(0)->setValue(100);
                spinBoxes.at(1)->setValue(2400);
                if (rebind) {
                    rx->setSlice(&replacement);
                }
                dialog->accept();
            }, Qt::QueuedConnection);
            action->trigger();
        });
        openContextMenu(button);

        QVERIFY(openedDialog);
        if (rebind) {
            QVERIFY(originalWrites.isEmpty());
            QVERIFY(replacementWrites.isEmpty());
            return;
        }
        QCOMPARE(originalWrites.size(), 1);
        QCOMPARE(replacementWrites.size(), 0);
        QCOMPARE(originalWrites.at(0).at(0).toInt(), 100);
        QCOMPARE(originalWrites.at(0).at(1).toInt(), 2400);
        QCOMPARE(original.filterLow(), 100);
        QCOMPARE(original.filterHigh(), 2400);
    }

    void customFilterDialogReturnsAfterAppletDeletion()
    {
        SliceModel slice(0);
        auto rx = std::make_unique<RxApplet>();
        rx->setSlice(&slice);
        QPushButton* button = customFilterButton(*rx);
        QVERIFY(button);

        QPointer<RxApplet> observer(rx.get());
        QTimer::singleShot(0, qApp, [&] {
            QMenu* menu = activeMenu();
            QVERIFY(menu);
            if (!menu) {
                return;
            }
            QAction* action = nullptr;
            for (QAction* candidate : menu->actions()) {
                if (candidate->text() == QStringLiteral("Set Custom Edges...")) {
                    action = candidate;
                    break;
                }
            }
            QVERIFY(action);
            if (!action) {
                return;
            }
            menu->close();
            QMetaObject::invokeMethod(qApp, [&rx] { rx.reset(); }, Qt::QueuedConnection);
            action->trigger();
        });
        openContextMenu(button);

        QVERIFY(observer.isNull());
    }

    void netSchedulerEditorReturnsAfterOwnerDeletion_data()
    {
        QTest::addColumn<bool>("edit");
        QTest::newRow("add-net") << false;
        QTest::newRow("doubleclick-edit-net") << true;
    }

    void netSchedulerEditorReturnsAfterOwnerDeletion()
    {
        QFETCH(bool, edit);

        QList<NetEntry> entries;
        if (edit) {
            NetEntry entry;
            entry.id = QStringLiteral("test-net");
            entry.name = QStringLiteral("Test net");
            entries.append(entry);
        }

        ScopedChildWidget<NetSchedulerDialog> ownerHolder(entries, [] {
            return MemoryEntry{};
        });
        NetSchedulerDialog* owner = ownerHolder.get();
        QVERIFY(owner);
        owner->setAttribute(Qt::WA_DeleteOnClose);
        owner->show();
        QTest::qWait(20);

        QPointer<NetSchedulerDialog> ownerObserver(owner);
        QPointer<QDialog> editorObserver;
        bool openedEditor = false;
        QTimer closer;
        closer.setInterval(10);
        QObject::connect(&closer, &QTimer::timeout, qApp, [&] {
            auto* editor = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!editor || editor->windowTitle() != (edit ? QStringLiteral("Edit Net")
                                                           : QStringLiteral("Add Net"))) {
                return;
            }
            openedEditor = true;
            editorObserver = editor;
            if (ownerObserver) {
                ownerObserver->close();
            }
            closer.stop();
        });
        closer.start();

        if (edit) {
            QTableWidget* table = owner->findChild<QTableWidget*>();
            QVERIFY(table);
            const QPoint cellCenter = table->visualRect(table->model()->index(0, 1)).center();
            QTest::mouseClick(table->viewport(), Qt::LeftButton, Qt::NoModifier, cellCenter);
            QTest::mouseDClick(table->viewport(), Qt::LeftButton, Qt::NoModifier, cellCenter);
            QTRY_VERIFY(openedEditor);
        } else {
            QPushButton* add = buttonByText(*owner, QStringLiteral("Add…"));
            QVERIFY(add);
            QMetaObject::invokeMethod(add, "click", Qt::DirectConnection);
        }
        closer.stop();

        QVERIFY(openedEditor);
        QTRY_VERIFY(ownerObserver.isNull());
        QVERIFY(editorObserver.isNull());
    }


};

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("gui-nested-lifetime"));
    if (!profile.isValid()) {
        return 1;
    }
    QApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    AppSettings::instance().load();
    QTimer watchdog;
    QObject::connect(&watchdog, &QTimer::timeout, &app, [] {
        qFatal("Nested lifetime test failed to leave its modal loop");
    });
    watchdog.start(15000);
    GuiNestedLifetimeTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "gui_nested_lifetime_test.moc"
