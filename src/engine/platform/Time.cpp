#include "Time.h"

#include <GLFW/glfw3.h>
#include <cmath>

double Time::s_currentGameTime = 0.0;
double Time::s_lastRawTime = 0.0;
double Time::s_deltaTime = 0.0;
double Time::s_rawDeltaTime = 0.0;
double Time::s_timeSpeed = 1.0;
uint32_t Time::s_frameIndex = 0u;

void Time::init() {
    s_currentGameTime = 0.0;
    s_lastRawTime = getRawTime();
    s_deltaTime = 0.0;
    s_rawDeltaTime = 0.0;
    s_frameIndex = 0u;
    s_timeSpeed = 1.0;
}

uint32_t Time::beginFrame() {
    return ++s_frameIndex;
}

uint32_t Time::getFrameIndex() {
    return s_frameIndex;
}

void Time::setTimeSpeed(const double speed) {
    if (!std::isfinite(speed) || speed < 0.0) {
        s_timeSpeed = 0.0;
        return;
    }
    s_timeSpeed = speed;
}

double Time::getTimeSpeed() {
    return s_timeSpeed;
}

double Time::getRawTime() {
    return glfwGetTime();
}

double Time::getGameTime() {
    return s_currentGameTime;
}

double Time::getDeltaTime() {
    return s_deltaTime;
}

double Time::getRawDeltaTime() {
    return s_rawDeltaTime;
}

void Time::advanceGameTime(const double dt) {
    if (!std::isfinite(dt) || dt <= 0.0) {
        s_deltaTime = 0.0;
        return;
    }
    s_deltaTime = dt;
    s_currentGameTime += s_deltaTime;
}

void Time::update() {
    const double now = getRawTime();
    double rawDelta = now - s_lastRawTime;
    s_lastRawTime = now;

    if (!std::isfinite(rawDelta) || rawDelta <= 0.0) {
        rawDelta = 0.0;
    }
    s_rawDeltaTime = rawDelta;
    s_deltaTime = 0.0;
}
