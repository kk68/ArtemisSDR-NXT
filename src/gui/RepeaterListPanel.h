#pragma once

#include "models/MemoryEntry.h"

#include <QMap>
#include <QWidget>

class QLineEdit;
class QListWidget;
class QPushButton;
class QToolButton;

namespace AetherSDR {

// Compact, scrollable list of the FM repeaters kept in memory, shown in the
// RX Controls applet when a SunSDR slice is in FM (ported from ArtemisSDR's
// repeater list). Clicking a row recalls that memory: frequency, shift,
// offset and CTCSS tone in one go.
class RepeaterListPanel : public QWidget {
    Q_OBJECT

public:
    explicit RepeaterListPanel(QWidget* parent = nullptr);

    void setMemories(const QMap<int, MemoryEntry>& memories);
    void setCurrentFrequency(double mhz);

    // Pure helpers, public for tests.
    static bool isRepeaterMemory(const MemoryEntry& m);
    static QString rowText(const MemoryEntry& m);

signals:
    void memoryActivated(int memoryIndex);
    void manageRequested();
    void importRequested();

private:
    void rebuild();
    void updateHighlight(bool scroll);

    QLineEdit* m_search{nullptr};
    QToolButton* m_allBandsBtn{nullptr};
    QToolButton* m_moreBtn{nullptr};
    QListWidget* m_list{nullptr};
    QPushButton* m_importBtn{nullptr};
    QMap<int, MemoryEntry> m_memories;
    double m_currentMhz{0.0};
    QString m_currentBand;
};

} // namespace AetherSDR
