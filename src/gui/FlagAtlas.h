#pragma once

#include <QHash>
#include <QPixmap>
#include <QRect>
#include <QString>

namespace AetherSDR {

// ---------------------------------------------------------------------------
// FlagAtlas
//
// Process-wide country-flag sprite sheet, the Qt port of ArtemisSDR-Next
// Services/FlagAtlas.cs.  One 308x320 pixmap of 22x16 flag tiles
// (:/flags/atlas.png) and the per-flag source rectangles from
// :/flags/atlas.json.  Renderers ask for a code's source rect and draw that
// sub-rect of pixmap() straight into their target rect; nothing is copied
// per frame.  Codes are the lowercase keys CountryFlags produces ("us",
// "gb-sct"); the legacy ".png"-suffixed form is accepted too.
//
// The first call loads and parses the atlas; a missing or malformed asset
// leaves isReady() false and every lookup returns false, so spot chips fall
// back to text only.  GUI thread only (QPixmap).
// ---------------------------------------------------------------------------
class FlagAtlas {
public:
    static FlagAtlas& instance();

    bool isReady() const { return !m_pixmap.isNull() && !m_rects.isEmpty(); }
    const QPixmap& pixmap() const { return m_pixmap; }

    // Source rect of a flag inside pixmap(); false when unknown or not ready.
    bool sourceRect(const QString& flagCode, QRect* out) const;

    // A standalone copy of one flag tile (for icons, tooltips, list rows).
    // Null pixmap when unknown.
    QPixmap flagPixmap(const QString& flagCode) const;

    int flagCount() const { return m_rects.size(); }

private:
    FlagAtlas();
    void load();

    QPixmap m_pixmap;
    QHash<QString, QRect> m_rects;
};

} // namespace AetherSDR
