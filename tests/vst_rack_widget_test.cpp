// Offscreen test for the VST rack widgets (src/gui/VstRackWidget,
// src/gui/ClientVstApplet).  A VstChain with an injected FakeRuntime (the
// same idea as tests/vst_chain_test.cpp) drives the widgets; no plug-in
// or bridge is needed.  Exit code 0 on all pass, 1 on any failure.

#include "core/vst/VstChain.h"
#include "core/vst/VstTypes.h"
#include "gui/ClientVstApplet.h"
#include "gui/VstRackWidget.h"

#include <QApplication>
#include <QByteArray>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QMouseEvent>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <thread>

using namespace AetherSDR;
using namespace AetherSDR::vst;

namespace {

int g_failed = 0;

void report(const char* name, bool ok, const std::string& detail = {})
{
    std::printf("%s %-58s %s\n", ok ? "[ OK ]" : "[FAIL]", name, detail.c_str());
    if (!ok) ++g_failed;
}

// ---------------------------------------------------------------------
// FakeRuntime — a 1x gain stage with a fixed latency; "missing*" paths
// fail to load so the Fault state can be exercised.
// ---------------------------------------------------------------------

struct FakeStats {
    std::atomic<int> created{0};
    std::atomic<int> destroyed{0};
};

class FakeRuntime final : public IVstRuntime {
public:
    FakeRuntime(int latency, FakeStats* stats) : m_latency(latency), m_stats(stats)
    {
        ++m_stats->created;
    }
    ~FakeRuntime() override { ++m_stats->destroyed; }

    bool process(const float* in, float* out, int frames) noexcept override
    {
        for (int i = 0; i < frames * 2; ++i) out[i] = in[i];
        return true;
    }
    int  latencySamples() const noexcept override { return m_latency; }
    bool openEditor(const QString&, void*) override { m_open = true; return true; }
    void closeEditor() override { m_open = false; }
    bool isEditorOpen() const override { return m_open; }
    bool saveState(const QString&) override { return true; }
    bool loadState(const QString&) override { return false; }
    void setProcessGraceMs(int) override {}

private:
    int        m_latency;
    FakeStats* m_stats;
    bool       m_open{false};
};

RuntimeFactory makeFactory(FakeStats* stats)
{
    return [stats](const PluginInfo& info, int, int, QString* error) -> std::unique_ptr<IVstRuntime> {
        const QString stem = QFileInfo(info.path).completeBaseName();
        if (stem.startsWith(QStringLiteral("missing"))) {
            *error = QStringLiteral("VST plug-in path not found: %1").arg(info.path);
            return nullptr;
        }
        int latency = 0;
        if (stem.startsWith(QStringLiteral("lat"))) latency = stem.mid(3).toInt();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        return std::make_unique<FakeRuntime>(latency, stats);
    };
}

PluginInfo plugin(const QString& path, Format format)
{
    PluginInfo info;
    info.path   = path;
    info.format = format;
    info.name   = QFileInfo(path).completeBaseName();
    return info;
}

// A minimal PE image: MZ stub, e_lfanew -> "PE\0\0" + IMAGE_FILE_MACHINE
// word.  Enough for VstPluginScanner::probeBitness() to read 0x014c as
// x86, which is what the VST2·32 badge keys on.
bool writePeStub(const QString& path, quint16 machine)
{
    QByteArray img(0x100, '\0');
    img[0] = 'M'; img[1] = 'Z';
    const quint32 peOffset = 0x80;
    img[0x3C] = static_cast<char>(peOffset & 0xff);
    img[0x3D] = static_cast<char>((peOffset >> 8) & 0xff);
    img[peOffset]     = 'P';
    img[peOffset + 1] = 'E';
    img[peOffset + 4] = static_cast<char>(machine & 0xff);
    img[peOffset + 5] = static_cast<char>((machine >> 8) & 0xff);
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return false;
    return f.write(img) == img.size();
}

bool waitFor(const std::function<bool()>& pred, int ms = 3000)
{
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) {
        if (pred()) return true;
        QTest::qWait(10);
    }
    return pred();
}

void sendMouse(QWidget* w, QEvent::Type type, const QPointF& pos,
               Qt::MouseButton button, Qt::MouseButtons buttons)
{
    QMouseEvent ev(type, pos, w->mapToGlobal(pos.toPoint()), button, buttons,
                   Qt::NoModifier);
    QApplication::sendEvent(w, &ev);
}

} // namespace

