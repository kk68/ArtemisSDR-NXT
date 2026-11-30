#include "TestSettingsProfile.h"
#include "gui/HeatMapEditorDialog.h"
#include <QApplication>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QPushButton>
#include <QTableWidget>
#include <QPointer>
#include <iostream>

using namespace AetherSDR;

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("heat-map-editor"));
    if (!profile.isValid()) { return 2; }
    QApplication app(argc, argv);
    int failures = 0;
    const auto check = [&failures](bool ok, const char* description) {
        std::cout << (ok ? "[ OK ] " : "[FAIL] ") << description << '\n';
        if (!ok) { ++failures; }
    };
    HeatMapEditorDialog dialog;
    dialog.setAttribute(Qt::WA_DeleteOnClose, false);
    const QString original = QStringLiteral("-105:AA0000;-130:00DE46");
    dialog.setSettings(original, {}, QStringLiteral("dBm/Hz"));
    auto* mode = dialog.findChild<QComboBox*>("heatAnchorMode");
    auto* table = dialog.findChild<QTableWidget*>("heatStops");
    auto* capture = dialog.findChild<QPushButton*>("heatCaptureFloor");
    auto* apply = dialog.findChild<QPushButton*>("heatApply");
    QString appliedStops;
    QJsonObject appliedAnchor;
    int applyCount = 0;
    QObject::connect(&dialog, &HeatMapEditorDialog::settingsApplied, &dialog,
                    [&](const QString& stops, const QJsonObject& anchor) {
        appliedStops = stops; appliedAnchor = anchor; ++applyCount;
    });
    check(mode->currentData().toInt() == FftHeatMap::Anchor::Absolute,
          "opening an existing palette preserves Absolute mode");
    check(!capture->isEnabled(), "capture is disabled until RX provides a valid floor");
    dialog.setLiveFloor(-124.5);
    capture->click();
    auto* first = qobject_cast<QDoubleSpinBox*>(table->cellWidget(0, 0));
    check(first->value() == 19.5 && first->prefix() == "+",
          "capture expresses legacy -105 as Floor +19.5 dB");
    auto* last = qobject_cast<QDoubleSpinBox*>(table->cellWidget(1, 0));
    check(last->value() == -5.5, "negative floor offsets are retained");
    mode->setCurrentIndex(mode->findData(FftHeatMap::Anchor::Auto));
    check(applyCount == 0, "draft edits do not write radio or band state before Apply");
    apply->click();
    check(appliedStops == original && appliedAnchor.value("referenceFloor").toDouble() == -124.5,
          "Apply captures reference without changing original template levels");
    dialog.setLiveFloor(-150.0);
    capture->click();
    apply->click();
    check(FftHeatMap::parseStops(appliedStops)[0].dbm == -130.5f
              && appliedAnchor.value("referenceFloor").toDouble() == -150.0,
          "recapturing in Auto preserves the currently visible floor-relative colours");
    dialog.findChild<QPushButton*>("heatSaveFavourite")->click();
    // Simulate the other radio's settings being restored while the editor stays open.
    dialog.setSettings(QStringLiteral("-80:FFFFFF;-140:000000"),
        {{"mode", "manual"}, {"referenceFloor", -150.0}, {"manualFloor", -150.0}}, "dBm/Hz");
    dialog.setLiveFloor(-150.0);
    dialog.findChild<QPushButton*>("heatLoadFavourite")->click();
    apply->click();
    const auto migrated = FftHeatMap::effectiveStops(FftHeatMap::parseStops(appliedStops),
        FftHeatMap::Anchor::fromJson(appliedAnchor), -150.0);
    check(migrated[0].dbm == -130.5f && migrated[1].dbm == -155.5f,
          "favourite transfers floor offsets to the second radio, without absolute levels");
    check(migrated[0].color == QColor("#AA0000") && migrated[1].color == QColor("#00DE46"),
          "favourite preserves operator colours");
    mode->setCurrentIndex(mode->findData(FftHeatMap::Anchor::Manual));
    dialog.findChild<QDoubleSpinBox*>("heatManualFloor")->setValue(-145.0);
    apply->click();
    check(appliedAnchor.value("manualFloor").toDouble() == -145.0,
          "manual floor control applies the selected anchor");
    dialog.setLiveFloor(-1000.0);
    check(!capture->isEnabled(), "source reset prevents capture of stale RX floor");
    dialog.show();
    check(!dialog.isModal(), "editor allows tuning the radio while open");
    dialog.close();
    return failures == 0 ? 0 : 1;
}
