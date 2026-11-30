// =================================================================
// src/core/backends/StepAttenuatorController.cpp  (AetherSunSDR)
// =================================================================
// See StepAttenuatorController.h.
// =================================================================

#include "StepAttenuatorController.h"

#include <algorithm>

namespace AetherSDR {

void StepAttenuatorController::setConfig(const Config& config) noexcept
{
    m_config = config;
    if (m_config.maxLevel < m_config.minLevel) {
        m_config.maxLevel = m_config.minLevel;
    }
    m_config.redThreshold = std::max(1, m_config.redThreshold);
    m_config.maxCounter = std::max(m_config.redThreshold + 1, m_config.maxCounter);
    m_operatorLevel = clamp(m_operatorLevel);
    m_level = clamp(m_level);
}

void StepAttenuatorController::setMode(AutoAttMode mode) noexcept
{
    if (m_mode == mode) {
        return;
    }
    m_mode = mode;
    // Leaving a mode ends its excursion: the operator's level is what the
    // hardware should show when nothing automatic is running.
    dropExcursion();
}

void StepAttenuatorController::setOperatorLevel(int level) noexcept
{
    m_operatorLevel = clamp(level);
    m_level = m_operatorLevel;
    if (!m_band.isEmpty()) {
        m_bandLevels.insert(m_band, m_operatorLevel);
    }
    m_autoApplied = false;
    m_classicSavedLevel = -1;
}

void StepAttenuatorController::setBand(const QString& band) noexcept
{
    if (band == m_band) {
        return;
    }
    if (!m_band.isEmpty()) {
        m_bandLevels.insert(m_band, m_operatorLevel);
    }
    m_band = band;
    const auto it = m_bandLevels.constFind(band);
    if (it != m_bandLevels.constEnd()) {
        m_operatorLevel = clamp(it.value());
    }
    // A bump earned on the old band says nothing about the new one.
    dropExcursion();
}

void StepAttenuatorController::dropExcursion() noexcept
{
    m_level = m_operatorLevel;
    m_autoApplied = false;
    m_classicSavedLevel = -1;
}

OverloadLevel StepAttenuatorController::overloadLevel() const noexcept
{
    if (m_counter > m_config.redThreshold) {
        return OverloadLevel::Red;
    }
    return m_counter > 0 ? OverloadLevel::Yellow : OverloadLevel::None;
}

int StepAttenuatorController::clamp(int level) const noexcept
{
    return std::clamp(level, m_config.minLevel, m_config.maxLevel);
}

int StepAttenuatorController::floorForBand() const noexcept
{
    const auto it = m_bandLevels.constFind(m_band);
    return it != m_bandLevels.constEnd() ? clamp(it.value()) : m_operatorLevel;
}

bool StepAttenuatorController::tick(std::int64_t nowMs) noexcept
{
    // From Thetis console.cs:21359-21382 [v2.10.3.15] — the hysteresis counter.
    const bool overloadedNow = m_overloadedThisTick;
    if (overloadedNow) {
        m_counter = std::min(m_counter + 1, m_config.maxCounter);
    } else if (m_counter > 0) {
        --m_counter;
    }
    m_overloadedThisTick = false;

    if (m_mode == AutoAttMode::Off || m_keyed) {
        return false;
    }
    // "Red" for the attenuator is a sustained overload that is STILL
    // happening this tick. The badge keeps reading the counter, which stays
    // red for a few ticks after the last overload; the attenuator must not
    // keep bumping through that decay for a signal that has already gone.
    const bool red = overloadedNow && m_counter > m_config.redThreshold;
    return m_mode == AutoAttMode::Classic ? classicStep(red, nowMs)
                                          : adaptiveStep(red, nowMs);
}

bool StepAttenuatorController::classicStep(bool red, std::int64_t nowMs) noexcept
{
    if (red) {
        // From Thetis console.cs:21548-21567 — bump by the counter's value.
        const int wanted = clamp(m_level + m_counter);
        if (wanted == m_level) {
            m_lastAttackMs = nowMs;
            return false;
        }
        if (m_classicSavedLevel < 0) {
            m_classicSavedLevel = m_level;
        }
        m_level = wanted;
        m_lastAttackMs = nowMs;
        m_autoApplied = true;
        return true;
    }
    if (!m_autoApplied) {
        return false;
    }
    // From Thetis console.cs:21597-21618 — timer-gated undo.
    if (nowMs - m_lastAttackMs < static_cast<std::int64_t>(m_config.undoDelaySec) * 1000) {
        return false;
    }
    const int restore = m_classicSavedLevel >= 0 ? clamp(m_classicSavedLevel) : m_operatorLevel;
    m_classicSavedLevel = -1;
    m_autoApplied = false;
    if (restore == m_level) {
        return false;
    }
    m_level = restore;
    return true;
}

bool StepAttenuatorController::adaptiveStep(bool red, std::int64_t nowMs) noexcept
{
    if (red) {
        // Attack: one unit per red tick.
        const int wanted = clamp(m_level + 1);
        m_lastAttackMs = nowMs;
        if (wanted == m_level) {
            return false;
        }
        m_level = wanted;
        m_autoApplied = true;
        return true;
    }
    if (!m_autoApplied) {
        return false;
    }
    if (nowMs - m_lastAttackMs < m_config.adaptiveHoldMs) {
        return false;   // hold
    }
    if (nowMs - m_lastDecayMs < m_config.adaptiveDecayMs) {
        return false;   // decay rate limit
    }
    const int floor = floorForBand();
    if (m_level <= floor) {
        m_autoApplied = false;
        return false;
    }
    m_level = clamp(m_level - 1);
    m_lastDecayMs = nowMs;
    if (m_level <= floor) {
        m_autoApplied = false;
    }
    return true;
}

QJsonObject StepAttenuatorController::bandLevels() const
{
    QJsonObject out;
    for (auto it = m_bandLevels.constBegin(); it != m_bandLevels.constEnd(); ++it) {
        out.insert(it.key(), it.value());
    }
    if (!m_band.isEmpty()) {
        out.insert(m_band, m_operatorLevel);
    }
    return out;
}

void StepAttenuatorController::setBandLevels(const QJsonObject& levels)
{
    m_bandLevels.clear();
    for (auto it = levels.constBegin(); it != levels.constEnd(); ++it) {
        if (it.value().isDouble() && !it.key().isEmpty() && it.key().size() <= 16) {
            m_bandLevels.insert(it.key(), clamp(it.value().toInt()));
        }
    }
    if (!m_band.isEmpty()) {
        const auto it = m_bandLevels.constFind(m_band);
        if (it != m_bandLevels.constEnd()) {
            m_operatorLevel = clamp(it.value());
            dropExcursion();
        }
    }
}

QString StepAttenuatorController::modeName(AutoAttMode mode)
{
    switch (mode) {
    case AutoAttMode::Off: return QStringLiteral("off");
    case AutoAttMode::Classic: return QStringLiteral("classic");
    case AutoAttMode::Adaptive: return QStringLiteral("adaptive");
    }
    return QStringLiteral("off");
}

AutoAttMode StepAttenuatorController::modeFromName(const QString& name, AutoAttMode fallback)
{
    const QString lower = name.trimmed().toLower();
    if (lower == QLatin1String("off")) return AutoAttMode::Off;
    if (lower == QLatin1String("classic")) return AutoAttMode::Classic;
    if (lower == QLatin1String("adaptive")) return AutoAttMode::Adaptive;
    return fallback;
}

} // namespace AetherSDR
