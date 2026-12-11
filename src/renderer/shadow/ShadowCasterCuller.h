#ifndef MECRAFT_SHADOW_CASTER_CULLER_H
#define MECRAFT_SHADOW_CASTER_CULLER_H

#include <cmath>
#include <glm/glm.hpp>

// Shadow caster culler — mirrors Iris BoxCuller + BoxCullingFrustum.
//
// Iris BoxCuller tests whether an AABB intersects a camera-centered cube:
//   minAllowed = camera - maxDistance (per axis)
//   maxAllowed = camera + maxDistance (per axis)
//   culled = any axis (aabb.max < minAllowed || aabb.min > maxAllowed)
//
// This is NOT a spherical distance check. It's an axis-aligned cube test.
//
// DerivativeMain shadow.culling=false disables *advanced* shadow frustum culling,
// but Iris still bounds shadow caster submission through shadow render distance
// / BoxCuller fallback. This culler replicates that behavior.
//
// Reference:
//   Iris-26.1/.../shadows/frustum/BoxCuller.java
//   Iris-26.1/.../shadows/frustum/fallback/BoxCullingFrustum.java
//   Iris-26.1/.../shadows/ShadowRenderer.java:295-374 (createShadowFrustum)

namespace shadow {

class ShadowCasterCuller {
public:
    // Setup the culler with shadow distance parameters.
    // halfPlaneLength: shadow distance (DerivativeMain: 192.0)
    // renderDistanceMul: shadowDistanceRenderMul (DerivativeMain: 1.0)
    //   When < 0, uses user video settings (not implemented in Phase 1a).
    // cameraPos: current camera position in world space.
    void setup(float halfPlaneLength, float renderDistanceMul, const glm::vec3& cameraPos);

    // Test whether an AABB is visible within the shadow caster domain.
    // Returns false if the AABB is completely outside the camera-centered cube.
    // Iris BoxCuller.isCulled semantics: any axis non-overlap → culled.
    [[nodiscard]] bool isAabbVisible(const glm::vec3& aabbMin, const glm::vec3& aabbMax) const {
        return !(aabbMax.x < m_minAllowedX || aabbMin.x > m_maxAllowedX || aabbMax.y < m_minAllowedY ||
                 aabbMin.y > m_maxAllowedY || aabbMax.z < m_minAllowedZ || aabbMin.z > m_maxAllowedZ);
    }

    /// Tests whether an AABB lies completely inside the camera-centered cube,
    /// allowing child sub-volumes to skip redundant cube intersection checks.
    /// @param aabbMin World-space minimum corner of the bounding box.
    /// @param aabbMax World-space maximum corner of the bounding box.
    /// @return True when every point of the AABB is inside the allowed cube.
    [[nodiscard]] bool isAabbFullyInside(const glm::vec3& aabbMin, const glm::vec3& aabbMax) const {
        return aabbMin.x >= m_minAllowedX && aabbMax.x <= m_maxAllowedX && aabbMin.y >= m_minAllowedY &&
               aabbMax.y <= m_maxAllowedY && aabbMin.z >= m_minAllowedZ && aabbMax.z <= m_maxAllowedZ;
    }

    // Debug counters
    void resetCounters();
    void recordVisible(float distance) {
        ++m_visibleCount;
        const float distanceSq = distance * distance;
        if (distanceSq > m_maxCasterDistanceSq) {
            m_maxCasterDistanceSq = distanceSq;
        }
    }
    /// Records one visible AABB using squared distance to avoid per-object sqrt in hot loops.
    /// @param distanceSq Squared world-space distance from the camera to the AABB center.
    void recordVisibleDistanceSq(const float distanceSq) {
        ++m_visibleCount;
        if (distanceSq > m_maxCasterDistanceSq) {
            m_maxCasterDistanceSq = distanceSq;
        }
    }
    void recordCulled() { ++m_culledCount; }

    int getVisibleCount() const { return m_visibleCount; }
    int getCulledCount() const { return m_culledCount; }
    float getMaxCasterDistance() const { return std::sqrt(m_maxCasterDistanceSq); }
    const char* getCullingMode() const { return m_cullingMode; }
    float getMaxDistance() const { return m_maxDistance; }

private:
    // Camera-centered cube bounds (Iris BoxCuller minAllowed/maxAllowed)
    float m_minAllowedX = 0.0f;
    float m_maxAllowedX = 0.0f;
    float m_minAllowedY = 0.0f;
    float m_maxAllowedY = 0.0f;
    float m_minAllowedZ = 0.0f;
    float m_maxAllowedZ = 0.0f;

    float m_maxDistance = 0.0f;

    // Debug
    int m_visibleCount = 0;
    int m_culledCount = 0;
    float m_maxCasterDistanceSq = 0.0f;
    const char* m_cullingMode = "None";
};

} // namespace shadow

#endif // MECRAFT_SHADOW_CASTER_CULLER_H