int main(int argc, char** argv)
{
    QApplication app(argc, argv);

    QTemporaryDir tmp;
    if (!tmp.isValid()) {
        std::printf("[FAIL] temporary dir\n");
        return 1;
    }
    const QString alphaPath = tmp.filePath(QStringLiteral("lat480alpha.vst3"));
    const QString betaPath  = tmp.filePath(QStringLiteral("beta.dll"));
    report("write x86 PE stub for the VST2 entry", writePeStub(betaPath, 0x014c));
    {
        QFile alpha(alphaPath);   // exists, but carries no PE header
        report("write header-less VST3 stub", alpha.open(QIODevice::WriteOnly));
    }

    FakeStats stats;
    VstChain chain(QStringLiteral("rx"), makeFactory(&stats));
    chain.prepare(48000.0);

    // ── Rack: two boxes, badges, LEDs ───────────────────────────────
    VstRackWidget rack;
    rack.resize(640, 80);
    rack.show();
    rack.setChain(&chain);
    report("empty rack has no module boxes", rack.boxCount() == 0);

    chain.addEntry(plugin(alphaPath, Format::Vst3));
    chain.addEntry(plugin(betaPath,  Format::Vst2));
    report("rack lays out two module boxes", rack.boxCount() == 2,
           std::to_string(rack.boxCount()));

    report("VST3 entry badge", rack.badgeTextFor(0) == QStringLiteral("VST3"),
           rack.badgeTextFor(0).toStdString());
    report("32-bit VST2 entry badge reads VST2·32",
           rack.badgeTextFor(1) == QString::fromUtf8("VST2\xc2\xb7" "32"),
           rack.badgeTextFor(1).toStdString());

    const bool loading = rack.ledStateFor(0) == QStringLiteral("Loading")
                      || rack.ledStateFor(0) == QStringLiteral("Ready");
    report("LED reports Loading or Ready right after add", loading,
           rack.ledStateFor(0).toStdString());
    const bool ready = waitFor([&]() {
        return rack.ledStateFor(0) == QStringLiteral("Ready")
            && rack.ledStateFor(1) == QStringLiteral("Ready");
    });
    report("LED turns Ready once the fake load lands", ready,
           rack.ledStateFor(0).toStdString() + " / " + rack.ledStateFor(1).toStdString());

    chain.setEntryBypassed(0, true);
    report("LED follows Bypassed", rack.ledStateFor(0) == QStringLiteral("Bypassed"),
           rack.ledStateFor(0).toStdString());
    chain.setEntryBypassed(0, false);

    // Paint once for real so the paint path is exercised offscreen.
    {
        QImage img(rack.size(), QImage::Format_ARGB32);
        img.fill(Qt::transparent);
        rack.render(&img);
        report("rack paints without crashing", !img.isNull());
    }

    // ── Selection ───────────────────────────────────────────────────
    {
        QSignalSpy spy(&rack, &VstRackWidget::selectionChanged);
        rack.setSelectedIndex(1);
        report("selectionChanged fires with the new index",
               spy.count() == 1 && spy.at(0).at(0).toInt() == 1 && rack.selectedIndex() == 1);
        rack.setSelectedIndex(7);
        report("out-of-range selection clears", rack.selectedIndex() == -1);
    }

    // ── Drag to reorder ─────────────────────────────────────────────
    {
        const QRectF a = rack.boxRect(0);
        const QRectF b = rack.boxRect(1);
        report("box rects are laid out left to right",
               !a.isEmpty() && !b.isEmpty() && a.right() < b.left());
        const QPointF start = a.center();
        // Land right of box 1's centre so the drop slot is "after beta".
        const QPointF end(b.right() - 4, b.center().y());
        sendMouse(&rack, QEvent::MouseButtonPress,   start, Qt::LeftButton, Qt::LeftButton);
        sendMouse(&rack, QEvent::MouseMove,          start + QPointF(12, 0), Qt::NoButton, Qt::LeftButton);
        sendMouse(&rack, QEvent::MouseMove,          end,   Qt::NoButton, Qt::LeftButton);
        sendMouse(&rack, QEvent::MouseButtonRelease, end,   Qt::LeftButton, Qt::NoButton);
        const auto entries = chain.entries();
        const bool swapped = entries.size() == 2
            && entries[0].name == QStringLiteral("beta")
            && entries[1].name == QStringLiteral("lat480alpha");
        report("synthetic drag reorders the chain", swapped,
               entries.size() == 2 ? (entries[0].name + " | " + entries[1].name).toStdString() : "?");
        report("dragged module stays selected", rack.selectedIndex() == 1);

        rack.moveEntry(1, 0);
        const auto back = chain.entries();
        report("moveEntry() restores the original order",
               back.size() == 2 && back[0].name == QStringLiteral("lat480alpha"));
    }

    // ── Fault state ─────────────────────────────────────────────────
    {
        chain.addEntry(plugin(tmp.filePath(QStringLiteral("missing.vst3")), Format::Vst3));
        report("third box appears for the faulty entry", rack.boxCount() == 3);
        const bool fault = waitFor([&]() { return rack.ledStateFor(2) == QStringLiteral("Fault"); });
        report("LED reports Fault for a failed load", fault, rack.ledStateFor(2).toStdString());
        chain.removeEntry(2);
        report("removeEntry drops the box", rack.boxCount() == 2);
    }

    // ── Applet mirrors the masters ──────────────────────────────────
    {
        ClientVstApplet applet(ClientVstApplet::Side::Rx);
        applet.setChain(&chain);
        report("applet lists every entry", applet.entryRowCount() == 2,
               std::to_string(applet.entryRowCount()));

        chain.setEnabled(true);
        applet.refreshEnableFromEngine();
        report("refreshEnableFromEngine reflects setEnabled(true)", applet.isEnableChecked());
        chain.setEnabled(false);
        applet.refreshEnableFromEngine();
        report("refreshEnableFromEngine reflects setEnabled(false)", !applet.isEnableChecked());
        chain.setBypassed(true);
        applet.refreshEnableFromEngine();
        report("refreshEnableFromEngine reflects setBypassed", applet.isBypassChecked());
        chain.setBypassed(false);

        applet.setChain(nullptr);
        report("unbound applet has no rows", applet.entryRowCount() == 0);
    }

    rack.setChain(nullptr);
    report("unbound rack has no boxes", rack.boxCount() == 0);

    std::printf("\n%s (%d failure%s)\n", g_failed ? "FAILED" : "ALL PASSED",
                g_failed, g_failed == 1 ? "" : "s");
    return g_failed ? 1 : 0;
}
