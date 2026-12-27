#include "Camera.h"

#include <algorithm>
#include <cassert>
#include <cmath>

namespace {

/// Checks whether every component of a 3D vector is finite.
bool isFiniteVector(const glm::vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

} // namespace

Camera::Camera(glm::vec3 position, float yaw, float pitch)
    : m_position(isFiniteVector(position) ? position : glm::vec3{0.0f, 0.0f, 0.0f}),
      m_yaw(std::isfinite(yaw) ? yaw : -90.0f),
      m_pitch(std::isfinite(pitch) ? std::clamp(pitch, kMinPitchDegrees, kMaxPitchDegrees) : 0.0f) {
    updateVectors();
}

void Camera::processMouseMovement(float xOffset, float yOffset) {
    if (!std::isfinite(xOffset) || !std::isfinite(yOffset)) {
        return;
    }

    m_yaw += xOffset * m_sensitivity;
    m_pitch += yOffset * m_sensitivity;

    // Clamp pitch to prevent the forward direction from becoming collinear with m_worldUp.
    m_pitch = std::clamp(m_pitch, kMinPitchDegrees, kMaxPitchDegrees);
    updateVectors();
}

void Camera::setPosition(const glm::vec3& pos) {
    if (!isFiniteVector(pos)) {
        return;
    }
    m_position = pos;
}

bool Camera::setViewPose(const glm::vec3& position, const glm::vec3& forward, const glm::vec3& up,
                         const float verticalFovDegrees) {
    constexpr float kMinimumLengthSquared = 1.0e-12f;
    if (!isFiniteVector(position) || !isFiniteVector(forward) || !isFiniteVector(up) ||
        !std::isfinite(verticalFovDegrees) || verticalFovDegrees <= kMinFovDegrees ||
        verticalFovDegrees >= kMaxFovDegrees) {
        return false;
    }

    const float forwardLengthSquared = glm::dot(forward, forward);
    const float upLengthSquared = glm::dot(up, up);
    if (!std::isfinite(forwardLengthSquared) || !std::isfinite(upLengthSquared) ||
        forwardLengthSquared <= kMinimumLengthSquared || upLengthSquared <= kMinimumLengthSquared) {
        return false;
    }

    const glm::vec3 normalizedForward = forward / std::sqrt(forwardLengthSquared);
    const glm::vec3 normalizedUp = up / std::sqrt(upLengthSquared);
    glm::vec3 right = glm::cross(normalizedForward, normalizedUp);
    const float rightLengthSquared = glm::dot(right, right);
    if (!std::isfinite(rightLengthSquared) || rightLengthSquared <= kMinimumLengthSquared) {
        return false;
    }

    right /= std::sqrt(rightLengthSquared);
    const glm::vec3 correctedUp = glm::normalize(glm::cross(right, normalizedForward));
    if (!isFiniteVector(correctedUp)) {
        return false;
    }

    m_position = position;
    m_front = normalizedForward;
    m_right = right;
    m_up = correctedUp;
    m_yaw = glm::degrees(std::atan2(m_front.z, m_front.x));
    m_pitch = glm::degrees(std::atan2(m_front.y, std::sqrt(m_front.x * m_front.x + m_front.z * m_front.z)));
    m_fov = verticalFovDegrees;
    return true;
}

glm::mat4 Camera::getViewMatrix() const {
    return glm::lookAt(m_position, m_position + m_front, m_up);
}

std::optional<glm::mat4> Camera::tryGetProjectionMatrix(const float aspect) const {
    if (!std::isfinite(aspect) || aspect <= 0.0f) {
        return std::nullopt;
    }
    return glm::perspective(glm::radians(m_fov), aspect, m_nearPlane, m_farPlane);
}

glm::mat4 Camera::getProjectionMatrix(const float aspect) const {
    assert(std::isfinite(aspect) && aspect > 0.0f && "Camera::getProjectionMatrix requires a finite positive aspect");
    return glm::perspective(glm::radians(m_fov), aspect, m_nearPlane, m_farPlane);
}

glm::vec3 Camera::getPosition() const {
    return m_position;
}

glm::vec3 Camera::getFront() const {
    return m_front;
}

glm::vec3 Camera::getRight() const {
    return m_right;
}

glm::vec3 Camera::getUp() const {
    return m_up;
}

float Camera::getYaw() const {
    return m_yaw;
}

float Camera::getPitch() const {
    return m_pitch;
}

CameraRay Camera::getViewRay() const {
    return {m_position, m_front};
}

float Camera::getFOV() const {
    return m_fov;
}

float Camera::getNear() const {
    return m_nearPlane;
}

float Camera::getFar() const {
    return m_farPlane;
}

float Camera::getSensitivity() const {
    return m_sensitivity;
}

bool Camera::setFOV(const float newFov) {
    if (!std::isfinite(newFov) || newFov <= kMinFovDegrees || newFov >= kMaxFovDegrees) {
        return false;
    }
    m_fov = newFov;
    return true;
}

bool Camera::setNear(const float newNear) {
    if (!std::isfinite(newNear) || newNear <= 0.0f || newNear >= m_farPlane) {
        return false;
    }
    m_nearPlane = newNear;
    return true;
}

bool Camera::setFar(const float newFar) {
    if (!std::isfinite(newFar) || newFar <= m_nearPlane) {
        return false;
    }
    m_farPlane = newFar;
    return true;
}

bool Camera::setSensitivity(const float newSensitivity) {
    if (!std::isfinite(newSensitivity) || newSensitivity <= 0.0f) {
        return false;
    }
    m_sensitivity = newSensitivity;
    return true;
}

void Camera::setYawPitch(const float yaw, const float pitch) {
    if (!std::isfinite(yaw) || !std::isfinite(pitch)) {
        return;
    }
    m_yaw = yaw;
    m_pitch = std::clamp(pitch, kMinPitchDegrees, kMaxPitchDegrees);
    updateVectors();
}

void Camera::updateVectors() {
    const float yawRadians = glm::radians(m_yaw);
    const float pitchRadians = glm::radians(m_pitch);
    const float cosPitch = std::cos(pitchRadians);
    const glm::vec3 front{std::cos(yawRadians) * cosPitch, std::sin(pitchRadians), std::sin(yawRadians) * cosPitch};

    m_front = glm::normalize(front);
    m_right = glm::normalize(glm::cross(m_front, m_worldUp));
    m_up = glm::normalize(glm::cross(m_right, m_front));
}
