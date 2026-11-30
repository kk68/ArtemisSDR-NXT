// step_attenuator_controller_test — the overload hysteresis counter, Classic
// bump and timed undo, Adaptive attack/hold/decay with per-band memory, the
// keyed hold-off, and the operator's level always winning.

#include "core/backends/StepAttenuatorController.h"

#include <QJsonObject>

#include <cstdlib>
#include <iostream>

using namespace AetherSDR;

namespace {

int g_failed = 0;

void check(bool condition, const char* message)
{
    std::cout << (condition ? "[ OK ] " : "[FAIL] ") << message << '\n';
    if (!condition) ++g_failed;
}

// Run `ticks` ticks of 200 ms, each with or without an overload report.
// Returns how many ticks changed the target.
int run(StepAttenuatorController& c, std::int64_t& now, int ticks, bool overloaded)
{
    int changes = 0;
    for (int i = 0; i < ticks; ++i) {
        now += 200;
        if (overloaded) c.reportOverload();
        if (c.tick(now)) ++changes;
    }
    return changes;
}

} // namespace

int main()
{
    // ---- hysteresis counter and overload level ----
    {
        StepAttenuatorController c;
        std::int64_t now = 0;
        check(c.overloadLevel() == OverloadLevel::None && c.targetLevel() == 0, "quiet: no overload, level 0");
        run(c, now, 1, true);
        check(c.counter() == 1 && c.overloadLevel() == OverloadLevel::Yellow, "one overloaded tick: yellow");
        run(c, now, 3, true);
        check(c.counter() == 4 && c.overloadLevel() == OverloadLevel::Red, "four overloaded ticks: red (counter above 3)");
        run(c, now, 20, true);
        check(c.counter() == 10, "counter caps at 10");
        run(c, now, 7, false);
        check(c.counter() == 3 && c.overloadLevel() == OverloadLevel::Yellow, "counts down one per quiet tick: back to yellow");
        run(c, now, 3, false);
        check(c.counter() == 0 && c.overloadLevel() == OverloadLevel::None, "and to none");
        check(c.targetLevel() == 0, "mode Off never moves the attenuator");
    }

    // ---- Classic: bump by the counter on red, undo after the delay ----
    {
        StepAttenuatorController c;
        StepAttenuatorController::Config cfg;
        cfg.maxLevel = 31;
        cfg.undoDelaySec = 2;
        c.setConfig(cfg);
        c.setMode(AutoAttMode::Classic);
        c.setBand(QStringLiteral("40m"));
        c.setOperatorLevel(6);
        std::int64_t now = 0;
        run(c, now, 3, true);
        check(c.targetLevel() == 6 && !c.autoApplied(), "three overloaded ticks are still below red: no bump yet");
        const int changed = run(c, now, 1, true);
        check(changed == 1 && c.targetLevel() == 10 && c.autoApplied(), "red at counter 4: bumped by the counter, 6 -> 10");
        run(c, now, 1, true);
        check(c.targetLevel() == 15, "still red: bumped again by the counter (5), 10 -> 15");
        run(c, now, 8, false);
        check(c.targetLevel() == 15, "quiet but inside the undo delay: holds");
        run(c, now, 3, false);
        check(c.targetLevel() == 6 && !c.autoApplied(), "after the undo delay: restored to the level before the first bump");
        // Ceiling
        c.setOperatorLevel(30);
        run(c, now, 6, true);
        check(c.targetLevel() == 31, "bump clamps at the maximum");
    }

    // ---- Adaptive: attack one per red tick, hold, decay to the band floor ----
    {
        StepAttenuatorController c;
        StepAttenuatorController::Config cfg;
        cfg.adaptiveHoldMs = 1000;
        cfg.adaptiveDecayMs = 400;
        c.setConfig(cfg);
        c.setMode(AutoAttMode::Adaptive);
        c.setBand(QStringLiteral("20m"));
        c.setOperatorLevel(4);
        std::int64_t now = 0;
        run(c, now, 4, true);
        check(c.targetLevel() == 5, "first red tick attacks by one");
        run(c, now, 3, true);
        check(c.targetLevel() == 8 && c.autoApplied(), "one unit per red tick: 8");
        run(c, now, 4, false);   // 800 ms quiet, inside the 1 s hold
        check(c.targetLevel() == 8, "hold: no decay inside the hold window");
        run(c, now, 1, false);   // 1000 ms: hold over, first decay step
        check(c.targetLevel() == 7, "decays one unit once the hold is over");
        run(c, now, 1, false);   // 1200 ms: inside the 400 ms decay interval
        check(c.targetLevel() == 7, "decay rate limit holds between steps");
        run(c, now, 1, false);   // 1400 ms: next step
        check(c.targetLevel() == 6, "decays again after the interval");
        run(c, now, 12, false);
        check(c.targetLevel() == 4 && !c.autoApplied(), "decays down to the operator's floor and stops");
    }

    // ---- band memory and the operator's level ----
    {
        StepAttenuatorController c;
        c.setMode(AutoAttMode::Adaptive);
        c.setBand(QStringLiteral("40m"));
        c.setOperatorLevel(10);
        c.setBand(QStringLiteral("20m"));
        check(c.targetLevel() == 10 && c.operatorLevel() == 10, "a band never visited inherits the current level");
        c.setOperatorLevel(2);
        std::int64_t now = 0;
        run(c, now, 6, true);
        check(c.targetLevel() > 2 && c.autoApplied(), "an excursion is running on 20 m");
        c.setBand(QStringLiteral("40m"));
        check(c.targetLevel() == 10 && !c.autoApplied(), "back on 40 m: its remembered level, excursion dropped");
        c.setBand(QStringLiteral("20m"));
        check(c.targetLevel() == 2, "20 m remembered its own level");
        run(c, now, 6, true);
        c.setOperatorLevel(0);
        check(c.targetLevel() == 0 && !c.autoApplied(), "the operator's setting ends the excursion at once");
        const QJsonObject saved = c.bandLevels();
        check(saved.value(QStringLiteral("40m")).toInt() == 10 && saved.value(QStringLiteral("20m")).toInt() == 0,
              "band levels serialise");
        StepAttenuatorController d;
        d.setBand(QStringLiteral("40m"));
        d.setBandLevels(saved);
        check(d.targetLevel() == 10, "band levels restore onto the current band");
    }

    // ---- keyed: no automatic movement while transmitting ----
    {
        StepAttenuatorController c;
        c.setMode(AutoAttMode::Classic);
        c.setOperatorLevel(0);
        c.setKeyed(true);
        std::int64_t now = 0;
        run(c, now, 10, true);
        check(c.targetLevel() == 0 && c.overloadLevel() == OverloadLevel::Red,
              "keyed: the counter still tracks the overload but the attenuator does not move");
        c.setKeyed(false);
        run(c, now, 1, true);
        check(c.targetLevel() > 0, "unkeyed: the pending red overload is acted on");
    }

    // ---- mode changes end an excursion; names round-trip ----
    {
        StepAttenuatorController c;
        c.setMode(AutoAttMode::Classic);
        c.setOperatorLevel(3);
        std::int64_t now = 0;
        run(c, now, 5, true);
        check(c.targetLevel() > 3, "bumped");
        c.setMode(AutoAttMode::Off);
        check(c.targetLevel() == 3, "switching the mode off restores the operator's level");
        check(StepAttenuatorController::modeFromName(QStringLiteral("Adaptive"), AutoAttMode::Off) == AutoAttMode::Adaptive
                  && StepAttenuatorController::modeName(AutoAttMode::Classic) == QStringLiteral("classic")
                  && StepAttenuatorController::modeFromName(QStringLiteral("bogus"), AutoAttMode::Classic) == AutoAttMode::Classic,
              "mode names round-trip with a fallback");
    }

    std::cout << (g_failed == 0 ? "step_attenuator_controller_test: all checks passed"
                                : "step_attenuator_controller_test: FAILED") << '\n';
    return g_failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
