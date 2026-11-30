#include "core/vst/BridgeRuntime.h"
#include "core/vst/VstPaths.h"

#include "core/vst/VstLog.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>

#include <algorithm>
#include <mutex>
#include <vector>

#ifdef HAVE_VST
#include "clear_vst3_bridge.h"
#endif

namespace AetherSDR::vst {

// Port of Artemis' ClearVst3BridgeStatus.Describe(). Kept outside the
// HAVE_VST guard so the table is testable without the bridge.
QString bridgeStatusName(int status)
{
    switch (status) {
    case 0:   return QStringLiteral("Ok");
    case 1:   return QStringLiteral("ABI mismatch");
    case 2:   return QStringLiteral("File not found");
    case 3:   return QStringLiteral("Not a VST3");
    case 4:   return QStringLiteral("No audio effect class");
    case 5:   return QStringLiteral("Activate failed");
    case 6:   return QStringLiteral("Invalid handle");
    case 7:   return QStringLiteral("Invalid arguments");
    case 8:   return QStringLiteral("Not implemented");
    case 9:   return QStringLiteral("Unsupported precision");
    case 255: return QStringLiteral("Other");
    default:  return QStringLiteral("Unknown status %1").arg(status);
    }
}

RuntimeFactory bridgeRuntimeFactory()
{
    return [](const PluginInfo& info, int sampleRate, int maxBlock, QString* error) {
        return createBridgeRuntime(info, sampleRate, maxBlock, error);
    };
}

QString scanCachePath()
{
    return QDir::toNativeSeparators(dataRoot() + QStringLiteral("/vst-scan-cache.json"));
}

#ifdef HAVE_VST

namespace {

std::once_flag g_initOnce;
int32_t        g_initStatus = ACVST_OTHER;

// One acvst_init per process, ahead of the first load. The bridge log goes
// next to the app's own data so support can find it.
int32_t ensureBridgeInitialised()
{
    std::call_once(g_initOnce, [] {
        const QString dataDir = dataRoot();   // VstPaths.h: stable across start-up
        if (!dataDir.isEmpty()) {
            QDir().mkpath(dataDir);
            const QString logPath = QDir::toNativeSeparators(dataDir + QStringLiteral("/vst-bridge.log"));
            acvst_set_log_path(logPath.toUtf8().constData());
        }
        g_initStatus = acvst_init(ACVST_ABI);
        if (g_initStatus != ACVST_OK) {
            qCWarning(lcVst) << "bridge init failed:" << bridgeStatusName(g_initStatus);
        }
    });
    return g_initStatus;
}

class BridgeRuntime final : public IVstRuntime {
public:
    BridgeRuntime(acvst_handle_t handle, int maxBlock, QString name)
        : m_handle(handle)
        , m_maxBlock(std::max(1, maxBlock))
        , m_name(std::move(name))
        , m_planarIn(static_cast<size_t>(m_maxBlock) * kChannels, 0.0f)
        , m_planarOut(static_cast<size_t>(m_maxBlock) * kChannels, 0.0f)
    {
    }

    ~BridgeRuntime() override
    {
        if (m_handle != nullptr) {
            acvst_unload(m_handle);   // the bridge auto-saves an edited instance's state here
        }
    }

    BridgeRuntime(const BridgeRuntime&)            = delete;
    BridgeRuntime& operator=(const BridgeRuntime&) = delete;

    // acvst_process wants PLANAR buffers (channel 0's frames, then channel
    // 1's) — the chain speaks interleaved, so shuffle through the
    // preallocated scratch. No allocation on this path.
    bool process(const float* in, float* out, int frames) noexcept override
    {
        if (m_handle == nullptr || frames <= 0) {
            return false;
        }
        frames = std::min(frames, m_maxBlock);
        float* left  = m_planarIn.data();
        float* right = left + frames;
        for (int f = 0; f < frames; ++f) {
            left[f]  = in[f * kChannels];
            right[f] = in[f * kChannels + 1];
        }
        const int32_t status = acvst_process(m_handle, m_planarIn.data(), m_planarOut.data(), frames);
        if (status != ACVST_OK) {
            return false;
        }
        const float* outLeft  = m_planarOut.data();
        const float* outRight = outLeft + frames;
        for (int f = 0; f < frames; ++f) {
            out[f * kChannels]     = outLeft[f];
            out[f * kChannels + 1] = outRight[f];
        }
        return true;
    }

    int latencySamples() const noexcept override
    {
        if (m_handle == nullptr) {
            return 0;
        }
        return std::max(0, acvst_get_latency_samples(m_handle));
    }

    bool openEditor(const QString& title, void* ownerHandle) override
    {
        if (m_handle == nullptr) {
            return false;
        }
        // Owned by the host window so the editor can never fall behind it.
        acvst_set_editor_owner(m_handle, ownerHandle);
        const int32_t status = acvst_editor_open(m_handle, title.toUtf8().constData());
        if (status != ACVST_OK) {
            qCWarning(lcVst) << "editor open failed:" << m_name << bridgeStatusName(status);
            return false;
        }
        return true;
    }

    void closeEditor() override
    {
        if (m_handle != nullptr) {
            acvst_editor_close(m_handle);
        }
    }

    bool isEditorOpen() const override
    {
        return m_handle != nullptr && acvst_editor_is_open(m_handle) == 1;
    }

