// SPDX-License-Identifier: GPL-3.0-or-later
#include "models/DvCodecLibrary.h"

#include "dvcodec/dvcodec_abi.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QLibrary>
#include <QStandardPaths>

namespace AetherSDR {

static_assert(DvCodecLibrary::DmrAmbe2 == DVCODEC_MODE_DMR_AMBE2);
static_assert(DvCodecLibrary::DStarAmbe == DVCODEC_MODE_DSTAR_AMBE);
static_assert(DvCodecLibrary::Ambe2Params == DVCODEC_MODE_AMBE2_PARAMS);

struct DvCodecLibrary::Api {
    QLibrary library;
    dvcodec_open_fn open{nullptr};
    dvcodec_decode_fn decode{nullptr};
    dvcodec_close_fn close{nullptr};
};

QString DvCodecLibrary::fileName()
{
#if defined(Q_OS_WIN)
    return QStringLiteral("dvcodec.dll");
#elif defined(Q_OS_MACOS)
    return QStringLiteral("libdvcodec.dylib");
#else
    return QStringLiteral("libdvcodec.so");
#endif
}

QString DvCodecLibrary::installFolder()
{
#if defined(Q_OS_WIN)
    const QString local = qEnvironmentVariable("LOCALAPPDATA");
    if (!local.isEmpty())
        return QDir::cleanPath(QDir(local).filePath(QStringLiteral("ArtemisSDR-NXT/codecs")));
#endif
    const QString data = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    return data.isEmpty() ? QString() : QDir::cleanPath(QDir(data).filePath(QStringLiteral("codecs")));
}

QStringList DvCodecLibrary::searchPaths()
{
    const QString file = fileName();
    QStringList paths;
    paths << QDir(QCoreApplication::applicationDirPath()).filePath(file);
    const QString data = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    if (!data.isEmpty())
        paths << QDir::cleanPath(QDir(data).filePath(QStringLiteral("codecs/") + file));
    const QString folder = installFolder();
    if (!folder.isEmpty())
        paths << QDir(folder).filePath(file);
    paths.removeDuplicates();
    return paths;
}

std::shared_ptr<DvCodecLibrary> DvCodecLibrary::loadFrom(const QString& path, QString* whyNot)
{
    auto api = std::make_unique<Api>();
    api->library.setFileName(path);
    if (!api->library.load()) {
        if (whyNot) *whyNot = api->library.errorString();
        return nullptr;
    }
    QLibrary& l = api->library;
    const auto abi = reinterpret_cast<dvcodec_abi_fn>(l.resolve(DVCODEC_SYM_ABI));
    const auto name = reinterpret_cast<dvcodec_name_fn>(l.resolve(DVCODEC_SYM_NAME));
    const auto modes = reinterpret_cast<dvcodec_modes_fn>(l.resolve(DVCODEC_SYM_MODES));
    api->open = reinterpret_cast<dvcodec_open_fn>(l.resolve(DVCODEC_SYM_OPEN));
    api->decode = reinterpret_cast<dvcodec_decode_fn>(l.resolve(DVCODEC_SYM_DECODE));
    api->close = reinterpret_cast<dvcodec_close_fn>(l.resolve(DVCODEC_SYM_CLOSE));
    if (!abi || abi() != DVCODEC_ABI_VERSION || !api->open || !api->decode || !api->close) {
        if (whyNot)
            *whyNot = QStringLiteral("%1 is not a version %2 dvcodec plugin")
                          .arg(QDir::toNativeSeparators(path)).arg(DVCODEC_ABI_VERSION);
        return nullptr;
    }
    std::shared_ptr<DvCodecLibrary> lib(new DvCodecLibrary);
    lib->m_name = name && name() ? QString::fromUtf8(name()) : QFileInfo(path).fileName();
    lib->m_path = path;
    lib->m_modes = modes ? modes() : (1u << DVCODEC_MODE_DMR_AMBE2);
    lib->m_api = std::move(api);
    return lib;
}

std::shared_ptr<DvCodecLibrary> DvCodecLibrary::load(QString* whyNot)
{
    QString lastError;
    for (const QString& path : searchPaths()) {
        if (!QFileInfo::exists(path))
            continue;
        if (auto lib = loadFrom(path, &lastError))
            return lib;
    }
    if (whyNot)
        *whyNot = lastError.isEmpty() ? QStringLiteral("no voice codec plugin installed") : lastError;
    return nullptr;
}

DvCodecLibrary::~DvCodecLibrary() = default;

std::unique_ptr<DvCodecLibrary::Decoder> DvCodecLibrary::open(
    const std::shared_ptr<const DvCodecLibrary>& lib, Mode mode)
{
    if (!lib || !lib->supports(mode))
        return nullptr;
    void* handle = lib->m_api->open(static_cast<int>(mode));
    if (!handle)
        return nullptr;
    return std::unique_ptr<Decoder>(new Decoder(lib, handle));
}

DvCodecLibrary::Decoder::Decoder(std::shared_ptr<const DvCodecLibrary> lib, void* handle)
    : m_lib(std::move(lib))
    , m_handle(handle)
{
}

DvCodecLibrary::Decoder::~Decoder()
{
    if (m_handle)
        m_lib->m_api->close(m_handle);
}

int DvCodecLibrary::Decoder::decode(const unsigned char* frame, short pcm[160])
{
    return m_lib->m_api->decode(m_handle, frame, pcm);
}

} // namespace AetherSDR
