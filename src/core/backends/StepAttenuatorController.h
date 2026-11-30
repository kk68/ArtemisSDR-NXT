// =================================================================
// src/core/backends/StepAttenuatorController.h  (AetherSunSDR)
// =================================================================
//
// ADC overload tracking and automatic attenuation for a host that owns
// the radio's front-end steps. Family-agnostic and clock-free: the backend
// feeds it overload reports and calls tick() on its own timer, then reads
// the level it should push to the hardware. "Level" is an abstract
// attenuation unit, higher meaning more attenuation: 0..31 dB on the ANAN's
// DAT-31, 0..3 selector positions on the SunSDR's -20/-10/0/+10 switch.
//
// Ported in behaviour (not in code) from Thetis via NereusSDR's
// StepAttenuatorController:
//   - the per-tick hysteresis counter, Thetis console.cs:21359-21382
//     [v2.10.3.15]: a counter that rises by one on every tick with an
//     overload and falls by one on every tick without; yellow above zero,
//     red above the threshold. One overloaded packet is not an overload.
//   - Classic auto-attenuation, console.cs:21548-21567: on red, add the
//     counter's value to the attenuation and remember where it was;
//     console.cs:21597-21618: after the undo delay with no red, restore it.
//   - Adaptive (NereusSDR's own extension): attack one unit per red tick,
//     hold, then decay one unit per decay interval towards the operator's
//     level for the current band, remembered per band.
//
// Modification history (AetherSunSDR):
//   2026-09-14 — Written by Kosta Kanchev (KK68) with AI-assisted
//                transformation via Anthropic Claude Code.
// =================================================================

#pragma once

#include <QHash>
#include <QJsonObject>
#include <QString>

#include <cstdint>

namespace AetherSDR {

enum class OverloadLevel { None, Yellow, Red };
enum class AutoAttMode { Off, Classic, Adaptive };

class StepAttenuatorController final {
public:
    struct Config {
        int minLevel = 0;
        int maxLevel = 31;
        // Classic: how long without a red overload before the bump is undone.
        int undoDelaySec = 10;
        // Adaptive: hold after the last attack before decay starts, and the
        // interval between one-unit decay steps.
        int adaptiveHoldMs = 5000;
        int adaptiveDecayMs = 2000;
        // Hysteresis counter thresholds and cap (Thetis: yellow > 0, red > 3).
        int redThreshold = 3;
        int maxCounter = 10;
    };

    void setConfig(const Config& config) noexcept;
    [[nodiscard]] const Config& config() const noexcept { return m_config; }
    void setMode(AutoAttMode mode) noexcept;
    [[nodiscard]] AutoAttMode mode() const noexcept { return m_mode; }

    // The operator's own setting. Ends any automatic excursion and becomes
    // the floor for the current band.
    void setOperatorLevel(int level) noexcept;
    // Band memory: each band keeps the operator level last set on it. On a
    // band change the target becomes that band's remembered level (or the
    // current operator level on a band never visited) and any automatic
    // excursion is dropped.
    void setBand(const QString& band) noexcept;
    // Transmit: any overload while keyed is the transmitter's own leakage;
    // the controller neither attacks nor decays while keyed.
    void setKeyed(bool keyed) noexcept { m_keyed = keyed; }

    // Report that the ADC overloaded since the last tick (any packet, any
    // ADC). Idempotent within a tick.
    void reportOverload() noexcept { m_overloadedThisTick = true; }
    // One control step. Returns true when targetLevel() changed.
    bool tick(std::int64_t nowMs) noexcept;

    [[nodiscard]] int targetLevel() const noexcept { return m_level; }
    [[nodiscard]] int operatorLevel() const noexcept { return m_operatorLevel; }
    [[nodiscard]] OverloadLevel overloadLevel() const noexcept;
    [[nodiscard]] int counter() const noexcept { return m_counter; }
    [[nodiscard]] bool autoApplied() const noexcept { return m_autoApplied; }
    [[nodiscard]] QString band() const noexcept { return m_band; }

    // Persistence of the per-band operator levels: {"40m": 6, ...}.
    [[nodiscard]] QJsonObject bandLevels() const;
    void setBandLevels(const QJsonObject& levels);

    [[nodiscard]] static QString modeName(AutoAttMode mode);
    [[nodiscard]] static AutoAttMode modeFromName(const QString& name, AutoAttMode fallback);

private:
    [[nodiscard]] int clamp(int level) const noexcept;
    [[nodiscard]] int floorForBand() const noexcept;
    bool classicStep(bool red, std::int64_t nowMs) noexcept;
    bool adaptiveStep(bool red, std::int64_t nowMs) noexcept;
    void dropExcursion() noexcept;

    Config m_config;
    AutoAttMode m_mode = AutoAttMode::Off;
    QString m_band;
    QHash<QString, int> m_bandLevels;
    int m_operatorLevel = 0;
    int m_level = 0;
    int m_counter = 0;
    bool m_overloadedThisTick = false;
    bool m_keyed = false;
    bool m_autoApplied = false;
    int m_classicSavedLevel = -1;
    std::int64_t m_lastAttackMs = 0;
    std::int64_t m_lastDecayMs = 0;
};

} // namespace AetherSDR