    bool saveState(const QString& file) override
    {
        if (m_handle == nullptr) {
            return false;
        }
        QDir().mkpath(QFileInfo(file).absolutePath());
        return acvst_save_state_file(m_handle, QDir::toNativeSeparators(file).toUtf8().constData()) == ACVST_OK;
    }

    bool loadState(const QString& file) override
    {
        if (m_handle == nullptr) {
            return false;
        }
        return acvst_load_state_file(m_handle, QDir::toNativeSeparators(file).toUtf8().constData()) == ACVST_OK;
    }

    void setProcessGraceMs(int ms) override
    {
        if (m_handle != nullptr) {
            acvst_set_process_grace_ms(m_handle, std::max(0, ms));
        }
    }

private:
    static constexpr int kChannels = 2;

    acvst_handle_t     m_handle{nullptr};
    int                m_maxBlock{1};
    QString            m_name;
    std::vector<float> m_planarIn;
    std::vector<float> m_planarOut;
};

} // namespace

bool bridgeAvailable() noexcept
{
    return true;
}

std::unique_ptr<IVstRuntime> createBridgeRuntime(const PluginInfo& info,
                                                 int sampleRate,
                                                 int maxBlock,
                                                 QString* error)
{
    QString scratch;
    QString& err = error != nullptr ? *error : scratch;

    // A missing plug-in is the operator's problem and is reported before
    // anything about the bridge itself.
    const QFileInfo target(info.path);
    if (!target.exists()) {
        err = QStringLiteral("VST plug-in path not found: %1").arg(info.path);
        return nullptr;
    }

    const int32_t initStatus = ensureBridgeInitialised();
    if (initStatus != ACVST_OK) {
        err = QStringLiteral("VST native bridge init failed: %1").arg(bridgeStatusName(initStatus));
        return nullptr;
    }

    const int block = std::clamp(maxBlock, 1, 4096);
    const QByteArray path = QDir::toNativeSeparators(info.path).toUtf8();
    // A VST3 entry that names a class (a plug-in out of a shell module such
    // as WaveShell) loads exactly that class; an entry without one gets the
    // module's first audio effect, as before.
    const QByteArray classUid = info.classUid.trimmed().toUtf8();
    acvst_handle_t handle = nullptr;
    const int32_t loadStatus = info.format == Format::Vst2
        ? acvst_load_vst2(path.constData(), 2, sampleRate, block, &handle)
        : acvst_load_clear_vst3_class(path.constData(),
                                      classUid.isEmpty() ? nullptr : classUid.constData(),
                                      2, sampleRate, block, &handle);
    if (loadStatus != ACVST_OK || handle == nullptr) {
        err = QStringLiteral("%1 load failed: %2 (%3%4)")
                  .arg(formatName(info.format), bridgeStatusName(loadStatus), info.path,
                       classUid.isEmpty() ? QString()
                                          : QStringLiteral(" class %1").arg(info.classUid));
        return nullptr;
    }

    const QString name = info.name.isEmpty() ? target.completeBaseName() : info.name;
    qCInfo(lcVst) << "runtime created:" << info.path << formatName(info.format)
                  << "class=" << (classUid.isEmpty() ? QStringLiteral("(first)") : info.classUid)
                  << "rate=" << sampleRate << "block=" << block;
    return std::make_unique<BridgeRuntime>(handle, block, name);
}

ModuleDescriber bridgeModuleDescriber()
{
    return [](const QString& modulePath) -> QList<ModuleClassInfo> {
        QList<ModuleClassInfo> out;
        if (ensureBridgeInitialised() != ACVST_OK) {
            return out;
        }
        const QByteArray path = QDir::toNativeSeparators(modulePath).toUtf8();
        // First pass with a generous buffer; the bridge reports the full
        // length so a shell with hundreds of classes gets a second pass.
        QByteArray json(64 * 1024, '\0');
        int32_t len = 0;
        int32_t status = acvst_describe(path.constData(), json.data(), json.size(), &len);
        if (status == ACVST_OK && len >= json.size()) {
            json.resize(len + 1);
            status = acvst_describe(path.constData(), json.data(), json.size(), &len);
        }
        if (status != ACVST_OK) {
            qCInfo(lcVst) << "describe failed:" << modulePath << bridgeStatusName(status);
            return out;
        }
        const QJsonArray classes = QJsonDocument::fromJson(QByteArray(json.constData())).array();
        for (const QJsonValue& v : classes) {
            const QJsonObject c = v.toObject();
            ModuleClassInfo ci;
            ci.uid      = c.value(QStringLiteral("uid")).toString();
            ci.name     = c.value(QStringLiteral("name")).toString();
            ci.category = c.value(QStringLiteral("category")).toString();
            ci.vendor   = c.value(QStringLiteral("vendor")).toString();
            if (!ci.uid.isEmpty()) {
                out.append(ci);
            }
        }
        return out;
    };
}

#else // !HAVE_VST

bool bridgeAvailable() noexcept
{
    return false;
}

ModuleDescriber bridgeModuleDescriber()
{
    return {};
}

std::unique_ptr<IVstRuntime> createBridgeRuntime(const PluginInfo& info,
                                                 int /*sampleRate*/,
                                                 int /*maxBlock*/,
                                                 QString* error)
{
    if (error != nullptr) {
        *error = QStringLiteral("VST hosting is not built into this binary (%1)").arg(info.path);
    }
    return nullptr;
}

#endif // HAVE_VST

} // namespace AetherSDR::vst
