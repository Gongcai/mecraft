#include "CameraController.h"

#include "../../engine/platform/Time.h"
#include "../../physics/PhysicsInfo.h"
#include "../../world/WorldRaycast.h"

#include <algorithm>
#include <cmath>

namespace {

constexpr float kThirdPersonCollisionPadding = 0.18f;
constexpr float kMinCameraProbeLength = 0.001f;
constexpr float kCameraProbeCornerOffset = 0.18f;
constexpr float kDistanceEaseOutSpeed = 10.0f;
constexpr float kMaxSmoothingDeltaTime = 0.1f;
constexpr float kDistanceConvergenceEpsilon = 0.001f;

/// Resolves the unobstructed distance along the eye-to-desired offset using a center probe and
/// four frustum-near-plane corner probes so block corners cannot clip into the camera.
/// @param eyePosition Eye position that anchors all probe rays.
/// @param desiredPosition Unobstructed camera position.
/// @param eyeCamera Camera used to derive the probe right/up basis.
/// @param worldView World volume queried for solid-block intersections.
/// @return Safe distance along the eye-to-desired direction, never exceeding the requested distance.
float resolveCameraDistance(const glm::vec3& eyePosition, const glm::vec3& desiredPosition, const Camera& eyeCamera,
                            const IWorldView& worldView) {
    const glm::vec3 offset = desiredPosition - eyePosition;
    const float desiredDistance = glm::length(offset);
    if (desiredDistance <= kMinCameraProbeLength) {
        return desiredDistance;
    }

    const glm::vec3 direction = offset / desiredDistance;
    const glm::vec3 right = eyeCamera.getRight();
    const glm::vec3 up = eyeCamera.getUp();
    const glm::vec2 probeOffsets[] = {
        {0.0f, 0.0f},
        {kCameraProbeCornerOffset, kCameraProbeCornerOffset},
        {kCameraProbeCornerOffset, -kCameraProbeCornerOffset},
        {-kCameraProbeCornerOffset, kCameraProbeCornerOffset},
        {-kCameraProbeCornerOffset, -kCameraProbeCornerOffset},
    };

    float minSafeDistance = desiredDistance;
    for (const glm::vec2& probeOffset : probeOffsets) {
        const glm::vec3 probeTarget = desiredPosition + right * probeOffset.x + up * probeOffset.y;
        const glm::vec3 probeVector = probeTarget - eyePosition;
        const float probeLength = glm::length(probeVector);
        if (probeLength <= kMinCameraProbeLength) {
            continue;
        }
        const glm::vec3 probeDirection = probeVector / probeLength;
        const RayHit hit = raycastWorldView(worldView, PhysicsInfo(eyePosition, probeDirection), probeLength);
        if (!hit.hit) {
            continue;
        }
        const float safeProbeDistance = std::max(0.0f, hit.distance - kThirdPersonCollisionPadding);
        const float alignment = std::max(0.0f, glm::dot(probeDirection, direction));
        minSafeDistance = std::min(minSafeDistance, safeProbeDistance * alignment);
    }
    return std::clamp(minSafeDistance, 0.0f, desiredDistance);
}

} // namespace

void CameraController::toggleViewMode() {
    switch (m_viewMode) {
    case ViewMode::FirstPerson: m_viewMode = ViewMode::ThirdPerson; break;
    case ViewMode::ThirdPerson: m_viewMode = ViewMode::ThirdPersonFront; break;
    case ViewMode::ThirdPersonFront: m_viewMode = ViewMode::FirstPerson; break;
    }
    m_smoothedDistanceInitialized = false;
}

void CameraController::setViewMode(const ViewMode mode) {
    m_viewMode = mode;
    m_smoothedDistanceInitialized = false;
}

CameraController::ViewMode CameraController::getViewMode() const {
    return m_viewMode;
}

bool CameraController::isFirstPerson() const {
    return m_viewMode == ViewMode::FirstPerson;
}

bool CameraController::shouldRenderPlayerModel() const {
    return m_viewMode != ViewMode::FirstPerson;
}

