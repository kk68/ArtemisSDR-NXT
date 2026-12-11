// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Optional digital-voice codec plugin, loaded at run time. The app ships no
// AMBE/AMBE+2 codec. The plugin interface is sdk/dvcodec/dvcodec_abi.h (MIT);
// installing one is described in docs/dv-codec-plugins.md.

#include <QString>
#include <QStringList>

#include <memory>

namespace AetherSDR {

class DvCodecLibrary {
public:
    // Values match DVCODEC_MODE_* in dvcodec_abi.h.
    enum Mode { DmrAmbe2 = 1, DStarAmbe = 2, Ambe2Params = 3 };
    // Bytes in one frame of a mode (9, 9, 7).
    static int frameBytes(Mode mode) { return mode == Ambe2Params ? 7 : 9; }

    // A decoder instance. Not thread-safe: one thread at a time.
    class Decoder {
    public:
        ~Decoder();
        // frame holds frameBytes(mode) bytes; pcm receives 160 samples at
        // 8 kHz. Returns corrected bit errors or -1.
        int decode(const unsigned char* frame, short pcm[160]);
    private:
        friend class DvCodecLibrary;
        Decoder(std::shared_ptr<const DvCodecLibrary> lib, void* handle);
        std::shared_ptr<const DvCodecLibrary> m_lib;
        void* m_handle;
    };

    // Finds and loads the plugin from the standard places; null if none is
    // installed or it is unusable (whyNot says which).
    static std::shared_ptr<DvCodecLibrary> load(QString* whyNot = nullptr);
    // Loads the plugin at one path.
    static std::shared_ptr<DvCodecLibrary> loadFrom(const QString& path, QString* whyNot = nullptr);

    // Where the app looks, in order.
    static QStringList searchPaths();
    // The folder a user should put the plugin in (per-user, writable).
    static QString installFolder();
    // The plugin's file name on this platform.
    static QString fileName();

    ~DvCodecLibrary();

    QString name() const { return m_name; }
    QString path() const { return m_path; }
    bool supports(Mode mode) const { return (m_modes >> static_cast<int>(mode)) & 1u; }
    static std::unique_ptr<Decoder> open(const std::shared_ptr<const DvCodecLibrary>& lib, Mode mode);

private:
    DvCodecLibrary() = default;
    struct Api;
    std::unique_ptr<Api> m_api;
    QString m_name;
    QString m_path;
    unsigned m_modes{0};
};

} // namespace AetherSDR
