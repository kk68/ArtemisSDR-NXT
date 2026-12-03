#pragma once

#include <QElapsedTimer>

#include <algorithm>

namespace AetherSDR {

// One-second delivery-gap window for a stream-only UDP transport, owned by
// the thread that reads the socket. Each socket wakeup (one readyRead drain)
// contributes the time since the previous wakeup; close() turns the window
// into the mean/max/spread figures IRadioBackend::LinkStats carries and starts
// the next window. Same arithmetic as the Hermes-Lite 2 MetisClient window, so
// "Arrival gap" means the same thing on every radio. Not thread-safe by design:
// the socket thread is the only writer and reader.
class LinkGapWindow {
public:
    static constexpr qint64 kWindowMs = 1000;

    struct Figures {
        int meanGapMs = -1;   // -1 when the window held no samples
        int maxGapMs = -1;
        int jitterMs = -1;    // max - mean: delivery spread within the window
    };

    void reset() noexcept
    {
        m_sinceWakeup.invalidate();
        m_window.invalidate();
        m_wakeups = 0;
        m_gapSumUs = 0;
        m_gapMaxUs = 0;
    }

    // The first wakeup after reset() only seeds the clock: the interval since
    // the stream was opened includes the radio's own start latency and must
    // not land in the window as a delivery stall.
    void onWakeup() noexcept
    {
        if (!m_window.isValid())
            m_window.start();
        if (m_sinceWakeup.isValid()) {
            const qint64 gapUs = m_sinceWakeup.nsecsElapsed() / 1000;
            ++m_wakeups;
            m_gapSumUs += gapUs;
            m_gapMaxUs = std::max(m_gapMaxUs, gapUs);
            m_sinceWakeup.restart();
        } else {
            m_sinceWakeup.start();
        }
    }

    [[nodiscard]] bool due() const noexcept
    {
        return m_window.isValid() && m_window.elapsed() >= kWindowMs;
    }

    Figures close() noexcept
    {
        // Rounded, not truncated: a healthy stream's mean gap is well under a
        // millisecond and truncation would read as "not measured".
        auto usToMs = [](qint64 us) { return static_cast<int>((us + 500) / 1000); };
        Figures f;
        if (m_wakeups > 0) {
            f.meanGapMs = usToMs(m_gapSumUs / m_wakeups);
            f.maxGapMs = usToMs(m_gapMaxUs);
            f.jitterMs = f.maxGapMs - f.meanGapMs;
        }
        m_window.restart();
        m_wakeups = 0;
        m_gapSumUs = 0;
        m_gapMaxUs = 0;
        return f;
    }

private:
    QElapsedTimer m_sinceWakeup;
    QElapsedTimer m_window;
    qint64 m_wakeups = 0;
    qint64 m_gapSumUs = 0;
    qint64 m_gapMaxUs = 0;
};

} // namespace AetherSDR
