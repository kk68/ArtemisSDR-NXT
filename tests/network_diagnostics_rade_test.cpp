// Network Diagnostics "FreeDV / RADE" page: hidden until RADE has run, then
// shows the modem statistics RadioModel carries and the heard-station list.

#include "gui/NetworkDiagnosticsDialog.h"
#include "models/RadioModel.h"

#include <QApplication>
#include <QDateTime>
#include <QLabel>
#include <QTableWidget>
#include <QTest>
#include <QTreeWidget>

#include <cstdio>

using namespace AetherSDR;

namespace {
int failures = 0;
void check(bool condition, const char* message)
{
    std::printf("%s %s\n", condition ? "[ OK ]" : "[FAIL]", message);
    if (!condition)
        ++failures;
}

QTreeWidgetItem* radeItem(QWidget& dialog)
{
    auto* tree = dialog.findChild<QTreeWidget*>(QStringLiteral("networkDiagnosticsNavigation"));
    if (!tree)
        return nullptr;
    const auto items = tree->findItems(QStringLiteral("FreeDV / RADE"),
                                       Qt::MatchExactly | Qt::MatchRecursive);
    return items.isEmpty() ? nullptr : items.first();
}

QString value(QWidget& dialog, const QString& accessibleName)
{
    for (QLabel* label : dialog.findChildren<QLabel*>()) {
        if (label->accessibleName() == accessibleName)
            return label->text();
    }
    return QStringLiteral("<missing>");
}
} // namespace

int main(int argc, char** argv)
{
    QApplication app(argc, argv);

    RadioModel radio;
    NetworkDiagnosticsHistory history(&radio, nullptr);
    NetworkDiagnosticsDialog dialog(&radio, nullptr, &history);
    QTest::qWait(1200);

    QTreeWidgetItem* item = radeItem(dialog);
    check(item != nullptr, "the FreeDV / RADE page is in the navigation");
    check(item && item->isHidden(), "the page stays hidden until RADE has run");

    RadeStatsSnapshot s;
    s.active = true;
    s.timestampMs = QDateTime::currentMSecsSinceEpoch();
    s.synced = true;
    s.snrDb = 6.4f;
    s.freqOffsetHz = -12.5f;
    s.syncedForSeconds = 14.0;
    s.clockOffsetValid = true;
    s.clockOffsetPpm = 23.4;
    s.clockSpanSeconds = 12.0;
    s.overValid = true;
    s.overActive = true;
    s.overSeconds = 14.0;
    s.overSnrMin = 3;
    s.overSnrMax = 8;
    s.overSnrMean = 5.5;
    s.sessionSeconds = 60.0;
    s.syncedSeconds = 30.0;
    s.acquisitions = 2;
    s.syncLosses = 1;
    s.syncLossesUw = 1;
    s.uwBits = 300;
    s.uwErrors = 15;
    s.uwBitsWindow = 24;
    s.uwErrorsWindow = 3;
    s.overUwBits = 120;
    s.overUwErrors = 6;
    s.endOfOvers = 0;
    s.decodeMeanMs = 9.0;
    s.decodeMaxMs = 14.0;
    s.rxInputValid = true;
    s.rxPeakDbfs = -6.0;
    s.reporterState = 2;
    s.heard.push_back({QStringLiteral("K0KOZ"), s.timestampMs, 4.0f, 2.5f, 6.0f, 3.0f});
    radio.setRadeStats(s);
    QTest::qWait(1200);

    check(item && !item->isHidden(), "the page appears once RADE statistics arrive");
    check(value(dialog, QStringLiteral("Modem")) == QStringLiteral("Synced, 14 s"), "modem state with over length");
    check(value(dialog, QStringLiteral("SNR (3 kHz)")) == QStringLiteral("6.4 dB"), "current SNR to 0.1 dB");
    check(value(dialog, QStringLiteral("Frequency offset")) == QStringLiteral("-12.5 Hz"), "frequency offset");
    check(value(dialog, QStringLiteral("Clock offset")).startsWith(QStringLiteral("+23.4 ppm")), "clock offset in ppm");
    check(value(dialog, QStringLiteral("This over")).contains(QStringLiteral("SNR 3.0 / 5.5 / 8.0 dB")),
          "over SNR min / avg / max");
    check(value(dialog, QStringLiteral("Sync")).startsWith(QStringLiteral("50% of 1 m 00 s in sync, 2 syncs")),
          "share of time in sync");
    check(value(dialog, QStringLiteral("Sync")).contains(QStringLiteral("1 dropped on errors, 0 faded")),
          "sync losses by cause");
    check(value(dialog, QStringLiteral("Bit errors (unique word)"))
              == QStringLiteral("3 of 24 bits (12.5%)\nover 5.0%, session 5.0% of 300 bits"),
          "unique-word bit errors: now, over, session");
    check(value(dialog, QStringLiteral("FreeDV Reporter")) == QStringLiteral("Connected, reporting"),
          "reporter state");
    check(value(dialog, QStringLiteral("Transmit")).startsWith(QStringLiteral("not yet")),
          "no transmission yet");
    auto* heard = dialog.findChild<QTableWidget*>(QStringLiteral("RadeHeardStationsTable"));
    check(heard && heard->rowCount() == 1 && heard->item(0, 1)
              && heard->item(0, 1)->text() == QStringLiteral("K0KOZ"),
          "heard callsign listed");
    check(heard && heard->item(0, 2) && heard->item(0, 2)->text() == QStringLiteral("4.0 dB")
              && heard->item(0, 2)->toolTip().contains(QStringLiteral("lowest 2.5 dB, highest 6.0 dB")),
          "heard SNR is the over average, with its range in the tooltip");

    radio.clearRadeStats();
    QTest::qWait(1200);
    check(value(dialog, QStringLiteral("Modem")) == QStringLiteral("Off (RADE not running)"),
          "switching RADE off says so");
    check(item && !item->isHidden(), "the page stays reachable for the history after RADE stops");
    check(heard && heard->rowCount() == 0, "heard list cleared with RADE off");

    std::printf("%s\n", failures == 0 ? "ALL PASSED" : "FAILURES");
    return failures == 0 ? 0 : 1;
}
