#include "ShadowCasterCuller.h"

#include <cmath>

namespace shadow {

void ShadowCasterCuller::setup(float halfPlaneLength, float renderDistanceMul, const glm::vec3& cameraPos) {
    // Iris ShadowRenderer.createShadowFrustum:
    //   distance = halfPlaneLength * renderDistanceMul
    //   if (renderDistanceMul < 0) distance = userVideoSettings.shadowDistance * 16
    //   if (distance <= 0 || distance > renderDistance*16) → NonCullingFrustum
    //   else → BoxCuller(distance)
    //
    // Phase 1a: only implement the normal path (renderDistanceMul >= 0).
    // The NonCullingFrustum fallback (distance <= 0 or too large) is deferred.

    m_maxDistance = halfPlaneLength * renderDistanceMul;

    // Iris BoxCuller.setPosition:
    //   minAllowedX = cameraX - maxDistance
    //   maxAllowedX = cameraX + maxDistance
    //   ... per axis
    m_minAllowedX = cameraPos.x - m_maxDistance;
    m_maxAllowedX = cameraPos.x + m_maxDistance;
    m_minAllowedY = cameraPos.y - m_maxDistance;
    m_maxAllowedY = cameraPos.y + m_maxDistance;
    m_minAllowedZ = cameraPos.z - m_maxDistance;
    m_maxAllowedZ = cameraPos.z + m_maxDistance;

    m_cullingMode = "BoxCulling";
}

void ShadowCasterCuller::resetCounters() {
    m_visibleCount = 0;
    m_culledCount = 0;
    m_maxCasterDistanceSq = 0.0f;
}

} // namespace shadow
