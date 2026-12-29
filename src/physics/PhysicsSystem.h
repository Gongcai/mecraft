#ifndef MECRAFT_PHYSICS_SYSTEM_H
#define MECRAFT_PHYSICS_SYSTEM_H

#include "PhysicsInfo.h"

class IWorldView;
class World;

namespace physics {

class PhysicsSystem {
public:
    PhysicsSystem(const IWorldView* worldView);
    ~PhysicsSystem() = default;

    // Advances one physics body by one simulation step.
    void updateBody(PhysicsBody& body, const MoveIntent& intent, float dt);
    void updateBody(PhysicsBody& body, const MoveIntent& intent, float dt, const PhysicsTuning& tuningOverride);
    /**
     * Tests whether resizing the body collider half-height keeps the collider bottom fixed without overlapping blocks.
     * @param body Current body state providing position, collider offset, and half-extents.
     * @param targetHalfHeight Desired vertical half-extent to test.
     * @return True when the resized collider would not intersect any solid collision box in the world.
     */
    bool canResizeColliderHeight(const PhysicsBody& body, float targetHalfHeight) const;
    PhysicsTuning tuning;

private:
    const IWorldView* m_worldView;
    const World* m_concreteWorld = nullptr;
};

} // namespace physics

#endif // MECRAFT_PHYSICS_SYSTEM_H