void CameraController::setThirdPersonDistance(const float distance) {
    m_thirdPersonDistance = distance;
    m_smoothedDistanceInitialized = false;
}

void CameraController::setThirdPersonHeight(const float height) {
    m_thirdPersonHeight = height;
    m_smoothedDistanceInitialized = false;
}

float CameraController::getThirdPersonDistance() const {
    return m_thirdPersonDistance;
}

float CameraController::getThirdPersonHeight() const {
    return m_thirdPersonHeight;
}

Camera CameraController::computeRenderCamera(const Camera& eyeCamera, const glm::vec3& eyePosition) const {
    if (m_viewMode == ViewMode::FirstPerson) {
        return eyeCamera;
    }

    Camera renderCamera = eyeCamera;
    const glm::vec3 front = eyeCamera.getFront();
    const glm::vec3 up = eyeCamera.getUp();

    if (m_viewMode == ViewMode::ThirdPerson) {
        // Behind the player
        const glm::vec3 camPos = eyePosition - front * m_thirdPersonDistance + up * m_thirdPersonHeight;
        renderCamera.setPosition(camPos);
    } else {
        // In front of the player, looking back at them
        const glm::vec3 camPos = eyePosition + front * m_thirdPersonDistance + up * m_thirdPersonHeight;
        renderCamera.setPosition(camPos);
        renderCamera.setYawPitch(eyeCamera.getYaw() + 180.0f, -eyeCamera.getPitch());
    }

    return renderCamera;
}

Camera CameraController::computeRenderCamera(const Camera& eyeCamera, const glm::vec3& eyePosition,
                                             const IWorldView& worldView) const {
    return computeRenderCamera(eyeCamera, eyePosition, worldView, static_cast<float>(Time::getRawDeltaTime()));
}

Camera CameraController::computeRenderCamera(const Camera& eyeCamera, const glm::vec3& eyePosition,
                                             const IWorldView& worldView, const float deltaTimeSeconds) const {
    if (m_viewMode == ViewMode::FirstPerson) {
        return eyeCamera;
    }

    Camera renderCamera = eyeCamera;
    const glm::vec3 front = eyeCamera.getFront();
    const glm::vec3 up = eyeCamera.getUp();
    const bool frontView = m_viewMode == ViewMode::ThirdPersonFront;
    const glm::vec3 offset =
        (frontView ? front : -front) * m_thirdPersonDistance + up * m_thirdPersonHeight;
    const float desiredDistance = glm::length(offset);

    glm::vec3 camPos = eyePosition;
    if (desiredDistance > kMinCameraProbeLength) {
        const glm::vec3 direction = offset / desiredDistance;
        const glm::vec3 desiredPosition = eyePosition + offset;
        const float resolvedDistance = resolveCameraDistance(eyePosition, desiredPosition, eyeCamera, worldView);

        if (!m_smoothedDistanceInitialized) {
            m_smoothedDistance = resolvedDistance;
            m_smoothedDistanceInitialized = true;
        } else if (resolvedDistance <= m_smoothedDistance) {
            // Snap inward immediately so an approaching wall never clips through the camera.
            m_smoothedDistance = resolvedDistance;
        } else {
            // Ease outward when obstruction clears to avoid view jolts around corners and foliage.
            const float dt = std::clamp(deltaTimeSeconds, 0.0f, kMaxSmoothingDeltaTime);
            const float blend = 1.0f - std::exp(-kDistanceEaseOutSpeed * dt);
            m_smoothedDistance += (resolvedDistance - m_smoothedDistance) * blend;
            if (std::abs(resolvedDistance - m_smoothedDistance) <= kDistanceConvergenceEpsilon) {
                m_smoothedDistance = resolvedDistance;
            }
        }
        camPos = eyePosition + direction * m_smoothedDistance;
    }

    renderCamera.setPosition(camPos);
    if (frontView) {
        renderCamera.setYawPitch(eyeCamera.getYaw() + 180.0f, -eyeCamera.getPitch());
    }
    return renderCamera;
}
