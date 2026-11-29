#pragma once

/// @file
/// @brief The hitboxes of lag compensation (docs/Networking.md): a networked entity's collider (Circle / Box 2D, Sphere /
/// Box / Capsule 3D) at a pose (its own now, or one from the server's history), and a ray against it. Geometry only -
/// no physics world: the server rewinds these, not the physics bodies.

#include "Zamin/Scene/Entity.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

namespace Zamin::Net {

    /// Where a networked entity is: its transform (the TransformComponent's values).
    struct Pose
    {
        glm::vec3 Position{ 0.0f }, Rotation{ 0.0f }, Scale{ 1.0f };
    };

    struct Hitbox
    {
        enum class Shape { None, Circle2D, Box2D, Sphere, Box, Capsule };
        Shape Kind = Shape::None;
        glm::vec3 Center{ 0.0f };      ///< world space, the collider's offset applied
        glm::quat Rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec3 HalfExtents{ 0.0f }; ///< boxes (scaled)
        float Radius = 0.0f;           ///< circles, spheres, capsules (scaled)
        float HalfHeight = 0.0f;       ///< capsules: half the cylinder, along the local Y (scaled)
        bool Is2D() const { return Kind == Shape::Circle2D || Kind == Shape::Box2D; }
    };

    /// Whether the entity has a collider a hitbox is made of.
    bool HasHitbox(Entity entity);
    /// The entity's hitbox at `pose` (its first collider: Circle 2D, Box 2D, Sphere, Box, Capsule; None without one).
    Hitbox HitboxOf(Entity entity, const Pose& pose);
    /// The ray (origin, direction: any length) against the hitbox: the distance along the normalized direction to where
    /// it enters (0 when it starts inside), within maxDistance. 2D hitboxes are hit in the XY plane (the ray's XY).
    bool Raycast(const Hitbox& box, const glm::vec3& origin, const glm::vec3& direction, float maxDistance, float& distance);
    /// Two poses mixed (`k` 0..1): positions and scales linearly, rotations by slerp - as clients interpolate.
    Pose Mix(const Pose& a, const Pose& b, float k);
    /// The hitbox drawn with DebugDraw (circles / rectangles in XY, spheres, boxes, capsules) for `seconds`.
    void DrawHitbox(const Hitbox& box, const glm::vec4& color, float seconds);

}
