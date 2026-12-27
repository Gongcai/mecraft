#pragma once

#include <optional>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

/// World-space viewing ray emitted from a camera origin.
struct CameraRay {
    glm::vec3 origin{0.0f, 0.0f, 0.0f};
    glm::vec3 direction{0.0f, 0.0f, -1.0f};
};

/// Perspective camera managing view orientation, position, and projection parameters.
class Camera {
public:
    static constexpr float kMinPitchDegrees = -89.0f;
    static constexpr float kMaxPitchDegrees = 89.0f;
    static constexpr float kMinFovDegrees = 1.0f;
    static constexpr float kMaxFovDegrees = 179.0f;

    /// Constructs a camera at the specified world position and Euler angles.
    /// @param position Initial world-space camera position.
    /// @param yaw Initial yaw angle in degrees (default -90 faces -Z).
    /// @param pitch Initial pitch angle in degrees, clamped to [-89, 89].
    Camera(glm::vec3 position = {0.0f, 0.0f, 0.0f}, float yaw = -90.0f, float pitch = 0.0f);

    /// Applies mouse movement deltas scaled by camera sensitivity and updates basis vectors.
    /// Non-finite offsets are ignored.
    /// @param xOffset Horizontal mouse delta in pixels.
    /// @param yOffset Vertical mouse delta in pixels.
    void processMouseMovement(float xOffset, float yOffset);

    /// Updates the camera world-space position when all components are finite.
    /// @param pos New world-space position.
    void setPosition(const glm::vec3& pos);

    /// Replaces the camera transform with one explicit orthonormal view pose.
    /// @param position World-space camera position.
    /// @param forward World-space viewing direction; length need not be one.
    /// @param up Requested world-space up direction; length need not be one.
    /// @param verticalFovDegrees Vertical field of view inside the open range (1, 179).
    /// @return True when every value is finite and the view basis is non-degenerate.
    [[nodiscard]] bool setViewPose(const glm::vec3& position, const glm::vec3& forward, const glm::vec3& up,
                                   float verticalFovDegrees);

    /// Builds the right-handed view matrix from the current position and orthonormal basis.
    /// @return World-to-view transformation matrix.
    [[nodiscard]] glm::mat4 getViewMatrix() const;

    /// Builds the perspective projection matrix for a validated positive aspect ratio.
    /// @param aspect Viewport width divided by height; must be finite and strictly positive.
    /// @return Projection matrix, or std::nullopt when aspect is invalid.
    [[nodiscard]] std::optional<glm::mat4> tryGetProjectionMatrix(float aspect) const;

    /// Builds the perspective projection matrix for the given viewport aspect ratio.
    /// Precondition: aspect must be finite and strictly positive.
    /// @param aspect Viewport width divided by height.
    /// @return Perspective projection matrix.
    [[nodiscard]] glm::mat4 getProjectionMatrix(float aspect) const;

    /// Returns the world-space camera position.
    [[nodiscard]] glm::vec3 getPosition() const;
    /// Returns the normalized forward viewing direction.
    [[nodiscard]] glm::vec3 getFront() const;
    /// Returns the normalized right basis vector.
    [[nodiscard]] glm::vec3 getRight() const;
    /// Returns the normalized up basis vector.
    [[nodiscard]] glm::vec3 getUp() const;
    /// Returns the current yaw angle in degrees.
    [[nodiscard]] float getYaw() const;
    /// Returns the current pitch angle in degrees.
    [[nodiscard]] float getPitch() const;

    /// Returns the world-space viewing ray originating at the camera position.
    [[nodiscard]] CameraRay getViewRay() const;

    /// Returns vertical field of view in degrees.
    [[nodiscard]] float getFOV() const;
    /// Returns near clip plane distance.
    [[nodiscard]] float getNear() const;
    /// Returns far clip plane distance.
    [[nodiscard]] float getFar() const;
    /// Returns mouse look sensitivity multiplier.
    [[nodiscard]] float getSensitivity() const;

    /// Updates vertical field of view in degrees when finite and inside (1, 179).
    /// @param fov Requested vertical field of view in degrees.
    /// @return True when updated; false when rejected without mutating camera state.
    [[nodiscard]] bool setFOV(float fov);

    /// Updates the near clip plane when finite, strictly positive, and less than far plane.
    /// @param near Requested near clip distance.
    /// @return True when updated; false when rejected without mutating camera state.
    [[nodiscard]] bool setNear(float near);

    /// Updates the far clip plane when finite and strictly greater than near plane.
    /// @param far Requested far clip distance.
    /// @return True when updated; false when rejected without mutating camera state.
    [[nodiscard]] bool setFar(float far);

    /// Updates mouse look sensitivity when finite and strictly positive.
    /// @param sensitivity Requested mouse sensitivity multiplier.
    /// @return True when updated; false when rejected without mutating camera state.
    [[nodiscard]] bool setSensitivity(float sensitivity);

    /// Sets camera Euler angles when finite, clamping pitch to [-89, 89], and recomputes basis vectors.
    /// @param yaw Target yaw angle in degrees.
    /// @param pitch Target pitch angle in degrees.
    void setYawPitch(float yaw, float pitch);

private:
    float m_fov = 75.0f;
    float m_nearPlane = 0.1f;
    float m_farPlane = 500.0f;
    float m_sensitivity = 0.1f;

    glm::vec3 m_position{0.0f, 0.0f, 0.0f};
    glm::vec3 m_front{0.0f, 0.0f, -1.0f};
    glm::vec3 m_up{0.0f, 1.0f, 0.0f};
    glm::vec3 m_right{1.0f, 0.0f, 0.0f};
    glm::vec3 m_worldUp{0.0f, 1.0f, 0.0f};

    float m_yaw = -90.0f;
    float m_pitch = 0.0f;

    /// Recomputes m_front, m_right, and m_up from m_yaw and m_pitch using m_worldUp.
    void updateVectors();
};
