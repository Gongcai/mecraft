#pragma once

#include <cstdint>

/// Global engine clock tracking raw wall-clock deltas, simulation time, time scale, and frame index.
///
/// Expected per-frame lifecycle on the main thread:
/// 1. Call beginFrame() at the start of a frame to advance the monotonic frame index.
/// 2. Call update() once per frame to sample rawDeltaTime from the platform timer and clear deltaTime.
/// 3. Call advanceGameTime(dt) for each simulation step to accumulate scaled gameplay time.
class Time {
public:
    /// Resets all clock counters, sets time speed to 1.0, and baselines raw timer sampling.
    static void init();

    /// Increments and returns the global frame counter.
    /// @return The new frame index for the current frame.
    static uint32_t beginFrame();

    /// Returns the current frame index.
    [[nodiscard]] static uint32_t getFrameIndex();

    /// Sets the simulation time speed multiplier. Non-finite or negative values are clamped to 0.0.
    /// @param speed Requested simulation speed scale (>= 0.0).
    static void setTimeSpeed(double speed);

    /// Returns the current simulation time speed multiplier.
    [[nodiscard]] static double getTimeSpeed();

    /// Returns raw elapsed seconds from the platform high-resolution timer.
    [[nodiscard]] static double getRawTime();

    /// Returns accumulated simulation game time in seconds.
    [[nodiscard]] static double getGameTime();

    /// Returns the latest simulation step duration applied via advanceGameTime().
    [[nodiscard]] static double getDeltaTime();

    /// Returns the latest real-time frame delta sampled by update().
    [[nodiscard]] static double getRawDeltaTime();

    /// Advances simulation game time by a single validated step and records it as deltaTime.
    /// Non-finite or non-positive steps clear deltaTime to 0.0 without advancing game time.
    /// @param dt Simulation step duration in seconds (already scaled by caller if applicable).
    static void advanceGameTime(double dt);

    /// Samples raw elapsed wall-clock delta since the previous update() and resets simulation deltaTime to 0.0.
    static void update();

private:
    static double s_currentGameTime;
    static double s_lastRawTime;
    static double s_deltaTime;
    static double s_rawDeltaTime;
    static double s_timeSpeed;
    static uint32_t s_frameIndex;
};
