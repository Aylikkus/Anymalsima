#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

// Game time (docs/handoff/flora.md, step 8): days since the world began,
// fractional. Saved in world.json (WorldMeta::worldDays). Plants evaluate
// their growth from it; the day/night cycle reads timeOfDay().
class WorldClock {
   public:
    // Real seconds per game day at speed 1.
    static constexpr double DayLengthSeconds = 4320;  // 72 minutes
    // In-world gameplay never advances faster than this real-time rate
    // (1000x the generated day). One real second covers 1000 normal seconds,
    // i.e. 5h33m of game time; one game day takes 4.32 real seconds. A single
    // update is additionally capped at one second's worth of that rate, so
    // even a long hitch cannot skip most of a day.
    // Offline simulation (NPC world history before spawn) and tests are not
    // bound by it and use setOfflineSpeed.
    static constexpr double MaxGameplaySpeed = 1000.0;

    double days() const { return elapsed; }
    // Whole days since the world began (the growth day).
    int64_t day() const { return int64_t(std::floor(elapsed)); }
    // 0 = midnight, 0.5 = noon.
    double timeOfDay() const { return elapsed - std::floor(elapsed); }

    void set(double value) { elapsed = std::max(0.0, value); }
    // Debug speed control: real-time rate (1 = the normal 72-minute day).
    double speed() const { return multiplier; }
    // In-world speed. Values above MaxGameplaySpeed are clamped, so gameplay
    // workload can be designed against the x1000 ceiling.
    void setSpeed(double value) {
        multiplier = std::clamp(value, 0.0, MaxGameplaySpeed);
    }
    // Offline simulation and tests may run faster than gameplay (world
    // history, catch-up fixtures). Never use it for the live game clock.
    void setOfflineSpeed(double value) { multiplier = std::max(0.0, value); }
    // Raw time step used by tests, jumps and offline simulation.
    void advance(double realSeconds) {
        elapsed += std::max(0.0, realSeconds) * multiplier / DayLengthSeconds;
    }
    // The live gameplay frame step: at most one real second of the x1000
    // rate per update. A frame that took longer (menu, hitch, alt-tab) must
    // not dump hours of world time into the liquid ledgers in one go.
    void advanceGameplay(double realSeconds) {
        const double scaled =
            std::min(std::max(0.0, realSeconds) * multiplier, MaxGameplaySpeed);
        elapsed += scaled / DayLengthSeconds;
    }

   private:
    double elapsed = 0;
    double multiplier = 1;
};
